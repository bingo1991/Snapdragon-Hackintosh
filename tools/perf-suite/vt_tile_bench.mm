// vt_tile_bench.mm - 靶机 4-tile HEVC 编码并行度、码率与支持属性微基准测具
#import <Foundation/Foundation.h>
#import <VideoToolbox/VideoToolbox.h>
#import <CoreVideo/CoreVideo.h>
#import <CoreMedia/CoreMedia.h>
#include <chrono>
#include <atomic>
#include <vector>
#include <cstdio>

static double nowMs() {
    using namespace std::chrono;
    static auto t0 = steady_clock::now();
    return duration<double, std::milli>(steady_clock::now() - t0).count();
}

static CVPixelBufferRef makeTileBuf(int w, int h, int tileIdx, int frameIdx) {
    CVPixelBufferRef pb = nullptr;
    CVPixelBufferCreate(kCFAllocatorDefault, w, h, kCVPixelFormatType_420YpCbCr8BiPlanarFullRange, nullptr, &pb);
    CVPixelBufferLockBaseAddress(pb, 0);
    uint8_t *y = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 0);
    size_t ys = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
    uint8_t *uv = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 1);
    size_t uvs = CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
    uint8_t base = (uint8_t)(40 + tileIdx * 55);
    for (int r = 0; r < h; r++) {
        uint8_t *row = y + r * ys;
        for (int c = 0; c < w; c++) {
            uint8_t v = base;
            if (((c + tileIdx * 137) % 96) < 3 || ((r + tileIdx * 29) % 32) < 2) v = (uint8_t)(235 - tileIdx * 40);
            if (r >= 100 && r < 164 && c >= (200 + frameIdx * 16) && c < (264 + frameIdx * 16)) v = 250;
            row[c] = v;
        }
    }
    for (int r = 0; r < h / 2; r++) {
        memset(uv + r * uvs, (uint8_t)(110 + tileIdx * 12), w);
    }
    CVPixelBufferUnlockBaseAddress(pb, 0);
    return pb;
}

struct Stat {
    std::atomic<int> count{0};
    std::atomic<uint64_t> bytes{0};
    std::atomic<int> syncs{0};
};

static void cb(void *ref, void *fref, OSStatus st, VTEncodeInfoFlags fl, CMSampleBufferRef sb) {
    (void)fref; (void)fl;
    Stat *s = (Stat *)ref;
    if (st == noErr && sb) {
        CMBlockBufferRef bb = CMSampleBufferGetDataBuffer(sb);
        if (bb) s->bytes += CMBlockBufferGetDataLength(bb);
        CFArrayRef atts = CMSampleBufferGetSampleAttachmentsArray(sb, false);
        bool isSync = true;
        if (atts && CFArrayGetCount(atts) > 0) {
            CFDictionaryRef d = (CFDictionaryRef)CFArrayGetValueAtIndex(atts, 0);
            CFBooleanRef ns = (CFBooleanRef)CFDictionaryGetValue(d, kCMSampleAttachmentKey_NotSync);
            if (ns && CFBooleanGetValue(ns)) isSync = false;
        }
        if (isSync) s->syncs++;
        s->count++;
    }
}

