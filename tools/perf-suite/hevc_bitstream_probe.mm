// SPDX-License-Identifier: BSD-2-Clause-Patent
// hevc_bitstream_probe.mm — 解析 hevc.vcp 输出的 hvcC (VPS/SPS/PPS) 与 IDR/P 帧 Slice Header 比特语法，
// 并实测 4-Tile 拖动场景下的纯 P 帧极限帧率。
#import <Foundation/Foundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <VideoToolbox/VideoToolbox.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <vector>
#include <chrono>
#include <atomic>

struct BitReader {
    std::vector<uint8_t> rbsp;
    size_t bitPos = 0;

    static BitReader fromNal(const uint8_t *nal, size_t len) {
        BitReader br;
        br.rbsp.reserve(len);
        for (size_t i = 0; i < len; ++i) {
            if (i + 2 < len && nal[i] == 0 && nal[i+1] == 0 && nal[i+2] == 3) {
                br.rbsp.push_back(0);
                br.rbsp.push_back(0);
                i += 2; // skip emulation_prevention_three_byte
            } else {
                br.rbsp.push_back(nal[i]);
            }
        }
        return br;
    }

    uint32_t u(int n) {
        uint32_t v = 0;
        for (int i = 0; i < n; ++i) {
            if (bitPos / 8 >= rbsp.size()) return v;
            uint8_t b = (rbsp[bitPos / 8] >> (7 - (bitPos % 8))) & 1u;
            v = (v << 1) | b;
            bitPos++;
        }
        return v;
    }

    uint32_t ue() {
        int zeros = 0;
        while (bitPos / 8 < rbsp.size() && u(1) == 0 && zeros < 31) zeros++;
        return ((1u << zeros) - 1u) + (zeros ? u(zeros) : 0u);
    }

    int32_t se() {
        uint32_t code = ue();
        int32_t v = int32_t((code + 1u) >> 1);
        return (code & 1u) ? v : -v;
    }
};

static void dumpHex(const char *tag, const uint8_t *p, size_t n) {
    printf("%s (%zu B):", tag, n);
    size_t m = n < 40 ? n : 40;
    for (size_t i = 0; i < m; ++i) printf(" %02x", p[i]);
    if (n > m) printf(" ...");
    printf("\n");
}

static void parseSPS(const uint8_t *nal, size_t len) {
    BitReader br = BitReader::fromNal(nal + 2, len - 2);
    uint32_t vps_id = br.u(4);
    uint32_t max_sub_minus1 = br.u(3);
    uint32_t temp_nest = br.u(1);
    // profile_tier_level(1, max_sub_minus1)
    uint32_t g_space = br.u(2), g_tier = br.u(1), g_prof = br.u(5);
    br.u(32); // compat flags
    br.u(48); // constraint flags
    uint32_t g_level = br.u(8);
    std::vector<uint32_t> sp(max_sub_minus1), sl(max_sub_minus1);
    for (uint32_t i = 0; i < max_sub_minus1; ++i) { sp[i] = br.u(1); sl[i] = br.u(1); }
    if (max_sub_minus1 > 0) for (uint32_t i = max_sub_minus1; i < 8; ++i) br.u(2);
    for (uint32_t i = 0; i < max_sub_minus1; ++i) {
        if (sp[i]) { br.u(32); br.u(32); br.u(24); }
        if (sl[i]) br.u(8);
    }
    uint32_t sps_id = br.ue();
    uint32_t chroma = br.ue();
    if (chroma == 3) br.u(1);
    uint32_t pic_w = br.ue(), pic_h = br.ue();
    uint32_t conf = br.u(1);
    if (conf) { br.ue(); br.ue(); br.ue(); br.ue(); }
    uint32_t bit_luma = br.ue() + 8, bit_chroma = br.ue() + 8;
    uint32_t log2_poc_minus4 = br.ue();
    uint32_t sub_order = br.u(1);
    uint32_t max_dpb = 0;
    for (uint32_t i = (sub_order ? 0 : max_sub_minus1); i <= max_sub_minus1; ++i) {
        max_dpb = br.ue(); // sps_max_dec_pic_buffering_minus1
        br.ue(); // sps_max_num_reorder_pics
        br.ue(); // sps_max_latency_increase_plus1
    }
    uint32_t log2_min_cb = br.ue(), log2_diff_cb = br.ue();
    uint32_t log2_min_tb = br.ue(), log2_diff_tb = br.ue();
    uint32_t max_th_inter = br.ue(), max_th_intra = br.ue();
    uint32_t scaling = br.u(1);
    if (scaling) {
        printf("  [NOTE] scaling_list_enabled=1\n");
    }
    uint32_t amp = br.u(1);
    uint32_t sao = br.u(1);
    uint32_t pcm = br.u(1);
    if (pcm) { br.u(4); br.u(4); br.ue(); br.ue(); br.u(1); }
    uint32_t num_st_rps = br.ue();
    printf("SPS: vps=%u sps=%u prof=%u tier=%u lvl=%u %ux%u chroma=%u bit=%u/%u log2_poc=%u max_dpb_m1=%u amp=%u sao=%u num_st_rps=%u (bitPos=%zu)\n",
           vps_id, sps_id, g_prof, g_tier, g_level, pic_w, pic_h, chroma, bit_luma, bit_chroma,
           log2_poc_minus4 + 4, max_dpb, amp, sao, num_st_rps, br.bitPos);
    // Skip short term RPS (assuming simple format if any)
    for (uint32_t idx = 0; idx < num_st_rps; ++idx) {
        uint32_t pred = (idx != 0) ? br.u(1) : 0;
        if (!pred) {
            uint32_t nNeg = br.ue(), nPos = br.ue();
            printf("  st_rps[%u]: nNeg=%u nPos=%u:", idx, nNeg, nPos);
            for (uint32_t j = 0; j < nNeg; ++j) { uint32_t d = br.ue() + 1; uint32_t used = br.u(1); printf(" (-%u,u=%u)", d, used); }
            for (uint32_t j = 0; j < nPos; ++j) { uint32_t d = br.ue() + 1; uint32_t used = br.u(1); printf(" (+%u,u=%u)", d, used); }
            printf("\n");
        } else {
            printf("  st_rps[%u]: inter_ref_pic_set_prediction=1 (stop parse)\n", idx);
            return;
        }
    }
    uint32_t lt_present = br.u(1);
    if (lt_present) {
        uint32_t nLt = br.ue();
        for (uint32_t i = 0; i < nLt; ++i) { br.u(log2_poc_minus4 + 4); br.u(1); }
    }
    uint32_t tmvp = br.u(1);
    uint32_t strong_intra = br.u(1);
    printf("  lt_ref_present=%u temporal_mvp_enabled=%u strong_intra_smoothing=%u\n",
           lt_present, tmvp, strong_intra);
}

