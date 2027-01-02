// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// X1EUsbXhci: Qualcomm X1E80100 DWC3 xHCI host controller bridge for bare-metal macOS 27.
// Architecture follows PianoXhciHost / PianoUsbHostNub (Copyright (c) 2026 Leo Zhang,
// BSD-2-Clause-Patent):
//   1. X1EUsbManager probes the machine's DWC3 controllers (the Lenovo Yoga
//      Slim 7x and ASUS Vivobook S 15 use different topologies), logs their
//      read-only xHCI + DWC3 register state, halts any UEFI-running xHCI
//      cleanly, and publishes an X1EUsbXhciNub for each live Host controller.
//   2. X1EUsbXhciNub provides the 32 KiB xHCI MMIO window (deviceMemory[0]) and a
//      polled-interrupt source (adaptive kernel thread calling the registered primary
//      handler with interrupts disabled) so AppleUSBXHCI runs without needing GIC
//      SPI routing first.
//   3. X1EUsbXhci subclasses AppleUSBXHCI with zero added fields and 3 virtual
//      overrides (desired power = 3, split 32-bit read64, hi-before-lo write64
//      for DWC3's write-64-hi-lo-quirk).

#include <IOKit/usb/IOUSBHostDevice.h>
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/hid/IOHIDInterface.h>
#include <kern/clock.h>
#include <sys/sysctl.h>
#include "X1EUsbTouch.h"
#include "X1EUsbXhciABI.h"
#include "../X1EMachineDefs.h"
#ifndef X1E_ASUS_TF_REDRIVER
#define X1E_ASUS_TF_REDRIVER 0
#endif
#include "../native-display/X1EPlatformShared.h"
#include "../native-display/QcomRpmh.h"
#if X1E_USB4_HANDOFF
#include "../native-usb4/X1EUsb4Board.h"
#include "../native-usb4/X1EUsb4Reservation.h"
#endif
#if X1E_USB4_PORT2
#include "../native-usb4/X1EUsb4ClockSample.h"
#elif X1E_USB4_HANDOFF
#include "../native-usb4/X1EUsb4Lease.h"
#endif
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>
#include <libkern/libkern.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>

extern "C" {
#include <kern/thread.h>
boolean_t ml_set_interrupts_enabled(boolean_t enable);
}

#include "X1EUsbRx.h"
#include "X1EUsbPoll.h"

