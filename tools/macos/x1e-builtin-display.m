#import <Foundation/Foundation.h>
#import <CoreGraphics/CoreGraphics.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const uint32_t kAsusDisplayVendor = 0x0610;
static const uint32_t kAsusDisplayProduct = 0xa550;

static CGDirectDisplayID findBuiltinDisplay(void)
{
    CGDirectDisplayID displays[16];
    uint32_t count = 0;
    if (CGGetActiveDisplayList(16, displays, &count) != kCGErrorSuccess)
        return 0;

    CGDirectDisplayID fallback = 0;
    for (uint32_t index = 0; index < count; ++index) {
        CGDirectDisplayID display = displays[index];
        if (CGDisplayVendorNumber(display) == kAsusDisplayVendor &&
            CGDisplayModelNumber(display) == kAsusDisplayProduct)
            return display;
        if (!fallback && CGDisplayIsBuiltin(display))
            fallback = display;
    }
    return fallback;
}

static BOOL modeMatches(CGDisplayModeRef mode, size_t width, size_t height, double hz)
{
    if (!mode || !CGDisplayModeIsUsableForDesktopGUI(mode))
        return NO;
    if (CGDisplayModeGetWidth(mode) != width || CGDisplayModeGetHeight(mode) != height)
        return NO;
    if (CGDisplayModeGetPixelWidth(mode) != width * 2 || CGDisplayModeGetPixelHeight(mode) != height * 2)
        return NO;
    if (hz <= 0)
        return YES;
    const double refresh = CGDisplayModeGetRefreshRate(mode);
    return refresh == 0 || fabs(refresh - hz) < 1.0;
}

static void printMode(const char *label, CGDisplayModeRef mode)
{
    if (!mode)
        return;
    printf("%s %zux%zu backing=%zux%zu hz=%.4f usable=%d\n",
           label,
           CGDisplayModeGetWidth(mode), CGDisplayModeGetHeight(mode),
           CGDisplayModeGetPixelWidth(mode), CGDisplayModeGetPixelHeight(mode),
           CGDisplayModeGetRefreshRate(mode),
           CGDisplayModeIsUsableForDesktopGUI(mode));
    fflush(stdout);
}

static CGDisplayModeRef findMode(CGDirectDisplayID display, size_t width, size_t height, double hz,
                                 BOOL printModes)
{
    NSDictionary *options = @{(__bridge NSString *)kCGDisplayShowDuplicateLowResolutionModes: @YES};
    CFArrayRef modes = CGDisplayCopyAllDisplayModes(display, (__bridge CFDictionaryRef)options);
    CGDisplayModeRef best = NULL;
    double bestScore = -1;

    for (CFIndex index = 0; modes && index < CFArrayGetCount(modes); ++index) {
        CGDisplayModeRef mode = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, index);
        if (printModes)
            printMode("mode", mode);
        if (!modeMatches(mode, width, height, hz))
            continue;
        const double refresh = CGDisplayModeGetRefreshRate(mode);
        const double score = refresh == 0 ? 1.0 : (fabs(refresh - hz) < 0.1 ? 3.0 : 2.0);
        if (!best || score > bestScore) {
            best = mode;
            bestScore = score;
        }
    }
    if (modes)
        CFRelease(modes);
    return best;
}

static CGError applyMode(CGDirectDisplayID display, CGDisplayModeRef mode)
{
    CGDisplayConfigRef config = NULL;
    CGError result = CGBeginDisplayConfiguration(&config);
    if (result != kCGErrorSuccess)
        return result;
    result = CGConfigureDisplayWithDisplayMode(config, display, mode, NULL);
    if (result != kCGErrorSuccess)
        CGCancelDisplayConfiguration(config);
    else
        result = CGCompleteDisplayConfiguration(config, kCGConfigurePermanently);
    return result;
}

