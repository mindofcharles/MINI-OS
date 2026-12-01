#include "diyfs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "portable DIY-FS directory test line %d: %s\n", __LINE__, #condition); \
    exit(1); \
} } while (0)

enum {
    SECTOR = 512, VOLUME = 4471, SUPER = 101, BITMAP = 102, FAT = 103,
    INODES = 119, LAST_INODES = 374, DATA = 375, ROOT_A = 2, ROOT_B = 4095, EOC = 65535
};

static const uint32_t tracked_lbas[] = {SUPER, BITMAP, FAT, FAT + 15, INODES, INODES + 1,
                                        LAST_INODES, DATA + ROOT_A, DATA + ROOT_B};

struct fixture {
    unsigned char contents[sizeof(tracked_lbas) / sizeof(tracked_lbas[0])][SECTOR];
    uint64_t fail_lba;
    enum block_status failure;
    unsigned int reads;
};

static unsigned char *sector(struct fixture *disk, uint64_t lba)
{
    for (size_t i = 0; i < sizeof(tracked_lbas) / sizeof(tracked_lbas[0]); ++i) {
        if (lba == tracked_lbas[i]) {
            return disk->contents[i];
        }
    }
    /* This stage must not read any child file or directory data blocks. */
    CHECK(0);
    return NULL;
}

static void put(unsigned char *bytes, uint32_t value, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        bytes[i] = (unsigned char)value;
        value >>= 8;
    }
}

static unsigned char *inode(struct fixture *disk, uint32_t number)
{
    return sector(disk, INODES + number / 8) + (number % 8) * 64;
}

static unsigned char *slot(struct fixture *disk, uint32_t data_block, size_t index)
{
    return sector(disk, DATA + data_block) + index * 32;
}

static void set_fat(struct fixture *disk, uint32_t data_block, uint16_t next)
{
    put(sector(disk, FAT + data_block / 256) + 2 * (data_block % 256), next, 2);
}

static void set_inode(struct fixture *disk, uint32_t number, unsigned char type, const char *name,
                      uint32_t size, uint32_t first, uint32_t blocks)
{
    sector(disk, BITMAP)[number / 8] |= (unsigned char)(1u << (number % 8));
    unsigned char *record = inode(disk, number);
    memset(record, 0, 64);
    record[0] = type;
    memcpy(record + 1, name, strlen(name) + 1);
    put(record + 28, size, 4);
    put(record + 32, first, 4);
    put(record + 36, blocks, 4);
}

static void set_slot(struct fixture *disk, uint32_t data_block, size_t index, uint32_t number,
                     unsigned char type, const char *name)
{
    unsigned char *entry = slot(disk, data_block, index);
    memset(entry, 0, 32);
    put(entry, number, 4);
    entry[4] = type;
    memcpy(entry + 5, name, strlen(name) + 1);
}

