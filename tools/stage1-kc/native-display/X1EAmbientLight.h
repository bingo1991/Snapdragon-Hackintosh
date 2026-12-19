/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * X1EAmbientLight.h: Native kernel IOHIDDevice exposing an Apple-compatible
 * USB HID Sensor Page (0x20) / Ambient Light (0x41) device for AMS TCS3701.
 *
 * Matches macOS built-in AppleHIDALSService.kext (VendorID=0x05AC,
 * PrimaryUsagePage=0x20, PrimaryUsage=0x41) so CoreBrightness enables
 * "Automatically adjust brightness" (CBAutoBrightnessAvailable=1) and
 * True Tone (ColorSupport=true) natively over our DP AUX OLED backlight.
 */
#pragma once

#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <stdint.h>
#include <string.h>

namespace x1e_als {

// Standard USB HID Sensor Page (0x20), Usage Ambient Light (0x41), single-report
// (no Report ID => ReportID == 0, matching AppleUSBALS::start's InputValueMatchingMultiple).
// Feature Report (9 B):
//   [0]=ConnType selectors(0x0830/0x0831/0x0832 + 5b pad),
//   [1]=Apple Location selectors(0xFF15: 0x0101/0x0102 + 6b pad),
//   [2]=ReportingState(1), [3]=PowerState(1), [4]=SensorState(1),
//   [5..8]=ReportInterval(4, ms).
// Input Report (12 B):
//   [0]=SensorState(1), [1]=Event(1),
//   [2..5]=Illuminance(4, 0x04D1, 0.01 lux),
//   [6..7]=ColorTemp(2, 0x04D2, K),
//   [8..9]=ChromX(2, 0x04D4, 1e-4), [10..11]=ChromY(2, 0x04D5, 1e-4).
static constexpr uint8_t kAlsReportDescriptor[] = {
    0x05, 0x20,                    // Usage Page (Sensor)
    0x09, 0x41,                    // Usage (Light: Ambient Light)
    0xA1, 0x01,                    // Collection (Application)

    // --- Feature Report (9 bytes) ---
    // Connection Type selectors queried by AppleUSBALS::getConnectionType()
    0x0A, 0x09, 0x03,              //   Usage (Property: Sensor Connection Type)
    0xA1, 0x02,                    //   Collection (Logical)
    0x0A, 0x30, 0x08,              //     Usage (Connection Type: PC Integrated = 0x0830)
    0x0A, 0x31, 0x08,              //     Usage (Connection Type: PC Attached   = 0x0831)
    0x0A, 0x32, 0x08,              //     Usage (Connection Type: PC External   = 0x0832)
    0x15, 0x00, 0x25, 0x01,        //     Logical Min (0), Max (1)
    0x75, 0x01, 0x95, 0x03,        //     Report Size (1), Count (3)
    0xB1, 0x02,                    //     Feature (Data,Var,Abs)
    0x75, 0x05, 0x95, 0x01,        //     Report Size (5), Count (1) padding
    0xB1, 0x03,                    //     Feature (Const,Var,Abs)
    0xC0,                          //   End Collection

    // Apple Vendor Sensor Location selectors queried by AppleUSBALS::getLocation()
    0x06, 0x15, 0xFF,              //   Usage Page (0xFF15 Apple Sensor Location)
    0x0A, 0x01, 0x01,              //   Usage (0x0101 Display Front)
    0x0A, 0x02, 0x01,              //   Usage (0x0102 Display Back)
    0x15, 0x00, 0x25, 0x01,        //   Logical Min (0), Max (1)
    0x75, 0x01, 0x95, 0x02,        //   Report Size (1), Count (2)
    0xB1, 0x02,                    //   Feature (Data,Var,Abs)
    0x75, 0x06, 0x95, 0x01,        //   Report Size (6), Count (1) padding
    0xB1, 0x03,                    //   Feature (Const,Var,Abs)
    0x05, 0x20,                    //   Usage Page (Sensor)

    0x0A, 0x16, 0x03,              //   Usage (Property: Reporting State)
    0x15, 0x00, 0x25, 0x05,        //   Logical Min (0), Max (5)
    0x75, 0x08, 0x95, 0x01,        //   Report Size (8), Count (1)
    0xB1, 0x02,                    //   Feature (Data,Var,Abs)

    0x0A, 0x19, 0x03,              //   Usage (Property: Power State)
    0x15, 0x00, 0x25, 0x05,        //   Logical Min (0), Max (5)
    0x75, 0x08, 0x95, 0x01,        //   Report Size (8), Count (1)
    0xB1, 0x02,                    //   Feature (Data,Var,Abs)

    0x0A, 0x01, 0x02,              //   Usage (Sensor State)
    0x15, 0x00, 0x25, 0x06,        //   Logical Min (0), Max (6)
    0x75, 0x08, 0x95, 0x01,        //   Report Size (8), Count (1)
    0xB1, 0x02,                    //   Feature (Data,Var,Abs)

    0x0A, 0x0E, 0x03,              //   Usage (Property: Report Interval)
    0x15, 0x00,                    //   Logical Min (0)
    0x27, 0xFF, 0xFF, 0xFF, 0x7F,  //   Logical Max (0x7FFFFFFF)
    0x75, 0x20, 0x95, 0x01,        //   Report Size (32), Count (1)
    0xB1, 0x02,                    //   Feature (Data,Var,Abs)

    // --- Input Report (12 bytes) ---
    0x0A, 0x01, 0x02,              //   Usage (Sensor State)
    0x15, 0x00, 0x25, 0x06,        //   Logical Min (0), Max (6)
    0x75, 0x08, 0x95, 0x01,        //   Report Size (8), Count (1)
    0x81, 0x02,                    //   Input (Data,Var,Abs)

    0x0A, 0x02, 0x02,              //   Usage (Sensor Event)
    0x15, 0x00, 0x25, 0x05,        //   Logical Min (0), Max (5)
    0x75, 0x08, 0x95, 0x01,        //   Report Size (8), Count (1)
    0x81, 0x02,                    //   Input (Data,Var,Abs)

    0x0A, 0xD1, 0x04,              //   Usage (Data Field: Illuminance)
    0x15, 0x00,                    //   Logical Min (0)
    0x27, 0x80, 0x96, 0x98, 0x00,  //   Logical Max (10000000 => 100000.00 lux)
    0x35, 0x00,                    //   Physical Min (0)
    0x47, 0xA0, 0x86, 0x01, 0x00,  //   Physical Max (100000 lux)
    0x55, 0x00,                    //   Unit Exponent (0)
    0x75, 0x20, 0x95, 0x01,        //   Report Size (32), Count (1)
    0x81, 0x02,                    //   Input (Data,Var,Abs)

    0x0A, 0xD2, 0x04,              //   Usage (Data Field: Color Temperature)
    0x15, 0x00,                    //   Logical Min (0)
    0x26, 0xA8, 0x61,              //   Logical Max (25000 K)
    0x35, 0x00,                    //   Physical Min (0)
    0x46, 0xA8, 0x61,              //   Physical Max (25000 K)
    0x55, 0x00,                    //   Unit Exponent (0)
    0x75, 0x10, 0x95, 0x01,        //   Report Size (16), Count (1)
    0x81, 0x02,                    //   Input (Data,Var,Abs)

    0x0A, 0xD4, 0x04,              //   Usage (Data Field: Chromaticity X)
    0x15, 0x00,                    //   Logical Min (0)
    0x26, 0x10, 0x27,              //   Logical Max (10000)
    0x35, 0x00,                    //   Physical Min (0)
    0x45, 0x01,                    //   Physical Max (1 => resolution 10000 => 0.0001)
    0x55, 0x00,                    //   Unit Exponent (0)
    0x75, 0x10, 0x95, 0x01,        //   Report Size (16), Count (1)
    0x81, 0x02,                    //   Input (Data,Var,Abs)

    0x0A, 0xD5, 0x04,              //   Usage (Data Field: Chromaticity Y)
    0x15, 0x00,                    //   Logical Min (0)
    0x26, 0x10, 0x27,              //   Logical Max (10000)
    0x35, 0x00,                    //   Physical Min (0)
    0x45, 0x01,                    //   Physical Max (1 => resolution 10000 => 0.0001)
    0x55, 0x00,                    //   Unit Exponent (0)
    0x75, 0x10, 0x95, 0x01,        //   Report Size (16), Count (1)
    0x81, 0x02,                    //   Input (Data,Var,Abs)

    0xC0                           // End Collection
};

} // namespace x1e_als

