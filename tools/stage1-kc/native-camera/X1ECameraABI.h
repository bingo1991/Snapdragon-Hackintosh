/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * X1ECameraABI.h: what user space sees of the X1ECamera kext's level 4 stream (plain C, shared with user-space tools).
 *
 *   sysctl debug.x1e_camera_stream=1   start: real image with auto exposure (needs boot-arg x1e-camera >= 3)
 *   sysctl debug.x1e_camera_stream=2   start: the sensor's colour bars
 *   sysctl debug.x1e_camera_stream=0   stop (the stream also stops by itself when nobody read a frame for
 *                                      X1E_CAM_IDLE_STOP_MS, or when frames stop coming)
 *   reading debug.x1e_camera_stream    1/2 running, 0 stopped, negative: the error the last stream ended with
 *   debug.x1e_camera_live              read: struct x1e_cam_live_header followed by the latest frame (frame_bytes of
 *                                      MIPI RAW10). Writing a uint32_t sequence number in the same call (newp) makes the
 *                                      read wait up to 250 ms for a frame newer than that one.
 *   debug.x1e_camera_next              read-only form for sandboxed readers (CMIO extension: its sandbox denies sysctl
 *                                      writes): starts the real-image stream if it is off, waits up to 250 ms for a frame
 *                                      newer than the newest at call time (EAGAIN if none); same layout as _live
 *   debug.x1e_camera_release           reading it stops the stream
 *   debug.x1e_camera_shutter           1 shutter closed, 0 open (gpio99)
 */
#ifndef X1E_CAMERA_ABI_H
#define X1E_CAMERA_ABI_H
#include <stdint.h>

#define X1E_CAM_LIVE_MAGIC 0x58314543u  /* 'X1EC' */
#define X1E_CAM_LIVE_VERSION 1u
#define X1E_CAM_IDLE_STOP_MS 8000u
#define X1E_CAM_BAYER_GRBG 1u
/* On the Yoga reference the camera shutter switch drives gpio99 (low = closed). The ASUS S5507QAD device tree has no
 * such switch, so ASUS builds report 0 (not closed) and never touch gpio99/gpio110. It does not cut the sensor;
 * the kext enforces it: while closed, every frame handed out is black (black level) and carries SHUTTER_CLOSED. */
#define X1E_CAM_SHUTTER_VALID 1u
#define X1E_CAM_SHUTTER_CLOSED 2u

struct x1e_cam_live_header {
    uint32_t magic, version, header_bytes;
    uint32_t seq;                   /* frames published since the stream started */
    uint32_t width, height, stride, frame_bytes;
    uint32_t bayer;                 /* X1E_CAM_BAYER_GRBG */
    uint32_t black_level;           /* 10-bit units */
    uint32_t exposure_lines, vts, again_x16, dgain_x1024;
    uint32_t mean16_r, mean16_g, mean16_b;  /* MSB-byte means x16 (black level included), sampled */
    uint32_t clip_permille;
    uint32_t ae_converged;
    uint32_t late_frames;
    uint64_t timestamp_ns;          /* buffer done, mach absolute time in ns */
    uint32_t fps_x100;              /* over the last second */
    uint32_t mode;                  /* 1 real image, 2 colour bars */
    uint32_t shutter;               /* X1E_CAM_SHUTTER_* bits: VALID = read, CLOSED = privacy shutter closed (frame is black) */
    uint32_t reserved[5];
};

#endif