namespace {

struct X1EDwc3Desc {
    const char *name;
    IOPhysicalAddress phys;
    uint32_t busNum;
    uint16_t smmuSid;
    uint8_t phyPorts;
};

#if X1E_MACHINE_ASUS_VIVOBOOK_S15
/*
 * ASUS S5507QAD topology (hamoa.dtsi + x1e80100-asus-vivobook-s15.dtsi):
 *   usb_mp  @ 0x0A400000  SID 0x1400  two right-side USB-A ports
 *   usb_1ss0 @ 0x0A600000 SID 0x1420  left USB-C host port 0
 *   usb_1ss1 @ 0x0A800000 SID 0x1460  left USB-C host port 1
 *   usb_2   @ 0x0A200000  SID 0x14E0  microSD/TF card reader (USB 2.0)
 * usb_1ss2 is wired to HDMI DP only and is intentionally not a USB host here.
 */
static constexpr X1EDwc3Desc kControllers[] = {
    { "usb-host-mp", 0x0A400000ULL, 1, 0x1400u, 2 },
    { "usb-host0",   0x0A600000ULL, 2, 0x1420u, 1 },
    { "usb-host1",   0x0A800000ULL, 3, 0x1460u, 1 },
    { "usb-host-tf", 0x0A200000ULL, 4, 0x14E0u, 1 },
};
#else
static constexpr X1EDwc3Desc kControllers[] = {
    { "usb-host0", 0x0A000000ULL, 1, 0x14A0u, 1 },
    { "usb-host1", 0x0A600000ULL, 2, 0x1420u, 1 },
    { "usb-host2", 0x0A800000ULL, 3, 0x1460u, 1 },
};
#endif

static constexpr uint32_t kControllerCount =
    (uint32_t)(sizeof(kControllers) / sizeof(kControllers[0]));

#if X1E_USB4_HANDOFF
// 在创建守护线程和 nub 之前确定，本次启动内不再释放。
static uint32_t gExcludedBus = 0;
static uint32_t gUsb4PortMask = 0;
static bool gBootIdle = false;
#endif

static constexpr IOPhysicalAddress kAppsSmmuPhys = 0x15000000ULL;
static constexpr uint32_t kAppsSmmuBytes = 0x100000u; // 1 MiB (qcom,x1e80100-smmu-500)

static constexpr uint32_t kDwc3ProbeBytes = 0x10000u;
static constexpr uint32_t kXhciWindowBytes = 0x8000u;
static constexpr uint32_t kDwc3Gctl = 0xC110u;
static constexpr uint32_t kDwc3Gsnpsid = 0xC120u;
static constexpr uint32_t kDwc3Guctl1 = 0xC11Cu;
static constexpr uint32_t kDwc3Guctl = 0xC12Cu;
static constexpr uint32_t kDwc3Gusb2PhyCfg = 0xC200u;
static constexpr uint32_t kDwc3Gusb3PipeCtl = 0xC2C0u;
static constexpr uint32_t kDwc3Guctl3 = 0xC60Cu;

#if X1E_MACHINE_ASUS_VIVOBOOK_S15 && X1E_ASUS_TF_REDRIVER
// ASUS S5507QAD uses a PTN3222 eUSB2 redriver on usb_2_hsphy. Its active-low
// reset is TLMM GPIO7 and DTS gives it vdd3v3=vreg_l13b_3p0 and
// vdd1v8=vreg_l4b_1p8.  Linux's nxp,ptn3222 driver enables both rails and
// releases reset; firmware is not guaranteed to leave them on across a warm
// reboot.  Without rail votes + the reset pulse the TF reader's xHCI path
// repeatedly raises Host System Error and never reaches enumeration.
static constexpr uint64_t kAsusTfRedriverTlmmPhys = 0x0F100000ULL;
static constexpr uint32_t kAsusTfRedriverGpio = 7u;
static constexpr uint32_t kAsusTfRedriverTlmmSize = 0x00010000u;
static constexpr uint64_t kAsusUsbCmdDbPhys = 0x81C60000ULL;
static constexpr uint32_t kAsusUsbCmdDbSize = 0x00020000u;
static constexpr uint64_t kAsusUsbRscPhys = 0x17520000ULL;
static constexpr uint32_t kAsusUsbRscSize = 0x00010000u;
static constexpr uint32_t kAsusUsbRscTcsOff = 0x00000D00u;
static constexpr unsigned kAsusUsbRscTcs = 1u;

static inline uint32_t asusUsbMmioRead32(volatile uint32_t *base, uint32_t off)
{
    return base[off / 4u];
}

static inline void asusUsbMmioWrite32(volatile uint32_t *base, uint32_t off, uint32_t value)
{
    base[off / 4u] = value;
    __asm__ volatile("dsb sy" ::: "memory");
}

static volatile uint32_t *mapAsusUsbRegs(uint64_t phys, uint32_t size,
                                         IODirection direction, IOMemoryMap **outMap)
{
    *outMap = nullptr;
    IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(
        phys, size, direction);
    if (!md) return nullptr;
    IOMemoryMap *mapping = md->createMappingInTask(kernel_task, 0,
        kIOMapAnywhere | kIOMapInhibitCache);
    md->release();
    if (!mapping) return nullptr;
    *outMap = mapping;
    return reinterpret_cast<volatile uint32_t *>(mapping->getVirtualAddress());
}

static bool voteAsusTfRedriverRails()
{
    IOMemoryMap *dbMap = nullptr;
    IOMemoryMap *rscMap = nullptr;
    volatile uint32_t *dbRegs = mapAsusUsbRegs(
        kAsusUsbCmdDbPhys, kAsusUsbCmdDbSize, kIODirectionIn, &dbMap);
    volatile uint32_t *rsc = mapAsusUsbRegs(
        kAsusUsbRscPhys, kAsusUsbRscSize, kIODirectionInOut, &rscMap);
    if (!dbRegs || !rsc) {
        if (rscMap) rscMap->release();
        if (dbMap) dbMap->release();
        return false;
    }
    uint8_t *db = static_cast<uint8_t *>(IOMalloc(kAsusUsbCmdDbSize));
    if (!db) {
        rscMap->release();
        dbMap->release();
        return false;
    }
    for (uint32_t i = 0; i < kAsusUsbCmdDbSize; i += 4u) {
        const uint32_t word = asusUsbMmioRead32(dbRegs, i);
        memcpy(db + i, &word, sizeof(word));
    }

    const QcomRscLayout layout = qcom_rsc_layout(
        asusUsbMmioRead32(rsc, 0u));
    const uint32_t irqBit = 1u << kAsusUsbRscTcs;
    auto send = [&](uint32_t address, uint32_t value) -> bool {
        QcomRpmhWrite writes[24]{};
        const unsigned n = qcom_rpmh_active_request(
            &layout, kAsusUsbRscTcs, &address, &value, 1u, writes, 24u);
        if (!n) return false;
        const uint32_t irqEnable = asusUsbMmioRead32(rsc, kAsusUsbRscTcsOff);
        if (!(irqEnable & irqBit))
            asusUsbMmioWrite32(rsc, kAsusUsbRscTcsOff, irqEnable | irqBit);
        asusUsbMmioWrite32(rsc, kAsusUsbRscTcsOff + layout.irq_clear, irqBit);
        for (unsigned i = 0; i < n; ++i)
            asusUsbMmioWrite32(rsc, kAsusUsbRscTcsOff + writes[i].offset,
                               writes[i].value);
        bool done = false;
        for (unsigned i = 0; i < 200u && !done; ++i) {
            done = (asusUsbMmioRead32(rsc,
                kAsusUsbRscTcsOff + layout.irq_status) & irqBit) != 0u;
            if (!done) IODelay(500);
        }
        const unsigned m = qcom_rpmh_finish(
            &layout, kAsusUsbRscTcs, writes, 24u);
        for (unsigned i = 0; i < m; ++i)
            asusUsbMmioWrite32(rsc, kAsusUsbRscTcsOff + writes[i].offset,
                               writes[i].value);
        return done;
    };
    auto vote = [&](const char *name, uint32_t mv) -> bool {
        QcomRpmhResource res{};
        if (qcom_cmd_db_find(db, kAsusUsbCmdDbSize, name, &res) != 0 ||
            !res.address)
            return false;
        return send(res.address + 8u, 7u) &&   /* HPM */
               send(res.address + 0u, mv) &&   /* voltage mV */
               send(res.address + 4u, 1u);     /* enable */
    };

    bool ldob4 = false, ldob13 = false;
    {
        X1ERpmhLockGuard guard;
        ldob4  = vote("ldob4", 1800u);   /* vreg_l4b_1p8 */
        ldob13 = vote("ldob13", 3000u);  /* vreg_l13b_3p0 */
    }
    IOFree(db, kAsusUsbCmdDbSize);
    rscMap->release();
    dbMap->release();
    IOLog("[x1e-usb] ASUS TF PTN3222 rails: ldob4=%u (1800mV) ldob13=%u (3000mV)\n",
          ldob4 ? 1u : 0u, ldob13 ? 1u : 0u);
    return ldob4 && ldob13;
}

static bool releaseAsusTfRedriverReset()
{
    IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(
        kAsusTfRedriverTlmmPhys, kAsusTfRedriverTlmmSize, kIODirectionInOut);
    if (!md) {
        IOLog("[x1e-usb] ASUS TF PTN3222: TLMM map failed; leaving GPIO7 untouched\n");
        return false;
    }
    IOMemoryMap *mapping = md->createMappingInTask(kernel_task, 0,
                                                    kIOMapAnywhere | kIOMapInhibitCache);
    md->release();
    if (!mapping) {
        IOLog("[x1e-usb] ASUS TF PTN3222: TLMM map failed; leaving GPIO7 untouched\n");
        return false;
    }
    volatile uint32_t *tlmm =
        reinterpret_cast<volatile uint32_t *>(mapping->getVirtualAddress());
    const uint32_t off = kAsusTfRedriverGpio * 0x1000u;
    // DTS eusb5-reset-n-state: GPIO function (0), pull-up, 2 mA, output.
    // Keep the same configuration while pulsing active-low reset.
    const uint32_t oldCfg = tlmm[off / 4u];
    constexpr uint32_t cfgMask = (7u << 2) | 3u | (7u << 6) | (1u << 9);
    const uint32_t cfg = (oldCfg & ~cfgMask) | 3u | (1u << 9);
    tlmm[(off + 4u) / 4u] = 0u; // assert active-low reset
    tlmm[off / 4u] = cfg;
    __asm__ volatile("dsb sy" ::: "memory");
    IOSleep(10);
    tlmm[(off + 4u) / 4u] = 2u; // release reset and drive physical high
    __asm__ volatile("dsb sy" ::: "memory");
    IOSleep(10);
    const uint32_t cfgAfter = tlmm[off / 4u];
    const uint32_t ioAfter = tlmm[(off + 4u) / 4u];
    mapping->release();
    IOLog("[x1e-usb] ASUS TF PTN3222 reset GPIO7 released: cfg=%#x io=%#x out=%u\n",
          cfgAfter, ioAfter, (ioAfter >> 1) & 1u);
    return ((cfgAfter & cfgMask) == (cfg & cfgMask)) &&
           (ioAfter & 2u) != 0u;
}
#endif

static inline uint32_t mmioRead32(volatile uint32_t *base, uint32_t off)
{
    return base[off / 4u];
}

static inline void mmioWrite32(volatile uint32_t *base, uint32_t off, uint32_t val)
{
    base[off / 4u] = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

static inline void mmioWrite64HiLo(volatile uint32_t *base, uint32_t off, uint64_t val)
{
    base[(off + 4u) / 4u] = static_cast<uint32_t>(val >> 32);
    __asm__ volatile("dsb sy" ::: "memory");
    base[off / 4u] = static_cast<uint32_t>(val & 0xffffffffu);
    __asm__ volatile("dsb sy" ::: "memory");
}

// Quiesce and reset an xHCI controller before handing it to AppleUSBXHCI.
// A Linux reboot can leave a DWC3 controller in a state where AppleUSBXHCI::start waits
// forever (cold boot works because firmware has already reset it). Perform the standard
// halt + HCRST + CNR-clear sequence ourselves with bounded polling; a controller that
// cannot be made ready is skipped instead of hanging the whole boot.
static bool haltAndResetXhciForHandoff(volatile uint32_t *base, uint32_t capLen, const char *name)
{
    uint32_t cmd = mmioRead32(base, capLen + 0x00u);
    if (cmd & 1u) {
        mmioWrite32(base, capLen + 0x00u, cmd & ~1u);
        for (int i = 0; i < 50; i++) {
            if (mmioRead32(base, capLen + 0x04u) & 1u)
                break;
            IOSleep(1);
        }
    }
    uint32_t sts = mmioRead32(base, capLen + 0x04u);
    if (!(sts & 1u)) {
        IOLog("[x1e-usb]   %s halt timeout before HCRST: cmd=%#x sts=%#x\n",
              name, mmioRead32(base, capLen + 0x00u), sts);
        return false;
    }

    mmioWrite32(base, capLen + 0x00u, 2u); // USBCMD.HCRST
    bool hcrstCleared = false;
    for (int i = 0; i < 100; i++) {
        if (!(mmioRead32(base, capLen + 0x00u) & 2u)) {
            hcrstCleared = true;
            break;
        }
        IOSleep(1);
    }
    bool cnrCleared = false;
    for (int i = 0; i < 1000; i++) {
        if (!(mmioRead32(base, capLen + 0x04u) & (1u << 11))) {
            cnrCleared = true;
            break;
        }
        IOSleep(1);
    }
    IOLog("[x1e-usb]   %s halt+HCRST for handoff: hcrst=%d cnr=%d cmd=%#x sts=%#x\n",
          name, hcrstCleared ? 1 : 0, cnrCleared ? 1 : 0,
          mmioRead32(base, capLen + 0x00u), mmioRead32(base, capLen + 0x04u));
    if (!hcrstCleared || !cnrCleared)
        return false;
    IOSleep(1);
    return true;
}

struct XhciTrb {
    uint64_t param;
    uint32_t status;
    uint32_t control;
};
static_assert(sizeof(XhciTrb) == 16, "XhciTrb must be 16 bytes");

// Self-contained raw xHCI probe (HCRST -> No-Op -> Enable Slot -> Address Device -> GET_DESCRIPTOR(18))
// on a connected port to isolate whether 0xe00002ed comes from hardware/PHY/SMMU or AppleUSBXHCI config.
static void runRawXhciProbe(const X1EDwc3Desc &desc)
{
    IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(desc.phys, kXhciWindowBytes, kIODirectionInOut);
    if (!md) return;
    IOMemoryMap *map = md->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache);
    md->release();
    if (!map) return;

    volatile uint32_t *base = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    uint32_t capLen = mmioRead32(base, 0x00u) & 0xffu;
    uint32_t hcs1 = mmioRead32(base, 0x04u);
    uint32_t hcs2 = mmioRead32(base, 0x08u);
    uint32_t hcc1 = mmioRead32(base, 0x10u);
    uint32_t dbOff = mmioRead32(base, 0x14u) & ~3u;
    uint32_t rtsOff = mmioRead32(base, 0x18u) & ~0x1fu;
    uint32_t maxPorts = (hcs1 >> 24) & 0xffu;
    uint32_t csz = (hcc1 >> 2) & 1u;
    uint32_t ctxSize = csz ? 64u : 32u;
    uint32_t maxScratch = (((hcs2 >> 21) & 0x1fu) << 5) | ((hcs2 >> 27) & 0x1fu);

    IOLog("[x1e-usb-probe] %s: hcs1=%#x hcs2=%#x hcc1=%#x(AC64=%u CSZ=%u) dbOff=%#x rtsOff=%#x scratch=%u\n",
          desc.name, hcs1, hcs2, hcc1, hcc1 & 1u, csz, dbOff, rtsOff, maxScratch);

    // Allocate 64 KiB contiguous DMA pool (non-cacheable? Use normal WB RAM to test SMMU coherency!)
    IOBufferMemoryDescriptor *dma = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) | kIOMemoryPhysicallyContiguous,
        65536u, 0x0000000FFFFFF000ULL);
    if (!dma) { map->release(); return; }
    uint8_t *v = reinterpret_cast<uint8_t *>(dma->getBytesNoCopy());
    IOPhysicalAddress pa = dma->getPhysicalAddress();
    bzero(v, 65536u);

    // Layout inside 64 KiB DMA pool:
    // +0x0000: DCBAA (4 KiB)
    // +0x1000: Command Ring (4 KiB)
    // +0x2000: Event Ring (4 KiB)
    // +0x3000: ERST (64 B)
    // +0x4000: Output Device Context (4 KiB)
    // +0x5000: Input Context (4 KiB)
    // +0x6000: EP0 Transfer Ring (4 KiB)
    // +0x7000: Data Buffer (4 KiB)
    // +0x8000: Scratchpad Array (4 KiB) + Scratchpad Pages (+0x9000..+0xF000, up to 7 pages)
    uint64_t *dcbaa = reinterpret_cast<uint64_t *>(v + 0x0000);
    XhciTrb *cmdRing = reinterpret_cast<XhciTrb *>(v + 0x1000);
    XhciTrb *evtRing = reinterpret_cast<XhciTrb *>(v + 0x2000);
    uint64_t *erst = reinterpret_cast<uint64_t *>(v + 0x3000);
    uint8_t *inCtx = v + 0x5000;
    XhciTrb *ep0Ring = reinterpret_cast<XhciTrb *>(v + 0x6000);
    uint8_t *dataBuf = v + 0x7000;
    uint64_t *spArr = reinterpret_cast<uint64_t *>(v + 0x8000);

    if (maxScratch > 0 && maxScratch <= 7u) {
        for (uint32_t i = 0; i < maxScratch; i++)
            spArr[i] = pa + 0x9000u + i * 4096u;
        dcbaa[0] = pa + 0x8000u;
    }

    // Halt & HCRST
    mmioWrite32(base, capLen + 0x00u, 0u);
    for (int i = 0; i < 50 && !(mmioRead32(base, capLen + 0x04u) & 1u); i++) IOSleep(1);
    mmioWrite32(base, capLen + 0x00u, 2u); // HCRST
    for (int i = 0; i < 100 && (mmioRead32(base, capLen + 0x00u) & 2u); i++) IOSleep(1);
    for (int i = 0; i < 100 && (mmioRead32(base, capLen + 0x04u) & (1u << 11)); i++) IOSleep(1); // CNR

    // Program CONFIG, DCBAAP, CRCR, ERST
    mmioWrite32(base, capLen + 0x38u, 16u); // MaxSlotsEn = 16
    mmioWrite64HiLo(base, capLen + 0x30u, pa + 0x0000u); // DCBAAP
    mmioWrite64HiLo(base, capLen + 0x18u, (pa + 0x1000u) | 1ULL); // CRCR (RCS=1)

    erst[0] = pa + 0x2000u;
    erst[1] = 64ULL; // 64 TRBs
    uint32_t ir0 = rtsOff + 0x20u;
    mmioWrite32(base, ir0 + 0x08u, 1u); // ERSTSZ = 1
    mmioWrite64HiLo(base, ir0 + 0x18u, pa + 0x2000u); // ERDP
    mmioWrite64HiLo(base, ir0 + 0x10u, pa + 0x3000u); // ERSTBA
    mmioWrite32(base, ir0 + 0x00u, 2u); // IMAN.IE = 1

    // Start controller (RS=1)
    mmioWrite32(base, capLen + 0x00u, 1u);
    for (int i = 0; i < 50 && (mmioRead32(base, capLen + 0x04u) & 1u); i++) IOSleep(1);

    uint32_t cmdIdx = 0, evtIdx = 0, evtCycle = 1;
    auto waitEvent = [&](uint32_t wantType, XhciTrb *out, int timeoutMs) -> bool {
        for (int ms = 0; ms < timeoutMs; ms++) {
            for (int spin = 0; spin < 16; spin++) {
                volatile XhciTrb *e = &evtRing[evtIdx];
                uint32_t ctrl = e->control;
                if ((ctrl & 1u) != evtCycle) break;
                XhciTrb copy = { e->param, e->status, ctrl };
                evtIdx++;
                if (evtIdx >= 64u) { evtIdx = 0; evtCycle ^= 1u; }
                mmioWrite64HiLo(base, ir0 + 0x18u, (pa + 0x2000u + evtIdx * 16u) | (1ULL << 3));
                uint32_t type = (copy.control >> 10) & 0x3fu;
                uint32_t cc = (copy.status >> 24) & 0xffu;
                IOLog("[x1e-usb-probe]   evt type=%u cc=%u slot=%u ep=%u param=%#llx sts=%#x\n",
                      type, cc, (copy.control >> 24) & 0xffu, (copy.control >> 16) & 0x1fu,
                      (unsigned long long)copy.param, copy.status);
                if (type == wantType) { *out = copy; return true; }
            }
            IOSleep(1);
        }
        return false;
    };

    // 1. No-Op Command (type 23)
    cmdRing[cmdIdx++] = { 0, 0, (23u << 10) | 1u };
    __asm__ volatile("dsb sy" ::: "memory");
    mmioWrite32(base, dbOff, 0u);
    XhciTrb ev = {};
    bool ok = waitEvent(33u, &ev, 200);
    IOLog("[x1e-usb-probe] No-Op: %s (cc=%u)\n", ok ? "OK" : "TIMEOUT", (ev.status >> 24) & 0xffu);

    // HCRST returns DWC3-MP's four root ports to RxDetect. Power each root
    // port and reset whichever one sees the device (the ASUS disk may be on
    // USB2 port 1/2 or its paired SuperSpeed port 3/4).
    uint8_t resetTried[16] = {};
    uint32_t targetPort = 0, targetSpeed = 0;
    for (int ms = 0; ms < 1500; ms += 10) {
        uint32_t bestPort = 0, bestSpeed = 0;
        for (uint32_t p = 1; p <= maxPorts && p <= 16u; p++) {
            uint32_t pOff = capLen + 0x400u + (p - 1u) * 0x10u;
            uint32_t psc = mmioRead32(base, pOff);
            uint32_t rw = psc & 0x0E000200u;

            if (!(psc & (1u << 9))) {
                mmioWrite32(base, pOff, rw | (1u << 9)); // PP=1
                IOSleep(2);
                psc = mmioRead32(base, pOff);
                rw = psc & 0x0E000200u;
            }
            if (!(psc & 1u)) {
                continue;
            }
            if (psc & (1u << 17)) {
                mmioWrite32(base, pOff, rw | (1u << 17)); // clear CSC
                psc = mmioRead32(base, pOff);
                rw = psc & 0x0E000200u;
            }
            if (!(psc & 2u) && !resetTried[p - 1u]) {
                resetTried[p - 1u] = 1;
                mmioWrite32(base, pOff, rw | (1u << 4)); // PR=1
                for (int r = 0; r < 40; r++) {
                    psc = mmioRead32(base, pOff);
                    if (psc & 2u)
                        break;
                    IOSleep(5);
                }
                psc = mmioRead32(base, pOff);
                rw = psc & 0x0E000200u;
                mmioWrite32(base, pOff, rw | (1u << 17) | (1u << 21));
                IOLog("[x1e-usb-probe] port[%u] reset -> PORTSC=%#x (CCS=%u PED=%u SPD=%u PLS=%u)\n",
                      p, psc, psc & 1u, (psc >> 1) & 1u,
                      (psc >> 10) & 0xfu, (psc >> 5) & 0xfu);
            }
            if ((psc & 3u) == 3u) {
                uint32_t speed = (psc >> 10) & 0xfu;
                if (speed >= 1u && speed >= bestSpeed) {
                    bestPort = p;
                    bestSpeed = speed;
                }
            }
        }
        if (bestPort) {
            targetPort = bestPort;
            targetSpeed = bestSpeed;
            if (bestSpeed >= 4u)
                break;
        }
        IOSleep(10);
    }

    IOLog("[x1e-usb-probe] selected port[%u] speed=%u\n", targetPort, targetSpeed);

    if (ok && targetPort > 0) {
        // 2. Enable Slot (type 9)
        cmdRing[cmdIdx++] = { 0, 0, (9u << 10) | 1u };
        __asm__ volatile("dsb sy" ::: "memory");
        mmioWrite32(base, dbOff, 0u);
        if (waitEvent(33u, &ev, 200) && ((ev.status >> 24) & 0xffu) == 1u) {
            uint32_t slotId = (ev.control >> 24) & 0xffu;
            dcbaa[slotId] = pa + 0x4000u;

            // Build Input Context (ICC + Slot + EP0)
            uint32_t *icc = reinterpret_cast<uint32_t *>(inCtx);
            icc[1] = 0x3u; // Add Context Flags: Slot (bit 0) + EP0 (bit 1)
            uint32_t *slotCtx = reinterpret_cast<uint32_t *>(inCtx + ctxSize);
            slotCtx[0] = (1u << 27) | (targetSpeed << 20); // ContextEntries=1, Speed
            slotCtx[1] = (targetPort << 16);               // RootHubPortNumber
            uint32_t *ep0Ctx = reinterpret_cast<uint32_t *>(inCtx + 2u * ctxSize);
            uint32_t mps = (targetSpeed >= 4u) ? 512u : ((targetSpeed == 3u) ? 64u : 8u);
            ep0Ctx[1] = (3u << 1) | (4u << 3) | (mps << 16); // CErr=3, EPType=Control(4), MaxPacketSize
            ep0Ctx[2] = static_cast<uint32_t>((pa + 0x6000u) | 1u); // TR Dequeue Lo + DCS=1
            ep0Ctx[3] = static_cast<uint32_t>((pa + 0x6000u) >> 32);
            ep0Ctx[4] = 8u; // Average TRB Length

            // 3. Address Device (type 11, BSR=0)
            cmdRing[cmdIdx++] = { pa + 0x5000u, 0, (slotId << 24) | (11u << 10) | 1u };
            __asm__ volatile("dsb sy" ::: "memory");
            mmioWrite32(base, dbOff, 0u);
            if (waitEvent(33u, &ev, 1000) && ((ev.status >> 24) & 0xffu) == 1u) {
                // 4. GET_DESCRIPTOR (Device, 18 bytes) on EP0: Setup + Data(IN) + Status(OUT)
                // Setup packet: bmReqType=0x80, bReq=0x06, wValue=0x0100, wIndex=0, wLength=18
                uint64_t setupPkt = 0x0012000001000680ULL;
                ep0Ring[0] = { setupPkt, 8u, (3u << 16) | (2u << 10) | (1u << 6) | 1u }; // Setup Stage (TRT=3 IN, IDT=1)
                ep0Ring[1] = { pa + 0x7000u, 18u, (1u << 16) | (3u << 10) | 1u };        // Data Stage (DIR=IN)
                ep0Ring[2] = { 0, 0, (4u << 10) | (1u << 5) | 1u };                      // Status Stage (DIR=OUT, IOC=1)
                __asm__ volatile("dsb sy" ::: "memory");
                mmioWrite32(base, dbOff + slotId * 4u, 1u); // Ring Doorbell for EP0 (target=1)
                if (waitEvent(32u, &ev, 2000)) {
                    uint32_t cc = (ev.status >> 24) & 0xffu;
                    IOLog("[x1e-usb-probe] GET_DESCRIPTOR: cc=%u bytes=%02x %02x %02x %02x %02x %02x %02x %02x VID:PID=%04x:%04x\n",
                          cc, dataBuf[0], dataBuf[1], dataBuf[2], dataBuf[3], dataBuf[4], dataBuf[5], dataBuf[6], dataBuf[7],
                          (unsigned)(dataBuf[8] | (dataBuf[9] << 8)), (unsigned)(dataBuf[10] | (dataBuf[11] << 8)));
                } else {
                    IOLog("[x1e-usb-probe] GET_DESCRIPTOR: TIMEOUT!\n");
                }
            } else {
                IOLog("[x1e-usb-probe] Address Device failed: cc=%u\n", (ev.status >> 24) & 0xffu);
            }
        }
    }

    // Halt cleanly before handing over to AppleUSBXHCI
    mmioWrite32(base, capLen + 0x00u, 0u);
    for (int i = 0; i < 50 && !(mmioRead32(base, capLen + 0x04u) & 1u); i++) IOSleep(1);
    dma->release();
    map->release();
}

static uint64_t gXhciReads64 = 0;
static uint64_t gXhciWrites64 = 0;
static uint32_t gPortScWrLogCount = 0;
static volatile uint32_t gXhciStartState[8] = {}; // indexed by bus-number: 0 not called, 1 failed, 2 started
static volatile uint32_t gPortWrites[8][16] = {};
static volatile uint32_t gPortU3Blocked[8][16] = {};
static volatile uint32_t gPortLastOrig[8][16] = {};
static volatile uint32_t gPortLastWritten[8][16] = {};
static volatile uint32_t gIrqDelivered[8][3] = {};
static volatile uint32_t gMaxIntrsPatchLogs = 0;
static volatile uint32_t gGuardWakes[kControllerCount][16] = {};
static IOBufferMemoryDescriptor *gSmmuL1Table = nullptr;
static uint32_t gSmmuBank = ~0u;
static uint32_t gSmmuPages = 0;

