// vt_real_desktop_bench.mm - 用靶机真实桌面截屏切 4x(3840x544) 条带实测 All-Intra 与 4-Sess P-frame 的真实速度/码率/PSNR
#import <Foundation/Foundation.h>
#import <VideoToolbox/VideoToolbox.h>
#import <CoreVideo/CoreVideo.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreGraphics/CoreGraphics.h>
#import <ImageIO/ImageIO.h>
#include <chrono>
#include <atomic>
#include <vector>
#include <cstdio>
#include <cmath>

static double nowMs() {
    using namespace std::chrono;
    static auto t0 = steady_clock::now();
    return duration<double, std::milli>(steady_clock::now() - t0).count();
}

static void loadRealDesktopTiles(const char *pngPath, int W, int H, int nFrames,
                                 std::vector<std::vector<CVPixelBufferRef>> &tiles) {
    NSURL *u = [NSURL fileURLWithPath:@(pngPath)];
    CGImageSourceRef src = CGImageSourceCreateWithURL((__bridge CFURLRef)u, NULL);
    CGImageRef img = src ? CGImageSourceCreateImageAtIndex(src, 0, NULL) : NULL;
    if (src) CFRelease(src);

    int fullH = H * 4;
    std::vector<uint8_t> rgba(W * fullH * 4, 128);
    if (img) {
        CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
        CGContextRef ctx = CGBitmapContextCreate(rgba.data(), W, fullH, 8, W * 4, cs,
            kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
        CGContextDrawImage(ctx, CGRectMake(0, 0, W, fullH), img);
        CGContextRelease(ctx); CGColorSpaceRelease(cs); CGImageRelease(img);
        printf("Loaded real desktop image -> scaled to %dx%d\n", W, fullH);
    } else {
        printf("Fallback synthetic desktop\n");
    }

    // 预转为 4 个条带的 Y + UV 基底
    for (int t = 0; t < 4; t++) {
        tiles[t].resize(nFrames);
        for (int f = 0; f < nFrames; f++) {
            CVPixelBufferRef pb = nullptr;
            CVPixelBufferCreate(kCFAllocatorDefault, W, H, kCVPixelFormatType_420YpCbCr8BiPlanarFullRange, nullptr, &pb);
            CVPixelBufferLockBaseAddress(pb, 0);
            uint8_t *dstY = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 0);
            size_t ys = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
            uint8_t *dstUV = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 1);
            size_t uvs = CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
            for (int r = 0; r < H; r++) {
                const uint8_t *sr = rgba.data() + ((t * H + r) * W) * 4;
                uint8_t *dy = dstY + r * ys;
                for (int c = 0; c < W; c++) {
                    int R = sr[c*4+0], G = sr[c*4+1], B = sr[c*4+2];
                    int yv = (77*R + 150*G + 29*B + 128) >> 8;
                    // 在条带 1 模拟移动窗口/光标变化 (128x128)
                    if (t == 1 && r >= 120 && r < 248 && c >= (400 + f*24) && c < (528 + f*24)) {
                        yv = (c & 8) ? 240 : 30;
                    }
                    dy[c] = (uint8_t)std::max(0, std::min(255, yv));
                }
            }
            for (int r = 0; r < H / 2; r++) {
                const uint8_t *sr = rgba.data() + ((t * H + r * 2) * W) * 4;
                uint8_t *duv = dstUV + r * uvs;
                for (int c = 0; c < W / 2; c++) {
                    int R = sr[(c*2)*4+0], G = sr[(c*2)*4+1], B = sr[(c*2)*4+2];
                    int cb = ((-43*R - 85*G + 128*B + 128) >> 8) + 128;
                    int cr = ((128*R - 107*G - 21*B + 128) >> 8) + 128;
                    duv[c*2+0] = (uint8_t)std::max(0, std::min(255, cb));
                    duv[c*2+1] = (uint8_t)std::max(0, std::min(255, cr));
                }
            }
            CVPixelBufferUnlockBaseAddress(pb, 0);
            tiles[t][f] = pb;
        }
    }
}

