/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host tests for X1ECameraLadder.h against a board model: GCC/CAMCC branch, RCG and GDSC behaviour, TLMM, the CCI queue
 * protocol, an OV02C10 that only answers when it is clocked, powered and out of reset, and RPMh. The model also enforces the
 * access rules the ladder relies on (no CAMCC access without GCC's camera AHB, no CCI access while TITAN_TOP is collapsed or
 * CCI's clocks are off) and checks that every power-down restores the as-found registers.
 * Level 3 adds: CAMCC PLL0 (locks only when configured, out of reset and running), RCGs that only take a PLL source while
 * that PLL's outputs are on, CSIPHY/CSID/IFE-lite windows that may only be touched while TITAN_TOP is up and their clocks
 * run, an OV02C10 register file, a frame generator that only produces frames when the whole path is set up (sensor mode
 * and stream, CSIPHY rails and lanes, CSID receiver and RDI0, write master and reg update), and a DMA window that flags
 * any frame written while it is not set up, and any teardown while a write master can still write.
 *
 * c++ -std=c++17 -DX1E_CAM_HOST -Wall -Wextra -Werror -fsanitize=address,undefined -I. test_camera_host.cpp -o /tmp/t && /tmp/t
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>

#include "X1ECameraLadder.h"

using namespace x1e_cam;

struct Board {
    std::map<uint32_t, uint32_t> reg[(int)Blk::Count];
    std::map<std::string, uint32_t> cmdDb;
    struct Rail { uint32_t mode = 0, mv = 0, en = 0; };
    std::map<std::string, Rail> rails;
    std::map<std::string, bool> arcMax;
    std::vector<std::string> violations;
    unsigned writes = 0;
    bool unmapCci = false;

    /* knobs */
    bool sensorPresent = true;
    uint16_t sensorId = kOvChipId;
    bool gdscStuck = false;
    bool cciResetDead = false;
    bool titanPreOn = false;
    bool pllDead = false;       /* PLL0 never locks */
    bool linkDead = false;      /* the sensor streams but nothing reaches the CSID */
    bool dmaFail = false;       /* no SMMU context bank */
    bool csidResetSilent = false;
    uint32_t scene = 60;        /* real image: MSB level above black at full exposure (VTS default) and 1x gain */
    unsigned stallAfter = 0;    /* level 4: the link dies after this many frames (0: never) */
    unsigned missRupAt = 0;     /* level 4: the reg update sent after this frame arrives too late (lost) */

    /* sensor register file (writes over CCI) */
    std::map<uint16_t, uint8_t> ov;
    /* level 3 state */
    std::vector<uint8_t> dma;
    bool dmaLive = false;
    bool rupPending = false;
    uint32_t csidStatus[4] = {}; /* rdi0, bufdone, rx, top: latched raw bits */
    uint32_t pkts = 0;
    unsigned framesWritten = 0;
    unsigned framesSeen = 0, writtenAtFrame = 0;  /* frames the CSID received; the one the WM wrote */
    bool rupMissed = false;
    std::vector<unsigned> slotWritten;            /* level 4: the slot of every written frame */
    int busySlot = -1;                             /* level 4: the slot a reader copies; writing it is a violation */

    /* CCI model */
    std::vector<uint32_t> queue[2];
    uint32_t irqStatus = 0;
    std::vector<uint32_t> readFifo;
    uint16_t sensorPtr = 0;

    Board()
    {
        for (const char *n : { "ldom3", "ldob7", "ldom1", "ldoc2", "ldoc1", "mmcx.lvl", "mxc.lvl" })
            cmdDb[n] = 0x30000u + (uint32_t)cmdDb.size() * 0x100u;
        auto &g = reg[(int)Blk::Gcc];
        g[kGccCameraAhbCbcr] = kCbcrEnable;            /* on, as Linux keeps it */
        g[kGccCameraXoCbcr] = kCbcrEnable;
        g[kGccCameraHfAxi] = kCbcrClkOff;
        g[kGccCameraSfAxi] = kCbcrClkOff;
        auto &c = reg[(int)Blk::Camcc];
        for (uint32_t off : { kCamGdscClkCbcr, kCamCoreAhbCbcr, kCamCpasAhbCbcr, kCamCamnocNrtCbcr, kCamCci1Cbcr, kCamMclk4Cbcr })
            c[off] = kCbcrClkOff;
        c[kCamTitanTopGdscr] = kGdscSwCollapse | 0x00222000u;
        c[kCamTitanTopGdscr + kGdscCfgOff] = kGdscCfgDownDone;
#if X1E_MACHINE_ASUS_VIVOBOOK_S15
        c[kCamIfe0Gdscr] = kGdscSwCollapse | 0x00222000u;
        c[kCamIfe0Gdscr + kGdscCfgOff] = kGdscCfgDownDone;
#endif
        /* RCGs left by firmware on a PLL source with a divider, as a worst case */
        for (uint32_t off : { kCamSlowAhbRcg, kCamCamnocAxiRcg, kCamCci1Rcg, kCamMclk4Rcg }) {
            c[off] = kRcgCmdRootOff;
            c[off + kRcgCfgOff] = (1u << 8) | 5u | (off == kCamMclk4Rcg ? (2u << 12) : 0u);
        }
        c[kCamPll0Mode] = 0; c[kCamPll2Mode] = 0; c[kCamPll8Mode] = 0;
#if X1E_MACHINE_ASUS_VIVOBOOK_S15
        c[kCamPll3Mode] = 0;
#endif
        auto &t = reg[(int)Blk::Tlmm];
        for (uint32_t gpio : kPins) { t[tlmmPin(gpio)] = 1u; t[tlmmPin(gpio) + kTlmmIo] = 0u; } /* pulled down inputs */
        for (uint32_t gpio : { kGpioCciSda, kGpioCciScl, kGpioReset }) t[tlmmPin(gpio)] = 0x801u; /* as read on the lab machine */
        reg[(int)Blk::Cci1][kCciHwVersion] = 0x20000000u;
    }

    void preTitanOn()
    {
        titanPreOn = true;
        auto &c = reg[(int)Blk::Camcc];
        c[kCamGdscClkCbcr] = kCbcrEnable;
        c[kCamTitanTopGdscr] = kGdscPwrOn | 0x00222000u;
        c[kCamTitanTopGdscr + kGdscCfgOff] = kGdscCfgUpDone;
    }

    uint32_t &r(Blk b, uint32_t off) { return reg[(int)b][off]; }
    bool gccAhbOn() { return !(r(Blk::Gcc, kGccCameraAhbCbcr) & kCbcrClkOff); }
    bool titanOn() { return (r(Blk::Camcc, kCamTitanTopGdscr) & kGdscPwrOn) != 0u; }
    bool ife0On() { return (r(Blk::Camcc, kCamIfe0Gdscr) & kGdscPwrOn) != 0u; }
    bool clkOn(uint32_t off) { return !(r(Blk::Camcc, off) & kCbcrClkOff); }
    bool cciAccessible() { return gccAhbOn() && titanOn() && clkOn(kCamCci1Cbcr) && clkOn(kCamCpasAhbCbcr) && clkOn(kCamCamnocNrtCbcr); }
    bool pllLiveConst() const
    {
        auto f = [&](uint32_t off) { auto it = reg[(int)Blk::Camcc].find(off); return it == reg[(int)Blk::Camcc].end() ? 0u : it->second; };
        return (f(kCamPll0Mode) & kPllLockDet) && (f(kCamPll0Mode) & kPllModeOutctrl) &&
               (f(kCamPll0Mode + kPllUserCtl) & kPllOutMask) == kPllOutMask;
    }
    bool pll3LiveConst() const
    {
        auto f = [&](uint32_t off) { auto it = reg[(int)Blk::Camcc].find(off); return it == reg[(int)Blk::Camcc].end() ? 0u : it->second; };
        return (f(kCamPll3Mode) & kPllLockDet) && (f(kCamPll3Mode) & kPllModeOutctrl) &&
               (f(kCamPll3Mode + kPllUserCtl) & kPllOutMask) == kPllOutMask;
    }
    bool pllLive()
    {
        auto &c = reg[(int)Blk::Camcc];
        return (c[kCamPll0Mode] & kPllLockDet) && (c[kCamPll0Mode] & kPllModeOutctrl) &&
               (c[kCamPll0Mode + kPllUserCtl] & kPllOutMask) == kPllOutMask;
    }
    bool pll3Live()
    {
        auto &c = reg[(int)Blk::Camcc];
        return (c[kCamPll3Mode] & kPllLockDet) && (c[kCamPll3Mode] & kPllModeOutctrl) &&
               (c[kCamPll3Mode + kPllUserCtl] & kPllOutMask) == kPllOutMask;
    }
    bool c3Clocks()
    {
        if (X1E_MACHINE_ASUS_VIVOBOOK_S15 && !pll3Live()) return false;
        for (const BranchSpec &br : kC3Branches) if (!clkOn(br.cbcr)) return false;
        return pllLive();
    }
    bool blockAccessible(Blk b)
    {
        if (!gccAhbOn() || !titanOn() || !clkOn(kCamCpasAhbCbcr)) return false;
        if (b == Blk::Csiphy) return clkOn(0x154BCu) && clkOn(0x154B8u);
        if (b == Blk::Csid) return clkOn(0x138ECu) && clkOn(0x138C8u);
        if (b == Blk::Vfe) {
            if (X1E_MACHINE_ASUS_VIVOBOOK_S15)
                return ife0On() && clkOn(kCamCpasVfe0Cbcr) && clkOn(kCamVfe0FastAhbCbcr) && clkOn(kCamIfe0Cbcr);
            return clkOn(0x13278u) && clkOn(0x1312Cu) && clkOn(0x13138u);
        }
        return true; /* CsidTop */
    }
    bool railOk(const RailSpec &s) { return rails.count(s.cmdDb) && rails[s.cmdDb].en && rails[s.cmdDb].mv == s.mv; }
    bool pinOwned(uint32_t gpio)
    {
        const uint32_t c = r(Blk::Tlmm, tlmmPin(gpio));
        return !(c & kTlmmEgpioPresent) || (c & kTlmmEgpioEnable);
    }
    bool pinFunc(uint32_t gpio, uint32_t f)
    {
        return pinOwned(gpio) && ((r(Blk::Tlmm, tlmmPin(gpio)) & kTlmmFuncMask) >> kTlmmFuncShift) == f;
    }
    bool sensorUp()
    {
        if (!sensorPresent) return false;
        for (const RailSpec &s : kSensorRails) if (!rails[s.cmdDb].en || rails[s.cmdDb].mv != s.mv) return false;
        const uint32_t rst = r(Blk::Tlmm, tlmmPin(kGpioReset));
        return clkOn(kCamMclk4Cbcr) && pinFunc(kGpioMclk4, 1) && pinFunc(kGpioCciSda, 1) && pinFunc(kGpioCciScl, 1) &&
               (rst & kTlmmOe) && pinOwned(kGpioReset) && (r(Blk::Tlmm, tlmmPin(kGpioReset) + kTlmmIo) & kTlmmIoOut);
    }

    void check(Blk b, uint32_t off, const char *what)
    {
        if (b == Blk::Camcc && !gccAhbOn()) violations.push_back(std::string("camcc ") + what + " without gcc ahb");
        if (b == Blk::Cci1 && !cciAccessible()) {
            char m[96];
            snprintf(m, sizeof(m), "cci %s 0x%x while gated", what, off);
            violations.push_back(m);
        }
        if ((b == Blk::Csiphy || b == Blk::Csid || b == Blk::Vfe || b == Blk::CsidTop) && !blockAccessible(b)) {
            char m[96];
            snprintf(m, sizeof(m), "blk %d %s 0x%x while gated", (int)b, what, off);
            violations.push_back(m);
        }
    }

    uint32_t rd(Blk b, uint32_t off)
    {
        check(b, off, "read");
        if (b == Blk::Camcc && off == kCamPll0Mode) {
            auto &c = reg[(int)Blk::Camcc];
            const bool lock = !pllDead && (c[kCamPll0Mode] & kPllModeResetN) && c[kCamPll0Mode + kPllOpmode] == kPllOpRun &&
                              (c[kCamPll0Mode + kPllL] & 0xFFu) == 0x3Eu;
            c[off] = lock ? (c[off] | kPllLockDet) : (c[off] & ~kPllLockDet);
            return c[off];
        }
        if (b == Blk::Camcc && off == kCamPll3Mode) {
            auto &c = reg[(int)Blk::Camcc];
            const bool lock = !pllDead && (c[kCamPll3Mode] & kPllModeResetN) && c[kCamPll3Mode + kPllOpmode] == kPllOpRun &&
                              (c[kCamPll3Mode + kPllL] & 0xFFu) == 0x24u;
            c[off] = lock ? (c[off] | kPllLockDet) : (c[off] & ~kPllLockDet);
            return c[off];
        }
        if (b == Blk::Csid) {
            const uint32_t mask[4] = { r(b, kCsidRdi0IrqMask), r(b, kCsidBufDoneMask), r(b, kCsidRxIrqMask), r(b, kCsidTopIrqMask) };
            if (off == kCsidRdi0IrqStatus) { tick(); return csidStatus[0] & mask[0]; }
            if (off == kCsidBufDoneStatus) return csidStatus[1] & mask[1];
            if (off == kCsidRxIrqStatus) return csidStatus[2] & mask[2];
            if (off == kCsidTopIrqStatus) return csidStatus[3] & mask[3];
            if (off == kCsidRxTotalPkts) return pkts;
            if (off == kCsidHwVersion) return 0x60800000u;
        }
        if (b == Blk::Cci1) {
            if (off == kCciIrqStatus0) return irqStatus;
            if (off == cciCurWords(1, 0)) return (uint32_t)queue[0].size();
            if (off == cciCurWords(1, 1)) return (uint32_t)queue[1].size();
            if (off == cciReadLevel(1)) return (uint32_t)readFifo.size();
            if (off == cciReadData(1)) {
                if (readFifo.empty()) { violations.push_back("cci read fifo underflow"); return 0; }
                uint32_t v = readFifo.front();
                readFifo.erase(readFifo.begin());
                return v;
            }
        }
        return r(b, off);
    }

    void wr(Blk b, uint32_t off, uint32_t v)
    {
        check(b, off, "write");
        ++writes;
        if (b == Blk::Gcc) {
            r(b, off) = (v & kCbcrEnable) ? (v & ~kCbcrClkOff) : (v | kCbcrClkOff);
            return;
        }
        if (b == Blk::Camcc) { camccWrite(off, v); return; }
        if (b == Blk::Csid) { csidWrite(off, v); return; }
        if (b == Blk::Cci1) { cciWrite(off, v); return; }
        if (b == Blk::Tlmm && (off % kTlmmPinStride) == kTlmmCfg) /* egpio_present is read-only */
            v = (v & ~kTlmmEgpioPresent) | (r(b, off) & kTlmmEgpioPresent);
        r(b, off) = v;
    }

    void camccWrite(uint32_t off, uint32_t v)
    {
        auto &c = reg[(int)Blk::Camcc];
        if (off == kCamTitanTopGdscr) {
            const bool collapse = v & kGdscSwCollapse;
            const bool canUp = !gdscStuck && clkOn(kCamGdscClkCbcr) && arcMax["mmcx.lvl"];
            if (!collapse && canUp) {
                c[off] = v | kGdscPwrOn;
                c[off + kGdscCfgOff] = kGdscCfgUpDone;
            } else if (collapse) {
                c[off] = v & ~kGdscPwrOn;
                c[off + kGdscCfgOff] = kGdscCfgDownDone;
                reg[(int)Blk::Cci1].clear();
                reg[(int)Blk::Cci1][kCciHwVersion] = 0x20000000u;
                for (Blk blk : { Blk::Csiphy, Blk::Csid, Blk::Vfe, Blk::CsidTop }) reg[(int)blk].clear();
                for (auto &st : csidStatus) st = 0;
                rupPending = false;
                queue[0].clear(); queue[1].clear(); irqStatus = 0; readFifo.clear();
            } else {
                c[off] = v;
            }
            return;
        }
        if (X1E_MACHINE_ASUS_VIVOBOOK_S15 && off == kCamIfe0Gdscr) {
            const bool collapse = v & kGdscSwCollapse;
            const bool canUp = !gdscStuck && titanOn();
            if (!collapse && canUp) {
                c[off] = v | kGdscPwrOn;
                c[off + kGdscCfgOff] = kGdscCfgUpDone;
            } else if (collapse) {
                c[off] = v & ~kGdscPwrOn;
                c[off + kGdscCfgOff] = kGdscCfgDownDone;
            } else {
                c[off] = v;
            }
            return;
        }
        if (isRcg(off)) {
            /* The update completes only if the selected source runs: TCXO always, PLL0/PLL3 outputs while on. */
            const uint32_t src = (c[off + kRcgCfgOff] & kRcgCfgSrcMask) >> 8;
            const bool srcOk = src == 0u || (src <= 3u && pllLive()) ||
                               (X1E_MACHINE_ASUS_VIVOBOOK_S15 && src == 6u && pll3Live());
            c[off] = (v & kRcgCmdUpdate) && !srcOk ? v : (v & ~kRcgCmdUpdate);
            return;
        }
        if (isC3Branch(off)) {
            bool parentOk = pllLive();
            if (off == 0x138C8u)
                parentOk = true;
            else if (X1E_MACHINE_ASUS_VIVOBOOK_S15 &&
                     (off == kCamCpasVfe0Cbcr || off == kCamVfe0FastAhbCbcr || off == kCamIfe0Cbcr))
                parentOk = ife0On() && pll3Live();
            const bool runs = (v & kCbcrEnable) && titanOn() && parentOk;
            c[off] = runs ? (v & ~kCbcrClkOff) : (v | kCbcrClkOff);
            return;
        }
        for (uint32_t br : { kCamGdscClkCbcr, kCamCoreAhbCbcr, kCamCpasAhbCbcr, kCamCamnocNrtCbcr, kCamCci1Cbcr, kCamMclk4Cbcr }) {
            if (off == br) {
                const bool needsTitan = br != kCamGdscClkCbcr;
                const bool runs = (v & kCbcrEnable) && (!needsTitan || titanOn());
                c[off] = runs ? (v & ~kCbcrClkOff) : (v | kCbcrClkOff);
                return;
            }
        }
        c[off] = v;
    }

    static bool isRcg(uint32_t off)
    {
        for (uint32_t rcg : { kCamSlowAhbRcg, kCamCamnocAxiRcg, kCamCci1Rcg, kCamMclk4Rcg, kCamFastAhbRcg }) if (off == rcg) return true;
        for (const RcgSet &g : kC3Rcgs) if (off == g.cmd) return true;
        return false;
    }
    static bool isC3Branch(uint32_t off)
    {
        for (const BranchSpec &br : kC3Branches) if (off == br.cbcr && off != kCamCamnocNrtCbcr) return true;
        return false;
    }

    void csidWrite(uint32_t off, uint32_t v)
    {
        auto &c = reg[(int)Blk::Csid];
        if (off == kCsidRdi0IrqClear) { csidStatus[0] &= ~v; return; }
        if (off == kCsidBufDoneClear) { csidStatus[1] &= ~v; return; }
        if (off == kCsidRxIrqClear) { csidStatus[2] &= ~v; return; }
        if (off == kCsidTopIrqClear) { csidStatus[3] &= ~v; return; }
        if (off == kCsidResetCmd) {
            for (auto &st : csidStatus) st = 0;
            if (!csidResetSilent) csidStatus[3] |= kCsidTopIrqReset;
            return;
        }
        if (off == kCsidRegUpdate) {
            if ((v & (1u << 4)) && !(missRupAt && framesWritten == missRupAt && !rupMissed)) rupPending = true;
            else if (v & (1u << 4)) rupMissed = true;
            c[off] = v;
            return;
        }
        c[off] = v;
    }

    bool pathReady()
    {
        if (linkDead || !sensorUp() || ov[0x0100] != 1u || ov[0x3016] != 0x32u || ov[0x0305] != 0x90u) return false;
        for (const RailSpec &s : kCsiphyRails) if (!railOk(s)) return false;
        if (!c3Clocks()) return false;
        auto &p = reg[(int)Blk::Csiphy];
        if ((p[phyCtrl(5)] & 0x85u) != 0x85u || !(p[phyCtrl(6)] & kPhyCtrl6PwrdnB) || (p[0x0008u] & 0xFFu) != kPhySettleCnt)
            return false;
        auto &d = reg[(int)Blk::Csid];
        return (d[kCsidRdi0Cfg0] & kCsidRdiCfg0Enable) && ((d[kCsidRdi0Cfg0] >> 16) & 0x3Fu) == kCsiDtRaw10 &&
               d[kCsidRdi0Ctrl] == 1u && d[kCsidRxCfg0] == kCsidRxCfg0Val;
    }

    /* one frame per status poll while the path is up */
    void tick()
    {
        if (!pathReady()) return;
        if (stallAfter && framesWritten >= stallAfter) return;
        pkts += kFrameHeight + 2u;
        csidStatus[0] |= kCsidRdiInputSof | kCsidRdiInputEof;
        ++framesSeen;
        auto &w = reg[(int)Blk::Vfe];
        if (!(w[kWm0Cfg] & 1u) || !rupPending) return;
        rupPending = false; /* the address is consumed */
        const uint32_t slot = (w[kWm0ImageAddr] - kDmaIova) / kFrameSlot;
        if (w[kWm0ImageAddr] < kDmaIova || (w[kWm0ImageAddr] - kDmaIova) % kFrameSlot || slot >= kStreamSlots ||
            w[kWm0ImageCfg2] != kFrameStride || (w[kWm0ImageCfg0] >> 16) != kFrameHeight) {
            violations.push_back("write master misconfigured");
            return;
        }
        if (!dmaLive) { violations.push_back("frame written without a DMA window"); return; }
        if ((int)slot == busySlot) violations.push_back("frame written into the slot a reader copies");
        const bool bars = ov[kOvRegTestPattern] & 0x80u;
        const uint64_t exp = (uint32_t)ov[0x3501] << 8 | ov[0x3502];
        const uint64_t ag = ((uint32_t)ov[0x3508] << 8 | ov[0x3509]) >> 4;
        const uint64_t dg = ((uint32_t)ov[0x350A] << 16 | (uint32_t)ov[0x350B] << 8 | ov[0x350C]) >> 6;
        const uint64_t lvl = 16u + scene * exp * ag * dg / ((uint64_t)(kOvVtsDefault - kOvExposureMargin) * 16u * 1024u);
        const uint8_t real = (uint8_t)(lvl > 255u ? 255u : lvl);
        uint8_t *base = dma.data() + slot * kFrameSlot;
        for (uint32_t y = 0; y < kFrameHeight; ++y)
            for (uint32_t x = 0; x < kFrameWidth; ++x) {
                const uint8_t v = bars ? (uint8_t)(0x10u + 0x20u * (x / (kFrameWidth / 8u)) + (y & 1u) * 4u + (x & 1u) * 2u)
                                       : real;
                base[y * kFrameStride + (x / 4u) * 5u + (x % 4u)] = v;
                if (x % 4u == 3u) base[y * kFrameStride + (x / 4u) * 5u + 4u] = 0x00u;
            }
        ++framesWritten;
        writtenAtFrame = framesSeen;
        slotWritten.push_back(slot);
        csidStatus[1] |= kCsidBufDoneLiteRdi0;
    }

    void cciWrite(uint32_t off, uint32_t v)
    {
        auto &c = reg[(int)Blk::Cci1];
        if (off == kCciIrqClear0) { irqStatus &= ~v; return; }
        if (off == kCciResetCmd) {
            c[kCciIrqMask0] = 0; /* as the 552c tablet run showed: the reset clears the mask */
            if (!cciResetDead) irqStatus |= kCciIrqRstDone;
            if (v == kCciResetAll || v == kCciResetM1) { queue[0].clear(); queue[1].clear(); readFifo.clear(); }
            return;
        }
        if (off == kCciHaltReq) { irqStatus |= r(Blk::Cci1, kCciIrqMask0) & kCciIrqM1HaltAck; return; }
        if (off == cciLoadData(1, 0)) { queue[0].push_back(v); return; }
        if (off == cciLoadData(1, 1)) { queue[1].push_back(v); return; }
        if (off == kCciQueueStart) {
            if (v & (1u << 2)) exec(0);
            if (v & (1u << 3)) exec(1);
            return;
        }
        if (off == cciLoadData(0, 0) || off == cciLoadData(0, 1)) violations.push_back("cci master 0 used");
        c[off] = v;
    }

    void exec(unsigned q)
    {
        const uint32_t execWords = r(Blk::Cci1, cciExecWords(1, q));
        if (execWords != queue[q].size()) violations.push_back("cci exec word count mismatch");
        std::vector<uint32_t> w = queue[q];
        queue[q].clear();
        uint8_t addr = 0;
        bool report = false, nack = false, didRead = false;
        for (size_t i = 0; i < w.size(); ++i) {
            const uint32_t cmd = w[i] & 0xFu;
            if (cmd == kCciCmdSetParam) {
                addr = (uint8_t)((w[i] >> 4) & 0x7Fu);
            } else if (cmd == kCciCmdWrite) {
                const uint32_t len = (w[i] >> 4) & 0xFu;
                std::vector<uint8_t> bytes;
                for (uint32_t k = 1; k < 4 && bytes.size() < len; ++k) bytes.push_back((uint8_t)(w[i] >> (8 * k)));
                while (bytes.size() < len && i + 1 < w.size()) {
                    ++i;
                    for (uint32_t k = 0; k < 4 && bytes.size() < len; ++k) bytes.push_back((uint8_t)(w[i] >> (8 * k)));
                }
                if (addr != kOvI2cAddr || !sensorUp()) { nack = true; break; }
                if (len >= 2) sensorPtr = (uint16_t)(bytes[0] << 8 | bytes[1]);
                for (uint32_t k = 2; k < len; ++k) ov[(uint16_t)(sensorPtr + k - 2u)] = bytes[k];
            } else if (cmd == kCciCmdRead) {
                const uint32_t len = (w[i] >> 4) & 0xFu;
                if (addr != kOvI2cAddr || !sensorUp()) { nack = true; break; }
                std::vector<uint8_t> out{ (uint8_t)(addr << 1 | 1u) };
                for (uint32_t k = 0; k < len; ++k) {
                    const uint16_t a = (uint16_t)(sensorPtr + k);
                    uint8_t b = 0;
                    if (ov.count(a)) b = ov[a];
                    if (a == kOvRegChipId) b = (uint8_t)(sensorId >> 8);
                    if (a == kOvRegChipId + 1u) b = (uint8_t)sensorId;
                    out.push_back(b);
                }
                while (out.size() % 4) out.push_back(0);
                for (size_t k = 0; k < out.size(); k += 4)
                    readFifo.push_back(out[k] | out[k + 1] << 8 | out[k + 2] << 16 | (uint32_t)out[k + 3] << 24);
                didRead = true;
            } else if (cmd == kCciCmdReport) {
                report = true;
            } else if (cmd != 0) {
                violations.push_back("cci unknown command");
            }
        }
        const uint32_t mask = r(Blk::Cci1, kCciIrqMask0);
        if (nack) { irqStatus |= mask & (q == 0 ? kCciIrqM1Q0Nack : kCciIrqM1Q1Nack); return; }
        if (didRead) irqStatus |= mask & kCciIrqM1RdDone;
        if (report) irqStatus |= mask & (q == 0 ? kCciIrqM1Q0Report : kCciIrqM1Q1Report);
    }
};

struct HostOps {
    Board &b;
    bool mapped(Blk blk) { return !(blk == Blk::Cci1 && b.unmapCci); }
    uint32_t rd(Blk blk, uint32_t off) { return b.rd(blk, off); }
    void wr(Blk blk, uint32_t off, uint32_t v) { b.wr(blk, off, v); }
    void udelay(uint32_t) {}
    bool rpmhAddr(const char *name, uint32_t *addr)
    {
        auto it = b.cmdDb.find(name);
        if (it == b.cmdDb.end()) return false;
        *addr = it->second;
        return true;
    }
    bool rpmhWrite(const char *name, uint32_t off, uint32_t v)
    {
        if (!b.cmdDb.count(name)) return false;
        auto &r = b.rails[name];
        if (off == kVrmMode) r.mode = v;
        else if (off == kVrmVoltage) r.mv = v;
        else if (off == kVrmEnable) r.en = v;
        return true;
    }
    bool rpmhArcMax(const char *name) { if (!b.cmdDb.count(name)) return false; b.arcMax[name] = true; return true; }
    bool dmaUp(Report &rep)
    {
        if (b.dmaFail) { rep.add("dma: no free context bank\n"); return false; }
        if (b.dmaLive) b.violations.push_back("dma window set up twice");
        b.dma.assign(kDmaBytes, 0x5Au);
        b.dmaLive = true;
        return true;
    }
    bool dmaDown(Report &)
    {
        if (!b.dmaLive) b.violations.push_back("dma window released twice");
        if (b.titanOn() && (b.reg[(int)Blk::Vfe][kWm0Cfg] & 1u)) b.violations.push_back("dma window released while the WM is on");
        if (b.titanOn() && b.pathReady()) b.violations.push_back("dma window released while streaming");
        b.dmaLive = false;
        return true;
    }
    uint8_t *dmaVa()
    {
        if (!b.dmaLive) { b.violations.push_back("dma buffer used without a window"); static uint8_t dummy[kDmaBytes]; return dummy; }
        return b.dma.data();
    }
    void dmaSync() {}
    uint32_t nowMs() { return 0; }
    void dmaSyncRange(uint32_t off, uint32_t len)
    {
        if (!b.dmaLive || off + len > kDmaBytes) b.violations.push_back("dma sync out of the window");
    }
    void dmaFaults(Report &) {}
    std::vector<uint8_t> kept;
    void keepFrame(const uint8_t *p, uint32_t n) { kept.assign(p, p + n); }
};

static void expectClean(Board &b, const char *what)
{
    if (!b.violations.empty()) {
        for (auto &v : b.violations) fprintf(stderr, "[%s] violation: %s\n", what, v.c_str());
        assert(false);
    }
}

static void expectRestored(const Board &now, const Board &before, const char *what)
{
    for (Blk blk : { Blk::Gcc, Blk::Camcc, Blk::Tlmm }) {
        for (auto &kv : before.reg[(int)blk]) {
            const uint32_t v = now.reg[(int)blk].count(kv.first) ? now.reg[(int)blk].at(kv.first) : 0u;
            /* an RCG found on a PLL source that is not running comes back parked on TCXO (Ladder::rcgRestore) */
            const bool rcgCfg = blk == Blk::Camcc && kv.first >= kRcgCfgOff && Board::isRcg(kv.first - kRcgCfgOff);
            const uint32_t parked = kv.second & ~(kRcgCfgSrcMask | kRcgCfgDivMask | kRcgCfgModeMask);
            const uint32_t src = (kv.second & kRcgCfgSrcMask) >> 8;
            const bool sourceLive = src == 6u ? (X1E_MACHINE_ASUS_VIVOBOOK_S15 && now.pll3LiveConst()) :
                                    (src <= 3u && now.pllLiveConst());
            if (rcgCfg && src && !sourceLive && v == parked) continue;
            if (v != kv.second) {
                fprintf(stderr, "[%s] blk %d off 0x%x: 0x%x != as-found 0x%x\n", what, (int)blk, kv.first, v, kv.second);
                assert(false);
            }
        }
    }
    for (auto &kv : now.rails) {
        if (kv.second.en) { fprintf(stderr, "[%s] rail %s left on\n", what, kv.first.c_str()); assert(false); }
    }
    if (now.dmaLive) { fprintf(stderr, "[%s] dma window left up\n", what); assert(false); }
}

struct Run {
    HostOps ops;
    Ladder<HostOps> lad;
    int r;
    Run(Board &b, unsigned level, uint32_t opts = 0) : ops{ b, {} }, lad(ops), r((lad.opts = opts, lad.run(level))) {}
};

static void testSurveyIsLoadsOnly()
{
    Board b;
    Run x(b, 1);
    assert(x.r == kOk && b.writes == 0);
    assert(x.lad.sv.camccReadable && !x.lad.sv.cciReadable);
    assert(x.lad.sv.railMask == kAllRailMask);
    assert(strstr(x.lad.rep.text, "cci1 gated"));
    expectClean(b, "survey");
}

static void testSurveyGccAhbOff()
{
    Board b;
    b.r(Blk::Gcc, kGccCameraAhbCbcr) = kCbcrClkOff;
    Run x(b, 1);
    assert(x.r == kOk && !x.lad.sv.camccReadable && b.writes == 0);
    assert(strstr(x.lad.rep.text, "camcc gated"));
    expectClean(b, "survey-gcc-off");
}

static void testSurveyReadsCciWhenOn()
{
    Board b;
    b.preTitanOn();
    auto &c = b.reg[(int)Blk::Camcc];
    c[kCamCci1Cbcr] = kCbcrEnable; c[kCamCpasAhbCbcr] = kCbcrEnable; c[kCamCamnocNrtCbcr] = kCbcrEnable;
    Run x(b, 1);
    assert(x.r == kOk && x.lad.sv.cciReadable && x.lad.sv.cciVersion == 0x20000000u && b.writes == 0);
    expectClean(b, "survey-cci-on");
}

static void testChipIdHappy()
{
    Board b;
    const Board before = b;
    Run x(b, 2);
    if (x.r != kOk) fprintf(stderr, "%s", x.lad.rep.text);
    assert(x.r == kOk && x.lad.chipId == kOvChipId && x.lad.undoLeft == 0);
    expectClean(b, "chip-id");
    expectRestored(b, before, "chip-id");
    assert(b.arcMax["mmcx.lvl"] && b.arcMax["mxc.lvl"]);       /* shared, kept */
    for (const RailSpec &s : kSensorRails) assert(b.rails[s.cmdDb].mv == s.mv && b.rails[s.cmdDb].mode == kVrmModeHpm);
    assert(!b.rails.count("ldoc1") && !b.rails.count("ldoc2")); /* CSIPHY rails untouched at level 2 */
}

static void testChipIdTwice()
{
    Board b;
    const Board before = b;
    { Run x(b, 2); assert(x.r == kOk); }
    { Run x(b, 2); assert(x.r == kOk); }
    expectClean(b, "chip-id-twice");
    expectRestored(b, before, "chip-id-twice");
}

static void testSensorAbsent()
{
    Board b;
    b.sensorPresent = false;
    const Board before = b;
    Run x(b, 2);
    assert(x.r == kErrCciNack && x.lad.failStep == 8);
    expectClean(b, "absent");
    expectRestored(b, before, "absent");
}

static void testWrongId()
{
    Board b;
    b.sensorId = 0x1234;
    const Board before = b;
    Run x(b, 2);
    assert(x.r == kErrChipId && x.lad.chipId == 0x1234);
    expectClean(b, "wrong-id");
    expectRestored(b, before, "wrong-id");
}

static void testRailMissing()
{
    Board b;
    b.cmdDb.erase("ldob7");
    Run x(b, 2);
    assert(x.r == kErrCmdDb && x.lad.failStep == 1 && b.writes == 0);
    expectClean(b, "rail-missing");
}

static void testGdscStuck()
{
    Board b;
    b.gdscStuck = true;
    const Board before = b;
    Run x(b, 2);
    assert(x.r == kErrGdsc && x.lad.failStep == 4);
    expectClean(b, "gdsc-stuck");
    for (Blk blk : { Blk::Gcc, Blk::Tlmm })
        for (auto &kv : before.reg[(int)blk]) assert(b.reg[(int)blk][kv.first] == kv.second);
}

static void testCciResetDead()
{
    Board b;
    b.cciResetDead = true;
    const Board before = b;
    Run x(b, 2);
    assert(x.r == kErrCciReset && x.lad.failStep == 6);
    expectClean(b, "cci-reset-dead");
    expectRestored(b, before, "cci-reset-dead");
}

static void testTitanOwnedBySomeoneElse()
{
    Board b;
    b.preTitanOn();
    Run x(b, 2);
    assert(x.r == kOk);
    assert(b.titanOn() && b.clkOn(kCamGdscClkCbcr)); /* not ours to collapse */
    expectClean(b, "titan-shared");
}

static void testUnmappedAndLevel()
{
    Board b;
    b.unmapCci = true;
    { Run x(b, 2); assert(x.r == kErrNoWindow && b.writes == 0); }
    { Run x(b, 0); assert(x.r == kErrLevel); }
    { Run x(b, 4); assert(x.r == kErrLevel); }
}

static_assert(kPhySettleCnt == 31u, "settle count for 400 MHz link and timer");
static_assert(kFrameStride == 2416u && kFrameBytes == 2416u * 1092u && kDmaBytes == 8u << 20, "frame geometry");
static_assert(kFrameSlot == 0x290000u && kFrameSlot * kStreamSlots <= kDmaBytes && kDmaL3Tables == 4u, "stream slots");
static_assert(kCsidRxCfg0Val == 0x00500101u, "2 lanes, lanes 0/1, PHY 4");

static void expectC3Restored(Board &b, const Board &before, const char *what)
{
    expectClean(b, what);
    expectRestored(b, before, what);
    assert(!b.titanOn() && !b.pllLive());
    if (X1E_MACHINE_ASUS_VIVOBOOK_S15) assert(!b.ife0On() && !b.pll3Live());
}

static void testFrameColourBars()
{
    Board b;
    const Board before = b;
    Run x(b, 3);
    if (x.r != kOk) fprintf(stderr, "%s", x.lad.rep.text);
    assert(x.r == kOk && x.lad.fs.bufDone == 1u && b.framesWritten == 1u);
    assert(x.lad.fs.changed == (kFrameWidth * 10u / 8u) * kFrameHeight);  /* every line, not the stride padding */
    assert(x.ops.kept.size() == kFrameBytes);
    assert(strstr(x.lad.rep.text, "c3 bands row546: 16/18 48/50"));      /* the model's bars: 0x10 + 0x20 per band */
    assert(b.ov[kOvRegTestPattern] == 0x80u && b.ov[0x0100] == 0u);       /* bars on; stream stopped */
    if constexpr (kOvRotate180) {
        assert((b.ov[kOvRegRotate] & 0x18u) == 0x10u);
        assert(b.ov[kOvRegXWin] == 0u && b.ov[kOvRegXWin + 1u] == 2u);
        assert(b.ov[kOvRegYWin] == 0u && b.ov[kOvRegYWin + 1u] == 2u);
    } else {
        assert((b.ov[kOvRegRotate] & 0x18u) == 0x08u);
        assert(b.ov[kOvRegXWin + 1u] == 1u && b.ov[kOvRegYWin + 1u] == 1u);
    }
    for (const RailSpec &s : kCsiphyRails) assert(b.rails[s.cmdDb].mv == s.mv);
    expectC3Restored(b, before, "c3-bars");
}

static void testFrameTwiceAndRealImage()
{
    Board b;
    const Board before = b;
    { Run x(b, 3); assert(x.r == kOk); }
    { Run x(b, 3, kOptRealImage | kOptWrapperPath); assert(x.r == kOk && !(b.ov[kOvRegTestPattern] & 0x80u)); }
    assert(b.framesWritten == 2u);
    expectC3Restored(b, before, "c3-twice");
}

static void testReceiveOnly()
{
    Board b;
    const Board before = b;
    Run x(b, 3, kOptNoWriteMaster);
    assert(x.r == kOk && x.lad.fs.eof >= 3u && b.framesWritten == 0u && x.ops.kept.empty());
    expectC3Restored(b, before, "c3-rx-only");
}

static void testPllDead()
{
    Board b;
    b.pllDead = true;
    const Board before = b;
    Run x(b, 3);
    assert(x.r == kErrPll && x.lad.failStep == 10);
    expectC3Restored(b, before, "c3-pll-dead");
}

static void testLinkDead()
{
    Board b;
    b.linkDead = true;
    const Board before = b;
    Run x(b, 3);
    assert(x.r == kErrNoFrame && x.lad.failStep == 17 && x.lad.fs.sof == 0u);
    expectC3Restored(b, before, "c3-link-dead");
}

static void testDmaFail()
{
    Board b;
    b.dmaFail = true;
    Run x(b, 3);
    assert(x.r == kErrDma && x.lad.failStep == 9 && b.writes == 0u);
    expectClean(b, "c3-dma-fail");
}

static void testCsidResetSilentStillRuns()
{
    Board b;
    b.csidResetSilent = true;
    const Board before = b;
    Run x(b, 3);
    assert(x.r == kOk && strstr(x.lad.rep.text, "csid reset NOT reported"));
    expectC3Restored(b, before, "c3-csid-reset-silent");
}

static void testDmaOnly()
{
    Board b;
    const Board before = b;
    Run x(b, 3, kOptDmaOnly);
    if (x.r != kOk) fprintf(stderr, "%s", x.lad.rep.text);
    assert(x.r == kOk && b.writes == 0u && b.framesWritten == 0u && x.ops.kept.empty());
    assert(strstr(x.lad.rep.text, "c3 dma buffer filled, 0 bytes differ"));
    assert(!b.dmaLive && b.rails.empty());
    expectRestored(b, before, "c3-dma-only");
    expectClean(b, "c3-dma-only");
}

static std::string gSunk;
static void sinkLine(const char *line, int n) { gSunk.append(line, (size_t)n).push_back('|'); }

static void testLiveSink()
{
    Report rep;
    rep.sink = sinkLine;
    gSunk.clear();
    rep.add("a=%d\n", 1);
    rep.add("b");
    rep.add("c\nd\n");
    rep.add("tail");
    assert(gSunk == "a=1|bc|d|" && strcmp(rep.text + rep.lineStart, "tail") == 0);
    Board b;
    HostOps ops{ b, {} };
    Ladder<HostOps> lad(ops);
    lad.rep.sink = sinkLine;
    gSunk.clear();
    assert(lad.run(3) == kOk);
    std::string text(lad.rep.text);
    for (size_t p; (p = text.find('\n')) != std::string::npos;) text[p] = '|';
    assert(gSunk == text);
    assert(gSunk.find("c3 wm0 armed") < gSunk.find("c3 capture start") &&
           gSunk.find("c3 capture start") < gSunk.find("c3 stream stopped") &&
           gSunk.find("c3 stream stopped") < gSunk.find("c3 unwinding"));
}

static void testSkipFrames()
{
    Board b;
    const Board before = b;
    Run x(b, 3, 3u << kOptSkipShift);
    if (x.r != kOk) fprintf(stderr, "%s", x.lad.rep.text);
    assert(x.r == kOk && b.framesWritten == 1u && b.writtenAtFrame == 4u && x.lad.fs.eof >= 3u);
    assert(strstr(x.lad.rep.text, "c3 wm0 configured, armed after 3 frame(s)"));
    assert(strstr(x.lad.rep.text, "c3 bands row546: 16/18 48/50"));
    expectC3Restored(b, before, "c3-skip");
    Board b0;
    Run y(b0, 3);
    assert(y.r == kOk && b0.writtenAtFrame == 1u);
}

static void testGainExposureOptions()
{
    Board b;
    const Board before = b;
    Run x(b, 3, kOptRealImage | kOptHighGain | kOptLongExposure);
    if (x.r != kOk) fprintf(stderr, "%s", x.lad.rep.text);
    assert(x.r == kOk);
    const uint32_t vts = kOvVtsDefault * 4u, exp = vts - kOvExposureMargin;
    assert(b.ov[0x380E] == (vts >> 8) && b.ov[0x380F] == (vts & 0xFFu));
    assert(b.ov[0x3501] == (exp >> 8) && b.ov[0x3502] == (exp & 0xFFu));
    assert(b.ov[0x3508] == ((kOvAGainMax << 4) >> 8) && b.ov[0x3509] == ((kOvAGainMax << 4) & 0xFFu));
    const uint32_t dg = kOvDGainMax << 6;
    assert(b.ov[0x350A] == (dg >> 16) && b.ov[0x350B] == ((dg >> 8) & 0xFFu) && b.ov[0x350C] == (dg & 0xFFu));
    assert(strstr(x.lad.rep.text, "c3 sensor readback 3501=24 3502=58"));
    expectC3Restored(b, before, "c3-gain-exposure");
    Board b0;
    Run y(b0, 3);
    assert(b0.ov[0x380E] == (kOvVtsDefault >> 8) && b0.ov[0x3508] == 0x01u && b0.ov[0x350A] == 0x01u);
}

static void testCsiphyRailMissing()
{
    Board b;
    b.cmdDb.erase("ldoc1");
    Run x(b, 3);
    assert(x.r == kErrCmdDb && x.lad.failStep == 1 && b.writes == 0u);
    expectClean(b, "c3-rail-missing");
}

/* level 4: polls until n frames were published or maxPolls ran out; 2 ms per poll; the reader holds the latest slot */
struct Streamer {
    Board &b;
    HostOps ops;
    Ladder<HostOps> lad;
    uint32_t ms = 1000;
    explicit Streamer(Board &board) : b(board), ops{ board, {} }, lad(ops) {}
    int pump(unsigned frames, unsigned maxPolls, bool reader)
    {
        unsigned got = 0;
        for (unsigned i = 0; i < maxPolls && got < frames; ++i) {
            ms += 2u;
            b.busySlot = reader ? lad.st.latest : -1;
            const int r = lad.streamPoll(ms, b.busySlot);
            if (r < 0) return r;
            got += (unsigned)r;
        }
        b.busySlot = -1;
        return (int)got;
    }
};

static void testStreamBars()
{
    Board b;
    const Board before = b;
    Streamer s(b);
    int r = s.lad.streamStart(true, s.ms);
    if (r != kOk) fprintf(stderr, "%s", s.lad.rep.text);
    assert(r == kOk && s.lad.streamOn());
    assert(s.lad.run(3) == kErrLevel);                       /* no other level while streaming */
    assert(s.pump(30, 100, true) == 30 && s.lad.st.seq == 30u);
    assert(b.slotWritten.size() >= 30u);
    for (unsigned i = 0; i < kStreamSlots; ++i) assert(s.lad.st.slotWrites[i] >= 9u);   /* every slot in turn */
    for (size_t i = 1; i < b.slotWritten.size(); ++i) assert(b.slotWritten[i] != b.slotWritten[i - 1]);
    assert(s.lad.st.mean16[1] > 16u * 16u && s.lad.st.exposure == kOvVtsDefault - kOvExposureMargin);
    assert(s.lad.st.aeWrites == 0u);                         /* the bars get no auto exposure */
    assert(s.lad.streamStop() == kOk && !s.lad.streamOn() && s.lad.undoLeft == 0u);
    assert(strstr(s.lad.rep.text, "c4 streaming into 3 slots"));
    assert(strstr(s.lad.rep.text, "c4 stopped after 30 frame(s)"));
    expectC3Restored(b, before, "c4-bars");
    Run x(b, 3);                                              /* level 3 again: slot 0 */
    assert(x.r == kOk && b.slotWritten.back() == 0u);
    expectC3Restored(b, before, "c4-then-c3");
}

/* Shutter park / unpark (X1ECamera.cpp powers the path down while the shutter is closed): repeated stop + start cycles
 * each leave the board exactly as found (everything powered down) and stream again afterwards. */
static void testStreamParkCycles()
{
    Board b;
    const Board before = b;
    Streamer s(b);
    for (int cycle = 0; cycle < 5; ++cycle) {
        const int r = s.lad.streamStart(false, s.ms);
        if (r != kOk) fprintf(stderr, "%s", s.lad.rep.text);
        assert(r == kOk && s.lad.st.seq == 0u && s.lad.st.latest == -1);
        assert(s.pump(10, 200, true) == 10);
        assert(s.lad.streamStop() == kOk && !s.lad.streamOn() && s.lad.undoLeft == 0u);
        expectC3Restored(b, before, "c4-park");
        assert(s.lad.streamStop() == kOk);                    /* a second stop (park, then the thread exits) is harmless */
        s.ms += 500u;
    }
}

static void testStreamAutoExposure()
{
    for (uint32_t scene : { 0u, 2u, 60u, 900u }) {
        Board b;
        b.scene = scene;
        const Board before = b;
        Streamer s(b);
        assert(s.lad.streamStart(false, s.ms) == kOk);
        assert(s.pump(120, 300, true) == 120);
        const uint32_t sig = s.lad.st.mean16[1] / 16u - kOvBlackMsb;
        if (scene != 0u) {
            if (!s.lad.st.aeConverged || sig < kAeTarget * 7u / 8u || sig > kAeTarget * 9u / 8u + 1u)
                fprintf(stderr, "scene %u: sig %u exp %u ag %x dg %x\n", scene, sig, s.lad.st.exposure, s.lad.st.again,
                        s.lad.st.dgain);
            assert(s.lad.st.aeConverged && s.lad.st.aeWrites > 0u);
        } else {
            /* too dark for the limits: everything at its maximum */
            assert(s.lad.st.exposure == kAeVtsMax - kOvExposureMargin && s.lad.st.again == kOvAGainMax &&
                   s.lad.st.dgain == kAeDGainMax && s.lad.st.vts == kAeVtsMax);
            assert(b.ov[0x380E] == (kAeVtsMax >> 8) && b.ov[0x380F] == (kAeVtsMax & 0xFFu));
        }
        if (scene == 900u) assert(s.lad.st.exposure < 400u && s.lad.st.again == kOvAGainDefault && s.lad.st.vts == kOvVtsDefault);
        if (scene == 60u) assert(s.lad.st.vts == kOvVtsDefault);                 /* 30 fps while there is light */
        if (scene == 2u) assert(s.lad.st.vts > kOvVtsDefault && s.lad.st.again >= kAeAGainKnee);
        const uint32_t vreg = (uint32_t)b.ov[0x380E] << 8 | b.ov[0x380F];
        const uint32_t ereg = (uint32_t)b.ov[0x3501] << 8 | b.ov[0x3502];
        assert(vreg == s.lad.st.vts && ereg == s.lad.st.exposure && ereg + kOvExposureMargin <= vreg);
        assert(s.lad.streamStop() == kOk);
        expectC3Restored(b, before, "c4-ae");
    }
}

static void testStreamStall()
{
    Board b;
    b.stallAfter = 5;
    const Board before = b;
    Streamer s(b);
    assert(s.lad.streamStart(false, s.ms) == kOk);
    const int r = s.pump(100, 2000, false);
    assert(r == kErrStall && s.lad.st.seq == 5u && s.lad.failStep == 18);
    assert(strstr(s.lad.rep.text, "c4 stall"));
    assert(s.lad.streamStop() == kOk);
    expectC3Restored(b, before, "c4-stall");
    Board d;
    d.linkDead = true;
    Streamer t(d);
    assert(t.lad.streamStart(true, t.ms) == kOk);
    assert(t.pump(1, 2000, false) == kErrStall && t.lad.st.seq == 0u);
    assert(t.lad.streamStop() == kOk);
    expectC3Restored(d, before, "c4-no-first-frame");
}

static void testStreamRearm()
{
    Board b;
    b.missRupAt = 7;
    const Board before = b;
    Streamer s(b);
    assert(s.lad.streamStart(false, s.ms) == kOk);
    const int r = s.pump(40, 400, true);
    if (r != 40) fprintf(stderr, "%s", s.lad.rep.text);
    assert(r == 40 && b.rupMissed && s.lad.st.rearms == 1u);
    assert(strstr(s.lad.rep.text, "c4 re-armed wm0"));
    assert(s.lad.streamStop() == kOk);
    expectC3Restored(b, before, "c4-rearm");
}

static void testStreamStartFails()
{
    Board b;
    b.sensorPresent = false;
    const Board before = b;
    Streamer s(b);
    assert(s.lad.streamStart(false, s.ms) == kErrCciNack && !s.lad.streamOn() && s.lad.undoLeft == 0u);
    expectC3Restored(b, before, "c4-no-sensor");
    Board d;
    d.dmaFail = true;
    Streamer t(d);
    assert(t.lad.streamStart(false, t.ms) == kErrDma && !t.lad.streamOn() && d.writes == 0u);
    expectClean(d, "c4-dma-fail");
}

int main()

{
    testSurveyIsLoadsOnly();
    testSurveyGccAhbOff();
    testSurveyReadsCciWhenOn();
    testChipIdHappy();
    testChipIdTwice();
    testSensorAbsent();
    testWrongId();
    testRailMissing();
    testGdscStuck();
    testCciResetDead();
    testTitanOwnedBySomeoneElse();
    testUnmappedAndLevel();
    testFrameColourBars();
    testFrameTwiceAndRealImage();
    testReceiveOnly();
    testPllDead();
    testLinkDead();
    testDmaFail();
    testCsidResetSilentStillRuns();
    testCsiphyRailMissing();
    testDmaOnly();
    testLiveSink();
    testSkipFrames();
    testGainExposureOptions();
    testStreamBars();
    testStreamAutoExposure();
    testStreamStall();
    testStreamStartFails();
    testStreamRearm();
    testStreamParkCycles();
    printf("camera host tests: 30 passed\n");
    return 0;
}