// Diagnostic watchdog: if AppleUSBXHCI::start() for one controller never returns, dump the
// raw xHCI + DWC3 state a few times so the next p20 log shows where that controller stalled.
static void x1eUsbStartWatchdog(void *arg, wait_result_t)
{
    const uint32_t bus = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(arg));
    const X1EDwc3Desc *desc = nullptr;
    for (uint32_t i = 0; i < kControllerCount; i++) {
        if (kControllers[i].busNum == bus) {
            desc = &kControllers[i];
            break;
        }
    }
    if (!desc)
        return;
    for (int pass = 1; pass <= 10; pass++) {
        IOSleep(3000);
        if (__atomic_load_n(&gXhciStartState[bus], __ATOMIC_ACQUIRE) != 1u)
            return;
        IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(desc->phys, kDwc3ProbeBytes, kIODirectionInOut);
        if (!md)
            return;
        IOMemoryMap *map = md->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache);
        md->release();
        if (!map)
            return;
        volatile uint32_t *base = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
        const uint32_t capLen = mmioRead32(base, 0x00u) & 0xffu;
        const uint32_t rtsOff = mmioRead32(base, 0x18u) & ~0x1fu;
        uint32_t usbcmd = 0, usbsts = 0, crcrLo = 0, crcrHi = 0, dcbaapLo = 0, dcbaapHi = 0;
        uint32_t iman = 0, erstsz = 0, erdpLo = 0, erdpHi = 0, erstbaLo = 0, erstbaHi = 0;
        if (capLen >= 0x20u && capLen <= 0x100u && (capLen & 3u) == 0u) {
            usbcmd = mmioRead32(base, capLen + 0x00u);
            usbsts = mmioRead32(base, capLen + 0x04u);
            crcrLo = mmioRead32(base, capLen + 0x18u);
            crcrHi = mmioRead32(base, capLen + 0x1cu);
            dcbaapLo = mmioRead32(base, capLen + 0x30u);
            dcbaapHi = mmioRead32(base, capLen + 0x34u);
        }
        if (rtsOff >= 0x20u && rtsOff + 0x40u < kDwc3ProbeBytes) {
            const uint32_t ir = rtsOff + 0x20u;
            iman = mmioRead32(base, ir + 0x00u);
            erstsz = mmioRead32(base, ir + 0x08u);
            erstbaLo = mmioRead32(base, ir + 0x10u);
            erstbaHi = mmioRead32(base, ir + 0x14u);
            erdpLo = mmioRead32(base, ir + 0x18u);
            erdpHi = mmioRead32(base, ir + 0x1cu);
        }
        const uint32_t gctl = mmioRead32(base, kDwc3Gctl);
        const uint32_t gsts = mmioRead32(base, 0xC118u);
        const uint32_t snps = mmioRead32(base, kDwc3Gsnpsid);
        const uint32_t gver = mmioRead32(base, 0xC1A0u);
        const uint32_t guctl = mmioRead32(base, kDwc3Guctl);
        const uint32_t gusb2 = mmioRead32(base, kDwc3Gusb2PhyCfg);
        const uint32_t gusb3 = mmioRead32(base, kDwc3Gusb3PipeCtl);
        const uint32_t irq0 = bus < 8u ? __atomic_load_n(&gIrqDelivered[bus][0], __ATOMIC_RELAXED) : 0u;
        const uint32_t irq1 = bus < 8u ? __atomic_load_n(&gIrqDelivered[bus][1], __ATOMIC_RELAXED) : 0u;
        const uint32_t irq2 = bus < 8u ? __atomic_load_n(&gIrqDelivered[bus][2], __ATOMIC_RELAXED) : 0u;
        IOLog("[x1e-usb-diag] %s pass=%d usbcmd=%#x usbsts=%#x crcr=%#x:%#x dcbaap=%#x:%#x "
              "iman=%#x erstsz=%#x erstba=%#x:%#x erdp=%#x:%#x | gctl=%#x gsts=%#x snps=%#x gver=%#x "
              "guctl=%#x gusb2=%#x gusb3=%#x | irq=%u/%u/%u r64=%llu w64=%llu\n",
              desc->name, pass, usbcmd, usbsts, crcrHi, crcrLo, dcbaapHi, dcbaapLo,
              iman, erstsz, erstbaHi, erstbaLo, erdpHi, erdpLo,
              gctl, gsts, snps, gver, guctl, gusb2, gusb3, irq0, irq1, irq2,
              (unsigned long long)gXhciReads64, (unsigned long long)gXhciWrites64);
        map->release();
    }
}

static inline uint32_t x1ePatchHcsparams1ForApple(uint32_t value)
{
    const uint32_t supported = (value >> 8) & 0xffu;
    if (supported == 0u || supported >= 3u)
        return value;
    const uint32_t patched = (value & ~0xff00u) | (3u << 8);
    const uint32_t n = __atomic_fetch_add(&gMaxIntrsPatchLogs, 1u, __ATOMIC_RELAXED);
    if (n < 8u) {
        IOLog("[x1e-usb] virtualize HCSPARAMS1.MaxIntrs %u -> 3 (%#x -> %#x) for AppleUSBXHCI\n",
              supported, value, patched);
    }
    return patched;
}

// Permanent lightweight U3-resume guardian for every probed X1E80100 DWC3 controller:
// AppleUSBXHCIPort briefly suspends root ports to U3 (PLS=3) right after Address Device,
// and without Apple Type-C PM resources the port remains stuck in PLS=3.
//   - SuperSpeed ports: write LWS=1, PLS=0 (U0) directly
//   - USB2 ports: write LWS=1, PLS=15 (Resume), wait 20 ms, then LWS=1, PLS=0 (U0)
// PORTSC.SPD retains the negotiated speed while suspended, so this also works
// for the ASUS two-port DWC3-MP controller without assuming fixed port order.
#if X1E_USB4_HANDOFF && !X1E_USB4_PORT2
// Only the guardian advances the epoch. A busy root or a gap longer than
// three guardian intervals ends the current uninterrupted idle interval.
namespace p0Root
{
static uint64_t lastSample = 0;
static uint32_t epoch = 1, published = 0;
static void p0Idle(bool idle)
{
    const auto now = mach_absolute_time();
    uint64_t gap = 0;
    absolutetime_to_nanoseconds(now - __atomic_load_n(&lastSample, __ATOMIC_RELAXED), &gap);
    if ((!idle || gap > 15000000ULL) && __atomic_load_n(&published, __ATOMIC_RELAXED)) {
        __atomic_store_n(&published, 0u, __ATOMIC_RELEASE);
        if (epoch != UINT32_MAX)
            ++epoch;
    }
    __atomic_store_n(&lastSample, now, __ATOMIC_RELEASE);
    if (idle && epoch != UINT32_MAX)
        __atomic_store_n(&published, epoch, __ATOMIC_RELEASE);
}
} // namespace p0Root
#endif
static void usbU3GuardianThread(void *, wait_result_t)
{
    static constexpr uint32_t kMaxRootPorts = 16;
    IOMemoryMap *maps[kControllerCount] = {};
    volatile uint32_t *bases[kControllerCount] = {};
    uint32_t capLens[kControllerCount] = {};
    uint32_t maxPorts[kControllerCount] = {};
    uint32_t usb2ResumeCountdown[kControllerCount][kMaxRootPorts] = {};
    uint32_t wakeLogs = 0;
#if X1E_USB4_HANDOFF && !X1E_USB4_PORT2
    bool hasP0Pair = false;
#endif

    for (uint32_t i = 0; i < kControllerCount; i++) {
#if X1E_USB4_HANDOFF
        if (kControllers[i].busNum == gExcludedBus ||
            x1e_usb4::isBusReservedForUsb4(gUsb4PortMask, kControllers[i].busNum)) continue;
#endif
        IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(
            kControllers[i].phys, kXhciWindowBytes, kIODirectionInOut);
        if (!md) continue;
        IOMemoryMap *m = md->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache);
        md->release();
        if (!m) continue;
        maps[i] = m;
        bases[i] = reinterpret_cast<volatile uint32_t *>(m->getVirtualAddress());
        capLens[i] = mmioRead32(bases[i], 0x00u) & 0xffu;
        uint32_t hcs1 = mmioRead32(bases[i], 0x04u);
        maxPorts[i] = (hcs1 >> 24) & 0xffu;
        if (maxPorts[i] > kMaxRootPorts)
            maxPorts[i] = kMaxRootPorts;
#if X1E_USB4_HANDOFF && !X1E_USB4_PORT2
        if (kControllers[i].busNum == 2u && kControllers[i].phys == 0x0a600000ULL)
            hasP0Pair = capLens[i] == 0x20u && (mmioRead32(bases[i], 0x04u) >> 24) == 2u;
#endif
    }

    for (;;) {
        for (uint32_t i = 0; i < kControllerCount; i++) {
            volatile uint32_t *base = bases[i];
            if (!base || capLens[i] < 0x20u) continue;
            uint32_t cmd = mmioRead32(base, capLens[i] + 0x00u);
            if (!(cmd & 1u)) {
                for (uint32_t p = 0; p < maxPorts[i]; p++)
                    usb2ResumeCountdown[i][p] = 0;
#if X1E_USB4_HANDOFF && !X1E_USB4_PORT2
                if (hasP0Pair && kControllers[i].busNum == 2u) p0Root::p0Idle(false);
#endif
                continue; // controller halted / resetting
            }

#if X1E_USB4_HANDOFF && !X1E_USB4_PORT2
            if (hasP0Pair && kControllers[i].busNum == 2u && maxPorts[i] >= 2u) {
                const uint32_t p1 = mmioRead32(base, capLens[i] + 0x400u);
                const uint32_t p2 = mmioRead32(base, capLens[i] + 0x410u);
                p0Root::p0Idle(p1 == 0x0e0002a0u && p2 == 0x0e0002a0u);
            }
#endif

            for (uint32_t p = 0; p < maxPorts[i]; p++) {
                uint32_t pOff = capLens[i] + 0x400u + p * 0x10u;
                uint32_t psc = mmioRead32(base, pOff);
                uint32_t pls = (psc >> 5) & 0xfu;
                uint32_t speed = (psc >> 10) & 0xfu;

                if ((psc & 3u) != 3u) {
                    usb2ResumeCountdown[i][p] = 0;
                    continue;
                }

                if (usb2ResumeCountdown[i][p] > 0) {
                    if (--usb2ResumeCountdown[i][p] == 0 && pls == 15u) {
                        uint32_t wr0 = (psc & 0x0E000200u) | (1u << 16); // LWS=1, PLS=0 (U0)
                        mmioWrite32(base, pOff, wr0);
                        __atomic_fetch_add(&gGuardWakes[i][p], 1u, __ATOMIC_RELAXED);
                        if (wakeLogs < 24u) {
                            wakeLogs++;
                            IOLog("[x1e-usb] U3-WAKE %s port[%u](USB2) -> U0 (after=%#x)\n",
                                  kControllers[i].name, p + 1u, mmioRead32(base, pOff));
                        }
                    }
                    continue;
                }

                if (pls != 3u)
                    continue;

                if (speed >= 4u) {
                    uint32_t wr0 = (psc & 0x0E000200u) | (1u << 16);
                    mmioWrite32(base, pOff, wr0);
                    __atomic_fetch_add(&gGuardWakes[i][p], 1u, __ATOMIC_RELAXED);
                    if (wakeLogs < 24u) {
                        wakeLogs++;
                        IOLog("[x1e-usb] U3-WAKE %s port[%u](USB3) PLS=3 -> U0 (after=%#x)\n",
                              kControllers[i].name, p + 1u, mmioRead32(base, pOff));
                    }
                } else {
                    uint32_t wr15 = (psc & 0x0E000200u) | (1u << 16) | (15u << 5);
                    mmioWrite32(base, pOff, wr15);
                    __atomic_fetch_add(&gGuardWakes[i][p], 1u, __ATOMIC_RELAXED);
                    usb2ResumeCountdown[i][p] = 4u; // 4 * 5ms = 20ms USB2 resume
                    if (wakeLogs < 24u) {
                        wakeLogs++;
                        IOLog("[x1e-usb] U3-WAKE %s port[%u](USB2) PLS=3 -> Resume(15)\n",
                              kControllers[i].name, p + 1u);
                    }
                }
            }
        }
        IOSleep(5);
    }
}

