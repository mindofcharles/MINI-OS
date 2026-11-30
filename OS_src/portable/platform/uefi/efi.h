#ifndef MINI_OS_PORTABLE_UEFI_ABI_H
#define MINI_OS_PORTABLE_UEFI_ABI_H

#include <stddef.h>
#include <stdint.h>

/* AArch64 subset of the UEFI tables. Unused slots retain their ABI offsets. */
typedef uint64_t efi_status;
typedef void *efi_handle;

#define EFI_SUCCESS UINT64_C(0)
#define EFI_LOAD_ERROR UINT64_C(0x8000000000000001)
#define EFI_INVALID_PARAMETER UINT64_C(0x8000000000000002)
#define EFI_SYSTEM_TABLE_SIGNATURE UINT64_C(0x5453595320494249)
#define EFI_BOOT_SERVICES_SIGNATURE UINT64_C(0x56524553544f4f42)

enum {
    EFI_ALLOCATE_ANY_PAGES = 0,
    EFI_ALLOCATE_MAX_ADDRESS = 1,
    EFI_ALLOCATE_ADDRESS = 2,
    EFI_LOADER_DATA = 2,
    EFI_GET_PROTOCOL = 2,
    EFI_FILE_MODE_READ = 1
};

struct efi_guid {
    uint32_t first;
    uint16_t second, third;
    uint8_t last[8];
};

struct efi_header {
    uint64_t signature;
    uint32_t revision, header_size, crc, reserved;
};

struct efi_text_output {
    void *reset;
    efi_status (*output_string)(struct efi_text_output *, const uint16_t *);
};

struct efi_boot_services {
    struct efi_header header;
    void *raise_tpl, *restore_tpl;
    efi_status (*allocate_pages)(uint32_t, uint32_t, size_t, uint64_t *);
    efi_status (*free_pages)(uint64_t, size_t);
    efi_status (*get_memory_map)(size_t *, void *, size_t *, size_t *, uint32_t *);
    void *pool_events_and_protocol_handlers[17];
    void *load_image, *start_image, *exit, *unload_image;
    efi_status (*exit_boot_services)(efi_handle, size_t);
    void *timing_and_driver_support[5];
    efi_status (*open_protocol)(efi_handle, const struct efi_guid *, void **, efi_handle,
                                efi_handle, uint32_t);
};

struct efi_config_table {
    struct efi_guid guid;
    void *table;
};

struct efi_system_table {
    struct efi_header header;
    const uint16_t *firmware_vendor;
    uint32_t firmware_revision;
    efi_handle input_handle;
    void *con_in;
    efi_handle output_handle;
    struct efi_text_output *con_out;
    efi_handle error_handle;
    struct efi_text_output *std_err;
    void *runtime_services;
    struct efi_boot_services *boot_services;
    size_t config_count;
    const struct efi_config_table *config;
};

struct efi_loaded_image {
    uint32_t revision;
    efi_handle parent;
    struct efi_system_table *system;
    efi_handle device;
};

struct efi_file {
    uint64_t revision;
    efi_status (*open)(struct efi_file *, struct efi_file **, const uint16_t *, uint64_t, uint64_t);
    efi_status (*close)(struct efi_file *);
    void *delete_file;
    efi_status (*read)(struct efi_file *, size_t *, void *);
};

struct efi_fs {
    uint64_t revision;
    efi_status (*open_volume)(struct efi_fs *, struct efi_file **);
};

_Static_assert(sizeof(void *) == 8 && sizeof(size_t) == 8 && sizeof(struct efi_guid) == 16,
               "AArch64 UEFI bindings");
_Static_assert(offsetof(struct efi_boot_services, get_memory_map) == 56 &&
               offsetof(struct efi_boot_services, exit_boot_services) == 232 &&
               offsetof(struct efi_boot_services, open_protocol) == 280,
               "UEFI boot services layout");
_Static_assert(offsetof(struct efi_system_table, con_out) == 64 &&
               offsetof(struct efi_system_table, boot_services) == 96 &&
               offsetof(struct efi_system_table, config) == 112 &&
               offsetof(struct efi_loaded_image, device) == 24 &&
               offsetof(struct efi_file, read) == 32, "UEFI protocol layout");

/* NULL on success, otherwise a diagnostic. Destination is already owned. */
const char *efi_read_kernel(struct efi_boot_services *boot, efi_handle image,
                            unsigned char *destination);

#endif
