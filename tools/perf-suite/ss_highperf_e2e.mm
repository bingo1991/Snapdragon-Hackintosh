// ss_highperf_e2e.mm - macOS ScreenSharing.framework 端到端真机实测工具
// 用途：以 M1 Max 为客户端，对靶机发起原生高性能模式（AVConference HEVC UDP）
//       与标准模式（RFB TCP）真实连接，记录协商、认证、媒体流就绪、首帧延迟、
//       分辨率、UDP 端口、持续稳定性及画面像素校验（非黑屏）。
// 凭据安全：密码仅从环境变量 SS_PASS 读取，禁止硬编码或写入日志。

#import <Cocoa/Cocoa.h>
#import <CoreGraphics/CoreGraphics.h>
#import <ImageIO/ImageIO.h>
#import <QuartzCore/QuartzCore.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <objc/message.h>
#import <objc/runtime.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static double gT0 = 0.0;
static double nowMs() {
    using namespace std::chrono;
    static auto start = steady_clock::now();
    return duration<double, std::milli>(steady_clock::now() - start).count();
}

static void logEv(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stdout, "[%8.1f ms] ", nowMs() - gT0);
    vfprintf(stdout, fmt, ap);
    fprintf(stdout, "\n");
    fflush(stdout);
    va_end(ap);
}

static bool saveCGImageAndStats(CGImageRef img, const char *path,
                                double *outMean, double *outStd, double *outNonBlackPct) {
    if (!img) return false;
    size_t w = CGImageGetWidth(img);
    size_t h = CGImageGetHeight(img);
    if (w == 0 || h == 0) return false;

    std::vector<uint8_t> rgba(w * h * 4, 0);
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    if (!cs) return false;
    CGContextRef ctx = CGBitmapContextCreate(
        rgba.data(), w, h, 8, w * 4, cs,
        static_cast<CGBitmapInfo>(kCGImageAlphaPremultipliedLast) | kCGBitmapByteOrder32Big);
    if (!ctx) {
        CGColorSpaceRelease(cs);
        return false;
    }
    CGContextDrawImage(ctx, CGRectMake(0, 0, w, h), img);
    CGContextRelease(ctx);
    CGColorSpaceRelease(cs);

    double sum = 0.0, sum2 = 0.0;
    size_t nonBlack = 0;
    const size_t n = w * h;
    for (size_t i = 0; i < n; i++) {
        double y = 0.2126 * rgba[i * 4 + 0] + 0.7152 * rgba[i * 4 + 1] + 0.0722 * rgba[i * 4 + 2];
        sum += y;
        sum2 += y * y;
        if (rgba[i * 4 + 0] > 4 || rgba[i * 4 + 1] > 4 || rgba[i * 4 + 2] > 4) nonBlack++;
    }
    double mean = sum / double(n);
    double var = std::max(0.0, sum2 / double(n) - mean * mean);
    if (outMean) *outMean = mean;
    if (outStd) *outStd = std::sqrt(var);
    if (outNonBlackPct) *outNonBlackPct = 100.0 * double(nonBlack) / double(n);

    if (path && path[0]) {
        NSURL *u = [NSURL fileURLWithPath:@(path)];
        CGImageDestinationRef dst = CGImageDestinationCreateWithURL(
            (__bridge CFURLRef)u, (__bridge CFStringRef)UTTypePNG.identifier, 1, NULL);
        if (dst) {
            CGImageDestinationAddImage(dst, img, NULL);
            CGImageDestinationFinalize(dst);
            CFRelease(dst);
        }
    }
    return true;
}

@interface E2EDelegate : NSObject
@property (nonatomic, copy) NSString *username;
@property (nonatomic, copy) NSString *password;
@property (nonatomic, assign) BOOL highPerf;
@property (nonatomic, copy) NSString *outImgPath;
@property (nonatomic, copy) NSString *captureMoviePath;
@property (nonatomic, assign) double durationSec;