static void cleanCacheRange(const void *addr, size_t len)
{
    uintptr_t p = reinterpret_cast<uintptr_t>(addr) & ~63UL;
    uintptr_t end = reinterpret_cast<uintptr_t>(addr) + len;
    for (; p < end; p += 64u)
        __asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

// Configure ONE shared Stage-1 identity-mapped Write-Back Inner-Shareable Context Bank
// on X1E80100 APPS SMMU (0x15000000) and route USB SIDs (0x14a0, 0x1420, 0x1460) to it.
// Architecture follows SmmuIdentity.h (BSD-2-Clause-Patent): AppleUSBXHCI performs no CPU
// cache maintenance, whereas an SMMU bypass bank leaves Qualcomm DWC3 DMA non-coherent.
static bool setupUsbSmmuCoherency(const uint16_t *sids, uint32_t numSids)
{
    IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(kAppsSmmuPhys, kAppsSmmuBytes, kIODirectionInOut);
    if (!md) {
        IOLog("[x1e-usb] SMMU: IOMemoryDescriptor failed\n");
        return false;
    }
    IOMemoryMap *map = md->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache);
    md->release();
    if (!map) {
        IOLog("[x1e-usb] SMMU: map 0x15000000 failed\n");
        return false;
    }
    volatile uint32_t *smmu = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    uint32_t scr0 = mmioRead32(smmu, 0x00u);
    uint32_t idr0 = mmioRead32(smmu, 0x20u);
    uint32_t idr1 = mmioRead32(smmu, 0x24u);
    uint32_t idr2 = mmioRead32(smmu, 0x28u);
    uint32_t groups = idr0 & 0xffu;
    uint32_t banks = idr1 & 0xffu;
    uint32_t pages = 1u << (((idr1 >> 28) & 7u) + 1u);
    uint32_t pageSize = (idr1 & (1u << 31)) ? 65536u : 4096u;
    IOLog("[x1e-usb] SMMU @ 0x15000000: SCR0=%#x IDR0=%#x IDR1=%#x IDR2=%#x groups=%u banks=%u pages=%u pgSz=%u\n",
          scr0, idr0, idr1, idr2, groups, banks, pages, pageSize);

    if (!(idr0 & (1u << 30)) || !(idr2 & (1u << 12)) || groups == 0 || groups > 128 || banks < 2 || banks > 128 ||
        (uint64_t)(pages + banks) * pageSize > kAppsSmmuBytes) {
        IOLog("[x1e-usb] SMMU: unsupported geometry, skipping\n");
        map->release();
        return false;
    }

    // Track already-used Context Banks from active SMR/S2CR entries
    uint64_t usedBanks[2] = { 0, 0 };
    for (uint32_t i = 0; i < groups; i++) {
        uint32_t smr = mmioRead32(smmu, 0x800u + 4u * i);
        uint32_t s2cr = mmioRead32(smmu, 0xC00u + 4u * i);
        if (!(smr & 0x80000000u))
            continue;
        if ((s2cr & 0x30000u) == 0u) {
            uint32_t b = s2cr & 0xffu;
            if (b < banks)
                usedBanks[b / 64u] |= (1ULL << (b % 64u));
        }
    }

    // Pick one unused Context Bank scanning downward from banks - 1
    uint32_t bank = ~0u;
    for (int b = (int)banks - 1; b >= 1; b--) {
        if ((usedBanks[b / 64] >> (b % 64)) & 1ULL)
            continue;
        uint32_t cbOff = (pages + (uint32_t)b) * pageSize;
        if (mmioRead32(smmu, cbOff + 0x00u) & 1u) // SCTLR.M already enabled
            continue;
        bank = (uint32_t)b;
        break;
    }
    if (bank == ~0u) {
        IOLog("[x1e-usb] SMMU: no free Context Bank found\n");
        map->release();
        return false;
    }

    // Allocate 4 KiB-aligned Stage-1 L1 page table: 64 x 1 GiB WB-IS blocks covering 0..64 GiB
    if (!gSmmuL1Table) {
        gSmmuL1Table = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) | kIOMemoryPhysicallyContiguous, 4096u, 0x0000000FFFFFF000ULL);
        if (!gSmmuL1Table) {
            IOLog("[x1e-usb] SMMU: L1 page table allocation failed\n");
            map->release();
            return false;
        }
        uint64_t *l1 = reinterpret_cast<uint64_t *>(gSmmuL1Table->getBytesNoCopy());
        bzero(l1, 4096u);
        for (uint64_t gib = 0; gib < 64ULL; gib++) {
            // 1 GiB L1 Block: AttrIndx=0 (MAIR0=0xFF WB-RWA), AP=RW (01), SH=IS (11), AF=1, Block (01) -> 0x741
            l1[gib] = (gib << 30) | 0x741ULL;
        }
        cleanCacheRange(l1, 4096u);
    }
    IOPhysicalAddress tablePa = gSmmuL1Table->getPhysicalAddress();
    uint32_t cbOff = (pages + bank) * pageSize;
    uint32_t asid = bank & 0xffu;

    // Configure Context Bank `bank` for AArch64 Stage-1 36-bit (64 GiB) WB-IS identity mapping
    mmioWrite32(smmu, 0x1800u + 4u * bank, 1u);                // CBA2R: VA64=1
    mmioWrite32(smmu, 0x1000u + 4u * bank, 0x0001F300u);       // CBAR: Stage-1 + S2 bypass
    mmioWrite32(smmu, cbOff + 0x00u, 0u);                      // SCTLR = 0 while configuring
    mmioWrite32(smmu, cbOff + 0x38u, 0x000000FFu);             // MAIR0[0] = 0xFF (Normal Outer/Inner WB-RWA)
    mmioWrite32(smmu, cbOff + 0x3Cu, 0u);                      // MAIR1 = 0
    mmioWrite32(smmu, cbOff + 0x10u, 0x00038001u);             // TCR2: PASIZE=36-bit, AS=1, SEP=111
    mmioWrite32(smmu, cbOff + 0x30u, 0x0080351Cu);             // TCR: T0SZ=28 (64 GiB), WB-RWA, IS, 4K, EPD1=1
    mmioWrite32(smmu, cbOff + 0x20u, (uint32_t)(tablePa & 0xffffffffu));
    mmioWrite32(smmu, cbOff + 0x24u, (uint32_t)(tablePa >> 32) | (asid << 16));
    mmioWrite32(smmu, cbOff + 0x28u, 0u);
    mmioWrite32(smmu, cbOff + 0x2Cu, asid << 16);
    mmioWrite32(smmu, cbOff + 0x34u, 0u);                      // CONTEXTIDR = 0
    mmioWrite32(smmu, cbOff + 0x58u, 0xFFFFFFFFu);             // Clear FSR
    mmioWrite32(smmu, cbOff + 0x618u, 0xFFFFFFFFu);            // TLBIALL
    mmioWrite32(smmu, cbOff + 0x7F0u, 0xFFFFFFFFu);            // TLBSYNC
    for (int i = 0; i < 1000 && (mmioRead32(smmu, cbOff + 0x7F4u) & 1u); i++)
        IODelay(1);
    mmioWrite32(smmu, cbOff + 0x00u, 0x00001027u);             // SCTLR: M=1, TRE=1, AFE=1, CFRE=1
    IOLog("[x1e-usb] SMMU: CB[%u] enabled (tablePa=%#llx SCTLR=%#x FSR=%#x)\n",
          bank, (unsigned long long)tablePa, mmioRead32(smmu, cbOff + 0x00u), mmioRead32(smmu, cbOff + 0x58u));

    // Route each USB SID into CB[bank]
    uint32_t routed = 0;
    for (uint32_t s = 0; s < numSids; s++) {
        uint16_t sid = sids[s];
        uint32_t slot = ~0u;
        uint32_t freeSlot = ~0u;
        for (uint32_t i = 0; i < groups; i++) {
            uint32_t smr = mmioRead32(smmu, 0x800u + 4u * i);
            if (!(smr & 0x80000000u)) {
                if (freeSlot == ~0u) freeSlot = i;
                continue;
            }
            uint16_t id = (uint16_t)(smr & 0x7fffu);
            uint16_t mask = (uint16_t)((smr >> 16) & 0x7fffu);
            if (((id ^ sid) & (uint16_t)~mask) == 0u) {
                slot = i;
                break;
            }
        }
        if (slot == ~0u) slot = freeSlot;
        if (slot == ~0u) {
            IOLog("[x1e-usb] SMMU: no SMR slot for SID %#x\n", sid);
            continue;
        }
        uint32_t oldSmr = mmioRead32(smmu, 0x800u + 4u * slot);
        uint32_t oldS2cr = mmioRead32(smmu, 0xC00u + 4u * slot);
        mmioWrite32(smmu, 0xC00u + 4u * slot, bank & 0xffu);               // S2CR: TYPE=0 (Translation), CBNDX=bank
        mmioWrite32(smmu, 0x800u + 4u * slot, 0x80000000u | (uint32_t)sid); // SMR: VALID=1, MASK=0, ID=sid
        IOLog("[x1e-usb] SMMU: SID %#x -> slot[%u] CB[%u] (old SMR=%#x S2CR=%#x -> new SMR=%#x S2CR=%#x)\n",
              sid, slot, bank, oldSmr, oldS2cr,
              mmioRead32(smmu, 0x800u + 4u * slot), mmioRead32(smmu, 0xC00u + 4u * slot));
        routed++;
    }

    // Global TLB invalidate after SMR/S2CR updates (ARM SMMUv2 GR0: 0x68=TLBIALLNSNH, 0x70=TLBGSYNC, 0x74=TLBGSTATUS)
    mmioWrite32(smmu, 0x68u, 0xFFFFFFFFu); // TLBIALLNSNH
    mmioWrite32(smmu, 0x70u, 0xFFFFFFFFu); // TLBGSYNC
    for (int i = 0; i < 1000 && (mmioRead32(smmu, 0x74u) & 1u); i++)
        IODelay(1);

    gSmmuBank = bank;
    gSmmuPages = pages;
    map->release();
    return routed > 0;
}

} // namespace

// ---------------------------------------------------------------------------
// X1EUsbXhciNub: minimal IOService provider for AppleUSBXHCI
// ---------------------------------------------------------------------------
class X1EUsbXhciNub : public IOService {
    OSDeclareDefaultStructors(X1EUsbXhciNub)

public:
    bool initWithController(const X1EDwc3Desc &desc);
    void free() override;

    IOReturn getInterruptType(int source, int *interruptType) override;
    IOReturn registerInterrupt(int source, OSObject *target, IOInterruptAction handler, void *refCon) override;
    IOReturn unregisterInterrupt(int source) override;
    IOReturn enableInterrupt(int source) override;
    IOReturn disableInterrupt(int source) override;

private:
    static void pollThreadEntry(void *arg, wait_result_t);
    void pollLoop();

    static constexpr int kMaxIrqSources = 4;
    static constexpr uint32_t kIrqEnabled = 1u;
    static constexpr uint32_t kIrqBlocked = 2u;
    static constexpr uint32_t kIrqTeardown = 4u;
    struct IrqSlot {
        OSObject *target = nullptr;
        IOInterruptAction handler = nullptr;
        void *refCon = nullptr;
        volatile uint32_t state = 0;
        volatile uint32_t inFlight = 0;
        volatile uint32_t logCount = 0;
    };
    IrqSlot fIrq[kMaxIrqSources];
    volatile uint32_t fStopping = 0;
    volatile uint32_t fThreadRunning = 0;
    uint32_t fBusNum = 0;
    IOPhysicalAddress fPhys = 0;
};
OSDefineMetaClassAndStructors(X1EUsbXhciNub, IOService)

bool X1EUsbXhciNub::initWithController(const X1EDwc3Desc &desc)
{
    if (!IOService::init())
        return false;
    fBusNum = desc.busNum;
    fPhys = desc.phys;
    IODeviceMemory *mem = IODeviceMemory::withRange(desc.phys, kXhciWindowBytes);
    if (!mem)
        return false;
    const OSObject *obj = mem;
    OSArray *arr = OSArray::withObjects(&obj, 1);
    mem->release();
    if (!arr)
        return false;
    setDeviceMemory(arr);
    arr->release();

    setName(desc.name);
    OSNumber *busNumber = OSNumber::withNumber(desc.busNum, 32);
    if (busNumber) {
        setProperty("bus-number", busNumber);
        busNumber->release();
    }
    setProperty("x1e-dwc3-phys", desc.phys, 64);
    uint8_t builtIn = 1;
    setProperty("built-in", &builtIn, sizeof(builtIn));
    return true;
}

void X1EUsbXhciNub::free()
{
    __atomic_store_n(&fStopping, 1u, __ATOMIC_RELEASE);
    for (int s = 0; s < kMaxIrqSources; s++)
        __atomic_store_n(&fIrq[s].state, kIrqBlocked | kIrqTeardown, __ATOMIC_SEQ_CST);
    for (int i = 0; i < 200 && __atomic_load_n(&fThreadRunning, __ATOMIC_ACQUIRE); i++)
        IOSleep(1);
    IOService::free();
}

IOReturn X1EUsbXhciNub::getInterruptType(int source, int *interruptType)
{
    // Expose 3 PCI-Messaged (MSI) edge-triggered interrupt sources (IR[0]=primary, IR[1]=io, IR[2]=isoch)
    // so AppleUSBXHCI binds ioFilterInterrupt/ioInterrupt directly to source 1 instead of stalling IR[1]
    // until the 2.048 s MFINDEX Wrap event fires on IR[0].
    if (source < 0 || source >= 3 || !interruptType)
        return kIOReturnNoInterrupt;
    *interruptType = 0x00010000; // kIOInterruptTypePCIMessaged | kIOInterruptTypeEdge
    return kIOReturnSuccess;
}

IOReturn X1EUsbXhciNub::registerInterrupt(int source, OSObject *target, IOInterruptAction handler, void *refCon)
{
    if (source < 0 || source >= 3 || !handler)
        return kIOReturnNoInterrupt;
    IrqSlot &slot = fIrq[source];
    if (__atomic_load_n(&slot.handler, __ATOMIC_ACQUIRE))
        return kIOReturnNoResources;
    slot.target = target;
    slot.refCon = refCon;
    /* Apple's family unregisters and re-registers source 0 during start/recovery. Clear the
     * blocked bit on registration and keep delivery disabled until enableInterrupt. */
    __atomic_store_n(&slot.state, 0u, __ATOMIC_SEQ_CST);
    __atomic_store_n(&slot.handler, handler, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);

    if (!__atomic_load_n(&fThreadRunning, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&fStopping, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&fThreadRunning, 1u, __ATOMIC_RELEASE);
        retain();
        thread_t th = THREAD_NULL;
        if (kernel_thread_start(pollThreadEntry, this, &th) == KERN_SUCCESS) {
            thread_deallocate(th);
        } else {
            __atomic_store_n(&fThreadRunning, 0u, __ATOMIC_RELEASE);
            release();
            __atomic_store_n(&slot.handler, (IOInterruptAction)nullptr, __ATOMIC_RELEASE);
            return kIOReturnNoResources;
        }
    }
    const uint32_t reopenCount = __atomic_add_fetch(
        &slot.logCount, 1u, __ATOMIC_RELAXED);
    if (reopenCount <= 3u || (reopenCount % 100u) == 0u) {
        IOLog("[x1e-usb] %s: interrupt %d registered (MSI 1 ms polled, reopen=%u)\n",
              getName(), source, reopenCount);
    }
    return kIOReturnSuccess;
}

IOReturn X1EUsbXhciNub::unregisterInterrupt(int source)
{
    if (source < 0 || source >= kMaxIrqSources)
        return kIOReturnNoInterrupt;
    IrqSlot &slot = fIrq[source];
    __atomic_fetch_or(&slot.state, kIrqBlocked, __ATOMIC_SEQ_CST);
    __atomic_fetch_and(&slot.state, ~kIrqEnabled, __ATOMIC_SEQ_CST);
    /* Drain any handler already running in the poll thread before clearing the published
     * callback. A timeout leaves the source blocked and handler intact. */
    bool drained = false;
    for (int i = 0; i < 1000; i++) {
        if (__atomic_load_n(&slot.inFlight, __ATOMIC_SEQ_CST) == 0u) {
            drained = true;
            break;
        }
        IOSleep(1);
    }
    if (!drained)
        return kIOReturnBusy;
    __atomic_store_n(&slot.handler, (IOInterruptAction)nullptr, __ATOMIC_RELEASE);
    slot.target = nullptr;
    slot.refCon = nullptr;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return kIOReturnSuccess;
}

