#include "virtio_blk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "portable VirtIO block test line %d: %s\n", __LINE__, #condition); \
    exit(1); \
} } while (0)

enum { SECTOR = 512, USED_BYTES = SECTOR + 1, COMMON = 0, DEVICE = 0x2000, NOTIFY = 0x3000 };

struct pci_fixture { uint32_t words[64]; unsigned int reads; };

static uint32_t config_read(void *context, unsigned int offset)
{
    struct pci_fixture *config = context;
    CHECK(offset < sizeof(config->words) && offset % 4 == 0);
    CHECK(++config->reads <= 64);
    return config->words[offset / 4];
}

static void cap(struct pci_fixture *config, unsigned int at, unsigned int next, unsigned int type,
                uint32_t offset)
{
    const unsigned int bytes = type == 2 ? 20 : 16;
    config->words[at / 4] = 9 | (next << 8) | (bytes << 16) | (type << 24);
    config->words[(at + 4) / 4] = 4;
    config->words[(at + 8) / 4] = offset;
    config->words[(at + 12) / 4] = 4096;
    if (type == 2) {
        config->words[(at + 16) / 4] = 4;
    }
}

static void test_pci(void)
{
    struct pci_fixture config = {0};
    config.words[0] = UINT32_C(0x10421af4);
    config.words[1] = 1u << 20;
    config.words[0x20 / 4] = 0x400c;
    config.words[0x24 / 4] = 0x80;
    config.words[0x34 / 4] = 0x40;
    cap(&config, 0x40, 0x50, 1, COMMON);
    cap(&config, 0x50, 0x68, 2, NOTIFY);
    cap(&config, 0x68, 0x78, 4, DEVICE);
    config.words[0x78 / 4] = 0x11;  /* An unrelated capability. */
    config.words[0xfc / 4] = 0x01100009;  /* A malformed vendor header, normally unreachable. */

    struct virtio_pci_layout layout;
    CHECK(virtio_pci_discover(&layout, config_read, &config) == BLOCK_OK);
    CHECK(layout.bar == UINT64_C(0x8000004000) && layout.notify_multiplier == 4);
    CHECK(layout.common.offset == COMMON && layout.device.offset == DEVICE && layout.notify.offset == NOTIFY);

    const struct { unsigned int offset; uint32_t word; } broken[] = {
        {0, 0x10011af4}, {4, 0}, {0x0c, 1u << 16}, {0x20, 0x4001}, {0x20, 0x500c},
        {0x34, 0x20}, {0x34, 0x41}, {0x34, 0x40ff}, /* Invalid or unaligned pointers. */
        {0x40, 0x01103c09}, {0x40, 0x01104009}, {0x40, 0x01104409}, /* Backward, cycle, overlap. */
        {0x40, 0x01ff5009}, {0x44, 5}, {0x48, 0x4000}, {0x48, 4}, {0x4c, 55},
        {0x50, 0x02106809}, {0x58, COMMON}, {0x5c, 4097}, {0x5c, 1},
        {0x68, 0x01107809}, {0x68, 0x0410fc09}, {0x74, 7}
    };
    for (size_t i = 0; i < sizeof(broken) / sizeof(broken[0]); ++i) {
        struct pci_fixture damaged = config;
        damaged.reads = 0;
        damaged.words[broken[i].offset / 4] = broken[i].word;
        CHECK(virtio_pci_discover(&layout, config_read, &damaged) == BLOCK_UNSUPPORTED);
        CHECK(layout.bar == 0 && layout.common.bytes == 0);
    }
    struct pci_fixture top = config;
    top.reads = 0;
    top.words[0x20 / 4] = 0xffffc00c;
    top.words[0x24 / 4] = UINT32_MAX;
    CHECK(virtio_pci_discover(&layout, config_read, &top) == BLOCK_UNSUPPORTED);
    CHECK(virtio_pci_discover(&layout, NULL, &config) == BLOCK_INVALID_ARGUMENT && layout.bar == 0);
    config.words[0] = UINT32_MAX;
    config.reads = 0;
    CHECK(virtio_pci_discover(&layout, config_read, &config) == BLOCK_UNAVAILABLE && config.reads == 1);
}

enum reply {
    GOOD, DELAYED, IOERR, SHORT_IOERR, BAD_ID, BAD_INDEX, SHORT_OK, LONG_USED, ZERO_USED,
    NO_STATUS, BAD_STATUS, NEEDS_RESET, RECONFIGURE, NO_REPLY
};

enum phase { IDLE, DESCRIPTORS_FENCED, INDEX_FENCED, WAITING, COMPLETED };

