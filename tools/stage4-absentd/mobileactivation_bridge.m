// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Local MobileActivation bridge for the X1E target.
//
// The stock mobileactivationd requires an Apple SEP BootPolicy/OIC that this
// Snapdragon board does not have, so it traps during startup and launchd
// restarts it every ten seconds.  MobileActivationMacOS clients then keep
// receiving "connection invalid", and several System Settings and account
// paths wait on that failure.
//
// This process replaces only the local daemon service.  It answers the
// per-device state queries used to unblock local UI with a fixed local state
// (Activated / Unenrolled), and replies with a clean local NSError for
// operations that need Apple SEP/OIC-backed device identity (BAA, DCRT/UCRT,
// attestation, activation changes).  Declaring the complete protocol also
// stops NSXPC from dropping those requests as unknown selectors.  It is not an
// activation bypass: Apple's server authentication, ADI/Anisette provisioning,
// and account attestation still use their normal network paths and can still
// reject this unsupported platform.  No account credentials, tokens, request
// arguments, or PII are logged here.

#import <Foundation/Foundation.h>

#include <stdio.h>
#include <string.h>


@protocol MobileActivationMacOSProtocol <NSObject>
- (void)copyAutomaticTimeEnabledWithCompletion:
    (void (^)(NSDictionary *state, NSError *error))completion;
- (void)copyRTCResetCountWithCompletionBlock:
    (void (^)(NSDictionary *state, NSError *error))completion;
- (void)copyMonotonicClockWithCompletionBlock:
    (void (^)(NSDictionary *state, NSError *error))completion;
- (void)createActivationInfo:(NSDictionary *)options
         withCompletionBlock:
    (void (^)(NSDictionary *state, NSError *error))completion;
- (void)handleActivationInfo:(NSData *)activationInfo
                     options:(NSDictionary *)options
         withCompletionBlock:
    (void (^)(NSDictionary *state, NSError *error))completion;
- (void)deactivateDeviceWithOptions:(NSDictionary *)options
                         completion:
    (void (^)(NSDictionary *state, NSError *error))completion;
- (void)copyGestaltKey:(NSString *)key
    withCompletionBlock:
    (void (^)(NSDictionary *state, NSError *error))completion;
- (void)getActivationState:(NSDictionary *)options
       withCompletionBlock:
    (void (^)(NSDictionary *state, NSError *error))completion;
- (void)issueClientCertificateWithReferenceKey:(NSData *)referenceKey
                                       options:(NSDictionary *)options
                                    completion:
    (void (^)(NSDictionary *state, NSError *error))completion;
- (void)copyAttestationDictionaryWithCompletionBlock:(NSData *)referenceKey
                                              options:(NSDictionary *)options
                                           completion:
    (void (^)(NSDictionary *state, NSError *error))completion;
- (void)getUCRTActivationLockStateWithCompletionBlock:
    (void (^)(NSDictionary *state, NSError *error))completion;
- (void)getUCRTDEPEnrollmentStateWithCompletionBlock:
    (void (^)(NSDictionary *state, NSError *error))completion;
- (void)getUCRTSalvageStateWithCompletionBlock:
    (void (^)(NSDictionary *state, NSError *error))completion;
- (void)copyUCRTVersionInfoWithCompletionBlock:
    (void (^)(NSDictionary *state, NSError *error))completion;
- (void)getDCRTStateWithCompletionBlock:(NSDictionary *)options
                       withCompletion:
    (void (^)(NSDictionary *state, NSError *error))completion;
- (void)copyDCRTWithCompletionBlock:(NSDictionary *)options
                     withCompletion:
    (void (^)(NSDictionary *state, NSError *error))completion;
- (void)issueUCRT:(NSDictionary *)options
    withCompletionBlock:
    (void (^)(NSDictionary *state, NSError *error))completion;
- (void)issueDCRT:(NSDictionary *)options
    withCompletionBlock:
    (void (^)(NSDictionary *state, NSError *error))completion;
@end


@interface X1EMobileActivationBridge : NSObject <NSXPCListenerDelegate,
                                                  MobileActivationMacOSProtocol>
@end

static X1EMobileActivationBridge *gBridge;
static NSXPCListener *gListener;


