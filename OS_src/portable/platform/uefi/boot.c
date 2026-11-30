#include "aarch64_boot.h"
#include "boot_endian.h"
#include "boot_sources.h"
#include "efi_memory.h"
#include "efi.h"
#include "../virt/layout.h"

enum { EXIT_ATTEMPTS = 2, CONFIG_LIMIT = 128, SERIAL_POLL_LIMIT = 100000 };

_Static_assert(ARM_KERNEL_BASE % EFI_MAP_PAGE_BYTES == 0 &&
               ARM_KERNEL_LIMIT % EFI_MAP_PAGE_BYTES == 0 &&
               ARM_KERNEL_BASE >= VIRT_RAM_BASE && ARM_KERNEL_LIMIT <= VIRT_BOOT_READ_END &&
               ARM_KERNEL_LIMIT > ARM_KERNEL_BASE && ARM_PAYLOAD_MAX >= AARCH64_DISK_ENTRY_OFFSET + 4 &&
               ARM_PAYLOAD_MAX <= ARM_KERNEL_LIMIT - ARM_KERNEL_BASE, "UEFI kernel link window");
_Static_assert((int)EFI_MAP_PAGE_BYTES == (int)AARCH64_BOOT_PAGE_BYTES, "boot page size");

struct memory_map {
    _Alignas(8) unsigned char data[EFI_MAP_BYTE_LIMIT];
    size_t bytes, key, stride;
    uint32_t version;
};

struct allocations {
    struct boot_range kernel, dto, record;
#ifdef PORTABLE_UEFI_BUSY_TEST
    struct boot_range occupied;
#endif
};

static struct memory_map map;
static struct boot_info handoff;
static struct boot_ranges live, dtb_reservations;
static const char prefix[] = "MINI_OS_ARM_UEFI: ";
static const struct efi_guid fdt_table = {
    0xb1b621d5, 0xf19c, 0x41a5, {0x83, 0x0b, 0xd9, 0x15, 0x2c, 0x69, 0xaa, 0xe0}
};

_Noreturn void efi_enter_kernel(uint64_t entry, uint64_t record, uint64_t dtb, uint64_t dtb_span,
                                uint64_t kernel, uint64_t kernel_limit);

static void console(struct efi_text_output *out, const char *text)
{
    uint16_t wide[80];
    size_t length = 0;
    if (!out || !out->output_string) {
        return;
    }
    while (length < 79 && text[length] != 0) {
        wide[length] = (unsigned char)text[length];
        ++length;
    }
    wide[length] = 0;
    (void)out->output_string(out, wide);
}

static volatile uint32_t *uart(unsigned int offset)
{
    return (volatile uint32_t *)(uintptr_t)(VIRT_PL011_BASE + offset);
}

static void native(const char *text)
{
    while (*text != 0) {
        for (unsigned int i = 0; i < SERIAL_POLL_LIMIT; ++i) {
            if ((*uart(0x18) & 0x20) == 0) {
                *uart(0) = (unsigned char)*text;
                break;
            }
        }
        ++text;
    }
}

static void native_line(const char *text)
{
    native(prefix);
    native(text);
    native("\r\n");
}

_Noreturn static void fatal_exit(const char *reason)
{
    __asm__ volatile("msr daifset, #0xf" ::: "memory");
    native(prefix);
    native("failed: ");
    native(reason);
    native("\r\n");
    for (;;) {
        __asm__ volatile("wfi");
    }
}

static bool guid_equal(const struct efi_guid *a, const struct efi_guid *b)
{
    const unsigned char *left = (const unsigned char *)a;
    const unsigned char *right = (const unsigned char *)b;
    for (size_t i = 0; i < sizeof(*a); ++i) {
        if (left[i] != right[i]) {
            return false;
        }
    }
    return true;
}

static bool read_map(struct efi_boot_services *boot)
{
    map.bytes = sizeof(map.data);
    return boot->get_memory_map(&map.bytes, map.data, &map.key, &map.stride, &map.version) == EFI_SUCCESS;
}

static bool source_readable(uint64_t address, uint64_t bytes)
{
    return address >= VIRT_RAM_BASE && address < VIRT_UEFI_RAM_END &&
           bytes <= VIRT_UEFI_RAM_END - address &&
           efi_memory_dtb_backed(map.data, map.bytes, map.stride, map.version, address, bytes);
}

static uint32_t big32(const unsigned char *bytes)
{
    return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) |
           ((uint32_t)bytes[2] << 8) | bytes[3];
}

