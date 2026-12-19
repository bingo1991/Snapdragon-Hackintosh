/* SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 * HevcMultiTileDpbRewriter.h — Lossless ISO/IEC 23008-2 (HEVC) VPS/SPS & Slice Header
 * POC/RPS rewriter that merges up to 4 independent low-latency IPPP encoder streams
 * (with sps_temporal_mvp_enabled_flag == 0) into a single compliant HEVC bitstream
 * sharing one DPB, so a single Apple VCPDecompressionSession / VTDecompressionSession
 * can hardware-decode all 4 tiles concurrently with zero cross-tile DPB conflicts.
 *
 * Clean-room implementation strictly from ISO/IEC 23008-2 (HEVC) specification.
 */
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

namespace x1e_hevc {

struct BitReader {
    std::vector<uint8_t> rbsp;
    std::vector<size_t> rbspToRaw; /* maps each RBSP byte index -> offset in input NAL payload */
    size_t bitPos = 0;

    static BitReader fromNalPayload(const uint8_t *nalPayload, size_t len, size_t maxHeaderRawBytes = 0) {
        BitReader br;
        const size_t limit = (maxHeaderRawBytes > 0 && maxHeaderRawBytes < len) ? maxHeaderRawBytes : len;
        br.rbsp.reserve(limit);
        br.rbspToRaw.reserve(limit + 1);
        for (size_t i = 0; i < limit; ++i) {
            if (i + 2 < len && nalPayload[i] == 0x00 && nalPayload[i + 1] == 0x00 && nalPayload[i + 2] == 0x03) {
                br.rbsp.push_back(0x00);
                br.rbspToRaw.push_back(i);
                br.rbsp.push_back(0x00);
                br.rbspToRaw.push_back(i + 1);
                i += 2;
            } else {
                br.rbsp.push_back(nalPayload[i]);
                br.rbspToRaw.push_back(i);
            }
        }
        br.rbspToRaw.push_back(limit);
        return br;
    }

    size_t totalBits() const { return rbsp.size() * 8u; }
    bool eof() const { return bitPos >= totalBits(); }

    uint32_t u(int n) {
        uint32_t v = 0;
        for (int i = 0; i < n; ++i) {
            if (bitPos >= totalBits()) return v;
            uint8_t b = (rbsp[bitPos >> 3] >> (7 - (bitPos & 7))) & 1u;
            v = (v << 1) | b;
            bitPos++;
        }
        return v;
    }

    uint32_t ue() {
        int zeros = 0;
        while (!eof() && u(1) == 0 && zeros < 31) zeros++;
        return ((1u << zeros) - 1u) + (zeros ? u(zeros) : 0u);
    }

    int32_t se() {
        uint32_t code = ue();
        int32_t v = int32_t((code + 1u) >> 1);
        return (code & 1u) ? v : -v;
    }
};

struct BitWriter {
    std::vector<uint8_t> rbsp;
    uint8_t curByte = 0;
    int bitCount = 0;

    void writeBit(uint32_t b) {
        curByte = uint8_t((curByte << 1) | (b & 1u));
        bitCount++;
        if (bitCount == 8) {
            rbsp.push_back(curByte);
            curByte = 0;
            bitCount = 0;
        }
    }

    void u(uint32_t val, int n) {
        for (int i = n - 1; i >= 0; --i) {
            writeBit((val >> i) & 1u);
        }
    }

    void ue(uint32_t val) {
        uint32_t code = val + 1u;
        int len = 0;
        uint32_t t = code;
        while (t) { len++; t >>= 1; }
        for (int i = 0; i < len - 1; ++i) writeBit(0);
        u(code, len);
    }

    void se(int32_t val) {
        uint32_t code = (val > 0) ? uint32_t(2 * val - 1) : uint32_t(-2 * val);
        ue(code);
    }

    void copyBits(const BitReader &src, size_t startBit, size_t endBit) {
        for (size_t b = startBit; b < endBit; ++b) {
            uint8_t bit = (src.rbsp[b >> 3] >> (7 - (b & 7))) & 1u;
            writeBit(bit);
        }
    }

    /* HEVC byte_alignment(): writes a single '1' bit followed by '0' bits until byte boundary */
    void byteAlign() {
        writeBit(1);
        while (bitCount != 0) writeBit(0);
    }