static void x1e_bridge_log(NSString *message)
{
    const char *path = "/private/var/tmp/x1e-mobileactivationd-bridge.log";
    FILE *stream = fopen(path, "a");
    if (!stream) {
        return;
    }

    // These records contain only selectors, process IDs, UIDs and the fixed
    // local state.  Deliberately never log method arguments or account data.
    fprintf(stream, "%s\n", message.UTF8String);
    fclose(stream);
}


static NSString *x1e_caller_summary(void)
{
    NSXPCConnection *connection = [NSXPCConnection currentConnection];
    if (!connection) {
        return @"pid=unknown uid=unknown";
    }
    return [NSString stringWithFormat:@"pid=%d uid=%u",
            connection.processIdentifier,
            connection.effectiveUserIdentifier];
}


static NSError *x1e_bridge_unavailable(NSString *selector)
{
    NSString *description = [NSString stringWithFormat:
        @"%@ is unavailable on the local X1E MobileActivation status bridge",
        selector];
    return [NSError errorWithDomain:@"com.apple.MobileActivation.ErrorDomain"
                               code:-1
                           userInfo:@{ NSLocalizedDescriptionKey: description }];
}


static void x1e_bridge_reply_unavailable(
    NSString *selector,
    void (^completion)(NSDictionary *state, NSError *error))
{
    x1e_bridge_log([NSString stringWithFormat:@"%@ %@ -> local unavailable",
        selector, x1e_caller_summary()]);
    if (completion) {
        completion(nil, x1e_bridge_unavailable(selector));
    }
}


@implementation X1EMobileActivationBridge

- (BOOL)listener:(NSXPCListener *)listener
    shouldAcceptNewConnection:(NSXPCConnection *)newConnection
{
    (void)listener;
    newConnection.exportedInterface =
        [NSXPCInterface interfaceWithProtocol:@protocol(MobileActivationMacOSProtocol)];
    newConnection.exportedObject = self;
    [newConnection resume];

    x1e_bridge_log([NSString stringWithFormat:
        @"accepted connection %@", x1e_caller_summary()]);
    return YES;
}

- (void)copyAutomaticTimeEnabledWithCompletion:
    (void (^)(NSDictionary *state, NSError *error))completion
{
    x1e_bridge_reply_unavailable(@"copyAutomaticTimeEnabledWithCompletion:",
                                 completion);
}

- (void)copyRTCResetCountWithCompletionBlock:
    (void (^)(NSDictionary *state, NSError *error))completion
{
    x1e_bridge_reply_unavailable(@"copyRTCResetCountWithCompletionBlock:",
                                 completion);
}

- (void)copyMonotonicClockWithCompletionBlock:
    (void (^)(NSDictionary *state, NSError *error))completion
{
    x1e_bridge_reply_unavailable(@"copyMonotonicClockWithCompletionBlock:",
                                 completion);
}

- (void)createActivationInfo:(NSDictionary *)options
         withCompletionBlock:
    (void (^)(NSDictionary *state, NSError *error))completion
{
    (void)options;
    x1e_bridge_reply_unavailable(
        @"createActivationInfo:withCompletionBlock:", completion);
}

- (void)handleActivationInfo:(NSData *)activationInfo
                     options:(NSDictionary *)options
         withCompletionBlock:
    (void (^)(NSDictionary *state, NSError *error))completion
{
    (void)activationInfo;
    (void)options;
    x1e_bridge_reply_unavailable(
        @"handleActivationInfo:options:withCompletionBlock:", completion);
}

- (void)deactivateDeviceWithOptions:(NSDictionary *)options
                         completion:
    (void (^)(NSDictionary *state, NSError *error))completion
{
    (void)options;
    x1e_bridge_reply_unavailable(
        @"deactivateDeviceWithOptions:completion:", completion);
}

- (void)copyGestaltKey:(NSString *)key
    withCompletionBlock:
    (void (^)(NSDictionary *state, NSError *error))completion
{
    (void)key;
    x1e_bridge_reply_unavailable(@"copyGestaltKey:withCompletionBlock:",
                                 completion);
}