static void parseSliceHeader(int frameIdx, const uint8_t *nal, size_t len, uint32_t log2Poc, uint32_t numStRps, bool tmvp) {
    uint8_t nalType = (nal[0] >> 1) & 0x3f;
    BitReader br = BitReader::fromNal(nal + 2, len - 2);
    uint32_t first_slice = br.u(1);
    if (nalType >= 16 && nalType <= 23) br.u(1); // no_output_of_prior_pics_flag
    uint32_t pps_id = br.ue();
    uint32_t slice_type = br.ue(); // 0=B, 1=P, 2=I
    uint32_t poc_lsb = 0, st_sps = 0, st_idx = 0;
    if (nalType != 19 && nalType != 20) {
        poc_lsb = br.u(log2Poc);
        st_sps = br.u(1);
        if (!st_sps) {
            uint32_t nNeg = br.ue(), nPos = br.ue();
            printf("Frame#%d NAL=%u first=%u pps=%u type=%u poc=%u inline_rps(neg=%u pos=%u:",
                   frameIdx, nalType, first_slice, pps_id, slice_type, poc_lsb, nNeg, nPos);
            for (uint32_t j = 0; j < nNeg; ++j) { uint32_t d = br.ue() + 1; uint32_t u = br.u(1); printf(" -%u(u=%u)", d, u); }
            for (uint32_t j = 0; j < nPos; ++j) { uint32_t d = br.ue() + 1; uint32_t u = br.u(1); printf(" +%u(u=%u)", d, u); }
            printf(")");
        } else {
            if (numStRps > 1) {
                int bits = 0; uint32_t t = numStRps - 1; while (t) { bits++; t >>= 1; }
                st_idx = br.u(bits);
            }
            printf("Frame#%d NAL=%u first=%u pps=%u type=%u poc=%u sps_rps_idx=%u",
                   frameIdx, nalType, first_slice, pps_id, slice_type, poc_lsb, st_idx);
        }
        if (tmvp) {
            uint32_t stmvp = br.u(1);
            printf(" slice_tmvp=%u", stmvp);
        }
        printf(" endBit=%zu\n", br.bitPos);
    } else {
        printf("Frame#%d NAL=%u(IDR) first=%u pps=%u type=%u endBit=%zu\n",
               frameIdx, nalType, first_slice, pps_id, slice_type, br.bitPos);
    }
}

struct Ctx {
    int count = 0;
    bool dumpedHvcc = false;
    uint32_t log2Poc = 8;
    uint32_t numStRps = 0;
    bool tmvp = false;
};

