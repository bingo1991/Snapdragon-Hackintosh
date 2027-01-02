/* SPDX-License-Identifier: MIT */
/*
 * Read-only ASUS Vivobook S 15 S5507 fan tachometer protocol.
 *
 * The EC is at I2C address 0x76 on the same GENI bus as the I2C-HID
 * keyboard/touchpad. A query is one combined write/read transaction:
 *   write {0x22, fan_id}, repeated START, read {byte_count=2, rpm_lo, rpm_hi}
 *
 * The transfer callback owns the GENI bus and must serialize with the
 * keyboard/touchpad. This protocol helper never writes EC configuration,
 * fan mode, or cooling-curve state.
 */
#ifndef X1E_ASUS_EC_FAN_H
#define X1E_ASUS_EC_FAN_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ASUS_EC_FAN_ADDRESS       0x76u
#define ASUS_EC_FAN_QUERY         0x22u
#define ASUS_EC_FAN_COUNT         2u
#define ASUS_EC_FAN_SELECTOR_LEN  2u
#define ASUS_EC_FAN_REPLY_LEN     3u

/* Values below zero are protocol errors; non-zero values above zero are
 * passed through unchanged from the transfer callback (for example the
 * GENI_I2C_* result codes). */
#define ASUS_EC_FAN_EINVAL  (-22)
#define ASUS_EC_FAN_EPROTO  (-71)
#define ASUS_EC_FAN_EIO     (-5)

/* A transient EC NACK must not erase the last known-good tachometer value.
 * Keep it for two failed polls, then mark it stale on the third. */
#define ASUS_EC_FAN_STALE_POLLS 3u

struct asus_ec_fan_io {
    void *ctx;
    int (*transfer)(void *ctx,
                    const uint8_t *write_buf, uint32_t write_len,
                    uint8_t *read_buf, uint32_t read_len);
};

/* Query fan_id 1 or 2 and return the 16-bit little-endian RPM. */
int asus_ec_fan_read(const struct asus_ec_fan_io *io, uint8_t fan_id, uint16_t *rpm);
const char *asus_ec_fan_result_name(int result);
uint32_t asus_ec_fan_merge_reads(uint32_t previous_valid,
                                 const int results[ASUS_EC_FAN_COUNT],
                                 uint32_t misses[ASUS_EC_FAN_COUNT]);

#ifdef __cplusplus
}
#endif

#endif
