/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * X1ECameraLadder.h: the camera bring-up ladder, portable (kernel and host tests) over an Ops class.
 *
 *   level 1 (survey):  loads only. GCC's camera branches; CAMCC's TITAN_TOP GDSC, branches, RCGs and PLL lock bits (only while
 *                      GCC clocks CAMCC's AHB); CCI1's version (only while TITAN_TOP is on and CCI1's clocks run); the five
 *                      camera pins; the cmd-db addresses of the rails this ladder votes. The only "store" is none.
 *   level 2 (chip ID): level 1, then the sensor's bus and power in Linux's order (clock, rails dovdd/avdd/dvdd, reset released
 *                      after 2 ms, 5 ms settle), the OV02C10 chip ID over CCI1 master 1, then everything taken back in reverse
 *                      order: exactly the registers this level changed, to their as-found values, and the rails it enabled.
 *                      No sensor register is written.
 *   level 3 (frame):   an SMMU window and a DMA buffer first (so they are released last), level 2's power-up, then the data
 *                      path: CSIPHY rails, CAMCC PLL0, the path's clocks at Linux's 400 MHz, CSIPHY4 lanes, CSID-lite0 RDI0
 *                      (payload-only RAW10), IFE-lite0 write master 0 into the buffer, the sensor's 1928x1092 mode with its
 *                      colour bars (or the real image), stream on. It waits for one written frame, stops the stream (sensor,
 *                      CSID, write master, one frame time), measures the buffer, keeps a copy, and powers everything down as
 *                      level 2 does, the DMA window last.
 *   level 4 (stream):  level 3's power-up and data path, with the write master cycling through kStreamSlots frame slots:
 *                      streamStart() brings it up, streamPoll() (called every few ms) moves the write master to the next
 *                      free slot at each buffer done (new address + CSID reg update inside the vertical blank), publishes
 *                      the finished slot as the latest frame, measures it and runs an integer auto exposure over the
 *                      sensor's exposure and gains; streamStop() takes everything down as level 3 does.
 *
 * Design follows the level-ladder idea of UniXNU-piano's PianoCamera (docs/drivers/camera.md there): survey first, an undo
 * record, as-found restore. No code of that GPL-2.0-or-later project is used here.
 *
 * Ops must provide:
 *   bool     mapped(Blk b);                                 window available
 *   uint32_t rd(Blk b, uint32_t off);  void wr(Blk b, uint32_t off, uint32_t v);
 *   void     udelay(uint32_t us);
 *   bool     rpmhAddr(const char *name, uint32_t *addr);    cmd-db lookup
 *   bool     rpmhWrite(const char *name, uint32_t off, uint32_t v);   one active vote, waits for completion
 *   bool     rpmhArcMax(const char *name);                  ARC resource to its highest level
 * and for level 3:
 *   bool     dmaUp(Report &rep);        SMMU context bank + streams kCamStreams -> kDmaIova..+kDmaBytes, buffer mapped
 *   bool     dmaDown(Report &rep);      undoes dmaUp; false if a word could not be restored
 *   uint8_t *dmaVa();  void dmaSync();  the buffer, and a clean+invalidate of it
 *   void     dmaSyncRange(uint32_t off, uint32_t len);   clean+invalidate of part of it (level 4: one slot)
 *   uint32_t nowMs();                    a millisecond clock (level 4 timing statistics)
 *   void     dmaFaults(Report &rep);    SMMU fault registers of the window
 *   void     keepFrame(const uint8_t *p, uint32_t n);   copy for user space
 */
#pragma once
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include "X1ECameraHw.h"
#include "X1ECameraCsiphyLanes.h"
#include "X1ECameraOv02c10Regs.h"

#ifdef X1E_CAM_HOST
#include <stdio.h>
#define X1E_CAM_VSNPRINTF vsnprintf
#else
#include <libkern/libkern.h>
#define X1E_CAM_VSNPRINTF vsnprintf
#endif

namespace x1e_cam {

enum class Blk : uint8_t { Gcc = 0, Camcc, Cci1, Tlmm, Csiphy, Csid, Vfe, CsidTop, Count };

enum Result : int {
    kOk = 0,
    kErrNoWindow = -1,     /* a register window failed to map */
    kErrGccAhbOff = -2,    /* CAMCC not clocked and could not be clocked */
    kErrCmdDb = -3,        /* a rail missing from cmd-db */
    kErrGdsc = -4,         /* TITAN_TOP did not power up */
    kErrBranch = -5,       /* a branch clock did not turn on */
    kErrRcg = -6,          /* an RCG did not take its configuration */
    kErrRail = -7,         /* an RPMh vote did not complete */
    kErrCciReset = -8,     /* CCI reset not acknowledged */
    kErrCciTimeout = -9,   /* a CCI queue did not report */
    kErrCciNack = -10,     /* the sensor did not acknowledge */
    kErrCciIo = -11,       /* another CCI error, or an unexpected read level */
    kErrChipId = -12,      /* the sensor answered with another ID */
    kErrUndo = -13,        /* the power-down could not restore everything */
    kErrLevel = -14,
    kErrPll = -15,         /* CAMCC PLL0 did not lock, or is in a mode this ladder does not drive */
    kErrDma = -16,         /* no SMMU context bank / stream slot, or the buffer could not be allocated */
    kErrNoFrame = -17,     /* the stream ran but no frame was written */
    kErrStall = -18,       /* level 4: no buffer done for too long */
};

/* level 3 options (sysctl debug.x1e_camera_opts) */
enum : uint32_t {
    kOptRealImage = 1u << 0,      /* sensor test pattern off */
    kOptWrapperPath = 1u << 1,    /* also write the CSID wrapper's IO_PATH_CFG0 for csid_lite0 (Linux csid-680 does) */
    kOptNoWriteMaster = 1u << 2,  /* receive only: no SMMU window, no write master; counts CSID frames */
    kOptDmaOnly = 1u << 3,        /* the SMMU window and buffer only (set up, filled, read back, released); no camera */
    kOptHighGain = 1u << 6,       /* analogue and digital gain at Linux's maxima (0xf8, 0x3fff) */
    kOptLongExposure = 1u << 7,   /* VTS and exposure x4 (about 7.5 fps) */
    kOptPatternShift = 4u,        /* bits 4-5: test pattern 0..3 (Linux menu entries 1..4), default 0 = colour bar */
    kOptSkipShift = 8u,           /* bits 8-11: frames to let pass (write master off) before the one that is written */
};

/* level 4 auto exposure: the green mean (MSB units, black level 16 subtracted) is driven toward kAeTarget; exposure
 * (lines) first, then analogue gain, then digital gain up to kAeDGainMax. */
static constexpr uint32_t kOvBlackMsb = 16u;          /* 64 in 10 bits [OV] */
static constexpr uint32_t kAeTarget = 52u;
static constexpr uint32_t kAeDGainMax = 0x1000u;      /* 4x: beyond that only noise */
static constexpr uint32_t kAeAGainStart = 0x40u;      /* 4x */
static constexpr uint32_t kAeExposureMin = 4u;
static constexpr uint32_t kAeAGainKnee = 0x40u;       /* 4x: past this, stretch the frame (lower fps) before more gain */
static constexpr uint32_t kAeVtsMax = kOvVtsDefault * 2u;   /* 15 fps at the longest */

/* Every completed line also goes to sink as soon as it is added, so that a hang or an SError still leaves the last step
 * in the kernel log (the kernel sets it; host tests leave it null). */
struct Report {
    char text[6144];
    size_t len = 0;
    size_t lineStart = 0;
    void (*sink)(const char *line, int n) = nullptr;
    void reset() { len = 0; lineStart = 0; text[0] = 0; }
    void add(const char *fmt, ...) __attribute__((format(printf, 2, 3)))
    {
        if (len + 1 >= sizeof(text)) return;
        va_list ap;
        va_start(ap, fmt);
        const int n = X1E_CAM_VSNPRINTF(text + len, sizeof(text) - len, fmt, ap);
        va_end(ap);
        if (n > 0) len = (len + (size_t)n < sizeof(text)) ? len + (size_t)n : sizeof(text) - 1;
        if (!sink) return;
        for (size_t i = lineStart; i < len; ++i) {
            if (text[i] != '\n') continue;
            sink(text + lineStart, (int)(i - lineStart));
            lineStart = i + 1;
        }
    }
};

struct SurveyData {
    uint32_t gccAhb, gccXo, gccHfAxi, gccSfAxi;
    bool camccReadable;
    uint32_t titan, titanCfg, gdscClk, coreAhb, cpasAhb, camnocNrt, cci1Cbcr, cci1Rcg, cci1Cfg, mclk4Cbcr, mclk4Rcg, mclk4Cfg;
    uint32_t slowAhbRcg, slowAhbCfg, pll0, pll2, pll8;
    bool cciReadable;
    uint32_t cciVersion;
    uint32_t pinCfg[5], pinIo[5];
    uint32_t railAddr[5];
    uint32_t railMask; /* bit i: rail i found (sensor rails first, then the two CSIPHY rails) */
    uint32_t mmcxAddr, mxcAddr;
};

static constexpr uint32_t kPins[5] = { kGpioMclk4, kGpioLed, kGpioCciSda, kGpioCciScl, kGpioReset };

template <class Ops>
class Ladder {
public:
    explicit Ladder(Ops &ops) : o(ops) {}

    Report rep;
    SurveyData sv{};
    int failStep = 0;
    uint16_t chipId = 0;
    uint32_t undoLeft = 0;  /* entries the power-down could not complete */
    uint32_t opts = 0;      /* level 3 options, kOpt* */
    struct FrameStats {
        uint32_t sof, eof, bufDone, rdiErr, rx, top, pkts, ecc, crc, addrStatus, wrViol, ovf, imgViol, bus0, bus1;
        uint32_t changed, firstChanged, lastChanged, waitedMs;
    } fs{};
    /* level 4 */
    struct StreamStats {
        uint32_t seq;             /* frames published */
        int latest;               /* slot of the latest frame, -1 before the first */
        uint32_t lastFrameMs, startMs;
        uint32_t sof, eof, rdiErr, rx, late;   /* late: buffer dones that came with more than one SOF since the last */
        uint32_t rupSof;          /* st.sof when the last address + reg update went out */
        uint32_t rearms;          /* reg updates re-sent because frames passed without a buffer done */
        uint32_t maxGapMs;        /* longest time between two buffer dones */
        uint32_t aeMaxMs;         /* longest auto exposure step (CCI writes) */
        uint32_t mean16[3];       /* R, G, B means of the latest frame, MSB units x16 (black level included) */
        uint32_t clipPermille;
        uint32_t exposure, again, dgain, vts;
        uint32_t aeTick, aeWrites;
        bool aeConverged;
        uint32_t slotWrites[kStreamSlots];
    } st{};
    bool streamOn() const { return streamMode; }
    static constexpr uint32_t slotIova(uint32_t slot) { return kDmaIova + slot * kFrameSlot; }

    int run(unsigned level)
    {
        if (streamMode) return kErrLevel;
        rep.reset();
        failStep = 0;
        chipId = 0;
        undoLeft = 0;
        nUndo = 0;
        fs = FrameStats{};
        if (level < 1u || level > 3u) return kErrLevel;
        level_ = level;
        int r = survey();
        if (r != kOk || level == 1u) { rep.add("result=%d\n", r); return r; }
        r = level == 2u ? chipIdLevel() : frameLevel();
        rep.add("result=%d step=%d chip=0x%04x undoLeft=%u\n", r, failStep, chipId, undoLeft);
        return r;
    }

    /* Level 4. Brings the stream up (real image with auto exposure, or the colour bars); on failure everything is already
     * taken down again. */
    int streamStart(bool bars, uint32_t nowMs)
    {
        if (streamMode) return kOk;
        rep.reset();
        failStep = 0;
        chipId = 0;
        undoLeft = 0;
        nUndo = 0;
        fs = FrameStats{};
        st = StreamStats{};
        st.latest = -1;
        st.startMs = st.lastFrameMs = nowMs;
        level_ = 4;
        int r = survey();
        if (r != kOk) { rep.add("result=%d\n", r); return r; }
        if ((sv.railMask & kAllRailMask) != kAllRailMask) return fail(1, kErrCmdDb, "rails in cmd-db");
        opts = bars ? 0u : kOptRealImage;
        pinsSet = streaming = csidOn = wmOn = false;
        undoFull = false;
        wmSlot = 0;
        streamMode = true;
        rep.add("c4 stream start: %s\n", bars ? "colour bars" : "real image, auto exposure");
        if (!o.dmaUp(rep)) r = fail(9, kErrDma, "smmu window");
        else push(UndoKind::Dma, Blk::Count, 0u, 0u);
        if (r == kOk) r = powerUpAndRead();
        if (r == kOk) r = dataPathUp(true);
        if (r != kOk) {
            (void)streamStop();
            rep.add("result=%d step=%d undoLeft=%u\n", r, failStep, undoLeft);
            return r;
        }
        rep.add("c4 streaming into %u slots of %u bytes\n", kStreamSlots, kFrameSlot);
        return kOk;
    }

    /* One poll: 1 when a new frame was published (st.latest), 0 when none, an error when the stream stalled (the caller
     * then calls streamStop). busySlot is the slot a reader is copying (-1: none); it is never given to the write master. */
    int streamPoll(uint32_t nowMs, int busySlot)
    {
        if (!streamMode || !csidOn) return kErrLevel;
        const uint32_t rdi = o.rd(Blk::Csid, kCsidRdi0IrqStatus);
        const uint32_t bd = o.rd(Blk::Csid, kCsidBufDoneStatus);
        const uint32_t rx = o.rd(Blk::Csid, kCsidRxIrqStatus);
        const uint32_t top = o.rd(Blk::Csid, kCsidTopIrqStatus);
        if (rdi) o.wr(Blk::Csid, kCsidRdi0IrqClear, rdi);
        if (bd) o.wr(Blk::Csid, kCsidBufDoneClear, bd);
        if (rx) o.wr(Blk::Csid, kCsidRxIrqClear, rx);
        if (top) o.wr(Blk::Csid, kCsidTopIrqClear, top);
        if (rdi | bd | rx | top) o.wr(Blk::Csid, kCsidIrqCmd, 1u);
        st.sof += (rdi & kCsidRdiInputSof) ? 1u : 0u;
        st.eof += (rdi & kCsidRdiInputEof) ? 1u : 0u;
        st.rdiErr |= rdi & kCsidRdiErrors;
        st.rx |= rx;
        if (!(bd & kCsidBufDoneRdi0)) {
            /* The write master writes a frame only after an address + reg update; one that missed the vertical blank
             * leaves it idle. Two frame starts without a buffer done: send the current slot's address again. */
            if (st.sof >= st.rupSof + 2u) {
                o.wr(Blk::Vfe, kWm0ImageAddr, slotIova(wmSlot));
                o.wr(Blk::Csid, kCsidRegUpdate, (1u << 4) | (1u << 20));
                st.rupSof = st.sof;
                if (++st.rearms <= 4u) rep.add("c4 re-armed wm0 slot %u at sof %u (frame %u)\n", wmSlot, st.sof, st.seq);
            }
            const uint32_t limit = st.seq ? 1000u : 2500u;
            if (nowMs - st.lastFrameMs > limit) {
                o.dmaFaults(rep);
                rep.add("c4 stall: sof=%u eof=%u rdierr=%08x rx=%08x vfe addr=%08x wrviol=%08x ovf=%08x\n", st.sof, st.eof,
                        st.rdiErr, st.rx, o.rd(Blk::Vfe, kWm0AddrStatus0), o.rd(Blk::Vfe, kVfeBusWrViolation),
                        o.rd(Blk::Vfe, kVfeBusWrOverflow));
                return fail(18, kErrStall, st.seq ? "frames stopped" : "no first frame");
            }
            return 0;
        }
        const uint32_t done = wmSlot;
        uint32_t next = done;
        for (uint32_t i = 1; i < kStreamSlots; ++i) {
            const uint32_t c = (done + i) % kStreamSlots;
            if ((int)c != busySlot) { next = c; break; }
        }
        /* the next address first: it must reach the write master before the next frame starts */
        o.wr(Blk::Vfe, kWm0ImageAddr, slotIova(next));
        o.wr(Blk::Csid, kCsidRegUpdate, (1u << 4) | (1u << 20));
        wmSlot = next;
        st.rupSof = st.sof;
        if (st.seq && nowMs - st.lastFrameMs > st.maxGapMs) st.maxGapMs = nowMs - st.lastFrameMs;
        if (st.sof > st.seq + 1u + st.late) ++st.late;
        ++st.slotWrites[done];
        st.latest = (int)done;
        ++st.seq;
        st.lastFrameMs = nowMs;
        o.dmaSyncRange(done * kFrameSlot, kFrameBytes);
        measure(done);
        const uint32_t aeStart = o.nowMs();
        autoExposure();
        const uint32_t aeMs = o.nowMs() - aeStart;
        if (aeMs > st.aeMaxMs) st.aeMaxMs = aeMs;
        return 1;
    }

    int streamStop()
    {
        if (!streamMode) return kOk;
        stopStream();
        if (pinsSet) pinOut(kGpioReset, false, false);
        if (undoFull) rep.add("c4 undo record overflowed\n");
        undoLeft = unwind() + (undoFull ? 1u : 0u);
        rep.add("c4 stopped after %u frame(s), late %u, re-armed %u, max gap %u ms, ae max %u ms: undo left %u\n", st.seq,
                st.late, st.rearms, st.maxGapMs, st.aeMaxMs, undoLeft);
        streamMode = false;
        return undoLeft ? kErrUndo : kOk;
    }

private:
    Ops &o;
    unsigned level_ = 0;
    bool pinsSet = false;
    bool streaming = false, csidOn = false, wmOn = false;
    bool streamMode = false;
    uint32_t wmSlot = 0;

    /* ---------------- undo record ---------------- */
    enum class UndoKind : uint8_t { Reg, Branch, Rcg, Gdsc, Rail, Pll, Dma };
    struct Undo { UndoKind kind; Blk blk; uint32_t off; uint32_t value; const char *name; };
    Undo undo[96];
    unsigned nUndo = 0;

    bool undoFull = false;
    void push(UndoKind k, Blk b, uint32_t off, uint32_t v, const char *name = nullptr)
    {
        if (nUndo < sizeof(undo) / sizeof(undo[0])) undo[nUndo++] = Undo{ k, b, off, v, name };
        else undoFull = true;
    }

    /* ---------------- level 1 ---------------- */
    int survey()
    {
        const unsigned nb = level_ >= 3u ? (unsigned)Blk::Count : (unsigned)Blk::Csiphy;
        for (unsigned b = 0; b < nb; ++b)
            if (!o.mapped((Blk)b)) { rep.add("survey: window %u unmapped\n", b); return kErrNoWindow; }

        sv = SurveyData{};
        sv.gccAhb = o.rd(Blk::Gcc, kGccCameraAhbCbcr);
        sv.gccXo = o.rd(Blk::Gcc, kGccCameraXoCbcr);
        sv.gccHfAxi = o.rd(Blk::Gcc, kGccCameraHfAxi);
        sv.gccSfAxi = o.rd(Blk::Gcc, kGccCameraSfAxi);
        rep.add("gcc ahb=%08x xo=%08x hfaxi=%08x sfaxi=%08x\n", sv.gccAhb, sv.gccXo, sv.gccHfAxi, sv.gccSfAxi);

        sv.camccReadable = (sv.gccAhb & kCbcrClkOff) == 0u;
        if (sv.camccReadable) {
            sv.titan = o.rd(Blk::Camcc, kCamTitanTopGdscr);
            sv.titanCfg = o.rd(Blk::Camcc, kCamTitanTopGdscr + kGdscCfgOff);
            sv.gdscClk = o.rd(Blk::Camcc, kCamGdscClkCbcr);
            sv.coreAhb = o.rd(Blk::Camcc, kCamCoreAhbCbcr);
            sv.cpasAhb = o.rd(Blk::Camcc, kCamCpasAhbCbcr);
            sv.camnocNrt = o.rd(Blk::Camcc, kCamCamnocNrtCbcr);
            sv.cci1Cbcr = o.rd(Blk::Camcc, kCamCci1Cbcr);
            sv.cci1Rcg = o.rd(Blk::Camcc, kCamCci1Rcg);
            sv.cci1Cfg = o.rd(Blk::Camcc, kCamCci1Rcg + kRcgCfgOff);
            sv.mclk4Cbcr = o.rd(Blk::Camcc, kCamMclk4Cbcr);
            sv.mclk4Rcg = o.rd(Blk::Camcc, kCamMclk4Rcg);
            sv.mclk4Cfg = o.rd(Blk::Camcc, kCamMclk4Rcg + kRcgCfgOff);
            sv.slowAhbRcg = o.rd(Blk::Camcc, kCamSlowAhbRcg);
            sv.slowAhbCfg = o.rd(Blk::Camcc, kCamSlowAhbRcg + kRcgCfgOff);
            sv.pll0 = o.rd(Blk::Camcc, kCamPll0Mode);
            sv.pll2 = o.rd(Blk::Camcc, kCamPll2Mode);
            sv.pll8 = o.rd(Blk::Camcc, kCamPll8Mode);
            rep.add("camcc titan=%08x/%08x gdscclk=%08x core=%08x cpas=%08x nrt=%08x\n", sv.titan, sv.titanCfg, sv.gdscClk,
                    sv.coreAhb, sv.cpasAhb, sv.camnocNrt);
            rep.add("camcc cci1=%08x rcg=%08x/%08x mclk4=%08x rcg=%08x/%08x slowahb=%08x/%08x pll0=%08x pll2=%08x pll8=%08x\n",
                    sv.cci1Cbcr, sv.cci1Rcg, sv.cci1Cfg, sv.mclk4Cbcr, sv.mclk4Rcg, sv.mclk4Cfg, sv.slowAhbRcg, sv.slowAhbCfg,
                    sv.pll0, sv.pll2, sv.pll8);
        } else {
            rep.add("camcc gated: GCC camera AHB off\n");
        }

        sv.cciReadable = sv.camccReadable && (sv.titan & kGdscPwrOn) && !(sv.cci1Cbcr & kCbcrClkOff) &&
                         !(sv.cpasAhb & kCbcrClkOff);
        if (sv.cciReadable) {
            sv.cciVersion = o.rd(Blk::Cci1, kCciHwVersion);
            rep.add("cci1 hw=%08x\n", sv.cciVersion);
        } else {
            rep.add("cci1 gated\n");
        }

        rep.add("tlmm");
        for (unsigned i = 0; i < 5u; ++i) {
            sv.pinCfg[i] = o.rd(Blk::Tlmm, tlmmPin(kPins[i]) + kTlmmCfg);
            sv.pinIo[i] = o.rd(Blk::Tlmm, tlmmPin(kPins[i]) + kTlmmIo);
            rep.add(" g%u=%04x/%x", kPins[i], sv.pinCfg[i], sv.pinIo[i]);
        }
        rep.add("\n");

        rep.add("cmddb");
        for (unsigned i = 0; i < kRailCount; ++i) {
            const RailSpec &r = i < kSensorRailCount ? kSensorRails[i] : kCsiphyRails[i - kSensorRailCount];
            if (o.rpmhAddr(r.cmdDb, &sv.railAddr[i])) sv.railMask |= 1u << i;
            rep.add(" %s=%05x", r.cmdDb, sv.railAddr[i]);
        }
        o.rpmhAddr("mmcx.lvl", &sv.mmcxAddr);
        o.rpmhAddr("mxc.lvl", &sv.mxcAddr);
        rep.add(" mmcx=%05x mxc=%05x\n", sv.mmcxAddr, sv.mxcAddr);
        return kOk;
    }

    /* ---------------- clock / power primitives ---------------- */
    bool pollMask(Blk b, uint32_t off, uint32_t mask, uint32_t want, uint32_t tries, uint32_t us)
    {
        for (uint32_t i = 0; i < tries; ++i) {
            if ((o.rd(b, off) & mask) == want) return true;
            o.udelay(us);
        }
        return (o.rd(b, off) & mask) == want;
    }

    /* Turns a branch on and records it; a branch already enabled by someone else is left alone. */
    bool branchOn(Blk b, uint32_t off, bool checkHalt)
    {
        const uint32_t v = o.rd(b, off);
        if (!(v & kCbcrEnable)) {
            o.wr(b, off, v | kCbcrEnable);
            push(UndoKind::Branch, b, off, checkHalt ? 1u : 0u);
        }
        if (!checkHalt || (o.rd(b, off) & kCbcrHwCtl)) return true;
        return pollMask(b, off, kCbcrClkOff, 0u, 500u, 2u);
    }

    void branchOff(Blk b, uint32_t off, bool checkHalt)
    {
        o.wr(b, off, o.rd(b, off) & ~kCbcrEnable);
        if (checkHalt) (void)pollMask(b, off, kCbcrClkOff, kCbcrClkOff, 500u, 2u);
    }

    /* Puts an RCG on TCXO / 1 (source 0, divider bypass, no M/N) unless it already is; records the old configuration. */
    bool rcgToXo(uint32_t cmd)
    {
        const uint32_t cfg = o.rd(Blk::Camcc, cmd + kRcgCfgOff);
        const uint32_t want = cfg & ~(kRcgCfgSrcMask | kRcgCfgDivMask | kRcgCfgModeMask);
        if (cfg == want) return true;
        push(UndoKind::Rcg, Blk::Camcc, cmd, cfg);
        o.wr(Blk::Camcc, cmd + kRcgCfgOff, want);
        o.wr(Blk::Camcc, cmd, o.rd(Blk::Camcc, cmd) | kRcgCmdUpdate);
        return pollMask(Blk::Camcc, cmd, kRcgCmdUpdate, 0u, 500u, 2u);
    }

    void rcgRestore(uint32_t cmd, uint32_t cfg)
    {
        /* Forced on while it switches, as Linux parks its shared RCGs: the update then completes whether or not a branch
         * below still runs. */
        const uint32_t was = o.rd(Blk::Camcc, cmd) & kRcgCmdRootEn;
        o.wr(Blk::Camcc, cmd, o.rd(Blk::Camcc, cmd) | kRcgCmdRootEn);
        o.wr(Blk::Camcc, cmd + kRcgCfgOff, cfg);
        o.wr(Blk::Camcc, cmd, o.rd(Blk::Camcc, cmd) | kRcgCmdUpdate);
        if (!pollMask(Blk::Camcc, cmd, kRcgCmdUpdate, 0u, 500u, 2u)) {
            /* The as-found source is not running (a PLL firmware left off), so the switch can never complete. Park on
             * TCXO instead, as Linux parks a disabled shared RCG, rather than leave a switch pending. */
            o.wr(Blk::Camcc, cmd + kRcgCfgOff, cfg & ~(kRcgCfgSrcMask | kRcgCfgDivMask | kRcgCfgModeMask));
            o.wr(Blk::Camcc, cmd, o.rd(Blk::Camcc, cmd) | kRcgCmdUpdate);
            (void)pollMask(Blk::Camcc, cmd, kRcgCmdUpdate, 0u, 500u, 2u);
            rep.add("rcg %05x: as-found cfg %08x has no running source; parked on TCXO\n", cmd, cfg);
        }
        if (!was) o.wr(Blk::Camcc, cmd, o.rd(Blk::Camcc, cmd) & ~kRcgCmdRootEn);
    }

    /* Sets an RCG to source src, divider field divField, no M/N; forced on while it switches; records the old cfg. */
    bool rcgSet(uint32_t cmd, uint32_t src, uint32_t divField)
    {
        const uint32_t cfg = o.rd(Blk::Camcc, cmd + kRcgCfgOff);
        const uint32_t want = (cfg & ~(kRcgCfgSrcMask | kRcgCfgDivMask | kRcgCfgModeMask)) | src << 8 | divField;
        if (cfg == want) return true;
        push(UndoKind::Rcg, Blk::Camcc, cmd, cfg);
        const uint32_t was = o.rd(Blk::Camcc, cmd) & kRcgCmdRootEn;
        o.wr(Blk::Camcc, cmd, o.rd(Blk::Camcc, cmd) | kRcgCmdRootEn);
        o.wr(Blk::Camcc, cmd + kRcgCfgOff, want);
        o.wr(Blk::Camcc, cmd, o.rd(Blk::Camcc, cmd) | kRcgCmdUpdate);
        const bool ok = pollMask(Blk::Camcc, cmd, kRcgCmdUpdate, 0u, 500u, 2u);
        if (!was) o.wr(Blk::Camcc, cmd, o.rd(Blk::Camcc, cmd) & ~kRcgCmdRootEn);
        return ok && (o.rd(Blk::Camcc, cmd + kRcgCfgOff) & (kRcgCfgSrcMask | kRcgCfgDivMask)) == (src << 8 | divField);
    }

    /* CAMCC alpha PLL (lucid OLE): Linux's configure (only when not already running) and enable. */
    bool pllUp(uint32_t base, const PllWrite *cfg, unsigned count, const char *name)
    {
        const uint32_t mode = o.rd(Blk::Camcc, base), op = o.rd(Blk::Camcc, base + kPllOpmode);
        const uint32_t user = o.rd(Blk::Camcc, base + kPllUserCtl);
        rep.add("c3 %s as found mode=%08x op=%x user=%08x l=%08x\n", name, mode, op, user, o.rd(Blk::Camcc, base + kPllL));
        if (user & kPllVoteRun) { rep.add("c3 %s in FSM vote mode: not driven\n", name); return false; }
        if ((op & kPllOpRun) && (mode & kPllModeOutctrl)) {
            rep.add("c3 %s already running: left alone\n", name);
            return (mode & kPllLockDet) != 0u && (user & kPllOutMask) == kPllOutMask;
        }
        /* undo, popped in reverse: disable, the configuration words, OPMODE, MODE (as found) */
        push(UndoKind::Reg, Blk::Camcc, base, mode);
        push(UndoKind::Reg, Blk::Camcc, base + kPllOpmode, op);
        for (unsigned i = 0; i < count; ++i)
            push(UndoKind::Reg, Blk::Camcc, base + cfg[i].off, o.rd(Blk::Camcc, base + cfg[i].off));
        push(UndoKind::Pll, Blk::Camcc, base, 0u);
        for (unsigned i = 0; i < count; ++i) o.wr(Blk::Camcc, base + cfg[i].off, cfg[i].val);
        o.wr(Blk::Camcc, base, o.rd(Blk::Camcc, base) & ~kPllModeOutctrl);
        o.wr(Blk::Camcc, base + kPllOpmode, kPllOpStandby);
        o.wr(Blk::Camcc, base, o.rd(Blk::Camcc, base) | kPllModeResetN);
        /* enable */
        o.wr(Blk::Camcc, base + kPllOpmode, kPllOpRun);
        if (!pollMask(Blk::Camcc, base, kPllLockDet, kPllLockDet, 1000u, 2u)) {
            rep.add("c3 %s no lock: mode=%08x\n", name, o.rd(Blk::Camcc, base));
            return false;
        }
        o.wr(Blk::Camcc, base + kPllUserCtl, o.rd(Blk::Camcc, base + kPllUserCtl) | kPllOutMask);
        o.wr(Blk::Camcc, base, o.rd(Blk::Camcc, base) | kPllModeOutctrl);
        rep.add("c3 %s locked mode=%08x\n", name, o.rd(Blk::Camcc, base));
        return true;
    }

    bool pll0Up()
    {
        return pllUp(kCamPll0Mode, kPll0Config, sizeof(kPll0Config) / sizeof(kPll0Config[0]), "pll0");
    }

    bool pll3Up()
    {
        return pllUp(kCamPll3Mode, kPll3Config, sizeof(kPll3Config) / sizeof(kPll3Config[0]), "pll3");
    }

    void pllDown(uint32_t base)
    {
        o.wr(Blk::Camcc, base, o.rd(Blk::Camcc, base) & ~kPllModeOutctrl);
        o.udelay(1u);
        o.wr(Blk::Camcc, base + kPllUserCtl, o.rd(Blk::Camcc, base + kPllUserCtl) & ~kPllOutMask);
        o.wr(Blk::Camcc, base + kPllOpmode, kPllOpStandby);
    }

    bool gdscOn(uint32_t gdscr)
    {
        const uint32_t v = o.rd(Blk::Camcc, gdscr);
        if (v & kGdscPwrOn) return true; /* already on: someone else's, leave it */
        push(UndoKind::Gdsc, Blk::Camcc, gdscr, v);
        o.wr(Blk::Camcc, gdscr, v & ~kGdscSwCollapse);
        if (!pollMask(Blk::Camcc, gdscr + kGdscCfgOff, kGdscCfgUpDone, kGdscCfgUpDone, 1000u, 2u)) return false;
        o.wr(Blk::Camcc, gdscr, o.rd(Blk::Camcc, gdscr) | kGdscRetainFf);
        return (o.rd(Blk::Camcc, gdscr) & kGdscPwrOn) != 0u;
    }

    bool gdscOff(uint32_t gdscr)
    {
        o.wr(Blk::Camcc, gdscr, o.rd(Blk::Camcc, gdscr) | kGdscSwCollapse);
        return pollMask(Blk::Camcc, gdscr + kGdscCfgOff, kGdscCfgDownDone, kGdscCfgDownDone, 1000u, 2u);
    }

    void pinSet(uint32_t gpio, uint32_t cfg)
    {
        const uint32_t off = tlmmPin(gpio) + kTlmmCfg;
        const uint32_t was = o.rd(Blk::Tlmm, off);
        push(UndoKind::Reg, Blk::Tlmm, off, was);
        if (was & kTlmmEgpioPresent) cfg |= kTlmmEgpioPresent | kTlmmEgpioEnable;
        o.wr(Blk::Tlmm, off, cfg);
    }

    void pinOut(uint32_t gpio, bool high, bool record)
    {
        const uint32_t off = tlmmPin(gpio) + kTlmmIo;
        const uint32_t v = o.rd(Blk::Tlmm, off);
        if (record) push(UndoKind::Reg, Blk::Tlmm, off, v);
        o.wr(Blk::Tlmm, off, high ? (v | kTlmmIoOut) : (v & ~kTlmmIoOut));
    }

    bool railOn(const RailSpec &r)
    {
        if (!o.rpmhWrite(r.cmdDb, kVrmMode, kVrmModeHpm)) return false;
        if (!o.rpmhWrite(r.cmdDb, kVrmVoltage, r.mv)) return false;
        push(UndoKind::Rail, Blk::Count, 0u, 0u, r.cmdDb);
        return o.rpmhWrite(r.cmdDb, kVrmEnable, 1u);
    }

    /* Runs the undo record backwards. Returns the number of entries that did not complete. */
    uint32_t unwind()
    {
        uint32_t left = 0;
        while (nUndo > 0u) {
            const Undo &u = undo[--nUndo];
            switch (u.kind) {
            case UndoKind::Reg: o.wr(u.blk, u.off, u.value); break;
            case UndoKind::Branch: branchOff(u.blk, u.off, u.value != 0u); break;
            case UndoKind::Rcg: rcgRestore(u.off, u.value); break;
            case UndoKind::Gdsc:
                if (!gdscOff(u.off)) ++left;
                o.wr(Blk::Camcc, u.off, u.value | kGdscSwCollapse); /* as found (RETAIN_FF was ours) */
                break;
            case UndoKind::Rail: if (!o.rpmhWrite(u.name, kVrmEnable, 0u)) ++left; break;
            case UndoKind::Pll: pllDown(u.off); break;
            case UndoKind::Dma: if (!o.dmaDown(rep)) ++left; break;
            }
        }
        return left;
    }

    /* ---------------- CCI1, master 1, polled ---------------- */
    static constexpr uint32_t M = kCciMasterSensor;

    void cciClearIrq(uint32_t bits)
    {
        o.wr(Blk::Cci1, kCciIrqClear0, bits);
        o.wr(Blk::Cci1, kCciIrqGlobalClear, 1u);
    }

    /* Waits for any of want, or an error of master 1. Returns the status seen (0 on timeout). */
    uint32_t cciWait(uint32_t want, uint32_t ms)
    {
        for (uint32_t i = 0; i < ms * 10u; ++i) {
            const uint32_t s = o.rd(Blk::Cci1, kCciIrqStatus0);
            if (s & (want | kCciIrqM1Error)) { cciClearIrq(s); return s; }
            o.udelay(100u);
        }
        return 0u;
    }

    int cciReset()
    {
        o.wr(Blk::Cci1, kCciIrqMask0, kCciIrqMaskAll);
        cciClearIrq(0xFFFFFFFFu);
        o.wr(Blk::Cci1, kCciResetCmd, kCciResetAll);
        if (!(cciWait(kCciIrqRstDone, 100u) & kCciIrqRstDone)) return kErrCciReset;
        /* The reset clears the interrupt mask; without it the queue REPORT/RD_DONE bits never latch (tablet 552c run:
         * RST_DONE seen, then the first queue timed out). Linux writes the mask in cci_init, after the reset. */
        o.wr(Blk::Cci1, kCciIrqMask0, kCciIrqMaskAll);
        const CciTiming &t = kCciFast19M2;
        o.wr(Blk::Cci1, cciSclCtl(M), (uint32_t)t.thigh << 16 | t.tlow);
        o.wr(Blk::Cci1, cciSdaCtl0(M), (uint32_t)t.tsuSto << 16 | t.tsuSta);
        o.wr(Blk::Cci1, cciSdaCtl1(M), (uint32_t)t.thdDat << 16 | t.thdSta);
        o.wr(Blk::Cci1, cciSdaCtl2(M), t.tbuf);
        o.wr(Blk::Cci1, cciMiscCtl(M), (uint32_t)t.stretch << 8 | (uint32_t)t.trdhld << 4 | t.tsp);
        return kOk;
    }

    /* After an error: halt master 1, then reset its queues (Linux does this from its interrupt handler). */
    void cciRecover()
    {
        o.wr(Blk::Cci1, kCciHaltReq, 1u << M);
        if (cciWait(kCciIrqM1HaltAck, 100u) & kCciIrqM1HaltAck) {
            o.wr(Blk::Cci1, kCciResetCmd, kCciResetM1);
            (void)cciWait(kCciIrqRstDone, 100u);
        }
        o.wr(Blk::Cci1, kCciIrqMask0, kCciIrqMaskAll);
    }

    int cciRun(uint32_t q, uint32_t want)
    {
        o.wr(Blk::Cci1, cciExecWords(M, q), o.rd(Blk::Cci1, cciCurWords(M, q)));
        o.wr(Blk::Cci1, kCciQueueStart, 1u << (M * 2u + q));
        const uint32_t s = cciWait(want, 100u);
        if (s == 0u) {
            rep.add("cci q%u timeout: mask=%08x raw=%08x cur=%u cmd=%08x rpt=%08x sda=%x scl=%x rst=%x\n", q,
                    o.rd(Blk::Cci1, kCciIrqMask0), o.rd(Blk::Cci1, kCciIrqStatus0), o.rd(Blk::Cci1, cciCurWords(M, q)),
                    o.rd(Blk::Cci1, cciCurCmd(M, q)), o.rd(Blk::Cci1, cciReportStatus(M, q)),
                    o.rd(Blk::Tlmm, tlmmPin(kGpioCciSda) + kTlmmIo), o.rd(Blk::Tlmm, tlmmPin(kGpioCciScl) + kTlmmIo),
                    o.rd(Blk::Tlmm, tlmmPin(kGpioReset) + kTlmmIo));
            rep.add("pins cfg sda=%04x scl=%04x rst=%04x mclk=%04x\n", o.rd(Blk::Tlmm, tlmmPin(kGpioCciSda)),
                    o.rd(Blk::Tlmm, tlmmPin(kGpioCciScl)), o.rd(Blk::Tlmm, tlmmPin(kGpioReset)),
                    o.rd(Blk::Tlmm, tlmmPin(kGpioMclk4)));
            cciRecover();
            return kErrCciTimeout;
        }
        if (s & kCciIrqM1Error) {
            rep.add("cci q%u error: status=%08x\n", q, s);
            cciRecover();
            return (s & (kCciIrqM1Q0Nack | kCciIrqM1Q1Nack)) ? kErrCciNack : kErrCciIo;
        }
        return kOk;
    }

    /* Leaves the queue empty before loading it (Linux's validate step). */
    int cciDrain(uint32_t q)
    {
        const uint32_t n = o.rd(Blk::Cci1, cciCurWords(M, q));
        if (n == (q == 0u ? kCciQueue0Size : kCciQueue1Size)) return kErrCciIo;
        if (n == 0u) return kOk;
        o.wr(Blk::Cci1, cciLoadData(M, q), kCciCmdReport | kCciReportIrqEn);
        return cciRun(q, q == 0u ? kCciIrqM1Q0Report : kCciIrqM1Q1Report);
    }

    int cciWrite(uint8_t addr, const uint8_t *buf, uint32_t len)
    {
        if (len > 10u) return kErrCciIo;
        int r = cciDrain(0u);
        if (r != kOk) return r;
        o.wr(Blk::Cci1, cciLoadData(M, 0u), kCciCmdSetParam | (uint32_t)(addr & 0x7Fu) << 4);
        uint8_t load[12] = {};
        uint32_t n = 0;
        load[n++] = (uint8_t)(kCciCmdWrite | len << 4);
        for (uint32_t i = 0; i < len; ++i) load[n++] = buf[i];
        for (uint32_t i = 0; i < n; i += 4u)
            o.wr(Blk::Cci1, cciLoadData(M, 0u),
                 (uint32_t)load[i] | (uint32_t)load[i + 1u] << 8 | (uint32_t)load[i + 2u] << 16 | (uint32_t)load[i + 3u] << 24);
        o.wr(Blk::Cci1, cciLoadData(M, 0u), kCciCmdReport | kCciReportIrqEn);
        return cciRun(0u, kCciIrqM1Q0Report);
    }

    int cciRead(uint8_t addr, uint8_t *buf, uint32_t len)
    {
        if (len == 0u || len > 11u) return kErrCciIo;
        int r = cciDrain(1u);
        if (r != kOk) return r;
        o.wr(Blk::Cci1, cciLoadData(M, 1u), kCciCmdSetParam | (uint32_t)(addr & 0x7Fu) << 4);
        o.wr(Blk::Cci1, cciLoadData(M, 1u), kCciCmdRead | len << 4);
        r = cciRun(1u, kCciIrqM1RdDone | kCciIrqM1Q1Report);
        if (r != kOk) return r;
        uint32_t words = o.rd(Blk::Cci1, cciReadLevel(M));
        if (words != len / 4u + 1u) { rep.add("cci read level %u for %u bytes\n", words, len); return kErrCciIo; }
        uint32_t idx = 0;
        bool first = true;
        while (words--) {
            const uint32_t v = o.rd(Blk::Cci1, cciReadData(M));
            for (uint32_t i = 0; i < 4u && idx < len; ++i) {
                if (first) { first = false; continue; } /* the first byte is not data */
                buf[idx++] = (uint8_t)(v >> (8u * i));
            }
        }
        return kOk;
    }

    int sensorRead16(uint16_t reg, uint16_t *out)
    {
        const uint8_t a[2] = { (uint8_t)(reg >> 8), (uint8_t)reg };
        int r = cciWrite(kOvI2cAddr, a, 2u);
        if (r != kOk) return r;
        uint8_t d[2] = {};
        r = cciRead(kOvI2cAddr, d, 2u);
        if (r == kOk) *out = (uint16_t)(d[0] << 8 | d[1]);
        return r;
    }

    /* ---------------- level 2 ---------------- */
    int fail(int step, int r, const char *what)
    {
        failStep = step;
        rep.add("c%u step %d (%s) failed: %d\n", level_, step, what, r);
        return r;
    }

    int chipIdLevel()
    {
        if ((sv.railMask & kSensorRailMask) != kSensorRailMask) return fail(1, kErrCmdDb, "sensor rails in cmd-db");
        pinsSet = false;
        int r = powerUpAndRead();
        /* Power-down, whatever happened: reset asserted first (the sensor's power-off order), then the record backwards. */
        if (pinsSet) pinOut(kGpioReset, false, false);
        undoLeft = unwind();
        rep.add("c2 down: undo left %u\n", undoLeft);
        if (r == kOk && undoLeft) r = kErrUndo;
        return r;
    }

    int powerUpAndRead()
    {
        /* 2: GCC's camera AHB and XO (always-on in Linux) and the camera NoC's AXI branches. */
        if (!branchOn(Blk::Gcc, kGccCameraAhbCbcr, true)) return fail(2, kErrGccAhbOff, "gcc camera ahb");
        if (!branchOn(Blk::Gcc, kGccCameraXoCbcr, true)) return fail(2, kErrBranch, "gcc camera xo");
        (void)branchOn(Blk::Gcc, kGccCameraHfAxi, false);
        (void)branchOn(Blk::Gcc, kGccCameraSfAxi, false);

        /* 3: CAMCC's power domains, MMCX and MXC, at their highest level as the video kext votes them; never unvoted. */
        const bool mmcx = o.rpmhArcMax("mmcx.lvl");
        const bool mxc = o.rpmhArcMax("mxc.lvl");
        rep.add("c2 arc mmcx=%u mxc=%u\n", mmcx, mxc);

        /* 4: TITAN_TOP and the clocks CCI1 needs (camnoc_axi, cpas_ahb, cci), all from TCXO. */
        if (!branchOn(Blk::Camcc, kCamGdscClkCbcr, true)) return fail(4, kErrBranch, "gdsc clk");
        if (!gdscOn(kCamTitanTopGdscr)) return fail(4, kErrGdsc, "titan top gdsc");
        if (!rcgToXo(kCamSlowAhbRcg)) return fail(4, kErrRcg, "slow ahb rcg");
        if (!rcgToXo(kCamCamnocAxiRcg)) return fail(4, kErrRcg, "camnoc axi rcg");
        if (!rcgToXo(kCamCci1Rcg)) return fail(4, kErrRcg, "cci1 rcg");
        if (!branchOn(Blk::Camcc, kCamCoreAhbCbcr, false)) return fail(4, kErrBranch, "core ahb");
        if (!branchOn(Blk::Camcc, kCamCpasAhbCbcr, true)) return fail(4, kErrBranch, "cpas ahb");
        if (!branchOn(Blk::Camcc, kCamCamnocNrtCbcr, true)) return fail(4, kErrBranch, "camnoc nrt");
        if (!branchOn(Blk::Camcc, kCamCci1Cbcr, true)) return fail(4, kErrBranch, "cci1");
        rep.add("c2 titan=%08x cci1=%08x cpas=%08x\n", o.rd(Blk::Camcc, kCamTitanTopGdscr), o.rd(Blk::Camcc, kCamCci1Cbcr),
                o.rd(Blk::Camcc, kCamCpasAhbCbcr));

        /* 5: pins. Reset driven low (asserted) before its output is enabled; the privacy LED on while the sensor is powered. */
        pinOut(kGpioReset, false, true);
        pinSet(kGpioReset, kTlmmOe);
        pinsSet = true;
        if (kHasCameraLed) {
            pinOut(kGpioLed, true, true);
            pinSet(kGpioLed, kTlmmOe);
        }
        pinSet(kGpioCciSda, 3u | 1u << kTlmmFuncShift | kTlmmI2cPull);
        pinSet(kGpioCciScl, 3u | 1u << kTlmmFuncShift | kTlmmI2cPull);
        pinSet(kGpioMclk4, 1u << kTlmmFuncShift | 7u << kTlmmDrvShift);

        /* 6: CCI1 reset and master 1's timing. */
        sv.cciVersion = o.rd(Blk::Cci1, kCciHwVersion);
        rep.add("c2 cci1 hw=%08x\n", sv.cciVersion);
        int r = cciReset();
        if (r != kOk) return fail(6, r, "cci reset");

        /* 7: the sensor: MCLK4 at 19.2 MHz, rails dovdd/avdd/dvdd, 2 ms, reset released, 5 ms. */
        if (!rcgToXo(kCamMclk4Rcg)) return fail(7, kErrRcg, "mclk4 rcg");
        if (!branchOn(Blk::Camcc, kCamMclk4Cbcr, true)) return fail(7, kErrBranch, "mclk4");
        for (const RailSpec &rail : kSensorRails)
            if (!railOn(rail)) return fail(7, kErrRail, rail.cmdDb);
        o.udelay(kOvResetAssertUs);
        pinOut(kGpioReset, true, false);
        o.udelay(kOvResetReleaseUs);

        /* 8: the chip ID. */
        uint16_t id = 0;
        r = sensorRead16(kOvRegChipId, &id);
        if (r != kOk) return fail(8, r, "chip id read");
        chipId = id;
        rep.add("c2 chip id=0x%04x (want 0x%04x)\n", id, kOvChipId);
        if (id != kOvChipId) return fail(8, kErrChipId, "chip id value");
        return kOk;
    }

    /* ---------------- level 3 ---------------- */
    int sensorWrite(uint16_t reg, uint32_t val, uint32_t bytes)
    {
        uint8_t b[5] = { (uint8_t)(reg >> 8), (uint8_t)reg };
        for (uint32_t i = 0; i < bytes; ++i) b[2u + i] = (uint8_t)(val >> (8u * (bytes - 1u - i)));
        return cciWrite(kOvI2cAddr, b, 2u + bytes);
    }

    int sensorRead8(uint16_t reg, uint8_t *out)
    {
        const uint8_t a[2] = { (uint8_t)(reg >> 8), (uint8_t)reg };
        int r = cciWrite(kOvI2cAddr, a, 2u);
        if (r == kOk) r = cciRead(kOvI2cAddr, out, 1u);
        return r;
    }

    int frameLevel()
    {
        if ((sv.railMask & kAllRailMask) != kAllRailMask) return fail(1, kErrCmdDb, "rails in cmd-db");
        pinsSet = streaming = csidOn = wmOn = false;
        undoFull = false;
        wmSlot = 0;
        const bool dmaOnly = (opts & kOptDmaOnly) != 0u;
        const bool useWm = dmaOnly || !(opts & kOptNoWriteMaster);
        rep.add("c3 opts=%x %s%s%s%s\n", opts, (opts & kOptRealImage) ? "real-image" : "test-pattern",
                (opts & kOptWrapperPath) ? " wrapper" : "", useWm ? "" : " no-wm", dmaOnly ? " dma-only" : "");
        int r = kOk;
        /* 9a: the DMA window first, so that its teardown is the last undo entry, after the GDSC collapse. */
        if (useWm) {
            if (!o.dmaUp(rep)) {
                r = fail(9, kErrDma, "smmu window");
            } else {
                push(UndoKind::Dma, Blk::Count, 0u, 0u);
                uint8_t *va = o.dmaVa();
                for (uint32_t i = 0; i < kDmaBytes; ++i) va[i] = kDmaFill;
                o.dmaSync();
                uint32_t bad = 0;
                for (uint32_t i = 0; i < kDmaBytes; ++i) bad += va[i] != kDmaFill;
                rep.add("c3 dma buffer filled, %u bytes differ\n", bad);
            }
        }
        if (dmaOnly) {
            if (r == kOk) o.dmaFaults(rep);
            undoLeft = unwind() + (undoFull ? 1u : 0u);
            rep.add("c3 down: undo left %u\n", undoLeft);
            if (r == kOk && undoLeft) r = kErrUndo;
            return r;
        }
        if (r == kOk) r = powerUpAndRead();
        if (r == kOk) r = dataPathUp(useWm);
        if (r == kOk) r = capture(useWm);
        stopStream();
        if (r == kOk && useWm) analyse();
        if (pinsSet) pinOut(kGpioReset, false, false);
        if (undoFull) rep.add("c3 undo record overflowed\n");
        rep.add("c3 unwinding %u entries\n", nUndo);
        undoLeft = unwind() + (undoFull ? 1u : 0u);
        rep.add("c3 down: undo left %u\n", undoLeft);
        if (r == kOk && undoLeft) r = kErrUndo;
        return r;
    }

    int dataPathUp(bool useWm)
    {
        /* 9: the CSIPHY's rails (used by nothing else). */
        for (const RailSpec &rail : kCsiphyRails)
            if (!railOn(rail)) return fail(9, kErrRail, rail.cmdDb);

        /* The full IFE0 on ASUS is gated by its own child GDSC; the lite instance has no such gate. */
        if (X1E_MACHINE_ASUS_VIVOBOOK_S15 && !gdscOn(kCamIfe0Gdscr))
            return fail(9, kErrGdsc, "ife0 gdsc");

        /* 10: PLL0 (and PLL3 for full IFE0), then the path's RCGs and branches. */
        if (!pll0Up()) return fail(10, kErrPll, "camcc pll0");
        if (X1E_MACHINE_ASUS_VIVOBOOK_S15 && !pll3Up()) return fail(10, kErrPll, "camcc pll3");
        if (!rcgSet(kCamFastAhbRcg, 0u, 0u)) return fail(10, kErrRcg, "fast ahb rcg");
        for (const RcgSet &g : kC3Rcgs)
            if (!rcgSet(g.cmd, g.src, g.divField)) return fail(10, kErrRcg, g.name);
        for (const BranchSpec &br : kC3Branches)
            if (!branchOn(Blk::Camcc, br.cbcr, true)) return fail(10, kErrBranch, br.name);

        /* 11: versions; the CSIPHY's revision shows in status 12..15 while CTRL6 SHOW_REV_ID is set. */
        o.wr(Blk::Csiphy, phyCtrl(6), kPhyCtrl6ShowRevId);
        uint32_t phyRev = 0;
        for (uint32_t i = 0; i < 4u; ++i) phyRev |= (o.rd(Blk::Csiphy, phyStatus(12u + i)) & 0xFFu) << (8u * i);
        rep.add("c3 hw csiphy=%08x csid=%08x vfe=%08x\n", phyRev, o.rd(Blk::Csid, kCsidHwVersion),
                o.rd(Blk::Vfe, kVfeHwVersion));

        /* 12: CSIPHY4: reset, lanes (common block, then the X1E lane table with the settle count), PHY irqs masked. */
        push(UndoKind::Reg, Blk::Csiphy, phyCtrl(6), 0u);
        push(UndoKind::Reg, Blk::Csiphy, phyCtrl(5), 0u);
        o.wr(Blk::Csiphy, phyCtrl(0), 1u);
        o.udelay(5000u);
        o.wr(Blk::Csiphy, phyCtrl(0), 0u);
        uint32_t lanes = kPhyCtrl5ClkEnable;
        for (uint32_t pos : kPhyDataLanePos) lanes |= 1u << (pos * 2u);
        o.wr(Blk::Csiphy, phyCtrl(5), lanes);
        o.wr(Blk::Csiphy, phyCtrl(6), kPhyCtrl6PwrdnB);
        o.wr(Blk::Csiphy, phyCtrl(7), 0x02u);
        o.wr(Blk::Csiphy, phyCtrl(0), 0u);
        for (uint32_t i = 0; i < kCsiphyLanesX1eCount; ++i) {
            const CsiphyLaneReg &l = kCsiphyLanesX1e[i];
            if (l.kind == kLaneSkewCal || l.kind == kLaneDnp) continue;
            o.wr(Blk::Csiphy, l.off, l.kind == kLaneSettle ? (kPhySettleCnt & 0xFFu) : l.val);
            if (l.delayUs) o.udelay(l.delayUs);
        }
        for (uint32_t n = 11u; n < 22u; ++n) o.wr(Blk::Csiphy, phyCtrl(n), 0u);
        rep.add("c3 csiphy lanes=%02x settle=%u\n", lanes, kPhySettleCnt);

        /* 13: CSID-lite0 reset, polled: the TOP reset bit is unmasked first so that it latches. */
        o.wr(Blk::Csid, kCsidTopIrqMask, kCsidTopIrqReset);
        o.wr(Blk::Csid, kCsidIrqCmd, 1u);
        o.wr(Blk::Csid, kCsidResetCfg, 0x11u);
        o.wr(Blk::Csid, kCsidResetCmd, 0x3u);
        const bool reset = pollMask(Blk::Csid, kCsidTopIrqStatus, kCsidTopIrqReset, kCsidTopIrqReset, 500u, 200u);
        const uint32_t top = o.rd(Blk::Csid, kCsidTopIrqStatus);
        o.wr(Blk::Csid, kCsidTopIrqClear, top);
        o.wr(Blk::Csid, kCsidIrqCmd, 1u);
        rep.add("c3 csid reset %s top=%08x\n", reset ? "done" : "NOT reported", top);
        o.wr(Blk::Csid, kCsidRdi0IrqMask, kCsidRdiRupDone | kCsidRdiInputSof | kCsidRdiInputEof | kCsidRdiErrors);
        o.wr(Blk::Csid, kCsidBufDoneClear, 0xFFFFFFFFu);
        o.wr(Blk::Csid, kCsidBufDoneMask, 0xFFFFFFFFu);
        o.wr(Blk::Csid, kCsidRxIrqMask, 0xFFFFFFFFu);
        o.wr(Blk::Csid, kCsidTopIrqMask, 0xFFFFFFFFu);
        if (X1E_MACHINE_ASUS_VIVOBOOK_S15 || (opts & kOptWrapperPath)) {
            const uint32_t off = 4u * kCsidUnitId;
            push(UndoKind::Reg, Blk::CsidTop, off, o.rd(Blk::CsidTop, off));
            o.wr(Blk::CsidTop, off, kCsidTopIoPathCfg0);
        }

        /* 14: IFE-lite0 write master 0 (Linux's vfe_wm_start), its address, and the reg update through the CSID. */
        if (useWm) {
            o.wr(Blk::Csid, kCsidRegUpdate, 0u);
            o.wr(Blk::Vfe, kWm0ImageCfg0, kFrameHeight << 16 | kFrameStride >> 4);
            o.wr(Blk::Vfe, kWm0ImageCfg1, 0u);
            o.wr(Blk::Vfe, kWm0ImageCfg2, kFrameStride);
            o.wr(Blk::Vfe, kWm0PackerCfg, 0u);
            o.wr(Blk::Vfe, kWm0FrameIncr, kFrameBytes);
            o.wr(Blk::Vfe, kWm0MmuPrefetchCfg, 1u);
            o.wr(Blk::Vfe, kWm0MmuPrefetchMax, 0xFFFFFFFFu);
            o.wr(Blk::Vfe, kWm0FrameDropPattern, 1u);
            o.wr(Blk::Vfe, kWm0FrameDropPeriod, 0u);
            o.wr(Blk::Vfe, kWm0IrqSubPattern, 1u);
            o.wr(Blk::Vfe, kWm0IrqSubPeriod, 0u);
            o.wr(Blk::Vfe, kVfeTopIrqMask0, 0u);
            o.wr(Blk::Vfe, kVfeTopIrqMask1, 0u);
            o.wr(Blk::Vfe, kVfeBusIrqMask0, 0u);
            o.wr(Blk::Vfe, kVfeBusIrqMask1, 0u);
            if (skipFrames() == 0u) {
                armWm();
            } else {
                rep.add("c3 wm0 configured, armed after %u frame(s)\n", skipFrames());
            }
        }

        /* 15: CSID RDI0: payload only, RAW10, VC 0; the receiver (2 lanes from CSIPHY4); resume at the frame boundary. */
        o.wr(Blk::Csid, kCsidRdi0FrmDropPeriod, 0u);
        const uint32_t cfg0 = kCsidDecodePayloadOnly << 12 | kCsiDtRaw10 << 16;
        o.wr(Blk::Csid, kCsidRdi0Cfg0, cfg0);
        o.wr(Blk::Csid, kCsidRdi0Cfg1, kCsidRdiCfg1);
        o.wr(Blk::Csid, kCsidRdi0IrqSubPeriod, 0u);
        o.wr(Blk::Csid, kCsidRdi0IrqSubPattern, 1u);
        o.wr(Blk::Csid, kCsidRdi0Ctrl, 0u);
        o.wr(Blk::Csid, kCsidRdi0Cfg0, cfg0 | kCsidRdiCfg0Enable);
        o.wr(Blk::Csid, kCsidRxCfg0, kCsidRxCfg0Val);
        o.wr(Blk::Csid, kCsidRxCfg1, 1u);
        o.wr(Blk::Csid, kCsidRdi0Ctrl, 1u);
        csidOn = true;
        rep.add("c3 csid rdi0 on\n");

        /* 16: the sensor: mode table, Linux's control defaults, the test pattern, stream on. */
        for (uint32_t i = 0; i < kOvMode1928x1092Count; ++i) {
            const int r = sensorWrite(kOvMode1928x1092[i].reg, kOvMode1928x1092[i].val, 1u);
            if (r != kOk) return fail(16, r, "sensor mode table");
        }
        const uint32_t vts = (opts & kOptLongExposure) ? kOvVtsDefault * 4u : kOvVtsDefault;
        uint32_t again = (opts & kOptHighGain) ? kOvAGainMax : kOvAGainDefault;
        const uint32_t dgain = (opts & kOptHighGain) ? kOvDGainMax : kOvDGainDefault;
        if (streamMode && (opts & kOptRealImage)) again = kAeAGainStart;
        st.vts = vts;
        st.exposure = vts - kOvExposureMargin;
        st.again = again;
        st.dgain = dgain;
        int r = sensorWrite(kOvRegVts, vts, 2u);
        if (r == kOk) r = sensorWrite(kOvRegAGain, again << 4, 2u);
        if (r == kOk) r = sensorWrite(kOvRegDGain, dgain << 6, 3u);
        if (r == kOk) r = sensorWrite(kOvRegExposure, vts - kOvExposureMargin, 2u);
        uint8_t rot = 0;
        if (r == kOk) r = sensorWrite(kOvRegXWin, kOvXWinValue, 2u);
        if (r == kOk) r = sensorRead8(kOvRegRotate, &rot);
        const uint8_t nextRot = kOvRotate180
            ? (uint8_t)((rot & ~(1u << 3)) | (1u << 4))
            : (uint8_t)((rot | (1u << 3)) & ~(1u << 4));
        if (r == kOk) r = sensorWrite(kOvRegRotate, nextRot, 1u);
        if (r == kOk) r = sensorWrite(kOvRegYWin, kOvYWinValue, 2u);
        if (r == kOk) rot = nextRot;
        uint8_t tp = 0;
        if (r == kOk) r = sensorRead8(kOvRegTestPattern, &tp);
        if (r == kOk) {
            const uint32_t pat = (opts >> kOptPatternShift) & 3u;
            const uint32_t v = (opts & kOptRealImage) ? (tp & ~0x80u) : ((tp & ~0x83u) | pat | 0x80u);
            r = sensorWrite(kOvRegTestPattern, v, 1u);
        }
        if (r != kOk) return fail(16, r, "sensor controls");
        r = sensorWrite(kOvRegStream, 1u, 1u);
        if (r != kOk) return fail(16, r, "sensor stream on");
        streaming = true;
        rep.add("c3 sensor streaming (%u regs, rotate %02x)\n", kOvMode1928x1092Count, rot);
        /* read back what the sensor holds: exposure, gains, VTS, test pattern, stream */
        static constexpr uint16_t kBack[] = { 0x3501, 0x3502, 0x3508, 0x3509, 0x350A, 0x350B, 0x350C, 0x380E, 0x380F,
                                              kOvRegTestPattern, kOvRegStream };
        rep.add("c3 sensor readback");
        for (uint16_t reg : kBack) {
            uint8_t v = 0;
            if (sensorRead8(reg, &v) != kOk) { rep.add(" %04x=??", reg); continue; }
            rep.add(" %04x=%02x", reg, v);
        }
        rep.add("\n");
        return kOk;
    }

    /* 17: polls the CSID for frames: RDI0 SOF/EOF and errors, the lite RDI0 buffer-done bit, the receiver. */
    int capture(bool useWm)
    {
        rep.add("c3 capture start\n");
        bool armed = !useWm || skipFrames() == 0u;
        const uint32_t limitMs = 1500u + 150u * skipFrames();
        uint32_t ms = 0;
        for (; ms < limitMs; ms += 2u) {
            const uint32_t rdi = o.rd(Blk::Csid, kCsidRdi0IrqStatus);
            const uint32_t bd = o.rd(Blk::Csid, kCsidBufDoneStatus);
            const uint32_t rx = o.rd(Blk::Csid, kCsidRxIrqStatus);
            const uint32_t top = o.rd(Blk::Csid, kCsidTopIrqStatus);
            if (rdi) o.wr(Blk::Csid, kCsidRdi0IrqClear, rdi);
            if (bd) o.wr(Blk::Csid, kCsidBufDoneClear, bd);
            if (rx) o.wr(Blk::Csid, kCsidRxIrqClear, rx);
            if (top) o.wr(Blk::Csid, kCsidTopIrqClear, top);
            if (rdi | bd | rx | top) o.wr(Blk::Csid, kCsidIrqCmd, 1u);
            fs.sof += (rdi & kCsidRdiInputSof) ? 1u : 0u;
            fs.eof += (rdi & kCsidRdiInputEof) ? 1u : 0u;
            fs.rdiErr |= rdi & kCsidRdiErrors;
            fs.rx |= rx;
            fs.top |= top;
            if (armed && (bd & kCsidBufDoneRdi0)) {
                ++fs.bufDone;
                /* no new address and no reg update: the write master stops after this frame; halt the RDI now */
                o.wr(Blk::Csid, kCsidRdi0Ctrl, 0u);
                break;
            }
            if (!armed && fs.eof >= skipFrames()) {
                armWm();
                armed = true;
                rep.add("c3 wm0 armed after eof %u at %ums\n", fs.eof, ms);
            }
            if (!useWm && fs.eof >= 3u) break;
            o.udelay(2000u);
        }
        fs.waitedMs = ms;
        fs.pkts = o.rd(Blk::Csid, kCsidRxTotalPkts);
        fs.ecc = o.rd(Blk::Csid, kCsidRxStatsEcc);
        fs.crc = o.rd(Blk::Csid, kCsidRxCrcErrors);
        fs.addrStatus = o.rd(Blk::Vfe, kWm0AddrStatus0);
        fs.wrViol = o.rd(Blk::Vfe, kVfeBusWrViolation);
        fs.ovf = o.rd(Blk::Vfe, kVfeBusWrOverflow);
        fs.imgViol = o.rd(Blk::Vfe, kVfeBusImgViolation);
        fs.bus0 = o.rd(Blk::Vfe, kVfeBusIrqStatus0);
        fs.bus1 = o.rd(Blk::Vfe, kVfeBusIrqStatus1);
        rep.add("c3 frames %ums: sof=%u eof=%u bufdone=%u rdierr=%08x rx=%08x top=%08x pkts=%u ecc=%u crc=%u\n", ms, fs.sof,
                fs.eof, fs.bufDone, fs.rdiErr, fs.rx, fs.top, fs.pkts, fs.ecc, fs.crc);
        rep.add("c3 vfe addr=%08x wrviol=%08x ovf=%08x imgviol=%08x bus=%08x/%08x\n", fs.addrStatus, fs.wrViol, fs.ovf,
                fs.imgViol, fs.bus0, fs.bus1);
        if (useWm) o.dmaFaults(rep);
        if (useWm ? fs.bufDone == 0u : fs.eof == 0u) return fail(17, kErrNoFrame, useWm ? "no buffer done" : "no frame end");
        return kOk;
    }

    uint32_t skipFrames() const { return (opts >> kOptSkipShift) & 0xFu; }

    /* Write master 0 on with the buffer's address, latched by the CSID's RDI0 reg update at the next frame start. */
    void armWm()
    {
        o.wr(Blk::Vfe, kWm0Cfg, 1u);
        wmOn = true;
        o.wr(Blk::Vfe, kWm0ImageAddr, slotIova(wmSlot));
        rep.add("c3 wm0 armed iova=%08x\n", slotIova(wmSlot));
        o.wr(Blk::Csid, kCsidRegUpdate, (1u << 4) | (1u << 20));
        rep.add("c3 csid reg update sent\n");
    }

    /* Level 4: R/G/B means (x16, MSB bytes) over every 16th row pair and every other 4-pixel group, and the clipped share. */
    void measure(uint32_t slot)
    {
        const uint8_t *f = o.dmaVa() + slot * kFrameSlot;
        uint32_t sum[3] = {}, n[3] = {}, clip = 0, total = 0;
        for (uint32_t y = 8u; y + 1u < kFrameHeight; y += 16u) {
            for (uint32_t parity = 0; parity < 2u; ++parity) {
                const uint8_t *line = f + (y + parity) * kFrameStride;
                for (uint32_t g = 0; g < kFrameWidth / 4u; g += 2u) {
                    const uint8_t *p = line + g * 5u;
                    for (uint32_t k = 0; k < 4u; ++k) {
                        /* SGRBG: even rows G R, odd rows B G */
                        const uint32_t c = parity == 0u ? ((k & 1u) ? 0u : 1u) : ((k & 1u) ? 1u : 2u);
                        sum[c] += p[k];
                        ++n[c];
                        clip += p[k] >= 250u;
                        ++total;
                    }
                }
            }
        }
        for (uint32_t c = 0; c < 3u; ++c) st.mean16[c] = n[c] ? (uint32_t)((uint64_t)sum[c] * 16u / n[c]) : 0u;
        st.clipPermille = total ? clip * 1000u / total : 0u;
    }

    /* Level 4, real image only: every third frame (the sensor applies a change one to two frames later), drive the green
     * mean above black toward kAeTarget. Total = exposure x again/16 x dgain/1024, at most x2 or /2 per step; then split:
     * exposure lines up to the default VTS (30 fps), analogue gain up to kAeAGainKnee, a longer frame (VTS up to kAeVtsMax,
     * down to 15 fps) for more exposure, analogue gain up to its maximum, digital gain up to kAeDGainMax. */
    void autoExposure()
    {
        if (!(opts & kOptRealImage)) return;
        if (++st.aeTick < 3u) return;
        st.aeTick = 0;
        const uint32_t black16 = kOvBlackMsb * 16u;
        const uint32_t sig16 = st.mean16[1] > black16 + 8u ? st.mean16[1] - black16 : 8u;
        const uint32_t want16 = kAeTarget * 16u;
        if (sig16 * 8u >= want16 * 7u && sig16 * 8u <= want16 * 9u && st.clipPermille < 20u) {
            st.aeConverged = true;
            return;
        }
        st.aeConverged = false;
        uint64_t ratio = (uint64_t)want16 * 1024u / sig16;
        if (ratio > 2048u) ratio = 2048u;
        if (ratio < 512u) ratio = 512u;
        if (st.clipPermille >= 50u && ratio > 717u) ratio = 717u;
        const uint32_t expBase = kOvVtsDefault - kOvExposureMargin, expLong = kAeVtsMax - kOvExposureMargin;
        const uint64_t unit = 16u * 1024u;
        uint64_t total = (uint64_t)st.exposure * st.again * st.dgain * ratio / 1024u;
        const uint64_t lo = (uint64_t)kAeExposureMin * unit, hi = (uint64_t)expLong * kOvAGainMax * kAeDGainMax;
        if (total < lo) total = lo;
        if (total > hi) total = hi;
        uint32_t exp = (uint32_t)(total / unit);
        if (exp > expBase) exp = expBase;
        if (exp < kAeExposureMin) exp = kAeExposureMin;
        if (exp == expBase && total / ((uint64_t)exp * 1024u) > kAeAGainKnee) {
            uint64_t longer = total / ((uint64_t)kAeAGainKnee * 1024u);
            if (longer > expLong) longer = expLong;
            if (longer > exp) exp = (uint32_t)longer;
        }
        const uint32_t vts = exp + kOvExposureMargin > kOvVtsDefault ? exp + kOvExposureMargin : kOvVtsDefault;
        uint64_t ag = total / ((uint64_t)exp * 1024u);
        if (ag > kOvAGainMax) ag = kOvAGainMax;
        if (ag < kOvAGainDefault) ag = kOvAGainDefault;
        uint64_t dg = total / ((uint64_t)exp * ag);
        if (dg > kAeDGainMax) dg = kAeDGainMax;
        if (dg < kOvDGainDefault) dg = kOvDGainDefault;
        int r = kOk;
        /* the frame grows before the exposure does, and shrinks after it */
        if (vts > st.vts) { r = sensorWrite(kOvRegVts, vts, 2u); st.vts = vts; ++st.aeWrites; }
        if (r == kOk && exp != st.exposure) { r = sensorWrite(kOvRegExposure, exp, 2u); st.exposure = exp; ++st.aeWrites; }
        if (r == kOk && vts < st.vts) { r = sensorWrite(kOvRegVts, vts, 2u); st.vts = vts; ++st.aeWrites; }
        if (r == kOk && ag != st.again) { r = sensorWrite(kOvRegAGain, (uint32_t)ag << 4, 2u); st.again = (uint32_t)ag; ++st.aeWrites; }
        if (r == kOk && dg != st.dgain) { r = sensorWrite(kOvRegDGain, (uint32_t)dg << 6, 3u); st.dgain = (uint32_t)dg; ++st.aeWrites; }
        if (r != kOk) rep.add("c4 ae write failed: %d\n", r);
    }

    /* Sensor off, CSID RDI0 halted and disabled, write master off, then a frame time for the bus to drain. */
    void stopStream()
    {
        if (streaming) { (void)sensorWrite(kOvRegStream, 0u, 1u); streaming = false; }
        if (csidOn) {
            o.wr(Blk::Csid, kCsidRdi0Ctrl, 0u);
            o.wr(Blk::Csid, kCsidRdi0Cfg0, o.rd(Blk::Csid, kCsidRdi0Cfg0) & ~kCsidRdiCfg0Enable);
            csidOn = false;
        }
        if (wmOn) { o.wr(Blk::Vfe, kWm0Cfg, 0u); wmOn = false; }
        o.udelay(50000u);
        rep.add("c3 stream stopped\n");
    }

    /* The buffer after one frame: how much of it changed, and the mean of each Bayer site in 8 vertical bands of two rows
     * in the middle (the colour bars show as 8 distinct bands). MSB bytes only: in MIPI RAW10 bytes 0-3 of each 5 are the
     * high 8 bits of 4 pixels. */
    void analyse()
    {
        o.dmaSync();
        const uint8_t *va = o.dmaVa();
        fs.changed = 0;
        fs.firstChanged = 0xFFFFFFFFu;
        fs.lastChanged = 0;
        for (uint32_t i = 0; i < kFrameBytes; ++i) {
            if (va[i] != kDmaFill) {
                ++fs.changed;
                if (fs.firstChanged == 0xFFFFFFFFu) fs.firstChanged = i;
                fs.lastChanged = i;
            }
        }
        uint32_t tail = 0;
        for (uint32_t i = kFrameBytes; i < kDmaBytes; ++i) tail += va[i] != kDmaFill;
        rep.add("c3 buffer changed=%u of %u first=%u last=%u beyond-frame=%u\n", fs.changed, kFrameBytes, fs.firstChanged,
                fs.lastChanged, tail);
        rep.add("c3 row0:");
        for (uint32_t i = 0; i < 10u; ++i) rep.add(" %02x", va[i]);
        rep.add("\n");
        const uint32_t row = kFrameHeight / 2u & ~1u;
        for (uint32_t parity = 0; parity < 2u; ++parity) {
            const uint8_t *line = va + (row + parity) * kFrameStride;
            rep.add("c3 bands row%u:", row + parity);
            for (uint32_t band = 0; band < 8u; ++band) {
                uint32_t sum[2] = {}, n[2] = {};
                for (uint32_t x = band * (kFrameWidth / 8u); x < (band + 1u) * (kFrameWidth / 8u); ++x) {
                    sum[x & 1u] += line[(x / 4u) * 5u + (x % 4u)];
                    ++n[x & 1u];
                }
                rep.add(" %u/%u", n[0] ? sum[0] / n[0] : 0u, n[1] ? sum[1] / n[1] : 0u);
            }
            rep.add("\n");
        }
        o.keepFrame(va, kFrameBytes);
    }
};

} // namespace x1e_cam
