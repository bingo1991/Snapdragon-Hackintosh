// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// WifiDriverAvailability: state for Apple80211 DRIVER_AVAILABLE (BSD event 55).
// Keep the pure bookkeeping here so the host test can cover the early-boot
// ordering without kernel dependencies.
#pragma once
#include <stdint.h>

namespace x1e_wifi_avail {

enum { kNone = -1, kUnavailable = 0, kAvailable = 1 };

struct State {
    int airportdPid = 0;
    int posted = kNone;      // last availability posted to airportd
    bool radioUsable = false;
};

inline bool usable(const State &s, bool power)
{
    return power && s.radioUsable;
}

inline int availability(const State &s, bool power)
{
    return usable(s, power) ? kAvailable : kUnavailable;
}

// Record the airportd process that just queried the interface. Returns true
// only when a new airportd PID takes ownership (its device node starts with
// driver availability unset and needs a forced replay).
inline bool adopt(State &s, int pid)
{
    if (pid <= 0 || s.airportdPid == pid)
        return false;
    s.airportdPid = pid;
    return true;
}

// Decide whether to post event 55 and update the last-posted value. Before
// airportd has adopted the interface there is nobody to receive the event, so
// nothing is posted and `posted` is left unchanged for the later forced replay.
inline bool shouldPost(State &s, bool power, bool force)
{
    if (s.airportdPid == 0)
        return false;
    const int want = availability(s, power);
    if (!force && s.posted == want)
        return false;
    s.posted = want;
    return true;
}

} // namespace x1e_wifi_avail
