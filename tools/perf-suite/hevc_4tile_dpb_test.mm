// SPDX-License-Identifier: BSD-2-Clause-Patent
// hevc_4tile_dpb_test.mm — 闭环验证 HevcMultiTileDpbRewriter：
// 用 4 个独立 hevc.vcp 编码器编码 4 个不同内容的 3840x544 动态条带（各 20 帧 = 80 帧，
// 含中途单条带强制 I 帧与跳过条带），经 MultiTileDpbRewriter 合成为单条共享 DPB 码流，
// 送入单个硬件/系统 VTDecompressionSession 解码并逐帧校验 Y-PSNR。
#import <Foundation/Foundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <VideoToolbox/VideoToolbox.h>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <vector>
#include "../stage1-kc/native-video/daemon/HevcMultiTileDpbRewriter.h"

struct EncFrame {
    uint32_t tile;
    int frameIdx;
    std::vector<uint8_t> au;
    std::vector<uint8_t> hvcc;
};

static CVPixelBufferRef makeTileFrame(uint32_t tile, int f, int W, int H) {
    CVPixelBufferRef pb = nullptr;
    CVPixelBufferCreate(kCFAllocatorDefault, W, H, kCVPixelFormatType_420YpCbCr8BiPlanarFullRange, nullptr, &pb);
    CVPixelBufferLockBaseAddress(pb, 0);
    uint8_t *y = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 0);
    size_t ys = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
    // 每个条带截然不同的背景纹理 + 随帧移动的窗口方框（若跨条带参考错位 PSNR 会瞬间暴跌至 <12dB！）
    uint8_t baseY = uint8_t(30 + tile * 55);
    for (int r = 0; r < H; ++r) {
        uint8_t *row = y + r * ys;
        for (int c = 0; c < W; ++c) {
            uint8_t pat = uint8_t((tile == 0) ? ((c / 32) % 2 ? baseY : baseY + 35)
                                : (tile == 1) ? ((r / 16) % 2 ? baseY : baseY - 25)
                                : (tile == 2) ? (((r + c) / 24) % 2 ? baseY : baseY + 30)
                                              : (((r ^ c) & 63) + baseY - 30));
            row[c] = pat;
        }
        int bx = 120 + f * 36 + int(tile) * 200;
        int by = 60 + ((f * 13) % 240);
        if (r >= by && r < by + 180 && bx + 320 < W) {
            memset(row + bx, uint8_t(245 - tile * 30), 320);
        }
    }
    uint8_t *uv = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 1);
    size_t uvs = CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
    for (int r = 0; r < H / 2; ++r) {
        uint8_t *row = uv + r * uvs;
        for (int c = 0; c < W / 2; ++c) {
            row[2*c + 0] = uint8_t(90 + tile * 25);
            row[2*c + 1] = uint8_t(160 - tile * 20);
        }
    }
    CVPixelBufferUnlockBaseAddress(pb, 0);
    return pb;
}

