#include "X1EUsbTouch.h"
#include "../native-input/hid-rdesc.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace usb = x1eusbTouch;
namespace touch = x1etouch;

static void testSourceDescriptor(const char *path)
{
    std::ifstream file(path);
    std::string line;
    while (std::getline(file, line)) {
        if (line.find("\"ReportDescriptor\" = <050d0904a1018554") == std::string::npos) continue;
        const auto begin = line.find('<') + 1;
        const auto end = line.find('>', begin);
        assert(end != std::string::npos && (end - begin) % 2 == 0);
        std::vector<uint8_t> descriptor;
        for (auto offset = begin; offset < end; offset += 2)
            descriptor.push_back(uint8_t(std::stoul(line.substr(offset, 2), nullptr, 16)));
        assert(usb::knownDescriptor(descriptor.data(), descriptor.size()));
        hid_rdesc_info parsed{};
        assert(hid_rdesc_parse(descriptor.data(), descriptor.size(), &parsed) == HID_RDESC_OK);
        assert(hid_rdesc_report_bytes(&parsed, HID_REPORT_INPUT, usb::kInputId) == usb::kInputBytes);
        assert(hid_rdesc_report_bytes(&parsed, HID_REPORT_FEATURE, 0x11) == 2);
        assert(hid_rdesc_report_bytes(&parsed, HID_REPORT_FEATURE, 0x13) == 3);
        descriptor[13] ^= 1;
        assert(!usb::knownDescriptor(descriptor.data(), descriptor.size()));
        std::printf("Verified original 64-byte USB report and descriptor in %s\n", path);
        return;
    }
    assert(false);
}

struct Frame {
    uint8_t bytes[usb::kInputBytes] = {usb::kInputId};
    touch::Router router{};
    touch::Out output{};

    void put(unsigned index, uint8_t contact, uint16_t horizontal, uint16_t vertical, bool tip = true)
    {
        assert(index < touch::kSlots);
        uint8_t *entry = bytes + 1 + index * 6;
        entry[0] = tip;
        entry[1] = contact;
        entry[2] = uint8_t(horizontal);
        entry[3] = uint8_t(horizontal >> 8);
        entry[4] = uint8_t(vertical);
        entry[5] = uint8_t(vertical >> 8);
    }

    void route(unsigned count, bool omitId = false)
    {
        bytes[1 + usb::kCountOffset] = uint8_t(count);
        assert(usb::route(router, bytes + omitId, sizeof(bytes) - omitId, usb::kInputId, output));
    }

    void check(unsigned index, uint8_t flags, uint16_t horizontal, uint16_t vertical, unsigned report = 0) const
    {
        assert(output.count > report && output.report[report][0] == touch::kReportId);
        const uint8_t *slot = output.report[report] + 1 + index * touch::kSlotBytes;
        assert(slot[0] == flags && slot[1] == (flags ? index + 1 : 0));
        assert((slot[2] | slot[3] << 8) == horizontal);
        assert((slot[4] | slot[5] << 8) == vertical);
    }
};

static void testTap()
{
    Frame frame;
    frame.put(0, 0, 0, 32767);
    frame.put(7, 74, 101, 202);
    frame.route(1);
    assert(frame.output.count == 1);
    frame.check(0, 7, 0, 32767);
    for (unsigned index = 1; index < 10; ++index) frame.check(index, 0, 0, 0);
    frame.put(0, 0, 30129, 32000);
    frame.route(1, true);
    frame.check(0, 7, 30129, 32000);
    frame.put(0, 0, 0, 0, false);
    frame.route(1);
    frame.check(0, 4, 30129, 32000);
    frame.route(0);
    assert(!frame.output.count && frame.router.downs == 1 && frame.router.ups == 1);
    frame.put(0, 255, 65535, 65535);
    frame.route(1);
    frame.check(0, 7, 32767, 32767);
    frame.route(0);
    frame.check(0, 4, 32767, 32767);
}

static void testMultiple()
{
    Frame frame;
    frame.put(0, 20, 100, 300);
    frame.put(1, 90, 200, 400);
    frame.route(2);
    frame.put(0, 90, 210, 410);
    frame.put(1, 20, 110, 310);
    frame.route(2, true);
    frame.check(0, 7, 110, 310);
    frame.check(1, 7, 210, 410);
    frame.put(1, 80, 312, 512);
    frame.route(2);
    frame.check(0, 4, 110, 310);
    frame.check(1, 7, 210, 410);
    frame.check(2, 7, 312, 512);
    frame.route(0);
    assert(!touch::anyTouching(frame.router));
    for (unsigned index = 0; index < 10; ++index)
        frame.put(index, uint8_t(200 + index), uint16_t(100 + index), uint16_t(500 + index));
    frame.route(10);
    assert(frame.router.maxFingers == 10 && !frame.router.full);
    for (unsigned index = 0; index < 10; ++index)
        frame.check(index, 7, uint16_t(100 + index), uint16_t(500 + index));
    frame.route(0);
    assert(frame.router.downs == frame.router.ups && !touch::anyTouching(frame.router));
}

static void testMalformed()
{
    Frame frame;
    frame.put(0, 183, 23, 2100);
    frame.route(1);
    assert(!usb::route(frame.router, frame.bytes, 6, 0x56, frame.output));
    assert(!frame.output.count && touch::anyTouching(frame.router));
    frame.bytes[1 + usb::kCountOffset] = 11;
    assert(!usb::route(frame.router, frame.bytes, 64, usb::kInputId, frame.output));
    assert(frame.output.count == 2 && !touch::anyTouching(frame.router));
    frame.check(0, 15, 23, 2100, 0);
    frame.check(0, 4, 23, 2100, 1);
    frame.bytes[1 + usb::kCountOffset] = 1;
    for (unsigned length = 0; length < 64; ++length)
        assert(!usb::route(frame.router, frame.bytes, length, usb::kInputId, frame.output));
    frame.bytes[0] = 0x56;
    assert(!usb::route(frame.router, frame.bytes, 64, usb::kInputId, frame.output));
    assert(!usb::route(frame.router, nullptr, 64, usb::kInputId, frame.output));
    assert(!usb::knownDescriptor(nullptr, 841));
    assert(!usb::knownDescriptor(usb::kDescriptor.bytes, usb::kDescriptor.length));
}

int main(int argc, char **argv)
{
    for (int index = 1; index < argc; ++index) testSourceDescriptor(argv[index]);
    hid_rdesc_info parsed{};
    assert(hid_rdesc_parse(usb::kDescriptor.bytes, usb::kDescriptor.length, &parsed) == HID_RDESC_OK);
    assert(parsed.napps == 1 && parsed.apps[0].page == 13 && parsed.apps[0].usage == 4);
    assert(hid_rdesc_report_bytes(&parsed, HID_REPORT_INPUT, touch::kReportId) == 61);
    assert(hid_rdesc_report_bytes(&parsed, HID_REPORT_FEATURE, 2) == 2);
    assert(!usb::knownDescriptor(touch::kDescriptor.bytes, touch::kDescriptor.length));
    assert(std::memcmp(touch::kDescriptor.bytes, usb::kDescriptor.bytes, usb::kDescriptor.length));
    testTap();
    testMultiple();
    testMalformed();
    std::puts("USB touch: descriptor, tap, lift, coordinate range, slot continuity, ten contacts, cancellation passed");
}
