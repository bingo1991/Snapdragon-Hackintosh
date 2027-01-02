/* SPDX-License-Identifier: MIT */
#include "asus-ec-fan.h"

#include <assert.h>
#include <stdint.h>
#include <string.h>

struct mock_ec {
    uint8_t reply[3];
    int transfer_rc;
    unsigned calls;
    uint8_t request[2];
};

static int mock_transfer(void *ctx,
                         const uint8_t *write_buf, uint32_t write_len,
                         uint8_t *read_buf, uint32_t read_len)
{
    struct mock_ec *mock = ctx;

    assert(write_len == ASUS_EC_FAN_SELECTOR_LEN);
    assert(read_len == ASUS_EC_FAN_REPLY_LEN);
    memcpy(mock->request, write_buf, write_len);
    mock->calls++;
    if (mock->transfer_rc)
        return mock->transfer_rc;
    memcpy(read_buf, mock->reply, read_len);
    return 0;
}

int main(void)
{
    struct mock_ec mock = {
        .reply = {2u, 0xd8u, 0x09u}, /* 2520 RPM */
        .transfer_rc = 0,
    };
    const struct asus_ec_fan_io io = {&mock, mock_transfer};
    uint16_t rpm = 0;

    assert(asus_ec_fan_read(&io, 1u, &rpm) == 0);
    assert(rpm == 2520u);
    assert(mock.calls == 1u);
    assert(mock.request[0] == ASUS_EC_FAN_QUERY && mock.request[1] == 1u);

    mock.reply[1] = 0xacu;
    mock.reply[2] = 0x08u; /* 2220 RPM */
    assert(asus_ec_fan_read(&io, 2u, &rpm) == 0);
    assert(rpm == 2220u);
    assert(mock.request[1] == 2u);

    mock.reply[0] = 3u;
    assert(asus_ec_fan_read(&io, 1u, &rpm) == ASUS_EC_FAN_EPROTO);
    assert(strcmp(asus_ec_fan_result_name(ASUS_EC_FAN_EPROTO), "bad-reply") == 0);

    mock.transfer_rc = 1; /* GENI_I2C_NACK */
    assert(asus_ec_fan_read(&io, 1u, &rpm) == 1);
    mock.transfer_rc = 0;

    unsigned calls = mock.calls;
    assert(asus_ec_fan_read(&io, 0u, &rpm) == ASUS_EC_FAN_EINVAL);
    assert(asus_ec_fan_read(&io, 3u, &rpm) == ASUS_EC_FAN_EINVAL);
    assert(asus_ec_fan_read(&io, 1u, NULL) == ASUS_EC_FAN_EINVAL);
    assert(mock.calls == calls);

    mock.reply[0] = 2u;
    mock.reply[1] = 0xffu;
    mock.reply[2] = 0xffu;
    assert(asus_ec_fan_read(&io, 2u, &rpm) == 0);
    assert(rpm == 0xffffu);

    uint32_t valid = 0x3u;
    uint32_t misses[ASUS_EC_FAN_COUNT] = {0, 0};
    int results[ASUS_EC_FAN_COUNT] = {0, 0};

    assert(asus_ec_fan_merge_reads(valid, results, misses) == 0x3u);
    assert(misses[0] == 0u && misses[1] == 0u);

    results[0] = 1; /* GENI_I2C_NACK */
    assert(asus_ec_fan_merge_reads(valid, results, misses) == 0x3u);
    assert(misses[0] == 1u && misses[1] == 0u);

    assert(asus_ec_fan_merge_reads(valid, results, misses) == 0x3u);
    assert(misses[0] == 2u);
    assert(asus_ec_fan_merge_reads(valid, results, misses) == 0x2u);
    assert(misses[0] == ASUS_EC_FAN_STALE_POLLS);

    results[0] = 0;
    assert(asus_ec_fan_merge_reads(valid, results, misses) == 0x3u);
    assert(misses[0] == 0u);

    return 0;
}