IOReturn X1EUsbXhciNub::enableInterrupt(int source)
{
    if (source < 0 || source >= kMaxIrqSources)
        return kIOReturnNoInterrupt;
    IrqSlot &slot = fIrq[source];
    if (!__atomic_load_n(&slot.handler, __ATOMIC_ACQUIRE))
        return kIOReturnNoInterrupt;
    uint32_t state = __atomic_load_n(&slot.state, __ATOMIC_SEQ_CST);
    for (;;) {
        if (state & (kIrqBlocked | kIrqTeardown))
            return kIOReturnNotReady;
        if (__atomic_compare_exchange_n(&slot.state, &state, state | kIrqEnabled, false,
                                        __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            return kIOReturnSuccess;
    }
}

IOReturn X1EUsbXhciNub::disableInterrupt(int source)
{
    if (source < 0 || source >= kMaxIrqSources)
        return kIOReturnNoInterrupt;
    __atomic_fetch_and(&fIrq[source].state, ~kIrqEnabled, __ATOMIC_SEQ_CST);
    return kIOReturnSuccess;
}

void X1EUsbXhciNub::pollThreadEntry(void *arg, wait_result_t)
{
    X1EUsbXhciNub *self = static_cast<X1EUsbXhciNub *>(arg);
    self->pollLoop();
    __atomic_store_n(&self->fThreadRunning, 0u, __ATOMIC_RELEASE);
    self->release();
}

void X1EUsbXhciNub::pollLoop()
{
    IOMemoryMap *map = nullptr;
    volatile uint32_t *base = nullptr;
    uint32_t rtsOff = 0;
    uint32_t hardwareInterrupters = 0;
    auto *rx = usbRx::lookup(fBusNum, fPhys);
    bool observeRx = rx && __atomic_load_n(&rx->state, __ATOMIC_ACQUIRE) == 8u;
    if (fPhys) {
        if (IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(fPhys,
                observeRx ? kDwc3ProbeBytes : kXhciWindowBytes, kIODirectionInOut)) {
            map = md->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache);
            md->release();
            if (map) {
                base = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
                rtsOff = mmioRead32(base, 0x18u) & ~0x1fu;
                hardwareInterrupters = (mmioRead32(base, 0x04u) >> 8) & 0xffu;
            }
        }
    }

    usbPoll::Window pollWindow{};
    const bool pollCapable = rx && base && rtsOff >= 0x20u &&
                             rtsOff <= kXhciWindowBytes - 0x80u;
    while (!__atomic_load_n(&fStopping, __ATOMIC_ACQUIRE)) {
        bool deliveredPendingIo = false;
        uint32_t pendingSources = 0x7u;
        uint32_t pendingIman[3] = {0u, 0u, 0u};
        bool singlePending = false;
        if (base && rtsOff >= 0x20u) {
            pendingSources = 0;
            if (hardwareInterrupters < 3u) {
                /*
                 * The TF DWC3 controller implements one hardware interrupter,
                 * while AppleUSBXHCI requires at least three software event
                 * sources.  Its IO event handler is attached to source 1.
                 * Reading nonexistent interrupter 1/2 registers returned zero
                 * and starved that handler forever.  Fan source 0's pending
                 * state out to all three virtual sources instead.
                 */
                const uint32_t irBase = rtsOff + 0x20u;
                const uint32_t iman = mmioRead32(base, irBase);
                const uint32_t erdpLo = mmioRead32(base, irBase + 0x18u);
                pendingIman[0] = iman;
                if ((iman & 1u) || (erdpLo & 8u)) {
                    singlePending = true;
                    pendingSources = 0x7u;
                }
            } else {
                for (uint32_t s = 0; s < 3u; ++s) {
                    const uint32_t irBase = rtsOff + 0x20u + s * 0x20u;
                    const uint32_t iman = mmioRead32(base, irBase);
                    const uint32_t erdpLo = mmioRead32(base, irBase + 0x18u);
                    pendingIman[s] = iman;
                    if ((iman & 1u) || (erdpLo & 8u))
                        pendingSources |= (1u << s);
                }
            }
        }
        if (observeRx && base && rtsOff >= 0x20u) {
            const uint32_t source1Iman = hardwareInterrupters < 3u ? pendingIman[0] : pendingIman[1];
            if ((source1Iman & 1u) && !(mmioRead32(base, 0x24u) & 1u)) {
                __atomic_store_n(&rx->live, mmioRead32(base, 0xc10cu), __ATOMIC_RELEASE);
                observeRx = false;
            }
        }
        /* Do not acknowledge/clear a controller's pending interrupt while every handler for
         * it is disabled/unregistered: AppleUSBXHCI unregisters and re-registers its interrupt
         * sources during start()/recovery, and consuming IP in that window loses the event
         * completion it is waiting for. Leave IP latched until an enabled handler can run. */
        bool willDeliver = false;
        for (int s = 0; s < 3; s++) {
            if ((pendingSources & (1u << s)) == 0u)
                continue;
            IrqSlot &slot = fIrq[s];
            if ((__atomic_load_n(&slot.state, __ATOMIC_SEQ_CST) & kIrqEnabled) &&
                __atomic_load_n(&slot.handler, __ATOMIC_ACQUIRE)) {
                willDeliver = true;
                break;
            }
        }
        if (!willDeliver) {
            IOSleep(1);
            continue;
        }
        if (base && rtsOff >= 0x20u) {
            if (hardwareInterrupters < 3u) {
                if (singlePending && (pendingIman[0] & 1u))
                    mmioWrite32(base, rtsOff + 0x20u, pendingIman[0] | 1u);
            } else {
                for (uint32_t s = 0; s < 3u; ++s) {
                    if ((pendingSources & (1u << s)) && (pendingIman[s] & 1u))
                        mmioWrite32(base, rtsOff + 0x20u + s * 0x20u, pendingIman[s] | 1u);
                }
            }
        }
        for (int s = 0; s < 3; s++) {
            if ((pendingSources & (1u << s)) == 0u)
                continue;
            IrqSlot &slot = fIrq[s];
            if (!(__atomic_load_n(&slot.state, __ATOMIC_SEQ_CST) & kIrqEnabled))
                continue;
            __atomic_add_fetch(&slot.inFlight, 1u, __ATOMIC_SEQ_CST);
            IOInterruptAction fn = nullptr;
            if (__atomic_load_n(&slot.state, __ATOMIC_SEQ_CST) & kIrqEnabled)
                fn = __atomic_load_n(&slot.handler, __ATOMIC_ACQUIRE);
            if (fn) {
                OSObject *tgt = slot.target;
                void *ref = slot.refCon;
                if (fBusNum < 8u)
                    __atomic_fetch_add(&gIrqDelivered[fBusNum][s], 1u, __ATOMIC_RELAXED);
                boolean_t prev = ml_set_interrupts_enabled(FALSE);
                fn(tgt, ref, this, s);
                ml_set_interrupts_enabled(prev);
                const uint32_t sourceIman = hardwareInterrupters < 3u ? pendingIman[0] : pendingIman[s];
                if (s == 1 && (sourceIman & 1u))
                    deliveredPendingIo = true;
            }
            __atomic_sub_fetch(&slot.inFlight, 1u, __ATOMIC_SEQ_CST);
        }
        const bool eligible = pollCapable &&
            __atomic_load_n(&rx->state, __ATOMIC_ACQUIRE) == 8u &&
            __atomic_load_n(&rx->live, __ATOMIC_ACQUIRE) == usbRx::newRx &&
            (__atomic_load_n(&fIrq[1].state, __ATOMIC_SEQ_CST) & kIrqEnabled) &&
            !__atomic_load_n(&fStopping, __ATOMIC_ACQUIRE);
        pollWindow.rest(eligible, deliveredPendingIo);
    }

    if (map)
        map->release();
}

// ---------------------------------------------------------------------------
// X1EUsbXhci: minimal AppleUSBXHCI subclass (3 virtual overrides)
// ---------------------------------------------------------------------------
static uint32_t usbProperty(IOService *object, const char *key)
{
    OSObject *value = object->copyProperty(key);
    OSNumber *number = OSDynamicCast(OSNumber, value);
    const uint32_t result = number ? number->unsigned32BitValue() : 0u;
    OSSafeReleaseNULL(value);
    return result;
}

static bool displayHub(IOService *service)
{
    return usbProperty(service, "idVendor") == 0x1a86u && usbProperty(service, "idProduct") == 0x8091u;
}

static constexpr char kExternalTouchUUID[] = "44726F69-6456-4D00-0000-000001010125";

static bool displayTouchPublished(void *, void *, IOService *service, IONotifier *)
{
    auto *shared = x1ePlatformShared();
    if (!shared || !__atomic_load_n(&shared->displayTouchMode, __ATOMIC_ACQUIRE)) return true;
    if (displayHub(service)) {
        const uint32_t location = usbProperty(service, "locationID");
        const uint32_t bus = location >> 24;
        if ((location & 0xffffffu) == 0x100000u && bus >= 1 && bus <= 3)
            __atomic_fetch_or(&shared->displayHubSeen, 1u << (bus - 1u), __ATOMIC_RELEASE);
        return true;
    }
    bool touch = false;
    for (IOService *node = service; node; node = node->getProvider()) {
        if (usbProperty(node, "idVendor") == 0x32d7u && usbProperty(node, "idProduct") == 0x10u)
            touch = true;
        if (!touch || !displayHub(node)) continue;
        const uint32_t page = usbProperty(service, "PrimaryUsagePage");
        const uint32_t usage = usbProperty(service, "PrimaryUsage");
        if (page == 13u && usage == 4u) {
            service->setProperty("displayUUID", kExternalTouchUUID);
            service->setProperty("DisplayIntegrated", kOSBooleanTrue);
            service->setProperty("DigitizerCollectionDispatch", kOSBooleanTrue);
        }
        IOLog("X1EUsbTouch: %s page=%u usage=%u bound=%u\n", service->getName(), page, usage,
              page == 13u && usage == 4u ? 1u : 0u);
        break;
    }
    return true;
}

#include "X1EHubResume.hpp"

class X1EUsbTouchDevice : public IOUSBHostDevice {
    OSDeclareDefaultStructors(X1EUsbTouchDevice)

public:
    static IOUSBHostDevice *create(AppleUSBXHCI *controller, unsigned int speed, unsigned short address)
    {
        auto *device = OSTypeAlloc(X1EUsbTouchDevice);
        if (device && !device->initWithController(reinterpret_cast<AppleUSBHostController *>(controller), speed, address))
            OSSafeReleaseNULL(device);
        return device;
    }

    IOReturn setConfiguration(uint8_t value, bool matchInterfaces) override
    {
        const IOReturn status = IOUSBHostDevice::setConfiguration(value, matchInterfaces);
        const auto *shared = x1ePlatformShared();
        if (!status && value == 1 && shared && __atomic_load_n(&shared->displayTouchMode, __ATOMIC_ACQUIRE) &&
            usbProperty(this, "idVendor") == 0x32d7u && usbProperty(this, "idProduct") == 0x10u &&
            isMonitorPort()) {
            const bool ready = enableMultitouch();
            setProperty("X1EUsbTouchMultitouch", ready);
            IOLog("X1EUsbTouch: mode 2 confirmed=%u\n", unsigned(ready));
        }
        return status;
    }

    bool enableMultitouch()
    {
        uint8_t contacts[2] = {}, mode[3] = {};
        if (!feature(false, 0x11, contacts, 2) || contacts[1] != 10 ||
            !feature(false, 0x13, mode, 3)) return false;
        if (mode[1] == 2) return true;
        if (mode[1] != 0) return false;
        const uint8_t identifier = mode[2];
        mode[1] = 2;
        if (!feature(true, 0x13, mode, 3)) return false;
        bzero(mode, sizeof(mode));
        return feature(false, 0x13, mode, 3) && mode[1] == 2 && mode[2] == identifier;
    }

    bool feature(bool write, uint8_t report, uint8_t *data, uint16_t length)
    {
        StandardUSB::DeviceRequest request{uint8_t(write ? 0x21 : 0xa1), uint8_t(write ? 9 : 1),
                                           uint16_t(0x300u | report), 0, length};
        uint32_t actual = 0;
        const auto result = IOUSBHostDevice::deviceRequest(this, request, data, actual, 500);
        if (!result && (write || (actual == length && data[0] == report))) return true;
        IOLog("X1EUsbTouch: feature=%x write=%u status=%x bytes=%u\n", report, unsigned(write), result, actual);
        return false;
    }

    IOReturn deviceRequest(IOService *client, StandardUSB::DeviceRequest &request, void *buffer,
                           uint32_t &transferred, uint32_t timeout) override
    {
        auto *shared = x1ePlatformShared();
        const int mode = shared ? __atomic_load_n(&shared->displayTouchMode, __ATOMIC_ACQUIRE) : 0;
        if (client == this && buffer && request.bmRequestType == 0x80 &&
            request.bRequest == 6 && request.wValue == 0x100 && !request.wIndex &&
            (request.wLength == 8 || request.wLength == 18) && !isInactive() &&
            !getProperty("idVendor")) X1EHubResume::wake(getProvider());
        if (mode && client == this && buffer && request.bmRequestType == 0x80 &&
            request.bRequest == 6 && request.wValue == 0x100 && !request.wIndex &&
            request.wLength == 8 && isMonitorPort()) {
            for (IOService *node = getProvider(); node; node = node->getProvider()) {
                if (!displayHub(node)) continue;
                auto *hub = OSDynamicCast(IOUSBHostDevice, node);
                if (hub) resumePort(hub);
                break;
            }
        }
        return IOUSBHostDevice::deviceRequest(client, request, buffer, transferred, timeout);
    }

    static void resumePort(IOUSBHostDevice *hub)
    {
        StandardUSB::DeviceRequest state{0xa3, 0, 0, 3, 4};
        uint8_t data[4] = {};
        uint32_t actual = 0;
        IOReturn result = hub->deviceRequest(hub, state, data, actual, 500);
        if (result || actual != 4 || (data[0] & 0x1fu) != 7u || !(data[1] & 1u)) return;
        StandardUSB::DeviceRequest resume{0x23, 1, 2, 3, 0};
        result = hub->deviceRequest(hub, resume, static_cast<void *>(nullptr), actual, 500);
        if (result) {
            IOLog("X1EUsbTouch: resume failed %x\n", result);
            return;
        }
        IOSleep(25);
        for (unsigned attempt = 0; attempt < 5; ++attempt) {
            result = hub->deviceRequest(hub, state, data, actual, 200);
            if (result || actual != 4 || !(data[0] & 4u)) break;
            IOSleep(10);
        }
        IOLog("X1EUsbTouch: port3 resume 07.01 -> %02x.%02x change=%02x status=%x\n",
              data[0], data[1], data[2], result);
    }

    bool isMonitorPort() const
    {
        IOService *port = getProvider();
        if (!port || (usbProperty(port, "locationID") & 0xffffffu) != 0x130000u) return false;
        for (IOService *node = port->getProvider(); node; node = node->getProvider())
            if (displayHub(node)) return true;
        return false;
    }
};

static_assert(sizeof(IOUSBHostDevice) == 336u, "USB host device layout");
OSDefineMetaClassAndStructors(X1EUsbTouchDevice, IOUSBHostDevice)

class X1EUsbTouchNative : public IOHIDDevice {
    OSDeclareDefaultStructors(X1EUsbTouchNative)

public:
    IOService *probe(IOService *provider, SInt32 *score) override
    {
        const auto *shared = x1ePlatformShared();
        if (!shared || __atomic_load_n(&shared->displayTouchMode, __ATOMIC_ACQUIRE) != 2 ||
            !OSDynamicCast(IOHIDInterface, provider) ||
            usbProperty(provider, "VendorID") != 0x32d7 || usbProperty(provider, "ProductID") != 0x10 ||
            usbProperty(provider, "PrimaryUsagePage") != 13 || usbProperty(provider, "PrimaryUsage") != 4 ||
            usbProperty(provider, "MaxInputReportSize") != x1eusbTouch::kInputBytes)
            return nullptr;

        IOService *source = provider->getProvider();
        if (!source || OSDynamicCast(X1EUsbTouchNative, source)) return nullptr;
        OSObject *value = source->copyProperty(kIOHIDReportDescriptorKey);
        auto *descriptor = OSDynamicCast(OSData, value);
        const bool known = descriptor && x1eusbTouch::knownDescriptor(
            static_cast<const uint8_t *>(descriptor->getBytesNoCopy()), descriptor->getLength());
        OSSafeReleaseNULL(value);
        if (!known) {
            IOLog("X1EUsbTouch: unknown HID descriptor, passing through\n");
            return nullptr;
        }
        for (IOService *node = source->getProvider(); node; node = node->getProvider()) {
            auto *device = OSDynamicCast(X1EUsbTouchDevice, node);
            if (!device) continue;
            if (!device->isMonitorPort()) return nullptr;
            for (unsigned attempt = 0; attempt < 30 && !device->isInactive() &&
                 !device->getProperty("X1EUsbTouchMultitouch"); ++attempt)
                IOSleep(1);
            if (device->isInactive() || device->getProperty("X1EUsbTouchMultitouch") != kOSBooleanTrue) {
                IOLog("X1EUsbTouch: mode not confirmed, passing through\n");
                return nullptr;
            }
            fLocation = usbProperty(device, "locationID");
            return IOHIDDevice::probe(provider, score);
        }
        return nullptr;
    }

    bool start(IOService *provider) override
    {
        auto *source = OSDynamicCast(IOHIDInterface, provider);
        if (!source) return false;
        fInputLock = IOLockAlloc();
        if (!fInputLock) return false;
        fReport = IOBufferMemoryDescriptor::withCapacity(x1etouch::kReportBytes, kIODirectionOutIn);
        if (!fReport || !source->open(this, 0, input, this)) {
            IOLog("X1EUsbTouch: native input open failed, passing through\n");
            return false;
        }
        fSource = source;
        setProperty("displayUUID", kExternalTouchUUID);
        setProperty("DisplayIntegrated", kOSBooleanTrue);
        setProperty("DigitizerCollectionDispatch", kOSBooleanTrue);
        setProperty("HIDDefaultBehavior", "");
        if (!IOHIDDevice::start(provider)) {
            closeSource();
            IOLog("X1EUsbTouch: native HID start failed, passing through\n");
            return false;
        }
        __atomic_store_n(&fReady, true, __ATOMIC_RELEASE);
        IOLog("X1EUsbTouch: native slots ready location=%08x uuid=%s\n", fLocation, kExternalTouchUUID);
        return true;
    }

    bool willTerminate(IOService *provider, IOOptionBits options) override
    {
        closeSource();
        return IOHIDDevice::willTerminate(provider, options);
    }

    void handleStop(IOService *provider) override
    {
        closeSource();
        IOHIDDevice::handleStop(provider);
    }

    void free() override
    {
        OSSafeReleaseNULL(fReport);
        if (fInputLock) IOLockFree(fInputLock);
        IOHIDDevice::free();
    }

    IOReturn newReportDescriptor(IOMemoryDescriptor **descriptor) const override
    {
        const auto &native = x1eusbTouch::kDescriptor;
        *descriptor = IOBufferMemoryDescriptor::withBytes(native.bytes, native.length, kIODirectionOutIn);
        return *descriptor ? kIOReturnSuccess : kIOReturnNoMemory;
    }

    OSString *newTransportString() const override { return OSString::withCString("USB"); }
    OSString *newProductString() const override { return OSString::withCString("ACDC Touch Input Device (native touch)"); }
    OSNumber *newVendorIDNumber() const override { return OSNumber::withNumber(0x32d7u, 32); }
    OSNumber *newProductIDNumber() const override { return OSNumber::withNumber(0x10u, 32); }
    OSNumber *newLocationIDNumber() const override { return OSNumber::withNumber(fLocation, 32); }
    OSNumber *newReportIntervalNumber() const override { return OSNumber::withNumber(1000u, 32); }

    IOReturn getReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits options) override
    {
        if (!report || type != kIOHIDReportTypeFeature || (options & 0xffu) != 2u) return kIOReturnUnsupported;
        const uint8_t maximum[] = {2, x1etouch::kSlots};
        if (report->getLength() < sizeof(maximum)) return kIOReturnOverrun;
        return report->writeBytes(0, maximum, sizeof(maximum)) == sizeof(maximum) ? kIOReturnSuccess : kIOReturnIOError;
    }

#if X1E_USB_TOUCH_TEST
    int labTap(int position)
    {
        static constexpr uint16_t points[][2] = {{61, 766}, {640, 400}, {1242, 520}};
        if (position < 1 || position > 3) return EINVAL;
        const uint16_t horizontal = points[position - 1][0] * 32767u / 1280u;
        const uint16_t vertical = points[position - 1][1] * 32767u / 800u;
        uint8_t bytes[x1eusbTouch::kInputBytes] = {x1eusbTouch::kInputId, 1, 0, uint8_t(horizontal),
            uint8_t(horizontal >> 8), uint8_t(vertical), uint8_t(vertical >> 8)};
        bytes[1 + x1eusbTouch::kCountOffset] = 1;
        IOLockLock(fInputLock);
        if (!__atomic_load_n(&fReady, __ATOMIC_ACQUIRE) || isInactive() || fLabActive ||
            x1etouch::anyTouching(fRouter)) {
            IOLockUnlock(fInputLock);
            return EBUSY;
        }
        fLabActive = true;
        AbsoluteTime now;
        clock_get_uptime(&now);
        bool success = route(bytes, sizeof(bytes), now);
        IOLockUnlock(fInputLock);
        IOSleep(45);
        IOLockLock(fInputLock);
        if (!fLabActive || !__atomic_load_n(&fReady, __ATOMIC_ACQUIRE)) {
            IOLockUnlock(fInputLock);
            return ECANCELED;
        }
        bytes[1] = 0;
        clock_get_uptime(&now);
        success = route(bytes, sizeof(bytes), now) && success;
        fLabActive = false;
        IOLockUnlock(fInputLock);
        return success ? 0 : EIO;
    }
#endif

private:
    IOHIDInterface *fSource = nullptr;
    IOBufferMemoryDescriptor *fReport = nullptr;
    IOLock *fInputLock = nullptr;
    uint32_t fLocation = 0;
    bool fReady = false;
#if X1E_USB_TOUCH_TEST
    bool fLabActive = false;
#endif
    x1etouch::Router fRouter{};

    void closeSource()
    {
        __atomic_store_n(&fReady, false, __ATOMIC_RELEASE);
        IOHIDInterface *source = __atomic_exchange_n(&fSource, nullptr, __ATOMIC_ACQ_REL);
        if (!source) return;
        source->close(this);
        IOLockLock(fInputLock);
        if (x1etouch::anyTouching(fRouter)) {
            x1etouch::Out output;
            x1etouch::cancelAll(fRouter, output);
            AbsoluteTime now;
            clock_get_uptime(&now);
            deliver(output, now);
        }
        IOLockUnlock(fInputLock);
    }

    static void input(OSObject *, AbsoluteTime timestamp, IOMemoryDescriptor *report, IOHIDReportType type,
                      UInt32 reportId, void *context)
    {
        auto *device = static_cast<X1EUsbTouchNative *>(context);
        if (type != kIOHIDReportTypeInput || reportId != x1eusbTouch::kInputId ||
            !__atomic_load_n(&device->fReady, __ATOMIC_ACQUIRE)) return;
        uint8_t bytes[x1eusbTouch::kInputBytes];
        const auto length = report ? report->getLength() : 0;
        const bool complete = length && length <= sizeof(bytes) && report->readBytes(0, bytes, length) == length;
        IOLockLock(device->fInputLock);
        if (__atomic_load_n(&device->fReady, __ATOMIC_ACQUIRE)) {
#if X1E_USB_TOUCH_TEST
            if (device->fLabActive) {
                device->fLabActive = false;
                x1etouch::Out cancel;
                x1etouch::cancelAll(device->fRouter, cancel);
                device->deliver(cancel, timestamp);
            }
#endif
            device->route(bytes, complete ? unsigned(length) : 0, timestamp);
        }
        IOLockUnlock(device->fInputLock);
    }

    bool route(const uint8_t *bytes, unsigned length, AbsoluteTime timestamp)
    {
        const unsigned previous = fRouter.downs;
        x1etouch::Out output;
        const bool valid = x1eusbTouch::route(fRouter, bytes, length, x1eusbTouch::kInputId, output);
        const bool sent = deliver(output, timestamp);
        if (previous != fRouter.downs && (fRouter.downs <= 8 || !(fRouter.downs & 63)))
            IOLog("X1EUsbTouch: native downs=%u ups=%u peak=%u bad=%u full=%u\n", fRouter.downs, fRouter.ups,
                  fRouter.maxFingers, fRouter.badFrames, fRouter.full);
        return valid && sent;
    }

    bool deliver(const x1etouch::Out &output, AbsoluteTime timestamp)
    {
        bool success = output.count != 0;
        for (unsigned index = 0; index < output.count; ++index) {
            bcopy(output.report[index], fReport->getBytesNoCopy(), x1etouch::kReportBytes);
            fReport->setLength(x1etouch::kReportBytes);
            if (handleReportWithTime(timestamp, fReport, kIOHIDReportTypeInput, 0) != kIOReturnSuccess)
                success = false;
        }
        return success;
    }
};
OSDefineMetaClassAndStructors(X1EUsbTouchNative, IOHIDDevice)

