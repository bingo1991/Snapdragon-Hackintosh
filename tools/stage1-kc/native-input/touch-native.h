// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Copyright (c) 2026, the macOS-DroidVM contributors, UniXNU contributors, Leo Zhang (PianoTouch).
// Copyright (c) 2026, Snapdragon-X-Elite-Hackintosh contributors (the Goodix adaptation below).
//
// Redistribution and use in source and binary forms, with or without modification, are permitted provided that the
// conditions of the BSD-2-Clause-Patent licence are met (see UniXNU-xiaomipad8pro package/PianoTouch/LICENSE):
// redistributions of source code must retain the above copyright notice, this list of conditions and the disclaimer.
//
// Source: mccding/UniXNU-xiaomipad8pro (5ba8df8), package/PianoTouch/TouchScreenHid.h (the touch-screen descriptor and the
// slot report) and TouchNative.h (the slot router: a finger keeps one slot from its first frame to its lift, Contact
// Identifier = slot + 1, a lift is one report with tip and range cleared, empty slots are all zero). Adapted here for the
// Goodix 27C6:0123 HID-over-I2C touch screen of the Yoga Slim 7x, whose own descriptor has only Tip Switch, Contact
// Identifier and X / Y per finger (no In Range, no Touch Valid, no Untouch) and reports all ten finger collections in every
// frame, empty ones included. Nothing of the Goodix descriptor is reused: the reports are re-packed into this descriptor.
//
// Why (PianoTouch's notes, docs/drivers/touch.md section 18, and its host model of IOHIDEventDriver): IOHIDEventDriver makes
// a Finger transducer (not a Hand) when the collection has Touch Valid, uses collection dispatch because of Untouch, and takes
// In Range for the range bit; BackBoard keeps the path index (the Contact Identifier) in a 30-bit mask.
//
// Header-only, integer only, no allocation: tests/test_touch_native.cpp runs it on the host.
#ifndef X1E_TOUCH_NATIVE_H
#define X1E_TOUCH_NATIVE_H
#include <stdint.h>

