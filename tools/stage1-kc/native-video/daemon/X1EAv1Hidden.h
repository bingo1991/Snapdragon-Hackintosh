// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// FFmpeg gives VideoToolbox every coded AV1 picture as a sample of its own, hidden reference pictures as well, and wants an
// image back for each (measured on an M4: Apple's decoder returns one). The VPU has no output for a picture that is not
// shown. An AV1 stream can show a decoded picture later with a frame header that holds show_existing_frame and the number of
// the reference slot. Such a header behind a sample of hidden pictures makes the VPU deliver the last one.
//
// The result is for the VPU only: its firmware also shows a picture with showable_frame = 0 (measured). Apple's decoder
// refuses that, as the specification demands.
//
// Written from the AV1 bitstream specification, sections 5.5 (sequence header) and 5.9.2 (uncompressed header).
#pragma once
#include <cstdint>
#include <vector>

namespace x1e_av1 {

struct Bits {
    const uint8_t *p;
    uint64_t n, at = 0;  // in bits
    bool bad = false;
    Bits(const uint8_t *d, uint64_t bytes) : p(d), n(bytes * 8u) {}
    uint32_t get(uint32_t count) {
        uint32_t v = 0;
        while (count--) {
            if (at >= n) { bad = true; return 0; }
            v = (v << 1) | ((p[at >> 3] >> (7u - (at & 7u))) & 1u);
            ++at;
        }
        return v;
    }
    bool flag() { return get(1) != 0u; }
    void uvlc() {
        uint32_t zeros = 0;
        while (!bad && !flag()) if (++zeros == 32u) return;
        get(zeros);
    }
};

struct Seq {  // what the start of a frame header depends on
    bool valid = false;
    bool decoderModel = false, equalInterval = false, frameIds = false;
    uint8_t removalBits = 0, presentationBits = 0, idBits = 0, orderBits = 0;
    uint8_t screenTools = 0, integerMv = 0;  // 2: each frame says
    uint8_t points = 0;
    bool pointModel[32]{};
    uint16_t pointIdc[32]{};

