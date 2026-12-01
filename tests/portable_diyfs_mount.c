#include "diyfs.h"

#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "portable DIY-FS mount test line %d: %s\n", __LINE__, #condition); \
    exit(1); \
} } while (0)

/* Wire fixtures use the documented offsets, independent of the decoder. */
enum {
    SECTOR = 512, SUPER = 101, BITMAP = 102, FAT = 103, INODE = 119,
    VOLUME = 4471, DATA_BLOCKS = 4096, EOC = 0xffff
};

struct fixture {
    unsigned char metadata[INODE - SUPER + 1][SECTOR];
    unsigned int calls[INODE - SUPER + 1], reads;
    uint64_t fail_lba;
    enum block_status failure;
};

static unsigned char *sector(struct fixture *disk, uint64_t lba)
{
    CHECK(lba >= SUPER && lba <= INODE);
    return disk->metadata[lba - SUPER];
}

static void put_value(unsigned char *dst, uint32_t value, size_t bytes)
{
    for (size_t i = 0; i < bytes; ++i) {
        dst[i] = (unsigned char)value;
        value >>= 8;
    }
}

static void set_fat(struct fixture *disk, uint32_t block, uint16_t next)
{
    CHECK(block < DATA_BLOCKS);
    put_value(sector(disk, FAT + block / 256) + (block % 256) * 2, next, 2);
}

static void make_image(struct fixture *disk, uint32_t blocks)
{
    memset(disk, 0, sizeof(*disk));
    const uint32_t header[] = {0x46415431, 2048, DATA_BLOCKS, INODE, 375, 0, 0};
    for (size_t i = 0; i < sizeof(header) / sizeof(header[0]); ++i) {
        put_value(sector(disk, SUPER) + 4 * i, header[i], 4);
    }
    sector(disk, BITMAP)[0] = 1;
    unsigned char *root = sector(disk, INODE);
    root[0] = 2;
    root[1] = '/';
    put_value(root + 32, 2, 4);
    put_value(root + 36, blocks, 4);
    set_fat(disk, 0, EOC);
    set_fat(disk, 1, EOC);
    if (blocks == 1) {
        set_fat(disk, 2, EOC);
    } else {
        set_fat(disk, 2, 256);
        set_fat(disk, 256, 4095);
        set_fat(disk, 4095, 3);
        set_fat(disk, 3, EOC);
    }
}

static enum block_status memory_read(void *context, uint64_t lba, struct block_view *view)
{
    struct fixture *disk = context;
    *view = (struct block_view){sector(disk, lba), SECTOR};
    ++disk->calls[lba - SUPER];
    ++disk->reads;
    return lba == disk->fail_lba ? disk->failure : BLOCK_OK;
}

static void check_empty(const struct diyfs_volume *volume)
{
    CHECK(volume->device == NULL && volume->root_first_block == 0 && volume->root_block_count == 0);
}

static void reject(const struct block_device *dev, enum diyfs_status status)
{
    struct diyfs_volume volume = {dev, 8, 9};
    CHECK(diyfs_mount(&volume, dev) == status);
    check_empty(&volume);
}

static void test_geometry(void)
{
    struct fixture disk;
    make_image(&disk, 1);
    struct block_device dev = {SECTOR, VOLUME, &disk, memory_read};
    CHECK(diyfs_mount(NULL, &dev) == DIYFS_INVALID_ARGUMENT);
    reject(NULL, DIYFS_INVALID_ARGUMENT);
    dev.read_one = NULL;
    reject(&dev, DIYFS_UNAVAILABLE);
    dev.read_one = memory_read;
    dev.block_size = 4096;
    reject(&dev, DIYFS_UNSUPPORTED);
    dev.block_size = SECTOR;
    dev.block_count = VOLUME - 1;
    reject(&dev, DIYFS_TRUNCATED);
    dev.block_count = 0;
    reject(&dev, DIYFS_TRUNCATED);
    CHECK(disk.reads == 0);
}

