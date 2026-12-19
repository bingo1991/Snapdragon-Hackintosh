// SPDX-License-Identifier: BSD-2-Clause-Patent
// Portions derived from UniXNU/GopFramebuffer NativeTimedPresent.h (PR #14, 2026-12-04, BSD-2-Clause-Patent).
// Clean-room host-testable display pacing helpers for X1EGopDisplay:
//   - PeriodEstimator: 64-frame telescoping span estimator to filter IRQ jitter.
//   - decideTimedPresent(): requested-presentation timing gate with macOS 27.x 2-frame latch-up escape.
#pragma once
#include <stdint.h>

namespace x1e_display_pacing {

struct Clock {
    uint64_t nowAbsolute = 0;
    uint64_t nowContinuous = 0;
    uint64_t lastFrameEnd = 0;
    uint64_t period = 0;
    uint64_t horizon = 0;
    uint64_t accepted = 0;
    bool phasedOrdinary = false;
    bool periodCalibrated = true;
};

enum class Decision : uint8_t {
    Due = 0,
    Early,
    NeedsPhase,
    Ordinary,
    OrdinaryUnphased,
};

inline bool isDue(Decision d) {
    return d == Decision::Due || d == Decision::Ordinary || d == Decision::OrdinaryUnphased;
}

constexpr uint64_t kMaxPhaseAgePeriods = 120;
constexpr uint64_t kUncalibratedMaxPhaseAgePeriods = 16;
constexpr unsigned kPeriodSpanFrames = 64;

struct PeriodEstimator {
    uint64_t spanStart = 0;
    uint32_t spanCount = 0;
    uint64_t measured = 0;

    void reset() {
        spanStart = 0;
        spanCount = 0;
        measured = 0;
    }

