// SPDX-License-Identifier: BSD-2-Clause-Patent
// vt_hevc444_e2e.mm — End-to-end VideoToolbox HEVC 4:4:4 hardware-required encoder + decoder
// correctness (PSNR), latency, multi-stripe concurrency, and rapid invalidate stress test.
#import <Foundation/Foundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <VideoToolbox/VideoToolbox.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sys/sysctl.h>
#include <vector>

struct FrameSample {
    std::chrono::steady_clock::time_point start;
    std::vector<uint8_t> reference;
};

static int64_t vpuFrames() {
    char status[4096] = {};
    size_t size = sizeof(status) - 1;
    if (sysctlbyname("debug.x1e_vpu_status", status, &size, nullptr, 0) != 0) return -1;
    const char *counter = strstr(status, " enc=");
    return counter ? strtoll(counter + 5, nullptr, 10) : -1;
}

struct EncStats {
    std::mutex mu;
    std::mutex decoderMu;
    std::vector<double> encMs;
    std::vector<size_t> bytes;
    std::vector<double> psnrY;
    std::atomic<int> framesOut{0};
    std::atomic<int> errors{0};
    std::atomic<int> decodedOk{0};
    VTDecompressionSessionRef dec = nullptr;
    CMFormatDescriptionRef decFmt = nullptr;
    int chroma = -1;
    uint32_t w = 0, h = 0;
};

static CVPixelBufferRef make444fSurface(uint32_t w, uint32_t h, int frameIdx, std::vector<uint8_t> *outY) {
    NSDictionary *attrs = @{
        (__bridge NSString *)kCVPixelBufferIOSurfacePropertiesKey : @{},
        (__bridge NSString *)kCVPixelBufferWidthKey : @(w),
        (__bridge NSString *)kCVPixelBufferHeightKey : @(h),
        (__bridge NSString *)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_444YpCbCr8BiPlanarFullRange),
    };
    CVPixelBufferRef pb = nullptr;
    if (CVPixelBufferCreate(kCFAllocatorDefault, w, h,
                            kCVPixelFormatType_444YpCbCr8BiPlanarFullRange,
                            (__bridge CFDictionaryRef)attrs, &pb) != kCVReturnSuccess || !pb) {
        return nullptr;
    }
    CVPixelBufferLockBaseAddress(pb, 0);
    uint8_t *yPlane = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 0);
    uint8_t *uvPlane = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 1);
    size_t yStr = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
    size_t uvStr = CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
    if (outY) outY->resize((size_t)w * h);

    // Deterministic moving color bars + checkerboard pattern
    uint32_t shift = (uint32_t)(frameIdx * 16) % w;
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t *yr = yPlane + y * yStr;
        uint8_t *uvr = uvPlane + y * uvStr;
        uint8_t bar = (uint8_t)(((y / 64) + frameIdx) % 8);
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t sx = (x + shift) % w;
            uint8_t lv = (uint8_t)(24 + ((sx * 200u) / w) + ((bar & 1) ? 16 : 0));
            yr[x] = lv;
            if (outY) (*outY)[(size_t)y * w + x] = lv;
            uvr[2 * x + 0] = (uint8_t)(64 + ((sx * 128u) / w));
            uvr[2 * x + 1] = (uint8_t)(192 - ((y * 128u) / h));
        }
    }
    CVPixelBufferUnlockBaseAddress(pb, 0);
    return pb;
}

