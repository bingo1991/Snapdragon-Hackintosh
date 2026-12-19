#pragma once
#include <stdint.h>

namespace x1e_display {

template <typename SegmentReader>
bool buildSlotMap(uint64_t *entries, uint32_t capacity, uint64_t length, uint64_t base,
                  uint64_t size, SegmentReader readSegment)
{
    constexpr uint64_t pageSize = 4096;
    constexpr uint64_t attributes = (1ULL << 10) | (1ULL << 6) | 3ULL;
    if (!entries || !size || base % pageSize || base > length || size > length - base ||
        size > capacity * pageSize)
        return false;

    const uint32_t pages = static_cast<uint32_t>((size + pageSize - 1) / pageSize);
    uint32_t written = 0;
    while (written < pages) {
        uint64_t span = 0;
        const uint64_t offset = written * pageSize;
        const uint64_t physical = readSegment(base + offset, span);
        if (!physical || physical % pageSize || !span)
            return false;
        const uint64_t remaining = size - offset;
        const uint32_t count = span >= remaining ? pages - written :
                               static_cast<uint32_t>(span / pageSize);
        if (!count || (span < remaining && span % pageSize) ||
            (count - 1) * pageSize > UINT64_MAX - physical)
            return false;
        for (uint32_t page = 0; page < count; ++page)
            entries[written++] = (physical + page * pageSize) | attributes;
    }
    while (written < capacity)
        entries[written++] = 0;
    return true;
}

}