#if X1E_USB_TOUCH_TEST
static bool gUsbTouchTestRegistered = false;

static int x1eUsbTouchTestSysctl(struct sysctl_oid *oidp, void *, int, struct sysctl_req *req)
{
    int position = 0;
    const int error = sysctl_handle_int(oidp, &position, 0, req);
    if (error || !req->newptr) return error;
    auto *match = IOService::serviceMatching("X1EUsbTouchNative");
    if (!match) return ENOMEM;
    IOService *service = IOService::copyMatchingService(match);
    match->release();
    auto *device = OSDynamicCast(X1EUsbTouchNative, service);
    const int result = device ? device->labTap(position) : ENODEV;
    OSSafeReleaseNULL(service);
    return result;
}

SYSCTL_OID_MANUAL(_debug, OID_AUTO, x1e_usb_touch_test, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
                  nullptr, 0, x1eUsbTouchTestSysctl, "I", "Lab only: fixed external display tap (1-3)");
#endif

class X1EUsbXhci : public AppleUSBXHCI {
    OSDeclareDefaultStructors(X1EUsbXhci)

public:
    bool start(IOService *provider) override
    {
        const uint32_t bus = provider ? usbProperty(provider, "bus-number") : 0u;
        if (bus < 8u)
            __atomic_store_n(&gXhciStartState[bus], 1u, __ATOMIC_RELEASE);
        IOLog("[x1e-usb] %s: AppleUSBXHCI start begin (provider=%s)\n",
              getName(), provider ? provider->getName() : "?");
        if (bus < 8u) {
            thread_t wth = THREAD_NULL;
            if (kernel_thread_start(x1eUsbStartWatchdog, reinterpret_cast<void *>(static_cast<uintptr_t>(bus)), &wth) == KERN_SUCCESS)
                thread_deallocate(wth);
        }
        const bool started = AppleUSBXHCI::start(provider);
        if (bus < 8u)
            __atomic_store_n(&gXhciStartState[bus], started ? 2u : 1u, __ATOMIC_RELEASE);
        IOLog("[x1e-usb] %s: AppleUSBXHCI start %s\n", getName(), started ? "OK" : "FAILED");
        return started;
    }

    IOUSBHostDevice *opaque299_226219(unsigned int speed, unsigned short address, unsigned int flags) override
    {
        const auto *shared = x1ePlatformShared();
        const int mode = shared ? __atomic_load_n(&shared->displayTouchMode, __ATOMIC_ACQUIRE) : 0;
        if (speed == 1 && mode && hasRootHub()) {
            if (auto *device = X1EUsbTouchDevice::create(this, speed, address)) return device;
        }
        // A nonzero flags argument requires the original controller factory.
        if (!flags && speed >= 1u && speed <= 4u && hasRootHub(true)) {
            if (auto *device = X1EUsbTouchDevice::create(this, speed, address)) return device;
        }
        return AppleUSBXHCI::opaque299_226219(speed, address, flags);
    }

    bool hasRootHub(bool downstream = false)
    {
        OSIterator *children = getChildIterator(gIOServicePlane);
        if (!children) return false;
        bool found = false;
        while (auto *port = OSDynamicCast(IOService, children->getNextObject())) {
            OSIterator *devices = port->getChildIterator(gIOServicePlane);
            if (!devices) continue;
            while (auto *device = OSDynamicCast(IOService, devices->getNextObject())) {
                if (downstream ? (usbProperty(device, "bDeviceClass") == 9u && !displayHub(device))
                               : displayHub(device)) { found = true; break; }
            }
            devices->release();
            if (found) break;
        }
        children->release();
        return found;
    }

    // Slot 292: desired power state = 3 (on)
    uint32_t XHCI_DESIRED_POWER() override { return 3; }

    // Slot 418: pass-through 32-bit read
    uint32_t regRead32(uint64_t base, uint32_t offset) override
    {
        volatile uint32_t *r = reinterpret_cast<volatile uint32_t *>(static_cast<uintptr_t>(base));
        uint32_t value = r[offset / 4u];
        if (offset == 0x04u)
            value = x1ePatchHcsparams1ForApple(value);
        return value;
    }

    // Slot 419: split 64-bit read (low half first)
    uint64_t XHCI_READ64(void *base, uint32_t offset) override
    {
        volatile uint32_t *r = static_cast<volatile uint32_t *>(base);
        uint32_t lo = r[offset / 4u];
        uint32_t hi = r[(offset + 4u) / 4u];
        if (offset == 0u)
            hi = x1ePatchHcsparams1ForApple(hi);
        uint64_t val = (uint64_t)lo | ((uint64_t)hi << 32);
        gXhciReads64++;
        return val;
    }

    // Slot 420: intercept 32-bit register writes to prevent DWC3 U3 suspend dead-end
    void regWrite32(uint64_t base, uint32_t offset, uint32_t value) override
    {
        volatile uint32_t *r = reinterpret_cast<volatile uint32_t *>(static_cast<uintptr_t>(base));
        const uint32_t capLen = r[0] & 0xffu;
        const uint32_t maxPorts = (r[1] >> 24) & 0xffu;
        const uint32_t portBase = capLen + 0x400u;
        uint32_t orig = value;
        uint32_t portNum = 0;

        // DWC3-MP exposes two USB2 and two USB3 root ports (four PORTSC
        // registers), so looking only at fixed Yoga offsets 0x420/0x430
        // missed exactly the ASUS USB3 ports where the boot disk resides.
        if (maxPorts > 0u && maxPorts <= 16u && offset >= portBase &&
            offset < portBase + maxPorts * 0x10u &&
            ((offset - portBase) & 0xfu) == 0u) {
            portNum = ((offset - portBase) >> 4) + 1u;
        }

        if (capLen >= 0x20u && capLen <= 0x100u && offset == capLen) {
            // USBCMD: clear EU3S (bit 10)
            value &= ~(1u << 10);
        } else if (portNum != 0u) {
            // PORTSC: block LWS=1 && PLS=3 (U3 Suspend), keeping port active in U0
            const bool blockU3 = (value & (1u << 16)) && (((value >> 5) & 0xfu) == 3u);
            if (blockU3) {
                value &= ~((1u << 16) | (0xfu << 5));
            }
            uint32_t bus = 0;
            if (IOService *provider = getProvider())
                bus = usbProperty(provider, "bus-number");
            if (bus < 8u && portNum <= 16u) {
                uint32_t p = portNum - 1u;
                __atomic_fetch_add(&gPortWrites[bus][p], 1u, __ATOMIC_RELAXED);
                if (blockU3)
                    __atomic_fetch_add(&gPortU3Blocked[bus][p], 1u, __ATOMIC_RELAXED);
                __atomic_store_n(&gPortLastOrig[bus][p], orig, __ATOMIC_RELAXED);
                __atomic_store_n(&gPortLastWritten[bus][p], value, __ATOMIC_RELAXED);
            }
            __atomic_fetch_add(&gPortScWrLogCount, 1u, __ATOMIC_RELAXED);
        }
        r[offset / 4u] = value;
        __asm__ volatile("dsb sy" ::: "memory");
    }

    // Slot 421: split 64-bit write (high half first: DWC3 write-64-hi-lo-quirk)
    void XHCI_WRITE64(void *base, uint32_t offset, uint64_t value) override
    {
        volatile uint32_t *r = static_cast<volatile uint32_t *>(base);
        r[(offset + 4u) / 4u] = static_cast<uint32_t>(value >> 32);
        __asm__ volatile("dsb sy" ::: "memory");
        r[offset / 4u] = static_cast<uint32_t>(value & 0xffffffffu);
        __asm__ volatile("dsb sy" ::: "memory");
        gXhciWrites64++;
    }
};
OSDefineMetaClassAndStructors(X1EUsbXhci, AppleUSBXHCI)

// ---------------------------------------------------------------------------
// X1EUsbManager: probe DWC3 controllers after IOBSD and publish live nubs
// ---------------------------------------------------------------------------
class X1EUsbManager : public IOService {
    OSDeclareDefaultStructors(X1EUsbManager)

public:
    bool start(IOService *provider) override;
#if X1E_USB4_HANDOFF
    IOReturn callPlatformFunction(const OSSymbol *name, bool wait, void *a, void *b, void *c, void *d) override {
#if X1E_USB4_PORT2
        if (name && name->isEqualTo(x1e_usb4::kBootFunction)) {
            if (!a) return kIOReturnBadArgument;
            *static_cast<x1e_usb4::BootState *>(a) = bootState;
            return kIOReturnSuccess;
        }
#else
        if (name && name->isEqualTo("X1EIdleEpochV1")) {
            if (a || !b || isInactive()) return kIOReturnBadArgument;
            auto n = __atomic_load_n(&p0Root::published, __ATOMIC_ACQUIRE);
            auto t = __atomic_load_n(&p0Root::lastSample, __ATOMIC_ACQUIRE);
            uint64_t ns = 0;
            absolutetime_to_nanoseconds(mach_absolute_time() - t, &ns);
            if (!n || ns > 15000000ULL || n != __atomic_load_n(&p0Root::published, __ATOMIC_ACQUIRE))
                return kIOReturnNotReady;
            *static_cast<uint32_t *>(b) = n;
            return kIOReturnSuccess;
        }
        if (name && name->isEqualTo(x1e_usb4::kHaltedFunction))
            return gBootIdle ? kIOReturnSuccess : kIOReturnNotReady;
        if (name && name->isEqualTo(x1e_usb4::kUsbLease)) {
            if (!a) return kIOReturnBadArgument;
            auto *shared = x1ePlatformShared();
            const bool available = gBootIdle && gExcludedBus == x1e_usb4::kReservedBus && !isInactive() &&
                shared && !__atomic_load_n(&shared->systemSleeping, __ATOMIC_ACQUIRE);
            return usbLease.process(*static_cast<const x1e_usb4::LeaseRequest *>(a), available) ?
                kIOReturnSuccess : kIOReturnNotReady;
        }
#endif
        return IOService::callPlatformFunction(name, wait, a, b, c, d);
    }
#endif

private:
#if X1E_USB4_PORT2
    x1e_usb4::BootState bootState = x1e_usb4::BootState::Unavailable;
    void sampleClockConfig(const char *key);
#elif X1E_USB4_HANDOFF
    x1e_usb4::Port0Peer usbLease{};
#endif
    static void diagThreadEntry(void *arg, wait_result_t);
    void logUsbDiagnostics(const char *tag);
};
OSDefineMetaClassAndStructors(X1EUsbManager, IOService)