static void decCallback(void *refCon, void *srcRefCon, OSStatus st,
                        VTDecodeInfoFlags flags, CVImageBufferRef img,
                        CMTime pts, CMTime dur) {
    (void)flags; (void)pts; (void)dur;
    auto *es = (EncStats *)refCon;
    auto *frame = static_cast<FrameSample *>(srcRefCon);
    if (st != noErr || !img || !frame || frame->reference.empty() ||
        CVPixelBufferGetWidthOfPlane(img, 0) < es->w || CVPixelBufferGetHeightOfPlane(img, 0) < es->h ||
        CVPixelBufferLockBaseAddress(img, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) {
        es->errors++;
        return;
    }
    uint8_t *yPlane = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(img, 0);
    size_t yStr = CVPixelBufferGetBytesPerRowOfPlane(img, 0);
    if (yPlane && yStr >= es->w) {
        double mse = 0.0;
        uint64_t cnt = 0;
        for (uint32_t y = 0; y < es->h; y += 2) {
            const uint8_t *r = yPlane + y * yStr;
            const uint8_t *ref = frame->reference.data() + (size_t)y * es->w;
            for (uint32_t x = 0; x < es->w; x += 2) {
                double d = double(r[x]) - double(ref[x]);
                mse += d * d;
                cnt++;
            }
        }
        mse /= double(cnt ? cnt : 1);
        double psnr = (mse < 1e-6) ? 99.0 : 10.0 * log10((255.0 * 255.0) / mse);
        std::lock_guard<std::mutex> lk(es->mu);
        es->psnrY.push_back(psnr);
        es->decodedOk++;
    } else {
        es->errors++;
    }
    CVPixelBufferUnlockBaseAddress(img, kCVPixelBufferLock_ReadOnly);
}

static void encCallback(void *refCon, void *srcRefCon, OSStatus st,
                        VTEncodeInfoFlags flags, CMSampleBufferRef sbuf) {
    auto *es = (EncStats *)refCon;
    auto *frame = static_cast<FrameSample *>(srcRefCon);
    if (st != noErr || !sbuf || !frame || (flags & kVTEncodeInfo_FrameDropped)) { es->errors++; return; }
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - frame->start).count();
    CMBlockBufferRef bb = CMSampleBufferGetDataBuffer(sbuf);
    size_t sz = bb ? CMBlockBufferGetDataLength(bb) : 0;
    CMFormatDescriptionRef fd = CMSampleBufferGetFormatDescription(sbuf);
    if (!sz || !fd) { es->errors++; return; }
    NSDictionary *atoms = (__bridge NSDictionary *)CMFormatDescriptionGetExtension(
        fd, kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms);
    NSData *config = atoms[@"hvcC"];
    const auto *bytes = static_cast<const uint8_t *>(config.bytes);
    int chroma = config.length >= 23 && bytes[0] == 1 ? bytes[16] & 3 : -1;
    {
        std::lock_guard<std::mutex> lk(es->mu);
        if (es->encMs.empty()) es->chroma = chroma;
        else if (es->chroma != chroma) es->errors++;
        es->encMs.push_back(ms);
        es->bytes.push_back(sz);
    }
    es->framesOut++;

    // Decode first 5 frames to verify bitstream validity & Y PSNR
    if (!frame->reference.empty()) {
        std::lock_guard<std::mutex> lock(es->decoderMu);
        if (fd && !es->dec) {
            NSDictionary *dstAttr = @{
                (__bridge NSString *)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_420YpCbCr8BiPlanarFullRange)
            };
            VTDecompressionOutputCallbackRecord cb = { decCallback, es };
            if (VTDecompressionSessionCreate(kCFAllocatorDefault, fd, nullptr,
                                             (__bridge CFDictionaryRef)dstAttr, &cb, &es->dec) == noErr) {
                es->decFmt = (CMFormatDescriptionRef)CFRetain(fd);
            }
        }
        if (es->dec) {
            if (VTDecompressionSessionDecodeFrame(es->dec, sbuf, 0, frame, nullptr) != noErr ||
                VTDecompressionSessionWaitForAsynchronousFrames(es->dec) != noErr) es->errors++;
        } else {
            es->errors++;
        }
    }
}

