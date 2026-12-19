// Diagnostic client for AppleSmartBattery::setProperties on the X1E target.
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <0|50..99>\n", argv[0]);
        return 2;
    }
    char *end = NULL;
    errno = 0;
    unsigned long parsed = strtoul(argv[1], &end, 10);
    if (errno || !end || *end || parsed > UINT32_MAX) {
        fprintf(stderr, "invalid limit: %s\n", argv[1]);
        return 2;
    }
    uint32_t value = (uint32_t)parsed;
    CFMutableDictionaryRef properties = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFNumberRef number = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &value);
    if (!properties || !number) {
        if (number) CFRelease(number);
        if (properties) CFRelease(properties);
        return 1;
    }
    CFDictionarySetValue(properties, CFSTR("ShipChargeLimitData"), number);
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleSmartBattery"));
    if (!service) {
        fprintf(stderr, "AppleSmartBattery not found\n");
        CFRelease(number);
        CFRelease(properties);
        return 1;
    }
    kern_return_t result = IORegistryEntrySetCFProperties(service, properties);
    printf("ShipChargeLimitData=%u result=0x%08x\n", value, result);
    IOObjectRelease(service);
    CFRelease(number);
    CFRelease(properties);
    return result == KERN_SUCCESS ? 0 : 1;
}