static void test_mount(void)
{
    struct fixture disk;
    struct block_device dev = {SECTOR, VOLUME, &disk, memory_read};
    struct diyfs_volume volume;
    make_image(&disk, 1);
    CHECK(diyfs_mount(&volume, &dev) == DIYFS_OK);
    CHECK(volume.device == &dev && volume.root_first_block == 2 && volume.root_block_count == 1);
    CHECK(disk.reads == 4);

    make_image(&disk, 4);
    dev.block_count = UINT64_MAX;  /* The known volume is still bounded on a larger device. */
    CHECK(diyfs_mount(&volume, &dev) == DIYFS_OK);
    CHECK(volume.device == &dev && volume.root_first_block == 2 && volume.root_block_count == 4);
    CHECK(disk.reads == 7 && disk.calls[FAT - SUPER] == 2 && disk.calls[FAT + 15 - SUPER] == 1);

    put_value(sector(&disk, SUPER) + 24, 1, 4);
    CHECK(diyfs_mount(&volume, &dev) == DIYFS_DIRTY);
    check_empty(&volume);

    make_image(&disk, DATA_BLOCKS - 2);
    for (uint32_t block = 2; block < DATA_BLOCKS; ++block) {
        set_fat(&disk, block, (uint16_t)(block + 1 == DATA_BLOCKS ? EOC : block + 1));
    }
    CHECK(diyfs_mount(&volume, &dev) == DIYFS_OK);
    CHECK(volume.root_block_count == DATA_BLOCKS - 2 && disk.reads == 19);
}

static void test_superblock(void)
{
    struct fixture disk;
    const struct block_device dev = {SECTOR, VOLUME, &disk, memory_read};
    for (size_t i = 0; i < 24; i += 4) {
        make_image(&disk, 1);
        put_value(sector(&disk, SUPER) + i, UINT32_MAX, 4);
        reject(&dev, DIYFS_CORRUPT);
        CHECK(disk.reads == 1);
    }
    const uint32_t dirty[] = {1, 2, UINT32_MAX};
    for (size_t i = 0; i < sizeof(dirty) / sizeof(dirty[0]); ++i) {
        make_image(&disk, 1);
        put_value(sector(&disk, SUPER) + 24, dirty[i], 4);
        reject(&dev, DIYFS_DIRTY);
        CHECK(disk.reads == 1);
    }
}

static void test_root(void)
{
    struct fixture disk;
    const struct block_device dev = {SECTOR, VOLUME, &disk, memory_read};
    make_image(&disk, 1);
    sector(&disk, BITMAP)[0] = 2;
    reject(&dev, DIYFS_CORRUPT);
    CHECK(disk.reads == 2);
    make_image(&disk, 1);
    sector(&disk, BITMAP)[511] = 1;
    reject(&dev, DIYFS_CORRUPT);
    CHECK(disk.reads == 2);

    const struct { size_t offset, bytes; uint32_t value; } invalid[] = {
        {0, 1, 1}, {1, 1, '.'}, {2, 1, 'x'}, {28, 4, 1}, {40, 4, 1},
        {32, 4, 0}, {32, 4, 1}, {32, 4, DATA_BLOCKS}, {32, 4, UINT32_MAX},
        {36, 4, 0}, {36, 4, DATA_BLOCKS - 1}, {36, 4, UINT32_MAX}
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        make_image(&disk, 4);
        put_value(sector(&disk, INODE) + invalid[i].offset, invalid[i].value, invalid[i].bytes);
        reject(&dev, DIYFS_CORRUPT);
        CHECK(disk.reads == 3);
    }
}

static void test_fat(void)
{
    struct fixture disk;
    const struct block_device dev = {SECTOR, VOLUME, &disk, memory_read};
    const struct { uint32_t block; uint16_t next; } invalid[] = {
        {0, 0}, {1, 0}, {2, EOC}, {2, 0}, {2, 1}, {2, DATA_BLOCKS},
        {2, 2}, {4095, 256}, {3, 4}
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        make_image(&disk, 4);
        set_fat(&disk, invalid[i].block, invalid[i].next);
        reject(&dev, DIYFS_CORRUPT);
    }

    /* Reject a repeated block immediately, not after the declared count. */
    make_image(&disk, DATA_BLOCKS - 2);
    set_fat(&disk, 256, 2);
    reject(&dev, DIYFS_CORRUPT);
    CHECK(disk.reads == 5);
}

