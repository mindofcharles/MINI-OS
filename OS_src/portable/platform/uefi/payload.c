#include "aarch64_boot.h"
#include "boot_endian.h"
#include "efi.h"

enum {
    PAYLOAD_HEADER_BYTES = 12,
    PAYLOAD_MAGIC = 0x314d5241 /* ARM1 */
};

static const struct efi_guid loaded_image_protocol = {
    0x5b1b31a1, 0x9562, 0x11d2, {0x8e, 0x3f, 0, 0xa0, 0xc9, 0x69, 0x72, 0x3b}
};
static const struct efi_guid simple_fs_protocol = {
    0x964e5b22, 0x6459, 0x11d2, {0x8e, 0x39, 0, 0xa0, 0xc9, 0x69, 0x72, 0x3b}
};

static bool read_exact(struct efi_file *file, unsigned char *destination, size_t remaining)
{
    while (remaining != 0) {
        size_t bytes = remaining;
        if (file->read(file, &bytes, destination) != EFI_SUCCESS || bytes == 0 || bytes > remaining) {
            return false;
        }
        remaining -= bytes;
        destination += bytes;
    }
    return true;
}

static uint32_t payload_crc(const unsigned char *bytes, size_t size)
{
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < size; ++i) {
        crc ^= bytes[i];
        for (unsigned int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ ((crc & 1) != 0 ? UINT32_C(0xedb88320) : 0);
        }
    }
    return ~crc;
}

static const char *read_payload(struct efi_file *file, unsigned char *destination)
{
    unsigned char header[PAYLOAD_HEADER_BYTES];
    if (!read_exact(file, header, sizeof(header)) || boot_le32(header) != PAYLOAD_MAGIC) {
        return "kernel header";
    }
    const uint32_t bytes = boot_le32(header + 4);
    if (bytes < AARCH64_DISK_ENTRY_OFFSET + 4 || bytes > ARM_PAYLOAD_MAX) {
        return "kernel length";
    }
    unsigned char extra;
    size_t trailing = 1;
    if (!read_exact(file, destination, bytes) ||
        file->read(file, &trailing, &extra) != EFI_SUCCESS || trailing != 0) {
        return "kernel read";
    }
    return payload_crc(destination, bytes) == boot_le32(header + 8) ? NULL : "kernel checksum";
}

const char *efi_read_kernel(struct efi_boot_services *boot, efi_handle image,
                            unsigned char *destination)
{
    void *interface = NULL;
    if (boot->open_protocol(image, &loaded_image_protocol, &interface, image, NULL,
                            EFI_GET_PROTOCOL) != EFI_SUCCESS || !interface) {
        return "boot source";
    }
    const efi_handle device = ((const struct efi_loaded_image *)interface)->device;
    if (!device || boot->open_protocol(device, &simple_fs_protocol, &interface, image, NULL,
                                       EFI_GET_PROTOCOL) != EFI_SUCCESS || !interface) {
        return "boot volume";
    }
    struct efi_fs *fs = interface;
    struct efi_file *root = NULL;
    if (!fs->open_volume || fs->open_volume(fs, &root) != EFI_SUCCESS || !root) {
        return "boot volume";
    }
    if (!root->open || !root->close) {
        if (root->close) {
            (void)root->close(root);
        }
        return "boot volume";
    }

    const char *error = "kernel file";
    struct efi_file *file = NULL;
    static const uint16_t path[] = u"\\EFI\\MINIOS\\KERNEL.BIN";
    if (root->open(root, &file, path, EFI_FILE_MODE_READ, 0) == EFI_SUCCESS && file) {
        error = file->read && file->close ? read_payload(file, destination) : "kernel file protocol";
        if (file->close && file->close(file) != EFI_SUCCESS && !error) {
            error = "kernel close";
        }
    }
    if (root->close(root) != EFI_SUCCESS && !error) {
        error = "boot volume close";
    }
    return error;
}
