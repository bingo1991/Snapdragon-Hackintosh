#import <Foundation/Foundation.h>
#import <CoreGraphics/CoreGraphics.h>
#import <ColorSync/ColorSync.h>
#include <math.h>
#include <unistd.h>

static NSString *const root = @"/Library/Displays/Contents/Resources/Overrides";
static NSString *const identity = @"44726F69-6456-4D00-0000-000001010125";
static const uint32_t widths[] = {1920, 1680, 1600, 1440, 1280, 1792, 1472, 1344, 1152, 1024};

static NSDictionary *overrides(void)
{
    NSMutableArray *sizes = [NSMutableArray array];
    for (size_t index = 0; index < sizeof(widths) / sizeof(widths[0]); ++index) {
        uint32_t width = widths[index] * 2;
        uint32_t height = width * 5 / 8;
        uint32_t entry[] = {CFSwapInt32HostToBig(width), CFSwapInt32HostToBig(height), CFSwapInt32HostToBig(1)};
        [sizes addObject:[NSData dataWithBytes:entry length:index < 5 ? 8 : 12]];
    }
    NSMutableDictionary *files = [NSMutableDictionary dictionary];
    for (NSNumber *vendor in @[@0, @0x0f33]) {
        uint64_t policy = CFSwapInt64HostToBig(1);
        NSDictionary *settings = @{
            @"DisplayVendorID": vendor, @"DisplayProductID": @0xbc5a,
            @"DisplayProductName": @"TYPEC", @"IOGFlags": @4,
            @"display-refresh-rate-policy": [NSData dataWithBytes:&policy length:sizeof(policy)],
            @"scale-resolutions": sizes
        };
        NSString *path = [NSString stringWithFormat:@"DisplayVendorID-%x/DisplayProductID-bc5a", vendor.unsignedIntValue];
        files[path] = files[[path stringByAppendingPathExtension:@"plist"]] = settings;
    }
    return files;
}

static CGDirectDisplayID externalDisplay(void)
{
    CGDirectDisplayID displays[16];
    uint32_t count = 0;
    if (CGGetActiveDisplayList(16, displays, &count)) return 0;
    for (uint32_t index = 0; index < count; ++index) {
        CGDirectDisplayID display = displays[index];
        uint32_t vendor = CGDisplayVendorNumber(display);
        if (CGDisplayIsBuiltin(display) || CGDisplayIsInMirrorSet(display) ||
            CGDisplayModelNumber(display) != 0xbc5a || (vendor != 0 && vendor != 0xf33)) continue;
        CFUUIDRef uuid = CGDisplayCreateUUIDFromDisplayID(display);
        if (!uuid) continue;
        NSString *name = CFBridgingRelease(CFUUIDCreateString(NULL, uuid));
        CFRelease(uuid);
        if ([identity isEqualToString:name]) return display;
    }
    return 0;
}