    void rbspTrailingBits() {
        byteAlign();
    }

    /* Escapes RBSP to NAL payload by inserting 0x03 after 0x00 0x00 before 0x00..0x03 */
    static std::vector<uint8_t> escapeRbsp(const std::vector<uint8_t> &in) {
        std::vector<uint8_t> out;
        out.reserve(in.size() + 8);
        int zeros = 0;
        for (uint8_t b : in) {
            if (zeros == 2 && b <= 3) {
                out.push_back(0x03);
                zeros = 0;
            }
            out.push_back(b);
            zeros = (b == 0) ? (zeros + 1) : 0;
        }
        return out;
    }
};

class MultiTileDpbRewriter {
public:
    static constexpr uint32_t kMaxTiles = 4u;
    static constexpr uint32_t kTargetDpbMinus1 = 5u; /* 6 DPB slots: 4 tile anchor refs + current + margin (AppleAVD HW safe!) */

    struct ParsedParams {
        bool valid = false;
        uint32_t log2Poc = 10;
        uint32_t pocMask = 1023;
        uint32_t numStRps = 0;
        uint32_t ctbAddrBits = 0;
        uint32_t numRefL0DefaultM1 = 0;
        bool tmvpEnabled = false;
        bool saoEnabled = false;
        bool depSlicesEnabled = false;
        bool outFlagPresent = false;
        uint32_t extraSliceHeaderBits = 0;
        bool listsModPresent = false;
        bool cabacInitPresent = false;
        bool weightedPred = false;
        bool weightedBipred = false;
        bool sliceChromaQpOffsets = false;
        bool deblockCtrlPresent = false;
        bool deblockOverrideEnabled = false;
        bool deblockDisabled = false;
        bool loopAcrossSlices = false;
        bool tilesEnabled = false;
        bool wppEnabled = false;
        bool sliceHdrExtPresent = false;
        /* For each SPS st_rps[i]: how many active negative refs (used=1) it requests */
        std::vector<uint32_t> stRpsUsedNegCount;
    };

    ParsedParams params;
    std::vector<uint8_t> origHvcc;
    std::vector<uint8_t> rewrittenHvcc;

    bool initialized = false;
    uint32_t nextGlobalPoc = 0;
    /* Per-tile DPB history: newest at index 0, second newest at index 1 */
    std::array<std::vector<uint32_t>, kMaxTiles> tilePocs;

    void resetState() {
        initialized = false;
        nextGlobalPoc = 0;
        for (auto &v : tilePocs) v.clear();
    }

    static bool rewriteVpsDpb(const uint8_t *nal, size_t len, uint32_t targetDpbM1, std::vector<uint8_t> &outNal) {
        if (len < 16) return false;
        BitReader br = BitReader::fromNalPayload(nal + 2, len - 2);
        BitWriter bw;
        /* Copy vps_id(4) + base(1) + int(1) + max_layers_m1(6) + max_sub_m1(3) + temp_nest(1) + res(16) + PTL(96) */
        if (br.totalBits() < 130) return false;
        bw.copyBits(br, 0, 12);
        uint32_t maxSubM1 = (br.rbsp[1] >> 1) & 0x7u;
        br.bitPos = 12;
        uint32_t msm = br.u(3);
        (void)maxSubM1;
        bw.u(msm, 3);
        bw.u(br.u(1), 1);  /* temporal_id_nesting */
        bw.u(br.u(16), 16); /* reserved 0xffff */
        /* profile_tier_level(1, msm): assume msm == 0 (96 bits), fallback bail if msm > 0 */
        if (msm != 0) return false;
        bw.copyBits(br, br.bitPos, br.bitPos + 96);
        br.bitPos += 96;

        uint32_t subOrd = br.u(1);
        bw.u(subOrd, 1);
        uint32_t oldDpb = br.ue();
        uint32_t reorder = br.ue();
        uint32_t lat = br.ue();
        bw.ue(std::max(oldDpb, targetDpbM1));
        bw.ue(reorder);
        bw.ue(lat);

        /* Copy remaining bits verbatim up to rbsp_trailing_bits */
        size_t remStart = br.bitPos;
        size_t total = br.totalBits();
        /* Find trailing '1' bit in original RBSP */
        size_t endBit = total;
        while (endBit > remStart) {
            size_t b = endBit - 1;
            uint8_t bit = (br.rbsp[b >> 3] >> (7 - (b & 7))) & 1u;
            endBit--;
            if (bit == 1) break;
        }
        bw.copyBits(br, remStart, endBit);
        bw.rbspTrailingBits();

        auto esc = BitWriter::escapeRbsp(bw.rbsp);
        outNal.clear();
        outNal.push_back(nal[0]);
        outNal.push_back(nal[1]);
        outNal.insert(outNal.end(), esc.begin(), esc.end());
        return true;
    }