@property (nonatomic, strong) id session;
@property (nonatomic, strong) id videoStream1;
@property (nonatomic, strong) id videoClient1;
@property (nonatomic, strong) NSWindow *previewWindow;
@property (nonatomic, strong) CALayer *videoLayer;

@property (nonatomic, assign) BOOL authOk;
@property (nonatomic, assign) BOOL sessionReady;
@property (nonatomic, assign) BOOL serverProMode;
@property (nonatomic, assign) BOOL avcReady;
@property (nonatomic, assign) BOOL gotFirstFrame;
@property (nonatomic, assign) double firstFrameMs;
@property (nonatomic, assign) BOOL gotStdFrame;
@property (nonatomic, assign) double stdFirstFrameMs;
@property (nonatomic, assign) int connectFailCode;
@property (nonatomic, assign) long mediaErr;
@property (nonatomic, assign) long mediaSubErr;
@property (nonatomic, assign) BOOL terminated;
@property (nonatomic, assign) int stdUpdateCount;
@property (nonatomic, assign) double imgMean;
@property (nonatomic, assign) double imgStd;
@property (nonatomic, assign) double imgNonBlack;
@property (nonatomic, assign) BOOL finished;
@end

@implementation E2EDelegate

// --- Required SSSessionDelegate methods ---
- (BOOL)useAVConference {
    return self.highPerf;
}

- (uint32_t)desiredLayerRotation {
    return 0;
}

- (BOOL)ssSessionWantsProModeInterface:(id)s {
    logEv("CB ssSessionWantsProModeInterface -> %d", self.highPerf ? 1 : 0);
    return self.highPerf;
}

- (BOOL)ssSessionContinueWithoutVirtualDisplays:(id)s {
    logEv("CB ssSessionContinueWithoutVirtualDisplays -> YES");
    return YES;
}

- (BOOL)ssSessionIsRedwood {
    return NO;
}

- (CGSize)frameSizeForSession:(id)s {
    return CGSizeMake(1440, 900);
}

- (CGSize)contentSize {
    return CGSizeMake(1440, 900);
}

- (double)frameScaleForSession:(id)s {
    return 2.0;
}

- (CGRect)sessionFrame {
    return CGRectMake(0, 0, 1440, 900);
}

// --- Connection & Auth ---
- (void)ssSession:(id)s wantsCredentialsForAuthenticationTypes:(NSArray *)types {
    logEv("CB wantsCredentialsForAuthenticationTypes: %s", [[types description] UTF8String]);
    Class credCls = NSClassFromString(@"SSUsernamePasswordCredentials");
    id cred = nil;
    // 优先尝试 SRP 或 DiffieHellman / RSA 匹配服务端支持类型
    if ([types containsObject:@"SRP"]) {
        SEL sel = sel_registerName("srpCredentialsWithUsername:withPassword:");
        if ([credCls respondsToSelector:sel]) {
            cred = ((id (*)(id, SEL, id, id))objc_msgSend)(credCls, sel, self.username, self.password);
        }
    }
    if (!cred && [types containsObject:@"DiffieHellmanNamePassword"]) {
        SEL sel = sel_registerName("diffieHellmanCredentialsWithUsername:withPassword:label:");
        if ([credCls respondsToSelector:sel]) {
            cred = ((id (*)(id, SEL, id, id, id))objc_msgSend)(credCls, sel, self.username, self.password, @"");
        }
    }
    if (!cred && [types containsObject:@"RSA"]) {
        SEL sel = sel_registerName("rsaCredentialsWithUsername:withPassword:label:srp:");
        if ([credCls respondsToSelector:sel]) {
            cred = ((id (*)(id, SEL, id, id, id, BOOL))objc_msgSend)(credCls, sel, self.username, self.password, @"", NO);
        }
    }
    if (!cred) {
        NSString *chosen = (types.count > 0) ? [types firstObject] : @"kSSAuthTypeDiffieHellman";
        SEL initSel = sel_registerName("initWithAuthenticationType:withUsername:withPassword:");
        cred = ((id (*)(id, SEL, id, id, id))objc_msgSend)([credCls alloc], initSel, chosen, self.username, self.password);
    }
    logEv("calling authenticateWithCredentials (type=%s)", [NSStringFromClass([cred class]) UTF8String]);
    SEL authSel = sel_registerName("authenticateWithCredentials:");
    ((void (*)(id, SEL, id))objc_msgSend)(s, authSel, cred);
}