static int listModes(void)
{
    CGDirectDisplayID display = findBuiltinDisplay();
    if (!display)
        return 3;
    CGDisplayModeRef current = CGDisplayCopyDisplayMode(display);
    printMode("current", current);
    if (current)
        CGDisplayModeRelease(current);

    NSDictionary *options = @{(__bridge NSString *)kCGDisplayShowDuplicateLowResolutionModes: @YES};
    CFArrayRef modes = CGDisplayCopyAllDisplayModes(display, (__bridge CFDictionaryRef)options);
    for (CFIndex index = 0; modes && index < CFArrayGetCount(modes); ++index)
        printMode("mode", (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, index));
    const int result = modes ? 0 : 4;
    if (modes)
        CFRelease(modes);
    return result;
}

static int configure(size_t width, size_t height, double hz, BOOL ensure, BOOL printModes)
{
    const int attempts = ensure ? 20 : 1;
    for (int attempt = 0; attempt < attempts; ++attempt) {
        @autoreleasepool {
            CGDirectDisplayID display = findBuiltinDisplay();
            if (display) {
                CGDisplayModeRef current = CGDisplayCopyDisplayMode(display);
                if (current) {
                    if (ensure && modeMatches(current, width, height, hz)) {
                        printMode("already", current);
                        CGDisplayModeRelease(current);
                        return 0;
                    }
                    if (!ensure || attempt == attempts - 1)
                        printMode("current", current);
                    CGDisplayModeRelease(current);
                }

                CGDisplayModeRef selected = findMode(display, width, height, hz, printModes);
                if (selected) {
                    const CGError status = applyMode(display, selected);
                    if (status == kCGErrorSuccess) {
                        usleep(500000);
                        CGDisplayModeRef actual = CGDisplayCopyDisplayMode(display);
                        if (actual) {
                            printMode("applied", actual);
                            const BOOL ok = modeMatches(actual, width, height, hz);
                            CGDisplayModeRelease(actual);
                            if (ok)
                                return 0;
                        }
                    } else if (!ensure || attempt == attempts - 1) {
                        fprintf(stderr, "CGCompleteDisplayConfiguration failed: %d\n", status);
                    }
                } else if (!ensure && printModes) {
                    fprintf(stderr, "No usable %zux%zu 2x mode%s%s\n", width, height,
                            hz > 0 ? " at " : "", hz > 0 ? [[NSString stringWithFormat:@"%.1f Hz", hz] UTF8String] : "");
                }
            }
        }
        if (attempt + 1 < attempts)
            sleep(1);
    }
    return 1;
}

static void usage(const char *program)
{
    fprintf(stderr,
            "Usage: %s --list | --ensure WIDTH HEIGHT [HZ] | --set WIDTH HEIGHT [HZ]\n",
            program);
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        BOOL list = argc == 2 && !strcmp(argv[1], "--list");
        BOOL ensure = argc >= 4 && !strcmp(argv[1], "--ensure");
        BOOL set = argc >= 4 && !strcmp(argv[1], "--set");
        if (!list && !ensure && !set) {
            usage(argv[0]);
            return 2;
        }

        CGDirectDisplayID display = findBuiltinDisplay();
        if (!display) {
            fprintf(stderr, "No active built-in ASUS display found.\n");
            return 3;
        }
        printf("builtin=%u vendor=%x model=%x\n",
               display, CGDisplayVendorNumber(display), CGDisplayModelNumber(display));

        if (list)
            return listModes();

        const char *widthText = argv[2];
        const char *heightText = argv[3];
        char *widthEnd = NULL, *heightEnd = NULL;
        const unsigned long width = strtoul(widthText, &widthEnd, 10);
        const unsigned long height = strtoul(heightText, &heightEnd, 10);
        const double hz = argc >= 5 ? strtod(argv[4], NULL) : 0;
        if (!width || !height || *widthEnd || *heightEnd) {
            usage(argv[0]);
            return 2;
        }
        return configure(width, height, hz, ensure, NO);
    }
}