static void cb(void *ref, void *fref, OSStatus st, VTEncodeInfoFlags fl, CMSampleBufferRef sb) {
    (void)fref; (void)fl;
    Ctx *c = (Ctx *)ref;
    if (st != noErr || !sb) return;
    if (!c->dumpedHvcc) {
        c->dumpedHvcc = true;
        CMFormatDescriptionRef fd = CMSampleBufferGetFormatDescription(sb);
        size_t count = 0;
        CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(fd, 0, nullptr, nullptr, &count, nullptr);
        printf("HEVC param sets: %zu\n", count);
        for (size_t i = 0; i < count; ++i) {
            const uint8_t *ps = nullptr; size_t psl = 0;
            CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(fd, i, &ps, &psl, nullptr, nullptr);
            uint8_t nt = (ps[0] >> 1) & 0x3f;
            printf("  PS[%zu] nalType=%u len=%zu\n", i, nt, psl);
            dumpHex("   ", ps, psl);
            if (nt == 33) parseSPS(ps, psl);
        }
    }
    CMBlockBufferRef bb = CMSampleBufferGetDataBuffer(sb);
    size_t len = CMBlockBufferGetDataLength(bb);
    std::vector<uint8_t> buf(len);
    CMBlockBufferCopyDataBytes(bb, 0, len, buf.data());
    size_t off = 0;
    while (off + 4 <= len) {
        uint32_t nlen = (uint32_t(buf[off]) << 24) | (uint32_t(buf[off+1]) << 16) |
                        (uint32_t(buf[off+2]) << 8) | uint32_t(buf[off+3]);
        off += 4;
        if (off + nlen > len) break;
        uint8_t nt = (buf[off] >> 1) & 0x3f;
        if (nt <= 23 && c->count < 5) {
            dumpHex("  VCL", buf.data() + off, nlen);
            parseSliceHeader(c->count, buf.data() + off, nlen, 8, 0, true);
        } else if (c->count < 5) {
            printf("  NonVCL frame#%d nalType=%u len=%u\n", c->count, nt, nlen);
        }
        off += nlen;
    }
    c->count++;
}

int main() {
    @autoreleasepool {
        Ctx ctx;
        NSDictionary *spec = @{
            (__bridge NSString *)kVTVideoEncoderSpecification_EncoderID: @"com.apple.videotoolbox.videoencoder.hevc.vcp",
            (__bridge NSString *)kVTVideoEncoderSpecification_EnableHardwareAcceleratedVideoEncoder: @NO,
        };
        NSDictionary *src = @{
            (__bridge NSString *)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_420YpCbCr8BiPlanarFullRange),
            (__bridge NSString *)kCVPixelBufferWidthKey: @(3840),
            (__bridge NSString *)kCVPixelBufferHeightKey: @(544),
        };
        VTCompressionSessionRef vt = nullptr;
        VTCompressionSessionCreate(kCFAllocatorDefault, 3840, 544, kCMVideoCodecType_HEVC,
            (__bridge CFDictionaryRef)spec, (__bridge CFDictionaryRef)src, kCFAllocatorDefault, cb, &ctx, &vt);
        VTSessionSetProperty(vt, kVTCompressionPropertyKey_RealTime, kCFBooleanTrue);
        VTSessionSetProperty(vt, kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse);
        VTSessionSetProperty(vt, kVTCompressionPropertyKey_MaxFrameDelayCount, (__bridge CFTypeRef)@(0));
        VTSessionSetProperty(vt, kVTCompressionPropertyKey_ProfileLevel, kVTProfileLevel_HEVC_Main_AutoLevel);
        VTSessionSetProperty(vt, kVTCompressionPropertyKey_ExpectedFrameRate, (__bridge CFTypeRef)@(60));
        VTSessionSetProperty(vt, kVTCompressionPropertyKey_MaxKeyFrameInterval, (__bridge CFTypeRef)@(300));
        VTSessionSetProperty(vt, CFSTR("NumberOfParallelCores"), (__bridge CFTypeRef)@(4));
        VTSessionSetProperty(vt, CFSTR("InitialQP"), (__bridge CFTypeRef)@(28));
        VTSessionSetProperty(vt, CFSTR("InitialQPI"), (__bridge CFTypeRef)@(28));
        VTSessionSetProperty(vt, kVTCompressionPropertyKey_Quality, (__bridge CFTypeRef)@(0.45f));
        VTCompressionSessionPrepareToEncodeFrames(vt);

        for (int f = 0; f < 5; ++f) {
            CVPixelBufferRef pb = nullptr;
            CVPixelBufferCreate(kCFAllocatorDefault, 3840, 544, kCVPixelFormatType_420YpCbCr8BiPlanarFullRange, nullptr, &pb);
            CVPixelBufferLockBaseAddress(pb, 0);
            uint8_t *y = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 0);
            size_t ys = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
            for (int r = 0; r < 544; ++r) {
                memset(y + r * ys, (r + f * 3) & 0xff, 3840);
                // moving box
                int bx = 200 + f * 40;
                if (r >= 100 && r < 400) memset(y + r * ys + bx, 240, 300);
            }
            uint8_t *uv = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 1);
            memset(uv, 128, CVPixelBufferGetBytesPerRowOfPlane(pb, 1) * 272);
            CVPixelBufferUnlockBaseAddress(pb, 0);
            VTCompressionSessionEncodeFrame(vt, pb, CMTimeMake(f, 60), kCMTimeInvalid, nullptr, nullptr, nullptr);
            CVPixelBufferRelease(pb);
        }
        VTCompressionSessionCompleteFrames(vt, kCMTimePositiveInfinity);
        VTCompressionSessionInvalidate(vt);
        CFRelease(vt);
    }
    return 0;
}