static VTCompressionSessionRef createEnc(const char *encId, int w, int h, int kbps, float quality,
                                         bool lowLatency, int fps, Stat *st) {
    NSDictionary *spec = @{
        (__bridge NSString *)kVTVideoEncoderSpecification_EncoderID: @(encId),
        (__bridge NSString *)kVTVideoEncoderSpecification_EnableHardwareAcceleratedVideoEncoder: @NO,
    };
    NSDictionary *src = @{
        (__bridge NSString *)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_420YpCbCr8BiPlanarFullRange),
        (__bridge NSString *)kCVPixelBufferWidthKey: @(w),
        (__bridge NSString *)kCVPixelBufferHeightKey: @(h),
    };
    VTCompressionSessionRef vt = nullptr;
    OSStatus os = VTCompressionSessionCreate(kCFAllocatorDefault, w, h, kCMVideoCodecType_HEVC,
        (__bridge CFDictionaryRef)spec, (__bridge CFDictionaryRef)src, kCFAllocatorDefault, cb, st, &vt);
    if (os != noErr || !vt) { printf("create %s failed %d\n", encId, (int)os); return nullptr; }
    VTSessionSetProperty(vt, kVTCompressionPropertyKey_RealTime, kCFBooleanTrue);
    VTSessionSetProperty(vt, kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse);
    VTSessionSetProperty(vt, kVTCompressionPropertyKey_MaxFrameDelayCount, (__bridge CFTypeRef)@(0));
    VTSessionSetProperty(vt, kVTCompressionPropertyKey_ProfileLevel, kVTProfileLevel_HEVC_Main_AutoLevel);
    VTSessionSetProperty(vt, kVTCompressionPropertyKey_ExpectedFrameRate, (__bridge CFTypeRef)@(fps));
    VTSessionSetProperty(vt, kVTCompressionPropertyKey_MaxKeyFrameInterval, (__bridge CFTypeRef)@(300));
    if (lowLatency) {
        VTSessionSetProperty(vt, CFSTR("EnableLowLatencyRateControl"), kCFBooleanTrue);
    }
    if (kbps > 0) {
        VTSessionSetProperty(vt, kVTCompressionPropertyKey_AverageBitRate, (__bridge CFTypeRef)@(kbps * 1000));
    }
    if (quality >= 0) {
        VTSessionSetProperty(vt, kVTCompressionPropertyKey_Quality, (__bridge CFTypeRef)@(quality));
    }
    VTCompressionSessionPrepareToEncodeFrames(vt);
    return vt;
}