struct model {
    struct virtio_blk_dma *dma;
    uint64_t base, capacity, addresses[3];
    uint32_t features[2], accepted[2], block_size;
    unsigned int device_select, driver_select, address_parts, address_writes, resets, kicks, generation;
    unsigned int geometry_reads, reset_reads, reset_delay, changing_geometry;
    uint16_t cursor, max_queue, queue_size, notify_delta;
    uint8_t status;
    enum phase phase;
    enum reply reply;
    bool master, queue_enabled, queue_fenced, refuse_features, refuse_reset, resetting;
    bool refuse_enable, refuse_disable, refuse_dma, refuse_queue_size;
};

static const struct virtio_pci_layout good_layout = {
    UINT64_C(0xfe000000), {COMMON, 4096}, {DEVICE, 4096}, {NOTIFY, 4096}, 4
};
static const struct virtio_blk_limits limits = {3, 5};

static struct model new_model(void)
{
    return (struct model){
        .base = UINT64_C(0x1000001000), .capacity = UINT64_C(0x100000010),
        .features = {0xffffffff, 0xffffffff}, .block_size = SECTOR,
        .max_queue = 256, .notify_delta = 3, .status = 15, .master = true
    };
}

static unsigned char disk_byte(uint64_t sector, size_t index)
{
    return (unsigned char)(sector ^ (sector >> 32) ^ index ^ (index >> 4));
}

static void complete(struct model *m)
{
    CHECK(m->phase == WAITING && m->master);
    if (m->reply == NO_REPLY || m->reply == NEEDS_RESET) {
        if (m->reply == NEEDS_RESET) {
            m->status |= 64;
        }
        return;
    }

    struct virtio_blk_dma *a = m->dma;
    const unsigned int slot = m->cursor % 4;
    const uint64_t sector = a->request.sector;
    const bool error = m->reply == IOERR || m->reply == SHORT_IOERR;
    if (!error) {
        for (size_t i = 0; i < sizeof(a->data); ++i) {
            a->data[i] = disk_byte(sector, i);
        }
    }
    if (m->reply != NO_STATUS) {
        a->status = error ? 1 : m->reply == BAD_STATUS ? 2 : 0;
    }
    a->used.ring[slot].id = m->reply == BAD_ID ? 1 : 0;
    a->used.ring[slot].length = m->reply == ZERO_USED ? 0 : m->reply == LONG_USED ? USED_BYTES + 1 :
        m->reply == SHORT_OK ? USED_BYTES - 1 : m->reply == SHORT_IOERR ? 1 : USED_BYTES;
    if (m->reply == RECONFIGURE) {
        ++m->generation;
    }
    a->used.idx = (uint16_t)(m->cursor + (m->reply == BAD_INDEX ? 2 : 1));
    m->phase = COMPLETED;
}

static void finish_reset(struct model *m)
{
    m->resetting = false;
    m->status = 0;
    m->phase = IDLE;
    m->cursor = 0;
    m->queue_enabled = m->queue_fenced = false;
    m->queue_size = m->address_parts = 0;
    memset(m->addresses, 0, sizeof(m->addresses));
}

static uint32_t reg_read(void *context, uint32_t off, unsigned int width)
{
    struct model *m = context;
    switch (off) {
    case 4:
        CHECK(width == 4 && m->status == 3);
        return m->features[m->device_select];
    case 18:
        CHECK(width == 2 && m->status == 11);
        return 1;
    case 20:
        CHECK(width == 1);
        if (m->resetting) {
            ++m->reset_reads;
            if (!m->refuse_reset && m->reset_reads > m->reset_delay) {
                finish_reset(m);
            }
        }
        if (m->phase == WAITING && m->reply == DELAYED) {
            complete(m);
        }
        return m->status;
    case 21:
        CHECK(width == 1);
        return (uint8_t)m->generation;
    case 24:
        CHECK(width == 2);
        return m->queue_size != 0 ? m->queue_size : m->max_queue;
    case 28:
        CHECK(width == 2);
        return m->queue_enabled;
    case 30:
        CHECK(width == 2);
        return m->notify_delta;
    case DEVICE:
        CHECK(width == 4 && m->status == 11);
        ++m->geometry_reads;
        return (uint32_t)m->capacity;
    case DEVICE + 4:
        CHECK(width == 4 && m->status == 11);
        if (m->changing_geometry != 0) {
            --m->changing_geometry;
            ++m->generation;
        }
        return (uint32_t)(m->capacity >> 32);
    case DEVICE + 20:
        CHECK(width == 4 && (m->accepted[0] & 64) != 0);
        return m->block_size;
    }
    CHECK(false);
    return 0;
}