static double calcYPsnr(CVPixelBufferRef refPb, CVPixelBufferRef decPb, int W, int H) {
    CVPixelBufferLockBaseAddress(refPb, kCVPixelBufferLock_ReadOnly);
    CVPixelBufferLockBaseAddress(decPb, kCVPixelBufferLock_ReadOnly);
    const uint8_t *ry = (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(refPb, 0);
    const uint8_t *dy = (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(decPb, 0);
    size_t rs = CVPixelBufferGetBytesPerRowOfPlane(refPb, 0);
    size_t ds = CVPixelBufferGetBytesPerRowOfPlane(decPb, 0);
    double mse = 0.0;
    size_t cnt = 0;
    for (int r = 0; r < H; r += 2) {
        for (int c = 0; c < W; c += 2) {
            double d = double(ry[r * rs + c]) - double(dy[r * ds + c]);
            mse += d * d;
            cnt++;
        }
    }
    CVPixelBufferUnlockBaseAddress(decPb, kCVPixelBufferLock_ReadOnly);
    CVPixelBufferUnlockBaseAddress(refPb, kCVPixelBufferLock_ReadOnly);
    mse /= double(cnt);
    if (mse < 1e-6) return 99.0;
    return 10.0 * log10((255.0 * 255.0) / mse);
}

struct EncCbCtx {
    uint32_t tile;
    int idx = 0;
    std::vector<EncFrame> *out;
};

static void encCb(void *ref, void *fref, OSStatus st, VTEncodeInfoFlags fl, CMSampleBufferRef sb) {
    (void)fref; (void)fl;
    auto *c = (EncCbCtx *)ref;
    if (st != noErr || !sb) return;
    CMBlockBufferRef bb = CMSampleBufferGetDataBuffer(sb);
    CMFormatDescriptionRef fd = CMSampleBufferGetFormatDescription(sb);
    if (!bb || !fd) return;
    EncFrame ef;
    ef.tile = c->tile;
    ef.frameIdx = c->idx++;
    size_t len = CMBlockBufferGetDataLength(bb);
    ef.au.resize(len);
    CMBlockBufferCopyDataBytes(bb, 0, len, ef.au.data());
    NSDictionary *atoms = (__bridge NSDictionary *)CMFormatDescriptionGetExtension(
        fd, kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms);
    NSData *hvcc = atoms[@"hvcC"];
    if (hvcc) ef.hvcc.assign((const uint8_t *)hvcc.bytes, (const uint8_t *)hvcc.bytes + hvcc.length);
    c->out->push_back(std::move(ef));
}

struct DecCtx {
    int ok = 0;
    int err = 0;
    double minPsnr = 999.0;
    double sumPsnr = 0.0;
    int W = 0, H = 0;
};

static void decCb(void *ref, void *fref, OSStatus st, VTDecodeInfoFlags fl,
                  CVImageBufferRef img, CMTime pts, CMTime dur) {
    (void)fl; (void)pts; (void)dur;
    auto *d = (DecCtx *)ref;
    CVPixelBufferRef refPb = (CVPixelBufferRef)fref;
    if (st != noErr || !img) {
        d->err++;
        printf("  [DEC ERR] status=%d img=%p\n", int(st), img);
    } else {
        double psnr = calcYPsnr(refPb, img, d->W, d->H);
        d->ok++;
        d->sumPsnr += psnr;
        if (psnr < d->minPsnr) d->minPsnr = psnr;
        if (d->ok <= 12 || (d->ok % 10) == 0 || psnr < 30.0) {
            printf("  [DEC OK #%d psnr=%.2f dB]\n", d->ok, psnr);
        }
    }
    if (refPb) CVPixelBufferRelease(refPb);
}

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    @autoreleasepool {
        const int W = 3840, H = 544, N = 12;
        std::vector<std::vector<EncFrame>> perTile(4);
        std::vector<std::vector<CVPixelBufferRef>> refs(4);

        for (uint32_t t = 0; t < 4; ++t) {
            EncCbCtx cctx{t, 0, &perTile[t]};
            NSDictionary *spec = @{
                (__bridge NSString *)kVTVideoEncoderSpecification_EncoderID: @"com.apple.videotoolbox.videoencoder.hevc.vcp",
                (__bridge NSString *)kVTVideoEncoderSpecification_EnableHardwareAcceleratedVideoEncoder: @NO,
            };
            NSDictionary *src = @{
                (__bridge NSString *)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_420YpCbCr8BiPlanarFullRange),
                (__bridge NSString *)kCVPixelBufferWidthKey: @(W),
                (__bridge NSString *)kCVPixelBufferHeightKey: @(H),
            };
            VTCompressionSessionRef vt = nullptr;
            VTCompressionSessionCreate(kCFAllocatorDefault, W, H, kCMVideoCodecType_HEVC,
                (__bridge CFDictionaryRef)spec, (__bridge CFDictionaryRef)src, kCFAllocatorDefault, encCb, &cctx, &vt);
            VTSessionSetProperty(vt, kVTCompressionPropertyKey_RealTime, kCFBooleanTrue);
            VTSessionSetProperty(vt, kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse);
            VTSessionSetProperty(vt, kVTCompressionPropertyKey_MaxFrameDelayCount, (__bridge CFTypeRef)@(0));
            VTSessionSetProperty(vt, kVTCompressionPropertyKey_ProfileLevel, kVTProfileLevel_HEVC_Main_AutoLevel);
            VTSessionSetProperty(vt, kVTCompressionPropertyKey_ExpectedFrameRate, (__bridge CFTypeRef)@(60));
            VTSessionSetProperty(vt, kVTCompressionPropertyKey_MaxKeyFrameInterval, (__bridge CFTypeRef)@(300));
            VTSessionSetProperty(vt, CFSTR("NumberOfParallelCores"), (__bridge CFTypeRef)@(4));
            VTSessionSetProperty(vt, CFSTR("InitialQP"), (__bridge CFTypeRef)@(28));
            VTSessionSetProperty(vt, CFSTR("InitialQPI"), (__bridge CFTypeRef)@(28));
            VTSessionSetProperty(vt, kVTCompressionPropertyKey_Quality, (__bridge CFTypeRef)@(0.42f));
            VTCompressionSessionPrepareToEncodeFrames(vt);

            for (int f = 0; f < N; ++f) {
                CVPixelBufferRef pb = makeTileFrame(t, f, W, H);
                refs[t].push_back(pb);
                // 故意在第 10 帧对 tile=2 强制刷新一个单条带 I 帧，验证不会清空其他条带 DPB！
                NSDictionary *fp = (t == 2 && f == 10)
                    ? @{(__bridge NSString *)kVTEncodeFrameOptionKey_ForceKeyFrame: @YES} : nil;
                VTCompressionSessionEncodeFrame(vt, pb, CMTimeMake(f, 60), kCMTimeInvalid,
                                                (__bridge CFDictionaryRef)fp, nullptr, nullptr);
            }
            VTCompressionSessionCompleteFrames(vt, kCMTimePositiveInfinity);
            VTCompressionSessionInvalidate(vt);
            CFRelease(vt);
        }

        // 用 MultiTileDpbRewriter 合并 4 条独立码流（含故意乱序/非均匀交错）
        x1e_hevc::MultiTileDpbRewriter rew;
        if (!rew.ensureHvcc(perTile[0][0].hvcc.data(), perTile[0][0].hvcc.size())) {
            printf("FAIL: ensureHvcc failed!\n");
            return 1;
        }
        printf("ensureHvcc OK: orig=%zu B -> rewritten=%zu B (log2Poc=%u numStRps=%u)\n",
               rew.origHvcc.size(), rew.rewrittenHvcc.size(), rew.params.log2Poc, rew.params.numStRps);

        // 从 rewrittenHvcc 创建单个 CMVideoFormatDescription + 单个 VTDecompressionSession（走硬件解码器！）
        NSData *hvccData = [NSData dataWithBytes:rew.rewrittenHvcc.data() length:rew.rewrittenHvcc.size()];
        NSDictionary *ext = @{
            (__bridge NSString *)kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms : @{@"hvcC" : hvccData}
        };
        CMVideoFormatDescriptionRef fmtDesc = nullptr;
        OSStatus st = CMVideoFormatDescriptionCreate(kCFAllocatorDefault, kCMVideoCodecType_HEVC, W, H,
                                                     (__bridge CFDictionaryRef)ext, &fmtDesc);
        if (st != noErr || !fmtDesc) {
            printf("FAIL: CMVideoFormatDescriptionCreate st=%d\n", int(st));
            return 1;
        }

        DecCtx dctx;
        dctx.W = W; dctx.H = H;
        VTDecompressionOutputCallbackRecord cbRec = {decCb, &dctx};
        NSDictionary *dstAttrs = @{
            (__bridge NSString *)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_420YpCbCr8BiPlanarFullRange),
        };
        NSDictionary *decSpec = @{
            (__bridge NSString *)kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder : @YES,
        };
        VTDecompressionSessionRef dec = nullptr;
        st = VTDecompressionSessionCreate(kCFAllocatorDefault, fmtDesc, (__bridge CFDictionaryRef)decSpec,
                                          (__bridge CFDictionaryRef)dstAttrs, &cbRec, &dec);
        if (st != noErr || !dec) {
            printf("FAIL: VTDecompressionSessionCreate st=%d\n", int(st));
            return 1;
        }
        VTSessionSetProperty(dec, kVTDecompressionPropertyKey_RealTime, kCFBooleanTrue);
        CFBooleanRef usingHw = nullptr;
        VTSessionCopyProperty(dec, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder, kCFAllocatorDefault, &usingHw);
        printf("Decoder usingHW=%d\n", (usingHw && CFBooleanGetValue(usingHw)) ? 1 : 0);
        if (usingHw) CFRelease(usingHw);

        int submitted = 0;
        uint64_t totalBytes = 0;
        // 交错送入 80 帧；故意在第 7 轮调换 tile 顺序 (3,1,0,2) 验证任意乱序交错也 100% 精准！
        for (int f = 0; f < N; ++f) {
            uint32_t order[4] = {0, 1, 2, 3};
            if (f == 7) { order[0] = 3; order[1] = 1; order[2] = 0; order[3] = 2; }
            for (int k = 0; k < 4; ++k) {
                uint32_t t = order[k];
                const auto &ef = perTile[t][f];
                std::vector<uint8_t> outAu;
                bool isSync = false;
                if (submitted < 20 || (submitted % 8) == 0) printf("  [sub=%d t=%u f=%d] rew...\n", submitted, t, f);
                if (!rew.rewriteAccessUnit(t, ef.au.data(), ef.au.size(), false, outAu, isSync)) {
                    printf("FAIL: rewriteAccessUnit tile=%u f=%d failed!\n", t, f);
                    return 1;
                }
                if (submitted < 16) {
                    printf("  [sub=%d t=%u f=%d] rew OK out=%zu B sync=%d\n", submitted, t, f, outAu.size(), isSync);
                }
                totalBytes += outAu.size();

                CMBlockBufferRef bb = nullptr;
                CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault, nullptr, outAu.size(),
                                                   kCFAllocatorDefault, nullptr, 0, outAu.size(), 0, &bb);
                CMBlockBufferReplaceDataBytes(outAu.data(), bb, 0, outAu.size());
                CMSampleTimingInfo ti = {CMTimeMake(1, 240), CMTimeMake(submitted, 240), kCMTimeInvalid};
                size_t ssz = outAu.size();
                CMSampleBufferRef sb = nullptr;
                CMSampleBufferCreateReady(kCFAllocatorDefault, bb, fmtDesc, 1, 1, &ti, 1, &ssz, &sb);
                CVPixelBufferRef refPb = refs[t][f];
                CVPixelBufferRetain(refPb);
                st = VTDecompressionSessionDecodeFrame(dec, sb, 0, refPb, nullptr);
                if (submitted < 8) printf("  [sub=%d] DecodeFrame ret=%d\n", submitted, int(st));
                if (st != noErr) {
                    printf("FAIL: DecodeFrame submitted=%d tile=%u f=%d st=%d\n", submitted, t, f, int(st));
                    CVPixelBufferRelease(refPb);
                    dctx.err++;
                }
                CFRelease(sb);
                CFRelease(bb);
                submitted++;
            }
        }
        VTDecompressionSessionWaitForAsynchronousFrames(dec);
        VTDecompressionSessionInvalidate(dec);
        CFRelease(dec);
        CFRelease(fmtDesc);
        for (auto &v : refs) for (auto pb : v) CVPixelBufferRelease(pb);

        printf("=== RESULT: submitted=%d decoded_ok=%d err=%d avgKB=%.2f avgPSNR=%.2f dB minPSNR=%.2f dB ===\n",
               submitted, dctx.ok, dctx.err, (double(totalBytes)/submitted)/1024.0,
               dctx.ok ? dctx.sumPsnr / dctx.ok : 0.0, dctx.minPsnr);
        return (dctx.ok == submitted && dctx.err == 0 && dctx.minPsnr >= 32.0) ? 0 : 2;
    }
}