static int runSingle(const char *tag, uint32_t w, uint32_t h, int nFrames, bool doDecode) {
    EncStats es;
    if (doDecode) { es.w = w; es.h = h; }
    NSDictionary *spec = @{
        (__bridge NSString *)kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder : @YES,
    };
    VTCompressionSessionRef vt = nullptr;
    OSStatus st = VTCompressionSessionCreate(kCFAllocatorDefault, w, h, kCMVideoCodecType_HEVC,
                                             (__bridge CFDictionaryRef)spec, nullptr,
                                             kCFAllocatorDefault, encCallback, &es, &vt);
    if (st != noErr || !vt) {
        printf("[%s] CREATE FAILED st=%d\n", tag, (int)st);
        return 1;
    }
    VTSessionSetProperty(vt, kVTCompressionPropertyKey_RealTime, kCFBooleanTrue);
    VTSessionSetProperty(vt, kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse);
    OSStatus profile = VTSessionSetProperty(vt, kVTCompressionPropertyKey_ProfileLevel, CFSTR("HEVC_Main444_5_1"));
    int br = 25000000;
    CFNumberRef brNum = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &br);
    VTSessionSetProperty(vt, kVTCompressionPropertyKey_AverageBitRate, brNum);
    CFRelease(brNum);

    CFTypeRef encId = nullptr, usingHw = nullptr;
    VTSessionCopyProperty(vt, kVTCompressionPropertyKey_EncoderID, kCFAllocatorDefault, &encId);
    if (VTCompressionSessionPrepareToEncodeFrames(vt) != noErr) es.errors++;

    std::vector<FrameSample> samples(nFrames);
    const int64_t firstCount = vpuFrames();
    auto wall0 = std::chrono::steady_clock::now();
    for (int i = 0; i < nFrames; ++i) {
        FrameSample &frame = samples[i];
        CVPixelBufferRef pb = make444fSurface(w, h, i, (doDecode && i < 5) ? &frame.reference : nullptr);
        if (!pb) { es.errors++; continue; }
        frame.start = std::chrono::steady_clock::now();
        CMTime pts = CMTimeMake(i, 60);
        CMTime dur = CMTimeMake(1, 60);
        OSStatus est = VTCompressionSessionEncodeFrame(vt, pb, pts, dur, nullptr, &frame, nullptr);
        CVPixelBufferRelease(pb);
        if (est != noErr) es.errors++;
    }
    if (VTCompressionSessionCompleteFrames(vt, kCMTimeInvalid) != noErr) es.errors++;
    double wallS = std::chrono::duration<double>(std::chrono::steady_clock::now() - wall0).count();
    const int64_t lastCount = vpuFrames();
    VTSessionCopyProperty(vt, kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder, kCFAllocatorDefault, &usingHw);

    VTCompressionSessionInvalidate(vt);
    CFRelease(vt);
    if (es.dec) { VTDecompressionSessionInvalidate(es.dec); CFRelease(es.dec); }
    if (es.decFmt) CFRelease(es.decFmt);

    double avgMs = 0, p95Ms = 0, avgKB = 0, avgPsnr = 0;
    {
        std::lock_guard<std::mutex> lk(es.mu);
        if (!es.encMs.empty()) {
            for (double v : es.encMs) avgMs += v;
            avgMs /= es.encMs.size();
            auto s = es.encMs;
            std::sort(s.begin(), s.end());
            p95Ms = s[(size_t)(s.size() * 0.95)];
        }
        if (!es.bytes.empty()) {
            for (size_t b : es.bytes) avgKB += double(b) / 1024.0;
            avgKB /= es.bytes.size();
        }
        if (!es.psnrY.empty()) {
            for (double p : es.psnrY) avgPsnr += p;
            avgPsnr /= es.psnrY.size();
        }
    }
    NSString *idStr = encId ? (__bridge_transfer NSString *)encId : @"?";
    BOOL hwBool = (usingHw && CFBooleanGetValue((CFBooleanRef)usingHw));
    if (usingHw) CFRelease(usingHw);
    printf("[%s] %ux%u n=%d out=%d err=%d hw=%d id=%s wall=%.2fs fps=%.1f encAvg=%.2fms p95=%.2fms avgSz=%.1fKB dec=%d psnrY=%.2fdB\n",
           tag, w, h, nFrames, es.framesOut.load(), es.errors.load(), hwBool ? 1 : 0,
           idStr.UTF8String, wallS, es.framesOut.load() / (wallS > 0 ? wallS : 1.0),
           avgMs, p95Ms, avgKB, es.decodedOk.load(), avgPsnr);
    const bool bridge = [idStr hasPrefix:@"paravirtualized:"];
    const bool counterOk = !bridge || (firstCount >= 0 && lastCount - firstCount >= nFrames);
    const bool passed = profile == noErr && hwBool && counterOk && es.chroma == 3 &&
                        es.errors.load() == 0 && es.framesOut.load() == nFrames &&
                        (!doDecode || es.decodedOk.load() == std::min(5, nFrames));
    printf("[%s] profileStatus=%d chroma_idc=%d vpuDelta=%lld hardware444=%s\n", tag, (int)profile,
           es.chroma, firstCount < 0 || lastCount < 0 ? -1LL : (long long)(lastCount - firstCount),
           passed ? "PASS" : "FAIL");
    return passed ? 0 : 1;
}

int main() {
    @autoreleasepool {
        int rc = 0;
        // 1. Full 2944x1840 444f encode + decode PSNR
        rc |= runSingle("FULL_2944x1840_444f", 2944, 1840, 30, true);
        // 2. High-Perf Screen Sharing stripe 3840x544 444f x4 concurrent stripes
        dispatch_group_t grp = dispatch_group_create();
        std::atomic<int> stripeErr{0};
        std::atomic<int> *pStripeErr = &stripeErr;
        auto t0 = std::chrono::steady_clock::now();
        for (int s = 0; s < 4; ++s) {
            dispatch_group_async(grp, dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^{
                char name[32];
                snprintf(name, sizeof(name), "STRIPE_%d", s);
                if (runSingle(name, 3018, 432, 30, false) != 0) (*pStripeErr)++;
            });
        }
        dispatch_group_wait(grp, DISPATCH_TIME_FOREVER);
        double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        printf("[4x_STRIPE_CONCURRENT] 4x(3018x432 x30) done in %.2fs (agg_fps=%.1f) errs=%d\n",
               dt, 30.0 / (dt > 0 ? dt : 1.0), stripeErr.load());
        rc |= stripeErr.load();

        // 3. Rapid create/encode/invalidate lifecycle stress (verifies BUG-D1 UAF fix)
        int lifeErr = 0;
        for (int i = 0; i < 10; ++i) {
            if (runSingle("LIFECYCLE", 1280, 720, 3, false) != 0) lifeErr++;
        }
        printf("[LIFECYCLE_10x] errs=%d\n", lifeErr);
        rc |= lifeErr;
        return rc;
    }
}
