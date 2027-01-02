/* SPDX-License-Identifier: MIT */
/*
 * Read-only fan tachometer polling for the ASUS Vivobook S 15 S5507.
 *
 * The keyboard/touchpad I2C-HID device and the EC share QUP0 SE5 at
 * 0x00B94000. This file is part of SnapI2CHID.cpp and runs on the existing
 * IOWorkLoop with the same GENI bus lock as i2c_hid_step(). It issues at most
 * one read-only query per second and disables itself after a controller,
 * timeout or wedged-bus error so the keyboard remains the primary owner.
 */
#include "../asus-ec-fan.h"

namespace {

struct X1EAsusEcState {
    uint32_t seq;
    uint32_t enabled;
    uint32_t disabled;
    uint32_t valid_mask;
    uint32_t rpm[ASUS_EC_FAN_COUNT];
    uint64_t polls;
    uint64_t ok;
    uint64_t failures[ASUS_EC_FAN_COUNT];
    uint32_t misses[ASUS_EC_FAN_COUNT];
    int32_t last_result[ASUS_EC_FAN_COUNT];
    uint64_t last_poll_us;
    uint64_t last_ok_us;
};

static X1EAsusEcState gAsusEcState;
static bool gAsusEcSysctlRegistered;

static const char *asusEcResultName(int result)
{
    if (result > 0)
        return geni_i2c_result_name(result);
    return asus_ec_fan_result_name(result);
}

static void asusEcBeginUpdate()
{
    __atomic_store_n(&gAsusEcState.seq,
                     __atomic_load_n(&gAsusEcState.seq, __ATOMIC_RELAXED) + 1u,
                     __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

static void asusEcEndUpdate()
{
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    __atomic_store_n(&gAsusEcState.seq,
                     __atomic_load_n(&gAsusEcState.seq, __ATOMIC_RELAXED) + 1u,
                     __ATOMIC_RELEASE);
}

static int x1eFanRpmSysctl(struct sysctl_oid *oidp, void *arg1, int, struct sysctl_req *req)
{
    if (req->newptr)
        return EPERM;
    const uint32_t index = (uint32_t)(uintptr_t)arg1;
    int value = -1;
    if (index < ASUS_EC_FAN_COUNT &&
        (__atomic_load_n(&gAsusEcState.valid_mask, __ATOMIC_ACQUIRE) & (1u << index)))
        value = (int)__atomic_load_n(&gAsusEcState.rpm[index], __ATOMIC_RELAXED);
    return sysctl_handle_int(oidp, &value, 0, req);
}

static int x1eEcFansSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
    if (req->newptr)
        return EPERM;
    X1EAsusEcState copy{};
    uint32_t before;
    do {
        before = __atomic_load_n(&gAsusEcState.seq, __ATOMIC_ACQUIRE);
        if (before & 1u) {
            IODelay(1);
            continue;
        }
        copy.enabled = __atomic_load_n(&gAsusEcState.enabled, __ATOMIC_RELAXED);
        copy.disabled = __atomic_load_n(&gAsusEcState.disabled, __ATOMIC_RELAXED);
        copy.valid_mask = __atomic_load_n(&gAsusEcState.valid_mask, __ATOMIC_RELAXED);
        copy.polls = __atomic_load_n(&gAsusEcState.polls, __ATOMIC_RELAXED);
        copy.ok = __atomic_load_n(&gAsusEcState.ok, __ATOMIC_RELAXED);
        copy.last_poll_us = __atomic_load_n(&gAsusEcState.last_poll_us, __ATOMIC_RELAXED);
        copy.last_ok_us = __atomic_load_n(&gAsusEcState.last_ok_us, __ATOMIC_RELAXED);
        for (uint32_t i = 0; i < ASUS_EC_FAN_COUNT; i++) {
            copy.rpm[i] = __atomic_load_n(&gAsusEcState.rpm[i], __ATOMIC_RELAXED);
            copy.failures[i] = __atomic_load_n(&gAsusEcState.failures[i], __ATOMIC_RELAXED);
            copy.misses[i] = __atomic_load_n(&gAsusEcState.misses[i], __ATOMIC_RELAXED);
            copy.last_result[i] = __atomic_load_n(&gAsusEcState.last_result[i], __ATOMIC_RELAXED);
        }
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
    } while (before != __atomic_load_n(&gAsusEcState.seq, __ATOMIC_ACQUIRE));

    uint64_t abs;
    clock_get_uptime(&abs);
    const uint64_t nowUs = uptimeUs(abs);
    const uint64_t ageMs = copy.last_poll_us && nowUs >= copy.last_poll_us
                         ? (nowUs - copy.last_poll_us) / 1000u : UINT64_MAX;
    const uint64_t ageOkMs = copy.last_ok_us && nowUs >= copy.last_ok_us
                           ? (nowUs - copy.last_ok_us) / 1000u : UINT64_MAX;
    const char *last1 = copy.polls ? asusEcResultName(copy.last_result[0]) : "pending";
    const char *last2 = copy.polls ? asusEcResultName(copy.last_result[1]) : "pending";
    char buf[512];
    const int n = snprintf(
        buf, sizeof(buf),
        "enabled=%u disabled=%u valid=%#x polls=%llu ok=%llu "
        "fan1=%u fail1=%llu miss1=%u last1=%s "
        "fan2=%u fail2=%llu miss2=%u last2=%s age_ms=%llu age_ok_ms=%llu",
        copy.enabled, copy.disabled, copy.valid_mask,
        (unsigned long long)copy.polls, (unsigned long long)copy.ok,
        copy.rpm[0], (unsigned long long)copy.failures[0], copy.misses[0], last1,
        copy.rpm[1], (unsigned long long)copy.failures[1], copy.misses[1], last2,
        (unsigned long long)ageMs, (unsigned long long)ageOkMs);
    return SYSCTL_OUT(req, buf, (size_t)n + 1u);
}

SYSCTL_OID_MANUAL(_debug, OID_AUTO, x1e_ec_fans,
                  CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_ANYBODY | CTLFLAG_LOCKED,
                  nullptr, 0, x1eEcFansSysctl, "A",
                  "ASUS Vivobook S 15 EC fan tachometers and read-only query telemetry");

SYSCTL_OID_MANUAL(_debug, OID_AUTO, x1e_fan1_rpm,
                  CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_ANYBODY | CTLFLAG_LOCKED,
                  nullptr, 0, x1eFanRpmSysctl, "I",
                  "ASUS EC fan 1 speed in RPM (-1 until valid)");

SYSCTL_OID_MANUAL(_debug, OID_AUTO, x1e_fan2_rpm,
                  CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_ANYBODY | CTLFLAG_LOCKED,
                  reinterpret_cast<void *>(1), 0, x1eFanRpmSysctl, "I",
                  "ASUS EC fan 2 speed in RPM (-1 until valid)");

} // namespace

static void asusEcConfigure(bool enabled)
{
    asusEcBeginUpdate();
    __atomic_store_n(&gAsusEcState.enabled, enabled ? 1u : 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&gAsusEcState.disabled, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&gAsusEcState.valid_mask, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&gAsusEcState.misses[0], 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&gAsusEcState.misses[1], 0u, __ATOMIC_RELAXED);
    asusEcEndUpdate();
}

static void x1eAsusEcRegisterSysctls()
{
    if (gAsusEcSysctlRegistered)
        return;
    sysctl_register_oid(&sysctl__debug_x1e_ec_fans);
    sysctl_register_oid(&sysctl__debug_x1e_fan1_rpm);
    sysctl_register_oid(&sysctl__debug_x1e_fan2_rpm);
    gAsusEcSysctlRegistered = true;
}

static void x1eAsusEcUnregisterSysctls()
{
    if (!gAsusEcSysctlRegistered)
        return;
    sysctl_unregister_oid(&sysctl__debug_x1e_fan2_rpm);
    sysctl_unregister_oid(&sysctl__debug_x1e_fan1_rpm);
    sysctl_unregister_oid(&sysctl__debug_x1e_ec_fans);
    gAsusEcSysctlRegistered = false;
}

int SnapI2CHIDBus::asusEcTransfer(void *ctx,
                                  const uint8_t *writeBuf, uint32_t writeLen,
                                  uint8_t *readBuf, uint32_t readLen)
{
    SnapI2CHIDBus *self = static_cast<SnapI2CHIDBus *>(ctx);
    const int result = geni_i2c_write(&self->fBus, ASUS_EC_FAN_ADDRESS,
                                      writeBuf, writeLen, 1);
    if (result != 0)
        return result;
    return geni_i2c_read(&self->fBus, ASUS_EC_FAN_ADDRESS, readBuf, readLen);
}

void SnapI2CHIDBus::pollAsusEcFans(uint64_t nowUs)
{
    if (!fEcPollEnabled || fEcDisabled ||
        !fDev || fDev->state != I2C_HID_S_RUNNING)
        return;
    if (!fEcNextPollUs) {
        fEcNextPollUs = nowUs + 1000000u;
        return;
    }
    if (nowUs < fEcNextPollUs)
        return;
    fEcNextPollUs = nowUs + 1000000u;
    if (fBus.wedged) {
        fEcDisabled = true;
        __atomic_store_n(&gAsusEcState.disabled, 1u, __ATOMIC_RELEASE);
        setProperty("X1EAsusECState", "failed-bus-wedged");
        IOLog(LOG_PREFIX "ASUS EC fan polling disabled: GENI bus is wedged\n");
        return;
    }

    const struct asus_ec_fan_io io = {this, asusEcTransfer};
    bool fatal = false;
    bool badReply = false;
    bool changed = false;
    bool validChanged = false;
    int results[ASUS_EC_FAN_COUNT] = {0, 0};
    uint16_t rpm[ASUS_EC_FAN_COUNT] = {0, 0};
    const uint32_t previous[ASUS_EC_FAN_COUNT] = {
        __atomic_load_n(&gAsusEcState.rpm[0], __ATOMIC_RELAXED),
        __atomic_load_n(&gAsusEcState.rpm[1], __ATOMIC_RELAXED),
    };
    const uint32_t previousValid =
        __atomic_load_n(&gAsusEcState.valid_mask, __ATOMIC_RELAXED);

    asusEcBeginUpdate();
    const uint64_t polls = __atomic_load_n(&gAsusEcState.polls, __ATOMIC_RELAXED) + 1u;
    __atomic_store_n(&gAsusEcState.polls, polls, __ATOMIC_RELAXED);
    for (uint32_t i = 0; i < ASUS_EC_FAN_COUNT; i++) {
        results[i] = asus_ec_fan_read(&io, (uint8_t)(i + 1u), &rpm[i]);
        __atomic_store_n(&gAsusEcState.last_result[i], results[i], __ATOMIC_RELAXED);
        if (results[i] == 0) {
            __atomic_store_n(&gAsusEcState.rpm[i], rpm[i], __ATOMIC_RELAXED);
            __atomic_store_n(&gAsusEcState.ok,
                             __atomic_load_n(&gAsusEcState.ok, __ATOMIC_RELAXED) + 1u,
                             __ATOMIC_RELAXED);
            if (rpm[i] != previous[i])
                changed = true;
        } else {
            __atomic_store_n(&gAsusEcState.failures[i],
                             __atomic_load_n(&gAsusEcState.failures[i], __ATOMIC_RELAXED) + 1u,
                             __ATOMIC_RELAXED);
            if (results[i] == ASUS_EC_FAN_EPROTO)
                badReply = true;
            else if (results[i] != GENI_I2C_NACK)
                fatal = true;
        }
    }
    uint32_t misses[ASUS_EC_FAN_COUNT] = {
        __atomic_load_n(&gAsusEcState.misses[0], __ATOMIC_RELAXED),
        __atomic_load_n(&gAsusEcState.misses[1], __ATOMIC_RELAXED),
    };
    const uint32_t valid = asus_ec_fan_merge_reads(previousValid, results, misses);
    uint32_t freshValid = 0;
    if (results[0] == 0)
        freshValid |= 1u;
    if (results[1] == 0)
        freshValid |= 2u;
    __atomic_store_n(&gAsusEcState.misses[0], misses[0], __ATOMIC_RELAXED);
    __atomic_store_n(&gAsusEcState.misses[1], misses[1], __ATOMIC_RELAXED);
    __atomic_store_n(&gAsusEcState.valid_mask, valid, __ATOMIC_RELAXED);
    __atomic_store_n(&gAsusEcState.last_poll_us, nowUs, __ATOMIC_RELAXED);
    if (freshValid) {
        __atomic_store_n(&gAsusEcState.last_ok_us, nowUs, __ATOMIC_RELAXED);
    }
    validChanged = valid != previousValid;
    changed = changed || validChanged;
    asusEcEndUpdate();

    if (badReply)
        fEcBadReplies++;
    if (fEcBadReplies >= 3u)
        fatal = true;
    if (fatal) {
        fEcDisabled = true;
        asusEcBeginUpdate();
        __atomic_store_n(&gAsusEcState.disabled, 1u, __ATOMIC_RELAXED);
        asusEcEndUpdate();
        setProperty("X1EAsusECState", "failed");
        IOLog(LOG_PREFIX "ASUS EC fan polling disabled after error: fan1=%s fan2=%s\n",
              asusEcResultName(results[0]), asusEcResultName(results[1]));
        return;
    }

    if (valid != fEcPublishedValid) {
        fEcPublishedValid = valid;
        setProperty("X1EAsusECState", valid ? "ready" : "waiting");
    }
    for (uint32_t i = 0; i < ASUS_EC_FAN_COUNT; i++) {
        if ((freshValid & (1u << i)) && rpm[i] != previous[i])
            setProperty(i ? "X1EAsusFan2RPM" : "X1EAsusFan1RPM", (uint32_t)rpm[i], 32);
    }
    if (changed || polls == 1u) {
        const uint32_t shown[ASUS_EC_FAN_COUNT] = {
            (valid & 1u) ? rpm[0] : previous[0],
            (valid & 2u) ? rpm[1] : previous[1],
        };
        IOLog(LOG_PREFIX "ASUS EC fan1=%u RPM fan2=%u RPM valid=%#x result=%s/%s\n",
              shown[0], shown[1], valid,
              asusEcResultName(results[0]), asusEcResultName(results[1]));
    }
}
