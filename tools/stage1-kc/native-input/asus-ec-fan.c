/* SPDX-License-Identifier: MIT */
#include "asus-ec-fan.h"

#include <string.h>

int asus_ec_fan_read(const struct asus_ec_fan_io *io, uint8_t fan_id, uint16_t *rpm)
{
    uint8_t request[ASUS_EC_FAN_SELECTOR_LEN] = {
        ASUS_EC_FAN_QUERY,
        fan_id,
    };
    uint8_t reply[ASUS_EC_FAN_REPLY_LEN] = {0};
    int result;

    if (!io || !io->transfer || !rpm ||
        fan_id < 1u || fan_id > ASUS_EC_FAN_COUNT)
        return ASUS_EC_FAN_EINVAL;

    result = io->transfer(io->ctx, request, sizeof(request), reply, sizeof(reply));
    if (result != 0)
        return result;
    if (reply[0] != ASUS_EC_FAN_COUNT)
        return ASUS_EC_FAN_EPROTO;

    *rpm = (uint16_t)reply[1] | ((uint16_t)reply[2] << 8);
    return 0;
}

const char *asus_ec_fan_result_name(int result)
{
    switch (result) {
    case 0: return "ok";
    case ASUS_EC_FAN_EINVAL: return "bad-argument";
    case ASUS_EC_FAN_EPROTO: return "bad-reply";
    case ASUS_EC_FAN_EIO: return "io";
    default: return "transfer";
    }
}

uint32_t asus_ec_fan_merge_reads(uint32_t previous_valid,
                                 const int results[ASUS_EC_FAN_COUNT],
                                 uint32_t misses[ASUS_EC_FAN_COUNT])
{
    uint32_t valid = 0;

    for (uint32_t i = 0; i < ASUS_EC_FAN_COUNT; i++) {
        const uint32_t bit = 1u << i;
        if (results[i] == 0) {
            valid |= bit;
            misses[i] = 0;
            continue;
        }

        if (misses[i] < UINT32_MAX)
            misses[i]++;
        if (misses[i] < ASUS_EC_FAN_STALE_POLLS)
            valid |= previous_valid & bit;
    }

    return valid;
}