- (void)ssSession:(id)s authenticationResult:(int)res {
    logEv("CB authenticationResult: %d", res);
    if (res == 1) self.authOk = YES;
}

- (void)ssSession:(id)s wantsSessionSelection:(NSArray *)types consoleUser:(NSString *)user {
    logEv("CB wantsSessionSelection: types=%s consoleUser=%s",
          [[types description] UTF8String], user ? [user UTF8String] : "(nil)");
    // 选择共享现有控制台会话（避免拉起新虚拟登录）
    NSString *pick = nil;
    for (id t in types) {
        NSString *ts = [t description];
        if ([ts rangeOfString:@"Console" options:NSCaseInsensitiveSearch].location != NSNotFound ||
            [ts rangeOfString:@"Share" options:NSCaseInsensitiveSearch].location != NSNotFound) {
            pick = t;
            break;
        }
    }
    if (!pick && types.count > 0) pick = [types firstObject];
    logEv("calling selectSession: %s", pick ? [[pick description] UTF8String] : "(nil)");
    SEL sel = sel_registerName("selectSession:");
    ((void (*)(id, SEL, id))objc_msgSend)(s, sel, pick);
}

- (void)ssSession:(id)s sessionSelectionResult:(int)res {
    logEv("CB sessionSelectionResult: %d", res);
}

- (void)ssSessionWantsDisplayConfiguration:(id)s {
    logEv("CB ssSessionWantsDisplayConfiguration (sending virtualDisplay1 2880x1800px / 1440x900pt)");
    NSDictionary *mode1 = @{
        @"widthInPixels": @(2880),
        @"heightInPixels": @(1800),
        @"widthInPoints": @(1440),
        @"heightInPoints": @(900),
        @"ppi": @(227),
        @"refreshRate": @(60),
        @"hiDPI": @YES,
        @"hdr": @NO,
    };
    NSDictionary *cfg = @{ @"virtualDisplay1": mode1 };
    SEL sel = sel_registerName("configureVirtualDisplaysWithDimensions:");
    if ([s respondsToSelector:sel]) {
        ((void (*)(id, SEL, id))objc_msgSend)(s, sel, cfg);
    }
}

- (void)ssSessionReady:(id)s {
    self.sessionReady = YES;
    BOOL pro = ((BOOL (*)(id, SEL))objc_msgSend)(s, sel_registerName("doesServerSupportProMode"));
    self.serverProMode = pro;
    uint16_t udpPort = ((uint16_t (*)(id, SEL))objc_msgSend)(s, sel_registerName("videoStream1UDPPort"));
    uint32_t avcW = ((uint32_t (*)(id, SEL))objc_msgSend)(s, sel_registerName("AVConferenceVideoWidth"));
    uint32_t avcH = ((uint32_t (*)(id, SEL))objc_msgSend)(s, sel_registerName("AVConferenceVideoHeight"));
    BOOL fps60 = ((BOOL (*)(id, SEL))objc_msgSend)(s, sel_registerName("videoStream1Supports60FPS"));
    logEv("CB ssSessionReady: doesServerSupportProMode=%d avc=%ux%u udpPort=%u supports60fps=%d",
          pro ? 1 : 0, avcW, avcH, udpPort, fps60 ? 1 : 0);

    // 设置控制模式并请求帧更新
    SEL cmSel = sel_registerName("setControlMode:");
    if ([s respondsToSelector:cmSel]) {
        ((void (*)(id, SEL, long))objc_msgSend)(s, cmSel, 1);
    }
    SEL ruSel = sel_registerName("requestUpdates");
    if ([s respondsToSelector:ruSel]) {
        BOOL ok = ((BOOL (*)(id, SEL))objc_msgSend)(s, ruSel);
        logEv("called requestUpdates -> %d", ok ? 1 : 0);
    }
}