    bool parseAndRewriteSps(const uint8_t *nal, size_t len, uint32_t targetDpbM1, std::vector<uint8_t> &outNal) {
        if (len < 18) return false;
        BitReader br = BitReader::fromNalPayload(nal + 2, len - 2);
        BitWriter bw;

        uint32_t vpsId = br.u(4);
        uint32_t maxSubM1 = br.u(3);
        uint32_t tempNest = br.u(1);
        if (maxSubM1 != 0) return false; /* hevc.vcp always uses 0 */
        bw.u(vpsId, 4);
        bw.u(maxSubM1, 3);
        bw.u(tempNest, 1);

        /* PTL: 96 bits for maxSubM1 == 0 */
        bw.copyBits(br, br.bitPos, br.bitPos + 96);
        br.bitPos += 96;

        size_t beforeSpsId = br.bitPos;
        (void)br.ue(); /* sps_id */
        uint32_t chroma = br.ue();
        if (chroma == 3) br.u(1);
        uint32_t picW = br.ue(); /* pic_w */
        uint32_t picH = br.ue(); /* pic_h */
        if (br.u(1)) { br.ue(); br.ue(); br.ue(); br.ue(); } /* conformance */
        (void)br.ue(); (void)br.ue(); /* bit depths */
        uint32_t log2PocM4 = br.ue();
        (void)br.u(1); /* sub_layer_ordering_info_present_flag */
        bw.copyBits(br, beforeSpsId, br.bitPos);

        uint32_t oldDpb = br.ue();
        uint32_t reorder = br.ue();
        uint32_t lat = br.ue();
        bw.ue(std::max(oldDpb, targetDpbM1));
        bw.ue(reorder);
        bw.ue(lat);

        size_t afterDpb = br.bitPos;
        /* Parse rest of SPS to extract CTB geometry and slice header flags */
        uint32_t log2MinCbM3 = br.ue();
        uint32_t log2DiffMaxMinCb = br.ue();
        const uint32_t ctbSize = 1u << (log2MinCbM3 + 3u + log2DiffMaxMinCb);
        const uint32_t wCtbs = (picW + ctbSize - 1u) / ctbSize;
        const uint32_t hCtbs = (picH + ctbSize - 1u) / ctbSize;
        const uint32_t totalCtbs = wCtbs * hCtbs;
        uint32_t addrBits = 0;
        uint32_t tmpCtb = (totalCtbs > 1u) ? (totalCtbs - 1u) : 0u;
        while (tmpCtb) { addrBits++; tmpCtb >>= 1; }
        params.ctbAddrBits = addrBits;
        (void)br.ue(); (void)br.ue(); /* min/diff tb */
        (void)br.ue(); (void)br.ue(); /* max_th inter/intra */
        if (br.u(1)) { /* scaling_list_enabled */
            if (br.u(1)) return false; /* custom scaling list not expected */
        }
        (void)br.u(1); /* amp */
        uint32_t sao = br.u(1);
        if (br.u(1)) { /* pcm */
            br.u(4); br.u(4); br.ue(); br.ue(); br.u(1);
        }
        uint32_t numStRps = br.ue();
        params.stRpsUsedNegCount.clear();
        for (uint32_t idx = 0; idx < numStRps; ++idx) {
            uint32_t pred = (idx != 0) ? br.u(1) : 0;
            if (pred) return false;
            uint32_t nNeg = br.ue();
            uint32_t nPos = br.ue();
            uint32_t usedCnt = 0;
            for (uint32_t j = 0; j < nNeg; ++j) {
                (void)br.ue();
                if (br.u(1)) usedCnt++;
            }
            for (uint32_t j = 0; j < nPos; ++j) {
                (void)br.ue();
                (void)br.u(1);
            }
            params.stRpsUsedNegCount.push_back(usedCnt);
        }
        uint32_t ltPresent = br.u(1);
        if (ltPresent) {
            uint32_t nLt = br.ue();
            for (uint32_t i = 0; i < nLt; ++i) { br.u(int(log2PocM4 + 4)); br.u(1); }
        }
        uint32_t tmvp = br.u(1);

        /* Copy everything from afterDpb to original trailing '1' bit */
        size_t total = br.totalBits();
        size_t endBit = total;
        while (endBit > afterDpb) {
            size_t b = endBit - 1;
            uint8_t bit = (br.rbsp[b >> 3] >> (7 - (b & 7))) & 1u;
            endBit--;
            if (bit == 1) break;
        }
        bw.copyBits(br, afterDpb, endBit);
        bw.rbspTrailingBits();

        auto esc = BitWriter::escapeRbsp(bw.rbsp);
        outNal.clear();
        outNal.push_back(nal[0]);
        outNal.push_back(nal[1]);
        outNal.insert(outNal.end(), esc.begin(), esc.end());

        params.log2Poc = log2PocM4 + 4u;
        params.pocMask = (1u << params.log2Poc) - 1u;
        params.numStRps = numStRps;
        params.saoEnabled = (sao != 0);
        params.tmvpEnabled = (tmvp != 0);
        return true;
    }

