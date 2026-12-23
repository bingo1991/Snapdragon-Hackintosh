// Copied from UniXNU scripts/absent-service/absentd.c (Copyright (c) 2026, UniXNU contributors; BSD-2-Clause-Patent, see
// refs/UniXNU_UniXNU/LICENSE). Installed on the X1E target as /usr/local/libexec/x1e-absentd (kernel boot-arg k27-exec-stand-in).
// SPDX-License-Identifier: BSD-2-Clause-Patent
// The stand-in for a system daemon that cannot run on a board (the kernel's deny-exec list; macOS: mobileactivationd, which needs the
// Secure Enclave's device identity, and cryptexd, which needs grafted cryptex volumes). The kernel executes this program in the
// daemon's place, so it runs as that launchd job: it takes the job's Mach services and closes every connection made to them. A client
// then gets "connection invalid" at once, as it does from a daemon that is not there. Without a process behind the services launchd
// keeps each request queued for the next start of the job, and a client that waits for its reply never returns (macOS run41/run42:
// mdmclient in -[MobileActivationMacOS getUCRTDEPEnrollmentState:], so the login never finished).
// X1E change (2026-12-02): the job's plist is found by its Label, not only as LaunchDaemons/<label>.plist. dasd's job
// com.apple.dasd lives in com.apple.dasd-OSX.plist; LaunchAgents (user jobs) are searched too.
#include <CoreFoundation/CoreFoundation.h>
#include <dirent.h>
#include <dispatch/dispatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xpc/xpc.h>

extern int x1e_mobileactivation_bridge(void);

static void refuse(const char *name)
{
    xpc_connection_t listener = xpc_connection_create_mach_service(name, dispatch_get_main_queue(), XPC_CONNECTION_MACH_SERVICE_LISTENER);
    if (!listener) return;
    xpc_connection_set_event_handler(listener, ^(xpc_object_t peer) {
        if (xpc_get_type(peer) != XPC_TYPE_CONNECTION) return;
        xpc_connection_set_event_handler((xpc_connection_t)peer, ^(xpc_object_t event) { (void)event; });
        xpc_connection_activate((xpc_connection_t)peer);
        xpc_connection_cancel((xpc_connection_t)peer);
    });
    xpc_connection_activate(listener);
}

static void refuse_each(const void *key, const void *value, void *context)
{
    (void)value; (void)context;
    char name[256];
    if (CFGetTypeID(key) == CFStringGetTypeID() && CFStringGetCString(key, name, sizeof name, kCFStringEncodingUTF8)) refuse(name);
}

static void print_each(const void *key, const void *value, void *context)
{
    (void)value; (void)context;
    char name[256];
    if (CFGetTypeID(key) == CFStringGetTypeID() && CFStringGetCString(key, name, sizeof name, kCFStringEncodingUTF8)) printf("  %s\n", name);
}

static CFPropertyListRef load_plist(const char *path)
{
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
    CFReadStreamRef stream = url ? CFReadStreamCreateWithFile(NULL, url) : NULL;
    CFPropertyListRef plist = NULL;
    if (stream && CFReadStreamOpen(stream)) {
        plist = CFPropertyListCreateWithStream(NULL, stream, 0, kCFPropertyListImmutable, NULL, NULL);
        CFReadStreamClose(stream);
    }
    if (stream) CFRelease(stream);
    if (url) CFRelease(url);
    if (plist && CFGetTypeID(plist) != CFDictionaryGetTypeID()) {
        CFRelease(plist);
        plist = NULL;
    }
    return plist;
}

static bool has_label(CFPropertyListRef job, const char *label)
{
    CFTypeRef value = CFDictionaryGetValue(job, CFSTR("Label"));
    char name[256];
    return value && CFGetTypeID(value) == CFStringGetTypeID() &&
        CFStringGetCString(value, name, sizeof name, kCFStringEncodingUTF8) && strcmp(name, label) == 0;
}

// The job's description: <dir>/<label>.plist first, else the plist in <dir> whose Label is the job's (com.apple.dasd-OSX.plist).
static CFPropertyListRef job_for_label(const char *label)
{
    static const char *const dirs[] = {"/System/Library/LaunchDaemons", "/System/Library/LaunchAgents"};
    char path[1024];
    for (size_t i = 0; i < sizeof dirs / sizeof dirs[0]; i++) {
        if (snprintf(path, sizeof path, "%s/%s.plist", dirs[i], label) < (int)sizeof path) {
            CFPropertyListRef job = load_plist(path);
            if (job && has_label(job, label)) return job;
            if (job) CFRelease(job);
        }
    }
    for (size_t i = 0; i < sizeof dirs / sizeof dirs[0]; i++) {
        DIR *dir = opendir(dirs[i]);
        if (!dir) continue;
        struct dirent *entry;
        while ((entry = readdir(dir))) {
            size_t n = strlen(entry->d_name);
            if (n < 7 || strcmp(entry->d_name + n - 6, ".plist") != 0) continue;
            if (snprintf(path, sizeof path, "%s/%s", dirs[i], entry->d_name) >= (int)sizeof path) continue;
            CFPropertyListRef job = load_plist(path);
            if (job && has_label(job, label)) {
                closedir(dir);
                return job;
            }
            if (job) CFRelease(job);
        }
        closedir(dir);
    }
    return NULL;
}

int main(void)
{
    // launchd gives every job its label; the job's own description names its services.
    const char *label = getenv("XPC_SERVICE_NAME");
    if (!label || !*label) return 78;
    if (strcmp(label, "com.apple.mobileactivationd") == 0) {
        return x1e_mobileactivation_bridge();
    }
    CFPropertyListRef job = job_for_label(label);
    CFTypeRef services = job ? CFDictionaryGetValue(job, CFSTR("MachServices")) : NULL;
    if (services && CFGetTypeID(services) != CFDictionaryGetTypeID()) services = NULL;
    // X1E_ABSENTD_DRYRUN=1 (a check run by hand, as any user): print the services the job would refuse, take none of them.
    if (getenv("X1E_ABSENTD_DRYRUN")) {
        printf("%s: %s, %ld Mach services\n", label, job ? "job found" : "no job", services ? (long)CFDictionaryGetCount(services) : 0L);
        if (services) CFDictionaryApplyFunction(services, print_each, NULL);
        return job ? 0 : 1;
    }
    if (services) CFDictionaryApplyFunction(services, refuse_each, NULL);
    // Launch events (cryptexd is started by one) stay with launchd; this process keeps running, so they start nothing again.
    dispatch_main();
}
