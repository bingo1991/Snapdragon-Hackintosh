// SPDX-License-Identifier: MIT
// Host test for the DRIVER_AVAILABLE (event 55) ordering fix.
#include "WifiDriverAvailability.h"
#include <cstdio>
#include <cstdlib>

using x1e_wifi_avail::State;

static int failures;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

int main()
{
    // Boot timing A (the observed race): the radio worker becomes usable before
    // airportd opens en0. Nothing may be posted yet, and the first airportd
    // query must force an available event rather than being suppressed.
    {
        State s;
        s.radioUsable = true;
        CHECK(!x1e_wifi_avail::shouldPost(s, true, false));
        CHECK(s.posted == x1e_wifi_avail::kNone);
        CHECK(x1e_wifi_avail::adopt(s, 100));
        CHECK(x1e_wifi_avail::shouldPost(s, true, true));
        CHECK(s.posted == x1e_wifi_avail::kAvailable);
        CHECK(!x1e_wifi_avail::shouldPost(s, true, false)); // no duplicate for the same state
        CHECK(!x1e_wifi_avail::adopt(s, 100));
    }

    // Boot timing B: airportd arrives before the radio worker has finished.
    // Adoption reports unavailable; the later usable transition posts available.
    {
        State s;
        CHECK(x1e_wifi_avail::adopt(s, 101));
        CHECK(x1e_wifi_avail::shouldPost(s, true, true));
        CHECK(s.posted == x1e_wifi_avail::kUnavailable);
        s.radioUsable = true;
        CHECK(x1e_wifi_avail::shouldPost(s, true, false));
        CHECK(s.posted == x1e_wifi_avail::kAvailable);
    }

    // Power off/on transitions track DRIVER_AVAILABLE, including radio not ready.
    {
        State s;
        s.radioUsable = true;
        CHECK(x1e_wifi_avail::adopt(s, 102));
        CHECK(x1e_wifi_avail::shouldPost(s, true, true));
        CHECK(x1e_wifi_avail::shouldPost(s, false, false));
        CHECK(s.posted == x1e_wifi_avail::kUnavailable);
        CHECK(!x1e_wifi_avail::shouldPost(s, false, false));
        CHECK(x1e_wifi_avail::shouldPost(s, true, false));
        CHECK(s.posted == x1e_wifi_avail::kAvailable);
        s.radioUsable = false;
        CHECK(x1e_wifi_avail::shouldPost(s, false, false));
        CHECK(s.posted == x1e_wifi_avail::kUnavailable);
    }

    // A restarted airportd has a fresh device node: force replay even though
    // the radio availability value has not changed.
    {
        State s;
        s.radioUsable = true;
        CHECK(x1e_wifi_avail::adopt(s, 103));
        CHECK(x1e_wifi_avail::shouldPost(s, true, true));
        CHECK(x1e_wifi_avail::adopt(s, 104));
        CHECK(x1e_wifi_avail::shouldPost(s, true, true));
        CHECK(x1e_wifi_avail::availability(s, true) == x1e_wifi_avail::kAvailable);
        CHECK(!x1e_wifi_avail::shouldPost(s, true, false));
        CHECK(!x1e_wifi_avail::adopt(s, 0));
    }

    if (failures) {
        std::fprintf(stderr, "%d failure(s)\n", failures);
        return EXIT_FAILURE;
    }
    std::puts("PASS wifi driver availability state machine");
    return EXIT_SUCCESS;
}