- (void)ssSession:(id)s connectDidFail:(int)err {
    self.connectFailCode = err;
    logEv("CB connectDidFail: %d", err);
    self.finished = YES;
}

- (void)ssSessionTerminated:(id)s {
    self.terminated = YES;
    logEv("CB ssSessionTerminated");
    self.finished = YES;
}

- (void)ssSession:(id)s allowsControl:(BOOL)allows {
    logEv("CB allowsControl: %d", allows ? 1 : 0);
}

- (void)ssSession:(id)s virtualDisplayStateChanged:(BOOL)active {
    logEv("CB virtualDisplayStateChanged: %d", active ? 1 : 0);
}

- (void)ssSession:(id)s sizesChanged:(id)sizes {
    logEv("CB sizesChanged: %s", [[sizes description] UTF8String]);
}

- (void)ssSession:(id)s fullScreenUpdateProgress:(double)p {
    self.stdUpdateCount++;
    if (!self.gotStdFrame && p >= 0.99) {
        self.gotStdFrame = YES;
        self.stdFirstFrameMs = nowMs() - gT0;
        logEv("CB fullScreenUpdateProgress: %.2f (std first full frame @ %.1f ms)", p, self.stdFirstFrameMs);
    } else if (self.stdUpdateCount <= 3) {
        logEv("CB fullScreenUpdateProgress: %.2f", p);
    }
}

// --- High Performance (AVConference) Callbacks ---
- (void)ssSession:(id)s
    avcMediaSessionReady:(id)vs1
    videoClient:(id)vc1
    audioStream:(id)as
    secondaryVideoStream:(id)vs2
    secondaryVideoClient:(id)vc2 {
    self.avcReady = YES;
    self.videoStream1 = vs1;
    self.videoClient1 = vc1;
    uint16_t udpPort = ((uint16_t (*)(id, SEL))objc_msgSend)(s, sel_registerName("videoStream1UDPPort"));
    uint32_t avcW = ((uint32_t (*)(id, SEL))objc_msgSend)(s, sel_registerName("AVConferenceVideoWidth"));
    uint32_t avcH = ((uint32_t (*)(id, SEL))objc_msgSend)(s, sel_registerName("AVConferenceVideoHeight"));
    logEv("CB avcMediaSessionReady: vs1=%s vc1=%s as=%s avc=%ux%u udpPort=%u",
          vs1 ? [NSStringFromClass([vs1 class]) UTF8String] : "nil",
          vc1 ? [NSStringFromClass([vc1 class]) UTF8String] : "nil",
          as ? [NSStringFromClass([as class]) UTF8String] : "nil",
          avcW, avcH, udpPort);

    // 将远程视频流挂载到真实可见（无边框后台）窗口的 CALayer，确保 AVCRemoteVideoClient 完整解码与呈现
    dispatch_async(dispatch_get_main_queue(), ^{
        if (!self.previewWindow) {
            NSRect frame = NSMakeRect(40, 40, 960, 600);
            self.previewWindow = [[NSWindow alloc] initWithContentRect:frame
                                                             styleMask:NSWindowStyleMaskTitled
                                                               backing:NSBackingStoreBuffered
                                                                 defer:NO];
            self.previewWindow.releasedWhenClosed = NO;
            self.previewWindow.title = @"X1E HighPerf E2E Probe";
            self.previewWindow.contentView.wantsLayer = YES;
            self.videoLayer = [CALayer layer];
            self.videoLayer.frame = self.previewWindow.contentView.bounds;
            self.videoLayer.contentsGravity = kCAGravityResizeAspect;
            [self.previewWindow.contentView.layer addSublayer:self.videoLayer];
            [self.previewWindow orderFrontRegardless];
        }
        SEL setLayerSel = sel_registerName("setVideoLayer:forMode:");
        if (vc1 && [vc1 respondsToSelector:setLayerSel]) {
            ((void (*)(id, SEL, id, int))objc_msgSend)(vc1, setLayerSel, self.videoLayer, 0);
            logEv("attached CALayer to AVCRemoteVideoClient (mode=0)");
        }
        if (self.captureMoviePath.length > 0) {
            SEL capSel = sel_registerName("captureStreamNumber:toFileURL:");
            if ([s respondsToSelector:capSel]) {
                NSURL *u = [NSURL fileURLWithPath:self.captureMoviePath];
                ((void (*)(id, SEL, uint64_t, id))objc_msgSend)(s, capSel, 1ULL, u);
                logEv("enabled stream1 capture -> %s", [self.captureMoviePath UTF8String]);
            }
        }
    });
}

