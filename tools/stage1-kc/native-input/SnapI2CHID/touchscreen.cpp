/* SPDX-License-Identifier: MIT */
/* SnapI2CHIDTouchscreen: absolute-pointer IOHIDEventService for HID-over-I2C touchscreens
 * (Goodix 27C6:0123 on Lenovo Yoga Slim 7x I2C9 @ 0x00A80000, addr 0x14, TLMM GPIO 51).
 * Part of SnapI2CHID.cpp's translation unit, included there in order; not compiled on its own. */

bool SnapI2CHIDTouchscreen::initWithBus(SnapI2CHIDBus *bus, uint32_t maxX, uint32_t maxY)
{
    OSDictionary *props = OSDictionary::withCapacity(2);
    bool ok;
    if (!props)
        return false;
    props->setObject(kIOHIDBuiltInKey, kOSBooleanTrue);
    ok = IOHIDEventService::init(props);
    props->release();
    if (!ok)
        return false;
    fBus = bus;
    fProductName = bus->copyProduct();
    fMaxX = maxX ? maxX : 29440u;
    fMaxY = maxY ? maxY : 18400u;
    return true;
}

void SnapI2CHIDTouchscreen::free()
{
    OSSafeReleaseNULL(fProductName);
    IOHIDEventService::free();
}

IOWorkLoop *SnapI2CHIDTouchscreen::getWorkLoop() const
{
    return fBus ? fBus->getWorkLoop() : IOHIDEventService::getWorkLoop();
}

bool SnapI2CHIDTouchscreen::handleStart(IOService *provider)
{
    return provider == fBus && IOHIDEventService::handleStart(provider);
}

OSString *SnapI2CHIDTouchscreen::getTransport() { return OSString::withCString("I2C"); }
UInt32 SnapI2CHIDTouchscreen::getLocationID() { return fBus ? fBus->location() : 0; }
UInt32 SnapI2CHIDTouchscreen::getVendorID() { return fBus ? fBus->device()->desc.vendor_id : 0; }
UInt32 SnapI2CHIDTouchscreen::getProductID() { return fBus ? fBus->device()->desc.product_id : 0; }
UInt32 SnapI2CHIDTouchscreen::getVersion() { return fBus ? fBus->device()->desc.device_version : 0; }
UInt32 SnapI2CHIDTouchscreen::getCountryCode() { return 0; }
OSString *SnapI2CHIDTouchscreen::getManufacturer() { return OSString::withCString("Goodix"); }
OSString *SnapI2CHIDTouchscreen::getProduct()
{
    if (fProductName) {
        fProductName->retain();
        return fProductName;
    }
    return OSString::withCString("Yoga Slim 7x Touchscreen");
}
UInt32 SnapI2CHIDTouchscreen::getReportInterval() { return fBus ? fBus->device()->cfg.poll_us : 8000u; }
UInt32 SnapI2CHIDTouchscreen::getPrimaryUsagePage() { return 0x0Du; /* Digitizer */ }
UInt32 SnapI2CHIDTouchscreen::getPrimaryUsage() { return 0x04u; /* Touch Screen */ }

void SnapI2CHIDTouchscreen::handleReport(const uint8_t *report, uint32_t len)
{
    /* Goodix 27C6:0123 Report ID 1: [id=0x01, tip(1B), contactId(1B), x_lo, x_hi, y_lo, y_hi, ...]
     * Logical X: 0..29440 (0x7300), Logical Y: 0..18400 (0x47e0). */
    if (!report || len < 7 || report[0] != 0x01u)
        return;

    const bool tip = (report[1] & 0x01u) != 0;
    uint32_t rawX = (uint32_t)report[3] | ((uint32_t)report[4] << 8);
    uint32_t rawY = (uint32_t)report[5] | ((uint32_t)report[6] << 8);
    if (rawX > fMaxX) rawX = fMaxX;
    if (rawY > fMaxY) rawY = fMaxY;

    /* Avoid redundant idle frames when finger is already lifted. */
    if (!tip && !fTipDown)
        return;

    AbsoluteTime now;
    clock_get_uptime(&now);

    IOGBounds bounds;
    bounds.minx = 0;
    bounds.miny = 0;
    bounds.maxx = static_cast<SInt16>(fMaxX > 32767u ? 32767u : fMaxX);
    bounds.maxy = static_cast<SInt16>(fMaxY > 32767u ? 32767u : fMaxY);

    const SInt32 x = static_cast<SInt32>(rawX > 32767u ? 32767u : rawX);
    const SInt32 y = static_cast<SInt32>(rawY > 32767u ? 32767u : rawY);

    dispatchAbsolutePointerEvent(now, x, y, &bounds, tip ? 1u : 0u, tip, tip ? 255 : 0, 0, 255, 0);
    fTipDown = tip;
    fReports++;
    if (fReports == 1 || (fReports & 255u) == 0) {
        IOLog(LOG_PREFIX "touchscreen report #%u: tip=%u x=%d/%u y=%d/%u\n",
              fReports, tip ? 1u : 0u, (int)x, fMaxX, (int)y, fMaxY);
    }
}
