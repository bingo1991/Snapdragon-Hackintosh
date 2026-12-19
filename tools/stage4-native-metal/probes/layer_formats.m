// SPDX-License-Identifier: MIT
// Issue #5. Run on the Yoga desktop once per display profile.
// clang -fobjc-arc -framework AppKit -framework Metal -framework QuartzCore layer_formats.m -o layer_formats
#import <AppKit/AppKit.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

int main(void) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        if (!device || !NSScreen.screens.count) {
            fprintf(stderr, "A Metal device and an active display are required.\n");
            return 1;
        }
        printf("GPU: %s\n", device.name.UTF8String);
        for (NSScreen *screen in NSScreen.screens) {
            printf("Display: %s, P3: %s\n", screen.localizedName.UTF8String,
                   [screen canRepresentDisplayGamut:NSDisplayGamutP3] ? "yes" : "no");
        }
        // Only check the setter. Acceptance alone says nothing about presentation.
        for (NSNumber *value in @[@80, @552, @554]) {
            CAMetalLayer *layer = [CAMetalLayer layer];
            layer.device = device;
            @try {
                layer.pixelFormat = (MTLPixelFormat)value.unsignedIntegerValue;
                printf("format %u: accepted\n", value.unsignedIntValue);
            } @catch (NSException *exception) {
                printf("format %u: rejected (%s)\n", value.unsignedIntValue,
                       exception.reason.UTF8String ?: "unknown reason");
            }
        }
    }
    return 0;
}
