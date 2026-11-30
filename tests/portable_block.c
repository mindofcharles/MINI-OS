#include "block.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "portable block test line %d: %s\n", __LINE__, #condition); \
    exit(1); \
} } while (0)

enum { SECTOR = 512, SECTORS = 4, CANARY = 0xa5 };

struct memory_disk {
    const unsigned char *image;
    size_t image_bytes;
    size_t block_size;
    uint64_t base_lba;
    uint64_t fail_lba;
    enum block_status failure;
    size_t calls;
    uint64_t seen[SECTORS];
    unsigned char staging[SECTOR];
};

static enum block_status memory_read_one(void *context, uint64_t lba, struct block_view *view)
{
    struct memory_disk *disk = context;

    CHECK(disk->calls < SECTORS);
    CHECK(disk->block_size != 0 && disk->block_size <= sizeof(disk->staging));
    disk->seen[disk->calls++] = lba;
    if (lba < disk->base_lba || lba - disk->base_lba >= disk->image_bytes / disk->block_size) {
        return BLOCK_IO_ERROR;
    }
    const size_t offset = (size_t)(lba - disk->base_lba) * disk->block_size;

    /* Reuse the same view storage on each request, as a DMA backend would. */
    memcpy(disk->staging, disk->image + offset, disk->block_size);
    *view = (struct block_view){disk->staging, disk->block_size};

    /* Even a full-length view must not be copied on a failed read. */
    return lba == disk->fail_lba ? disk->failure : BLOCK_OK;
}

static struct block_device memory_device(struct memory_disk *disk, uint64_t block_count)
{
    return (struct block_device){
        .block_size = disk->block_size,
        .block_count = block_count,
        .context = disk,
        .read_one = memory_read_one
    };
}

static void fill_image(unsigned char *p, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        p[i] = (unsigned char)(i ^ (i >> 3) ^ (i >> 9));
    }
}

static void check_canary(const unsigned char *p, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        CHECK(p[i] == CANARY);
    }
}

static void test_reads(void)
{
    unsigned char image[SECTORS * SECTOR];
    unsigned char out[1 + 2 * SECTOR + 3];
    struct memory_disk disk = {.image = image, .image_bytes = sizeof(image), .block_size = SECTOR};
    const struct block_device dev = memory_device(&disk, SECTORS);
    fill_image(image, sizeof(image));
    memset(out, CANARY, sizeof(out));

    CHECK(block_read(&dev, 0, 1, out + 1, SECTOR) == BLOCK_OK);
    CHECK(disk.calls == 1 && disk.seen[0] == 0);
    CHECK(memcmp(out + 1, image, SECTOR) == 0);
    CHECK(out[0] == CANARY);
    check_canary(out + 1 + SECTOR, sizeof(out) - 1 - SECTOR);

    memset(out, CANARY, sizeof(out));
    CHECK(block_read(&dev, 2, 2, out + 1, sizeof(out) - 1) == BLOCK_OK);
    CHECK(disk.calls == 3 && disk.seen[1] == 2 && disk.seen[2] == 3);
    CHECK(memcmp(out + 1, image + 2 * SECTOR, 2 * SECTOR) == 0);
    CHECK(out[0] == CANARY);
    check_canary(out + 1 + 2 * SECTOR, 3);
}

static void test_reject_before_io(void)
{
    unsigned char out[2 * SECTOR];
    struct memory_disk disk = {.block_size = SECTOR};
    struct block_device dev = memory_device(&disk, SECTORS);
    memset(out, CANARY, sizeof(out));

    CHECK(block_read(NULL, 0, 1, out, sizeof(out)) == BLOCK_INVALID_ARGUMENT);
    CHECK(block_read(&dev, 0, 1, NULL, sizeof(out)) == BLOCK_INVALID_ARGUMENT);
    CHECK(block_read(&dev, 0, 0, out, sizeof(out)) == BLOCK_INVALID_ARGUMENT);
    CHECK(block_read(&dev, 0, 1, out, 0) == BLOCK_INVALID_ARGUMENT);
    CHECK(block_read(&dev, 0, 2, out, sizeof(out) - 1) == BLOCK_INVALID_ARGUMENT);

    CHECK(block_read(&dev, SECTORS, 1, out, sizeof(out)) == BLOCK_OUT_OF_RANGE);
    CHECK(block_read(&dev, SECTORS - 1, 2, out, sizeof(out)) == BLOCK_OUT_OF_RANGE);

    dev.block_count = UINT64_MAX;
    CHECK(block_read(&dev, UINT64_MAX, 1, out, sizeof(out)) == BLOCK_OUT_OF_RANGE);
    CHECK(block_read(&dev, UINT64_MAX - 1, 2, out, sizeof(out)) == BLOCK_OUT_OF_RANGE);
    const uint64_t excess = (uint64_t)(SIZE_MAX / SECTOR) + 1;
    CHECK(block_read(&dev, 0, excess, out, sizeof(out)) == BLOCK_INVALID_ARGUMENT);

    dev.block_count = 0;
    CHECK(block_read(&dev, 0, 1, out, sizeof(out)) == BLOCK_UNSUPPORTED);
    dev.block_count = SECTORS;
    dev.block_size = 0;
    CHECK(block_read(&dev, 0, 1, out, sizeof(out)) == BLOCK_UNSUPPORTED);
    dev = (struct block_device){0};
    CHECK(block_read(&dev, 0, 1, out, sizeof(out)) == BLOCK_UNAVAILABLE);

    CHECK(disk.calls == 0);
    check_canary(out, sizeof(out));
}