class X1EAmbientLightDevice : public IOHIDDevice {
    OSDeclareDefaultStructors(X1EAmbientLightDevice);

public:
    bool initAls()
    {
        OSDictionary *props = OSDictionary::withCapacity(8);
        if (!props)
            return false;
        props->setObject(kIOHIDBuiltInKey, kOSBooleanTrue);
        props->setObject("ColorSupport", kOSBooleanTrue);
        OSNumber *loc = OSNumber::withNumber(1ULL, 32);
        if (loc) {
            props->setObject("SensorLocation", loc);
            loc->release();
        }
        bool ok = IOHIDDevice::init(props);
        props->release();
        if (!ok)
            return false;

        fReport = IOBufferMemoryDescriptor::withCapacity(16u, kIODirectionOutIn);
        if (!fReport)
            return false;
        fLock = IOLockAlloc();
        if (!fLock)
            return false;

        // Default feature report (9 B, no Report ID):
        //   [0]=ConnType(bit0: 0x0830 PC Integrated),
        //   [1]=AppleLocation(bit0: 0xFF15:0x0101 Display Front),
        //   [2]=ReportingState(1=All), [3]=PowerState(2=D0),
        //   [4]=SensorState(2=Ready), [5..8]=ReportInterval(200 ms).
        fFeature[0] = 0x01u; // 0x0830 PC Integrated
        fFeature[1] = 0x01u; // 0xFF15:0x0101 Display Front
        fFeature[2] = 0x01u; // Reporting: All
        fFeature[3] = 0x02u; // Power: D0
        fFeature[4] = 0x02u; // State: Ready
        const uint32_t iv = 200u;
        memcpy(&fFeature[5], &iv, sizeof(iv));

        fLastLuxCentis = 20000u; // 200.00 lux initial safe baseline before HW/inject sample
        fLastCct = 6500u;
        fLastChromX = 3127u;
        fLastChromY = 3290u;
        fLastInput[0] = 0x02u; // Ready
        fLastInput[1] = 0x02u; // Data Updated
        memcpy(&fLastInput[2], &fLastLuxCentis, 4u);
        memcpy(&fLastInput[6], &fLastCct, 2u);
        memcpy(&fLastInput[8], &fLastChromX, 2u);
        memcpy(&fLastInput[10], &fLastChromY, 2u);
        fReports = 0u;
        fSource = 0u; // 0=none, 1=tcs3701_hw, 2=diag_inject
        return true;
    }