static const char *read_dtb(struct efi_system_table *system, struct boot_range *dtb)
{
    uint64_t address = 0;
    if (!system->config || system->config_count == 0 || system->config_count > CONFIG_LIMIT) {
        return "DTB unavailable";
    }
    for (size_t i = 0; i < system->config_count; ++i) {
        const struct efi_config_table *entry = &system->config[i];
        if (guid_equal(&entry->guid, &fdt_table)) {
            if (address != 0 || !entry->table) {
                return "DTB configuration";
            }
            address = (uintptr_t)entry->table;
        }
    }
    if (address == 0) {
        return "DTB unavailable";
    }
    if (address % 8 != 0 || !read_map(system->boot_services) ||
        !source_readable(address, AARCH64_BOOT_DTB_MIN_BYTES)) {
        return "DTB source";
    }
    const unsigned char *source = (const unsigned char *)(uintptr_t)address;
    const size_t bytes = big32(source + 4);
    if (bytes < AARCH64_BOOT_DTB_MIN_BYTES || bytes > AARCH64_BOOT_DTB_MAX_BYTES) {
        return "DTB size";
    }
    if (!source_readable(address, bytes) || !virt_fdt_reservations(&dtb_reservations, source, bytes)) {
        return "DTB format";
    }
    *dtb = (struct boot_range){address, address + bytes};
    return NULL;
}

static bool allocate(struct efi_boot_services *boot, struct boot_range *range,
                     uint32_t method, uint64_t address, size_t pages)
{
    if (boot->allocate_pages(method, EFI_LOADER_DATA, pages, &address) != EFI_SUCCESS) {
        return false;
    }
    if (address % EFI_MAP_PAGE_BYTES != 0 || pages > (UINT64_MAX - address) / EFI_MAP_PAGE_BYTES) {
        (void)boot->free_pages(address, pages);
        return false;
    }
    *range = (struct boot_range){address, address + pages * EFI_MAP_PAGE_BYTES};
    return true;
}

static void release(struct efi_boot_services *boot, struct boot_range range)
{
    if (range.begin < range.end) {
        (void)boot->free_pages(range.begin, (size_t)((range.end - range.begin) / EFI_MAP_PAGE_BYTES));
    }
}

static bool disjoint(struct boot_range a, struct boot_range b)
{
    return a.end <= b.begin || b.end <= a.begin;
}

static bool allowed(struct boot_range range)
{
    for (size_t i = 0; i < dtb_reservations.count; ++i) {
        if (!disjoint(range, dtb_reservations.items[i])) {
            return false;
        }
    }
    return true;
}

static bool keep_low(struct boot_range range, struct boot_range image, struct boot_range dtb_source)
{
    return range.begin >= VIRT_RAM_BASE && range.end <= VIRT_BOOT_READ_END &&
           disjoint(range, image) && disjoint(range, dtb_source) && allowed(range);
}

static bool write_handoff(struct allocations mem, struct boot_range dtb)
{
    if (!efi_memory_read(&handoff, map.data, map.bytes, map.stride, map.version, &live)) {
        return false;
    }
    for (size_t i = 0; i < dtb_reservations.count; ++i) {
        const struct boot_range cut = dtb_reservations.items[i];
        if (!boot_range_add(&handoff.reserved, cut.begin, cut.end)) {
            return false;
        }
    }
    return aarch64_boot_record_write((unsigned char *)(uintptr_t)mem.record.begin,
                                      AARCH64_BOOT_PAGE_BYTES, mem.record.begin, &handoff, dtb);
}

#ifdef PORTABLE_UEFI_STALE_TEST
static void native_hex(uint64_t value)
{
    char digit[2] = {0, 0};
    for (unsigned int shift = 64; shift != 0;) {
        shift -= 4;
        digit[0] = "0123456789abcdef"[(value >> shift) & 15];
        native(digit);
    }
}

static void trace_accepted_map(void)
{
    for (size_t n = 0; n < map.bytes; n += map.stride) {
        const unsigned char *descriptor = map.data + n;
        native("MINI_OS_ARM_EFI_MAP: ");
        native_hex(boot_le32(descriptor));
        native(" ");
        native_hex(boot_le64(descriptor + 8));
        native(" ");
        native_hex(boot_le64(descriptor + 24));
        native(" ");
        native_hex(boot_le64(descriptor + 32));
        native("\r\n");
    }
    for (size_t i = 0; i < dtb_reservations.count; ++i) {
        native("MINI_OS_ARM_DTB_RESERVED: ");
        native_hex(dtb_reservations.items[i].begin);
        native(" ");
        native_hex(dtb_reservations.items[i].end);
        native("\r\n");
    }
}
#endif

