// SPDX-License-Identifier: MIT
// Clean-room macOS 27.3 (26C60) IOMFBSwapRec (2096 -> 1760 bytes) compatibility translation.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace x1e_iomfb {

static constexpr uint32_t kIomfbSwapRecSize272 = 1760u;
static constexpr uint32_t kIomfbSwapRecSize273 = 2096u;

// Translate macOS 27.3 (2096-byte) IOMFBSwapRec into macOS 27.2 (1760-byte) layout.
// Exact verified field shift between 27.2 vma2 and 27.3 mac17j:
//   dst[0..152)    <- src[0..152)    (152 B, delta 0)
//   dst[152..716)  <- src[216..780)  (564 B, delta -64)
//   dst[716..1760) <- src[812..1856) (1044 B, delta -96)
static inline bool x1eTranslateSwapRec2096To1760(const uint8_t *src, uint8_t *dst)
{
    if (!src || !dst)
        return false;
    memcpy(dst + 0, src + 0, 152u);
    memcpy(dst + 152, src + 216, 564u);
    memcpy(dst + 716, src + 812, 1044u);
    return true;
}

} // namespace x1e_iomfb
