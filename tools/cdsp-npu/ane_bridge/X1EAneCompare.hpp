/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * X1EAneCompare.hpp: Strict DualProbe output surface comparator shared between
 * x1e-aned runtime verification and standalone offline negative tests.
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace x1e_ane {

struct CompareTensorSpec {
    uint32_t elms = 0u;
    uint32_t logical_w = 0u;
    uint32_t logical_rows = 0u;
    bool is_f32 = false;
};

struct CompareSummary {
    bool ok = false;
    double min_cos = 1.0;
    double worst_max_abs = 0.0;
    double worst_rel_l2 = 0.0;
    double worst_norm_ratio = 1.0;
    size_t worst_tensor = 0u;
    size_t worst_elem = 0u;
    std::string note;
};

static inline float cmp_f16_bits_to_f32(uint16_t h) {
    uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16;
    uint32_t exp = (h >> 10) & 0x1Fu;
    uint32_t mant = h & 0x03FFu;
    uint32_t f32 = 0u;
    if (exp == 0u) {
        if (mant == 0u) {
            f32 = sign;
        } else {
            int shift = 0;
            while ((mant & 0x0400u) == 0u) {
                mant <<= 1;
                shift++;
            }
            mant &= 0x03FFu;
            uint32_t e = static_cast<uint32_t>(127 - 14 - shift);
            f32 = sign | (e << 23) | (mant << 13);
        }
    } else if (exp == 0x1Fu) {
        f32 = sign | 0x7F800000u | (mant << 13);
    } else {
        uint32_t e = exp + (127u - 15u);
        f32 = sign | (e << 23) | (mant << 13);
    }
    float out = 0.0f;
    std::memcpy(&out, &f32, sizeof(out));
    return out;
}

static inline bool cmp_use_bpr64(uint32_t W, uint32_t rows, size_t cap_bytes, uint32_t &out_bpr64) {
    out_bpr64 = ((W * 2u) + 63u) & ~63u;
    if (rows > 1u && W > 0u && ((W * 2u) % 64u) != 0u) {
        size_t a64 = ((static_cast<size_t>(out_bpr64) * rows) + 4095u) & ~4095ULL;
        if (cap_bytes >= a64) return true;
    }
    return false;
}

static inline CompareSummary compare_surface_bytes_strict(
    const std::vector<std::vector<uint8_t>> &npu_raw,
    const std::vector<std::vector<uint8_t>> &cpu_raw,
    const std::vector<CompareTensorSpec> &specs) {
    CompareSummary res;
    if (npu_raw.size() != cpu_raw.size() || npu_raw.size() != specs.size() || specs.empty()) {
        res.ok = false;
        res.min_cos = 0.0;
        res.note = "output count mismatch";
        return res;
    }

    for (size_t j = 0u; j < specs.size(); ++j) {
        const auto &sp = specs[j];
        const auto &nr = npu_raw[j];
        const auto &cr = cpu_raw[j];
        if (nr.size() != cr.size()) {
            res.ok = false;
            res.min_cos = 0.0;
            res.worst_tensor = j;
            res.note = "output byte size mismatch out=" + std::to_string(j) +
                       " npu=" + std::to_string(nr.size()) + " cpu=" + std::to_string(cr.size());
            return res;
        }
        if (sp.elms == 0u) {
            res.ok = false;
            res.min_cos = 0.0;
            res.worst_tensor = j;
            res.note = "empty logical spec out=" + std::to_string(j);
            return res;
        }
        const size_t esz = sp.is_f32 ? 4u : 2u;
        uint32_t bpr64 = 0u;
        const bool bpr_mode = (!sp.is_f32 && cmp_use_bpr64(sp.logical_w, sp.logical_rows, cr.size(), bpr64) &&
                               static_cast<uint64_t>(sp.logical_w) * sp.logical_rows == sp.elms);
        const size_t min_bytes = bpr_mode
            ? (static_cast<size_t>(sp.logical_rows - 1u) * bpr64 + static_cast<size_t>(sp.logical_w) * 2u)
            : (static_cast<size_t>(sp.elms) * esz);
        if (cr.size() < min_bytes) {
            res.ok = false;
            res.min_cos = 0.0;
            res.worst_tensor = j;
            res.note = "truncated surface out=" + std::to_string(j) +
                       " got=" + std::to_string(cr.size()) + " need=" + std::to_string(min_bytes);
            return res;
        }

        double dot = 0.0, na = 0.0, nb = 0.0, err2 = 0.0, max_abs = 0.0, peak = 0.0;
        size_t worst_i = 0u;

        auto accumulate_elem = [&](size_t idx, double a, double b) -> bool {
            if (!std::isfinite(a) || !std::isfinite(b)) {
                res.ok = false;
                res.min_cos = 0.0;
                res.worst_tensor = j;
                res.worst_elem = idx;
                res.note = "non-finite value out=" + std::to_string(j) + " idx=" + std::to_string(idx);
                return false;
            }
            dot += a * b;
            na += a * a;
            nb += b * b;
            double d = std::fabs(a - b);
            err2 += d * d;
            if (d > max_abs) {
                max_abs = d;
                worst_i = idx;
            }
            peak = std::max(peak, std::fabs(b));
            return true;
        };

        if (sp.is_f32) {
            for (uint32_t i = 0u; i < sp.elms; ++i) {
                float a = 0.0f, b = 0.0f;
                std::memcpy(&a, nr.data() + static_cast<size_t>(i) * 4u, 4u);
                std::memcpy(&b, cr.data() + static_cast<size_t>(i) * 4u, 4u);
                if (!accumulate_elem(i, a, b)) return res;
            }
        } else if (bpr_mode) {
            for (uint32_t r = 0u; r < sp.logical_rows; ++r) {
                const size_t row_off = static_cast<size_t>(r) * bpr64;
                for (uint32_t c = 0u; c < sp.logical_w; ++c) {
                    uint16_t ua = 0u, ub = 0u;
                    std::memcpy(&ua, nr.data() + row_off + static_cast<size_t>(c) * 2u, 2u);
                    std::memcpy(&ub, cr.data() + row_off + static_cast<size_t>(c) * 2u, 2u);
                    if (!accumulate_elem(static_cast<size_t>(r) * sp.logical_w + c,
                                         cmp_f16_bits_to_f32(ua), cmp_f16_bits_to_f32(ub))) {
                        return res;
                    }
                }
            }
        } else {
            for (uint32_t i = 0u; i < sp.elms; ++i) {
                uint16_t ua = 0u, ub = 0u;
                std::memcpy(&ua, nr.data() + static_cast<size_t>(i) * 2u, 2u);
                std::memcpy(&ub, cr.data() + static_cast<size_t>(i) * 2u, 2u);
                if (!accumulate_elem(i, cmp_f16_bits_to_f32(ua), cmp_f16_bits_to_f32(ub))) return res;
            }
        }

        const double norm_a = std::sqrt(na);
        const double norm_b = std::sqrt(nb);
        const double norm_ratio = (norm_b > 1e-12) ? (norm_a / norm_b) : ((norm_a <= 1e-3) ? 1.0 : 999.0);
        const double rel_l2 = (norm_b > 1e-12) ? (std::sqrt(err2) / norm_b) : max_abs;
        const double cos_v = (na < 1e-12 && nb < 1e-12) ? ((max_abs <= 1e-3) ? 1.0 : 0.0)
                                                        : (dot / (norm_a * norm_b + 1e-18));

        if (cos_v < res.min_cos) {
            res.min_cos = cos_v;
            res.worst_tensor = j;
            res.worst_elem = worst_i;
        }
        if (max_abs > res.worst_max_abs) res.worst_max_abs = max_abs;
        if (rel_l2 > res.worst_rel_l2) res.worst_rel_l2 = rel_l2;
        if (std::fabs(norm_ratio - 1.0) > std::fabs(res.worst_norm_ratio - 1.0)) {
            res.worst_norm_ratio = norm_ratio;
        }

        bool pass = false;
        if (na < 1e-12 && nb < 1e-12) {
            pass = (max_abs <= 1e-3);
        } else if (peak < 0.05) {
            pass = (max_abs <= 0.01);
        } else {
            const bool scale_ok = (norm_ratio >= 0.95 && norm_ratio <= 1.05);
            const bool strict_acc = (cos_v >= 0.999 && (max_abs <= 0.05 || rel_l2 <= 0.02));
            /* Preserved MIL runtime heatmaps with small peak (e.g. cr_td out=1/5) */
            const bool low_mag_compat = (cos_v > 0.99 && max_abs <= 0.01);
            const bool sparse_compat = (cos_v > 0.99 && max_abs <= 0.02 * peak && rel_l2 <= 0.05);
            pass = scale_ok && (strict_acc || low_mag_compat || sparse_compat);
        }

        if (!pass) {
            char buf[256];
            std::snprintf(buf, sizeof(buf),
                          "mismatch out=%zu idx=%zu cos=%.6f max_abs=%.6f rel_l2=%.6f norm_ratio=%.4f peak=%.6f",
                          j, worst_i, cos_v, max_abs, rel_l2, norm_ratio, peak);
            res.ok = false;
            res.note = buf;
            return res;
        }
    }

    res.ok = true;
    res.note = "ok";
    return res;
}

} // namespace x1e_ane