#if X1E_USB4_PORT2
// 启动和已有诊断线程各阶段仅双读一次。IORegistry 只发布缓存，不提供触发器。
void X1EUsbManager::sampleClockConfig(const char *key)
{
    using namespace x1e_usb4;
    if (!port2::eligible(gExcludedBus, bootState) || isInactive()) return;
    auto *shared = x1ePlatformShared();
    if (!shared || __atomic_load_n(&shared->systemSleeping, __ATOMIC_ACQUIRE)) return;
    auto *md = IOMemoryDescriptor::withPhysicalAddress(kGccPhys, kGccSize, kIODirectionIn);
    if (!md) { setProperty(key, "no-descriptor"); return; }
    auto *map = md->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly);
    md->release();
    if (!map || !map->getVirtualAddress() || map->getLength() != kGccSize) {
        if (map) map->release();
        setProperty(key, "no-map");
        return;
    }
    const auto *base = reinterpret_cast<volatile const uint32_t *>(map->getVirtualAddress());
    port2::Clocks sample{};
    const auto result = port2::capture(gExcludedBus, bootState, [base,shared](uint32_t offset) {
        if (__atomic_load_n(&shared->systemSleeping, __ATOMIC_ACQUIRE)) return UINT32_MAX;
        const uint32_t value = base[offset / 4];
        __asm__ volatile("dsb ld" ::: "memory");
        return value;
    }, sample);
    map->release();
    if (result == port2::Result::Stable) setProperty(key, &sample, sizeof(sample));
    else setProperty(key, result == port2::Result::Changed ? "changed" : "no-data");
    IOLog("[x1e-usb] %s GCC stable=%u\n", key, unsigned(result == port2::Result::Stable));
}
#endif

void X1EUsbManager::diagThreadEntry(void *arg, wait_result_t)
{
    X1EUsbManager *self = static_cast<X1EUsbManager *>(arg);
    const uint32_t delaysSec[3] = { 8u, 17u, 35u };
    const char *tags[3] = { "t+8s", "t+25s", "t+60s" };
    for (int i = 0; i < 3; i++) {
        IOSleep(delaysSec[i] * 1000u);
#if X1E_USB4_PORT2
        const char *keys[] = { "X1EUsb4GccV1At8", "X1EUsb4GccV1At25", "X1EUsb4GccV1At60" };
        self->sampleClockConfig(keys[i]);
#endif
#if X1E_USB_TOUCH_TEST
        if (!gUsbTouchTestRegistered) {
            sysctl_register_oid(&sysctl__debug_x1e_usb_touch_test);
            gUsbTouchTestRegistered = true;
        }
#endif
        self->logUsbDiagnostics(tags[i]);
    }
    self->release();
}

void X1EUsbManager::logUsbDiagnostics(const char *tag)
{
    IOLog("[x1e-usb] === diag %s (read64=%llu write64=%llu) ===\n",
          tag, (unsigned long long)gXhciReads64, (unsigned long long)gXhciWrites64);

    // 1. Live xHCI controller state (USBCMD, USBSTS, DCBAAP, PORTSC)
    for (const auto &desc : kControllers) {
#if X1E_USB4_HANDOFF
        if (desc.busNum == gExcludedBus ||
            x1e_usb4::isBusReservedForUsb4(gUsb4PortMask, desc.busNum)) continue;
#endif
        // Map the full DWC3 wrapper too: GCTL/SNPSID live at 0xC110/0xC120,
        // beyond the 32 KiB xHCI window and inside this 64 KiB probe window.
        IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(desc.phys, kDwc3ProbeBytes, kIODirectionInOut);
        if (!md) continue;
        IOMemoryMap *map = md->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache);
        md->release();
        if (!map) continue;
        volatile uint32_t *base = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
        uint32_t capVer = mmioRead32(base, 0x00u);
        uint32_t hcs1 = mmioRead32(base, 0x04u);
        uint32_t capLen = capVer & 0xffu;
        uint32_t maxPorts = (hcs1 >> 24) & 0xffu;
        if (capLen >= 0x20u && capLen <= 0x100u && (capLen & 3u) == 0u) {
            uint32_t cmd = mmioRead32(base, capLen + 0x00u);
            uint32_t sts = mmioRead32(base, capLen + 0x04u);
            uint64_t dcbaap = (uint64_t)mmioRead32(base, capLen + 0x30u) |
                              ((uint64_t)mmioRead32(base, capLen + 0x34u) << 32);
            uint32_t gctl = mmioRead32(base, kDwc3Gctl);
            uint32_t snpsid = mmioRead32(base, kDwc3Gsnpsid);
            uint32_t startState = desc.busNum < 8u
                ? __atomic_load_n(&gXhciStartState[desc.busNum], __ATOMIC_ACQUIRE) : 0u;
            IOLog("[x1e-usb]   %s: cmd=%#x sts=%#x dcbaap=%#llx start=%u hcs1=%#x gctl=%#x snps=%#x\n",
                  desc.name, cmd, sts, (unsigned long long)dcbaap, startState, hcs1, gctl, snpsid);
            uint32_t portWrites = 0, u3Blocked = 0, guardWakes = 0;
            for (uint32_t p = 0; p < maxPorts && p < 16u; p++) {
                if (desc.busNum < 8u) {
                    portWrites += __atomic_load_n(&gPortWrites[desc.busNum][p], __ATOMIC_RELAXED);
                    u3Blocked += __atomic_load_n(&gPortU3Blocked[desc.busNum][p], __ATOMIC_RELAXED);
                }
                uint32_t ci = 0;
                for (; ci < kControllerCount; ci++)
                    if (&kControllers[ci] == &desc) break;
                if (ci < kControllerCount)
                    guardWakes += __atomic_load_n(&gGuardWakes[ci][p], __ATOMIC_RELAXED);
            }
            const uint32_t irq0 = desc.busNum < 8u
                ? __atomic_load_n(&gIrqDelivered[desc.busNum][0], __ATOMIC_RELAXED) : 0u;
            const uint32_t irq1 = desc.busNum < 8u
                ? __atomic_load_n(&gIrqDelivered[desc.busNum][1], __ATOMIC_RELAXED) : 0u;
            const uint32_t irq2 = desc.busNum < 8u
                ? __atomic_load_n(&gIrqDelivered[desc.busNum][2], __ATOMIC_RELAXED) : 0u;
            IOLog("[x1e-usb]   %s activity: portwr=%u u3blk=%u wake=%u irq=%u/%u/%u\n",
                  desc.name, portWrites, u3Blocked, guardWakes, irq0, irq1, irq2);
            if (desc.busNum == 1u && tag[2] == '6') {
                IOLog("[x1e-usb]   %s DWC3: usb2=%#x/%#x usb3=%#x/%#x guctl1=%#x guctl=%#x guctl3=%#x\n",
                      desc.name, mmioRead32(base, kDwc3Gusb2PhyCfg),
                      mmioRead32(base, kDwc3Gusb2PhyCfg + 4u),
                      mmioRead32(base, kDwc3Gusb3PipeCtl),
                      mmioRead32(base, kDwc3Gusb3PipeCtl + 4u),
                      mmioRead32(base, kDwc3Guctl1),
                      mmioRead32(base, kDwc3Guctl),
                      mmioRead32(base, kDwc3Guctl3));
            }
            for (uint32_t p = 0; p < maxPorts && p < 8u; p++) {
                uint32_t psc = mmioRead32(base, capLen + 0x400u + p * 0x10u);
                if (psc & 1u) {
                    IOLog("[x1e-usb]     port[%u] CONNECTED: PORTSC=%#x (PED=%u PP=%u SPD=%u PLS=%u)\n",
                          p + 1, psc, (psc >> 1) & 1u, (psc >> 9) & 1u, (psc >> 10) & 0xfu, (psc >> 5) & 0xfu);
                }
            }
            if (tag[2] == '6') {
                IOLog("[x1e-usb]     %s root-port summary (maxPorts=%u):\n", desc.name, maxPorts);
                for (uint32_t p = 0; p < maxPorts && p < 8u; p++) {
                    uint32_t psc = mmioRead32(base, capLen + 0x400u + p * 0x10u);
                    if ((psc & 3u) || (((psc >> 5) & 0xfu) == 3u)) {
                        IOLog("[x1e-usb]       port[%u]: PORTSC=%#x (CCS=%u PED=%u SPD=%u PLS=%u)\n",
                              p + 1, psc, psc & 1u, (psc >> 1) & 1u,
                              (psc >> 10) & 0xfu, (psc >> 5) & 0xfu);
                    }
                }
            }
            // At t+60s (after devices & DriverKit drivers are up), inspect Slot1 EP0..EP5 & recent IR[1] events
            if ((desc.busNum == 1u || desc.busNum == 2u) && tag[2] == '6') {
                IOLog("[x1e-usb]     %s PORTPMSC[1]=%#x PORTPMSC[2]=%#x\n",
                      desc.name, mmioRead32(base, capLen + 0x404u), mmioRead32(base, capLen + 0x414u));
                if (dcbaap >= 0x880000000ULL && dcbaap < 0xA80000000ULL) {
                    if (IOMemoryDescriptor *dmd = IOMemoryDescriptor::withPhysicalAddress(dcbaap & ~0xfffULL, 4096u, kIODirectionIn)) {
                        if (IOMemoryMap *dmap = dmd->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapReadOnly)) {
                            const uint64_t *dcbaa = reinterpret_cast<const uint64_t *>(dmap->getVirtualAddress());
                            uint64_t s1 = dcbaa[1];
                            if (s1 >= 0x880000000ULL && s1 < 0xA80000000ULL) {
                                if (IOMemoryDescriptor *smd = IOMemoryDescriptor::withPhysicalAddress(s1 & ~0xfffULL, 4096u, kIODirectionIn)) {
                                    if (IOMemoryMap *smap = smd->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapReadOnly)) {
                                        const uint32_t *ctx = reinterpret_cast<const uint32_t *>(smap->getVirtualAddress() + (s1 & 0xfffu));
                                        IOLog("[x1e-usb]     %s Slot1 Ctx[0..3]=%#x %#x %#x %#x\n",
                                              desc.name, ctx[0], ctx[1], ctx[2], ctx[3]);
                                        for (uint32_t dci = 1u; dci <= 6u; dci++) {
                                            const uint32_t *ep = ctx + dci * 16u;
                                            if (ep[0] == 0 && ep[1] == 0 && ep[2] == 0) continue;
                                            IOLog("[x1e-usb]       %s DCI[%u]: state=%u type=%u mps=%u dq=%#llx avg=%u\n",
                                                  desc.name, dci, ep[0] & 7u, (ep[1] >> 3) & 7u, (ep[1] >> 16) & 0xffffu,
                                                  (unsigned long long)(((uint64_t)ep[3] << 32) | ep[2]), ep[4] & 0xffffu);
                                        }
                                        smap->release();
                                    }
                                    smd->release();
                                }
                            }
                            dmap->release();
                        }
                        dmd->release();
                    }
                }
                uint32_t rtsOff = mmioRead32(base, 0x18u) & ~0x1fu;
                for (uint32_t ir = 0; ir < 2u; ir++) {
                    uint32_t irBase = rtsOff + 0x20u + ir * 0x20u;
                    uint32_t iman = mmioRead32(base, irBase + 0x00u);
                    uint64_t erdp = ((uint64_t)mmioRead32(base, irBase + 0x18u) |
                                    ((uint64_t)mmioRead32(base, irBase + 0x1Cu) << 32)) & ~0xfULL;
                    IOLog("[x1e-usb]     %s IR[%u]: IMAN=%#x ERDP=%#llx\n", desc.name, ir, iman, (unsigned long long)erdp);
                    if (erdp >= 0x880000000ULL && erdp < 0xA80000000ULL) {
                        uint64_t pagePa = erdp & ~0xfffULL;
                        if (IOMemoryDescriptor *emd = IOMemoryDescriptor::withPhysicalAddress(pagePa, 4096u, kIODirectionIn)) {
                            if (IOMemoryMap *emap = emd->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapReadOnly)) {
                                const XhciTrb *trbs = reinterpret_cast<const XhciTrb *>(emap->getVirtualAddress());
                                uint32_t cur = (uint32_t)((erdp - pagePa) / 16u);
                                uint32_t start = (cur >= 10u) ? (cur - 10u) : 0u;
                                uint32_t end = (cur + 2u < 256u) ? (cur + 2u) : 256u;
                                uint32_t printed = 0;
                                for (uint32_t k = start; k < end; k++) {
                                    if (trbs[k].param == 0 && trbs[k].status == 0 && trbs[k].control == 0)
                                        continue;
                                    uint32_t t = (trbs[k].control >> 10) & 0x3fu;
                                    uint32_t cc = (trbs[k].status >> 24) & 0xffu;
                                    // MFINDEX Wrap (39), Doorbell (36) and Host Controller Event (37)
                                    // are periodic noise and otherwise hide the actionable transfer events.
                                    if (t == 39u || t == 36u || t == 37u)
                                        continue;
                                    if (printed++ >= 8u)
                                        break;
                                    IOLog("[x1e-usb]       %s IR[%u] evt[%u]: type=%u cc=%u slot=%u ep=%u param=%#llx sts=%#x ctrl=%#x\n",
                                          desc.name, ir, k, t, cc, (trbs[k].control >> 24) & 0xffu, (trbs[k].control >> 16) & 0x1fu,
                                          (unsigned long long)trbs[k].param, trbs[k].status, trbs[k].control);
                                }
                                emap->release();
                            }
                            emd->release();
                        }
                    }
                }
            }
        }
        map->release();
    }

    // 2. Enumerated IOUSBHostDevice instances
    unsigned usbCount = 0;
    if (OSDictionary *m = IOService::serviceMatching("IOUSBHostDevice")) {
        if (OSIterator *it = IOService::getMatchingServices(m)) {
            while (OSObject *o = it->getNextObject()) {
                IORegistryEntry *e = OSDynamicCast(IORegistryEntry, o);
                if (!e) continue;
                OSNumber *vid = OSDynamicCast(OSNumber, e->getProperty("idVendor"));
                OSNumber *pid = OSDynamicCast(OSNumber, e->getProperty("idProduct"));
                OSString *prod = OSDynamicCast(OSString, e->getProperty("USB Product Name"));
                IOLog("[x1e-usb]   USBDevice[%u]: %04x:%04x \"%s\" (%s)\n",
                      usbCount,
                      vid ? vid->unsigned32BitValue() : 0u,
                      pid ? pid->unsigned32BitValue() : 0u,
                      prod ? prod->getCStringNoCopy() : "?",
                      e->getName());
                usbCount++;
            }
            it->release();
        }
        m->release();
    }

    // 3. Published IOEthernetInterface instances (en0, en1, ...)
    unsigned netCount = 0;
    if (OSDictionary *m = IOService::serviceMatching("IOEthernetInterface")) {
        if (OSIterator *it = IOService::getMatchingServices(m)) {
            while (OSObject *o = it->getNextObject()) {
                IORegistryEntry *e = OSDynamicCast(IORegistryEntry, o);
                if (!e) continue;
                OSString *bsd = OSDynamicCast(OSString, e->getProperty("BSD Name"));
                OSBoolean *bi = OSDynamicCast(OSBoolean, e->getProperty("IOBuiltin"));
                IOLog("[x1e-usb]   NetIf[%u]: bsd=%s builtin=%u (%s)\n",
                      netCount,
                      bsd ? bsd->getCStringNoCopy() : "?",
                      (bi && bi->isTrue()) ? 1u : 0u,
                      e->getName());
                netCount++;
            }
            it->release();
        }
        m->release();
    }
    IOLog("[x1e-usb]   summary %s: %u USB devices, %u Ethernet interfaces\n", tag, usbCount, netCount);
}

static int x1eUsbRxStatus(struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
    char text[768];
    size_t off = 0;
    for (unsigned i = 0; i < 2; ++i) {
        const auto &r = usbRx::traces[i];
        const unsigned state = __atomic_load_n(&r.state, __ATOMIC_ACQUIRE);
        if (!state || state == 99u)
            continue;
        int n = snprintf(text + off, sizeof(text) - off,
                         "b%u state=%u snps=%x cmd=%x sts=%x p1=%x p2=%x pre=%x post=%x live=%x ver=%x/%x "
                         "ctl=%x/%x cold=%u guard=%u active_us=250\n",
                         i + 2u, state, r.snps, r.cmd, r.sts, r.p1, r.p2, r.pre, r.post,
                         __atomic_load_n(&r.live, __ATOMIC_ACQUIRE), r.version, r.kind, r.guctl1, r.guctl2,
                         r.cold, r.guard);
        if (n < 0 || size_t(n) >= sizeof(text) - off)
            return ENOMEM;
        off += size_t(n);
    }
    text[off] = 0;
    return SYSCTL_OUT(req, text, off + 1u);
}
SYSCTL_OID_MANUAL(_debug, OID_AUTO, x1e_usb_rx, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0,
                  x1eUsbRxStatus, "A", "X1E DWC3 host receive policy at initialization");

