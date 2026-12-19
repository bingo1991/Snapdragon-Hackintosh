/* SPDX-License-Identifier: MIT */
/*
 * X1EDpuPcc.h: Clean-room Qualcomm DPU 9.2 (X1E80100) DSPP0/DSPP1 PCC v6
 * 3x3 color correction programmer for macOS True Tone & Night Shift (IOMFB set_matrix loc=9).
 *
 * Hardware register layout (from public Qualcomm DPU 9.2 / SDE PCC v6 spec):
 *   DSPP_0 = MDP + 0x54000, PCC_0 = DSPP_0 + 0x1700 = MDP + 0x55700
 *   DSPP_1 = MDP + 0x56000, PCC_1 = DSPP_1 + 0x1700 = MDP + 0x57700
 *   PCC + 0x00: EN (bit 0 = enable, 0 = bypass)
 *   PCC + 0x10..0x30: input-grouped 3x3 linear coefficients (S3.15 signed 18-bit two's complement,
 *                     unit 1.0 = 0x08000, mask 0x3FFFF):
 *     +0x10 R<-R, +0x14 G<-R, +0x18 B<-R
 *     +0x1C R<-G, +0x20 G<-G, +0x24 B<-G
 *     +0x28 R<-B, +0x2C G<-B, +0x30 B<-B
 *   CTL_0 = MDP + 0x15000:
 *     CTL_0 + 0x13C: DSPP_0 flush (bit 4 = PCC)
 *     CTL_0 + 0x140: DSPP_1 flush (bit 4 = PCC)
 *     CTL_0 + 0x018: CTL_FLUSH (bit 29 = DSPP)
 *
 * Transfer-domain compensation (gamma 2.2):
 *   CoreBrightness sends linear-light 3x3 matrices on IOMFB location 9 (expecting Apple DCP
 *   Degamma -> 3x3 -> Gamma). On DPU 9.2 with IGC/GC bypassed, PCC operates directly on
 *   gamma-2.2 encoded pixels. Applying linear matrix M directly squares the color shift
 *   (c^2.2 in optical light), making True Tone look as yellow as Night Shift.
 *   linearToGamma22Pcc() maps linear white-point row sums r_i to r_i^(1/2.2) and scales
 *   off-diagonals by 1/2.2 (= 5/11), yielding exact optical gray response (r_i^(1/2.2))^2.2 = r_i
 *   across the entire tone curve with zero floating-point instructions in kernel mode.
 */
#pragma once
#include <stdint.h>