- (void)ssSession:(id)s avcVideoClientDidReceiveFirstFrame:(id)vc {
    self.gotFirstFrame = YES;
    self.firstFrameMs = nowMs() - gT0;
    uint32_t avcW = ((uint32_t (*)(id, SEL))objc_msgSend)(s, sel_registerName("AVConferenceVideoWidth"));
    uint32_t avcH = ((uint32_t (*)(id, SEL))objc_msgSend)(s, sel_registerName("AVConferenceVideoHeight"));
    uint16_t udpPort = ((uint16_t (*)(id, SEL))objc_msgSend)(s, sel_registerName("videoStream1UDPPort"));
    logEv("CB avcVideoClientDidReceiveFirstFrame! t=%.1f ms avc=%ux%u udpPort=%u",
          self.firstFrameMs, avcW, avcH, udpPort);
}

- (void)ssSession:(id)s mediaStreamError:(long)err errorSubCode:(long)sub {
    self.mediaErr = err;
    self.mediaSubErr = sub;
    logEv("CB mediaStreamError: err=%ld sub=%ld", err, sub);
}

- (void)ssSession:(id)s deviceInfo:(id)info {
    logEv("CB deviceInfo: %s", [[info description] UTF8String]);
}

- (void)ssSession:(id)s didSetLocalWindowUIResolution:(id)res {
    logEv("CB didSetLocalWindowUIResolution: %s", [[res description] UTF8String]);
}

