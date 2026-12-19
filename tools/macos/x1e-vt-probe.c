// SPDX-License-Identifier: MIT
//
// Minimal VideoToolbox capability probe for x1e-verify-all.command.
// Exit status is zero only when both H.264 and HEVC report hardware decode.

#include <CoreMedia/CoreMedia.h>
#include <VideoToolbox/VideoToolbox.h>
#include <stdio.h>

int
main(void)
{
    const int h264 = VTIsHardwareDecodeSupported(kCMVideoCodecType_H264);
    const int hevc = VTIsHardwareDecodeSupported(kCMVideoCodecType_HEVC);
    printf("H264=%d HEVC=%d\n", h264, hevc);
    return (h264 && hevc) ? 0 : 1;
}
