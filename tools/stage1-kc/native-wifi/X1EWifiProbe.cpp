// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// X1EWifiProbe: Stage 5 W0 — strictly read-only probe of the WCN7850 Wi-Fi / Bluetooth power and
// the PCIe4 (1c08000) root port state that UEFI/DarwinBoot leaves behind on bare-metal macOS 27.
//
// Register facts are taken as a specification from (never copied code):
//   - Linux x1e80100.dtsi / x1e80100-lenovo-yoga-slim7x.dts (as read from the live Linux DT of the
//     identical host laptop): PARF 0x1c08000, DBI 0x7c000000, ATU 0x7c001000, CFG 0x7c100000,
//     PERST# = TLMM 146, WAKE# = TLMM 148, WLAN_EN = TLMM 117, BT_EN = TLMM 116,
//     VREG_WCN_3P3 enable = TLMM 214;
//   - Linux gcc-x1e80100.c: PCIe4 GDSC / branch-clock register offsets;
//   - Linux pcie-qcom.c / DesignWare databook layout: PARF and iATU offsets.
//
// Access order is chosen so nothing is touched behind a powered-down block:
//   TLMM and GCC (always on) -> PARF only if GDSC + cfg_ahb + aux are on -> DBI only if the AXI
//   clocks are on too -> endpoint config space only if the link reports DL_Active AND an enabled
//   outbound iATU region of type CFG0 covers 0x7c100000.
//
// Boot-arg `x1e-wifi-probe=<n>` (default 3):
//   0 : off
//   1 : W0, strictly read-only (above)
//   3 : W3, adds three minimal, guarded writes (only when W0 found the endpoint in D0 with DL_Active):
//       a) outbound iATU region 0 = MEM identity window 0x7c300000-0x7dffffff (the DT `ranges` MEM
//          window), only if no enabled MEM region already covers BAR0;
//       b) endpoint COMMAND |= Memory Space (never Bus Master: the device cannot DMA during W3);
//       c) one temporary select of the WCN7850 register window (BAR0+0x310c) to read
//          TCSR_SOC_HW_VERSION, restored afterwards.
//     It then reads the MHI / BHI registers at BAR0 (Linux mhi common.h offsets as a spec), the
//     endpoint PM / MSI / MSI-X capabilities and the DWC internal-MSI registers (read-only), and
//     restores the endpoint COMMAND register.

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <libkern/libkern.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>

namespace {

static constexpr IOPhysicalAddress kTlmmPhys = 0x0F100000ULL;
static constexpr IOPhysicalAddress kGccPhys  = 0x00100000ULL;
static constexpr IOPhysicalAddress kParfPhys = 0x01C08000ULL;
static constexpr IOPhysicalAddress kDbiPhys  = 0x7C000000ULL;
static constexpr IOPhysicalAddress kAtuPhys  = 0x7C001000ULL;
static constexpr IOPhysicalAddress kCfgPhys  = 0x7C100000ULL;

// GCC offsets (absolute within the GCC block)
static constexpr uint32_t kGccPcie4Bcr        = 0x6B000u;
static constexpr uint32_t kGccPcie4Gdscr      = 0x6B004u;
static constexpr uint32_t kGccPcie4SlvQ2aCbcr = 0x6B018u;
static constexpr uint32_t kGccPcie4SlvAxiCbcr = 0x6B01Cu;
static constexpr uint32_t kGccPcie4MstrCbcr   = 0x6B028u;
static constexpr uint32_t kGccPcie4CfgAhbCbcr = 0x6B034u;
static constexpr uint32_t kGccPcie4AuxCbcr    = 0x6B038u;
static constexpr uint32_t kGccPcie4PipeCbcr   = 0x6B044u;
static constexpr uint32_t kGccPcie4RchngCbcr  = 0x6B050u;
static constexpr uint32_t kGccPcie4Pipe2Cbcr  = 0x6B054u;
static constexpr uint32_t kGccPcie4AuxRcgCmd  = 0x6B080u;
static constexpr uint32_t kGccCnocNorthCbcr   = 0x10014u;
static constexpr uint32_t kGccCfgNocNorthCbcr = 0x1002Cu;
static constexpr uint32_t kGccVote0           = 0x52000u;
static constexpr uint32_t kGccVote2           = 0x52008u;
static constexpr uint32_t kGccVote4           = 0x52010u;
static constexpr uint32_t kGccVoteA           = 0x52028u;

// PARF offsets
static constexpr uint32_t kParfSysCtrl   = 0x000u;
static constexpr uint32_t kParfPhyCtrl   = 0x040u;
static constexpr uint32_t kParfDbiBase   = 0x168u;
static constexpr uint32_t kParfSlvSpace  = 0x16Cu;
static constexpr uint32_t kParfMhiClkRst = 0x174u;
static constexpr uint32_t kParfLtssm     = 0x1B0u;
static constexpr uint32_t kParfIntAll    = 0x224u;
static constexpr uint32_t kParfDevType   = 0x1000u;

struct MmioMap {
    IOMemoryMap *map = nullptr;
    volatile uint32_t *va = nullptr;

