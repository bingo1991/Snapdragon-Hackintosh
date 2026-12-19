#pragma once
#include <stdint.h>

namespace x1e_audio {

struct AudioProbes {
    uint64_t toneUntil = 0;
    uint64_t micUntil = 0;

    uint32_t demand(uint64_t now, uint32_t request, uint32_t hal)
    {
        if (request & 4u) {
            toneUntil = micUntil = 0;
            return 0;
        }
        if (request & 1u)
            toneUntil = now + 400;
        if (request & 2u)
            micUntil = now + 600;
        return hal | (now < toneUntil ? 1u : 0u) | (now < micUntil ? 2u : 0u);
    }
};

template <uint32_t Slots>
struct AudioPeriods {
    uint32_t tokens[Slots]{};
    uint32_t pending = 0;
    uint32_t count = 0;

    bool available(uint32_t token) const
    {
        return !(pending & (1u << (token % Slots)));
    }

    void submit(uint32_t token)
    {
        tokens[token % Slots] = token;
        pending |= 1u << (token % Slots);
        ++count;
    }

    bool finish(uint32_t token)
    {
        if (available(token) || tokens[token % Slots] != token)
            return false;
        pending &= ~(1u << (token % Slots));
        --count;
        return true;
    }
};

}
