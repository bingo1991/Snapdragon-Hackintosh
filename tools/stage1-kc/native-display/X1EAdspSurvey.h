// SPDX-License-Identifier: MIT
// Read-only survey of X1E80100 Qualcomm SMEM (0xFFE00000), APPS<->ADSP partition (0,2),
// SMP2P-ADSP items (443 in, 429 out), GLINK items (478 desc, 479 tx, 480 rx),
// AOSS QMP (0x0C300000), and CMD-DB (0x81C60000).
// Never writes a single byte to hardware.
#pragma once

#include <stdint.h>
#include <stddef.h>

namespace x1e_adsp_survey {

static constexpr uint64_t kSmemPhys       = 0xFFE00000ULL;
static constexpr uint32_t kSmemSize       = 0x00200000u;
static constexpr uint64_t kAossQmpPhys    = 0x0C300000ULL;
static constexpr uint64_t kCmdDbPhys      = 0x81C60000ULL;

static constexpr uint32_t kTocMagic       = 0x434F5424u; // "$TOC"
static constexpr uint32_t kPartMagic      = 0x54525024u; // "$PRT"
static constexpr uint16_t kCanary         = 0xA5A5u;
static constexpr uint32_t kTocHeader      = 32u;
static constexpr uint32_t kTocEntry       = 48u;
static constexpr uint32_t kPartHeader     = 32u;
static constexpr uint32_t kItemHeader     = 16u;

static constexpr uint16_t kHostApps       = 0u;
static constexpr uint16_t kHostAdsp       = 2u;

static constexpr uint16_t kItemSmp2pIn    = 443u; // 0x1bb: ADSP -> APPS
static constexpr uint16_t kItemSmp2pOut   = 429u; // 0x1ad: APPS -> ADSP
static constexpr uint16_t kItemGlinkDesc  = 478u;
static constexpr uint16_t kItemGlinkTx    = 479u;
static constexpr uint16_t kItemGlinkRx    = 480u;

static inline uint32_t rd32(volatile uint8_t *base, uint32_t off) {
    return *reinterpret_cast<volatile uint32_t *>(base + off);
}

struct PartInfo {
    bool found;
    uint32_t offset;
    uint32_t size;
    uint32_t freeUncached;
    uint32_t freeCached;
    uint16_t h0;
    uint16_t h1;
};

struct ItemInfo {
    bool found;
    uint32_t offset;
    uint32_t size;
};

static inline PartInfo findPartition(volatile uint8_t *smem, uint16_t a, uint16_t b) {
    PartInfo p = {};
    uint32_t toc = kSmemSize - 0x1000u;
    if (rd32(smem, toc) != kTocMagic || rd32(smem, toc + 4u) != 1u)
        return p;
    uint32_t count = rd32(smem, toc + 8u);
    if (count > (0x1000u - kTocHeader) / kTocEntry)
        return p;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t e = toc + kTocHeader + i * kTocEntry;
        uint32_t off = rd32(smem, e);
        uint32_t sz  = rd32(smem, e + 4u);
        uint32_t hosts = rd32(smem, e + 12u);
        uint16_t h0 = (uint16_t)(hosts & 0xFFFFu);
        uint16_t h1 = (uint16_t)((hosts >> 16) & 0xFFFFu);
        if (!off || !sz) continue;
        if (!((h0 == a && h1 == b) || (h0 == b && h1 == a))) continue;
        if (off + sz > toc || sz < kPartHeader + 2u * kItemHeader) continue;
        if (rd32(smem, off) != kPartMagic) continue;
        p.found = true;
        p.offset = off;
        p.size = sz;
        p.freeUncached = rd32(smem, off + 12u);
        p.freeCached = rd32(smem, off + 16u);
        p.h0 = h0;
        p.h1 = h1;
        return p;
    }
    return p;
}

static inline ItemInfo findUncachedItem(volatile uint8_t *smem, const PartInfo &p, uint16_t item) {
    ItemInfo out = {};
    if (!p.found || p.freeUncached < kPartHeader || p.freeUncached > p.size)
        return out;
    for (uint32_t at = kPartHeader; at + kItemHeader <= p.freeUncached;) {
        uint32_t tag   = rd32(smem, p.offset + at);
        uint32_t bytes = rd32(smem, p.offset + at + 4u);
        uint32_t pads  = rd32(smem, p.offset + at + 8u);
        uint32_t pad   = pads & 0xFFFFu;
        uint32_t data  = at + kItemHeader + (pads >> 16);
        uint32_t next  = data + bytes;
        if ((tag & 0xFFFFu) != kCanary || pad > bytes || next > p.freeUncached || next <= at)
            break;
        if ((uint16_t)(tag >> 16) == item) {
            out.found = true;
            out.offset = p.offset + data;
            out.size = bytes - pad;
            return out;
        }
        at = next;
    }
    return out;
}

} // namespace x1e_adsp_survey