namespace x1etouch {

// --- The Goodix input report (report ID 1, 64 bytes; research/2026-12-08-touch-m5pro/goodix-27c6-0123-report-descriptor.hex).
constexpr uint8_t kGoodixReportId = 1;
constexpr unsigned kGoodixFingers = 10, kGoodixFingerBytes = 6;   // tip byte (bit 0), contact ID, X LE16, Y LE16
constexpr unsigned kGoodixMinBytes = 1 + kGoodixFingers * kGoodixFingerBytes;   // 61; scan time and contact count follow
constexpr int32_t kGoodixMaxX = 29440, kGoodixMaxY = 18400;
constexpr int32_t kPhysW = 3144, kPhysH = 1972;   // 0.1 mm, the Goodix descriptor's own physical extents (314.4 x 197.2 mm)
struct Axes {
  uint16_t maxX, maxY, width, height;
};
constexpr Axes kGoodixAxes{kGoodixMaxX, kGoodixMaxY, kPhysW, kPhysH};

// --- The descriptor this driver publishes instead (written from HID 1.11 and the Usage Tables, after PianoTouch's).
constexpr unsigned kSlots = 10, kSlotBytes = 6;
constexpr unsigned kReportBytes = 1 + kSlots * kSlotBytes;   // 61
constexpr uint8_t kReportId = 1;
constexpr uint8_t kPageGenericDesktop = 0x01, kPageDigitizer = 0x0d;
constexpr uint8_t kUsageX = 0x30, kUsageY = 0x31;
constexpr uint8_t kUsageTouchScreen = 0x04, kUsageFinger = 0x22, kUsageInRange = 0x32, kUsageUntouch = 0x34,
                  kUsageTipSwitch = 0x42, kUsageTouchValid = 0x47, kUsageContactId = 0x51, kUsageContactCountMax = 0x55;
constexpr uint8_t kSlotTip = 0x01, kSlotInRange = 0x02, kSlotValid = 0x04, kSlotUntouch = 0x08;

struct Descriptor {
  uint8_t bytes[1024];
  unsigned length;
};

constexpr Descriptor makeDescriptor(Axes axes = kGoodixAxes)
{
  Descriptor d = {};
  unsigned n = 0;
  auto item = [&](uint8_t tag, int32_t value, unsigned size) {
    d.bytes[n++] = uint8_t(tag | size);
    for (unsigned i = 0; i < size; ++i) d.bytes[n++] = uint8_t(uint32_t(value) >> (8 * i));
  };
  item(0x04, kPageDigitizer, 1); item(0x08, kUsageTouchScreen, 1);   // Usage Page (Digitizer), Usage (Touch Screen)
  item(0xa0, 0x01, 1);                                                // Collection (Application)
  item(0x84, kReportId, 1);                                           //   Report ID (1)
  for (unsigned s = 0; s < kSlots; ++s) {
    item(0x04, kPageDigitizer, 1); item(0x08, kUsageFinger, 1);       //   Usage (Finger)
    item(0xa0, 0x02, 1);                                              //   Collection (Logical)
    item(0x64, 0, 1); item(0x54, 0, 1);                               //     Unit (none), Unit Exponent (0)
    item(0x34, 0, 1); item(0x44, 0, 1);                               //     Physical 0..0
    item(0x08, kUsageTipSwitch, 1); item(0x08, kUsageInRange, 1);
    item(0x08, kUsageTouchValid, 1); item(0x08, kUsageUntouch, 1);
    item(0x14, 0, 1); item(0x24, 1, 1);                               //     Logical 0..1
    item(0x74, 1, 1); item(0x94, 4, 1); item(0x80, 0x02, 1);          //     1 bit x 4, Input (Data, Var, Abs)
    item(0x94, 4, 1); item(0x80, 0x03, 1);                            //     padding
    item(0x08, kUsageContactId, 1);
    item(0x24, 255, 2);                                               //     Logical 0..255
    item(0x74, 8, 1); item(0x94, 1, 1); item(0x80, 0x02, 1);
    item(0x04, kPageGenericDesktop, 1);
    item(0x64, 0x11, 1); item(0x54, 0x0e, 1);                         //     Unit (cm), Unit Exponent (-2): 0.1 mm
    item(0x74, 16, 1); item(0x94, 1, 1);
    item(0x24, axes.maxX, 2); item(0x44, axes.width, 2); item(0x08, kUsageX, 1); item(0x80, 0x02, 1);
    item(0x24, axes.maxY, 2); item(0x44, axes.height, 2); item(0x08, kUsageY, 1); item(0x80, 0x02, 1);
    d.bytes[n++] = 0xc0;                                              //   End Collection
  }
  // Feature: Contact Count Maximum (report ID 2, as the Goodix device's own feature report 2).
  item(0x04, kPageDigitizer, 1);
  item(0x64, 0, 1); item(0x54, 0, 1); item(0x34, 0, 1); item(0x44, 0, 1);
  item(0x84, 2, 1); item(0x08, kUsageContactCountMax, 1);
  item(0x14, 0, 1); item(0x24, 10, 1); item(0x74, 8, 1); item(0x94, 1, 1); item(0xb0, 0x02, 1);
  d.bytes[n++] = 0xc0;                                                // End Collection
  d.length = n;
  return d;
}
constexpr Descriptor kDescriptor = makeDescriptor();
static_assert(kDescriptor.length < sizeof kDescriptor.bytes, "descriptor buffer");

struct Slot {
  uint8_t flags, contact;
  uint16_t x, y;
};

inline void packReport(const Slot slots[kSlots], uint8_t out[kReportBytes])
{
  out[0] = kReportId;
  for (unsigned s = 0; s < kSlots; ++s) {
    uint8_t *p = out + 1 + s * kSlotBytes;
    p[0] = uint8_t(slots[s].flags & 0x0f);
    p[1] = slots[s].contact;
    p[2] = uint8_t(slots[s].x);
    p[3] = uint8_t(slots[s].x >> 8);
    p[4] = uint8_t(slots[s].y);
    p[5] = uint8_t(slots[s].y >> 8);
  }
}

// --- The router (TouchNative.h's rules, keyed by the Goodix contact ID instead of a tracker ID).
enum class SlotState : uint8_t { freeSlot, touching, lifting };
struct SlotRec {
  SlotState state = SlotState::freeSlot;
  uint8_t goodixId = 0;
  uint16_t x = 0, y = 0;
};

struct Router {
  SlotRec slot[kSlots];
  uint32_t reports = 0, downs = 0, ups = 0, cancels = 0, full = 0, maxFingers = 0, badFrames = 0;
};

constexpr unsigned kMaxOut = 2;
struct Out {
  unsigned count = 0;
  uint8_t report[kMaxOut][kReportBytes];
};

inline uint16_t clampAxis(uint32_t v, int32_t max) { return uint16_t(v > uint32_t(max) ? uint32_t(max) : v); }

inline void emit(Router &r, Out &o, const Slot s[kSlots])
{
  if (o.count >= kMaxOut) return;
  packReport(s, o.report[o.count++]);
  ++r.reports;
}

// Frames lost / the device going away: Untouch on every touching slot, then all released.
inline void cancelAll(Router &r, Out &o)
{
  o = Out{};
  Slot a[kSlots] = {}, b[kSlots] = {};
  bool any = false;
  for (unsigned s = 0; s < kSlots; ++s) {
    SlotRec &k = r.slot[s];
    if (k.state != SlotState::touching) continue;
    any = true;
    a[s] = Slot{uint8_t(kSlotTip | kSlotInRange | kSlotValid | kSlotUntouch), uint8_t(s + 1), k.x, k.y};
    b[s] = Slot{kSlotValid, uint8_t(s + 1), k.x, k.y};
  }
  for (SlotRec &k : r.slot) k = SlotRec{};
  if (!any) return;
  ++r.cancels;
  emit(r, o, a);
  emit(r, o, b);
}

inline bool anyTouching(const Router &r)
{
  for (const SlotRec &k : r.slot)
    if (k.state == SlotState::touching) return true;
  return false;
}

inline bool updateSlots(Router &r, const uint8_t *slots, unsigned count, const Axes &axes, Out &o)
{
  o = Out{};
  if (!slots || count > kGoodixFingers) {
    ++r.badFrames;
    return false;
  }
  for (SlotRec &k : r.slot)
    if (k.state == SlotState::lifting) k = SlotRec{};
  // The contacts with their tip down in this frame (a Goodix contact ID appears at most once; a repeat is ignored).
  struct C { uint8_t id; uint16_t x, y; } c[kGoodixFingers];
  unsigned n = 0;
  for (unsigned f = 0; f < count; ++f) {
    const uint8_t *p = slots + f * kGoodixFingerBytes;
    if (!(p[0] & 0x01)) continue;
    bool dup = false;
    for (unsigned i = 0; i < n; ++i) dup = dup || c[i].id == p[1];
    if (dup) continue;
    c[n++] = C{p[1], clampAxis(uint32_t(p[2]) | uint32_t(p[3]) << 8, axes.maxX),
               clampAxis(uint32_t(p[4]) | uint32_t(p[5]) << 8, axes.maxY)};
  }
  Slot out[kSlots] = {};
  bool send = false;
  for (unsigned s = 0; s < kSlots; ++s) {
    SlotRec &k = r.slot[s];
    if (k.state != SlotState::touching) continue;
    const C *found = nullptr;
    for (unsigned i = 0; i < n && !found; ++i)
      if (c[i].id == k.goodixId) found = &c[i];
    send = true;
    if (found) {
      k.x = found->x;
      k.y = found->y;
      out[s] = Slot{uint8_t(kSlotTip | kSlotInRange | kSlotValid), uint8_t(s + 1), k.x, k.y};
    } else {
      out[s] = Slot{kSlotValid, uint8_t(s + 1), k.x, k.y};   // the lift: tip and range cleared, last position
      k.state = SlotState::lifting;
      ++r.ups;
    }
  }
  for (unsigned i = 0; i < n; ++i) {
    bool known = false;
    for (const SlotRec &k : r.slot) known = known || (k.state == SlotState::touching && k.goodixId == c[i].id);
    if (known) continue;
    unsigned s = 0;
    while (s < kSlots && r.slot[s].state != SlotState::freeSlot) ++s;
    if (s == kSlots) {
      ++r.full;
      continue;
    }
    SlotRec &k = r.slot[s];
    k.state = SlotState::touching;
    k.goodixId = c[i].id;
    k.x = c[i].x;
    k.y = c[i].y;
    out[s] = Slot{uint8_t(kSlotTip | kSlotInRange | kSlotValid), uint8_t(s + 1), k.x, k.y};
    send = true;
    ++r.downs;
  }
  unsigned touching = 0;
  for (const SlotRec &k : r.slot) touching += k.state == SlotState::touching;
  if (touching > r.maxFingers) r.maxFingers = touching;
  if (send) emit(r, o, out);
  return true;
}

inline bool update(Router &router, const uint8_t *input, uint32_t length, Out &output)
{
  if (!input || length < kGoodixMinBytes || input[0] != kGoodixReportId) {
    output = Out{};
    ++router.badFrames;
    return false;
  }
  return updateSlots(router, input + 1, kGoodixFingers, kGoodixAxes, output);
}

}  // namespace x1etouch
#endif
