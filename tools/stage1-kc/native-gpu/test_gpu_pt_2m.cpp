// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "X1EGpuPageTable.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

struct MockArena {
    static constexpr uint32_t kMaxPages = 256;
    uint64_t mem[kMaxPages][512]{};
    uint64_t phys[kMaxPages]{};
    uint32_t used = 1;
    uint64_t l2Blocks = 0;

    MockArena() {
        for (uint32_t i = 0; i < kMaxPages; i++)
            phys[i] = 0x10000000ULL + static_cast<uint64_t>(i) * 0x1000ULL;
    }
    uint64_t *pageVa(int idx) { return (idx >= 0 && static_cast<uint32_t>(idx) < used) ? mem[idx] : nullptr; }
    uint64_t pagePhysAt(int idx) const { return phys[idx]; }
    int allocPage() {
        if (used >= kMaxPages) return -1;
        std::memset(mem[used], 0, 4096);
        return static_cast<int>(used++);
    }
    int findPageByPhys(uint64_t p) const {
        for (uint32_t i = 0; i < used; i++)
            if (phys[i] == p) return static_cast<int>(i);
        return -1;
    }
    void dsbSy() {}
};

struct Seg { uint64_t pa, len; };

struct MockSegs {
    std::vector<Seg> segs;
    bool nextSegment(uint64_t off, uint64_t *outPa, uint64_t *outLen) {
        uint64_t cur = 0;
        for (const auto &s : segs) {
            if (off >= cur && off < cur + s.len) {
                uint64_t d = off - cur;
                *outPa = s.pa + d;
                *outLen = s.len - d;
                return true;
            }
            cur += s.len;
        }
        return false;
    }
};

static uint64_t translate(MockArena &a, uint64_t va, bool *outIs2m = nullptr) {
    if (outIs2m) *outIs2m = false;
    uint32_t i1 = (va >> 30) & 0x1FFu;
    uint32_t i2 = (va >> 21) & 0x1FFu;
    uint32_t i3 = (va >> 12) & 0x1FFu;
    uint64_t e1 = a.pageVa(0)[i1];
    if ((e1 & 3ULL) != 3ULL) return 0;
    uint64_t *l2 = a.pageVa(a.findPageByPhys(e1 & x1e_gpu_pt::kAddrMask48));
    uint64_t e2 = l2[i2];
    if ((e2 & 3ULL) == 1ULL) {
        if (outIs2m) *outIs2m = true;
        return (e2 & ~x1e_gpu_pt::kBlockMask & x1e_gpu_pt::kAddrMask48) | (va & x1e_gpu_pt::kBlockMask);
    }
    if ((e2 & 3ULL) != 3ULL) return 0;
    uint64_t *l3 = a.pageVa(a.findPageByPhys(e2 & x1e_gpu_pt::kAddrMask48));
    uint64_t e3 = l3[i3];
    if ((e3 & 3ULL) != 3ULL) return 0;
    return (e3 & x1e_gpu_pt::kAddrMask48) | (va & x1e_gpu_pt::kPageMask);
}

int main() {
    // 1. Pure 4 MiB physically contiguous & 2M-aligned -> 2 L2 Blocks, 0 L3 pages allocated
    {
        MockArena a;
        MockSegs s{{{0x900000000ULL, 0x400000ULL}}};
        assert(x1e_gpu_pt::mapRange(a, s, 0x100000000ULL, 0x400000ULL, true, 2u, true, false, true));
        assert(a.l2Blocks == 2);
        assert(a.used == 2); // only root L1 + 1 L2 page!
        bool is2m = false;
        assert(translate(a, 0x100000000ULL, &is2m) == 0x900000000ULL && is2m);
        assert(translate(a, 0x1003FE000ULL, &is2m) == 0x9003FE000ULL && is2m);
        x1e_gpu_pt::unmapRange(a, 0x100000000ULL, 0x400000ULL);
        assert(a.l2Blocks == 0);
        assert(translate(a, 0x100000000ULL) == 0);
        assert(translate(a, 0x100200000ULL) == 0);
    }

    // 2. Virtual 2M-aligned, physically scattered 4 KiB pages -> MUST NOT emit L2 Block!
    {
        MockArena a;
        MockSegs s;
        for (uint64_t i = 0; i < 512; i++)
            s.segs.push_back({0x910000000ULL + i * 0x2000ULL, 0x1000ULL});
        assert(x1e_gpu_pt::mapRange(a, s, 0x100000000ULL, 0x200000ULL, true, 2u, true, false, true));
        assert(a.l2Blocks == 0);
        bool is2m = false;
        assert(translate(a, 0x100000000ULL, &is2m) == 0x910000000ULL && !is2m);
        assert(translate(a, 0x100001000ULL, &is2m) == 0x910002000ULL && !is2m);
        assert(translate(a, 0x1001FF000ULL, &is2m) == 0x9103FE000ULL && !is2m);
        x1e_gpu_pt::unmapRange(a, 0x100000000ULL, 0x200000ULL);
        assert(translate(a, 0x100001000ULL) == 0);
    }

    // 3. Mixed 4K prefix + 2M contiguous middle + 4K tail + partial unmap splitting 2M Block
    {
        MockArena a;
        MockSegs s{{
            {0x920000000ULL, 0x100000ULL}, // 1 MiB (4K)
            {0x930000000ULL, 0x100000ULL}, // 1 MiB (4K, finishes first 2M VA slot)
            {0x940000000ULL, 0x200000ULL}, // 2 MiB (2M-aligned VA & PA -> L2 Block!)
            {0x950000000ULL, 0x040000ULL}, // 256 KiB tail (4K)
        }};
        assert(x1e_gpu_pt::mapRange(a, s, 0x100000000ULL, 0x440000ULL, true, 2u, true, false, true));
        assert(a.l2Blocks == 1);
        bool is2m = false;
        assert(translate(a, 0x100000000ULL, &is2m) == 0x920000000ULL && !is2m);
        assert(translate(a, 0x100200000ULL, &is2m) == 0x940000000ULL && is2m);
        assert(translate(a, 0x100400000ULL, &is2m) == 0x950000000ULL && !is2m);

        // Partial unmap of 16 KiB inside the 2 MiB block -> splits to L3 while preserving neighbors
        x1e_gpu_pt::unmapRange(a, 0x100210000ULL, 0x4000ULL);
        assert(a.l2Blocks == 0);
        assert(translate(a, 0x10020F000ULL, &is2m) == 0x94000F000ULL && !is2m);
        assert(translate(a, 0x100210000ULL) == 0);
        assert(translate(a, 0x100214000ULL, &is2m) == 0x940014000ULL && !is2m);

        x1e_gpu_pt::unmapRange(a, 0x100000000ULL, 0x440000ULL);
        assert(translate(a, 0x10020F000ULL) == 0);
        assert(translate(a, 0x100400000ULL) == 0);
    }

    std::printf("test_gpu_pt_2m: ALL PASSED\n");
    return 0;
}
