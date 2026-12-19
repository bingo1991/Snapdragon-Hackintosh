#pragma once
#include <stdint.h>

struct X1ETrackpadSchedule {
    uint64_t nextCheckUs = 0;
    uint64_t nextKickUs = 0;
    uint32_t kicks = 0;

    bool observe(uint64_t nowUs, bool driver, bool device, bool consumer, bool busy)
    {
        nextCheckUs = nowUs + (consumer ? 1000000u : 250000u);
        if (!driver || device || busy || kicks >= 10u || nowUs < nextKickUs)
            return false;
        nextKickUs = nowUs + 1000000u;
        kicks++;
        return true;
    }
};

#if X1E_TRACKPAD_TEST
#include "hid-ptp.h"

struct X1ETrackpadSwipe {
    static constexpr uint32_t kLift = 33;
    static constexpr uint32_t kBytes = 20;
    uint64_t startedUs = 0;
    uint64_t nextFrameUs = 0;
    uint32_t index = 0;
    uint32_t failures = 0;

    static bool compatible(const struct hid_ptp_layout &layout)
    {
        return layout.report_bytes == kBytes && layout.fingers == 3 && layout.contact_count.size >= 3 &&
               layout.finger[0].id.size >= 2 && layout.finger[1].id.size >= 2 && layout.finger[2].id.size >= 2 &&
               layout.x_max > layout.x_min && layout.y_max > layout.y_min;
    }

    template <typename Deliver>
    void issue(const struct hid_ptp_layout &layout, uint64_t nowUs, Deliver deliver)
    {
        const uint32_t distance = index < 3 ? 0 : index > 31 ? 28 : index - 3;
        const int64_t width = int64_t(layout.x_max) - layout.x_min;
        const int64_t height = int64_t(layout.y_max) - layout.y_min;
        for (uint32_t base = 0; base < 4; base += layout.fingers) {
            uint8_t packet[kBytes] = {};
            packet[0] = layout.report_id;
            auto put = [&](const struct hid_ptp_field &field, uint32_t value) {
                hid_ptp_put(packet + 1, kBytes - 1, &field, value);
            };
            put(layout.contact_count, base ? 0 : 4);
            put(layout.scan_time, uint32_t((nowUs - startedUs) / 100u));
            for (uint32_t slot = 0; slot < layout.fingers && base + slot < 4; ++slot) {
                const struct hid_ptp_finger &fields = layout.finger[slot];
                const uint32_t finger = slot + base;
                put(fields.id, finger);
                put(fields.tip, index != kLift);
                put(fields.confidence, 1);
                put(fields.x, layout.x_min + width * (35 + finger * 10) / 100);
                put(fields.y, layout.y_min + height * (72 * 28 - 47 * distance) / 2800);
            }
            deliver(packet, kBytes);
        }
        ++index;
        nextFrameUs = nowUs + 7000u;
    }
};
#endif