static void reg_write(void *context, uint32_t off, unsigned int width, uint32_t value)
{
    struct model *m = context;
    if (off == NOTIFY + (uint32_t)m->notify_delta * 4) {
        CHECK(width == 2 && value == 0 && m->phase == INDEX_FENCED && m->status == 15);
        ++m->kicks;
        m->phase = WAITING;
        if (m->reply != DELAYED) {
            complete(m);
        }
        return;
    }
    if (off >= 32 && off <= 52) {
        const unsigned int part = (off - 32) / 4;
        CHECK(width == 4 && off % 4 == 0 && !m->queue_enabled && !m->master);
        CHECK((m->address_parts & (1u << part)) == 0);
        m->address_parts |= 1u << part;
        ++m->address_writes;
        m->addresses[part / 2] |= (uint64_t)value << (32 * (part % 2));
        return;
    }
    switch (off) {
    case 0:
        CHECK(width == 4 && value < 2 && m->status == 3);
        m->device_select = value;
        return;
    case 8:
        CHECK(width == 4 && value < 2 && m->status == 3);
        m->driver_select = value;
        return;
    case 12:
        CHECK(width == 4 && m->status == 3 && (value & ~m->features[m->driver_select]) == 0);
        m->accepted[m->driver_select] = value;
        return;
    case 20:
        CHECK(width == 1);
        if (value == 0) {
            CHECK(!m->master);
            ++m->resets;
            m->reset_reads = 0;
            m->resetting = true;
            return;
        }
        if (!(value & 128)) {
            CHECK((value == 1 && m->status == 0) || (value == 3 && m->status == 1) ||
                  (value == 11 && m->status == 3) || (value == 15 && m->status == 11));
            if (value == 11) {
                CHECK(m->accepted[0] == (m->features[0] & 96) && m->accepted[1] == 1);
                if (m->refuse_features) {
                    value = 3;
                }
            }
            if (value == 15) {
                CHECK(m->master && m->queue_enabled);
            }
        }
        m->status = (uint8_t)value;
        return;
    case 22:
        CHECK(width == 2 && value == 0 && m->status == 11);
        return;
    case 24:
        CHECK(width == 2 && value == 4 && !m->queue_enabled);
        if (!m->refuse_queue_size) {
            m->queue_size = (uint16_t)value;
        }
        return;
    case 28:
        CHECK(width == 2 && value == 1 && m->queue_fenced && !m->master);
        CHECK(m->addresses[0] == m->base + offsetof(struct virtio_blk_dma, descriptors));
        CHECK(m->addresses[1] == m->base + offsetof(struct virtio_blk_dma, avail));
        CHECK(m->addresses[2] == m->base + offsetof(struct virtio_blk_dma, used));
        m->queue_enabled = true;
        return;
    }
    CHECK(false);
}

static bool set_master(void *context, bool enabled)
{
    struct model *m = context;
    if (enabled) {
        CHECK(m->queue_enabled && m->status == 11);
    }
    if (enabled ? m->refuse_enable : m->refuse_disable) {
        return false;
    }
    m->master = enabled;
    return true;
}

static bool translate(void *context, const void *p, size_t bytes, uint64_t *address)
{
    const struct model *m = context;
    CHECK(p == m->dma && bytes == sizeof(*m->dma) && !m->master && !m->queue_enabled);
    *address = m->base;
    return !m->refuse_dma;
}

static void order(void *context)
{
    struct model *m = context;
    if (!m->queue_enabled || !m->master || m->status != 15) {
        if (!m->queue_enabled && m->status == 11) {
            CHECK(m->queue_size == 4 && m->address_parts == 0x3f);
            CHECK(m->dma->avail.flags == 1 && m->dma->avail.idx == 0 && m->dma->used.idx == 0);
            m->queue_fenced = true;
        }
        return;
    }
    const struct virtio_blk_dma *a = m->dma;
    if (m->phase == IDLE) {
        CHECK(a->avail.idx == m->cursor && a->avail.ring[m->cursor % 4] == 0);
        CHECK(a->request.type == 0 && a->request.reserved == 0 && a->request.sector < m->capacity);
        CHECK(a->status == 0xff);
        CHECK(a->descriptors[0].address == m->base + offsetof(struct virtio_blk_dma, request) &&
              a->descriptors[0].length == 16 && a->descriptors[0].flags == 1 && a->descriptors[0].next == 1);
        CHECK(a->descriptors[1].address == m->base + offsetof(struct virtio_blk_dma, data) &&
              a->descriptors[1].length == SECTOR && a->descriptors[1].flags == 3 && a->descriptors[1].next == 2);
        CHECK(a->descriptors[2].address == m->base + offsetof(struct virtio_blk_dma, status) &&
              a->descriptors[2].length == 1 && a->descriptors[2].flags == 2);
        m->phase = DESCRIPTORS_FENCED;
    } else if (m->phase == DESCRIPTORS_FENCED) {
        CHECK(a->avail.idx == (uint16_t)(m->cursor + 1));
        m->phase = INDEX_FENCED;
        if (a->used.flags & 1) {
            m->phase = WAITING;
            complete(m);
        }
    } else {
        CHECK(m->phase == COMPLETED);
        ++m->cursor;
        m->phase = IDLE;
    }
}