efi_status efi_main(efi_handle image, struct efi_system_table *system)
{
    if (!image || !system || system->header.signature != EFI_SYSTEM_TABLE_SIGNATURE ||
        system->header.header_size < sizeof(*system) || !system->boot_services) {
        return EFI_LOAD_ERROR;
    }
    struct efi_boot_services *boot = system->boot_services;
    if (boot->header.signature != EFI_BOOT_SERVICES_SIGNATURE || boot->header.header_size < sizeof(*boot) ||
        !boot->allocate_pages || !boot->free_pages || !boot->get_memory_map ||
        !boot->open_protocol || !boot->exit_boot_services) {
        return EFI_LOAD_ERROR;
    }
    uint64_t level;
    __asm__ volatile("mrs %0, CurrentEL" : "=r"(level));
    struct allocations mem = {0};
    const char *error = "CPU mode";
    if (level != 4) {
        goto fail;
    }

    live.count = 0;
    dtb_reservations.count = 0;
    struct boot_range source;
    error = read_dtb(system, &source);
    if (error) {
        goto fail;
    }
    const struct boot_range image_window = {ARM_KERNEL_BASE, ARM_KERNEL_LIMIT};
    const size_t image_pages = (ARM_KERNEL_LIMIT - ARM_KERNEL_BASE) / EFI_MAP_PAGE_BYTES;
    error = "kernel allocation";
#ifdef PORTABLE_UEFI_BUSY_TEST
    if (!allocate(boot, &mem.occupied, EFI_ALLOCATE_ADDRESS, ARM_KERNEL_BASE, image_pages)) {
        error = "kernel allocation control";
        goto fail;
    }
#endif
    if (!disjoint(image_window, source) || !allowed(image_window) ||
        !allocate(boot, &mem.kernel, EFI_ALLOCATE_ADDRESS, ARM_KERNEL_BASE, image_pages) ||
        mem.kernel.begin != ARM_KERNEL_BASE) {
        goto fail;
    }

    error = "handoff allocation";
    const size_t dtb_bytes = (size_t)(source.end - source.begin);
    const size_t dtb_pages = (dtb_bytes + EFI_MAP_PAGE_BYTES - 1) / EFI_MAP_PAGE_BYTES;
    if (!allocate(boot, &mem.dto, EFI_ALLOCATE_MAX_ADDRESS, VIRT_BOOT_READ_END - 1, dtb_pages) ||
        !keep_low(mem.dto, mem.kernel, source) ||
        !allocate(boot, &mem.record, EFI_ALLOCATE_MAX_ADDRESS, VIRT_BOOT_READ_END - 1, 1) ||
        !keep_low(mem.record, mem.kernel, source) || !disjoint(mem.record, mem.dto) ||
        !boot_range_add(&live, mem.kernel.begin, mem.kernel.end) ||
        !boot_range_add(&live, mem.dto.begin, mem.dto.end) ||
        !boot_range_add(&live, mem.record.begin, mem.record.end)) {
        goto fail;
    }
    unsigned char *to = (unsigned char *)(uintptr_t)mem.dto.begin;
    const unsigned char *from = (const unsigned char *)(uintptr_t)source.begin;
    for (size_t i = 0; i < dtb_bytes; ++i) {
        to[i] = from[i];
    }
    const struct boot_range dtb = {mem.dto.begin, mem.dto.begin + dtb_bytes};

    error = efi_read_kernel(boot, image, (unsigned char *)(uintptr_t)ARM_KERNEL_BASE);
    if (error) {
        goto fail;
    }
    if (!read_map(boot) || !write_handoff(mem, dtb)) {
        error = "memory handoff";
        goto fail;
    }
#ifdef PORTABLE_UEFI_STALE_TEST
    uint64_t spare = 0;
    if (boot->allocate_pages(EFI_ALLOCATE_ANY_PAGES, EFI_LOADER_DATA, 1, &spare) != EFI_SUCCESS) {
        error = "MapKey control";
        goto fail;
    }
#endif

    /* A failed first ExitBootServices can leave firmware partially shut down.
     * From here, never call a protocol or return to the firmware boot manager. */
    for (unsigned int attempt = 0; attempt < EXIT_ATTEMPTS; ++attempt) {
        const efi_status result = boot->exit_boot_services(image, map.key);
        if (result == EFI_SUCCESS) {
            __asm__ volatile("msr daifset, #0xf" ::: "memory");
            native_line("boot services exited");
#ifdef PORTABLE_UEFI_STALE_TEST
            trace_accepted_map();
#endif
            for (unsigned int i = 0; i < SERIAL_POLL_LIMIT && (*uart(0x18) & 8) != 0; ++i) {
                /* Drain the final line before the kernel reinitializes PL011. */
            }
            efi_enter_kernel(ARM_KERNEL_BASE + AARCH64_DISK_ENTRY_OFFSET, mem.record.begin,
                             mem.dto.begin, mem.dto.end - mem.dto.begin, mem.kernel.begin, mem.kernel.end);
        }
        if (result != EFI_INVALID_PARAMETER || attempt + 1 == EXIT_ATTEMPTS) {
            fatal_exit("ExitBootServices");
        }
        native_line("retrying stale MapKey");
        if (!read_map(boot) || !write_handoff(mem, dtb)) {
            fatal_exit("memory handoff retry");
        }
    }
    fatal_exit("ExitBootServices");

fail:
    console(system->con_out, prefix);
    console(system->con_out, "failed: ");
    console(system->con_out, error);
    console(system->con_out, "\r\n");
    release(boot, mem.record);
    release(boot, mem.dto);
    release(boot, mem.kernel);
#ifdef PORTABLE_UEFI_BUSY_TEST
    release(boot, mem.occupied);
#endif
    return EFI_LOAD_ERROR;
}
