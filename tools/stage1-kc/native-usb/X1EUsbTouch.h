#ifndef X1E_USB_TOUCH_H
#define X1E_USB_TOUCH_H

#include "../native-input/touch-native.h"

namespace x1eusbTouch {

constexpr uint8_t kInputId = 0x54;
constexpr unsigned kCountOffset = x1etouch::kSlots * x1etouch::kGoodixFingerBytes;
constexpr unsigned kPayloadBytes = kCountOffset + 3;
constexpr unsigned kInputBytes = kPayloadBytes + 1;
constexpr x1etouch::Axes kAxes{32767, 32767, 5300, 3000};
constexpr auto kDescriptor = x1etouch::makeDescriptor(kAxes);
static_assert(kInputBytes == 64 && kDescriptor.length == 813, "USB touch HID report shape");

inline bool knownDescriptor(const uint8_t *bytes, unsigned length)
{
    if (!bytes || length != 841) return false;
    uint32_t hash = 2166136261u;
    for (unsigned index = 0; index < length; ++index)
        hash = (hash ^ bytes[index]) * 16777619u;
    return hash == 0xef343e72u;
}

inline bool route(x1etouch::Router &router, const uint8_t *bytes, unsigned length, uint32_t reportId,
                  x1etouch::Out &output)
{
    output = {};
    if (reportId != kInputId) return false;
    if (bytes && length == kInputBytes && bytes[0] == kInputId) {
        ++bytes;
        --length;
    }
    if (!bytes || length != kPayloadBytes || bytes[0] == kInputId || bytes[kCountOffset] > x1etouch::kSlots) {
        ++router.badFrames;
        x1etouch::cancelAll(router, output);
        return false;
    }
    return x1etouch::updateSlots(router, bytes, bytes[kCountOffset], kAxes, output);
}

}

#endif