    void free() override
    {
        OSSafeReleaseNULL(fReport);
        if (fLock) {
            IOLockFree(fLock);
            fLock = nullptr;
        }
        IOHIDDevice::free();
    }

    IOReturn newReportDescriptor(IOMemoryDescriptor **descriptor) const override
    {
        if (!descriptor)
            return kIOReturnBadArgument;
        IOBufferMemoryDescriptor *md = IOBufferMemoryDescriptor::withBytes(
            x1e_als::kAlsReportDescriptor, sizeof(x1e_als::kAlsReportDescriptor),
            kIODirectionOutIn);
        if (!md)
            return kIOReturnNoMemory;
        *descriptor = md;
        return kIOReturnSuccess;
    }

    OSString *newTransportString() const override { return OSString::withCString("ADSP"); }
    OSString *newManufacturerString() const override { return OSString::withCString("ams OSRAM"); }
    OSString *newProductString() const override { return OSString::withCString("AMS TCS3701 Ambient Light Sensor"); }
    OSNumber *newVendorIDNumber() const override { return OSNumber::withNumber(0x05ACULL, 32); }
    OSNumber *newProductIDNumber() const override { return OSNumber::withNumber(0x8262ULL, 32); }
    OSNumber *newVersionNumber() const override { return OSNumber::withNumber(0x0100ULL, 32); }
    OSNumber *newLocationIDNumber() const override { return OSNumber::withNumber(0x414C5300ULL, 32); }
    OSNumber *newReportIntervalNumber() const override
    {
        uint32_t iv = 200u;
        if (fLock) {
            IOLockLock(fLock);
            memcpy(&iv, &fFeature[5], sizeof(iv));
            IOLockUnlock(fLock);
        }
        return OSNumber::withNumber(iv ? iv : 200u, 32);
    }
    OSNumber *newPrimaryUsagePageNumber() const override { return OSNumber::withNumber(0x20ULL, 32); }
    OSNumber *newPrimaryUsageNumber() const override { return OSNumber::withNumber(0x41ULL, 32); }

