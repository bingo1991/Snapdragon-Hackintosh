// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// X1EGpuPageTable.h: Clean-room ARMv8 Stage-1 39-bit (T0SZ/T1SZ=25) page table mapper
// with strict 2 MiB L2 Block promotion and safe partial-unmap split for Adreno SMMU CB0.
// Designed to compile cleanly both inside XNU kernel kexts and in host ASan/UBSan tests.

#pragma once

#include <stdint.h>
#include <stddef.h>

namespace x1e_gpu_pt {

static constexpr uint64_t kPageSize   = 0x1000ULL;
static constexpr uint64_t kBlockSize  = 0x200000ULL;
static constexpr uint64_t kBlockMask  = kBlockSize - 1ULL;
static constexpr uint64_t kPageMask   = kPageSize - 1ULL;
static constexpr uint64_t kAddrMask48 = 0x0000FFFFFFFFF000ULL;

// Arena concept:
//   uint64_t *pageVa(int idx);
//   uint64_t pagePhysAt(int idx) const;
//   int allocPage();
//   int findPageByPhys(uint64_t p) const;
//   void dsbSy();
//   uint64_t l2Blocks;
//
// SegProvider concept:
//   bool nextSegment(uint64_t off, uint64_t *outPa, uint64_t *outLen);

template <typename Arena, typename SegProvider>
inline bool mapRange(Arena &arena,
                     SegProvider &segs,
                     uint64_t iova,
                     uint64_t bytes,
                     bool writeback,
                     uint32_t shareability,
                     bool userAccessible,
                     bool readOnly,
                     bool allow2m)
{
    if ((iova & kPageMask) || (bytes & kPageMask))
        return false;
    uint64_t *l1 = arena.pageVa(0);
    if (!l1)
        return false;

    const uint64_t attrIdx = writeback ? 1ULL : 0ULL; // MAIR0: idx0=NC(0x44), idx1=WBWA(0xff), idx3=INC_OWBRWA(0xf4)
    const uint64_t sh = (shareability == 0u) ? 0ULL : ((shareability == 3u) ? 3ULL : 2ULL); // 0=NS, 2=Outer, 3=Inner
    const uint64_t ap = (userAccessible ? (1ULL << 6) : 0ULL) | (readOnly ? (1ULL << 7) : 0ULL);
    const uint64_t leafCommon = (1ULL << 10) | (sh << 8) | ap | (attrIdx << 2);
    const uint64_t l3LeafAttr = leafCommon | 3ULL; // ARMv8 L3 Page descriptor [1:0] = 0b11
    const uint64_t l2BlkAttr  = leafCommon | 1ULL; // ARMv8 L2 Block descriptor [1:0] = 0b01

    uint32_t cachedI1 = UINT32_MAX, cachedI2 = UINT32_MAX;
    uint64_t *cachedL2 = nullptr;
    uint64_t *cachedL3 = nullptr;

    for (uint64_t off = 0; off < bytes;) {
        uint64_t pa = 0, segLen = 0;
        if (!segs.nextSegment(off, &pa, &segLen))
            return false;
        if (!pa || (pa & kPageMask) || segLen < kPageSize)
            return false;
        uint64_t run = segLen & ~kPageMask;
        if (run > bytes - off)
            run = bytes - off;

        while (run > 0) {
            const uint64_t va = iova + off;
            const uint32_t i1 = static_cast<uint32_t>((va >> 30) & 0x1FFu);
            const uint32_t i2 = static_cast<uint32_t>((va >> 21) & 0x1FFu);
            const uint32_t i3 = static_cast<uint32_t>((va >> 12) & 0x1FFu);

            if (i1 != cachedI1) {
                int l2Idx = -1;
                const uint64_t e1 = l1[i1];
                if ((e1 & 3ULL) == 3ULL) {
                    l2Idx = arena.findPageByPhys(e1 & kAddrMask48);
                } else {
                    l2Idx = arena.allocPage();
                    if (l2Idx < 0)
                        return false;
                    l1[i1] = arena.pagePhysAt(l2Idx) | 3ULL;
                }
                if (l2Idx < 0)
                    return false;
                cachedI1 = i1;
                cachedL2 = arena.pageVa(l2Idx);
                cachedI2 = UINT32_MAX;
                cachedL3 = nullptr;
            }

            // Strict 2 MiB L2 Block promotion:
            // Only when enabled, VA & PA are 2 MiB aligned, contiguous physical run >= 2 MiB,
            // and the L2 slot is currently empty (not already pointing to an L3 table).
            if (allow2m &&
                (va & kBlockMask) == 0ULL &&
                (pa & kBlockMask) == 0ULL &&
                run >= kBlockSize &&
                cachedL2[i2] == 0ULL) {
                cachedL2[i2] = (pa & ~kBlockMask & kAddrMask48) | l2BlkAttr;
                arena.l2Blocks++;
                cachedI2 = UINT32_MAX;
                cachedL3 = nullptr;
                pa  += kBlockSize;
                off += kBlockSize;
                run -= kBlockSize;
                continue;
            }

            // If slot currently holds an L2 Block and we are overwriting a sub-range,
            // split the existing 2 MiB Block into a 512-entry L3 table first.
            if ((cachedL2[i2] & 3ULL) == 1ULL) {
                const uint64_t oldBlk = cachedL2[i2];
                const int l3Idx = arena.allocPage();
                if (l3Idx < 0)
                    return false;
                uint64_t *newL3 = arena.pageVa(l3Idx);
                const uint64_t oldBasePa = oldBlk & ~kBlockMask & kAddrMask48;
                const uint64_t oldAttr = (oldBlk & ~kAddrMask48 & ~3ULL) | 3ULL;
                for (uint64_t p = 0; p < 512ULL; p++)
                    newL3[p] = (oldBasePa + (p << 12)) | oldAttr;
                cachedL2[i2] = arena.pagePhysAt(l3Idx) | 3ULL;
                if (arena.l2Blocks > 0)
                    arena.l2Blocks--;
                cachedI2 = i2;
                cachedL3 = newL3;
            }

            if (i2 != cachedI2) {
                int l3Idx = -1;
                const uint64_t e2 = cachedL2[i2];
                if ((e2 & 3ULL) == 3ULL) {
                    l3Idx = arena.findPageByPhys(e2 & kAddrMask48);
                } else {
                    l3Idx = arena.allocPage();
                    if (l3Idx < 0)
                        return false;
                    cachedL2[i2] = arena.pagePhysAt(l3Idx) | 3ULL;
                }
                if (l3Idx < 0)
                    return false;
                cachedI2 = i2;
                cachedL3 = arena.pageVa(l3Idx);
            }

            const uint64_t pagesInL3 = 512ULL - i3;
            const uint64_t pagesInRun = run >> 12;
            const uint64_t chunkPages = (pagesInRun < pagesInL3) ? pagesInRun : pagesInL3;
            for (uint64_t k = 0; k < chunkPages; k++) {
                cachedL3[i3 + k] = (static_cast<uint64_t>(pa + (k << 12)) & kAddrMask48) | l3LeafAttr;
            }
            const uint64_t step = chunkPages << 12;
            pa  += step;
            off += step;
            run -= step;
        }
    }
    arena.dsbSy();
    return true;
}

template <typename Arena>
inline void unmapRange(Arena &arena, uint64_t iova, uint64_t bytes)
{
    uint64_t *l1 = arena.pageVa(0);
    if (!l1 || (iova & kPageMask) || (bytes & kPageMask))
        return;

    uint32_t cachedI1 = UINT32_MAX, cachedI2 = UINT32_MAX;
    uint64_t *cachedL2 = nullptr;
    uint64_t *cachedL3 = nullptr;

    for (uint64_t off = 0; off < bytes;) {
        const uint64_t va = iova + off;
        const uint32_t i1 = static_cast<uint32_t>((va >> 30) & 0x1FFu);
        const uint32_t i2 = static_cast<uint32_t>((va >> 21) & 0x1FFu);
        const uint32_t i3 = static_cast<uint32_t>((va >> 12) & 0x1FFu);
        const uint64_t pagesInL3 = 512ULL - i3;
        const uint64_t remPages = (bytes - off) >> 12;
        const uint64_t chunkPages = (remPages < pagesInL3) ? remPages : pagesInL3;

        if (i1 != cachedI1) {
            cachedI1 = i1;
            cachedI2 = UINT32_MAX;
            cachedL2 = nullptr;
            cachedL3 = nullptr;
            const uint64_t e1 = l1[i1];
            if ((e1 & 3ULL) == 3ULL) {
                const int l2Idx = arena.findPageByPhys(e1 & kAddrMask48);
                if (l2Idx >= 0)
                    cachedL2 = arena.pageVa(l2Idx);
            }
        }
        if (!cachedL2) {
            off += chunkPages << 12;
            continue;
        }

        const uint64_t e2 = cachedL2[i2];
        if ((e2 & 3ULL) == 1ULL) {
            if (i3 == 0u && remPages >= 512ULL) {
                cachedL2[i2] = 0ULL;
                if (arena.l2Blocks > 0)
                    arena.l2Blocks--;
                cachedI2 = UINT32_MAX;
                cachedL3 = nullptr;
                off += kBlockSize;
                continue;
            }
            // Partial unmap inside a 2 MiB L2 Block: split to L3 so remaining 4 KiB pages stay valid.
            const int l3Idx = arena.allocPage();
            if (l3Idx >= 0) {
                uint64_t *newL3 = arena.pageVa(l3Idx);
                const uint64_t oldBasePa = e2 & ~kBlockMask & kAddrMask48;
                const uint64_t oldAttr = (e2 & ~kAddrMask48 & ~3ULL) | 3ULL;
                for (uint64_t p = 0; p < 512ULL; p++)
                    newL3[p] = (oldBasePa + (p << 12)) | oldAttr;
                for (uint64_t k = 0; k < chunkPages; k++)
                    newL3[i3 + k] = 0ULL;
                cachedL2[i2] = arena.pagePhysAt(l3Idx) | 3ULL;
                if (arena.l2Blocks > 0)
                    arena.l2Blocks--;
                cachedI2 = i2;
                cachedL3 = newL3;
            } else {
                // Emergency fallback if page table arena is full: clear the whole block.
                cachedL2[i2] = 0ULL;
                if (arena.l2Blocks > 0)
                    arena.l2Blocks--;
            }
            off += chunkPages << 12;
            continue;
        }

        if (i2 != cachedI2) {
            cachedI2 = i2;
            cachedL3 = nullptr;
            if ((e2 & 3ULL) == 3ULL) {
                const int l3Idx = arena.findPageByPhys(e2 & kAddrMask48);
                if (l3Idx >= 0)
                    cachedL3 = arena.pageVa(l3Idx);
            }
        }
        if (cachedL3) {
            for (uint64_t k = 0; k < chunkPages; k++)
                cachedL3[i3 + k] = 0ULL;
        }
        off += chunkPages << 12;
    }
    arena.dsbSy();
}

} // namespace x1e_gpu_pt