bool X1EUsbManager::start(IOService *provider)
{
    if (!IOService::start(provider))
        return false;

    static uint32_t rxRegistered = 0;
    if (!__atomic_exchange_n(&rxRegistered, 1u, __ATOMIC_ACQ_REL))
        sysctl_register_oid(&sysctl__debug_x1e_usb_rx);

    uint32_t enableHost = 1;
    uint32_t touchMode = 0;
    PE_parse_boot_argn("x1e-ets", &touchMode, sizeof(touchMode));
    if (auto *shared = x1ePlatformSharedInit()) {
        __atomic_store_n(&shared->displayTouchMode, touchMode <= 2u ? int(touchMode) : 0, __ATOMIC_RELEASE);
        const char *classes[] = {"IOUSBHostDevice", "IOHIDDevice", "IOHIDEventService"};
        for (const char *name : classes) {
            if (auto *match = IOService::serviceMatching(name)) {
                IOService::addMatchingNotification(gIOFirstPublishNotification, match, displayTouchPublished, this, nullptr);
                match->release();
            }
        }
    }
    uint32_t enableSmmu = 1;
    uint32_t usbDiag = 0;
    PE_parse_boot_argn("x1e-usb-host", &enableHost, sizeof(enableHost));
    PE_parse_boot_argn("x1e-usb-smmu", &enableSmmu, sizeof(enableSmmu));
    PE_parse_boot_argn("x1e-usb-diag", &usbDiag, sizeof(usbDiag));
    IOLog("[x1e-usb] X1EUsbManager starting (x1e-usb-host=%u x1e-usb-smmu=%u x1e-usb-diag=%u)\n",
          enableHost, enableSmmu, usbDiag);
#if X1E_MACHINE_ASUS_VIVOBOOK_S15 && X1E_ASUS_TF_REDRIVER
    const bool tfRailsReady = voteAsusTfRedriverRails();
    const bool tfRedriverReady = releaseAsusTfRedriverReset();
    setProperty("X1EAsusTfRails", tfRailsReady ? "ready" : "failed");
    setProperty("X1EAsusTfRedriver", tfRedriverReady ? "ready" : "failed");
    IOLog("[x1e-usb] ASUS TF redriver release %s\n", tfRedriverReady ? "ok" : "FAILED");
#endif

    bool validMask[kControllerCount] = {};
    bool connectedMask[kControllerCount] = {};
    uint16_t validSids[kControllerCount] = {};
    uint32_t validCount = 0;
#if X1E_USB4_HANDOFF
    uint32_t portMask = 0u;
    const bool hasBootMask = PE_parse_boot_argn("x1e-usb4", &portMask, sizeof(portMask));
    portMask = x1e_usb4::bootPortMaskOrBoardDefault(portMask, hasBootMask);
    gUsb4PortMask = x1e_usb4::isValidBoardPortMask(portMask) ? portMask : 0u;
    gExcludedBus = x1e_usb4::reserveAtBoot(gUsb4PortMask) ? x1e_usb4::kReservedBus : 0;
    gBootIdle = false;
#if X1E_USB4_PORT2
    bootState = gExcludedBus ? x1e_usb4::BootState::Excluded : x1e_usb4::BootState::Unavailable;
#endif
#endif

    // Pass 1: inspect, apply X1E80100 DWC3 host quirks, and cleanly halt all live controllers
    // BEFORE reprogramming APPS SMMU stream routes.
    for (uint32_t idx = 0; idx < kControllerCount; idx++) {
        const auto &desc = kControllers[idx];
        bool excluded = false;
#if X1E_USB4_HANDOFF
        excluded = (desc.busNum == gExcludedBus) ||
                   x1e_usb4::isBusReservedForUsb4(gUsb4PortMask, desc.busNum);
#endif
        IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(desc.phys, kDwc3ProbeBytes,
            excluded ? kIODirectionIn : kIODirectionInOut);
        if (!md) {
            IOLog("[x1e-usb] %s @ %#llx: IOMemoryDescriptor failed\n", desc.name, (unsigned long long)desc.phys);
            continue;
        }
        IOMemoryMap *map = md->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapInhibitCache | (excluded ? kIOMapReadOnly : 0));
        md->release();
        if (!map) {
            IOLog("[x1e-usb] %s @ %#llx: map failed\n", desc.name, (unsigned long long)desc.phys);
            continue;
        }
        volatile uint32_t *base = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
        uint32_t capVer = mmioRead32(base, 0x00u);
        uint32_t hcs1 = mmioRead32(base, 0x04u);
        uint32_t gctl = mmioRead32(base, kDwc3Gctl);
        uint32_t snpsid = mmioRead32(base, kDwc3Gsnpsid);
        uint32_t capLen = capVer & 0xffu;
        uint32_t hciVer = (capVer >> 16) & 0xffffu;
        uint32_t maxSlots = hcs1 & 0xffu;
        uint32_t maxPorts = (hcs1 >> 24) & 0xffu;
        uint32_t prtCapDir = (gctl >> 12) & 0x3u; // 1 = Host, 2 = Device, 3 = OTG

        uint32_t usbcmd = 0, usbsts = 0;
        if (capLen >= 0x20u && capLen <= 0x100u && (capLen & 3u) == 0u) {
            usbcmd = mmioRead32(base, capLen + 0x00u);
            usbsts = mmioRead32(base, capLen + 0x04u);
        }

        IOLog("[x1e-usb] %s @ %#llx: hciVer=%#x capLen=%#x slots=%u ports=%u cmd=%#x sts=%#x gctl=%#x(dir=%u) snpsid=%#x\n",
              desc.name, (unsigned long long)desc.phys, hciVer, capLen, maxSlots, maxPorts,
              usbcmd, usbsts, gctl, prtCapDir, snpsid);

#if X1E_USB4_HANDOFF
        // 两次检查都通过才回执。条件变化或映射失败时仍隔离，禁止落回普通写路径。
        if (excluded) {
            using namespace x1e_usb4;
            if (enableHost && matchesDwc3(portMask, desc.phys, desc.busNum, desc.smmuSid,
                                          capVer, hcs1, snpsid, gctl)) {
                const Dwc3BootSample a{usbcmd, usbsts, mmioRead32(base, 0x420), mmioRead32(base, 0x430)};
                const Dwc3BootSample b{mmioRead32(base, 0x20), mmioRead32(base, 0x24),
                                       mmioRead32(base, 0x420), mmioRead32(base, 0x430)};
                const auto result = classifyBoot(a, b);
                gBootIdle = result == BootState::Idle;
#if X1E_USB4_PORT2
                bootState = result;
                sampleClockConfig("X1EUsb4GccV1Boot");
                setProperty("X1EUsb4BootHalted", gBootIdle || result == BootState::Halted || result == BootState::HaltedPCD);
                setProperty("X1EUsb4BootPCD", result == BootState::HaltedPCD);
                IOLog("[x1e-usb] %s cmd/sts/usb2/usb3 A=%x/%x/%08x/%08x B=%x/%x/%08x/%08x\n",
                      desc.name, a.cmd, a.sts, a.usb2, a.usb3, b.cmd, b.sts, b.usb2, b.usb3);
#endif
            }
            IOLog("[x1e-usb] %s excluded for Port %u before xHCI attach, boot_idle=%u\n",
                  desc.name, x1e_usb4::kReservedPort, unsigned(gBootIdle));
            map->release();
            continue;
        }
#endif
        bool hasConnectedPort = false;
        if (capLen >= 0x20u && capLen <= 0x100u && maxPorts > 0 && maxPorts <= 16) {
            for (uint32_t p = 0; p < maxPorts; p++) {
                uint32_t portsc = mmioRead32(base, capLen + 0x400u + p * 0x10u);
                if (portsc & 1u)
                    hasConnectedPort = true;
                IOLog("[x1e-usb]   %s port[%u]: PORTSC=%#x (CCS=%u PED=%u PP=%u SPD=%u PLS=%u)\n",
                      desc.name, p + 1, portsc, portsc & 1u, (portsc >> 1) & 1u,
                      (portsc >> 9) & 1u, (portsc >> 10) & 0xfu, (portsc >> 5) & 0xfu);
            }
        }

        bool validHost = (hciVer >= 0x0096u && hciVer <= 0x0120u) &&
                         (capLen >= 0x20u && capLen <= 0x100u) &&
                         (maxPorts >= 1u && maxPorts <= 16u) &&
                         (snpsid != 0u && snpsid != 0xffffffffu) &&
                         (prtCapDir == 1u || prtCapDir == 3u);

        if (validHost && enableHost) {
            // Never stop a running host for this receive-policy quirk. Run once
            // before the SMMU handoff and AppleUSBXHCI traffic.
            static_assert(0xc1a4u + 4u <= kDwc3ProbeBytes);
            auto *rx = usbRx::lookup(desc.busNum, desc.phys);
            if (rx && !excluded && usbcmd == 0u && (usbsts == 1u || usbsts == 0x11u) && prtCapDir == 1u) {
                unsigned empty = 0;
                if (__atomic_compare_exchange_n(&rx->state, &empty, 99u, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                    const unsigned result = usbRx::attempt(
                        *rx, desc.busNum, desc.phys, desc.smmuSid, capVer, hcs1,
                        [&](uint32_t off) { return mmioRead32(base, off); },
                        [&](uint32_t off, uint32_t v) { mmioWrite32(base, off, v); }, hasConnectedPort);
                    __atomic_store_n(&rx->state, result, __ATOMIC_RELEASE);
                }
            }
            // DWC_usb3 (the usb-host-tf controller) needs a GCTL core soft reset when the core
            // is reused after Linux owned it; otherwise AppleUSBXHCI::start can stall on a
            // warm reboot. Re-apply the host quirk writes below after the reset.
            if ((snpsid >> 16) == 0x5533u) {
                const uint32_t before = mmioRead32(base, kDwc3Gctl);
                mmioWrite32(base, kDwc3Gctl, before | (1u << 11));
                IOSleep(50);
                mmioWrite32(base, kDwc3Gctl, mmioRead32(base, kDwc3Gctl) & ~(1u << 11));
                IOSleep(10);
                gctl = mmioRead32(base, kDwc3Gctl);
                IOLog("[x1e-usb]   %s DWC_usb3 core soft reset: GCTL %#x -> %#x GSTS=%#x\n",
                      desc.name, before, gctl, mmioRead32(base, 0xC118u));
            }
            // Apply X1E80100 DT quirks: force Host mode if OTG, disable clock gating (DSBLCLKGTNG),
            // disable U2/U3 SUSPHY & ENBLSLPM, and enable GUCTL.HSTINAUTORETRY (bit 14).
            uint32_t newGctl = (gctl & ~(3u << 12)) | (1u << 12) | 1u;
            if (newGctl != gctl) {
                mmioWrite32(base, kDwc3Gctl, newGctl);
                IOLog("[x1e-usb]   %s GCTL %#x -> %#x (Host + DSBLCLKGTNG)\n", desc.name, gctl, newGctl);
            }
            // DWC3-MP has one GUSB2PHYCFG/GUSB3PIPECTL register per PHY,
            // spaced four bytes apart. Apply the host quirks to both ASUS MP ports.
            for (uint32_t phy = 0; phy < desc.phyPorts && phy < 4u; phy++) {
                uint32_t phy2Off = kDwc3Gusb2PhyCfg + phy * 4u;
                uint32_t phy2 = mmioRead32(base, phy2Off);
                uint32_t newPhy2 = phy2 & ~((1u << 6) | (1u << 8)); // clear SUSPHY & ENBLSLPM
                if (newPhy2 != phy2)
                    mmioWrite32(base, phy2Off, newPhy2);
                uint32_t pipe3Off = kDwc3Gusb3PipeCtl + phy * 4u;
                uint32_t pipe3 = mmioRead32(base, pipe3Off);
                uint32_t newPipe3 = pipe3 & ~(1u << 17); // clear U3 SUSPHY
                if (newPipe3 != pipe3)
                    mmioWrite32(base, pipe3Off, newPipe3);
            }
            uint32_t guctl = mmioRead32(base, kDwc3Guctl);
            if (!(guctl & (1u << 14)))
                mmioWrite32(base, kDwc3Guctl, guctl | (1u << 14));

            // Ensure xHCI is halted and reset before SMMU route switch and AppleUSBXHCI::start().
            if (!haltAndResetXhciForHandoff(base, capLen, desc.name)) {
                IOLog("[x1e-usb]   %s not ready for AppleUSBXHCI; skipping controller\n", desc.name);
            } else {
                validMask[idx] = true;
                connectedMask[idx] = hasConnectedPort;
                validSids[validCount++] = desc.smmuSid;
            }
        }

        map->release();
    }

    // Pass 2: enable Stage-1 Write-Back Inner-Shareable identity SMMU context for all halted USB controllers
    if (enableHost && enableSmmu && validCount > 0) {
        (void)setupUsbSmmuCoherency(validSids, validCount);
    }

    // Pass 2.5: optional raw xHCI probe (default off now that hardware+SMMU are verified)
    uint32_t runProbe = 0;
    PE_parse_boot_argn("x1e-usb-probe", &runProbe, sizeof(runProbe));
    if (enableHost && runProbe) {
        for (uint32_t idx = 0; idx < kControllerCount; idx++) {
            if (validMask[idx] && connectedMask[idx]) {
                runRawXhciProbe(kControllers[idx]);
                break;
            }
        }
    }

    // Start permanent U3-resume guardian for all 3 DWC3 controllers before AppleUSBXHCI attaches
    if (enableHost && validCount > 0) {
        thread_t wth = THREAD_NULL;
        if (kernel_thread_start(usbU3GuardianThread, nullptr, &wth) == KERN_SUCCESS)
            thread_deallocate(wth);
    }

    // Pass 3: publish X1EUsbXhciNub for each valid controller
    uint32_t published = 0;
    for (uint32_t idx = 0; idx < kControllerCount; idx++) {
        if (!validMask[idx])
            continue;
        const auto &desc = kControllers[idx];
        X1EUsbXhciNub *nub = OSTypeAlloc(X1EUsbXhciNub);
        if (nub && nub->initWithController(desc)) {
            if (nub->attach(IOService::getPlatform())) {
                nub->registerService();
                published++;
                IOLog("[x1e-usb] published %s (connected=%u)\n", desc.name, connectedMask[idx] ? 1u : 0u);
            }
        }
        OSSafeReleaseNULL(nub);
    }

    IOLog("[x1e-usb] X1EUsbManager done: %u/%u controllers published\n",
          published, kControllerCount);
#if X1E_USB4_HANDOFF
    setProperty("X1EUsb4XhciReserved", gBootIdle);
    setProperty("X1EUsb4ExcludedBus", (unsigned long long)gExcludedBus, 32);
#if X1E_USB4_PORT2
    setProperty("X1EUsb4BootState", x1e_usb4::bootStateName(bootState));
#endif
#endif
    if (published > 0 && usbDiag) {
        retain();
        thread_t th = THREAD_NULL;
        if (kernel_thread_start(diagThreadEntry, this, &th) == KERN_SUCCESS)
            thread_deallocate(th);
        else
            release();
    }
    registerService();
    return true;
}

extern "C" {
kern_return_t x1e_usb_xhci_start(kmod_info_t *, void *)
{
    IOLog("[x1e-usb] X1EUsbXhci loaded (AppleUSBXHCI sizeof=%u)\n", (unsigned)sizeof(X1EUsbXhci));
    return KERN_SUCCESS;
}

kern_return_t x1e_usb_xhci_stop(kmod_info_t *, void *)
{
#if X1E_USB_TOUCH_TEST
    if (gUsbTouchTestRegistered)
        sysctl_unregister_oid(&sysctl__debug_x1e_usb_touch_test);
#endif
    return KERN_SUCCESS;
}
}