    IOReturn getReport(IOMemoryDescriptor *report, IOHIDReportType reportType, IOOptionBits options) override
    {
        (void)options;
        if (!report)
            return kIOReturnBadArgument;
        if (reportType == kIOHIDReportTypeFeature) {
            uint8_t tmp[9];
            IOLockLock(fLock);
            memcpy(tmp, fFeature, sizeof(tmp));
            IOLockUnlock(fLock);
            const IOByteCount req = report->getLength();
            const IOByteCount len = req < sizeof(tmp) ? req : sizeof(tmp);
            report->writeBytes(0, tmp, len);
            return kIOReturnSuccess;
        }
        if (reportType == kIOHIDReportTypeInput) {
            uint8_t tmp[12];
            IOLockLock(fLock);
            memcpy(tmp, fLastInput, sizeof(tmp));
            IOLockUnlock(fLock);
            const IOByteCount req = report->getLength();
            const IOByteCount len = req < sizeof(tmp) ? req : sizeof(tmp);
            report->writeBytes(0, tmp, len);
            return kIOReturnSuccess;
        }
        return kIOReturnUnsupported;
    }

    IOReturn setReport(IOMemoryDescriptor *report, IOHIDReportType reportType, IOOptionBits options) override
    {
        (void)options;
        if (!report)
            return kIOReturnBadArgument;
        if (reportType == kIOHIDReportTypeFeature) {
            uint8_t tmp[9] = {};
            const IOByteCount req = report->getLength();
            const IOByteCount len = req < sizeof(tmp) ? req : sizeof(tmp);
            report->readBytes(0, tmp, len);
            IOLockLock(fLock);
            if (len >= 9u) {
                // Keep immutable physical identity bits (PC Integrated, Display Front)
                fFeature[0] = 0x01u;
                fFeature[1] = 0x01u;
                memcpy(&fFeature[2], &tmp[2], 7u);
            }
            IOLockUnlock(fLock);
            return kIOReturnSuccess;
        }
        return kIOReturnUnsupported;
    }

    IOReturn deliverSample(uint32_t luxCentis, uint16_t cctKelvin,
                           uint16_t chromX10k, uint16_t chromY10k, uint32_t source)
    {
        if (!fReport || !fLock)
            return kIOReturnNotReady;
        if (luxCentis > 10000000u) luxCentis = 10000000u;
        if (cctKelvin > 25000u) cctKelvin = 25000u;
        if (chromX10k > 10000u) chromX10k = 10000u;
        if (chromY10k > 10000u) chromY10k = 10000u;

        uint8_t rep[12];
        rep[0] = 0x02u; // Sensor State: Ready
        rep[1] = 0x02u; // Sensor Event: Data Updated
        memcpy(&rep[2], &luxCentis, 4u);
        memcpy(&rep[6], &cctKelvin, 2u);
        memcpy(&rep[8], &chromX10k, 2u);
        memcpy(&rep[10], &chromY10k, 2u);

        IOLockLock(fLock);
        memcpy(fLastInput, rep, sizeof(rep));
        fLastLuxCentis = luxCentis;
        fLastCct = cctKelvin;
        fLastChromX = chromX10k;
        fLastChromY = chromY10k;
        fSource = source;
        fReports++;
        IOLockUnlock(fLock);

        fReport->setLength(sizeof(rep));
        fReport->writeBytes(0, rep, sizeof(rep));
        AbsoluteTime now;
        clock_get_uptime(&now);
        return handleReportWithTime(now, fReport, kIOHIDReportTypeInput, 0);
    }

