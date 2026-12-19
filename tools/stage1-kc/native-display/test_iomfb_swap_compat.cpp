// SPDX-License-Identifier: MIT
// Host ASan/UBSan unit test for macOS 27.3 IOMFB swap record translation and '&BGA' classification.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "X1EDpu10Bit.h"
#include "X1EIomfbSwapCompat.h"

int main()
{
    uint8_t src[x1e_iomfb::kIomfbSwapRecSize273];
    uint8_t dst[x1e_iomfb::kIomfbSwapRecSize272];

    for (uint32_t i = 0; i < sizeof(src); i++)
        src[i] = static_cast<uint8_t>((i * 37u + 13u) & 0xFFu);
    memset(dst, 0xAA, sizeof(dst));

    assert(!x1e_iomfb::x1eTranslateSwapRec2096To1760(nullptr, dst));
    assert(!x1e_iomfb::x1eTranslateSwapRec2096To1760(src, nullptr));
    assert(x1e_iomfb::x1eTranslateSwapRec2096To1760(src, dst));

    // Verify all three ranges: [0..152), [216..780)->[152..716), [812..1856)->[716..1760).
    assert(memcmp(dst + 0, src + 0, 152u) == 0);
    assert(memcmp(dst + 152, src + 216, 564u) == 0);
    assert(memcmp(dst + 716, src + 812, 1044u) == 0);

    // Check critical boundary offsets (swapID +144/+148, plane/surface offsets in middle & tail).
    assert(dst[144] == src[144]);
    assert(dst[151] == src[151]);
    assert(dst[152] == src[216]);
    assert(dst[715] == src[779]);
    assert(dst[716] == src[812]);
    assert(dst[1759] == src[1855]);

    const x1e_10bit::ScanoutFormatInfo lossInfo =
        x1e_10bit::classifyFormat(x1e_10bit::kFourccLosslessBGRA, true);
    assert(lossInfo.kind == x1e_10bit::kScanBgra8);
    assert(lossInfo.srcFmt == x1e_10bit::kSrcFmtBgra8);
    assert(lossInfo.unpack == x1e_10bit::kUnpackBgra);
    assert(lossInfo.bpp == 4u);

    const x1e_10bit::ScanoutFormatInfo bgraInfo =
        x1e_10bit::classifyFormat(x1e_10bit::kFourccBGRA, false);
    assert(bgraInfo.kind == x1e_10bit::kScanBgra8);
    assert(bgraInfo.bpp == 4u);

    const x1e_10bit::ScanoutFormatInfo losslessB3A8Info =
        x1e_10bit::classifyFormat(x1e_10bit::kFourccLosslessB3A8, true);
    assert(losslessB3A8Info.kind == x1e_10bit::kScanXr10);
    assert(losslessB3A8Info.srcFmt == x1e_10bit::kSrcFmtXr30);
    assert(losslessB3A8Info.unpack == x1e_10bit::kUnpackBgra);
    assert(losslessB3A8Info.bpp == 4u);
    assert(x1e_10bit::classifyFormat(x1e_10bit::kFourccLosslessB3A8, false).kind ==
           x1e_10bit::kScanUnsupported);

    printf("test_iomfb_swap_compat: PASS\n");
    return 0;
}