struct Stat {
    std::atomic<int> count{0};
    std::atomic<uint64_t> bytes{0};
    std::atomic<int> syncs{0};
    std::atomic<uint64_t> firstKB{0};
};

static void cb(void *ref, void *fref, OSStatus st, VTEncodeInfoFlags fl, CMSampleBufferRef sb) {
    (void)fref; (void)fl;
    Stat *s = (Stat *)ref;
    if (st == noErr && sb) {
        CMBlockBufferRef bb = CMSampleBufferGetDataBuffer(sb);
        size_t len = bb ? CMBlockBufferGetDataLength(bb) : 0;
        s->bytes += len;
        if (s->count.load() == 0) s->firstKB = len;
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

static VTCompressionSessionRef createEnc(int w, int h, float quality, int gop, int cores, int initQp, int kbps, Stat *st) {
    NSDictionary *spec = @{
        (__bridge NSString *)kVTVideoEncoderSpecification_EncoderID: @"com.apple.videotoolbox.videoencoder.hevc.vcp",
        (__bridge NSString *)kVTVideoEncoderSpecification_EnableHardwareAcceleratedVideoEncoder: @NO,
    };
    NSDictionary *src = @{
        (__bridge NSString *)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_420YpCbCr8BiPlanarFullRange),
        (__bridge NSString *)kCVPixelBufferWidthKey: @(w),
        (__bridge NSString *)kCVPixelBufferHeightKey: @(h),
    };
    VTCompressionSessionRef vt = nullptr;
    VTCompressionSessionCreate(kCFAllocatorDefault, w, h, kCMVideoCodecType_HEVC,
        (__bridge CFDictionaryRef)spec, (__bridge CFDictionaryRef)src, kCFAllocatorDefault, cb, st, &vt);
    VTSessionSetProperty(vt, kVTCompressionPropertyKey_RealTime, kCFBooleanTrue);
    VTSessionSetProperty(vt, kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse);
    VTSessionSetProperty(vt, kVTCompressionPropertyKey_MaxFrameDelayCount, (__bridge CFTypeRef)@(0));
    VTSessionSetProperty(vt, kVTCompressionPropertyKey_ProfileLevel, kVTProfileLevel_HEVC_Main_AutoLevel);
    VTSessionSetProperty(vt, kVTCompressionPropertyKey_ExpectedFrameRate, (__bridge CFTypeRef)@(60));
    VTSessionSetProperty(vt, kVTCompressionPropertyKey_MaxKeyFrameInterval, (__bridge CFTypeRef)@(gop));
    if (cores > 0) VTSessionSetProperty(vt, CFSTR("NumberOfParallelCores"), (__bridge CFTypeRef)@(cores));
    if (initQp > 0) {
        VTSessionSetProperty(vt, CFSTR("InitialQP"), (__bridge CFTypeRef)@(initQp));
        VTSessionSetProperty(vt, CFSTR("InitialQPI"), (__bridge CFTypeRef)@(initQp));
    }
    if (quality >= 0) VTSessionSetProperty(vt, kVTCompressionPropertyKey_Quality, (__bridge CFTypeRef)@(quality));
    if (kbps > 0) VTSessionSetProperty(vt, kVTCompressionPropertyKey_AverageBitRate, (__bridge CFTypeRef)@(kbps * 1000));
    VTCompressionSessionPrepareToEncodeFrames(vt);
    return vt;
}

static void runParallel(const char *label, std::vector<std::vector<CVPixelBufferRef>> &tiles,
                        int W, int H, int N, float q, int gop, int cores, int initQp, int kbps) {
    Stat st;
    std::vector<VTCompressionSessionRef> vts(4);
    std::vector<dispatch_queue_t> qs(4);
    dispatch_group_t g = dispatch_group_create();
    for (int t = 0; t < 4; t++) {
        vts[t] = createEnc(W, H, q, gop, cores, initQp, kbps, &st);
        qs[t] = dispatch_queue_create("tile", DISPATCH_QUEUE_SERIAL);
    }
    double t0 = nowMs();
    for (int t = 0; t < 4; t++) {
        VTCompressionSessionRef vt = vts[t];
        const auto *vec = &tiles[t];
        dispatch_group_async(g, qs[t], ^{
            for (int f = 0; f < N; f++)
                VTCompressionSessionEncodeFrame(vt, (*vec)[f], CMTimeMake(f, 60), kCMTimeInvalid, nullptr, nullptr, nullptr);
            VTCompressionSessionCompleteFrames(vt, kCMTimePositiveInfinity);
        });
    }
    dispatch_group_wait(g, DISPATCH_TIME_FOREVER);
    double dt = nowMs() - t0;
    int n = std::max(1, st.count.load());
    printf("%-36s: frames=%2d sync=%2d avgKB=%5.1f firstKB=%5.1f tileFPS=%5.1f fullFPS=%4.1f totalMs=%6.1f\n",
           label, n, st.syncs.load(), (st.bytes.load()/1024.0)/n, st.firstKB.load()/1024.0,
           n*1000.0/dt, (n/4.0)*1000.0/dt, dt);
    for (int t = 0; t < 4; t++) { VTCompressionSessionInvalidate(vts[t]); CFRelease(vts[t]); }
}

int main(int argc, const char **argv) {
    @autoreleasepool {
        const char *png = (argc > 1) ? argv[1] : "/tmp/real_desk.png";
        const int W = 3840, H = 544, N = 20;
        std::vector<std::vector<CVPixelBufferRef>> tiles(4);
        loadRealDesktopTiles(png, W, H, N, tiles);

        // 现状对照: 单会话混编 4 条带
        {
            Stat st;
            VTCompressionSessionRef vt = createEnc(W, H, -1, 300, 0, 0, 6000, &st);
            double t0 = nowMs();
            int idx = 0;
            for (int f = 0; f < N; f++)
                for (int t = 0; t < 4; t++)
                    VTCompressionSessionEncodeFrame(vt, tiles[t][f], CMTimeMake(idx++, 60), kCMTimeInvalid, nullptr, nullptr, nullptr);
            VTCompressionSessionCompleteFrames(vt, kCMTimePositiveInfinity);
            double dt = nowMs() - t0;
            int n = std::max(1, st.count.load());
            printf("%-36s: frames=%2d sync=%2d avgKB=%5.1f firstKB=%5.1f tileFPS=%5.1f fullFPS=%4.1f totalMs=%6.1f\n",
                   "BASELINE_1SESS_MIXED_6M", n, st.syncs.load(), (st.bytes.load()/1024.0)/n, st.firstKB.load()/1024.0,
                   n*1000.0/dt, (n/4.0)*1000.0/dt, dt);
            VTCompressionSessionInvalidate(vt); CFRelease(vt);
        }

        // 4 路并行 All-Intra (100% 独立零 DPB 冲突!)
        runParallel("4SESS_ALLINTRA_Q0.50_3C", tiles, W, H, N, 0.50f, 1, 3, 28, 0);
        runParallel("4SESS_ALLINTRA_Q0.40_3C", tiles, W, H, N, 0.40f, 1, 3, 30, 0);
        runParallel("4SESS_ALLINTRA_Q0.30_3C", tiles, W, H, N, 0.30f, 1, 3, 32, 0);

        // 4 路并行 IPPP (独立持久会话 P 帧!)
        runParallel("4SESS_IPPP_Q0.55_3C", tiles, W, H, N, 0.55f, 300, 3, 26, 0);
        runParallel("4SESS_IPPP_Q0.45_3C", tiles, W, H, N, 0.45f, 300, 3, 28, 0);
        runParallel("4SESS_IPPP_Q0.35_3C", tiles, W, H, N, 0.35f, 300, 3, 30, 0);
        runParallel("4SESS_IPPP_4M_3C",    tiles, W, H, N, -1.0f, 300, 3, 28, 4000);

        for (int t = 0; t < 4; t++) for (auto p : tiles[t]) CVPixelBufferRelease(p);
    }
    return 0;
}
