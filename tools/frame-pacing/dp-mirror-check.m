#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>

int main(int argc, char **argv)
{
    @autoreleasepool {
        double seconds = argc > 1 ? atof(argv[1]) : 12;
        if (!(seconds >= 1 && seconds <= 180)) return 2;
        NSApplication *app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyAccessory];
        [app finishLaunching];
        NSScreen *screen = NSScreen.mainScreen;
        if (!screen) return 1;
        NSWindow *window = [[NSWindow alloc] initWithContentRect:screen.frame
                                                       styleMask:NSWindowStyleMaskBorderless
                                                         backing:NSBackingStoreBuffered defer:NO];
        window.level = NSStatusWindowLevel + 1;
        window.ignoresMouseEvents = YES;
        window.backgroundColor = NSColor.blackColor;
        NSView *view = window.contentView;
        view.wantsLayer = YES;
        CGFloat width = NSWidth(view.bounds), height = NSHeight(view.bounds);
        NSArray<NSColor *> *palette = @[NSColor.redColor, NSColor.greenColor, NSColor.blueColor,
                                         NSColor.whiteColor, NSColor.blackColor, NSColor.cyanColor,
                                         NSColor.magentaColor, NSColor.yellowColor];
        for (NSUInteger index = 0; index < palette.count; ++index) {
            CALayer *stripe = [CALayer layer];
            stripe.frame = CGRectMake(index * width / 8, height / 2, width / 8, height / 2);
            stripe.backgroundColor = palette[index].CGColor;
            [view.layer addSublayer:stripe];
        }
        CALayer *marker = [CALayer layer];
        marker.frame = CGRectMake(width / 16, height / 8, width / 12, height / 4);
        marker.backgroundColor = NSColor.whiteColor.CGColor;
        [view.layer addSublayer:marker];
        CABasicAnimation *motion = [CABasicAnimation animationWithKeyPath:@"position.x"];
        motion.fromValue = @(width / 10);
        motion.toValue = @(width * 0.9);
        motion.autoreverses = YES;
        motion.duration = 1.5;
        motion.repeatCount = HUGE_VALF;
        [marker addAnimation:motion forKey:@"motion"];
        view.layer.borderWidth = 6;
        view.layer.borderColor = NSColor.orangeColor.CGColor;
        [window orderFrontRegardless];
        printf("screen=%.0fx%.0f scale=%.2f seconds=%.1f\n", width, height, screen.backingScaleFactor, seconds);
        fflush(stdout);
        [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]];
        [window orderOut:nil];
    }
    return 0;
}