    bool open(IOPhysicalAddress phys, uint32_t bytes, bool writable = false)
    {
        IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(
            phys, bytes, writable ? kIODirectionInOut : kIODirectionIn);
        if (!md)
            return false;
        IOOptionBits opts = kIOMapAnywhere | kIOMapInhibitCache;
        if (!writable)
            opts |= kIOMapReadOnly;
        map = md->createMappingInTask(kernel_task, 0, opts);
        md->release();
        if (!map)
            return false;
        va = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
        return va != nullptr;
    }
    void close()
    {
        if (map) {
            map->release();
            map = nullptr;
            va = nullptr;
        }
    }
    ~MmioMap() { close(); }
};

static inline uint32_t rd32(volatile uint32_t *base, uint32_t off)
{
    uint32_t v = base[off / 4u];
    __asm__ volatile("dsb sy" ::: "memory");
    return v;
}

static inline void wr32(volatile uint32_t *base, uint32_t off, uint32_t v)
{
    base[off / 4u] = v;
    __asm__ volatile("dsb sy" ::: "memory");
}

static inline bool clkOn(uint32_t cbcr) { return cbcr != 0xffffffffu && !(cbcr & 0x80000000u); }
static inline bool gdscOn(uint32_t v) { return v != 0xffffffffu && (v & 0x80000000u); }

static void probeTlmm()
{
    static const struct { uint32_t gpio; const char *name; } pins[] = {
        { 214, "VREG_WCN_3P3_EN" }, { 117, "WLAN_EN" }, { 116, "BT_EN" },
        { 146, "PCIE4_PERST#" }, { 148, "PCIE4_WAKE#" },
    };
    for (const auto &p : pins) {
        MmioMap m;
        if (!m.open(kTlmmPhys + p.gpio * 0x1000ULL, 0x1000)) {
            IOLog("[x1e-wifi] TLMM gpio%u map failed\n", p.gpio);
            continue;
        }
        uint32_t cfg = rd32(m.va, 0x0), io = rd32(m.va, 0x4);
        // CFG: [1:0] pull, [5:2] func, [8:6] drive, [9] OE; IO: [0] in, [1] out
        IOLog("[x1e-wifi] TLMM gpio%-3u %-16s cfg=%#06x func=%u oe=%u pull=%u drv=%u in=%u out=%u\n",
              p.gpio, p.name, cfg, (cfg >> 2) & 0xfu, (cfg >> 9) & 1u, cfg & 3u, (cfg >> 6) & 7u,
              io & 1u, (io >> 1) & 1u);
    }
}

struct GccState {
    uint32_t gdsc = ~0u, bcr = ~0u, q2a = ~0u, slv = ~0u, mstr = ~0u, ahb = ~0u, aux = ~0u;
    uint32_t pipe = ~0u, rchng = ~0u, pipe2 = ~0u, auxRcg = ~0u, cnocN = ~0u, cfgNocN = ~0u;
    uint32_t v0 = ~0u, v2 = ~0u, v4 = ~0u, vA = ~0u;
};

static void probeGcc(GccState &g)
{
    MmioMap pcie, vote, noc;
    if (pcie.open(kGccPhys + 0x6B000u, 0x1000)) {
        g.bcr = rd32(pcie.va, kGccPcie4Bcr - 0x6B000u);
        g.gdsc = rd32(pcie.va, kGccPcie4Gdscr - 0x6B000u);
        g.q2a = rd32(pcie.va, kGccPcie4SlvQ2aCbcr - 0x6B000u);
        g.slv = rd32(pcie.va, kGccPcie4SlvAxiCbcr - 0x6B000u);
        g.mstr = rd32(pcie.va, kGccPcie4MstrCbcr - 0x6B000u);
        g.ahb = rd32(pcie.va, kGccPcie4CfgAhbCbcr - 0x6B000u);
        g.aux = rd32(pcie.va, kGccPcie4AuxCbcr - 0x6B000u);
        g.pipe = rd32(pcie.va, kGccPcie4PipeCbcr - 0x6B000u);
        g.rchng = rd32(pcie.va, kGccPcie4RchngCbcr - 0x6B000u);
        g.pipe2 = rd32(pcie.va, kGccPcie4Pipe2Cbcr - 0x6B000u);
        g.auxRcg = rd32(pcie.va, kGccPcie4AuxRcgCmd - 0x6B000u);
    }
    if (vote.open(kGccPhys + 0x52000u, 0x1000)) {
        g.v0 = rd32(vote.va, kGccVote0 - 0x52000u);
        g.v2 = rd32(vote.va, kGccVote2 - 0x52000u);
        g.v4 = rd32(vote.va, kGccVote4 - 0x52000u);
        g.vA = rd32(vote.va, kGccVoteA - 0x52000u);
    }
    if (noc.open(kGccPhys + 0x10000u, 0x1000)) {
        g.cnocN = rd32(noc.va, kGccCnocNorthCbcr - 0x10000u);
        g.cfgNocN = rd32(noc.va, kGccCfgNocNorthCbcr - 0x10000u);
    }
    IOLog("[x1e-wifi] GCC PCIE4 GDSC=%#x(on=%u) BCR=%#x AUX_RCG_CMD=%#x\n",
          g.gdsc, gdscOn(g.gdsc), g.bcr, g.auxRcg);
    IOLog("[x1e-wifi] GCC PCIE4 clk on: aux=%u cfg_ahb=%u mstr=%u slv=%u q2a=%u pipe=%u pipe2=%u rchng=%u cnoc_n=%u cfgnoc_n=%u\n",
          clkOn(g.aux), clkOn(g.ahb), clkOn(g.mstr), clkOn(g.slv), clkOn(g.q2a), clkOn(g.pipe),
          clkOn(g.pipe2), clkOn(g.rchng), clkOn(g.cnocN), clkOn(g.cfgNocN));
    IOLog("[x1e-wifi] GCC raw: aux=%#x ahb=%#x mstr=%#x slv=%#x q2a=%#x pipe=%#x votes 52000=%#x 52008=%#x 52010=%#x 52028=%#x\n",
          g.aux, g.ahb, g.mstr, g.slv, g.q2a, g.pipe, g.v0, g.v2, g.v4, g.vA);
}

// Find a capability in standard config space; returns 0 if absent.
static uint32_t findCap(volatile uint32_t *cfg, uint8_t id)
{
    uint32_t status = rd32(cfg, 0x4) >> 16;
    if (!(status & 0x10u))
        return 0;
    uint32_t ptr = rd32(cfg, 0x34) & 0xfcu;
    for (int guard = 0; ptr >= 0x40 && ptr < 0x100 && guard < 48; guard++) {
        uint32_t hdr = rd32(cfg, ptr);
        if ((hdr & 0xffu) == id)
            return ptr;
        ptr = (hdr >> 8) & 0xfcu;
    }
    return 0;
}

static constexpr IOPhysicalAddress kMemWinBase  = 0x7C300000ULL; // DT ranges: MEM 0x7c300000 + 0x1d00000
static constexpr IOPhysicalAddress kMemWinLimit = 0x7DFFFFFFULL;

// W3: endpoint capabilities, BAR0 MHI/BHI, SoC version, DWC iMSI. Called only when the endpoint answered.
static void probeEndpointW3(volatile uint32_t *dbi)
{
    MmioMap ep, atu;
    if (!ep.open(kCfgPhys, 0x1000, true) || !atu.open(kAtuPhys, 0x1000, true)) {
        IOLog("[x1e-wifi] W3: writable cfg/atu map failed\n");
        return;
    }
    // Capabilities (read-only)
    uint32_t pm = findCap(ep.va, 0x01), msi = findCap(ep.va, 0x05), msix = findCap(ep.va, 0x11), pcie = findCap(ep.va, 0x10);
    uint32_t pmcsr = pm ? rd32(ep.va, pm + 4) : ~0u;
    IOLog("[x1e-wifi] W3 EP caps: pm=%#x(PMCSR=%#x D%u) msi=%#x msix=%#x pcie=%#x\n",
          pm, pmcsr, pmcsr & 3u, msi, msix, pcie);
    if (msi) {
        uint32_t ctl = rd32(ep.va, msi) >> 16;
        bool is64 = ctl & 0x80u;
        IOLog("[x1e-wifi] W3 EP MSI ctl=%#x(en=%u mmc=%u vectors mme=%u 64bit=%u maskable=%u) addr=%#x:%#x data=%#x\n",
              ctl, ctl & 1u, 1u << ((ctl >> 1) & 7u), 1u << ((ctl >> 4) & 7u), is64 ? 1u : 0u, (ctl >> 8) & 1u,
              is64 ? rd32(ep.va, msi + 8) : 0u, rd32(ep.va, msi + 4), rd32(ep.va, msi + (is64 ? 0xC : 0x8)) & 0xffffu);
    }
    if (pcie)
        IOLog("[x1e-wifi] W3 EP DEVCAP=%#x DEVCTL/STA=%#x LNKCTL/STA=%#x DEVCAP2=%#x\n",
              rd32(ep.va, pcie + 4), rd32(ep.va, pcie + 8), rd32(ep.va, pcie + 0x10), rd32(ep.va, pcie + 0x24));
    if (!pm || (pmcsr & 3u) != 0u) {
        IOLog("[x1e-wifi] W3 stop: endpoint not in D0\n");
        return;
    }
    uint32_t bar0 = rd32(ep.va, 0x10), bar1 = rd32(ep.va, 0x14);
    uint64_t barPhys = ((static_cast<uint64_t>(bar1) << 32) | bar0) & ~0xfULL;
    if (barPhys < kMemWinBase || barPhys + 0x200000 - 1 > kMemWinLimit) {
        IOLog("[x1e-wifi] W3 stop: BAR0 %#llx outside MEM window\n", barPhys);
        return;
    }

    // a) iATU MEM window
    bool memMapped = false;
    for (uint32_t r = 0; r < 8; r++) {
        uint32_t o = r * 0x200u;
        uint32_t c1 = rd32(atu.va, o), c2 = rd32(atu.va, o + 4);
        uint64_t base = (static_cast<uint64_t>(rd32(atu.va, o + 0xC)) << 32) | rd32(atu.va, o + 0x8);
        uint32_t limit = rd32(atu.va, o + 0x10);
        if ((c2 & 0x80000000u) && (c1 & 0x1fu) == 0u && base <= barPhys && limit >= (uint32_t)(barPhys + 0x1fffff))
            memMapped = true;
    }
    if (!memMapped) {
        if (rd32(atu.va, 0x4) & 0x80000000u) {
            IOLog("[x1e-wifi] W3 stop: iATU ob0 busy and no MEM window\n");
            return;
        }
        wr32(atu.va, 0x8, (uint32_t)kMemWinBase);
        wr32(atu.va, 0xC, 0);
        wr32(atu.va, 0x10, (uint32_t)kMemWinLimit);
        wr32(atu.va, 0x14, (uint32_t)kMemWinBase);
        wr32(atu.va, 0x18, 0);
        wr32(atu.va, 0x0, 0);            // type MEM
        wr32(atu.va, 0x4, 0x80000000u);  // enable
        bool on = false;
        for (int i = 0; i < 50 && !on; i++) {
            on = rd32(atu.va, 0x4) & 0x80000000u;
            if (!on) IODelay(10);
        }
        IOLog("[x1e-wifi] W3 iATU ob0 MEM %#llx-%#llx -> identity: ctrl2=%#x\n",
              kMemWinBase, kMemWinLimit, rd32(atu.va, 0x4));
        if (!on)
            return;
    } else {
        IOLog("[x1e-wifi] W3 iATU MEM window already present\n");
    }

    // b) Memory Space enable (no Bus Master)
    uint32_t cmdOrig = rd32(ep.va, 0x4) & 0xffffu;
    wr32(ep.va, 0x4, (cmdOrig | 0x2u) & ~0x4u);
    IOLog("[x1e-wifi] W3 EP COMMAND %#x -> %#x\n", cmdOrig, rd32(ep.va, 0x4) & 0xffffu);

    MmioMap bar;
    if (bar.open(barPhys, 0x100000, true)) {
        uint32_t len = rd32(bar.va, 0x00), ver = rd32(bar.va, 0x08), cfg = rd32(bar.va, 0x10);
        uint32_t chdb = rd32(bar.va, 0x18), erdb = rd32(bar.va, 0x20), bhi = rd32(bar.va, 0x28), bhie = rd32(bar.va, 0x2C);
        uint32_t ctrl = rd32(bar.va, 0x38), sts = rd32(bar.va, 0x48);
        IOLog("[x1e-wifi] W3 MHI REGLEN=%#x VER=%#x CFG=%#x(nER=%u nHWER=%u) CHDBOFF=%#x ERDBOFF=%#x BHIOFF=%#x BHIEOFF=%#x\n",
              len, ver, cfg, cfg & 0xffu, (cfg >> 8) & 0xffu, chdb, erdb, bhi, bhie);
        IOLog("[x1e-wifi] W3 MHI CTRL=%#x STATUS=%#x(state=%u ready=%u syserr=%u)\n",
              ctrl, sts, (sts >> 8) & 0xffu, sts & 1u, (sts >> 2) & 1u);
        if (bhi && bhi < 0x1000u && !(bhi & 3u)) {
            uint32_t ee = rd32(bar.va, bhi + 0x28);
            static const char *const eeName[] = { "PBL", "SBL", "AMSS", "RDDM", "WFW", "PTHRU", "EDL", "FP" };
            IOLog("[x1e-wifi] W3 BHI EXECENV=%#x(%s) STATUS=%#x ERRCODE=%#x SERIAL=%#x\n",
                  ee, ee < 8 ? eeName[ee] : "?", rd32(bar.va, bhi + 0x2C), rd32(bar.va, bhi + 0x30), rd32(bar.va, bhi + 0x40));
        }
        // c) SoC version through the register window, then restore it
        uint32_t winOrig = rd32(bar.va, 0x310C);
        wr32(bar.va, 0x310C, 0x40000000u | ((0x1B00000u >> 19) & 0x3fu));
        (void)rd32(bar.va, 0x310C);
        uint32_t soc = rd32(bar.va, 0x80000u + (0x1B00000u & 0x7ffffu));
        wr32(bar.va, 0x310C, winOrig);
        IOLog("[x1e-wifi] W3 TCSR_SOC_HW_VERSION=%#x (hw%u.%u) window was %#x\n",
              soc, (soc >> 8) & 0xfu, (soc >> 4) & 0xfu, winOrig);
    } else {
        IOLog("[x1e-wifi] W3 BAR0 map failed\n");
    }

    // DWC internal MSI (read-only)
    IOLog("[x1e-wifi] W3 iMSI ADDR=%#x:%#x EN0=%#x MASK0=%#x STS0=%#x\n",
          rd32(dbi, 0x824), rd32(dbi, 0x820), rd32(dbi, 0x828), rd32(dbi, 0x82C), rd32(dbi, 0x830));

    wr32(ep.va, 0x4, cmdOrig);
    IOLog("[x1e-wifi] W3 EP COMMAND restored to %#x\n", rd32(ep.va, 0x4) & 0xffffu);
}

static void probePcie(const GccState &g, uint32_t mode)
{
    if (!gdscOn(g.gdsc) || !clkOn(g.ahb) || !clkOn(g.aux)) {
        IOLog("[x1e-wifi] PCIE4 PARF skipped: controller unpowered (GDSC/cfg_ahb/aux off) -> link not left up by UEFI\n");
        return;
    }
    MmioMap parf;
    if (!parf.open(kParfPhys, 0x2000)) {
        IOLog("[x1e-wifi] PARF map failed\n");
        return;
    }
    uint32_t ltssm = rd32(parf.va, kParfLtssm);
    IOLog("[x1e-wifi] PARF SYS_CTRL=%#x PHY_CTRL=%#x DBI_BASE=%#x SLV_SPACE=%#x MHI_CLKRST=%#x LTSSM=%#x(en=%u) INT_ALL=%#x DEV_TYPE=%#x\n",
          rd32(parf.va, kParfSysCtrl), rd32(parf.va, kParfPhyCtrl), rd32(parf.va, kParfDbiBase),
          rd32(parf.va, kParfSlvSpace), rd32(parf.va, kParfMhiClkRst), ltssm, (ltssm >> 8) & 1u,
          rd32(parf.va, kParfIntAll), rd32(parf.va, kParfDevType));

    if (!clkOn(g.mstr) || !clkOn(g.slv)) {
        IOLog("[x1e-wifi] PCIE4 DBI skipped: AXI clocks off\n");
        return;
    }
    MmioMap dbi, atu;
    if (!dbi.open(kDbiPhys, 0x1000)) {
        IOLog("[x1e-wifi] DBI map failed\n");
        return;
    }
    uint32_t id = rd32(dbi.va, 0x0), cmd = rd32(dbi.va, 0x4), cls = rd32(dbi.va, 0x8), bus = rd32(dbi.va, 0x18);
    uint32_t cap = findCap(dbi.va, 0x10);
    uint32_t lnkcap = cap ? rd32(dbi.va, cap + 0x0C) : ~0u;
    uint32_t lnksta = cap ? (rd32(dbi.va, cap + 0x10) >> 16) : ~0u;
    bool dlActive = cap && (lnksta & 0x2000u);
    IOLog("[x1e-wifi] RP DBI id=%#x cmd/sts=%#x class=%#x bus=%#x pcie_cap=%#x LNKCAP=%#x LNKSTA=%#x (gen%u x%u dl_active=%u training=%u)\n",
          id, cmd, cls, bus, cap, lnkcap, lnksta, lnksta & 0xfu, (lnksta >> 4) & 0x3fu, dlActive ? 1u : 0u,
          (lnksta >> 11) & 1u);

    // Outbound iATU (unrolled layout, 0x200 per region; outbound at +0x0)
    bool cfgMapped = false;
    if (atu.open(kAtuPhys, 0x1000)) {
        for (uint32_t r = 0; r < 4; r++) {
            uint32_t o = r * 0x200u;
            uint32_t c1 = rd32(atu.va, o + 0x0), c2 = rd32(atu.va, o + 0x4);
            uint64_t base = (static_cast<uint64_t>(rd32(atu.va, o + 0xC)) << 32) | rd32(atu.va, o + 0x8);
            uint32_t limit = rd32(atu.va, o + 0x10);
            uint64_t tgt = (static_cast<uint64_t>(rd32(atu.va, o + 0x18)) << 32) | rd32(atu.va, o + 0x14);
            IOLog("[x1e-wifi] iATU ob%u ctrl1=%#x ctrl2=%#x base=%#llx limit=%#x target=%#llx\n",
                  r, c1, c2, base, limit, tgt);
            if ((c2 & 0x80000000u) && (c1 & 0x1fu) == 4u && base <= kCfgPhys && limit >= (uint32_t)(kCfgPhys + 0xfff))
                cfgMapped = true;
        }
    }
    if (!dlActive || !cfgMapped) {
        IOLog("[x1e-wifi] EP config read skipped: dl_active=%u cfg_atu=%u\n", dlActive ? 1u : 0u, cfgMapped ? 1u : 0u);
        return;
    }
    MmioMap ep;
    if (!ep.open(kCfgPhys, 0x1000))
        return;
    uint32_t eid = rd32(ep.va, 0x0);
    IOLog("[x1e-wifi] EP 01:00.0 id=%#x cmd/sts=%#x class=%#x BAR0=%#x BAR1=%#x (WCN7850 expects 0x110717cb)\n",
          eid, rd32(ep.va, 0x4), rd32(ep.va, 0x8), rd32(ep.va, 0x10), rd32(ep.va, 0x14));
    ep.close();
    if (mode >= 3 && eid == 0x110717cbu)
        probeEndpointW3(dbi.va);
}

} // namespace

class X1EWifiProbe : public IOService {
    OSDeclareDefaultStructors(X1EWifiProbe)
public:
    bool start(IOService *provider) override;
};
OSDefineMetaClassAndStructors(X1EWifiProbe, IOService)

bool X1EWifiProbe::start(IOService *provider)
{
    if (!IOService::start(provider))
        return false;
    uint32_t enable = 3;
    PE_parse_boot_argn("x1e-wifi-probe", &enable, sizeof(enable));
    IOLog("[x1e-wifi] X1EWifiProbe starting, mode=%u (1=W0 read-only, 3=W3)\n", enable);
    if (enable) {
        probeTlmm();
        GccState g;
        probeGcc(g);
        probePcie(g, enable);
        IOLog("[x1e-wifi] probe done\n");
    }
    registerService();
    return true;
}

extern "C" {
kern_return_t x1e_wifi_probe_start(kmod_info_t *, void *) { return KERN_SUCCESS; }
kern_return_t x1e_wifi_probe_stop(kmod_info_t *, void *) { return KERN_SUCCESS; }
}