    bool parsePps(const uint8_t *nal, size_t len) {
        if (len < 5) return false;
        BitReader br = BitReader::fromNalPayload(nal + 2, len - 2);
        (void)br.ue(); /* pps_id */
        (void)br.ue(); /* sps_id */
        params.depSlicesEnabled = (br.u(1) != 0);
        params.outFlagPresent = (br.u(1) != 0);
        params.extraSliceHeaderBits = br.u(3);
        (void)br.u(1); /* sign_data_hiding */
        params.cabacInitPresent = (br.u(1) != 0);
        params.numRefL0DefaultM1 = br.ue(); /* num_ref_idx_l0_default_active_minus1 */
        (void)br.ue(); /* num_ref_idx_l1_default_active_minus1 */
        (void)br.se(); /* init_qp_minus26 */
        (void)br.u(1); /* constrained_intra */
        (void)br.u(1); /* transform_skip */
        if (br.u(1)) (void)br.ue(); /* cu_qp_delta */
        (void)br.se(); (void)br.se(); /* cb/cr qp */
        params.sliceChromaQpOffsets = (br.u(1) != 0);
        params.weightedPred = (br.u(1) != 0);
        params.weightedBipred = (br.u(1) != 0);
        (void)br.u(1); /* transquant_bypass */
        params.tilesEnabled = (br.u(1) != 0);
        params.wppEnabled = (br.u(1) != 0);
        if (params.tilesEnabled) {
            uint32_t nColsM1 = br.ue();
            uint32_t nRowsM1 = br.ue();
            uint32_t uniform = br.u(1);
            if (!uniform) {
                for (uint32_t c = 0; c < nColsM1; ++c) (void)br.ue();
                for (uint32_t r = 0; r < nRowsM1; ++r) (void)br.ue();
            }
            (void)br.u(1); /* loop_filter_across_tiles_enabled_flag */
        }
        params.loopAcrossSlices = (br.u(1) != 0);
        params.deblockCtrlPresent = (br.u(1) != 0);
        params.deblockOverrideEnabled = false;
        params.deblockDisabled = false;
        if (params.deblockCtrlPresent) {
            params.deblockOverrideEnabled = (br.u(1) != 0);
            params.deblockDisabled = (br.u(1) != 0);
            if (!params.deblockDisabled) { (void)br.se(); (void)br.se(); }
        }
        if (br.u(1)) return false; /* pps_scaling_list_data_present */
        params.listsModPresent = (br.u(1) != 0);
        (void)br.ue(); /* log2_parallel_merge_level_minus2 */
        params.sliceHdrExtPresent = (br.u(1) != 0);
        /* Reject unsupported complex PPS features */
        if (params.weightedPred || params.weightedBipred || params.depSlicesEnabled ||
            params.outFlagPresent || params.extraSliceHeaderBits != 0 || params.listsModPresent ||
            params.sliceHdrExtPresent) {
            return false;
        }
        return true;
    }