@end

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        std::string host = "asus.local";
        std::string user = "xnu";
        std::string mode = "highperf";
        std::string outImg = "";
        std::string capFile = "";
        double durationSec = 15.0;

        for (int i = 1; i < argc; i++) {
            std::string a = argv[i];
            if (a == "--host" && i + 1 < argc) host = argv[++i];
            else if (a == "--user" && i + 1 < argc) user = argv[++i];
            else if (a == "--mode" && i + 1 < argc) mode = argv[++i];
            else if (a == "--duration" && i + 1 < argc) durationSec = atof(argv[++i]);
            else if (a == "--out-img" && i + 1 < argc) outImg = argv[++i];
            else if (a == "--cap-file" && i + 1 < argc) capFile = argv[++i];
        }
        const char *passEnv = getenv("SS_PASS");
        if (!passEnv || !passEnv[0]) {
            fprintf(stderr, "ERROR: SS_PASS env var not set\n");
            return 2;
        }

        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];

        NSBundle *ssb = [NSBundle bundleWithPath:@"/System/Library/PrivateFrameworks/ScreenSharing.framework"];
        if (![ssb load]) {
            fprintf(stderr, "ERROR: failed to load ScreenSharing.framework\n");
            return 3;
        }

        gT0 = nowMs();
        BOOL isHP = (mode == "highperf");
        logEv("START ss_highperf_e2e host=%s user=%s mode=%s duration=%.1fs",
              host.c_str(), user.c_str(), mode.c_str(), durationSec);

        E2EDelegate *del = [E2EDelegate new];
        del.username = @(user.c_str());
        del.password = @(passEnv);
        del.highPerf = isHP;
        del.outImgPath = @(outImg.c_str());
        del.captureMoviePath = @(capFile.c_str());
        del.durationSec = durationSec;

        Class addrCls = NSClassFromString(@"SSAddress");
        Class optsCls = NSClassFromString(@"SSConnectionOptions");
        Class sessCls = NSClassFromString(@"SSSession");

        NSString *urlStr = [NSString stringWithFormat:@"vnc://%s:5900", host.c_str()];
        id addr = ((id (*)(id, SEL, id))objc_msgSend)(addrCls, sel_registerName("addressFromString:"), urlStr);
        id opts = ((id (*)(id, SEL))objc_msgSend)(optsCls, sel_registerName("defaultOptions"));

        ((void (*)(id, SEL, long))objc_msgSend)(opts, sel_registerName("setScreenQualityMode:"), isHP ? 0 : 3);
        ((void (*)(id, SEL, BOOL))objc_msgSend)(opts, sel_registerName("setScreenQualitySet:"), YES);
        ((void (*)(id, SEL, BOOL))objc_msgSend)(opts, sel_registerName("setNoReconnect:"), YES);
        ((void (*)(id, SEL, BOOL))objc_msgSend)(opts, sel_registerName("setSkipUserPassDialogIfPossible:"), YES);
        if (isHP) {
            ((void (*)(id, SEL, long))objc_msgSend)(opts, sel_registerName("setNumVirtualDisplays:"), 1);
            Class dcCls = NSClassFromString(@"SSDisplayConfiguration");
            if (dcCls) {
                id dc = ((id (*)(id, SEL, long))objc_msgSend)([dcCls alloc], sel_registerName("initWithDisplayType:"), 1);
                ((void (*)(id, SEL, id))objc_msgSend)(opts, sel_registerName("setDisplayConfiguration:"), dc);
            }
        }

        id sess = [[sessCls alloc] init];
        del.session = sess;
        ((void (*)(id, SEL, id))objc_msgSend)(sess, sel_registerName("setPrimaryDelegate:"), del);
        ((void (*)(id, SEL, id))objc_msgSend)(sess, sel_registerName("setDelegateThread:"), [NSThread mainThread]);
        ((void (*)(id, SEL, BOOL))objc_msgSend)(sess, sel_registerName("setAppWantsProModeInterface:"), isHP);
        if (isHP) {
            ((void (*)(id, SEL, BOOL))objc_msgSend)(sess, sel_registerName("setUsingVirtualDisplay:"), YES);
        }

        logEv("calling connectToAddress:%s", [[addr description] UTF8String]);
        ((void (*)(id, SEL, id, id, double))objc_msgSend)(
            sess, sel_registerName("connectToAddress:withOptions:timeout:"), addr, opts, 15.0);

        double deadlineMs = nowMs() + (durationSec + 12.0) * 1000.0;
        double holdUntilMs = 0.0;
        bool snapped = false;
        bool completed = false;

        while (!del.finished && nowMs() < deadlineMs) {
            [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode
                                     beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];

            bool activeOk = isHP ? del.gotFirstFrame : (del.sessionReady && del.stdUpdateCount > 0);
            if (activeOk && holdUntilMs == 0.0) {
                holdUntilMs = nowMs() + durationSec * 1000.0;
                logEv("media active; holding for %.1fs stability window", durationSec);
            }

            // 在进入稳定期 2.5s 后抓取一次像素校验图
            if (activeOk && !snapped && nowMs() > (holdUntilMs - durationSec * 1000.0 + 2500.0)) {
                snapped = true;
                CGImageRef cg = NULL;
                if (isHP && del.previewWindow && !outImg.empty()) {
                    CGWindowID wid = (CGWindowID)[del.previewWindow windowNumber];
                    NSTask *t = [NSTask new];
                    t.executableURL = [NSURL fileURLWithPath:@"/usr/sbin/screencapture"];
                    t.arguments = @[@"-l", [NSString stringWithFormat:@"%u", wid], @"-x", @"-o", @(outImg.c_str())];
                    NSError *err = nil;
                    [t launchAndReturnError:&err];
                    [t waitUntilExit];
                    logEv("screencapture -l %u exit=%d", wid, t.terminationStatus);
                    if (t.terminationStatus == 0) {
                        NSURL *u = [NSURL fileURLWithPath:@(outImg.c_str())];
                        CGImageSourceRef src = CGImageSourceCreateWithURL((__bridge CFURLRef)u, NULL);
                        if (src) {
                            cg = CGImageSourceCreateImageAtIndex(src, 0, NULL);
                            CFRelease(src);
                        }
                    }
                } else if (!isHP) {
                    id fb = ((id (*)(id, SEL))objc_msgSend)(sess, sel_registerName("frameBuffer"));
                    if (fb) {
                        cg = ((CGImageRef (*)(id, SEL))objc_msgSend)(fb, sel_registerName("newCGImage"));
                        logEv("captured SSFrameBuffer -> cg=%p", (void *)cg);
                    }
                }
                if (cg) {
                    double mean = 0, stdv = 0, nbp = 0;
                    saveCGImageAndStats(cg, isHP ? "" : outImg.c_str(), &mean, &stdv, &nbp);
                    del.imgMean = mean;
                    del.imgStd = stdv;
                    del.imgNonBlack = nbp;
                    logEv("IMAGE_STATS w=%zu h=%zu mean=%.2f std=%.2f nonBlack=%.2f%% saved=%s",
                          CGImageGetWidth(cg), CGImageGetHeight(cg), mean, stdv, nbp,
                          outImg.empty() ? "(none)" : outImg.c_str());
                    CGImageRelease(cg);
                }
            }

            if (holdUntilMs > 0.0 && nowMs() >= holdUntilMs) {
                completed = !del.finished && !del.terminated;
                logEv("stability window completed (%.1fs)", durationSec);
                break;
            }
        }

        // 打印最终指标
        uint32_t avcW = ((uint32_t (*)(id, SEL))objc_msgSend)(sess, sel_registerName("AVConferenceVideoWidth"));
        uint32_t avcH = ((uint32_t (*)(id, SEL))objc_msgSend)(sess, sel_registerName("AVConferenceVideoHeight"));
        uint16_t udpPort = ((uint16_t (*)(id, SEL))objc_msgSend)(sess, sel_registerName("videoStream1UDPPort"));
        id metric = ((id (*)(id, SEL))objc_msgSend)(sess, sel_registerName("videoStream1Metric"));
        long rtcpTo = ((long (*)(id, SEL))objc_msgSend)(sess, sel_registerName("videoStream1RTCPTimeoutCount"));
        logEv("FINAL_SUMMARY mode=%s authOk=%d ready=%d proMode=%d avcReady=%d firstFrame=%d firstFrameMs=%.1f "
              "avc=%ux%u udpPort=%u rtcpTimeout=%ld mediaErr=%ld/%ld connectFail=%d terminated=%d "
              "stdUpdates=%d imgMean=%.2f imgStd=%.2f nonBlack=%.2f%% metric=%s",
              mode.c_str(), del.authOk, del.sessionReady, del.serverProMode, del.avcReady,
              del.gotFirstFrame, del.firstFrameMs, avcW, avcH, udpPort, rtcpTo,
              del.mediaErr, del.mediaSubErr, del.connectFailCode, del.terminated,
              del.stdUpdateCount, del.imgMean, del.imgStd, del.imgNonBlack,
              metric ? [[metric description] UTF8String] : "(nil)");

        const bool passed = completed && del.authOk && del.sessionReady && !del.terminated &&
                            !del.connectFailCode && !del.mediaErr && !del.mediaSubErr &&
                            (isHP ? (del.avcReady && del.gotFirstFrame && rtcpTo == 0)
                                  : del.stdUpdateCount > 0) &&
                            (outImg.empty() || (del.imgNonBlack > 0.0 && del.imgStd > 0.0));
        if (!del.terminated)
            ((void (*)(id, SEL))objc_msgSend)(sess, sel_registerName("disconnect"));
        [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode
                                 beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.5]];
        if (del.previewWindow) {
            [del.previewWindow close];
        }

        return passed ? 0 : 1;
    }
}
