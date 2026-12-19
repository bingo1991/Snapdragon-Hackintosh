// SPDX-License-Identifier: MIT
// Clean-room Qualcomm MSM DP v1.2/v1.4 eDP AUX DPCD reader/writer for X1E80100 (0x0AEA0000).
// Bounded microsecond polling only; never sleeps or blocks indefinitely.
#pragma once

#include <stdint.h>
#include <stddef.h>

namespace x1e_edp_aux {

// Sub-block offsets relative to kEdpPhysBase (0x0AEA0000, size 0x2000)
static constexpr uint32_t kAhbHwVer       = 0x000u;
static constexpr uint32_t kAhbIntrStatus  = 0x020u;
static constexpr uint32_t kAuxOff         = 0x200u;
static constexpr uint32_t kAuxCtrl        = kAuxOff + 0x030u;
static constexpr uint32_t kAuxData        = kAuxOff + 0x034u;
static constexpr uint32_t kAuxTransCtrl   = kAuxOff + 0x038u;
static constexpr uint32_t kAuxLimits      = kAuxOff + 0x048u;
static constexpr uint32_t kAuxStatus      = kAuxOff + 0x04Cu;

static constexpr uint32_t kAuxCtrlEnable  = (1u << 0);
static constexpr uint32_t kAuxCtrlReset   = (1u << 1);
static constexpr uint32_t kAuxDataRead    = (1u << 0);
static constexpr uint32_t kAuxDataIdxWr   = (1u << 31);
static constexpr uint32_t kAuxTransGo     = (1u << 9);

// Qualcomm MSM DP REG_DP_INTR_STATUS (0x020): 3 bits per interrupt [STATUS, ACK, MASK]
// Group 0 (0..2): HPD
// Group 1 (3..5): AUX_I2C_DONE
// Group 2 (6..8): WRONG_ADDR
// Group 3 (9..11): TIMEOUT
// Group 4 (12..14): NACK_DEFER
// Group 5 (15..17): WRONG_DATA_CNT
// Group 6 (18..20): I2C_NACK
// Group 7 (21..23): I2C_DEFER
// Group 8 (24..26): PLL_UNLOCKED
// Group 9 (27..29): AUX_ERROR
static constexpr uint32_t kIntrMaskAll      = 0x24924924u;
static constexpr uint32_t kIntrAuxDone      = (1u << 3);
static constexpr uint32_t kIntrAuxWrongAddr = (1u << 6);
static constexpr uint32_t kIntrAuxTimeout   = (1u << 9);
static constexpr uint32_t kIntrAuxNackDefer = (1u << 12);
static constexpr uint32_t kIntrAuxWrongCnt  = (1u << 15);
static constexpr uint32_t kIntrAuxError     = (1u << 27);
static constexpr uint32_t kIntrAuxErrMask   = kIntrAuxWrongAddr | kIntrAuxTimeout | kIntrAuxNackDefer | kIntrAuxWrongCnt | kIntrAuxError;
static constexpr uint32_t kIntrAuxAny       = kIntrAuxDone | kIntrAuxErrMask;

static inline uint32_t rd32(volatile uint8_t *base, uint32_t off) {
    return *reinterpret_cast<volatile uint32_t *>(base + off);
}

static inline void wr32(volatile uint8_t *base, uint32_t off, uint32_t val) {
    *reinterpret_cast<volatile uint32_t *>(base + off) = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

struct AuxResult {
    int rc;              // 0 = OK, negative = error
    uint32_t intrStatus; // raw AHB INTR_STATUS observed
    uint32_t auxStatus;  // raw AUX_STATUS observed
};

// Native DPCD transfer (cmd: 0x9 = read, 0x8 = write), len in [1..16].
static inline AuxResult dpcdTransfer(volatile uint8_t *base, uint8_t cmd, uint32_t addr,
                                     uint8_t *buf, uint32_t len, void (*delayUs)(uint32_t)) {
    AuxResult r = { -1, 0, 0 };
    if (!base || !buf || len == 0 || len > 16) return r;

    uint32_t ctrl = rd32(base, kAuxCtrl);
    if ((ctrl & kAuxCtrlEnable) == 0) {
        wr32(base, kAuxCtrl, ctrl | kAuxCtrlEnable);
        delayUs(50);
    }

    for (int attempt = 0; attempt < 4; ++attempt) {
        // Clear any latched AUX interrupt status bits (ACK = status << 1), preserving MASK bits.
        uint32_t st = rd32(base, kAhbIntrStatus);
        uint32_t pending = st & kIntrAuxAny;
        if (pending) {
            wr32(base, kAhbIntrStatus, (st & kIntrMaskAll) | (pending << 1));
            delayUs(10);
        }

        // Build 4-byte native AUX header: [cmd<<4 | addr[19:16], addr[15:8], addr[7:0], len-1]
        uint8_t hdr[4];
        hdr[0] = (uint8_t)(((cmd & 0xFu) << 4) | ((addr >> 16) & 0xFu));
        hdr[1] = (uint8_t)((addr >> 8) & 0xFFu);
        hdr[2] = (uint8_t)(addr & 0xFFu);
        hdr[3] = (uint8_t)((len - 1u) & 0xFFu);

        // Load FIFO
        for (uint32_t i = 0; i < 4; ++i) {
            uint32_t w = ((uint32_t)hdr[i] << 8) | (i == 0 ? kAuxDataIdxWr : 0u);
            wr32(base, kAuxData, w);
        }
        if (cmd == 0x8u) {
            for (uint32_t i = 0; i < len; ++i) {
                wr32(base, kAuxData, ((uint32_t)buf[i] << 8));
            }
        }

        // Ensure rising edge on GO (clear TRANS_CTRL first, then assert GO)
        wr32(base, kAuxTransCtrl, 0u);
        delayUs(5);
        wr32(base, kAuxTransCtrl, kAuxTransGo);

        // Poll up to 4 ms in 20 us steps
        uint32_t got = 0;
        for (int poll = 0; poll < 200; ++poll) {
            got = rd32(base, kAhbIntrStatus);
            if (got & kIntrAuxAny) break;
            delayUs(20);
        }
        r.intrStatus = got;
        r.auxStatus = rd32(base, kAuxStatus);

        // Clear TRANS_CTRL and acknowledge status bits
        wr32(base, kAuxTransCtrl, 0u);
        uint32_t ack = got & kIntrAuxAny;
        if (ack) {
            wr32(base, kAhbIntrStatus, (got & kIntrMaskAll) | (ack << 1));
        }

        if ((got & kIntrAuxDone) && !(got & kIntrAuxErrMask)) {
            if (cmd == 0x9u) {
                // Switch FIFO to read mode, dummy read, then read payload
                wr32(base, kAuxData, kAuxDataIdxWr | kAuxDataRead);
                (void)rd32(base, kAuxData);
                for (uint32_t i = 0; i < len; ++i) {
                    buf[i] = (uint8_t)((rd32(base, kAuxData) >> 8) & 0xFFu);
                }
            }
            r.rc = 0;
            return r;
        }

        if (got & kIntrAuxNackDefer) {
            delayUs(500);
            continue;
        }
        r.rc = (got & kIntrAuxAny) ? -2 : -3;
        uint32_t c = rd32(base, kAuxCtrl);
        wr32(base, kAuxCtrl, c | kAuxCtrlReset);
        delayUs(50);
        wr32(base, kAuxCtrl, (c & ~kAuxCtrlReset) | kAuxCtrlEnable);
        delayUs(200);
    }
    return r;
}

static inline AuxResult dpcdRead(volatile uint8_t *base, uint32_t addr, uint8_t *buf, uint32_t len,
                                 void (*delayUs)(uint32_t)) {
    return dpcdTransfer(base, 0x9u, addr, buf, len, delayUs);
}

static inline AuxResult dpcdWrite(volatile uint8_t *base, uint32_t addr, const uint8_t *buf, uint32_t len,
                                  void (*delayUs)(uint32_t)) {
    uint8_t tmp[16];
    if (len > 16) return { -1, 0, 0 };
    for (uint32_t i = 0; i < len; ++i) tmp[i] = buf[i];
    return dpcdTransfer(base, 0x8u, addr, tmp, len, delayUs);
}

} // namespace x1e_edp_aux