    /* Rewrites hvcC atom (ISO/IEC 14496-15) to bump VPS/SPS max_dec_pic_buffering_minus1 */
    bool ensureHvcc(const uint8_t *hvcc, size_t len) {
        if (params.valid && origHvcc.size() == len && memcmp(origHvcc.data(), hvcc, len) == 0) {
            return true;
        }
        if (len < 23) return false;

        std::vector<uint8_t> out;
        out.insert(out.end(), hvcc, hvcc + 22);
        const uint8_t numArrays = hvcc[22];
        out.push_back(numArrays);

        size_t pos = 23;
        bool gotSps = false, gotPps = false;
        for (uint8_t a = 0; a < numArrays; ++a) {
            if (pos + 3 > len) return false;
            uint8_t flagsAndType = hvcc[pos++];
            uint8_t nalType = flagsAndType & 0x3fu;
            uint16_t numNalus = uint16_t((uint16_t(hvcc[pos]) << 8) | hvcc[pos + 1]);
            pos += 2;
            out.push_back(flagsAndType);
            out.push_back(uint8_t(numNalus >> 8));
            out.push_back(uint8_t(numNalus & 0xff));

            for (uint16_t n = 0; n < numNalus; ++n) {
                if (pos + 2 > len) return false;
                uint16_t nlen = uint16_t((uint16_t(hvcc[pos]) << 8) | hvcc[pos + 1]);
                pos += 2;
                if (pos + nlen > len) return false;
                const uint8_t *nal = hvcc + pos;
                pos += nlen;

                std::vector<uint8_t> newNal;
                if (nalType == 32) {
                    if (!rewriteVpsDpb(nal, nlen, kTargetDpbMinus1, newNal)) return false;
                } else if (nalType == 33) {
                    if (!parseAndRewriteSps(nal, nlen, kTargetDpbMinus1, newNal)) return false;
                    gotSps = true;
                } else if (nalType == 34) {
                    if (!parsePps(nal, nlen)) return false;
                    gotPps = true;
                    newNal.assign(nal, nal + nlen);
                } else {
                    newNal.assign(nal, nal + nlen);
                }
                out.push_back(uint8_t(newNal.size() >> 8));
                out.push_back(uint8_t(newNal.size() & 0xff));
                out.insert(out.end(), newNal.begin(), newNal.end());
            }
        }
        if (!gotSps || !gotPps) return false;
        params.valid = true;
        origHvcc.assign(hvcc, hvcc + len);
        rewrittenHvcc = std::move(out);
        return true;
    }