static enum block_status start(struct virtio_blk *blk, struct model *m, const struct virtio_pci_layout *layout)
{
    m->dma = &blk->dma;
    const struct virtio_blk_io io = {m, reg_read, reg_write, set_master, translate, order};
    return virtio_blk_init(blk, layout, io, limits);
}

static void check_bytes(const unsigned char *out, uint64_t sector)
{
    for (size_t i = 0; i < SECTOR; ++i) {
        CHECK(out[i] == disk_byte(sector, i));
    }
}

static void check_canary(const unsigned char *out)
{
    for (size_t i = 0; i < SECTOR; ++i) {
        CHECK(out[i] == 0xa5);
    }
}

static void test_init(void)
{
    for (unsigned int i = 0; i < 14; ++i) {
        struct virtio_blk blk = {0};
        struct model m = new_model();
        struct virtio_pci_layout layout = good_layout;
        enum block_status want = BLOCK_UNSUPPORTED;
        switch (i) {
        case 0: m.features[0] &= ~32u; break;
        case 1: m.features[1] &= ~1u; break;
        case 2: m.refuse_features = true; break;
        case 3: m.block_size = 4096; break;
        case 4: m.capacity = 0; break;
        case 5: m.max_queue = 2; break;
        case 6: m.notify_delta = UINT16_MAX; layout.notify_multiplier = UINT32_MAX; break;
        case 7: m.notify_delta = 1; layout.notify_multiplier = 1; break;
        case 8: m.base |= 1; break;
        case 9: m.base = UINT64_MAX - 15; break;
        case 10: m.refuse_dma = true; break;
        case 11: m.refuse_enable = true; want = BLOCK_IO_ERROR; break;
        case 12: m.changing_geometry = 30; want = BLOCK_IO_ERROR; break;
        case 13: m.refuse_queue_size = true; want = BLOCK_IO_ERROR; break;
        }
        CHECK(start(&blk, &m, &layout) == want);
        CHECK(blk.state == VIRTIO_BLK_STOPPED && !m.master && m.status == 0 && m.resets == 2 && m.kicks == 0);
        CHECK(blk.device.read_one == NULL);
        if (i == 12) {
            CHECK(m.geometry_reads == 8);
        }
        if (i == 13) {
            CHECK(m.address_writes == 0);
        }
    }
    struct virtio_blk blk = {0};
    struct model m = new_model();
    m.refuse_reset = true;
    blk.dma.data[0] = 0xa5;
    CHECK(start(&blk, &m, &good_layout) == BLOCK_TIMEOUT);
    CHECK(m.resets == 1 && m.reset_reads == limits.reset_polls && m.kicks == 0);
    CHECK(blk.state == VIRTIO_BLK_QUARANTINED && blk.dma.data[0] == 0xa5 && blk.device.read_one == NULL);
}

