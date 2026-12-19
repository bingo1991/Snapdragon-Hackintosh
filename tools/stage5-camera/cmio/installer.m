/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * X1E Camera Extension.app: asks sysextd to activate (default) or, with "deactivate", remove the X1E CMIO camera
 * extension inside this app, and prints sysextd's answer. Run from /Applications (sysextd's rule):
 *   "/Applications/X1E Camera Extension.app/Contents/MacOS/X1ECameraInstaller" [deactivate]
 * Same request flow as the C5 probe (../sysext-probe/probe.m).
 */
#import <Foundation/Foundation.h>
#import <SystemExtensions/SystemExtensions.h>

static NSString *const kExt = @"com.x1e.camera.sysext.Extension";

@interface Delegate : NSObject <OSSystemExtensionRequestDelegate>
@end

@implementation Delegate
- (OSSystemExtensionReplacementAction)request:(OSSystemExtensionRequest *)r
                  actionForReplacingExtension:(OSSystemExtensionProperties *)existing
                                withExtension:(OSSystemExtensionProperties *)ext
{
    (void)r;
    printf("replace %s(%s) -> %s(%s)\n", existing.bundleShortVersion.UTF8String, existing.bundleVersion.UTF8String,
           ext.bundleShortVersion.UTF8String, ext.bundleVersion.UTF8String);
    return OSSystemExtensionReplacementActionReplace;
}
- (void)requestNeedsUserApproval:(OSSystemExtensionRequest *)r
{
    (void)r;
    printf("RESULT needs user approval (System Settings > General > Login Items & Extensions > Camera Extensions)\n");
    fflush(stdout);
}
- (void)request:(OSSystemExtensionRequest *)r didFinishWithResult:(OSSystemExtensionRequestResult)result
{
    (void)r;
    printf("RESULT finished %ld (%s)\n", (long)result,
           result == OSSystemExtensionRequestCompleted ? "completed" : "will complete after reboot");
    exit(0);
}
- (void)request:(OSSystemExtensionRequest *)r didFailWithError:(NSError *)error
{
    (void)r;
    printf("RESULT failed: domain=%s code=%ld %s\n", error.domain.UTF8String, (long)error.code,
           error.localizedDescription.UTF8String);
    exit(1);
}
@end

int main(int argc, const char **argv)
{
    @autoreleasepool {
        const BOOL off = argc > 1 && !strcmp(argv[1], "deactivate");
        Delegate *d = [Delegate new];
        OSSystemExtensionRequest *req =
            off ? [OSSystemExtensionRequest deactivationRequestForExtension:kExt queue:dispatch_get_main_queue()]
                : [OSSystemExtensionRequest activationRequestForExtension:kExt queue:dispatch_get_main_queue()];
        req.delegate = d;
        [[OSSystemExtensionManager sharedManager] submitRequest:req];
        printf("submitted %s request for %s\n", off ? "deactivation" : "activation", kExt.UTF8String);
        fflush(stdout);
        [[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:60]];
        printf("RESULT no answer in 60 s\n");
    }
    return 2;
}