static int updateOverrides(BOOL install)
{
    if (geteuid()) {
        fprintf(stderr, "Run --install or --rollback as root.\n");
        return 2;
    }
    NSFileManager *manager = NSFileManager.defaultManager;
    NSString *backup = [root stringByAppendingPathComponent:@".x1e-cys-bc5a-backup.plist"];
    NSDictionary *files = overrides();
    BOOL saved = [manager fileExistsAtPath:backup];
    if (!install && !saved) {
        fprintf(stderr, "No CYS backup. Overrides unchanged.\n");
        return 3;
    }
    NSMutableDictionary *original = saved ? [NSMutableDictionary dictionaryWithContentsOfFile:backup]
                                          : [NSMutableDictionary dictionary];
    if (!original || (saved && original.count != files.count)) return 4;
    NSError *error = nil;
    for (NSString *relative in files) {
        NSString *path = [root stringByAppendingPathComponent:relative];
        BOOL exists = [manager fileExistsAtPath:path];
        NSData *current = exists ? [NSData dataWithContentsOfFile:path options:0 error:&error] : nil;
        if (exists && !current) break;
        if (!saved) {
            original[relative] = current ?: @NO;
        } else {
            id old = original[relative];
            if (![old isKindOfClass:NSData.class] && ![old isEqual:@NO]) return 4;
            if (exists && ![current isEqual:old] && ![[NSDictionary dictionaryWithContentsOfFile:path] isEqual:files[relative]]) {
                fprintf(stderr, "Modified externally, leaving all files unchanged: %s\n", path.fileSystemRepresentation);
                return 5;
            }
        }
    }
    if (!error && !saved) {
        if (![manager createDirectoryAtPath:root withIntermediateDirectories:YES attributes:nil error:&error] ||
            ![original writeToFile:backup atomically:YES]) {
            fprintf(stderr, "Cannot save CYS overrides backup.\n");
            return 6;
        }
    }
    if (!error) for (NSString *relative in files) {
        NSString *path = [root stringByAppendingPathComponent:relative];
        id old = original[relative];
        if (!install && [old isEqual:@NO]) {
            if ([manager fileExistsAtPath:path] && ![manager removeItemAtPath:path error:&error]) break;
        } else {
            NSData *data = install ? [NSPropertyListSerialization dataWithPropertyList:files[relative]
                format:NSPropertyListXMLFormat_v1_0 options:0 error:&error] : old;
            if (!data || ![manager createDirectoryAtPath:path.stringByDeletingLastPathComponent
                withIntermediateDirectories:YES attributes:nil error:&error] ||
                ![data writeToFile:path options:NSDataWritingAtomic error:&error] ||
                ![manager setAttributes:@{NSFilePosixPermissions: @0644} ofItemAtPath:path error:&error]) break;
        }
        printf("%s %s\n", install ? "installed" : "restored", path.fileSystemRepresentation);
    }
    if (!error && !install) [manager removeItemAtPath:backup error:&error];
    if (error) {
        fprintf(stderr, "%s\n", error.localizedDescription.UTF8String);
        if (install && !saved && [manager fileExistsAtPath:backup]) updateOverrides(NO);
        return 7;
    }
    return 0;
}

static BOOL matches(CGDisplayModeRef mode, size_t width, double hz)
{
    return mode && CGDisplayModeGetWidth(mode) == width && CGDisplayModeGetHeight(mode) == width * 5 / 8 &&
        CGDisplayModeGetPixelWidth(mode) == 2 * width && CGDisplayModeGetPixelHeight(mode) == 2 * CGDisplayModeGetHeight(mode) &&
        CGDisplayModeIsUsableForDesktopGUI(mode) && fabs(CGDisplayModeGetRefreshRate(mode) - hz) < 0.5;
}

static void printMode(const char *label, CGDisplayModeRef mode)
{
    printf("%s %zux%zu backing=%zux%zu hz=%.4f gui=%d hidpi=%d\n", label,
        CGDisplayModeGetWidth(mode), CGDisplayModeGetHeight(mode), CGDisplayModeGetPixelWidth(mode),
        CGDisplayModeGetPixelHeight(mode), CGDisplayModeGetRefreshRate(mode), CGDisplayModeIsUsableForDesktopGUI(mode),
        matches(mode, CGDisplayModeGetWidth(mode), CGDisplayModeGetRefreshRate(mode)));
    fflush(stdout);
}

static CGError apply(CGDirectDisplayID display, CGDisplayModeRef mode, CGConfigureOption scope)
{
    if (externalDisplay() != display) return kCGErrorInvalidOperation;
    CGDisplayConfigRef config = NULL;
    CGError result = CGBeginDisplayConfiguration(&config);
    if (result) return result;
    result = CGConfigureDisplayWithDisplayMode(config, display, mode, NULL);
    if (result) CGCancelDisplayConfiguration(config);
    else result = CGCompleteDisplayConfiguration(config, scope);
    return result;
}