- (void)getActivationState:(NSDictionary *)options
       withCompletionBlock:
    (void (^)(NSDictionary *state, NSError *error))completion
{
    (void)options;
    // Match the original MobileActivationMacOSDaemon's kMAActivationStateKey
    // value (capital A), as confirmed from the arm64e slice in p19.
    NSDictionary *state = @{ @"ActivationState": @"Activated" };
    x1e_bridge_log([NSString stringWithFormat:
        @"getActivationState %@ -> local Activated", x1e_caller_summary()]);
    if (completion) {
        completion(state, nil);
    }
}

- (void)issueClientCertificateWithReferenceKey:(NSData *)referenceKey
                                       options:(NSDictionary *)options
                                    completion:
    (void (^)(NSDictionary *state, NSError *error))completion
{
    (void)referenceKey;
    (void)options;
    x1e_bridge_reply_unavailable(
        @"issueClientCertificateWithReferenceKey:options:completion:",
        completion);
}

- (void)copyAttestationDictionaryWithCompletionBlock:(NSData *)referenceKey
                                              options:(NSDictionary *)options
                                           completion:
    (void (^)(NSDictionary *state, NSError *error))completion
{
    (void)referenceKey;
    (void)options;
    x1e_bridge_reply_unavailable(
        @"copyAttestationDictionaryWithCompletionBlock:options:completion:",
        completion);
}

- (void)getUCRTActivationLockStateWithCompletionBlock:
    (void (^)(NSDictionary *state, NSError *error))completion
{
    x1e_bridge_reply_unavailable(
        @"getUCRTActivationLockStateWithCompletionBlock:", completion);
}

- (void)getUCRTDEPEnrollmentStateWithCompletionBlock:
    (void (^)(NSDictionary *state, NSError *error))completion
{
    NSDictionary *state = @{ @"DEPEnrollmentState": @"UCRTDEPStateUnenrolled" };
    x1e_bridge_log([NSString stringWithFormat:
        @"getUCRTDEPEnrollmentState %@ -> local Unenrolled", x1e_caller_summary()]);
    if (completion) {
        completion(state, nil);
    }
}

- (void)getUCRTSalvageStateWithCompletionBlock:
    (void (^)(NSDictionary *state, NSError *error))completion
{
    x1e_bridge_reply_unavailable(
        @"getUCRTSalvageStateWithCompletionBlock:", completion);
}

- (void)copyUCRTVersionInfoWithCompletionBlock:
    (void (^)(NSDictionary *state, NSError *error))completion
{
    x1e_bridge_reply_unavailable(
        @"copyUCRTVersionInfoWithCompletionBlock:", completion);
}

- (void)getDCRTStateWithCompletionBlock:(NSDictionary *)options
                       withCompletion:
    (void (^)(NSDictionary *state, NSError *error))completion
{
    (void)options;
    x1e_bridge_reply_unavailable(
        @"getDCRTStateWithCompletionBlock:withCompletion:", completion);
}

- (void)copyDCRTWithCompletionBlock:(NSDictionary *)options
                     withCompletion:
    (void (^)(NSDictionary *state, NSError *error))completion
{
    (void)options;
    x1e_bridge_reply_unavailable(
        @"copyDCRTWithCompletionBlock:withCompletion:", completion);
}

- (void)issueUCRT:(NSDictionary *)options
    withCompletionBlock:
    (void (^)(NSDictionary *state, NSError *error))completion
{
    (void)options;
    x1e_bridge_reply_unavailable(@"issueUCRT:withCompletionBlock:", completion);
}

- (void)issueDCRT:(NSDictionary *)options
    withCompletionBlock:
    (void (^)(NSDictionary *state, NSError *error))completion
{
    (void)options;
    x1e_bridge_reply_unavailable(@"issueDCRT:withCompletionBlock:", completion);
}

@end


int
x1e_mobileactivation_bridge(void)
{
    @autoreleasepool {
        gBridge = [[X1EMobileActivationBridge alloc] init];
        gListener = [[NSXPCListener alloc] initWithMachServiceName:@"com.apple.mobileactivationd"];
        gListener.delegate = gBridge;
        [gListener resume];
        x1e_bridge_log(@"listener ready");

        // Keep both objects strongly reachable for the lifetime of the job.
        dispatch_main();
    }
    return 0;
}