static const char full_name[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";

static void make_image(struct fixture *disk)
{
    memset(disk, 0, sizeof(*disk));
    const uint32_t super[] = {0x46415431, 2048, 4096, INODES, DATA, 0, 0};
    for (size_t i = 0; i < sizeof(super) / sizeof(super[0]); ++i) {
        put(sector(disk, SUPER) + 4 * i, super[i], 4);
    }
    set_inode(disk, 0, 2, "/", 0, ROOT_A, 2);
    set_inode(disk, 1, 1, "Hello.TXT", 1234, 10, 3);
    set_inode(disk, 8, 2, "DOCS", 0, 12, 1);
    set_inode(disk, 2047, 1, full_name, 0, 0, 0);
    set_inode(disk, 9, 1, "RETAIN.TXT", 0, 21, 1);
    set_slot(disk, ROOT_A, 4, 1, 1, "Hello.TXT");
    set_slot(disk, ROOT_A, 15, 8, 2, "DOCS");
    set_slot(disk, ROOT_B, 2, 2047, 1, full_name);
    set_slot(disk, ROOT_B, 15, 9, 1, "RETAIN.TXT");
    set_fat(disk, 0, EOC);
    set_fat(disk, 1, EOC);
    set_fat(disk, ROOT_A, ROOT_B);
    set_fat(disk, ROOT_B, EOC);
    set_fat(disk, 10, 18);
    set_fat(disk, 18, 11);
    set_fat(disk, 11, EOC);
    set_fat(disk, 12, EOC);
    set_fat(disk, 21, EOC);
}

static enum block_status read_one(void *context, uint64_t lba, struct block_view *view)
{
    struct fixture *disk = context;
    ++disk->reads;
    *view = (struct block_view){sector(disk, lba), SECTOR};
    return lba == disk->fail_lba ? disk->failure : BLOCK_OK;
}

static struct diyfs_volume mount(const struct block_device *device)
{
    struct diyfs_volume volume;
    CHECK(diyfs_mount(&volume, device) == DIYFS_OK);
    return volume;
}

struct listing { struct diyfs_dir_entry entries[4]; size_t count; enum diyfs_status stop; };

static enum diyfs_status collect(void *context, const struct diyfs_dir_entry *entry)
{
    struct listing *list = context;
    CHECK(list->count < sizeof(list->entries) / sizeof(list->entries[0]));
    list->entries[list->count++] = *entry;
    return list->stop;
}

static void check_entry(const struct diyfs_dir_entry *entry, uint32_t number, enum diyfs_entry_type type,
                        const char *name, uint32_t size)
{
    CHECK(entry->inode == number && entry->type == type && entry->size == size && strcmp(entry->name, name) == 0);
    for (size_t i = strlen(name) + 1; i < sizeof(entry->name); ++i) {
        CHECK(entry->name[i] == '\0');
    }
}

static void expect_lookup(const struct diyfs_volume *volume, const char *name, size_t bytes,
                          enum diyfs_status want)
{
    struct diyfs_dir_entry result = {.inode = 1, .type = DIYFS_FILE, .size = 17, .name = "sentinel"};
    CHECK(diyfs_root_lookup(volume, name, bytes, &result) == want);
    check_entry(&result, 0, 0, "", 0);
}

static void test_walk_and_find(void)
{
    struct fixture disk;
    make_image(&disk);
    /* Bytes past a valid terminator are not part of the name. */
    slot(&disk, ROOT_A, 4)[31] = 0xa5;
    inode(&disk, 1)[27] = 0x5a;
    const struct block_device device = {SECTOR, VOLUME, &disk, read_one};
    const struct diyfs_volume volume = mount(&device);
    struct listing list = {0};
    CHECK(diyfs_root_foreach(&volume, collect, &list) == DIYFS_OK && list.count == 4);
    check_entry(&list.entries[0], 1, DIYFS_FILE, "Hello.TXT", 1234);
    check_entry(&list.entries[1], 8, DIYFS_DIRECTORY, "DOCS", 0);
    check_entry(&list.entries[2], 2047, DIYFS_FILE, full_name, 0);
    check_entry(&list.entries[3], 9, DIYFS_FILE, "RETAIN.TXT", 0);

    const char input[] = {'h', 'E', 'l', 'L', 'o', '.', 't', 'X', 't'};
    struct diyfs_dir_entry result;
    CHECK(diyfs_root_lookup(&volume, input, sizeof(input), &result) == DIYFS_OK);
    check_entry(&result, 1, DIYFS_FILE, "Hello.TXT", 1234);
    CHECK(diyfs_root_lookup(&volume, full_name, sizeof(full_name) - 1, &result) == DIYFS_OK);
    check_entry(&result, 2047, DIYFS_FILE, full_name, 0);
    CHECK(diyfs_root_lookup(&volume, "docs", 4, &result) == DIYFS_OK);
    check_entry(&result, 8, DIYFS_DIRECTORY, "DOCS", 0);
    expect_lookup(&volume, "Hello", 5, DIYFS_NOT_FOUND);
    expect_lookup(&volume, "Hello.Txt~", 10, DIYFS_NOT_FOUND);

    list = (struct listing){.stop = DIYFS_UNSUPPORTED};
    CHECK(diyfs_root_foreach(&volume, collect, &list) == DIYFS_UNSUPPORTED && list.count == 1);

    /* A clean, empty root is not a missing or corrupt directory. */
    make_image(&disk);
    const uint32_t children[] = {1, 8, 9, 2047};
    for (size_t i = 0; i < sizeof(children) / sizeof(children[0]); ++i) {
        memset(inode(&disk, children[i]), 0, 64);
    }
    memset(sector(&disk, BITMAP), 0, SECTOR);
    sector(&disk, BITMAP)[0] = 1;
    for (uint32_t block = 10; block <= 21; ++block) {
        set_fat(&disk, block, 0);
    }
    memset(sector(&disk, DATA + ROOT_A), 0, SECTOR);
    memset(sector(&disk, DATA + ROOT_B), 0, SECTOR);
    const struct diyfs_volume empty = mount(&device);
    list = (struct listing){0};
    CHECK(diyfs_root_foreach(&empty, collect, &list) == DIYFS_OK && list.count == 0);
    expect_lookup(&empty, "Hello.TXT", 9, DIYFS_NOT_FOUND);
}

static void test_bad_arguments(void)
{
    struct fixture disk;
    make_image(&disk);
    const struct block_device device = {SECTOR, VOLUME, &disk, read_one};
    const struct diyfs_volume volume = mount(&device);
    const struct diyfs_volume unmounted = {0};
    const unsigned int reads = disk.reads;
    CHECK(diyfs_root_foreach(NULL, collect, NULL) == DIYFS_INVALID_ARGUMENT);
    CHECK(diyfs_root_foreach(&unmounted, collect, NULL) == DIYFS_INVALID_ARGUMENT);
    CHECK(diyfs_root_foreach(&volume, NULL, NULL) == DIYFS_INVALID_ARGUMENT);
    CHECK(diyfs_root_lookup(&volume, "docs", 4, NULL) == DIYFS_INVALID_ARGUMENT);
    expect_lookup(&unmounted, "docs", 4, DIYFS_INVALID_ARGUMENT);
    expect_lookup(&volume, NULL, 1, DIYFS_INVALID_ARGUMENT);
    expect_lookup(&volume, "", 0, DIYFS_INVALID_ARGUMENT);
    expect_lookup(&volume, "x", SIZE_MAX, DIYFS_INVALID_ARGUMENT);
    expect_lookup(&volume, "a\0b", 3, DIYFS_INVALID_ARGUMENT);
    expect_lookup(&volume, "x/y", 3, DIYFS_INVALID_ARGUMENT);
    expect_lookup(&volume, ".", 1, DIYFS_INVALID_ARGUMENT);
    expect_lookup(&volume, "..", 2, DIYFS_INVALID_ARGUMENT);
    CHECK(disk.reads == reads);
}

static void test_ambiguous(void)
{
    struct fixture disk;
    make_image(&disk);
    set_inode(&disk, 9, 1, "hELLo.txt", 0, 21, 1);
    set_slot(&disk, ROOT_B, 15, 9, 1, "hELLo.txt");
    const struct block_device device = {SECTOR, VOLUME, &disk, read_one};
    struct diyfs_volume volume = mount(&device);
    expect_lookup(&volume, "HELLO.TXT", 9, DIYFS_CORRUPT);

    make_image(&disk);
    set_slot(&disk, ROOT_B, 15, 1, 1, "Hello.TXT");
    volume = mount(&device);
    struct listing list = {0};
    CHECK(diyfs_root_foreach(&volume, collect, &list) == DIYFS_CORRUPT && list.count == 3);
    expect_lookup(&volume, "DOCS", 4, DIYFS_CORRUPT);
}

static void test_corruption(void)
{
    struct fixture disk;
    const struct block_device device = {SECTOR, VOLUME, &disk, read_one};
    const struct { size_t slot_offset, bytes; uint32_t value; } entries[] = {
        {0, 4, 0}, {0, 4, 2048}, {0, 4, 10}, {4, 1, 0}, {4, 1, 3}, {4, 1, 2},
        {5, 1, 0}, {5, 1, '/'}, {5, 1, 'X'}
    };
    for (size_t i = 0; i < sizeof(entries) / sizeof(entries[0]); ++i) {
        make_image(&disk);
        put(slot(&disk, ROOT_B, 15) + entries[i].slot_offset, entries[i].value, entries[i].bytes);
        const struct diyfs_volume volume = mount(&device);
        expect_lookup(&volume, "Hello.TXT", 9, DIYFS_CORRUPT);
    }

    const struct { size_t offset, bytes; uint32_t value; } inodes[] = {
        {0, 1, 2}, {1, 1, 'r'}, {28, 4, 513}, {32, 4, 1}, {36, 4, 2}, {40, 4, 1}
    };
    for (size_t i = 0; i < sizeof(inodes) / sizeof(inodes[0]); ++i) {
        make_image(&disk);
        put(inode(&disk, 9) + inodes[i].offset, inodes[i].value, inodes[i].bytes);
        const struct diyfs_volume volume = mount(&device);
        expect_lookup(&volume, "Hello.TXT", 9, DIYFS_CORRUPT);
    }
    make_image(&disk);
    sector(&disk, BITMAP)[2047 / 8] = 0;
    struct diyfs_volume volume = mount(&device);
    expect_lookup(&volume, "Hello.TXT", 9, DIYFS_CORRUPT);

    make_image(&disk);
    slot(&disk, ROOT_B, 2)[31] = 'x';  /* All 27 name bytes now nonzero. */
    volume = mount(&device);
    expect_lookup(&volume, "Hello.TXT", 9, DIYFS_CORRUPT);

    make_image(&disk);
    set_slot(&disk, ROOT_B, 15, 9, 1, "..");
    set_inode(&disk, 9, 1, "..", 0, 21, 1);
    volume = mount(&device);
    expect_lookup(&volume, "Hello.TXT", 9, DIYFS_CORRUPT);
}

static void test_errors(void)
{
    struct fixture disk;
    make_image(&disk);
    const struct block_device device = {SECTOR, VOLUME, &disk, read_one};
    const struct diyfs_volume volume = mount(&device);
    const struct { uint64_t lba; enum block_status backend; enum diyfs_status status; } failures[] = {
        {BITMAP, BLOCK_UNAVAILABLE, DIYFS_UNAVAILABLE}, {FAT, BLOCK_TIMEOUT, DIYFS_TIMEOUT},
        {DATA + ROOT_A, BLOCK_IO_ERROR, DIYFS_IO_ERROR}, {FAT + 15, BLOCK_IO_ERROR, DIYFS_IO_ERROR},
        {DATA + ROOT_B, BLOCK_IO_ERROR, DIYFS_IO_ERROR}, {LAST_INODES, BLOCK_TIMEOUT, DIYFS_TIMEOUT}
    };
    for (size_t i = 0; i < sizeof(failures) / sizeof(failures[0]); ++i) {
        disk.fail_lba = failures[i].lba;
        disk.failure = failures[i].backend;
        expect_lookup(&volume, "Hello.TXT", 9, failures[i].status);
    }
    disk.fail_lba = DATA + ROOT_B;
    disk.failure = BLOCK_IO_ERROR;
    struct listing list = {0};
    CHECK(diyfs_root_foreach(&volume, collect, &list) == DIYFS_IO_ERROR && list.count == 2);
    check_entry(&list.entries[0], 1, DIYFS_FILE, "Hello.TXT", 1234);
}

static void test_bad_fat_readback(void)
{
    const struct { uint32_t block; uint16_t next; } faults[] = {
        {ROOT_A, EOC}, {ROOT_A, ROOT_A}, {ROOT_A, 4096}, {ROOT_B, ROOT_A}
    };
    struct fixture disk;
    const struct block_device device = {SECTOR, VOLUME, &disk, read_one};
    for (size_t i = 0; i < sizeof(faults) / sizeof(faults[0]); ++i) {
        make_image(&disk);
        const struct diyfs_volume volume = mount(&device);
        /* Simulate faulty FAT bytes returned after mount, not live resize. */
        set_fat(&disk, faults[i].block, faults[i].next);
        expect_lookup(&volume, "Hello.TXT", 9, DIYFS_CORRUPT);
    }
}

int main(void)
{
    test_walk_and_find();
    test_bad_arguments();
    test_ambiguous();
    test_corruption();
    test_errors();
    test_bad_fat_readback();
    puts("portable DIY-FS root directory tests: PASS");
    return 0;
}
