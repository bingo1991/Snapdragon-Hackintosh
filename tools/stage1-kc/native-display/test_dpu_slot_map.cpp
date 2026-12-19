#include "X1EDpuSlotMap.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main()
{
    using x1e_display::buildSlotMap;
    constexpr uint64_t page = 4096;
    constexpr uint64_t flags = 0x443;
    uint64_t staged[4] = {};
    uint64_t active[4] = {10, 20, 30, 40};
    bool available = false;
    auto segments = [&](uint64_t offset, uint64_t &span) -> uint64_t {
        assert(offset == page || offset == page * 3);
        span = offset == page ? page * 2 : 1500;
        return offset == page ? 0x100000 : (available ? 0x300000 : 0);
    };
    auto flip = [&]() {
        if (!buildSlotMap(staged, 4, 3 * page + 1500, page, 2 * page + 1500, segments))
            return false;
        memcpy(active, staged, sizeof(active));
        return true;
    };
    assert(!flip());
    assert(active[0] == 10 && active[1] == 20 && active[2] == 30 && active[3] == 40);
    available = true;
    assert(flip());
    assert(active[0] == (0x100000 | flags) && active[1] == (0x101000 | flags));
    assert(active[2] == (0x300000 | flags) && active[3] == 0);
    assert(!buildSlotMap(nullptr, 4, page, 0, page, segments));
    assert(!buildSlotMap(staged, 4, page, 0, 0, segments));
    assert(!buildSlotMap(staged, 4, page, 1, 16, segments));
    assert(!buildSlotMap(staged, 4, page, page, 1, segments));
    assert(!buildSlotMap(staged, 4, UINT64_MAX, page, UINT64_MAX, segments));
    assert(!buildSlotMap(staged, 4, 5 * page, 0, 4 * page + 1, segments));
    auto invalid = [](uint64_t, uint64_t &span) { span = page; return 0x1234; };
    assert(!buildSlotMap(staged, 4, page, 0, page, invalid));
    auto truncated = [](uint64_t, uint64_t &span) { span = page - 1; return 0x1000; };
    assert(!buildSlotMap(staged, 4, page, 0, page, truncated));
    auto overflow = [](uint64_t, uint64_t &span) { span = 2 * page; return UINT64_MAX - page + 1; };
    assert(!buildSlotMap(staged, 4, 2 * page, 0, 2 * page, overflow));
    puts("PASS: failed slot preserved, next flip succeeds, bounds and offsets checked");
}