static void test_large_lba(void)
{
    static const unsigned char image[] = {11, 12, 13, 21, 22, 23};
    unsigned char out[sizeof(image)];
    struct memory_disk disk = {
        .image = image, .image_bytes = sizeof(image), .block_size = 3, .base_lba = UINT64_MAX - 2
    };
    const struct block_device dev = memory_device(&disk, UINT64_MAX);

    CHECK(block_read(&dev, UINT64_MAX - 2, 2, out, sizeof(out)) == BLOCK_OK);
    CHECK(disk.calls == 2 && disk.seen[0] == UINT64_MAX - 2 && disk.seen[1] == UINT64_MAX - 1);
    CHECK(memcmp(out, image, sizeof(out)) == 0);
}

static void test_read_failures(void)
{
    unsigned char image[SECTORS * SECTOR];
    unsigned char out[1 + 3 * SECTOR + 1];
    struct memory_disk disk = {
        .image = image, .image_bytes = sizeof(image), .block_size = SECTOR, .fail_lba = 2
    };
    const struct block_device dev = memory_device(&disk, SECTORS);
    const enum block_status failures[] = {BLOCK_IO_ERROR, BLOCK_TIMEOUT, BLOCK_UNAVAILABLE,
                                          BLOCK_UNSUPPORTED};
    fill_image(image, sizeof(image));

    for (size_t i = 0; i < sizeof(failures) / sizeof(failures[0]); ++i) {
        disk.calls = 0;
        disk.failure = failures[i];
        memset(out, CANARY, sizeof(out));

        CHECK(block_read(&dev, 1, 3, out + 1, 3 * SECTOR) == failures[i]);
        CHECK(disk.calls == 2 && disk.seen[0] == 1 && disk.seen[1] == 2);
        CHECK(memcmp(out + 1, image + SECTOR, SECTOR) == 0);
        CHECK(out[0] == CANARY);
        check_canary(out + 1 + SECTOR, sizeof(out) - 1 - SECTOR);
    }

    disk.calls = 0;
    --disk.image_bytes;
    memset(out, CANARY, sizeof(out));
    CHECK(block_read(&dev, SECTORS - 1, 1, out, SECTOR) == BLOCK_IO_ERROR);
    CHECK(disk.calls == 1 && disk.seen[0] == SECTORS - 1);
    check_canary(out, sizeof(out));
}

static enum block_status fixed_view(void *context, uint64_t lba, struct block_view *view)
{
    CHECK(lba == 0);
    *view = *(const struct block_view *)context;
    return BLOCK_OK;
}

static void test_invalid_views(void)
{
    const unsigned char image[SECTOR] = {0};
    unsigned char out[SECTOR];
    struct block_view views[] = {{NULL, SECTOR}, {image, SECTOR - 1}, {image, SECTOR + 1}};
    memset(out, CANARY, sizeof(out));

    for (size_t i = 0; i < sizeof(views) / sizeof(views[0]); ++i) {
        const struct block_device dev = {
            .block_size = SECTOR, .block_count = 1, .context = &views[i], .read_one = fixed_view
        };
        CHECK(block_read(&dev, 0, 1, out, sizeof(out)) == BLOCK_IO_ERROR);
        check_canary(out, sizeof(out));
    }
}

int main(void)
{
    test_reads();
    test_reject_before_io();
    test_large_lba();
    test_read_failures();
    test_invalid_views();
    puts("portable read-only block tests: PASS");
    return 0;
}
