/* SPDX-License-Identifier: MIT */
/*
 * Compile-time machine profile shared by the native kexts.
 *
 * build-kc-x1e.sh sets these from config/machine.env (X1E_MACHINE):
 *   asus-vivobook-s15    primary target of this fork: ASUS Vivobook S 15
 *                        S5507QAD (X1E-78-100,
 *                        Samsung ATNA56AC03-0 2880x1620 OLED, no touchscreen)
 *   lenovo-yoga-slim7x   upstream reference / regression baseline
 *
 * The preprocessor fallback below stays 0 so standalone upstream tests keep
 * their Yoga baseline. Every configured ASUS build passes =1 explicitly.
 */
#ifndef X1E_MACHINE_DEFS_H
#define X1E_MACHINE_DEFS_H

#ifndef X1E_MACHINE_ASUS_VIVOBOOK_S15
#define X1E_MACHINE_ASUS_VIVOBOOK_S15 0
#endif

#if X1E_MACHINE_ASUS_VIVOBOOK_S15
#define X1E_FW_BOARD_SUBDIR "ASUSTeK/vivobook-s15"
#define X1E_PANEL_WIDTH 2880u
#define X1E_PANEL_HEIGHT 1620u
/* Measured native timing from Linux DRM (msm DPU, eDP-1): 2880x1620@120. */
#define X1E_PANEL_NATIVE_HZ 120u
#define X1E_PANEL_HTOTAL 2960u
#define X1E_PANEL_HSYNC_WIDTH 32u
#define X1E_PANEL_HBACK_PORCH 40u
#define X1E_PANEL_HFRONT_PORCH 8u
#define X1E_PANEL_VTOTAL 1652u
#define X1E_PANEL_VSYNC_WIDTH 8u
#define X1E_PANEL_VBACK_PORCH 8u
#define X1E_PANEL_VFRONT_PORCH 16u
#define X1E_PANEL_PIXEL_CLOCK_HZ 586800000u
#define X1E_PANEL_WIDTH_MM 340u
#define X1E_PANEL_HEIGHT_MM 190u
#define X1E_HAS_TOUCHSCREEN 0
#define X1E_HAS_YOGA_EC 0
/*
 * The ASUS DPU/eDP engine is already in the firmware-programmed 120 Hz mode.
 * The optional 60<->90 Hz switcher is Yoga-specific and must stay off here.
 */
#define X1E_PANEL_90HZ_SWITCH 0
#else
#define X1E_FW_BOARD_SUBDIR "LENOVO/83ED"
#define X1E_PANEL_WIDTH 2944u
#define X1E_PANEL_HEIGHT 1840u
#define X1E_PANEL_WIDTH_MM 302u
#define X1E_PANEL_HEIGHT_MM 189u
#define X1E_HAS_TOUCHSCREEN 1
#define X1E_HAS_YOGA_EC 1
#define X1E_PANEL_90HZ_SWITCH 1
#endif

#endif /* X1E_MACHINE_DEFS_H */