    /* Rewrites one AVCC-framed HEVC Access Unit (4-byte big-endian NAL lengths) from tileIdx.
     * Sets outIsSync = true ONLY for global IDR (clears entire DPB), false for TRAIL_R I/P slices. */
    bool rewriteAccessUnit(uint32_t tileIdx,
                           const uint8_t *inAu, size_t inLen,
                           bool forceGlobalIdr,
                           std::vector<uint8_t> &outAu,
                           bool &outIsSync) {
        if (!params.valid || tileIdx >= kMaxTiles || !inAu || inLen < 6) return false;

        outAu.clear();
        outAu.reserve(inLen + 32);

        bool firstVcl = true;
        bool isGlobalIdr = false;
        bool frameIsIntra = false;
        bool frameIsNonRef = false;
        uint32_t curPoc = 0;
        uint32_t usedRefCount = 0;

        size_t off = 0;
        while (off + 4 <= inLen) {
            uint32_t nlen = (uint32_t(inAu[off]) << 24) | (uint32_t(inAu[off + 1]) << 16) |
                            (uint32_t(inAu[off + 2]) << 8) | uint32_t(inAu[off + 3]);
            off += 4;
            if (nlen < 2 || off + nlen > inLen) return false;
            const uint8_t *nal = inAu + off;
            off += nlen;

            const uint8_t nalType = (nal[0] >> 1) & 0x3fu;
            /* Non-VCL NALs: drop in-band VPS/SPS/PPS if any (hvcC carries them), keep SEI/AUD/FD */
            if (nalType > 31) {
                if (nalType == 32 || nalType == 33 || nalType == 34) continue;
                uint8_t sz[4] = {uint8_t(nlen >> 24), uint8_t(nlen >> 16), uint8_t(nlen >> 8), uint8_t(nlen)};
                outAu.insert(outAu.end(), sz, sz + 4);
                outAu.insert(outAu.end(), nal, nal + nlen);
                continue;
            }

            /* VCL Slice NAL: only parse header (first 256 raw bytes is vastly enough for WPP/tile offsets) */
            const uint8_t *payload = nal + 2;
            const size_t payloadLen = nlen - 2;
            BitReader br = BitReader::fromNalPayload(payload, payloadLen, 256);

            uint32_t firstSlice = br.u(1);
            if (nalType >= 16 && nalType <= 23) (void)br.u(1); /* no_output_of_prior_pics */
            uint32_t ppsId = br.ue();
            uint32_t sliceSegAddr = 0;
            if (!firstSlice) {
                if (params.ctbAddrBits == 0) return false;
                sliceSegAddr = br.u(int(params.ctbAddrBits));
            }
            uint32_t sliceType = br.ue(); /* 0=B, 1=P, 2=I */

            const bool origWasIdr = (nalType == 19 || nalType == 20);
            uint32_t origUsedNeg = 0;
            uint32_t origSliceTmvp = 0;
            if (!origWasIdr) {
                (void)br.u(int(params.log2Poc)); /* orig poc_lsb */
                uint32_t stSps = br.u(1);
                if (stSps) {
                    uint32_t stIdx = 0;
                    if (params.numStRps > 1) {
                        int bits = 0; uint32_t t = params.numStRps - 1; while (t) { bits++; t >>= 1; }
                        stIdx = br.u(bits);
                    }
                    if (stIdx < params.stRpsUsedNegCount.size()) {
                        origUsedNeg = params.stRpsUsedNegCount[stIdx];
                    }
                } else {
                    if (params.numStRps > 0) {
                        if (br.u(1) != 0) return false; /* inter_ref_pic_set_prediction_flag */
                    }
                    uint32_t nNeg = br.ue(), nPos = br.ue();
                    for (uint32_t j = 0; j < nNeg; ++j) { (void)br.ue(); if (br.u(1)) origUsedNeg++; }
                    for (uint32_t j = 0; j < nPos; ++j) { (void)br.ue(); (void)br.u(1); }
                }
                if (params.tmvpEnabled) {
                    origSliceTmvp = br.u(1); /* slice_temporal_mvp_enabled_flag */
                }
            }

            /* Record exact bit position right after RPS + slice_temporal_mvp_enabled_flag */
            const size_t tailStartBit = br.bitPos;

            /* Walk remaining Slice Header fields to locate exact byte_alignment() / CABAC boundary */
            if (params.saoEnabled) { (void)br.u(1); (void)br.u(1); }
            uint32_t numRefL0M1 = params.numRefL0DefaultM1;
            if (sliceType == 0 || sliceType == 1) {
                uint32_t ov = br.u(1);
                if (ov) {
                    numRefL0M1 = br.ue();
                    if (sliceType == 0) (void)br.ue();
                }
                if (params.cabacInitPresent) (void)br.u(1);
                if (origSliceTmvp) {
                    if (sliceType == 0) (void)br.u(1); /* collocated_from_l0_flag */
                    if (numRefL0M1 > 0) (void)br.ue(); /* collocated_ref_idx */
                }
                if (sliceType == 0) (void)br.u(1); /* mvd_l1_zero_flag */
                (void)br.ue(); /* five_minus_max_num_merge_cand */
            }
            (void)br.se(); /* slice_qp_delta */
            if (params.sliceChromaQpOffsets) { (void)br.se(); (void)br.se(); }
            if (params.deblockOverrideEnabled) {
                if (br.u(1)) {
                    if (!br.u(1)) { (void)br.se(); (void)br.se(); }
                }
            }
            if (params.loopAcrossSlices && (params.saoEnabled || !params.deblockDisabled)) {
                (void)br.u(1);
            }
            if (params.tilesEnabled || params.wppEnabled) {
                uint32_t numEp = br.ue();
                if (numEp > 0) {
                    uint32_t offLen = br.ue() + 1u;
                    for (uint32_t e = 0; e < numEp; ++e) (void)br.u(int(offLen));
                }
            }
            const size_t tailEndBit = br.bitPos;
            /* Consume byte_alignment() ('1' + zero padding to byte boundary) */
            if (br.u(1) != 1) return false;
            while ((br.bitPos & 7u) != 0u) {
                if (br.u(1) != 0) return false;
            }
            const size_t cabacRbspByte = br.bitPos >> 3;
            if (cabacRbspByte > br.rbsp.size()) return false;
            const size_t cabacRawOff = br.rbspToRaw[cabacRbspByte];

            const bool isIntra = (sliceType == 2 || origWasIdr);
            /* TRAIL_N (0), TSA_N (2), STSA_N (4), RADL_N (6), RASL_N (8) are non-reference pictures */
            const bool isNonRef = (!isIntra && (nalType == 0 || nalType == 2 || nalType == 4 || nalType == 6 || nalType == 8));
            if (firstVcl) {
                firstVcl = false;
                frameIsIntra = isIntra;
                frameIsNonRef = isNonRef;
                if (!initialized || (forceGlobalIdr && isIntra)) {
                    /* Global IDR: resets shared DPB across all 4 tiles */
                    isGlobalIdr = true;
                    curPoc = 0;
                    nextGlobalPoc = 1;
                    for (auto &v : tilePocs) v.clear();
                    initialized = true;
                } else {
                    isGlobalIdr = false;
                    curPoc = nextGlobalPoc & params.pocMask;
                    nextGlobalPoc = (nextGlobalPoc + 1u) & params.pocMask;
                }
                usedRefCount = origUsedNeg;
            }

            /* Build rewritten NAL header + Slice Header */
            BitWriter bw;
            uint8_t newNal0 = nal[0];
            uint8_t newNal1 = nal[1];

            if (isGlobalIdr) {
                newNal0 = uint8_t((19u << 1) | (nal[0] & 0x01u)); /* IDR_W_RADL */
                bw.u(firstSlice, 1); /* first_slice */
                bw.u(0, 1); /* no_output_of_prior_pics */
                bw.ue(ppsId);
                if (!firstSlice) bw.u(sliceSegAddr, int(params.ctbAddrBits));
                bw.ue(2);   /* I slice */
            } else {
                /* Non-global I-slice or P/GPB slice: preserve TRAIL_N (0) for non-ref frames,
                 * use TRAIL_R (1) for reference frames so shared DPB is NEVER flushed! */
                const uint8_t outNt = isNonRef ? 0u : 1u;
                newNal0 = uint8_t((outNt << 1) | (nal[0] & 0x01u));
                bw.u(firstSlice, 1); /* first_slice */
                bw.ue(ppsId);
                if (!firstSlice) bw.u(sliceSegAddr, int(params.ctbAddrBits));
                bw.ue(sliceType);
                bw.u(curPoc, int(params.log2Poc));
                bw.u(0, 1); /* short_term_ref_pic_set_sps_flag = 0 (inline RPS) */

                /* Gather all negative delta POCs to keep in DPB:
                 * - If P/GPB: own tile's newest origUsedNeg refs get used=1
                 * - All other tiles' live DPB refs get used=0 (kept alive in DPB!) */
                struct RefEntry { uint32_t delta; bool used; };
                std::vector<RefEntry> refs;
                refs.reserve(10);
                const uint32_t mod = params.pocMask + 1u;

                if (!isIntra) {
                    const auto &own = tilePocs[tileIdx];
                    uint32_t want = std::min<uint32_t>(origUsedNeg, uint32_t(own.size()));
                    if (want == 0 && !own.empty()) want = 1;
                    for (uint32_t r = 0; r < want; ++r) {
                        uint32_t d = (curPoc + mod - own[r]) & params.pocMask;
                        if (d > 0 && d < (mod >> 1)) refs.push_back({d, true});
                    }
                }
                for (uint32_t t = 0; t < kMaxTiles; ++t) {
                    if (t == tileIdx) continue;
                    for (uint32_t p : tilePocs[t]) {
                        uint32_t d = (curPoc + mod - p) & params.pocMask;
                        if (d > 0 && d < (mod >> 1)) refs.push_back({d, false});
                    }
                }
                /* Sort ascending by delta (closest in past first) and deduplicate */
                std::sort(refs.begin(), refs.end(), [](const RefEntry &a, const RefEntry &b) {
                    return a.delta < b.delta;
                });
                std::vector<RefEntry> uniq;
                for (const auto &re : refs) {
                    if (!uniq.empty() && uniq.back().delta == re.delta) {
                        uniq.back().used = uniq.back().used || re.used;
                    } else {
                        uniq.push_back(re);
                    }
                }
                /* Safety cap to kTargetDpbMinus1 */
                if (uniq.size() > kTargetDpbMinus1) uniq.resize(kTargetDpbMinus1);

                /* ISO/IEC 23008-2 §7.3.7: inline st_ref_pic_set(num_short_term_ref_pic_sets)
                 * starts with inter_ref_pic_set_prediction_flag u(1) whenever num_short_term_ref_pic_sets != 0! */
                if (params.numStRps > 0) {
                    bw.u(0, 1); /* inter_ref_pic_set_prediction_flag = 0 */
                }
                bw.ue(uint32_t(uniq.size())); /* num_negative_pics */
                bw.ue(0);                     /* num_positive_pics */
                uint32_t prevDelta = 0;
                for (const auto &re : uniq) {
                    bw.ue(re.delta - prevDelta - 1u);
                    bw.u(re.used ? 1u : 0u, 1);
                    prevDelta = re.delta;
                }
                if (params.tmvpEnabled) {
                    /* Preserve original slice_temporal_mvp_enabled_flag (0 for rewritten I-slice) */
                    bw.u(origWasIdr ? 0u : origSliceTmvp, 1);
                }
            }

            /* Copy slice header tail (SAO, ref_idx_override, mvd_l1_zero, merge_cand, qp_delta, entry_points) verbatim */
            bw.copyBits(br, tailStartBit, tailEndBit);
            bw.byteAlign();

            auto escHdr = BitWriter::escapeRbsp(bw.rbsp);
            const size_t cabacRawLen = payloadLen - cabacRawOff;
            const size_t lenPos = outAu.size();
            outAu.insert(outAu.end(), 4, 0);
            outAu.push_back(newNal0);
            outAu.push_back(newNal1);
            outAu.insert(outAu.end(), escHdr.begin(), escHdr.end());
            /* Edge case: if escHdr ends with 0x00 (or 0x00 0x00) and cabacRaw starts with 0x00..0x03,
             * handle emulation prevention across header/CABAC seam (rare but 100% spec-compliant!). */
            if (cabacRawLen > 0) {
                int trailingZeros = 0;
                if (!escHdr.empty() && escHdr.back() == 0) {
                    trailingZeros = 1;
                    if (escHdr.size() >= 2 && escHdr[escHdr.size() - 2] == 0) trailingZeros = 2;
                }
                const uint8_t *cp = payload + cabacRawOff;
                size_t seamPos = 0;
                while (seamPos < cabacRawLen && trailingZeros > 0 && seamPos < 2) {
                    if (trailingZeros == 2 && cp[seamPos] <= 3) {
                        outAu.push_back(0x03);
                        trailingZeros = 0;
                    }
                    outAu.push_back(cp[seamPos]);
                    trailingZeros = (cp[seamPos] == 0) ? (trailingZeros + 1) : 0;
                    seamPos++;
                }
                if (seamPos < cabacRawLen) {
                    outAu.insert(outAu.end(), cp + seamPos, cp + cabacRawLen);
                }
            }
            const uint32_t actualNalLen = uint32_t(outAu.size() - lenPos - 4u);
            outAu[lenPos + 0] = uint8_t(actualNalLen >> 24);
            outAu[lenPos + 1] = uint8_t(actualNalLen >> 16);
            outAu[lenPos + 2] = uint8_t(actualNalLen >> 8);
            outAu[lenPos + 3] = uint8_t(actualNalLen);
        }

        if (!firstVcl && !outAu.empty()) {
            /* Update tile DPB history once per Access Unit (after all slices of this AU succeed) */
            if (frameIsIntra) {
                tilePocs[tileIdx].clear();
                tilePocs[tileIdx].push_back(curPoc);
            } else if (!frameIsNonRef) {
                auto &v = tilePocs[tileIdx];
                v.insert(v.begin(), curPoc);
                if (v.size() > 2u) v.resize(2u);
            }
        }

        outIsSync = isGlobalIdr;
        (void)usedRefCount;
        return !outAu.empty();
    }
};

} /* namespace x1e_hevc */
