// SPDX-License-Identifier: BSD-2-Clause-Patent
// c++ -std=c++20 -fsanitize=address,undefined test_av1_hidden.cpp -o /tmp/test-av1-hidden && /tmp/test-av1-hidden
#ifdef NDEBUG
#error This test requires assertions
#endif
#include "daemon/X1EAv1Hidden.h"
#include <cassert>
#include <cstdio>
#include <random>
using Bytes = std::vector<uint8_t>;

struct Put {
    Bytes d; uint32_t bit = 0;
    Put &operator()(uint32_t v, uint32_t n) {
        while (n--) { if (!(bit & 7u)) d.push_back(0); d.back() |= uint8_t(((v >> n) & 1u) << (7u - (bit & 7u))); ++bit; }
        return *this;
    }
};
static Bytes obu(uint32_t type, const Bytes &b, int ext = -1) {
    Bytes o{uint8_t(type << 3 | (ext >= 0 ? 4 : 0) | 2)};
    if (ext >= 0) o.push_back(uint8_t(ext));
    o.push_back(uint8_t(b.size())); o.insert(o.end(), b.begin(), b.end()); return o;
}
static Bytes join(std::initializer_list<Bytes> l) { Bytes o; for (auto &x : l) o.insert(o.end(), x.begin(), x.end()); return o; }

struct Kind { bool model, ids, tools, order; };
static Bytes seq(const Kind &k) {
    Put p; p(0, 3)(0, 1)(0, 1)(k.model, 1);
    if (k.model) p(1, 32)(30, 32)(0, 1)(1, 1)(9, 5)(1, 32)(6, 5)(4, 5);   // removal 7 bits, presentation 5 bits
    p(0, 1)(0, 5)(0, 12)(8, 5)(0, 1);
    if (k.model) p(1, 1)(3, 10)(3, 10)(0, 1);
    p(10, 4)(10, 4)(1079, 11)(1919, 11)(k.ids, 1);
    if (k.ids) p(3, 4)(2, 3);                                             // 8 bits
    p(7, 3)(15, 4)(k.order, 1);
    if (k.order) p(3, 2);
    if (k.tools) p(1, 1)(1, 1); else p(0, 1)(0, 1);
    if (k.order) p(6, 3);
    p(1, 1)(0, 20);
    return p.d;
}
static Bytes frame(const Kind &k, uint32_t type, bool show, bool showable, uint32_t refresh, uint32_t id = 0) {
    Put p; p(0, 1)(type, 2)(show, 1);
    if (!show) p(showable, 1);
    if (type != 3) p(0, 1);
    p(0, 1);
    if (k.tools) p(1, 1)(0, 1);
    if (k.ids) p(id, 8);
    if (type != 3) p(0, 1);
    if (k.order) p(5, 7);
    if (type == 1) p(3, 3);
    if (k.model) p(1, 1)(77, 7);
    if (type != 3) p(refresh, 8);
    p(0, 8)(0x155, 32);
    return p.d;
}

int main() {
    for (int bits = 0; bits < 16; ++bits) {
        const Kind k{bool(bits & 1), bool(bits & 2), bool(bits & 4), bool(bits & 8)};
        for (uint32_t type = 1; type < 4; ++type) for (uint32_t slot = 0; slot < 8; ++slot) for (int able = 0; able < 2; ++able) {
            x1e_av1::Seq s; Bytes out;
            assert(!x1e_av1::showHidden(s, seq(k).data(), 0, out));
            const Bytes first = join({obu(2, {}), obu(1, seq(k)), obu(6, frame(k, 0, true, false, 0xFF))});
            assert(!x1e_av1::showHidden(s, first.data(), uint32_t(first.size()), out) && out.empty() && s.valid);
            const Bytes u = obu(6, frame(k, type, false, able, 1u << slot | 0x80u, 0xA5));
            assert(x1e_av1::showHidden(s, u.data(), uint32_t(u.size()), out));
            Put w; w(1, 1)(type == 3 ? 0 : slot, 3);
            if (k.model) w(0, 5);
            if (k.ids) w(0xA5, 8);
            w(1, 1);
            assert(out == obu(3, w.d));
        }
        // Left alone: a shown picture, one behind hidden ones, a hidden key frame, a picture that no slot keeps, no sequence header.
        x1e_av1::Seq s; Bytes out; const Bytes q = obu(1, seq(k)); x1e_av1::showHidden(s, q.data(), uint32_t(q.size()), out);
        const Bytes h = obu(6, frame(k, 1, false, true, 4)), v = obu(6, frame(k, 1, true, false, 4));
        for (const Bytes &u : {v, join({h, h, v}), join({h, obu(3, {0xA8})}), obu(6, frame(k, 0, false, true, 0xFF)), obu(6, frame(k, 1, false, true, 0))})
            assert(!x1e_av1::showHidden(s, u.data(), uint32_t(u.size()), out) && out.empty());
        x1e_av1::Seq none; assert(!x1e_av1::showHidden(none, h.data(), uint32_t(h.size()), out) && out.empty());
        const Bytes e = obu(6, frame(k, 1, false, true, 4), 0x28);        // layers: the header keeps the extension byte
        assert(x1e_av1::showHidden(s, e.data(), uint32_t(e.size()), out) && out[0] == 0x1E && out[1] == 0x28);
    }
    std::mt19937 r(1); // Damaged input must stay inside the buffer (address sanitizer).
    for (int i = 0; i < 300000; ++i) {
        const Kind k{bool(r() & 1), bool(r() & 1), bool(r() & 1), bool(r() & 1)};
        Bytes u = join({obu(1, seq(k)), obu(6, frame(k, 1, false, true, 4))}), out; x1e_av1::Seq s;
        for (int j = 0; j < 3; ++j) u[r() % u.size()] = uint8_t(r());
        u.resize(1 + r() % u.size()); u.shrink_to_fit(); x1e_av1::showHidden(s, u.data(), uint32_t(u.size()), out); assert(out.size() < 16);
    }
    puts("PASS hidden AV1 pictures sent on their own");
}
