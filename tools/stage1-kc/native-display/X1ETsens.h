// SPDX-License-Identifier: MIT
// Clean-room Qualcomm TSENS v2 thermal sensor telemetry for Snapdragon X Elite (X1E80100).
// Hardware addresses and channel assignments verified from X1E80100 Device Tree:
//   tsens0: TM=0x0c271000, SROT=0x0c222000 (CPU cluster 0: ch 1..8 cores, ch 9..10 cpuss0, ch 11 mem, ch 12 video)
//   tsens1: TM=0x0c272000, SROT=0x0c223000 (CPU cluster 1: ch 1..8 cores, ch 9..10 cpuss1)
//   tsens2: TM=0x0c273000, SROT=0x0c224000 (CPU cluster 2: ch 1..8 cores, ch 9..10 cpuss2)
//   tsens3: TM=0x0c274000, SROT=0x0c225000 (NSP ch 1..4, GPUSS ch 5..12)
// TSENS v2 TM register layout:
//   +0x00e4: TM_TRDY (bit 0 = TRDY_FIRST_ROUND_COMPLETE)
//   +0x00a0 + 4*ch: TM_SN_STATUS(ch): bit 21 = VALID, bits [11:0] = signed 12-bit temp in 0.1 degC (100 mC)
#pragma once

#include <stdint.h>

namespace x1e_tsens {

static constexpr uint32_t kNumControllers = 4u;
static constexpr uint64_t kTmPhys[kNumControllers] = {
    0x0c271000ULL, 0x0c272000ULL, 0x0c273000ULL, 0x0c274000ULL
};
static constexpr uint64_t kTmSize = 0x1000ULL;

static constexpr uint32_t kTmSnStatusBase = 0x00a0u;
static constexpr uint32_t kTmTrdyOff      = 0x00e4u;
static constexpr uint32_t kSnValidBit     = (1u << 21);
static constexpr uint32_t kSnTempMask     = 0x0fffu;

struct Snapshot {
    bool valid;
    int32_t clusterMaxMc[3]; // milli-Celsius for CPU clusters 0, 1, 2
    int32_t gpuMaxMc;        // milli-Celsius across GPUSS ch 5..12
    int32_t nspMaxMc;        // milli-Celsius across NSP ch 1..4
    int32_t overallMaxMc;    // max across all sampled sensors
};

static inline int32_t decodeSnStatusMc(uint32_t regVal, bool *outOk)
{
    if ((regVal & kSnValidBit) == 0u) {
        if (outOk) *outOk = false;
        return 0;
    }
    int32_t raw = static_cast<int32_t>(regVal & kSnTempMask);
    if (raw & 0x0800) {
        raw |= static_cast<int32_t>(0xFFFFF000u);
    }
    if (outOk) *outOk = true;
    return raw * 100; // 0.1 C -> milli-Celsius
}

static inline bool readChannelMc(volatile uint8_t *tmBase, uint32_t ch, int32_t *outMc)
{
    if (!tmBase || ch >= 16u)
        return false;
    uint32_t v = *reinterpret_cast<volatile uint32_t *>(tmBase + kTmSnStatusBase + ch * 4u);
    bool ok = false;
    int32_t mc = decodeSnStatusMc(v, &ok);
    // Sanity bounds for real SoC silicon (-30 C .. +140 C)
    if (!ok || mc < -30000 || mc > 140000)
        return false;
    if (outMc) *outMc = mc;
    return true;
}

static inline Snapshot sampleAll(volatile uint8_t *const tmBases[kNumControllers])
{
    Snapshot snap = {};
    snap.clusterMaxMc[0] = -100000;
    snap.clusterMaxMc[1] = -100000;
    snap.clusterMaxMc[2] = -100000;
    snap.gpuMaxMc = -100000;
    snap.nspMaxMc = -100000;
    snap.overallMaxMc = -100000;

    bool any = false;
    for (uint32_t c = 0; c < 3u; ++c) {
        if (!tmBases[c]) continue;
        for (uint32_t ch = 1u; ch <= 10u; ++ch) {
            int32_t mc = 0;
            if (readChannelMc(tmBases[c], ch, &mc)) {
                any = true;
                if (mc > snap.clusterMaxMc[c]) snap.clusterMaxMc[c] = mc;
                if (mc > snap.overallMaxMc) snap.overallMaxMc = mc;
            }
        }
    }
    if (tmBases[3]) {
        for (uint32_t ch = 1u; ch <= 4u; ++ch) {
            int32_t mc = 0;
            if (readChannelMc(tmBases[3], ch, &mc)) {
                any = true;
                if (mc > snap.nspMaxMc) snap.nspMaxMc = mc;
                if (mc > snap.overallMaxMc) snap.overallMaxMc = mc;
            }
        }
        for (uint32_t ch = 5u; ch <= 12u; ++ch) {
            int32_t mc = 0;
            if (readChannelMc(tmBases[3], ch, &mc)) {
                any = true;
                if (mc > snap.gpuMaxMc) snap.gpuMaxMc = mc;
                if (mc > snap.overallMaxMc) snap.overallMaxMc = mc;
            }
        }
    }
    snap.valid = any;
    return snap;
}

} // namespace x1e_tsens
