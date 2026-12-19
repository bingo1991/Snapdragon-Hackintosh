/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * X1ECameraHw.h: hardware facts for the X1E80100 front camera, with Yoga Slim 7x
 * as the upstream baseline and ASUS Vivobook S 15 S5507QAD overrides selected by
 * X1E_MACHINE_ASUS_VIVOBOOK_S15.
 *
 * Every number here is a hardware fact read from a specification, never code:
 *   [DT]     Linux v7.3.8 arch/arm64/boot/dts/qcom/x1e80100-lenovo-yoga-slim7x.dts,
 *            x1e80100-asus-vivobook-s15.dtsi and hamoa.dtsi
 *            (also checked against this machine's live device tree, docs/hardware/snapshot/devicetree-nodes.txt)
 *   [CAMCC]  Linux v7.3.8 drivers/clk/qcom/camcc-x1e80100.c (register offsets only)
 *   [GCC]    Linux v7.3.8 drivers/clk/qcom/gcc-x1e80100.c (register offsets only)
 *   [TLMM]   Linux v7.3.8 drivers/pinctrl/qcom/pinctrl-x1e80100.c (pin functions, register layout)
 *   [CCI]    Linux v7.3.8 drivers/i2c/busses/i2c-qcom-cci.c (register map, command words, timing tables)
 *   [OV]     Linux v7.3.8 drivers/media/i2c/ov02c10.c (chip ID register and value, power-on delays)
 *   [CLK]    Linux v7.3.8 drivers/clk/qcom/{gdsc,clk-rcg2,clk-branch}.c (bit positions)
 *   [PLL]    Linux v7.3.8 drivers/clk/qcom/clk-alpha-pll.c (lucid OLE register layout, enable/disable order)
 *   [PHY]    Linux v7.3.8 drivers/media/platform/qcom/camss/camss-csiphy-3ph-1-0.c
 *   [CSID]   Linux v7.3.8 drivers/media/platform/qcom/camss/camss-csid-680.c, camss-csid.c
 *   [VFE]    Linux v7.3.8 drivers/media/platform/qcom/camss/camss-vfe-680.c, camss-vfe.c
 *   [SMMU]   Arm SMMUv2 architecture, as X1EAudioEngine.h / X1ECdspSmmu.h already program it on this machine
 * The Linux files are GPL-2.0 and are used as a datasheet only; their SHA-256 sums are in
 * research/2026-12-14-camera-c0/upstream/SHA256SUMS (that directory is not committed).
 */
#pragma once
#include <stdint.h>
#include "../X1EMachineDefs.h"

namespace x1e_cam {

/* ---------------- physical windows ---------------- */
static constexpr uint64_t kGccCamPagePhys = 0x00126000ULL; /* [GCC] GCC base 0x100000 + 0x26000 (camera block) */
static constexpr uint32_t kGccCamPageSize = 0x1000u;
static constexpr uint64_t kCamccPhys      = 0x0ADE0000ULL; /* [DT] camcc reg */
static constexpr uint32_t kCamccSize      = 0x20000u;
static constexpr uint64_t kCci1Phys       = 0x0AC16000ULL; /* [DT] cci1 reg */
static constexpr uint32_t kCci1Size       = 0x1000u;
static constexpr uint64_t kTlmmPhys       = 0x0F100000ULL; /* [DT] tlmm */
static constexpr uint32_t kTlmmSize       = 0x000F0000u;   /* gpio0..239 at 0x1000 each [TLMM] */
static constexpr uint64_t kCsiphy4Phys    = 0x0ACEC000ULL; /* [DT] camss "csiphy4" (live DT: size 0x4000) */
static constexpr uint32_t kCsiphy4Size    = 0x4000u;
/* ASUS routes the only front camera through the full CSID0 + IFE0 RDI0 path; the Yoga reference
 * uses the smaller CSID-lite0 + IFE-lite0 instances. */
#if X1E_MACHINE_ASUS_VIVOBOOK_S15
static constexpr uint64_t kCsidPhys       = 0x0ACB7000ULL; /* [DT] camss "csid0" (size 0x2000) */
static constexpr uint32_t kCsidSize       = 0x2000u;
static constexpr uint64_t kVfePhys        = 0x0AC62000ULL; /* [DT] camss "vfe0" (size 0xf000) */
static constexpr uint32_t kVfeSize        = 0xF000u;
static constexpr uint32_t kCsidUnitId     = 0u;            /* csid_wrapper IO_PATH_CFG0 index */
static constexpr uint32_t kCsidIsLite     = 0u;
static constexpr uint32_t kVfeIsLite      = 0u;
#else
static constexpr uint64_t kCsidPhys       = 0x0ACC6000ULL; /* [DT] camss "csid_lite0" (size 0x1000) */
static constexpr uint32_t kCsidSize       = 0x1000u;
static constexpr uint64_t kVfePhys        = 0x0ACC7000ULL; /* [DT] camss "vfe_lite0" (size 0x2000) */
static constexpr uint32_t kVfeSize        = 0x2000u;
static constexpr uint32_t kCsidUnitId     = 3u;            /* csid0..2, csid_lite0 */
static constexpr uint32_t kCsidIsLite     = 1u;
static constexpr uint32_t kVfeIsLite      = 1u;
#endif
static constexpr uint64_t kCsidTopPhys    = 0x0ACB6000ULL; /* [DT] camss "csid_wrapper" (size 0x1000) */
static constexpr uint32_t kCsidTopSize    = 0x1000u;
static constexpr uint64_t kAppsSmmuPhys   = 0x15000000ULL; /* [DT] apps_smmu */
static constexpr uint32_t kAppsSmmuSize   = 0x00100000u;
static constexpr uint64_t kCmdDbPhys      = 0x81C60000ULL; /* [DT] aop-cmd-db; same constant as the audio/video kexts */
static constexpr uint32_t kCmdDbSize      = 0x00020000u;
static constexpr uint64_t kAppsRscPhys    = 0x17520000ULL; /* APPS RSC DRV-2, as in X1EVpu33Engine.h */
static constexpr uint32_t kAppsRscSize    = 0x00010000u;
static constexpr uint32_t kRscTcsOff      = 0x00000D00u;
static constexpr unsigned kRscTcs         = 1u;            /* active TCS 1, as the video/ADSP/CDSP kexts use */

/* ---------------- GCC (offsets in the 0x126000 page) [GCC] ---------------- */
static constexpr uint32_t kGccCameraAhbCbcr  = 0x004u; /* GCC_CAMERA_AHB_CLK (Linux keeps it always on) */
static constexpr uint32_t kGccCameraHfAxi    = 0x010u; /* GCC_CAMERA_HF_AXI_CLK, halt check skipped */
static constexpr uint32_t kGccCameraSfAxi    = 0x01Cu; /* GCC_CAMERA_SF_AXI_CLK, halt check skipped */
static constexpr uint32_t kGccCameraXoCbcr   = 0x028u; /* GCC_CAMERA_XO_CLK (Linux keeps it always on) */

/* ---------------- CAMCC [CAMCC] ---------------- */
static constexpr uint32_t kCamTitanTopGdscr  = 0x13A6Cu; /* POLL_CFG_GDSCR | RETAIN_FF_ENABLE */
static constexpr uint32_t kCamGdscClkCbcr    = 0x13A9Cu; /* CAM_CC_GDSC_CLK, a critical branch */
static constexpr uint32_t kCamCoreAhbCbcr    = 0x13A80u; /* BRANCH_HALT_VOTED */
static constexpr uint32_t kCamCpasAhbCbcr    = 0x138BCu;
static constexpr uint32_t kCamCamnocNrtCbcr  = 0x13920u;
static constexpr uint32_t kCamCci1Cbcr       = 0x138B8u;
static constexpr uint32_t kCamMclk4Cbcr      = 0x15088u;
static constexpr uint32_t kCamSlowAhbRcg     = 0x10148u; /* 19.2 MHz = TCXO, src 0 */
static constexpr uint32_t kCamCamnocAxiRcg   = 0x138F8u;
static constexpr uint32_t kCamCci1Rcg        = 0x1378Cu; /* 19.2 MHz = TCXO, src 0 */
static constexpr uint32_t kCamMclk4Rcg       = 0x15070u; /* 19.2 MHz = TCXO, src 0 (the DT's assigned rate) */
static constexpr uint32_t kCamPll0Mode       = 0x0000u;
static constexpr uint32_t kCamPll2Mode       = 0x2000u;
static constexpr uint32_t kCamPll3Mode       = 0x3000u;
static constexpr uint32_t kCamPll8Mode       = 0x8000u;
static constexpr uint32_t kCamIfe0Gdscr      = 0x11004u; /* CAM_CC_IFE_0_GDSC, child of TITAN_TOP */
static constexpr uint32_t kCamIfe0Rcg        = 0x11018u; /* full IFE0 RCG, PLL3 even 345.6 MHz */
static constexpr uint32_t kCamIfe0Cbcr       = 0x11144u;
static constexpr uint32_t kCamCpasVfe0Cbcr   = 0x11150u;
static constexpr uint32_t kCamVfe0FastAhbCbcr = 0x11160u;

/* branch (CBCR) bits [CLK] */
static constexpr uint32_t kCbcrEnable = 1u << 0;
static constexpr uint32_t kCbcrHwCtl  = 1u << 1;
static constexpr uint32_t kCbcrClkOff = 1u << 31;
/* RCG2 [CLK] */
static constexpr uint32_t kRcgCmdUpdate  = 1u << 0;
static constexpr uint32_t kRcgCmdRootEn  = 1u << 1;   /* force the root on (Linux clk_rcg2_set_force_enable) */
static constexpr uint32_t kRcgCmdRootOff = 1u << 31;
static constexpr uint32_t kRcgCfgOff     = 0x4u;
static constexpr uint32_t kRcgCfgSrcMask = 0x7u << 8;
static constexpr uint32_t kRcgCfgDivMask = 0x1Fu;
static constexpr uint32_t kRcgCfgModeMask = 0x3u << 12;
/* GDSC [CLK] */
static constexpr uint32_t kGdscSwCollapse  = 1u << 0;
static constexpr uint32_t kGdscRetainFf    = 1u << 11;
static constexpr uint32_t kGdscPwrOn       = 1u << 31;
static constexpr uint32_t kGdscCfgOff      = 0x4u;
static constexpr uint32_t kGdscCfgUpDone   = 1u << 16;
static constexpr uint32_t kGdscCfgDownDone = 1u << 15;
/* alpha PLL mode: lock detect */
static constexpr uint32_t kPllLockDet = 1u << 31;

/* ---------------- TLMM [TLMM] [DT] ---------------- */
static constexpr uint32_t kGpioMclk4   = 100u; /* func 1 cam_aon, 16 mA, no pull */
static constexpr uint32_t kGpioLed     = 110u; /* privacy LED, gpio, active high */
static constexpr uint32_t kGpioShutter = 99u;  /* camera shutter switch sense, input, low = closed [DSDT CAMP] (measured) */
static constexpr uint32_t kGpioCciSda  = 235u; /* func 1 aon_cci, 2 mA, pull-up 2.2k (i2c strong pull) */
static constexpr uint32_t kGpioCciScl  = 236u;
static constexpr uint32_t kGpioReset   = 237u; /* gpio, active low */
/* The Lenovo reference has a mechanical shutter on gpio99 and a privacy LED on gpio110.
 * Neither is described by the ASUS device tree, so ASUS leaves those two pins untouched. */
static constexpr bool kHasCameraShutter = !X1E_MACHINE_ASUS_VIVOBOOK_S15;
static constexpr bool kHasCameraLed     = !X1E_MACHINE_ASUS_VIVOBOOK_S15;
static constexpr uint32_t kTlmmPinStride = 0x1000u;
static constexpr uint32_t kTlmmCfg = 0x0u;
static constexpr uint32_t kTlmmIo  = 0x4u;
static constexpr uint32_t kTlmmPullMask = 0x3u;        /* 0 none, 1 down, 2 keeper, 3 up */
static constexpr uint32_t kTlmmFuncShift = 2u;
static constexpr uint32_t kTlmmFuncMask = 0xFu << 2;
static constexpr uint32_t kTlmmDrvShift = 6u;          /* (mA / 2) - 1 */
static constexpr uint32_t kTlmmDrvMask = 0x7u << 6;
static constexpr uint32_t kTlmmOe = 1u << 9;
static constexpr uint32_t kTlmmI2cPull = 1u << 13;
/* Pins shared with the eGPIO island report egpio_present; TLMM only drives them while egpio_enable is set. Linux's
 * msm_pinmux_set_mux sets it for every non-egpio function ("claim ownership from egpio"). gpio235-237 read 0x801 on the
 * lab machine (bit 11 set, bit 12 clear): without this the CCI and reset never reached the pins (552c run 2). [TLMM] */
static constexpr uint32_t kTlmmEgpioPresent = 1u << 11;
static constexpr uint32_t kTlmmEgpioEnable = 1u << 12;
static constexpr uint32_t kTlmmIoIn = 1u << 0;
static constexpr uint32_t kTlmmIoOut = 1u << 1;
static constexpr uint32_t tlmmPin(uint32_t gpio) { return gpio * kTlmmPinStride; }

/* ---------------- CCI [CCI] ---------------- */
static constexpr uint32_t kCciHwVersion   = 0x000u;
static constexpr uint32_t kCciResetCmd    = 0x004u;
static constexpr uint32_t kCciResetAll    = 0x0F73F3F7u;
static constexpr uint32_t kCciResetM1     = 0x0003F001u;
static constexpr uint32_t kCciQueueStart  = 0x008u;
static constexpr uint32_t kCciHaltReq     = 0x034u;
static constexpr uint32_t cciSclCtl(uint32_t m)  { return 0x100u + 0x100u * m; }
static constexpr uint32_t cciSdaCtl0(uint32_t m) { return 0x104u + 0x100u * m; }
static constexpr uint32_t cciSdaCtl1(uint32_t m) { return 0x108u + 0x100u * m; }
static constexpr uint32_t cciSdaCtl2(uint32_t m) { return 0x10Cu + 0x100u * m; }
static constexpr uint32_t cciMiscCtl(uint32_t m) { return 0x110u + 0x100u * m; }
static constexpr uint32_t cciReadData(uint32_t m) { return 0x118u + 0x100u * m; }
static constexpr uint32_t cciReadLevel(uint32_t m) { return 0x11Cu + 0x100u * m; }
static constexpr uint32_t cciExecWords(uint32_t m, uint32_t q) { return 0x300u + 0x200u * m + 0x100u * q; }
static constexpr uint32_t cciCurWords(uint32_t m, uint32_t q)  { return 0x304u + 0x200u * m + 0x100u * q; }
static constexpr uint32_t cciCurCmd(uint32_t m, uint32_t q)    { return 0x308u + 0x200u * m + 0x100u * q; }
static constexpr uint32_t cciReportStatus(uint32_t m, uint32_t q) { return 0x30Cu + 0x200u * m + 0x100u * q; }
static constexpr uint32_t cciLoadData(uint32_t m, uint32_t q)  { return 0x310u + 0x200u * m + 0x100u * q; }
static constexpr uint32_t kCciIrqGlobalClear = 0xC00u;
static constexpr uint32_t kCciIrqMask0   = 0xC04u;
static constexpr uint32_t kCciIrqClear0  = 0xC08u;
static constexpr uint32_t kCciIrqStatus0 = 0xC0Cu;
static constexpr uint32_t kCciIrqM1RdDone   = 1u << 12;
static constexpr uint32_t kCciIrqM1Q0Report = 1u << 16;
static constexpr uint32_t kCciIrqM1Q1Report = 1u << 20;
static constexpr uint32_t kCciIrqRstDone    = 1u << 24;
static constexpr uint32_t kCciIrqM1HaltAck  = 1u << 26;
static constexpr uint32_t kCciIrqM1Q0Nack   = 1u << 29;
static constexpr uint32_t kCciIrqM1Q1Nack   = 1u << 30;
static constexpr uint32_t kCciIrqM1Error    = 0x60EE6000u;
/* the bits Linux unmasks: RD_DONE/Q0/Q1 REPORT of both masters, RST_DONE, both HALT_ACKs, both error groups */
static constexpr uint32_t kCciIrqMaskAll    = 0x07111111u | 0x18000EE6u | 0x60EE6000u;
static constexpr uint32_t kCciCmdSetParam = 1u;
static constexpr uint32_t kCciCmdReport   = 8u;
static constexpr uint32_t kCciCmdWrite    = 9u;
static constexpr uint32_t kCciCmdRead     = 10u;
static constexpr uint32_t kCciReportIrqEn = 1u << 8;
static constexpr uint32_t kCciQueue0Size  = 64u;
static constexpr uint32_t kCciQueue1Size  = 16u;
static constexpr uint32_t kCciMasterSensor = 1u; /* [DT] cci1_i2c1 */

/* Fast-mode (400 kHz) timing in CCI clock ticks for a 19.2 MHz CCI clock: the v1 table, which Linux pairs with 19.2 MHz
 * parts; the v2 table assumes 37.5 MHz. thigh + tlow = 48 ticks -> 400 kHz. [CCI] */
struct CciTiming { uint16_t thigh, tlow, tsuSto, tsuSta, thdDat, thdSta, tbuf; uint8_t stretch, trdhld, tsp; };
static constexpr CciTiming kCciFast19M2 = { 20, 28, 21, 21, 13, 18, 32, 0, 6, 3 };

/* ---------------- OV02C10 [DT] [OV] ---------------- */
static constexpr uint8_t  kOvI2cAddr   = 0x36u;
static constexpr uint16_t kOvRegChipId = 0x300Au; /* 16-bit */
static constexpr uint16_t kOvChipId    = 0x5602u;
static constexpr uint32_t kOvResetAssertUs  = 2000u; /* "at least 2 ms" before release */
static constexpr uint32_t kOvResetReleaseUs = 5000u; /* after release, before the first I2C access */

/* ---------------- RPMh resources (cmd-db names) [DT] ---------------- */
/* Unlike the Yoga, ASUS wires the OV02C10 avdd and dvdd pins to the same 2.8 V rail.  The sensor
 * therefore has two distinct supplies; CSIPHY4 has the same two 0.88 V / 1.2 V supplies on both. */
struct RailSpec { const char *cmdDb; uint32_t mv; const char *dtName; };
#if X1E_MACHINE_ASUS_VIVOBOOK_S15
static constexpr RailSpec kSensorRails[] = {
    { "ldom3", 1800u, "vreg_l3m_1p8 dovdd" },
    { "ldob7", 2800u, "vreg_l7b_2p8 avdd+dvdd" },
};
#else
static constexpr RailSpec kSensorRails[3] = {
    { "ldom3", 1800u, "vreg_l3m_1p8 dovdd" },
    { "ldob7", 2800u, "vreg_l7b_2p8 avdd" },
    { "ldom1", 1200u, "vreg_l1m_1p2 dvdd" },
};
#endif
static constexpr RailSpec kCsiphyRails[2] = {
    { "ldoc2",  880u, "vreg_l2c_0p8 vdd-csiphy-0p8" },
    { "ldoc1", 1200u, "vreg_l1c_1p2 vdd-csiphy-1p2" },
};
static constexpr unsigned kSensorRailCount = sizeof(kSensorRails) / sizeof(kSensorRails[0]);
static constexpr unsigned kRailCount = kSensorRailCount + 2u;
static constexpr uint32_t kSensorRailMask = (1u << kSensorRailCount) - 1u;
static constexpr uint32_t kAllRailMask = (1u << kRailCount) - 1u;
static constexpr uint32_t kVrmVoltage = 0x0u; /* rpmh-regulator VRM register offsets, as X1EAudioEngine.h uses them */
static constexpr uint32_t kVrmEnable  = 0x4u;
static constexpr uint32_t kVrmMode    = 0x8u;
static constexpr uint32_t kVrmModeHpm = 7u;

/* ================= level 3: the data path ================= */

/* ---- CAMCC PLL0, lucid OLE at offset 0 [CAMCC] [PLL] ---- */
static constexpr uint32_t kPllOpmode     = 0x04u;
static constexpr uint32_t kPllL          = 0x10u;
static constexpr uint32_t kPllAlpha      = 0x14u;
static constexpr uint32_t kPllUserCtl    = 0x18u;
static constexpr uint32_t kPllUserCtlU   = 0x1Cu;
static constexpr uint32_t kPllConfigCtl  = 0x20u;
static constexpr uint32_t kPllConfigCtlU = 0x24u;
static constexpr uint32_t kPllConfigCtlU1 = 0x28u;
static constexpr uint32_t kPllTestCtl    = 0x2Cu;
static constexpr uint32_t kPllTestCtlU   = 0x30u;
static constexpr uint32_t kPllTestCtlU1  = 0x34u;
static constexpr uint32_t kPllTestCtlU2  = 0x38u;
static constexpr uint32_t kPllModeOutctrl = 1u << 0;
static constexpr uint32_t kPllModeResetN  = 1u << 2;
static constexpr uint32_t kPllOpStandby   = 0u;
static constexpr uint32_t kPllOpRun       = 1u;
static constexpr uint32_t kPllOutMask     = 0x7u;      /* USER_CTL main / even / odd outputs */
static constexpr uint32_t kPllVoteRun     = 1u << 25;  /* USER_CTL: FSM (voted) mode */
/* cam_cc_pll0_config: 1200 MHz (L 0x3e, alpha 0x8000), even /2 = 600 MHz, odd /3 = 400 MHz. The L register also carries
 * the two calibration L values (0x44 at bits 16 and 24) that clk_lucid_ole_pll_configure adds. */
struct PllWrite { uint32_t off; uint32_t val; };
static constexpr PllWrite kPll0Config[] = {
    { kPllL, 0x3Eu | 0x44u << 16 | 0x44u << 24 }, { kPllAlpha, 0x8000u },
    { kPllConfigCtl, 0x20485699u }, { kPllConfigCtlU, 0x00182261u }, { kPllConfigCtlU1, 0x82AA299Cu },
    { kPllUserCtl, 0x00008400u }, { kPllUserCtlU, 0x00000005u },
    { kPllTestCtl, 0x00000000u }, { kPllTestCtlU, 0x00000003u }, { kPllTestCtlU1, 0x00009000u }, { kPllTestCtlU2, 0x00000034u },
};

/* cam_cc_pll3_config: 691.2 MHz (L 0x24, alpha 0), even /2 = 345.6 MHz for full IFE0. */
static constexpr PllWrite kPll3Config[] = {
    { kPllL, 0x24u | 0x44u << 16 | 0x44u << 24 }, { kPllAlpha, 0x0u },
    { kPllConfigCtl, 0x20485699u }, { kPllConfigCtlU, 0x00182261u }, { kPllConfigCtlU1, 0x82AA299Cu },
    { kPllUserCtl, 0x00000400u }, { kPllUserCtlU, 0x00000005u },
    { kPllTestCtl, 0x00000000u }, { kPllTestCtlU, 0x00000003u }, { kPllTestCtlU1, 0x00009000u }, { kPllTestCtlU2, 0x00000034u },
};

/* ---- CAMCC RCGs and branches of the camera data path [CAMCC] ---- */
/* RCG CFG source field values (cam_cc_parent_map_0): 0 TCXO, 1 PLL0 main 1200, 2 PLL0 even 600, 3 PLL0 odd 400. The divider
 * field is 2*div-1. Rates are Linux's for this path (camss.c x1e80100 resources, 400 MHz everywhere). */
struct RcgSet { uint32_t cmd; uint8_t src; uint8_t divField; const char *name; };
static constexpr RcgSet kC3Rcgs[] = {
    { 0x11164u, 1u, 5u, "cphy_rx 400" },          /* PLL0 main / 3 */
    { 0x1538Cu, 3u, 1u, "csi4phytimer 400" },     /* PLL0 odd / 1 */
    { 0x138D4u, 1u, 5u, "csid 400" },             /* PLL0 main / 3 */
#if X1E_MACHINE_ASUS_VIVOBOOK_S15
    { kCamIfe0Rcg, 6u, 1u, "ife0 345.6" },         /* PLL3 even / 1, divider field = 1 */
#else
    { 0x13000u, 3u, 1u, "ife_lite 400" },
    { 0x1313Cu, 3u, 1u, "ife_lite_csid 400" },
#endif
    { 0x138F8u, 3u, 1u, "camnoc_axi_rt 400" },    /* also the source of camnoc_axi_nrt, on since step 4 */
};
static constexpr uint32_t kCamFastAhbRcg = 0x10018u; /* cpas_fast_ahb's source; left on TCXO */
struct BranchSpec { uint32_t cbcr; const char *name; };
static constexpr BranchSpec kC3Branches[] = {
    { 0x138C8u, "cpas_fast_ahb" },
    { 0x13910u, "camnoc_axi_rt" },
#if X1E_MACHINE_ASUS_VIVOBOOK_S15
    { kCamCpasVfe0Cbcr, "cpas_vfe0" },
    { kCamVfe0FastAhbCbcr, "vfe0_fast_ahb" },
    { kCamIfe0Cbcr, "vfe0" },
#else
    { 0x13138u, "cpas_ife_lite" },
    { 0x13278u, "ife_lite_ahb" },
    { 0x1312Cu, "ife_lite" },
    { 0x13268u, "ife_lite_csid" },
    { 0x13274u, "ife_lite_cphy_rx" },
#endif
    { 0x138ECu, "csid" },
    { 0x15100u, "csid_csiphy_rx" },
    { 0x154B8u, "csi4phytimer" },
    { 0x154BCu, "csiphy4" },
};

/* ---- CSIPHY4, 3ph-1-0 gen2 with the common block at 0x1000 on X1E [PHY] ---- */
static constexpr uint32_t kPhyCmn = 0x1000u;
static constexpr uint32_t phyCtrl(uint32_t n) { return kPhyCmn + 4u * n; }
static constexpr uint32_t phyStatus(uint32_t n) { return kPhyCmn + 0xB0u + 4u * n; }
static constexpr uint32_t kPhyCtrl5ClkEnable = 1u << 7;
static constexpr uint32_t kPhyCtrl6PwrdnB    = 1u << 0;
static constexpr uint32_t kPhyCtrl6ShowRevId = 1u << 1;
static constexpr uint32_t kPhyDataLanePos[2] = { 0u, 1u };   /* [DT] PHY side data lanes <0 1>, clock lane 7 */
static constexpr uint32_t kPhyTimerHz = 400000000u;
static constexpr uint64_t kLinkHz     = 400000000ull;          /* [DT] link-frequencies, [OV] 400 MHz */
/* settle count = (85 ns + 6 UI) / timer period - 6, UI = 1 / (2 * link) [PHY csiphy_settle_cnt_calc]; 400 MHz both: 31 */
static constexpr uint32_t kPhySettleCnt =
    (uint32_t)((85000ull + 6ull * (1000000000000ull / kLinkHz / 2ull)) / (1000000000000ull / kPhyTimerHz) - 6ull);

/* ---- CSID0 (ASUS) / CSID-lite0 (Yoga), csid-680 [CSID] ---- */
static constexpr uint32_t kCsidHwVersion   = 0x000u;
static constexpr uint32_t kCsidResetCfg    = 0x00Cu;   /* MODE_IMMEDIATE | LOCATION_COMPLETE = 0x11 */
static constexpr uint32_t kCsidResetCmd    = 0x010u;   /* HW_RESET | SW_RESET = 3 */
static constexpr uint32_t kCsidIrqCmd      = 0x014u;   /* bit0 CLEAR */
static constexpr uint32_t kCsidRegUpdate   = 0x018u;
static constexpr uint32_t kCsidTopIrqStatus = 0x07Cu;
static constexpr uint32_t kCsidTopIrqMask   = 0x080u;
static constexpr uint32_t kCsidTopIrqClear  = 0x084u;
static constexpr uint32_t kCsidTopIrqReset  = 1u << 0;
static constexpr uint32_t kCsidBufDoneStatus = 0x08Cu;
static constexpr uint32_t kCsidBufDoneMask   = 0x090u;
static constexpr uint32_t kCsidBufDoneClear  = 0x094u;
/* Full CSID puts RDI0 buffer-done at bit 14; the lite instance starts at bit 1. */
static constexpr uint32_t kCsidBufDoneRdi0 = 1u << (kCsidIsLite ? 1u : 14u);
static constexpr uint32_t kCsidBufDoneLiteRdi0 = kCsidBufDoneRdi0; /* compatibility name used by host tests */
static constexpr uint32_t kCsidRxIrqStatus = 0x09Cu;
static constexpr uint32_t kCsidRxIrqMask   = 0x0A0u;
static constexpr uint32_t kCsidRxIrqClear  = 0x0A4u;
static constexpr uint32_t kCsidRdi0IrqStatus = 0x0ECu;
static constexpr uint32_t kCsidRdi0IrqMask   = 0x0F0u;
static constexpr uint32_t kCsidRdi0IrqClear  = 0x0F4u;
static constexpr uint32_t kCsidRdiRupDone  = 1u << 23;
static constexpr uint32_t kCsidRdiInputSof = 1u << 12;
static constexpr uint32_t kCsidRdiInputEof = 1u << 9;
static constexpr uint32_t kCsidRdiErrors   = 0x3E0C6004u; /* CCIF, rec width/height, overflow, frame drop, line/pix count, fifo overflow */
static constexpr uint32_t kCsidRxCfg0      = 0x200u;
static constexpr uint32_t kCsidRxCfg1      = 0x204u;   /* bit0 ECC correction */
static constexpr uint32_t kCsidRxTotalPkts = 0x240u;
static constexpr uint32_t kCsidRxStatsEcc  = 0x244u;
static constexpr uint32_t kCsidRxCrcErrors = 0x248u;
static constexpr uint32_t kCsidRdi0Cfg0    = 0x500u;
static constexpr uint32_t kCsidRdi0Ctrl    = 0x504u;   /* 0 halt at frame boundary, 1 resume at frame boundary */
static constexpr uint32_t kCsidRdi0Cfg1    = 0x510u;
static constexpr uint32_t kCsidRdi0FrmDropPeriod = 0x544u;
static constexpr uint32_t kCsidRdi0IrqSubPattern = 0x548u;
static constexpr uint32_t kCsidRdi0IrqSubPeriod  = 0x54Cu;
static constexpr uint32_t kCsidRdiCfg0Enable = 1u << 31;
static constexpr uint32_t kCsiDtRaw10 = 0x2Bu;           /* MIPI CSI-2 data type */
static constexpr uint32_t kCsidDecodePayloadOnly = 0xFu;
/* RDI_CFG1: timestamp strobe/enable, byte counter, drop H/V, crop H/V, MIPI packing, as Linux sets it */
static constexpr uint32_t kCsidRdiCfg1 = (1u << 0) | (1u << 2) | (1u << 4) | (1u << 5) | (1u << 6) | (1u << 7) | (1u << 8) |
                                        (1u << 15);
static constexpr uint32_t kCsidTopIoPathCfg0 = 0x101u;    /* OUTPUT_IFE_EN | INTERNAL_CSID, wrapper + 4 * id */
/* CSI2_RX_CFG0: active lanes - 1, lane assign (4 bits per lane), PHY number + 1 at bit 20; D-PHY type 0 */
static constexpr uint32_t kCsidRxCfg0Val = (2u - 1u) | ((kPhyDataLanePos[0] | kPhyDataLanePos[1] << 4) << 4) |
                                          ((4u + 1u) << 20);

/* ---- IFE0 (ASUS) / IFE-lite0 (Yoga), vfe-680; RDI0 is write master 24 or 0 [VFE] ---- */
static constexpr uint32_t kVfeHwVersion     = 0x000u;
static constexpr uint32_t kVfeTopIrqMask0   = kVfeIsLite ? 0x024u : 0x034u;
static constexpr uint32_t kVfeTopIrqMask1   = kVfeTopIrqMask0 + 4u;
static constexpr uint32_t kVfeBusIrqMask0   = kVfeIsLite ? 0x218u : 0xC18u;
static constexpr uint32_t kVfeBusIrqMask1   = kVfeBusIrqMask0 + 4u;
static constexpr uint32_t kVfeBusIrqStatus0 = kVfeIsLite ? 0x228u : 0xC28u;
static constexpr uint32_t kVfeBusIrqStatus1 = kVfeBusIrqStatus0 + 4u;
static constexpr uint32_t kVfeBusWrViolation = kVfeIsLite ? 0x264u : 0xC64u;
static constexpr uint32_t kVfeBusWrOverflow  = kVfeIsLite ? 0x268u : 0xC68u;
static constexpr uint32_t kVfeBusImgViolation = kVfeIsLite ? 0x270u : 0xC70u;
/* Full IFE0 exposes RDI0 as write master 24; IFE-lite0 starts RDI0 at write master 0. */
static constexpr uint32_t kWm0Base        = kVfeIsLite ? 0x400u : (0xE00u + 24u * 0x100u);
static constexpr uint32_t kWm0Cfg         = kWm0Base + 0x00u;   /* bit0 enable */
static constexpr uint32_t kWm0ImageAddr   = kWm0Base + 0x04u;   /* 32-bit IOVA */
static constexpr uint32_t kWm0FrameIncr   = kWm0Base + 0x08u;
static constexpr uint32_t kWm0ImageCfg0   = kWm0Base + 0x0Cu;   /* height << 16 | stride >> 4 */
static constexpr uint32_t kWm0ImageCfg1   = kWm0Base + 0x10u;
static constexpr uint32_t kWm0ImageCfg2   = kWm0Base + 0x14u;   /* stride */
static constexpr uint32_t kWm0PackerCfg   = kWm0Base + 0x18u;
static constexpr uint32_t kWm0IrqSubPeriod  = kWm0Base + 0x30u;
static constexpr uint32_t kWm0IrqSubPattern = kWm0Base + 0x34u;
static constexpr uint32_t kWm0FrameDropPeriod  = kWm0Base + 0x38u;
static constexpr uint32_t kWm0FrameDropPattern = kWm0Base + 0x3Cu;
static constexpr uint32_t kWm0MmuPrefetchCfg = kWm0Base + 0x60u;
static constexpr uint32_t kWm0MmuPrefetchMax = kWm0Base + 0x64u;
static constexpr uint32_t kWm0AddrStatus0  = kWm0Base + 0x70u;

/* ---- the frame: OV02C10 1928x1092 RAW10 (SGRBG10), MIPI-packed (4 pixels in 5 bytes) [OV] [VFE] ---- */
static constexpr uint32_t kFrameWidth  = 1928u;
static constexpr uint32_t kFrameHeight = 1092u;
static constexpr uint32_t kFrameStride = ((kFrameWidth * 10u / 8u) + 15u) & ~15u;   /* 2416 */
static constexpr uint32_t kFrameBytes  = kFrameStride * kFrameHeight;
/* level 4 streams into kStreamSlots frame slots (write master, latest frame, the one a reader copies) */
static constexpr uint32_t kFrameSlot   = (kFrameBytes + 0xFFFFu) & ~0xFFFFu;         /* 0x290000 */
static constexpr uint32_t kStreamSlots = 3u;
static constexpr uint32_t kDmaBytes    = (kFrameSlot * kStreamSlots + 0x1FFFFFu) & ~0x1FFFFFu; /* 8 MiB: four L3 tables */
static constexpr uint32_t kDmaL3Tables = kDmaBytes >> 21;
static constexpr uint32_t kDmaIova     = 0x20000000u;
static constexpr uint8_t  kDmaFill     = 0xA5u;

/* ---- apps SMMU streams of the camss node [DT, live: iommus] ---- */
struct SmmuStream { uint16_t sid; uint16_t mask; };
static constexpr SmmuStream kCamStreams[2] = { { 0x0800u, 0x0060u }, { 0x18A0u, 0x0000u } };

/* ---- OV02C10 stream controls [OV] ---- */
static constexpr uint16_t kOvRegStream   = 0x0100u;
static constexpr uint16_t kOvRegTestPattern = 0x4503u;  /* bit7 enable, bits 1:0 pattern - 1 */
static constexpr uint16_t kOvRegVts      = 0x380Eu;     /* 16-bit */
static constexpr uint16_t kOvRegExposure = 0x3501u;     /* 16-bit */
static constexpr uint16_t kOvRegAGain    = 0x3508u;     /* 16-bit, gain << 4 */
static constexpr uint16_t kOvRegDGain    = 0x350Au;     /* 24-bit, gain << 6 */
static constexpr uint16_t kOvRegXWin     = 0x3810u;     /* 16-bit: 1 without hflip, 2 with hflip */
static constexpr uint16_t kOvRegYWin     = 0x3812u;     /* 16-bit: 1 without vflip, 2 with vflip */
static constexpr uint16_t kOvRegRotate   = 0x3820u;     /* bit3 set without hflip, bit4 clear without vflip */
/* ASUS S5507QAD mounts the OV02C10 module 180 degrees from the Yoga reference.
 * Linux ov02c10 maps HFLIP=1 to XWin=2 + rotate bit3=0 and VFLIP=1 to
 * YWin=2 + rotate bit4=1.  Flipping both axes preserves the SGRBG Bayer phase. */
static constexpr bool     kOvRotate180   = X1E_MACHINE_ASUS_VIVOBOOK_S15;
static constexpr uint16_t kOvXWinValue   = kOvRotate180 ? 2u : 1u;
static constexpr uint16_t kOvYWinValue   = kOvRotate180 ? 2u : 1u;
static constexpr uint32_t kOvVtsDefault  = 1164u * 2u;  /* vts_min * lanes */
static constexpr uint32_t kOvExposureMargin = 8u;    /* [OV] OV02C10_EXPOSURE_MAX_MARGIN */
static constexpr uint32_t kOvExposureDefault = kOvVtsDefault - kOvExposureMargin;
static constexpr uint32_t kOvAGainDefault = 0x10u;
static constexpr uint32_t kOvDGainDefault = 0x400u;
static constexpr uint32_t kOvAGainMax = 0xF8u;       /* [OV] OV02C10_ANAL_GAIN_MAX */
static constexpr uint32_t kOvDGainMax = 0x3FFFu;     /* [OV] OV02C10_DGTL_GAIN_MAX */

} // namespace x1e_cam
