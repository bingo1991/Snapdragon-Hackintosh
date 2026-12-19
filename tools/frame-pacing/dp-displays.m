#import <Cocoa/Cocoa.h>

static CGError setMainDisplay(CGDirectDisplayID *ids, uint32_t count, bool external)
{
    if (count != 2) return kCGErrorIllegalArgument;
    const CGDirectDisplayID sink = CGDisplayIsBuiltin(ids[0]) ? ids[1] : ids[0];
    const CGDirectDisplayID panel = sink == ids[1] ? ids[0] : ids[1];
    if (!CGDisplayIsBuiltin(panel) || CGDisplayIsBuiltin(sink) || CGDisplayModelNumber(sink) != 0xbc5a ||
        CGDisplayIsInMirrorSet(sink) || !CGDisplayIsActive(panel) || !CGDisplayIsActive(sink))
        return kCGErrorInvalidOperation;
    const CGPoint origin = CGDisplayBounds(external ? sink : panel).origin;
    CGDisplayConfigRef config = NULL;
    CGError result = CGBeginDisplayConfiguration(&config);
    if (result) return result;
    for (uint32_t index = 0; index < count; ++index) {
        const CGPoint current = CGDisplayBounds(ids[index]).origin;
        result = CGConfigureDisplayOrigin(config, ids[index], current.x - origin.x, current.y - origin.y);
        if (result) {
            CGCancelDisplayConfiguration(config);
            return result;
        }
    }
    return CGCompleteDisplayConfiguration(config, kCGConfigurePermanently);
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        CGDirectDisplayID ids[16];
        uint32_t count = 0;
        if (CGGetOnlineDisplayList(16, ids, &count) != kCGErrorSuccess) return 2;
        if (argc != 1) {
            if (argc != 2 || (strcmp(argv[1], "--external-main") && strcmp(argv[1], "--panel-main"))) return 2;
            CGError error = setMainDisplay(ids, count, !strcmp(argv[1], "--external-main"));
            if (error) fprintf(stderr, "CGConfigureDisplayOrigin failed (%d)\n", error);
            return error ? 1 : 0;
        }
        printf("online=%u screens=%lu\n", count, (unsigned long)NSScreen.screens.count);
        for (uint32_t index = 0; index < count; ++index) {
            CGDirectDisplayID display = ids[index];
            CGDisplayModeRef mode = CGDisplayCopyDisplayMode(display);
            CFUUIDRef uuid = CGDisplayCreateUUIDFromDisplayID(display);
            NSString *identity = uuid ? CFBridgingRelease(CFUUIDCreateString(NULL, uuid)) : @"?";
            if (uuid) CFRelease(uuid);
            printf("display=%u uuid=%s vendor=%x product=%x builtin=%d active=%d main=%d mirror=%d "
                   "bounds=%s pixels=%zux%zu hz=%.4f\n",
                   display, identity.UTF8String, CGDisplayVendorNumber(display), CGDisplayModelNumber(display),
                   CGDisplayIsBuiltin(display), CGDisplayIsActive(display), CGDisplayIsMain(display),
                   CGDisplayIsInMirrorSet(display), NSStringFromRect(CGDisplayBounds(display)).UTF8String,
                   mode ? CGDisplayModeGetPixelWidth(mode) : 0, mode ? CGDisplayModeGetPixelHeight(mode) : 0,
                   mode ? CGDisplayModeGetRefreshRate(mode) : 0);
            if (mode) CGDisplayModeRelease(mode);
        }
        for (NSScreen *screen in NSScreen.screens)
            printf("screen=%u name=%s scale=%.2f maxHz=%ld\n",
                   [screen.deviceDescription[@"NSScreenNumber"] unsignedIntValue],
                   screen.localizedName.UTF8String, screen.backingScaleFactor, (long)screen.maximumFramesPerSecond);
    }
    return 0;
}
