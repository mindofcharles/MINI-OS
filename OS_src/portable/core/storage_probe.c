#include "boot.h"
#include "storage.h"

enum { SECTOR_BYTES = 512, GUARD = 0xa5 };

static unsigned char buffer[2 * SECTOR_BYTES + 2];

static const char *status_name(enum block_status status)
{
    switch (status) {
    case BLOCK_OK: return "ok";
    case BLOCK_INVALID_ARGUMENT: return "invalid";
    case BLOCK_OUT_OF_RANGE: return "range";
    case BLOCK_UNAVAILABLE: return "unavailable";
    case BLOCK_UNSUPPORTED: return "unsupported";
    case BLOCK_IO_ERROR: return "io-error";
    case BLOCK_TIMEOUT: return "timeout";
    }
    return "unknown";
}

static void sample(const struct block_device *dev, uint64_t lba, size_t count)
{
    const size_t bytes = count * SECTOR_BYTES;
    for (size_t i = 0; i < sizeof(buffer); ++i) {
        buffer[i] = GUARD;
    }
    const enum block_status status = block_read(dev, lba, count, buffer + 1, bytes);
    if (buffer[0] != GUARD) {
        boot_fail("storage destination underrun");
    }
    for (size_t i = bytes + 1; i < sizeof(buffer); ++i) {
        if (buffer[i] != GUARD) {
            boot_fail("storage destination overrun");
        }
    }
    boot_puts("MINI_OS_STORAGE: read ");
    boot_hex(lba);
    boot_puts(" ");
    boot_hex(count);
    boot_puts(" ");
    boot_puts(status_name(status));
    boot_puts(" ");
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 1; i <= bytes; ++i) {
        platform_putc(hex[buffer[i] >> 4]);
        platform_putc(hex[buffer[i] & 15]);
    }
    boot_puts("\n");
}

void storage_probe(const struct boot_info *info)
{
    const struct block_device *dev;
    const enum block_status status = platform_storage_open(info, &dev);
    boot_puts("MINI_OS_STORAGE: open ");
    boot_puts(status_name(status));
    boot_puts("\n");
    if (status != BLOCK_OK) {
        return;
    }
    if (!dev || dev->block_size != SECTOR_BYTES || dev->block_count < 4) {
        (void)platform_storage_close();
        boot_fail("storage probe geometry");
    }
    boot_puts("MINI_OS_STORAGE: blocks ");
    boot_hex(dev->block_count);
    boot_puts("\n");

    sample(dev, 0, 1);
    sample(dev, 1, 2);
    sample(dev, dev->block_count - 1, 1);
    sample(dev, dev->block_count, 1);
    /* Cross the ring boundary, also proving that a prior read error is not sticky. */
    sample(dev, 0, 1);

    boot_puts("MINI_OS_STORAGE: close ");
    boot_puts(status_name(platform_storage_close()));
    boot_puts("\n");
}