static int configure(CGDirectDisplayID display, size_t width, double hz, BOOL preview)
{
    CGDisplayModeRef current = CGDisplayCopyDisplayMode(display);
    if (!current) return 8;
    printMode("current", current);
    if (!hz) hz = CGDisplayModeGetRefreshRate(current);
    NSDictionary *options = @{(__bridge NSString *)kCGDisplayShowDuplicateLowResolutionModes: @YES};
    CFArrayRef modes = CGDisplayCopyAllDisplayModes(display, (__bridge CFDictionaryRef)options);
    CGDisplayModeRef selected = NULL;
    for (CFIndex index = 0; modes && index < CFArrayGetCount(modes); ++index) {
        CGDisplayModeRef mode = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, index);
        if (!width) printMode("mode", mode);
        if (matches(mode, width, hz)) selected = mode;
    }
    int result = modes ? 0 : 9;
    if (width && !selected) {
        fprintf(stderr, "No usable %zux%zu 2x mode at %.2f Hz. Display unchanged.\n", width, width * 5 / 8, hz);
        result = 10;
    } else if (width) {
        CGConfigureOption scope = preview ? kCGConfigureForAppOnly : kCGConfigurePermanently;
        CGError status = apply(display, selected, scope);
        if (status) {
            fprintf(stderr, "Mode change failed (%d).\n", status);
            result = 11;
        } else {
            usleep(500000);
            CGDisplayModeRef actual = CGDisplayCopyDisplayMode(display);
            if (actual) printMode("applied", actual);
            if (!matches(actual, width, hz)) result = 12;
            if (actual) CGDisplayModeRelease(actual);
            if (preview && !result) sleep(10);
            if (preview || result) {
                status = apply(display, current, scope);
                printf("restore=%d\n", status);
                if (status) result = 13;
            }
        }
    }
    if (modes) CFRelease(modes);
    CGDisplayModeRelease(current);
    return result;
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        if (argc == 2 && !strcmp(argv[1], "--rollback")) return updateOverrides(NO);
        if (argc == 2 && !strcmp(argv[1], "--dump")) {
            NSData *xml = [NSPropertyListSerialization dataWithPropertyList:overrides()
                format:NSPropertyListXMLFormat_v1_0 options:0 error:nil];
            return xml && fwrite(xml.bytes, 1, xml.length, stdout) == xml.length ? 0 : 1;
        }
        BOOL install = argc == 2 && !strcmp(argv[1], "--install");
        BOOL list = argc == 1 || (argc == 2 && !strcmp(argv[1], "--list"));
        BOOL preview = argc >= 2 && !strcmp(argv[1], "--preview");
        size_t width = 0;
        double hz = 0;
        if (!install && !list) {
            if ((argc == 3 || argc == 4) && (preview || !strcmp(argv[1], "--set"))) {
                NSString *requested = [NSString stringWithUTF8String:argv[2]];
                for (size_t index = 0; index < sizeof(widths) / sizeof(widths[0]); ++index)
                    if ([requested isEqualToString:@(widths[index]).stringValue]) width = widths[index];
                if (argc == 4 && (!strcmp(argv[3], "60") || !strcmp(argv[3], "120") || !strcmp(argv[3], "144")))
                    hz = atoi(argv[3]);
            }
            if (!width || (argc == 4 && !hz)) {
                fprintf(stderr, "Usage: %s --list | --dump | --install | --rollback | --preview WIDTH [HZ] | --set WIDTH [HZ]\n", argv[0]);
                return 2;
            }
        }
        CGDirectDisplayID display = externalDisplay();
        if (!display) {
            fprintf(stderr, "Active independent CYSBC5A display not found.\n");
            return 3;
        }
        printf("external=%u vendor=%x model=%x uuid=%s\n", display, CGDisplayVendorNumber(display),
            CGDisplayModelNumber(display), identity.UTF8String);
        return install ? updateOverrides(YES) : configure(display, width, hz, preview);
    }
}