namespace x1e_pcc {

static constexpr uint32_t kDspp0PccOff    = 0x55700u;
static constexpr uint32_t kDspp1PccOff    = 0x57700u;
static constexpr uint32_t kCtl0Off        = 0x15000u;
static constexpr uint32_t kCtlDspp0Flush  = 0x13Cu;
static constexpr uint32_t kCtlDspp1Flush  = 0x140u;
static constexpr uint32_t kCtlFlushOff    = 0x018u;
static constexpr uint32_t kDsppPccBit     = (1u << 4);
static constexpr uint32_t kCtlFlushDspp   = (1u << 29);

static constexpr int32_t  kPccUnit        = 0x08000;   // 1.0 in S3.15
static constexpr int32_t  kPccMin         = -0x20000;  // -4.0 in 18-bit signed
static constexpr int32_t  kPccMax         =  0x1FFFF;  // +3.99997 in 18-bit signed
static constexpr uint32_t kPccMask        = 0x3FFFFu;

// Precomputed x^(1/2.2) tables in S3.15 (unit 1.0 = 32768)
static constexpr uint32_t kPowInv22Lut0[257] = {
    0u, 2635u, 3611u, 4342u, 4948u, 5477u, 5950u, 6382u, 6781u, 7154u, 7505u, 7837u,
    8153u, 8455u, 8745u, 9024u, 9292u, 9552u, 9803u, 10047u, 10284u, 10515u, 10740u, 10959u,
    11173u, 11382u, 11587u, 11787u, 11984u, 12176u, 12366u, 12551u, 12734u, 12913u, 13089u, 13263u,
    13434u, 13602u, 13768u, 13932u, 14093u, 14252u, 14409u, 14564u, 14717u, 14868u, 15017u, 15165u,
    15311u, 15455u, 15597u, 15739u, 15878u, 16016u, 16153u, 16288u, 16422u, 16555u, 16686u, 16816u,
    16945u, 17073u, 17200u, 17325u, 17450u, 17573u, 17695u, 17817u, 17937u, 18057u, 18175u, 18293u,
    18409u, 18525u, 18640u, 18754u, 18867u, 18980u, 19091u, 19202u, 19312u, 19422u, 19530u, 19638u,
    19745u, 19852u, 19958u, 20063u, 20167u, 20271u, 20375u, 20477u, 20579u, 20680u, 20781u, 20881u,
    20981u, 21080u, 21179u, 21277u, 21374u, 21471u, 21567u, 21663u, 21758u, 21853u, 21948u, 22042u,
    22135u, 22228u, 22320u, 22412u, 22504u, 22595u, 22686u, 22776u, 22866u, 22955u, 23044u, 23133u,
    23221u, 23309u, 23396u, 23483u, 23570u, 23656u, 23742u, 23827u, 23912u, 23997u, 24081u, 24165u,
    24249u, 24332u, 24415u, 24498u, 24580u, 24662u, 24744u, 24825u, 24906u, 24987u, 25067u, 25147u,
    25227u, 25307u, 25386u, 25465u, 25543u, 25622u, 25700u, 25777u, 25855u, 25932u, 26009u, 26086u,
    26162u, 26238u, 26314u, 26389u, 26465u, 26540u, 26615u, 26689u, 26763u, 26838u, 26911u, 26985u,
    27058u, 27131u, 27204u, 27277u, 27349u, 27421u, 27493u, 27565u, 27636u, 27708u, 27779u, 27850u,
    27920u, 27991u, 28061u, 28131u, 28201u, 28270u, 28340u, 28409u, 28478u, 28546u, 28615u, 28683u,
    28751u, 28819u, 28887u, 28955u, 29022u, 29089u, 29156u, 29223u, 29290u, 29356u, 29423u, 29489u,
    29555u, 29621u, 29686u, 29752u, 29817u, 29882u, 29947u, 30011u, 30076u, 30140u, 30205u, 30269u,
    30333u, 30396u, 30460u, 30523u, 30587u, 30650u, 30713u, 30776u, 30838u, 30901u, 30963u, 31025u,
    31087u, 31149u, 31211u, 31273u, 31334u, 31395u, 31457u, 31518u, 31579u, 31639u, 31700u, 31760u,
    31821u, 31881u, 31941u, 32001u, 32061u, 32120u, 32180u, 32239u, 32299u, 32358u, 32417u, 32476u,
    32534u, 32593u, 32651u, 32710u, 32768u,
};

static constexpr uint32_t kPowInv22Lut1[193] = {
    32768u, 33000u, 33230u, 33457u, 33684u, 33908u, 34130u, 34351u, 34570u, 34788u, 35003u, 35218u,
    35430u, 35641u, 35851u, 36059u, 36266u, 36471u, 36675u, 36878u, 37079u, 37279u, 37478u, 37675u,
    37872u, 38067u, 38261u, 38453u, 38645u, 38835u, 39024u, 39212u, 39400u, 39586u, 39771u, 39955u,
    40137u, 40319u, 40500u, 40680u, 40859u, 41038u, 41215u, 41391u, 41566u, 41741u, 41915u, 42087u,
    42259u, 42430u, 42601u, 42770u, 42939u, 43107u, 43274u, 43440u, 43606u, 43770u, 43934u, 44098u,
    44260u, 44422u, 44583u, 44744u, 44904u, 45063u, 45221u, 45379u, 45536u, 45693u, 45848u, 46004u,
    46158u, 46312u, 46466u, 46618u, 46770u, 46922u, 47073u, 47223u, 47373u, 47522u, 47671u, 47819u,
    47967u, 48114u, 48260u, 48406u, 48552u, 48697u, 48841u, 48985u, 49129u, 49271u, 49414u, 49556u,
    49697u, 49838u, 49979u, 50119u, 50258u, 50397u, 50536u, 50674u, 50812u, 50949u, 51086u, 51222u,
    51358u, 51494u, 51629u, 51763u, 51898u, 52031u, 52165u, 52298u, 52430u, 52563u, 52694u, 52826u,
    52957u, 53087u, 53218u, 53348u, 53477u, 53606u, 53735u, 53863u, 53991u, 54119u, 54246u, 54373u,
    54500u, 54626u, 54752u, 54877u, 55002u, 55127u, 55252u, 55376u, 55500u, 55623u, 55746u, 55869u,
    55992u, 56114u, 56236u, 56357u, 56479u, 56600u, 56720u, 56841u, 56961u, 57080u, 57200u, 57319u,
    57438u, 57556u, 57674u, 57792u, 57910u, 58027u, 58144u, 58261u, 58378u, 58494u, 58610u, 58726u,
    58841u, 58956u, 59071u, 59186u, 59300u, 59414u, 59528u, 59642u, 59755u, 59868u, 59981u, 60093u,
    60206u, 60318u, 60429u, 60541u, 60652u, 60763u, 60874u, 60985u, 61095u, 61205u, 61315u, 61424u,
    61534u,
};

static inline uint32_t clampPcc18(int64_t s15)
{
    if (s15 < kPccMin) s15 = kPccMin;
    if (s15 > kPccMax) s15 = kPccMax;
    return static_cast<uint32_t>(s15) & kPccMask;
}

static inline int32_t q32ToS15(int64_t q32)
{
    int64_t scaled = (q32 >= 0) ? ((q32 + 0x10000LL) >> 17) : -(((-q32) + 0x10000LL) >> 17);
    if (scaled < kPccMin) scaled = kPccMin;
    if (scaled > kPccMax) scaled = kPccMax;
    return static_cast<int32_t>(scaled);
}

static inline uint32_t q32ToPcc18(int64_t q32)
{
    return static_cast<uint32_t>(q32ToS15(q32)) & kPccMask;
}

static inline uint32_t q16ToPcc18(int64_t q16)
{
    int64_t scaled = (q16 >= 0) ? ((q16 + 1LL) >> 1) : -(((-q16) + 1LL) >> 1);
    return clampPcc18(scaled);
}

// Compute x^(1/2.2) in S3.15 for non-negative x in Q32.32 (clamped to [0, 4.0]).
static inline int32_t powInv22Q32ToS15(int64_t q32)
{
    if (q32 <= 0) return 0;
    constexpr int64_t kOne = (1LL << 32);
    constexpr int64_t kFour = (4LL << 32);
    if (q32 >= kFour) return static_cast<int32_t>(kPowInv22Lut1[192]);
    if (q32 <= kOne) {
        // Index in [0..256] with 24-bit fractional part: q32 = (idx << 24) + frac
        uint32_t idx = static_cast<uint32_t>(q32 >> 24);
        if (idx >= 256u) return static_cast<int32_t>(kPowInv22Lut0[256]);
        uint32_t frac = static_cast<uint32_t>(q32 & 0xFFFFFFu);
        int64_t y0 = static_cast<int64_t>(kPowInv22Lut0[idx]);
        int64_t y1 = static_cast<int64_t>(kPowInv22Lut0[idx + 1u]);
        return static_cast<int32_t>(y0 + (((y1 - y0) * static_cast<int64_t>(frac) + 0x800000LL) >> 24));
    }
    // [1.0, 4.0]: step = 1/64 -> (q32 - kOne) = (idx << 26) + frac
    int64_t delta = q32 - kOne;
    uint32_t idx = static_cast<uint32_t>(delta >> 26);
    if (idx >= 192u) return static_cast<int32_t>(kPowInv22Lut1[192]);
    uint32_t frac = static_cast<uint32_t>(delta & 0x3FFFFFFu);
    int64_t y0 = static_cast<int64_t>(kPowInv22Lut1[idx]);
    int64_t y1 = static_cast<int64_t>(kPowInv22Lut1[idx + 1u]);
    return static_cast<int32_t>(y0 + (((y1 - y0) * static_cast<int64_t>(frac) + 0x2000000LL) >> 26));
}

// Convert a 3x3 linear-light S31.32 matrix (or Q16.16 if !isQ32) to gamma-2.2 encoded S3.15 PCC words.
// Preserves exact optical white-point & neutral gray response: (M_srgb * [v,v,v])^2.2 = M_lin * [v^2.2,...].
// Returns true if the resulting PCC matrix is identity (within +/-1 LSB, safe to bypass PCC).
static inline bool linearToGamma22Pcc(const uint64_t raw[3][3], bool isQ32, bool gammaComp,
                                      uint32_t outPcc[3][3], uint32_t outLinDiag[3] = nullptr)
{
    int64_t q32[3][3];
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            int64_t v = static_cast<int64_t>(raw[r][c]);
            q32[r][c] = isQ32 ? v : (v << 16);
        }
        if (outLinDiag) outLinDiag[r] = q32ToPcc18(q32[r][r]);
    }

    bool isIdentity = true;
    for (int r = 0; r < 3; ++r) {
        if (!gammaComp) {
            for (int c = 0; c < 3; ++c) {
                int32_t w = q32ToS15(q32[r][c]);
                outPcc[r][c] = static_cast<uint32_t>(w) & kPccMask;
                int32_t expect = (r == c) ? kPccUnit : 0;
                if (w != expect) isIdentity = false;
            }
        } else {
            int64_t rowSum = q32[r][0] + q32[r][1] + q32[r][2];
            int32_t srgbSum = powInv22Q32ToS15(rowSum);
            int32_t offSum = 0;
            int32_t rowS15[3] = {0, 0, 0};
            for (int c = 0; c < 3; ++c) {
                if (c == r) continue;
                // Scale off-diagonal terms by 1/2.2 = 5/11 with rounding
                int32_t linS15 = q32ToS15(q32[r][c]);
                int64_t num = static_cast<int64_t>(linS15) * 5LL;
                int32_t scaled = static_cast<int32_t>((num >= 0 ? (num + 5LL) : (num - 5LL)) / 11LL);
                rowS15[c] = scaled;
                offSum += scaled;
            }
            rowS15[r] = srgbSum - offSum;
            for (int c = 0; c < 3; ++c) {
                outPcc[r][c] = clampPcc18(rowS15[c]);
                int32_t expect = (r == c) ? kPccUnit : 0;
                int32_t diff = rowS15[c] - expect;
                if (diff < -1 || diff > 1) isIdentity = false;
            }
        }
    }
    return isIdentity;
}

