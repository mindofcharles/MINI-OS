#include "boot.h"

static bool ranges_valid(const struct boot_ranges *set)
{
    if (set->count > BOOT_RANGE_CAPACITY) {
        return false;
    }
    for (size_t i = 0; i < set->count; ++i) {
        if (set->items[i].begin >= set->items[i].end ||
            (i != 0 && set->items[i - 1].end >= set->items[i].begin)) {
            return false;
        }
    }
    return true;
}

bool boot_range_add(struct boot_ranges *set, uint64_t begin, uint64_t end)
{
    if (begin >= end || !ranges_valid(set)) {
        return false;
    }

    size_t first = 0;
    while (first < set->count && set->items[first].end < begin) {
        ++first;
    }
    size_t after = first;
    while (after < set->count && set->items[after].begin <= end) {
        const struct boot_range item = set->items[after++];
        begin = item.begin < begin ? item.begin : begin;
        end = item.end > end ? item.end : end;
    }

    if (first == after) {
        if (set->count == BOOT_RANGE_CAPACITY) {
            return false;
        }
        for (size_t i = set->count; i > first; --i) {
            set->items[i] = set->items[i - 1];
        }
    } else {
        for (size_t i = after; i < set->count; ++i) {
            set->items[first + 1 + i - after] = set->items[i];
        }
    }
    set->items[first] = (struct boot_range){begin, end};
    set->count = set->count - (after - first) + 1;
    return true;
}

bool boot_range_add_size(struct boot_ranges *set, uint64_t begin, uint64_t size)
{
    return size <= UINT64_MAX - begin && boot_range_add(set, begin, begin + size);
}

static bool contains(const struct boot_ranges *set, struct boot_range range)
{
    for (size_t i = 0; i < set->count; ++i) {
        if (range.begin >= set->items[i].begin && range.end <= set->items[i].end) {
            return true;
        }
    }
    return false;
}

static bool subtract(const struct boot_ranges *ram, const struct boot_ranges *reserved,
                     struct boot_ranges *out)
{
    for (size_t i = 0; i < ram->count; ++i) {
        uint64_t next = ram->items[i].begin;
        const uint64_t end = ram->items[i].end;
        for (size_t j = 0; j < reserved->count && next < end; ++j) {
            const struct boot_range cut = reserved->items[j];
            if (cut.begin >= end) {
                break;
            }
            if (cut.end <= next) {
                continue;
            }
            if (cut.begin > next && !boot_range_add(out, next, cut.begin)) {
                return false;
            }
            next = cut.end;
        }
        if (next < end && !boot_range_add(out, next, end)) {
            return false;
        }
    }
    return true;
}

bool boot_usable_ranges(const struct boot_info *info, struct boot_ranges *out)
{
    out->count = 0;
    if (!ranges_valid(&info->ram) || !ranges_valid(&info->reserved) ||
        !ranges_valid(&info->live) || info->ram.count == 0 || info->live.count == 0) {
        return false;
    }

    struct boot_ranges excluded = info->reserved;
    for (size_t i = 0; i < info->live.count; ++i) {
        const struct boot_range live = info->live.items[i];
        if (!contains(&info->ram, live) || !boot_range_add(&excluded, live.begin, live.end)) {
            return false;
        }
    }
    if (!subtract(&info->ram, &excluded, out)) {
        out->count = 0;
        return false;
    }
    return true;
}