static void test_io(void)
{
    struct fixture disk;
    const struct block_device dev = {SECTOR, VOLUME, &disk, memory_read};
    const struct {
        uint64_t lba;
        enum block_status backend;
        enum diyfs_status mount;
        unsigned int reads;
    } failures[] = {
        {SUPER, BLOCK_IO_ERROR, DIYFS_IO_ERROR, 1},
        {BITMAP, BLOCK_TIMEOUT, DIYFS_TIMEOUT, 2},
        {INODE, BLOCK_UNAVAILABLE, DIYFS_UNAVAILABLE, 3},
        {FAT, BLOCK_UNSUPPORTED, DIYFS_UNSUPPORTED, 4},
        {FAT + 15, BLOCK_IO_ERROR, DIYFS_IO_ERROR, 6}
    };
    for (size_t i = 0; i < sizeof(failures) / sizeof(failures[0]); ++i) {
        make_image(&disk, 4);
        disk.fail_lba = failures[i].lba;
        disk.failure = failures[i].backend;
        reject(&dev, failures[i].mount);
        CHECK(disk.reads == failures[i].reads);
    }
}

struct image_file { FILE *file; unsigned char bytes[SECTOR]; };

static enum block_status file_read(void *context, uint64_t lba, struct block_view *view)
{
    struct image_file *image = context;
    if (lba > (uint64_t)LONG_MAX / SECTOR || fseek(image->file, (long)(lba * SECTOR), SEEK_SET) != 0 ||
        fread(image->bytes, 1, SECTOR, image->file) != SECTOR) {
        return BLOCK_IO_ERROR;
    }
    *view = (struct block_view){image->bytes, SECTOR};
    return BLOCK_OK;
}

struct root_sample { size_t count; struct diyfs_dir_entry first; };

static enum diyfs_status sample_entry(void *context, const struct diyfs_dir_entry *entry)
{
    struct root_sample *sample = context;
    if (sample->count == 0) {
        sample->first = *entry;
    }
    ++sample->count;
    return DIYFS_OK;
}

static void test_existing_image(const char *path)
{
    struct image_file image = {.file = fopen(path, "rb")};
    CHECK(image.file != NULL && fseek(image.file, 0, SEEK_END) == 0);
    const long bytes = ftell(image.file);
    CHECK(bytes >= 0);
    const struct block_device dev = {SECTOR, (uint64_t)bytes / SECTOR, &image, file_read};
    struct diyfs_volume volume;
    CHECK(diyfs_mount(&volume, &dev) == DIYFS_OK);
    struct root_sample sample = {0};
    CHECK(diyfs_root_foreach(&volume, sample_entry, &sample) == DIYFS_OK);
    if (sample.count != 0) {
        struct diyfs_dir_entry found;
        CHECK(diyfs_root_lookup(&volume, sample.first.name, strlen(sample.first.name), &found) == DIYFS_OK);
        CHECK(found.inode == sample.first.inode && found.type == sample.first.type &&
              found.size == sample.first.size && strcmp(found.name, sample.first.name) == 0);
    }
    printf("existing DIY-FS image: root starts at data block %" PRIu32 " (%" PRIu32 " blocks, %zu entries): PASS\n",
           volume.root_first_block, volume.root_block_count, sample.count);
    CHECK(fclose(image.file) == 0);
}

int main(int argc, char **argv)
{
    CHECK(argc <= 2);
    test_geometry();
    test_mount();
    test_superblock();
    test_root();
    test_fat();
    test_io();
    if (argc == 2) {
        test_existing_image(argv[1]);
    }
    puts("portable DIY-FS read-only mount tests: PASS");
    return 0;
}