    bool observe(uint64_t now, uint64_t last, uint64_t nominal) {
        if (!last || now <= last || !nominal) {
            spanStart = now;
            spanCount = 0;
            return false;
        }
        const uint64_t delta = now - last;
        if (delta < nominal - nominal / 8 || delta > nominal + nominal / 8) {
            spanStart = now;
            spanCount = 0;
            return false;
        }
        if (spanCount == 0) {
            spanStart = last;
            spanCount = 1;
            return false;
        }
        if (++spanCount < kPeriodSpanFrames)
            return false;
        const uint64_t spanAvg = (now - spanStart + spanCount / 2) / spanCount;
        measured = measured ? (measured * 3 + spanAvg + 2) / 4 : spanAvg;
        spanStart = now;
        spanCount = 0;
        return true;
    }
};

inline Decision decideTimedPresent(uint64_t requestedContinuous, const Clock &c) {
    if (!requestedContinuous || !c.period || c.nowContinuous < c.nowAbsolute)
        return Decision::Due;
    const uint64_t asleep = c.nowContinuous - c.nowAbsolute;
    if (requestedContinuous <= asleep)
        return Decision::Due;
    const uint64_t requested = requestedContinuous - asleep;
    if (requested <= c.nowAbsolute || requested - c.nowAbsolute <= c.period / 2 ||
        (c.horizon && requested - c.nowAbsolute > c.horizon))
        return Decision::Due;

    const uint64_t lastFrameEnd = c.lastFrameEnd > c.nowAbsolute ? c.nowAbsolute : c.lastFrameEnd;
    const uint64_t span = c.period + (c.phasedOrdinary ? c.period / 2 : c.period / 16);
    const bool ordinary = c.accepted && (requested <= c.accepted || (requested - c.accepted) <= span);
    const uint64_t maxAge = c.periodCalibrated ? kMaxPhaseAgePeriods : kUncalibratedMaxPhaseAgePeriods;
    const uint64_t elapsed = lastFrameEnd ? (c.nowAbsolute - lastFrameEnd) : 0;
    const uint64_t agePeriods = elapsed / c.period;
    if (!lastFrameEnd || agePeriods >= maxAge)
        return ordinary ? Decision::OrdinaryUnphased : Decision::NeedsPhase;

    uint64_t nextFrameEnd = lastFrameEnd + c.period;
    if (agePeriods > 0) {
        const uint64_t nearest = lastFrameEnd + ((elapsed + c.period / 2) / c.period) * c.period;
        const uint64_t dist = nearest > c.nowAbsolute ? (nearest - c.nowAbsolute) : (c.nowAbsolute - nearest);
        const uint64_t uncertainty = agePeriods * (c.periodCalibrated ? (c.period / 4096) : (c.period / 512));
        if (dist <= uncertainty)
            return ordinary ? Decision::OrdinaryUnphased : Decision::NeedsPhase;
        nextFrameEnd = nearest > c.nowAbsolute ? nearest : (nearest + c.period);
    }

    if (requested <= nextFrameEnd || requested - nextFrameEnd <= c.period / 2)
        return Decision::Due;

    // Break macOS 27.x IOMFBDisplay 2-frame latch-up (UniXNU/GopFramebuffer PR #14):
    // when free_pages == 1, finish_update stamps nextFrameEnd + 0.875*P.
    // Releasing that window avoids trapping high-refresh animations at half-rate.
    if (!c.phasedOrdinary && agePeriods <= 2 &&
        requested > nextFrameEnd + (c.period * 3) / 4 &&
        requested < nextFrameEnd + c.period - c.period / 16)
        return Decision::Due;

    return (ordinary && c.phasedOrdinary) ? Decision::Ordinary : Decision::Early;
}

struct RingCopySpans {
    uint32_t firstIndex;
    uint32_t firstCount;
    uint32_t secondCount;
};

inline RingCopySpans computeRingCopySpans(uint32_t totalSeq, uint32_t capacity) {
    if (totalSeq == 0 || capacity == 0)
        return {0u, 0u, 0u};
    const uint32_t count = totalSeq < capacity ? totalSeq : capacity;
    const uint32_t first = (totalSeq - count) % capacity;
    const uint32_t tail = capacity - first;
    if (count <= tail)
        return {first, count, 0u};
    return {first, tail, count - tail};
}

inline bool shouldAutoPublishTrace(uint64_t ticks, uint32_t refreshHz, int periodSec) {
    if (periodSec <= 0 || refreshHz == 0 || ticks == 0)
        return false;
    return (ticks % (static_cast<uint64_t>(periodSec) * refreshHz)) == 0;
}

inline bool shouldPublishDiagTick(uint64_t ticks, uint32_t refreshHz, uint32_t diagPeriodSec) {
    if (refreshHz == 0 || ticks == 0)
        return false;
    if (ticks == refreshHz)
        return true;
    const uint32_t sec = diagPeriodSec ? diagPeriodSec : 1u;
    return (ticks % (static_cast<uint64_t>(sec) * refreshHz)) == 0;
}

inline uint32_t clampedVblPeriodNs(uint64_t measuredNs, uint32_t nominalHz) {
    const uint32_t hz = (nominalHz >= 30u && nominalHz <= 240u) ? nominalHz : 60u;
    const uint32_t nomNs = (1000000000u + hz / 2u) / hz;
    if (measuredNs == 0ULL)
        return nomNs;
    const uint64_t tol = static_cast<uint64_t>(nomNs) / 50u; // +/- 2%
    if (measuredNs + tol < nomNs || measuredNs > static_cast<uint64_t>(nomNs) + tol)
        return nomNs;
    return static_cast<uint32_t>(measuredNs);
}

inline uint64_t absToContinuous(uint64_t absTs, uint64_t nowAbs, uint64_t nowCont) {
    if (!absTs)
        return 0ULL;
    if (nowCont <= nowAbs)
        return absTs;
    const uint64_t asleep = nowCont - nowAbs;
    return (absTs > UINT64_MAX - asleep) ? UINT64_MAX : (absTs + asleep);
}

}  // namespace x1e_display_pacing