int main() {
    @autoreleasepool {
        CFArrayRef list = nullptr;
        VTCopyVideoEncoderList(nullptr, &list);
        printf("=== HEVC Encoders ===\n");
        for (NSDictionary *d in (__bridge NSArray *)list) {
            if ([d[@"CodecType"] unsignedIntValue] == kCMVideoCodecType_HEVC) {
                printf("  id=%s hw=%d name=%s\n",
                    [d[@"EncoderID"] UTF8String],
                    [d[@"IsHardwareAccelerated"] intValue],
                    [d[@"EncoderName"] UTF8String]);
            }
        }
        if (list) CFRelease(list);

        Stat dummy;
        VTCompressionSessionRef vt0 = createEnc("com.apple.videotoolbox.videoencoder.hevc.vcp", 3840, 544, 4000, -1, false, 30, &dummy);
        if (vt0) {
            CFDictionaryRef sup = nullptr;
            VTSessionCopySupportedPropertyDictionary(vt0, &sup);
            printf("=== hevc.vcp supported properties (%ld) ===\n", sup ? CFDictionaryGetCount(sup) : 0);
            if (sup) {
                NSArray *keys = [[(__bridge NSDictionary *)sup allKeys] sortedArrayUsingSelector:@selector(compare:)];
                for (NSString *k in keys) printf("  %s\n", [k UTF8String]);
                CFRelease(sup);
            }
            VTCompressionSessionInvalidate(vt0); CFRelease(vt0);
        }

        const int W = 3840, H = 544, NFRAMES = 20;
        std::vector<std::vector<CVPixelBufferRef>> tiles(4);
        for (int t = 0; t < 4; t++)
            for (int f = 0; f < NFRAMES; f++)
                tiles[t].push_back(makeTileBuf(W, H, t, f));

        // 测试 A: 单会话混编 4 条带（现状）
        {
            Stat st;
            VTCompressionSessionRef vt = createEnc("com.apple.videotoolbox.videoencoder.hevc.vcp", W, H, 6000, -1, false, 30, &st);
            double t0 = nowMs();
            int idx = 0;
            for (int f = 0; f < NFRAMES; f++)
                for (int t = 0; t < 4; t++)
                    VTCompressionSessionEncodeFrame(vt, tiles[t][f], CMTimeMake(idx++, 60), kCMTimeInvalid, nullptr, nullptr, nullptr);
            VTCompressionSessionCompleteFrames(vt, kCMTimePositiveInfinity);
            double dt = nowMs() - t0;
            printf("TEST_A (1-sess mixed 4-tile, 6Mbps): frames=%d sync=%d avgKB=%.1f tileFPS=%.1f fullFPS=%.1f totalMs=%.1f\n",
                   st.count.load(), st.syncs.load(), (st.bytes.load()/1024.0)/std::max(1, st.count.load()),
                   st.count.load()*1000.0/dt, (st.count.load()/4.0)*1000.0/dt, dt);
            VTCompressionSessionInvalidate(vt); CFRelease(vt);
        }

        // 测试 B: 4 独立持久会话真并行（每路独立 VT + 独立队列）
        for (int kbps : {4000, 2000}) {
            Stat st;
            std::vector<VTCompressionSessionRef> vts(4);
            std::vector<dispatch_queue_t> qs(4);
            dispatch_group_t g = dispatch_group_create();
            for (int t = 0; t < 4; t++) {
                vts[t] = createEnc("com.apple.videotoolbox.videoencoder.hevc.vcp", W, H, kbps, -1, true, 60, &st);
                qs[t] = dispatch_queue_create("tile", DISPATCH_QUEUE_SERIAL);
            }
            double t0 = nowMs();
            for (int t = 0; t < 4; t++) {
                VTCompressionSessionRef vt = vts[t];
                const auto *vec = &tiles[t];
                dispatch_group_async(g, qs[t], ^{
                    for (int f = 0; f < NFRAMES; f++)
                        VTCompressionSessionEncodeFrame(vt, (*vec)[f], CMTimeMake(f, 60), kCMTimeInvalid, nullptr, nullptr, nullptr);
                    VTCompressionSessionCompleteFrames(vt, kCMTimePositiveInfinity);
                });
            }
            dispatch_group_wait(g, DISPATCH_TIME_FOREVER);
            double dt = nowMs() - t0;
            printf("TEST_B (4-sess parallel %dkbps/tile LLRC): frames=%d sync=%d avgKB=%.1f tileFPS=%.1f fullFPS=%.1f totalMs=%.1f\n",
                   kbps, st.count.load(), st.syncs.load(), (st.bytes.load()/1024.0)/std::max(1, st.count.load()),
                   st.count.load()*1000.0/dt, (st.count.load()/4.0)*1000.0/dt, dt);
            for (int t = 0; t < 4; t++) { VTCompressionSessionInvalidate(vts[t]); CFRelease(vts[t]); }
        }

        // 测试 C: 4 独立并行 + Quality=0.45
        {
            Stat st;
            std::vector<VTCompressionSessionRef> vts(4);
            std::vector<dispatch_queue_t> qs(4);
            dispatch_group_t g = dispatch_group_create();
            for (int t = 0; t < 4; t++) {
                vts[t] = createEnc("com.apple.videotoolbox.videoencoder.hevc.vcp", W, H, 0, 0.45f, false, 60, &st);
                qs[t] = dispatch_queue_create("tile", DISPATCH_QUEUE_SERIAL);
            }
            double t0 = nowMs();
            for (int t = 0; t < 4; t++) {
                VTCompressionSessionRef vt = vts[t];
                const auto *vec = &tiles[t];
                dispatch_group_async(g, qs[t], ^{
                    for (int f = 0; f < NFRAMES; f++)
                        VTCompressionSessionEncodeFrame(vt, (*vec)[f], CMTimeMake(f, 60), kCMTimeInvalid, nullptr, nullptr, nullptr);
                    VTCompressionSessionCompleteFrames(vt, kCMTimePositiveInfinity);
                });
            }
            dispatch_group_wait(g, DISPATCH_TIME_FOREVER);
            double dt = nowMs() - t0;
            printf("TEST_C (4-sess parallel Q=0.45): frames=%d sync=%d avgKB=%.1f tileFPS=%.1f fullFPS=%.1f totalMs=%.1f\n",
                   st.count.load(), st.syncs.load(), (st.bytes.load()/1024.0)/std::max(1, st.count.load()),
                   st.count.load()*1000.0/dt, (st.count.load()/4.0)*1000.0/dt, dt);
            for (int t = 0; t < 4; t++) { VTCompressionSessionInvalidate(vts[t]); CFRelease(vts[t]); }
        }

        for (int t = 0; t < 4; t++) for (auto p : tiles[t]) CVPixelBufferRelease(p);
    }
    return 0;
}