    bool parse(const uint8_t *body, uint64_t size) {
        *this = Seq{};
        Bits b(body, size);
        b.get(3);                            // seq_profile
        b.get(1);                            // still_picture
        if (b.flag()) return false;          // reduced_still_picture_header: never hidden
        uint32_t delayBits = 0;
        if (b.flag()) {                      // timing_info_present_flag
            b.get(32); b.get(32);
            equalInterval = b.flag();
            if (equalInterval) b.uvlc();
            decoderModel = b.flag();
            if (decoderModel) {
                delayBits = b.get(5) + 1u;
                b.get(32);
                removalBits = uint8_t(b.get(5) + 1u);
                presentationBits = uint8_t(b.get(5) + 1u);
            }
        }
        const bool displayDelay = b.flag();
        points = uint8_t(b.get(5) + 1u);
        for (uint32_t i = 0; i < points; ++i) {
            pointIdc[i] = uint16_t(b.get(12));
            if (b.get(5) > 7u) b.get(1);     // seq_tier
            if (decoderModel && (pointModel[i] = b.flag())) { b.get(delayBits); b.get(delayBits); b.get(1); }
            if (displayDelay && b.flag()) b.get(4);
        }
        const uint32_t w = b.get(4) + 1u, h = b.get(4) + 1u;
        b.get(w); b.get(h);
        frameIds = b.flag();
        if (frameIds) { const uint32_t delta = b.get(4) + 2u; idBits = uint8_t(b.get(3) + delta + 1u); }
        b.get(3);                            // 128x128 superblocks, filter intra, intra edge filter
        b.get(4);                            // interintra, masked, warped, dual filter
        const bool orderHint = b.flag();
        if (orderHint) b.get(2);
        screenTools = b.flag() ? 2u : uint8_t(b.get(1));
        integerMv = !screenTools || b.flag() ? 2u : uint8_t(b.get(1));
        if (orderHint) orderBits = uint8_t(b.get(3) + 1u);
        return valid = !b.bad;
    }
};

// The reference slot that holds a hidden picture after it is decoded, or -1 if it cannot be shown.
static inline int hiddenSlot(const Seq &s, const uint8_t *body, uint64_t size, uint32_t temporal, uint32_t spatial, bool extension,
                             uint32_t &frameId) {
    if (!s.valid) return -1;
    Bits b(body, size);
    if (b.flag()) return -1;                 // show_existing_frame
    const uint32_t type = b.get(2);
    if (b.flag()) return -1;                 // show_frame
    b.get(1);                                // showable_frame
    if (type == 0u) return -1;               // showing a hidden key frame would load all reference slots with it
    const bool resilient = type == 3u || b.flag();
    b.get(1);                                // disable_cdf_update
    if ((s.screenTools == 2u ? b.flag() : s.screenTools != 0u) && s.integerMv == 2u) b.get(1);
    frameId = s.frameIds ? b.get(s.idBits) : 0u;
    if (type != 3u) b.get(1);                // frame_size_override_flag
    b.get(s.orderBits);
    if (type == 1u && !resilient) b.get(3);  // primary_ref_frame
    if (s.decoderModel && b.flag())
        for (uint32_t i = 0; i < s.points; ++i) {
            const uint32_t idc = s.pointIdc[i];
            if (s.pointModel[i] && (!idc || !extension || (((idc >> temporal) & 1u) && ((idc >> (spatial + 8u)) & 1u))))
                b.get(s.removalBits);
        }
    const uint32_t refresh = type == 3u ? 0xFFu : b.get(8);
    if (b.bad || !refresh) return -1;
    return __builtin_ctz(refresh);
}

// unit: checked OBUs, each inside the buffer. Appends the header if all pictures in the unit are hidden and the last one can be
// shown. Keeps the sequence header for the units after it.
static inline bool showHidden(Seq &seq, const uint8_t *unit, uint32_t n, std::vector<uint8_t> &out) {
    const uint8_t *last = nullptr;
    uint64_t lastSize = 0;
    uint8_t ext = 0;
    bool hasExt = false, shown = false;
    for (uint32_t at = 0; at < n;) {
        const uint8_t head = unit[at++];
        const uint32_t type = (head >> 3) & 15u;
        const bool e = (head & 4u) != 0u;
        if (e && at >= n) return false;
        const uint8_t x = e ? unit[at++] : 0u;
        uint64_t size = 0;
        if (head & 2u) {
            for (uint32_t k = 0; ; ++k) {
                if (at >= n || k == 8u) return false;
                const uint8_t v = unit[at++];
                size |= uint64_t(v & 0x7Fu) << (7u * k);
                if (!(v & 0x80u)) break;
            }
        } else size = n - at;
        if (size > n - at) return false;
        if (type == 1u) (void)seq.parse(unit + at, size);
        if ((type == 3u || type == 6u) && size) {
            const uint8_t f = unit[at];
            shown |= (f & 0x80u) || (f & 0x10u);
            last = unit + at; lastSize = size; ext = x; hasExt = e;
        }
        at += uint32_t(size);
    }
    if (!last || shown) return false;
    uint32_t id = 0;
    const int slot = hiddenSlot(seq, last, lastSize, ext >> 5, (ext >> 3) & 3u, hasExt, id);
    if (slot < 0) return false;
    uint8_t body[12]{};
    uint32_t bit = 0;
    const auto put = [&](uint32_t v, uint32_t count) {
        while (count--) { body[bit >> 3] |= uint8_t(((v >> count) & 1u) << (7u - (bit & 7u))); ++bit; }
    };
    put(1u, 1);
    put(uint32_t(slot), 3);
    if (seq.decoderModel && !seq.equalInterval) put(0u, seq.presentationBits);
    if (seq.frameIds) put(id, seq.idBits);
    put(1u, 1);                              // trailing bit
    const uint8_t bytes = uint8_t((bit + 7u) >> 3);
    out.push_back(hasExt ? 0x1Eu : 0x1Au);   // OBU_FRAME_HEADER with a size
    if (hasExt) out.push_back(ext);
    out.push_back(bytes);
    out.insert(out.end(), body, body + bytes);
    return true;
}

}  // namespace x1e_av1