    size_t formatStatus(char *buf, size_t cap) const
    {
        if (!buf || cap == 0u) return 0u;
        uint32_t luxC = 0, reps = 0, src = 0, iv = 0;
        uint16_t cct = 0, cx = 0, cy = 0;
        if (fLock) {
            IOLockLock(fLock);
            luxC = fLastLuxCentis;
            cct = fLastCct;
            cx = fLastChromX;
            cy = fLastChromY;
            reps = fReports;
            src = fSource;
            memcpy(&iv, &fFeature[5], sizeof(iv));
            IOLockUnlock(fLock);
        }
        const char *srcStr = (src == 1u) ? "tcs3701_hw" : (src == 2u ? "diag_inject" : "idle");
        int n = snprintf(buf, cap,
                         "up=1 src=%s reports=%u lux=%u.%02u cct=%uK xy=(0.%04u,0.%04u) intervalMs=%u",
                         srcStr, reps, luxC / 100u, luxC % 100u, (unsigned)cct,
                         (unsigned)cx, (unsigned)cy, iv);
        if (n < 0) { buf[0] = '\0'; return 0u; }
        return static_cast<size_t>(n) >= cap ? cap - 1u : static_cast<size_t>(n);
    }

private:
    IOBufferMemoryDescriptor *fReport = nullptr;
    IOLock *fLock = nullptr;
    uint8_t fFeature[9] = {};
    uint8_t fLastInput[12] = {};
    uint32_t fLastLuxCentis = 0u;
    uint16_t fLastCct = 6500u;
    uint16_t fLastChromX = 3127u;
    uint16_t fLastChromY = 3290u;
    uint32_t fReports = 0u;
    uint32_t fSource = 0u;
};

OSDefineMetaClassAndStructors(X1EAmbientLightDevice, IOHIDDevice);

/*
 * X1EAmbientLightService: lightweight IOService matching our IOHIDInterface
 * (VendorID=0x05AC, PrimaryUsagePage=0x20, PrimaryUsage=0x41) to publish the
 * exact HIDServiceSupport + IOCFPlugInTypes properties that AppleHIDALSService.kext
 * publishes, allowing hidd / CoreBrightness to load system AppleHIDALS.plugin
 * even when AppleHIDALSService.kext is not in the minimal BootKernelExtensions.kc.
 */
class X1EAmbientLightService : public IOService {
    OSDeclareDefaultStructors(X1EAmbientLightService);

public:
    bool start(IOService *provider) override
    {
        if (!IOService::start(provider))
            return false;
        setProperty("HIDServiceSupport", kOSBooleanTrue);
        setProperty(kIOHIDBuiltInKey, kOSBooleanTrue);
        setProperty("ColorSupport", kOSBooleanTrue);
        setProperty("SensorLocation", 0x101ULL, 32);
        setProperty("Placement", 1ULL, 32);
        setProperty("Orientation", 1ULL, 32);
        setProperty("ALSSensorType", 7ULL, 32);
        setProperty(kIOHIDPrimaryUsagePageKey, 0x20ULL, 32);
        setProperty(kIOHIDPrimaryUsageKey, 0x41ULL, 32);
        setProperty(kIOHIDVendorIDKey, 0x05ACULL, 32);
        setProperty(kIOHIDProductIDKey, 0x8262ULL, 32);
        setProperty(kIOHIDLocationIDKey, 0x414C5300ULL, 32);
        setProperty(kIOHIDTransportKey, "ADSP");
        setProperty(kIOHIDProductKey, "AMS TCS3701 Ambient Light Sensor");
        setProperty(kIOHIDReportIntervalKey, 200000ULL, 32);
        // Publish DeviceUsagePairs so IOHIDServiceClientConformsTo(svc, 0x20, 0x41) returns true!
        if (OSArray *pairs = OSArray::withCapacity(1)) {
            if (OSDictionary *pair = OSDictionary::withCapacity(2)) {
                if (OSNumber *up = OSNumber::withNumber(0x20ULL, 32)) {
                    pair->setObject(kIOHIDDeviceUsagePageKey, up);
                    up->release();
                }
                if (OSNumber *u = OSNumber::withNumber(0x41ULL, 32)) {
                    pair->setObject(kIOHIDDeviceUsageKey, u);
                    u->release();
                }
                pairs->setObject(pair);
                pair->release();
            }
            setProperty(kIOHIDDeviceUsagePairsKey, pairs);
            pairs->release();
        }
        if (OSDictionary *plug = OSDictionary::withCapacity(1)) {
            if (OSString *val = OSString::withCString("AppleHIDALSService.kext/Contents/PlugIns/AppleHIDALS.plugin")) {
                plug->setObject("0516B563-B15B-11DA-96EB-0014519758EF", val);
                val->release();
            }
            setProperty("IOCFPlugInTypes", plug);
            plug->release();
        }
        registerService();
        IOLog("[x1e-als] X1EAmbientLightService started on IOHIDInterface (AppleHIDALS.plugin wired)\n");
        return true;
    }
};

OSDefineMetaClassAndStructors(X1EAmbientLightService, IOService);
