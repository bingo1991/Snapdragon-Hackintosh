#pragma once
#include <stdint.h>

struct X1EClickpad {
    uint32_t pressed = 0;
    uint32_t forwarded = 0;
    bool separate = false;

    template <typename Dispatch>
    uint32_t frame(uint32_t physical, uint32_t fingers, bool enabled, Dispatch dispatch)
    {
        if (!pressed && physical)
            separate = enabled;
        if (!separate) {
            pressed = physical;
            return physical;
        }
        if (physical != pressed) {
            forwarded = physical == 1 && fingers >= 2 ? 2 : physical;
            dispatch(forwarded);
            pressed = physical;
        }
        if (!physical)
            separate = false;
        return 0;
    }

    template <typename Dispatch>
    void reset(Dispatch dispatch)
    {
        if (forwarded)
            dispatch(0);
        *this = {};
    }
};