static void test_reads(void)
{
    struct virtio_blk blk = {0};
    struct model m = new_model();
    m.reset_delay = 1;
    m.changing_geometry = 1;
    m.features[0] &= ~64u;  /* 512 bytes is the default when BLK_SIZE is absent. */
    CHECK(start(&blk, &m, &good_layout) == BLOCK_OK);
    CHECK(blk.device.block_count == m.capacity && blk.device.block_size == SECTOR);
    CHECK(m.reset_reads == 2 && m.geometry_reads == 2);
    unsigned char out[2 * SECTOR];
    CHECK(block_read(&blk.device, m.capacity - 2, 2, out, sizeof(out)) == BLOCK_OK);
    check_bytes(out, m.capacity - 2);
    check_bytes(out + SECTOR, m.capacity - 1);
    CHECK(block_read(&blk.device, m.capacity, 1, out, SECTOR) == BLOCK_OUT_OF_RANGE && m.kicks == 2);

    m.reply = DELAYED;
    CHECK(block_read(&blk.device, 0, 1, out, SECTOR) == BLOCK_OK);
    check_bytes(out, 0);
    m.reply = GOOD;
    blk.dma.used.flags = 1;
    CHECK(block_read(&blk.device, 1, 1, out, SECTOR) == BLOCK_OK && m.kicks == 3);
    check_bytes(out, 1);
    blk.dma.used.flags = 0;

    for (uint32_t i = 0; i < UINT32_C(65536); ++i) {
        CHECK(block_read(&blk.device, i, 1, out, SECTOR) == BLOCK_OK);
        check_bytes(out, i);
    }
    CHECK(m.cursor == 4 && blk.dma.used.idx == 4 && blk.dma.avail.idx == 4);
    for (enum reply e = IOERR; e <= SHORT_IOERR; ++e) {
        m.reply = e;
        memset(out, 0xa5, SECTOR);
        CHECK(block_read(&blk.device, 0, 1, out, SECTOR) == BLOCK_IO_ERROR);
        check_canary(out);
        CHECK(m.resets == 1);
    }
    m.reply = GOOD;
    CHECK(block_read(&blk.device, 3, 1, out, SECTOR) == BLOCK_OK);
    check_bytes(out, 3);
    CHECK(virtio_blk_stop(&blk) == BLOCK_OK && virtio_blk_stop(&blk) == BLOCK_OK && m.resets == 2);
    CHECK(block_read(&blk.device, 0, 1, out, SECTOR) == BLOCK_UNAVAILABLE);
}

static void test_read_faults(void)
{
    for (enum reply e = BAD_ID; e <= NO_REPLY; ++e) {
        struct virtio_blk blk = {0};
        struct model m = new_model();
        CHECK(start(&blk, &m, &good_layout) == BLOCK_OK);
        m.reply = e;
        const bool quarantine = e == NO_REPLY;
        m.refuse_reset = quarantine;
        unsigned char out[SECTOR];
        memset(out, 0xa5, sizeof(out));
        CHECK(block_read(&blk.device, 0, 1, out, sizeof(out)) ==
              (quarantine ? BLOCK_TIMEOUT : BLOCK_IO_ERROR));
        check_canary(out);
        CHECK(m.resets == 2 && m.kicks == 1 && !m.master);
        CHECK(blk.state == (quarantine ? VIRTIO_BLK_QUARANTINED : VIRTIO_BLK_STOPPED));
        if (quarantine) {
            CHECK(m.reset_reads == limits.reset_polls);
            /* A late device update is not a new completion the driver may consume. */
            blk.dma.used.idx = 1;
        }
        unsigned char pinned[sizeof(blk.dma)];
        memcpy(pinned, &blk.dma, sizeof(pinned));
        CHECK(block_read(&blk.device, 1, 1, out, sizeof(out)) == BLOCK_UNAVAILABLE);
        CHECK(start(&blk, &m, &good_layout) == BLOCK_UNAVAILABLE);
        CHECK(m.resets == 2 && m.kicks == 1 && memcmp(pinned, &blk.dma, sizeof(pinned)) == 0);
        check_canary(out);
    }
    struct virtio_blk blk = {0};
    struct model m = new_model();
    CHECK(start(&blk, &m, &good_layout) == BLOCK_OK);
    m.refuse_disable = true;
    CHECK(virtio_blk_stop(&blk) == BLOCK_IO_ERROR);
    CHECK(blk.state == VIRTIO_BLK_QUARANTINED && m.resets == 1 && m.kicks == 0);

    struct virtio_blk timed = {0};
    struct model silent = new_model();
    CHECK(start(&timed, &silent, &good_layout) == BLOCK_OK);
    silent.reply = NO_REPLY;
    unsigned char out[SECTOR];
    memset(out, 0xa5, sizeof(out));
    CHECK(block_read(&timed.device, 0, 1, out, sizeof(out)) == BLOCK_TIMEOUT);
    check_canary(out);
    CHECK(timed.state == VIRTIO_BLK_STOPPED && silent.resets == 2 && silent.kicks == 1);

    for (unsigned int i = 0; i < 2; ++i) {
        struct virtio_blk suspect = {0};
        struct model changed = new_model();
        CHECK(start(&suspect, &changed, &good_layout) == BLOCK_OK);
        if (i == 0) {
            ++changed.generation;
        } else {
            suspect.dma.used.idx = 1;
        }
        CHECK(block_read(&suspect.device, 0, 1, out, sizeof(out)) == BLOCK_IO_ERROR);
        check_canary(out);
        CHECK(suspect.state == VIRTIO_BLK_STOPPED && changed.resets == 2 && changed.kicks == 0);
    }
}

int main(void)
{
    test_pci();
    test_init();
    test_reads();
    test_read_faults();
    puts("portable VirtIO PCI block tests: PASS");
    return 0;
}