static inline int32_t pcc18ToS15(uint32_t w)
{
    uint32_t m = w & kPccMask;
    return (m & 0x20000u) ? static_cast<int32_t>(m | ~kPccMask) : static_cast<int32_t>(m);
}

// Write 9 input-grouped PCC words + 3 constant offsets to both DSPP0 and DSPP1 and latch via CTL0.
// mat[out][in] is 3x3 row-major (out=0..2 R,G,B; in=0..2 R,G,B) in S3.15 18-bit masked words.
// When xr10Decode is true, composes XR10 [384..894]/1023 -> [0..1] affine decode:
//   M_eff = mat * (1023/510), C_eff[r] = rowSum(mat[r]) * (-384/510).
static inline bool programBothHalves(volatile uint32_t *mdp, const uint32_t mat[3][3], bool enable,
                                     uint32_t *outReadback0 = nullptr, bool xr10Decode = false,
                                     uint32_t *outConstR = nullptr)
{
    if (!mdp) return false;
    uint32_t eff[3][3];
    uint32_t cOff[3] = {0u, 0u, 0u};
    if (xr10Decode) {
        for (int r = 0; r < 3; ++r) {
            int64_t rowSum = 0;
            for (int c = 0; c < 3; ++c) {
                int64_t v = static_cast<int64_t>(pcc18ToS15(mat[r][c]));
                rowSum += v;
                int64_t num = v * 1023LL;
                int64_t scaled = (num >= 0 ? (num + 255LL) : (num - 255LL)) / 510LL;
                eff[r][c] = clampPcc18(scaled);
            }
            int64_t cnum = -rowSum * 384LL;
            int64_t cval = (cnum >= 0 ? (cnum + 255LL) : (cnum - 255LL)) / 510LL;
            cOff[r] = clampPcc18(cval);
        }
        enable = true;
    } else {
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                eff[r][c] = mat[r][c] & kPccMask;
    }

    // Register order: for each input (R, G, B), write outputs (R, G, B) at +0x10..+0x30
    uint32_t words[9] = {
        eff[0][0], eff[1][0], eff[2][0], // input R -> R, G, B
        eff[0][1], eff[1][1], eff[2][1], // input G -> R, G, B
        eff[0][2], eff[1][2], eff[2][2], // input B -> R, G, B
    };
    const uint32_t bases[2] = { kDspp0PccOff, kDspp1PccOff };
    for (int h = 0; h < 2; ++h) {
        uint32_t base = bases[h];
        mdp[(base + 0x04u) / 4u] = cOff[0] & kPccMask;
        mdp[(base + 0x08u) / 4u] = cOff[1] & kPccMask;
        mdp[(base + 0x0Cu) / 4u] = cOff[2] & kPccMask;
        for (int i = 0; i < 9; ++i) {
            mdp[(base + 0x10u + (uint32_t)i * 4u) / 4u] = words[i] & kPccMask;
        }
        mdp[(base + 0x00u) / 4u] = enable ? 1u : 0u;
    }
    __asm__ volatile("dsb sy" ::: "memory");
    mdp[(kCtl0Off + kCtlDspp0Flush) / 4u] = kDsppPccBit;
    mdp[(kCtl0Off + kCtlDspp1Flush) / 4u] = kDsppPccBit;
    __asm__ volatile("dsb sy" ::: "memory");
    mdp[(kCtl0Off + kCtlFlushOff) / 4u] = kCtlFlushDspp;
    __asm__ volatile("dsb sy" ::: "memory");

    // Verify register writes read back cleanly on both halves
    uint32_t rb0 = mdp[(kDspp0PccOff + 0x10u) / 4u] & kPccMask;
    uint32_t rb1 = mdp[(kDspp1PccOff + 0x10u) / 4u] & kPccMask;
    if (outReadback0) *outReadback0 = rb0;
    if (outConstR) *outConstR = mdp[(kDspp0PccOff + 0x04u) / 4u] & kPccMask;
    return (rb0 == (words[0] & kPccMask)) && (rb1 == (words[0] & kPccMask));
}

} // namespace x1e_pcc
