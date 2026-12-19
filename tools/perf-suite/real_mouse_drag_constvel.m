
// Constant-velocity circular drag (never stalls at Lissajous turnaround corners;
// zero CGWindowListCopyWindowInfo IPC inside the drag loop; 180Hz event rate).
#import <Cocoa/Cocoa.h>
#import <CoreGraphics/CoreGraphics.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static BOOL findSafariWindow(CGRect *outRect) {
    CFArrayRef list = CGWindowListCopyWindowInfo(
        kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
        kCGNullWindowID);
    if (!list) return NO;
    BOOL found = NO;
    double bestArea = 0.0;
    CFIndex n = CFArrayGetCount(list);
    for (CFIndex i = 0; i < n; i++) {
        NSDictionary *info = (__bridge NSDictionary *)CFArrayGetValueAtIndex(list, i);
        NSString *owner = info[(NSString *)kCGWindowOwnerName];
        NSNumber *layer = info[(NSString *)kCGWindowLayer];
        if (!owner || !layer || layer.intValue != 0) continue;
        if (![owner isEqualToString:@"Safari"] && ![owner isEqualToString:@"Safari浏览器"]) continue;
        CGRect r = CGRectZero;
        if (CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)info[(NSString *)kCGWindowBounds], &r)) {
            double area = r.size.width * r.size.height;
            if (r.size.width >= 300.0 && r.size.height >= 200.0 && area > bestArea) {
                bestArea = area;
                *outRect = r;
                found = YES;
            }
        }
    }
    CFRelease(list);
    return found;
}

static void postMouse(CGEventType type, CGPoint pt) {
    CGEventRef ev = CGEventCreateMouseEvent(NULL, type, pt, kCGMouseButtonLeft);
    if (ev) {
        CGEventPost(kCGHIDEventTap, ev);
        CFRelease(ev);
    }
}

int main(int argc, const char *argv[]) {
    double seconds = 6.0;
    double hz = 180.0;
    double ampX = 110.0;
    double ampY = 45.0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = atof(argv[++i]);
        else if (!strcmp(argv[i], "--hz") && i + 1 < argc) hz = atof(argv[++i]);
        else if (!strcmp(argv[i], "--ampx") && i + 1 < argc) ampX = atof(argv[++i]);
        else if (!strcmp(argv[i], "--ampy") && i + 1 < argc) ampY = atof(argv[++i]);
    }
    @autoreleasepool {
        CGRect r = CGRectZero;
        if (!findSafariWindow(&r)) {
            fprintf(stderr, "real_mouse_drag: Safari window not found\n");
            return 2;
        }
        CGPoint startPt = CGPointMake(r.origin.x + fmin(240.0, r.size.width * 0.35), r.origin.y + 8.0);
        printf("Dragging Safari (%.0f,%.0f %.0fx%.0f) grab=(%.1f,%.1f) for %.1fs @ %.0fHz (const-vel)\n",
               r.origin.x, r.origin.y, r.size.width, r.size.height, startPt.x, startPt.y, seconds, hz);
        fflush(stdout);

        postMouse(kCGEventMouseMoved, startPt);
        usleep(40000);
        postMouse(kCGEventLeftMouseDown, startPt);
        usleep(30000);

        // Constant angular velocity ellipse: center = (startPt.x, startPt.y + ampY),
        // starts at top (0, -ampY) = startPt so motion begins immediately at full speed (~4.6 px/VBL)!
        const double freq = 0.65;
        uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        uint64_t stepNs = (uint64_t)(1e9 / hz);
        uint64_t steps = (uint64_t)(seconds * hz);
        double maxDisp = 0.0;
        for (uint64_t k = 1; k <= steps; k++) {
            uint64_t target = t0 + k * stepNs;
            uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
            if (target > now) {
                struct timespec ts;
                uint64_t diff = target - now;
                ts.tv_sec = (time_t)(diff / 1000000000ULL);
                ts.tv_nsec = (long)(diff % 1000000000ULL);
                nanosleep(&ts, NULL);
            }
            double t = (double)k / hz;
            double ang = 2.0 * M_PI * freq * t;
            double dx = ampX * sin(ang);
            double dy = ampY * (1.0 - cos(ang)); // stays >= 0 (never hits menu bar!)
            CGPoint cur = CGPointMake(startPt.x + dx, startPt.y + dy);
            postMouse(kCGEventLeftMouseDragged, cur);
            double d = hypot(dx, dy);
            if (d > maxDisp) maxDisp = d;
        }
        // Check actual displacement right before releasing
        CGRect rMid = CGRectZero;
        double actualDisp = 0.0;
        if (findSafariWindow(&rMid)) {
            actualDisp = hypot(rMid.origin.x - r.origin.x, rMid.origin.y - r.origin.y);
        }
        postMouse(kCGEventLeftMouseDragged, startPt);
        usleep(20000);
        postMouse(kCGEventLeftMouseUp, startPt);

        CGRect rAfter = CGRectZero;
        findSafariWindow(&rAfter);
        printf("Done steps=%llu maxDisp=%.1fpx actualEndDisp=%.1fpx final=(%.0f,%.0f)\n",
               (unsigned long long)steps, maxDisp, actualDisp, rAfter.origin.x, rAfter.origin.y);
    }
    return 0;
}

