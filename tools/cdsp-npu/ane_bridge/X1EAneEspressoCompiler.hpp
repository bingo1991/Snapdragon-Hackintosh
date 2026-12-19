/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * X1EAneEspressoCompiler.hpp: Direct Espresso (.espresso.net + .espresso.weights)
 * to Hexagon NPU EXEC_GRAPH compiler with VTCM liveness allocation and dynamic-width
 * SubProc compilation sharing one quantized/dequantized weight buffer on CDSP.
 */
#pragma once

#include "X1EAneCore.hpp"
#include "X1EAneEspressoCpu.hpp"

#include <climits>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace x1e_ane {

namespace esp_detail {

struct EspBlobSlice {
    uint64_t offset = 0;
    uint64_t size = 0;
};

struct EspWeightsArchive {
    NSData *data = nil;
    const uint8_t *base = nullptr;
    size_t len = 0;
    std::unordered_map<uint32_t, EspBlobSlice> blobs;

    bool load(NSString *path, std::string &err) {
        blobs.clear();
        data = nil;
        base = nullptr;
        len = 0;
        if (!path || path.length == 0) {
            err = "empty weights path";
            return false;
        }
        NSError *nsErr = nil;
        data = [NSData dataWithContentsOfFile:path options:NSDataReadingMappedIfSafe error:&nsErr];
        if (!data || data.length < 8) {
            err = "failed to read weights file";
            return false;
        }
        base = static_cast<const uint8_t *>(data.bytes);
        len = static_cast<size_t>(data.length);

        uint64_t num_blobs = 0;
        memcpy(&num_blobs, base, sizeof(num_blobs));
        if (num_blobs > 1000000ULL || 8ULL + num_blobs * 16ULL > len) {
            err = "corrupt espresso weights header";
            return false;
        }

        uint64_t cursor = 8ULL + num_blobs * 16ULL;
        for (uint64_t i = 0; i < num_blobs; ++i) {
            const uint8_t *ent = base + 8ULL + i * 16ULL;
            uint32_t bid = 0;
            uint64_t bsz = 0;
            memcpy(&bid, ent, 4);
            memcpy(&bsz, ent + 8, 8);
            if (cursor + bsz > len) {
                err = "espresso weights blob exceeds EOF";
                return false;
            }
            blobs[bid] = {cursor, bsz};
            cursor += bsz;
        }
        return true;
    }

    const uint8_t *get_blob(uint32_t bid, uint64_t &out_sz) const {
        auto it = blobs.find(bid);
        if (it == blobs.end()) return nullptr;
        out_sz = it->second.size;
        return base + it->second.offset;
    }
};

static inline uint32_t json_u32(NSDictionary *d, NSString *k, uint32_t def = 0u) {
    id v = d[k];
    if (!v || [v isKindOfClass:[NSNull class]]) return def;
    if ([v isKindOfClass:[NSNumber class]]) return [v unsignedIntValue];
    return def;
}

static inline int32_t json_i32(NSDictionary *d, NSString *k, int32_t def = 0) {
    id v = d[k];
    if (!v || [v isKindOfClass:[NSNull class]]) return def;
    if ([v isKindOfClass:[NSNumber class]]) return [v intValue];
    return def;
}

static inline std::vector<std::string> split_comma_names(id val) {
    std::vector<std::string> out;
    if ([val isKindOfClass:[NSString class]]) {
        std::string s = [val UTF8String];
        size_t pos = 0;
        while (pos < s.size()) {
            size_t nxt = s.find(',', pos);
            std::string tok = (nxt == std::string::npos) ? s.substr(pos) : s.substr(pos, nxt - pos);
            tok = trim(tok);
            if (!tok.empty()) out.push_back(tok);
            if (nxt == std::string::npos) break;
            pos = nxt + 1;
        }
    } else if ([val isKindOfClass:[NSArray class]]) {
        for (id item in (NSArray *)val) {
            if ([item isKindOfClass:[NSString class]]) {
                std::string tok = trim([item UTF8String]);
                if (!tok.empty()) out.push_back(tok);
            }
        }
    }
    return out;
}

static inline std::array<uint32_t, 4> shape_dict_to_nchw(NSDictionary *sd) {
    uint32_t n = std::max<uint32_t>(1u, json_u32(sd, @"n", 1u));
    uint32_t k = std::max<uint32_t>(1u, json_u32(sd, @"k", 1u));
    uint32_t h = std::max<uint32_t>(1u, json_u32(sd, @"h", 1u));
    uint32_t w = std::max<uint32_t>(1u, json_u32(sd, @"w", 1u));
    return {n, k, h, w};
}

} // namespace esp_detail

enum class EspOpType {
    Conv,
    Pool,
    Transpose,
};

struct EspLayerDesc {
    EspOpType op = EspOpType::Conv;
    std::string name;
    std::vector<std::string> bottoms;
    std::vector<std::string> tops;

    /* Conv fields */
    uint32_t Ci = 0u, Co = 0u, Nx = 1u, Ny = 1u;
    uint32_t sx = 1u, sy = 1u, groups = 1u;
    uint32_t pl = 0u, pr = 0u, pt = 0u, pb = 0u;
    uint32_t pad_mode = 0u;
    uint8_t fused_act = X1E_NPU_ACT_NONE;
    bool wt_kw_padded = false;
    bool has_bias = false;
    uint32_t wt_off = 0u, wt_bytes = 0u;
    uint32_t bias_off = 0u, bias_bytes = 0u;
    uint32_t wd4[4] = {1u, 1u, 1u, 1u};

    /* Pool fields */
    uint32_t avg_or_max = 1u;
    uint32_t top_shape_style = 0u;
    uint32_t global_pooling = 0u;

    /* Transpose fields (perm in NCHW: out[d] = in[perm[d]]) */
    uint32_t perm[4] = {0u, 1u, 2u, 3u};
};

static constexpr uint32_t kX1eEspCompilerVer = 2u;
static constexpr uint32_t kX1eEspDequantVer  = 1u;
static constexpr uint32_t kX1eEspLayoutVer   = 2u;

struct EspressoDynamicPlan {
    std::mutex mu;
    bool has_dynamic_width = false;
    std::string net_path;
    uint64_t content_hash = 0u;
    std::vector<EspLayerDesc> layers;
    std::vector<std::string> in_names;
    std::vector<std::string> out_names;
    std::vector<std::array<uint32_t, 4>> default_in_shapes;
    std::vector<uint32_t> known_widths;
    std::unordered_map<uint32_t, uint32_t> width_to_proc_idx;
    static constexpr size_t kMaxWidthProcs = 64u;
};

static inline std::shared_ptr<EspressoDynamicPlan> clone_espresso_dynamic_plan(const EspressoDynamicPlan &src,
                                                                               uint32_t initial_procs_count) {
    auto dst = std::make_shared<EspressoDynamicPlan>();
    dst->has_dynamic_width = src.has_dynamic_width;
    dst->net_path = src.net_path;
    dst->content_hash = src.content_hash;
    dst->layers = src.layers;
    dst->in_names = src.in_names;
    dst->out_names = src.out_names;
    dst->default_in_shapes = src.default_in_shapes;
    dst->known_widths = src.known_widths;
    if (!src.default_in_shapes.empty() && initial_procs_count >= 1u) {
        dst->width_to_proc_idx[src.default_in_shapes[0][3]] = 0u;
    }
    return dst;
}

namespace esp_detail {

static inline bool read_inline_or_blob_f32(NSDictionary *layer,
                                            NSString *blobKey,
                                            const EspWeightsArchive &wtArch,
                                            uint32_t expect_elms,
                                            std::vector<float> &out,
                                            std::string &err) {
    if (layer[blobKey]) {
        uint32_t bid = json_u32(layer, blobKey, 0u);
        uint64_t bsz = 0u;
        const uint8_t *ptr = wtArch.get_blob(bid, bsz);
        if (!ptr) {
            err = std::string("missing blob ") + [blobKey UTF8String] + "=" + std::to_string(bid);
            return false;
        }
        if (bsz == (uint64_t)expect_elms * 4ULL) {
            out.resize(expect_elms);
            memcpy(out.data(), ptr, (size_t)bsz);
            return true;
        }
        if (bsz == (uint64_t)expect_elms * 2ULL) {
            out.resize(expect_elms);
            const uint16_t *u16 = reinterpret_cast<const uint16_t *>(ptr);
            for (uint32_t i = 0u; i < expect_elms; ++i) out[i] = f16_bits_to_f32(u16[i]);
            return true;
        }
        err = std::string("blob ") + [blobKey UTF8String] + " size mismatch: got " +
              std::to_string(bsz) + " expect_elms=" + std::to_string(expect_elms);
        return false;
    }
    return false;
}

static inline bool extract_conv_weights_and_bias(NSDictionary *layer,
                                                 const EspWeightsArchive &wtArch,
                                                 WtDedupState &wt_dedup,
                                                 EspLayerDesc &desc,
                                                 std::string &err) {
    const uint32_t Ci = desc.Ci, Co = desc.Co, groups = desc.groups ? desc.groups : 1u;
    if (Ci == 0u || Co == 0u || (Ci % groups) != 0u || (Co % groups) != 0u) {
        err = "invalid conv channels/groups";
        return false;
    }
    const uint32_t Ci_g = Ci / groups;
    const uint64_t expect_w = (uint64_t)Co * Ci_g * desc.Ny * desc.Nx;
    std::vector<float> wvals;

    NSDictionary *wdict = [layer[@"weights"] isKindOfClass:[NSDictionary class]] ? layer[@"weights"] : nil;
    if (layer[@"quantization_lut_weights_blob"] && layer[@"quantization_ranges_blob"]) {
        uint32_t lut_bid = json_u32(layer, @"quantization_lut_weights_blob", 0u);
        uint32_t rng_bid = json_u32(layer, @"quantization_ranges_blob", 0u);
        uint64_t lut_sz = 0u, rng_sz = 0u;
        const uint8_t *qlut = wtArch.get_blob(lut_bid, lut_sz);
        const uint8_t *qrng = wtArch.get_blob(rng_bid, rng_sz);
        if (!qlut || !qrng || lut_sz != expect_w || rng_sz != (uint64_t)Co * 8ULL) {
            err = "LUT8 weight blob size mismatch";
            return false;
        }
        const float *mins = reinterpret_cast<const float *>(qrng);
        const float *maxs = mins + Co;
        wvals.resize((size_t)expect_w);
        const uint64_t per_oc = expect_w / Co;
        for (uint32_t oc = 0u; oc < Co; ++oc) {
            const float lo = mins[oc];
            const float scale = (maxs[oc] - lo) * (1.0f / 255.0f);
            const uint8_t *src = qlut + (size_t)oc * per_oc;
            float *dst = wvals.data() + (size_t)oc * per_oc;
            for (uint64_t k = 0u; k < per_oc; ++k) {
                dst[k] = lo + (float)src[k] * scale;
            }
        }
    } else if (wdict && wdict[@"W_U8"] && wdict[@"per_ch_qscale"] && wdict[@"per_ch_qbias"]) {
        NSArray *wu8 = wdict[@"W_U8"];
        NSArray *qs = wdict[@"per_ch_qscale"];
        NSArray *qb = wdict[@"per_ch_qbias"];
        if (![wu8 isKindOfClass:[NSArray class]] || wu8.count != expect_w ||
            ![qs isKindOfClass:[NSArray class]] || qs.count != Co ||
            ![qb isKindOfClass:[NSArray class]] || qb.count != Co) {
            err = "W_U8 inline weight size mismatch";
            return false;
        }
        wvals.resize((size_t)expect_w);
        const uint64_t per_oc = expect_w / Co;
        for (uint32_t oc = 0u; oc < Co; ++oc) {
            const float sc = [qs[oc] floatValue];
            const float zr = [qb[oc] floatValue];
            float *dst = wvals.data() + (size_t)oc * per_oc;
            for (uint64_t k = 0u; k < per_oc; ++k) {
                dst[k] = sc * [wu8[(NSUInteger)((uint64_t)oc * per_oc + k)] floatValue] + zr;
            }
        }
    } else if (layer[@"blob_weights_f16"]) {
        if (!read_inline_or_blob_f32(layer, @"blob_weights_f16", wtArch, (uint32_t)expect_w, wvals, err)) return false;
    } else if (layer[@"blob_weights"]) {
        if (!read_inline_or_blob_f32(layer, @"blob_weights", wtArch, (uint32_t)expect_w, wvals, err)) return false;
    } else {
        err = "unsupported conv weight encoding in " + desc.name;
        return false;
    }

    const uint32_t co_g = Co / groups;
    const bool is_dw3 = (groups == Ci && Ci == Co && desc.Ny == 3u && desc.Nx == 3u &&
                         desc.sy == desc.sx && desc.pt == desc.pb && desc.pl == desc.pr && desc.pt == desc.pl);
    const bool shape_ok = (groups == 1u) || (co_g <= 128u && Ci_g >= 4u);
    uint32_t eff_kw = desc.Nx;
    desc.wt_kw_padded = false;
    if (!is_dw3 && desc.Nx >= 3u && (desc.Nx & 1u) && (desc.sx == 1u || desc.sx == 2u) &&
        shape_ok && getenv("X1E_ANE_NO_KWPAD") == nullptr) {
        const uint32_t rows = Co * Ci_g * desc.Ny;
        std::vector<float> padded((size_t)rows * (desc.Nx + 1u), 0.0f);
        for (uint32_t r = 0u; r < rows; ++r) {
            for (uint32_t k = 0u; k < desc.Nx; ++k) {
                padded[(size_t)r * (desc.Nx + 1u) + k] = wvals[(size_t)r * desc.Nx + k];
            }
        }
        wvals.swap(padded);
        eff_kw = desc.Nx + 1u;
        desc.wt_kw_padded = true;
    }

    std::vector<uint16_t> w16(wvals.size());
    for (size_t i = 0; i < wvals.size(); ++i) w16[i] = f32_to_f16_bits(wvals[i]);
    desc.wt_bytes = (uint32_t)(w16.size() * 2u);
    desc.wt_off = wt_dedup.intern_raw(w16.data(), desc.wt_bytes);
    desc.wd4[0] = Co;
    desc.wd4[1] = Ci_g;
    desc.wd4[2] = desc.Ny;
    desc.wd4[3] = eff_kw;

    desc.has_bias = false;
    if (json_u32(layer, @"has_biases", 0u) != 0u || layer[@"blob_biases"]) {
        std::vector<float> bvals;
        if (layer[@"blob_biases"]) {
            if (!read_inline_or_blob_f32(layer, @"blob_biases", wtArch, Co, bvals, err)) return false;
        } else if (wdict && [wdict[@"bias"] isKindOfClass:[NSArray class]] && [wdict[@"bias"] count] == Co) {
            bvals.resize(Co);
            NSArray *ba = wdict[@"bias"];
            for (uint32_t oc = 0u; oc < Co; ++oc) bvals[oc] = [ba[oc] floatValue];
        }
        if (bvals.size() == Co) {
            std::vector<uint16_t> b16(Co);
            for (uint32_t oc = 0u; oc < Co; ++oc) b16[oc] = f32_to_f16_bits(bvals[oc]);
            desc.bias_bytes = Co * 2u;
            desc.bias_off = wt_dedup.intern_raw(b16.data(), desc.bias_bytes);
            desc.has_bias = true;
        }
    }
    return true;
}

static inline bool compile_subproc_for_shapes(const EspressoDynamicPlan &dp,
                                              const std::vector<std::array<uint32_t, 4>> &in_shapes,
                                              SubProc &out_proc,
                                              std::string &fail_reason) {
    if (in_shapes.size() != dp.in_names.size() || dp.in_names.empty() || dp.out_names.empty()) {
        fail_reason = "espresso input shape count mismatch";
        return false;
    }
    out_proc = SubProc{};
    out_proc.total_ext_scratch_bytes = 4096u;

    /* Pass 1: shape inference + last-use liveness */
    std::unordered_map<std::string, std::array<uint32_t, 4>> shapes;
    std::unordered_map<std::string, int> last_use;
    for (size_t i = 0u; i < dp.in_names.size(); ++i) {
        shapes[dp.in_names[i]] = in_shapes[i];
    }
    for (const auto &on : dp.out_names) {
        last_use[on] = INT_MAX;
    }

    struct ResolvedPad {
        uint32_t pt = 0u, pb = 0u, pl = 0u, pr = 0u;
        std::array<uint32_t, 4> in_d4 = {};
        std::array<uint32_t, 4> out_d4 = {};
    };
    std::vector<ResolvedPad> resolved(dp.layers.size());

    for (size_t li = 0u; li < dp.layers.size(); ++li) {
        const auto &L = dp.layers[li];
        for (const auto &bn : L.bottoms) {
            auto itlu = last_use.find(bn);
            if (itlu == last_use.end() || itlu->second < (int)li) last_use[bn] = (int)li;
        }
        if (L.bottoms.empty() || L.tops.empty() || !shapes.count(L.bottoms[0])) {
            fail_reason = "missing bottom shape for layer " + L.name;
            return false;
        }
        const auto xd4 = shapes[L.bottoms[0]];
        auto &rp = resolved[li];
        rp.in_d4 = xd4;

        if (L.op == EspOpType::Conv) {
            uint32_t Hi = xd4[2], Wi = xd4[3];
            uint32_t Ho = 0u, Wo = 0u;
            uint32_t pt = L.pt, pb = L.pb, pl = L.pl, pr = L.pr;
            if (L.pad_mode == 1u) {
                Ho = (Hi + L.sy - 1u) / L.sy;
                Wo = (Wi + L.sx - 1u) / L.sx;
                uint32_t pht = ((Ho - 1u) * L.sy + L.Ny > Hi) ? ((Ho - 1u) * L.sy + L.Ny - Hi) : 0u;
                uint32_t pwt = ((Wo - 1u) * L.sx + L.Nx > Wi) ? ((Wo - 1u) * L.sx + L.Nx - Wi) : 0u;
                pt = pht >> 1; pb = pht - pt;
                pl = pwt >> 1; pr = pwt - pl;
            } else {
                Ho = (Hi + pt + pb >= L.Ny) ? ((Hi + pt + pb - L.Ny) / L.sy + 1u) : 1u;
                Wo = (Wi + pl + pr >= L.Nx) ? ((Wi + pl + pr - L.Nx) / L.sx + 1u) : 1u;
            }
            rp.pt = pt; rp.pb = pb; rp.pl = pl; rp.pr = pr;
            rp.out_d4 = {xd4[0], L.Co, Ho, Wo};
            shapes[L.tops[0]] = rp.out_d4;
        } else if (L.op == EspOpType::Pool) {
            uint32_t Hi = xd4[2], Wi = xd4[3];
            uint32_t kh = L.global_pooling ? Hi : L.Ny;
            uint32_t kw = L.global_pooling ? Wi : L.Nx;
            uint32_t sh = L.global_pooling ? 1u : (L.sy ? L.sy : 1u);
            uint32_t sw = L.global_pooling ? 1u : (L.sx ? L.sx : 1u);
            uint32_t pt = L.pt, pb = L.pb, pl = L.pl, pr = L.pr;
            uint32_t Ho = 1u, Wo = 1u;
            if (L.global_pooling) {
                pt = pb = pl = pr = 0u;
            } else if (L.pad_mode == 1u) {
                Ho = (Hi + sh - 1u) / sh;
                Wo = (Wi + sw - 1u) / sw;
                uint32_t pht = ((Ho - 1u) * sh + kh > Hi) ? ((Ho - 1u) * sh + kh - Hi) : 0u;
                uint32_t pwt = ((Wo - 1u) * sw + kw > Wi) ? ((Wo - 1u) * sw + kw - Wi) : 0u;
                pt = pht >> 1; pb = pht - pt;
                pl = pwt >> 1; pr = pwt - pl;
            } else if (L.pad_mode == 0u && L.top_shape_style == 2u) {
                Ho = (Hi + pt + pb - kh + sh - 1u) / sh + 1u;
                Wo = (Wi + pl + pr - kw + sw - 1u) / sw + 1u;
                uint32_t nh = (Ho > 0u) ? ((Ho - 1u) * sh + kh) : kh;
                uint32_t nw = (Wo > 0u) ? ((Wo - 1u) * sw + kw) : kw;
                if (nh > Hi + pt + pb) pb += nh - (Hi + pt + pb);
                if (nw > Wi + pl + pr) pr += nw - (Wi + pl + pr);
            } else {
                Ho = (Hi + pt + pb >= kh) ? ((Hi + pt + pb - kh) / sh + 1u) : 1u;
                Wo = (Wi + pl + pr >= kw) ? ((Wi + pl + pr - kw) / sw + 1u) : 1u;
            }
            rp.pt = pt; rp.pb = pb; rp.pl = pl; rp.pr = pr;
            rp.out_d4 = {xd4[0], xd4[1], Ho, Wo};
            shapes[L.tops[0]] = rp.out_d4;
        } else if (L.op == EspOpType::Transpose) {
            rp.out_d4 = {xd4[L.perm[0]], xd4[L.perm[1]], xd4[L.perm[2]], xd4[L.perm[3]]};
            shapes[L.tops[0]] = rp.out_d4;
        }
    }

    /* Pass 2: Graph emission + VTCM/ext_scratch liveness allocator */
    std::vector<x1e_npu_graph_tensor_t> g_tensors;
    std::vector<x1e_npu_graph_op_t> g_ops;
    std::unordered_map<std::string, uint16_t> tid_map;

    uint32_t vtcm_arena_limit = 5632u * 1024u;
    if (const char *akb = getenv("X1E_VTCM_ARENA_KB")) {
        uint32_t v = (uint32_t)atoi(akb);
        if (v >= 512u && v <= 6912u) vtcm_arena_limit = v * 1024u;
    }
    uint32_t vtcm_cursor = 0u, ext_scratch_cursor = 0u;
    struct FreeBlock { uint32_t off; uint32_t size; };
    struct ActiveInterm { bool in_vtcm; uint32_t off; uint32_t size; int last_use; };
    std::vector<FreeBlock> vtcm_free, scratch_free;
    std::unordered_map<uint16_t, ActiveInterm> active_interms;

    auto free_pool_push = [](std::vector<FreeBlock> &pool, uint32_t off, uint32_t sz) {
        if (sz == 0u) return;
        pool.push_back({off, sz});
        std::sort(pool.begin(), pool.end(), [](const FreeBlock &a, const FreeBlock &b) { return a.off < b.off; });
        size_t wr = 0u;
        for (size_t i = 0u; i < pool.size(); ++i) {
            if (wr > 0u && pool[wr - 1].off + pool[wr - 1].size == pool[i].off) {
                pool[wr - 1].size += pool[i].size;
            } else {
                pool[wr++] = pool[i];
            }
        }
        pool.resize(wr);
    };
    auto free_pool_pop = [](std::vector<FreeBlock> &pool, uint32_t need, uint32_t &out_off) -> bool {
        int best = -1;
        for (size_t i = 0u; i < pool.size(); ++i) {
            if (pool[i].size >= need && (best < 0 || pool[i].size < pool[(size_t)best].size)) best = (int)i;
        }
        if (best < 0) return false;
        out_off = pool[(size_t)best].off;
        if (pool[(size_t)best].size > need) {
            pool[(size_t)best].off += need;
            pool[(size_t)best].size -= need;
        } else {
            pool.erase(pool.begin() + best);
        }
        return true;
    };

    auto alloc_interm = [&](const std::string &name, const std::array<uint32_t, 4> &d4, int force_lu = -1) -> uint16_t {
        uint32_t elms = d4[0] * d4[1] * d4[2] * d4[3];
        uint32_t bytes = elms * 2u;
        uint32_t aligned = (bytes + 127u) & ~127u;
        x1e_npu_graph_tensor_t t = {};
        t.dtype = X1E_NPU_DTYPE_FP16;
        t.byte_size = bytes;
        for (int k = 0; k < 4; ++k) t.dims[k] = d4[k];

        bool in_vtcm = false;
        uint32_t boff = 0u;
        const bool allow_reuse = (getenv("X1E_ANE_NO_REUSE") == nullptr);
        if (allow_reuse && free_pool_pop(vtcm_free, aligned, boff)) {
            in_vtcm = true;
        } else if (vtcm_cursor + aligned <= vtcm_arena_limit) {
            in_vtcm = true;
            boff = vtcm_cursor;
            vtcm_cursor += aligned;
        } else if (allow_reuse && free_pool_pop(scratch_free, aligned, boff)) {
            in_vtcm = false;
        } else {
            in_vtcm = false;
            boff = ext_scratch_cursor;
            ext_scratch_cursor += aligned;
            if (ext_scratch_cursor > out_proc.total_ext_scratch_bytes) {
                out_proc.total_ext_scratch_bytes = ext_scratch_cursor;
            }
        }
        t.loc = in_vtcm ? X1E_NPU_TLOC_VTCM_ARENA : X1E_NPU_TLOC_EXT_BUF;
        t.ext_idx = in_vtcm ? 0u : 2u;
        t.byte_offset = boff;
        uint16_t tid = (uint16_t)g_tensors.size();
        g_tensors.push_back(t);
        if (force_lu < 0 && !name.empty()) tid_map[name] = tid;
        int lu = (force_lu >= 0) ? force_lu : (last_use.count(name) ? last_use[name] : 0);
        active_interms[tid] = {in_vtcm, boff, aligned, lu};
        return tid;
    };

    auto reclaim_interms_at = [&](int step) {
        for (auto it = active_interms.begin(); it != active_interms.end();) {
            if (it->second.last_use <= step) {
                free_pool_push(it->second.in_vtcm ? vtcm_free : scratch_free, it->second.off, it->second.size);
                it = active_interms.erase(it);
            } else {
                ++it;
            }
        }
    };

    auto append_ext_wt = [&](uint32_t off, uint32_t bytes, const uint32_t d4[4]) -> uint16_t {
        x1e_npu_graph_tensor_t wt = {};
        wt.loc = X1E_NPU_TLOC_EXT_BUF;
        wt.dtype = X1E_NPU_DTYPE_FP16;
        wt.ext_idx = 1u;
        wt.byte_offset = off;
        wt.byte_size = bytes;
        for (int k = 0; k < 4; ++k) wt.dims[k] = d4[k];
        uint16_t id = (uint16_t)g_tensors.size();
        g_tensors.push_back(wt);
        return id;
    };

    /* Register network inputs on ext_idx = 3 + i */
    for (size_t i = 0u; i < dp.in_names.size(); ++i) {
        const auto &d4 = in_shapes[i];
        RuntimeTensorDesc rd;
        rd.name = dp.in_names[i];
        rd.dtype = "fp16";
        rd.shape = {d4[0], d4[1], d4[2], d4[3]};
        rd.elms = d4[0] * d4[1] * d4[2] * d4[3];
        rd.byte_off = 0u;
        rd.byte_size = rd.elms * 2u;
        out_proc.total_in_bytes += (rd.byte_size + 127u) & ~127u;
        out_proc.inputs.push_back(rd);

        x1e_npu_graph_tensor_t t = {};
        t.loc = X1E_NPU_TLOC_EXT_BUF;
        t.dtype = X1E_NPU_DTYPE_FP16;
        t.ext_idx = (uint32_t)(3u + i);
        t.byte_offset = 0u;
        t.byte_size = rd.byte_size;
        for (int k = 0; k < 4; ++k) t.dims[k] = d4[k];
        tid_map[rd.name] = (uint16_t)g_tensors.size();
        g_tensors.push_back(t);
    }

    for (size_t li = 0u; li < dp.layers.size(); ++li) {
        const auto &L = dp.layers[li];
        const auto &rp = resolved[li];
        if (!tid_map.count(L.bottoms[0])) {
            fail_reason = "missing input tensor for " + L.name;
            return false;
        }
        uint16_t x_tid = tid_map[L.bottoms[0]];
        std::array<uint32_t, 4> cur_in_d4 = rp.in_d4;

        if (L.op == EspOpType::Conv) {
            uint32_t ph = rp.pt, pw = rp.pl;
            if (rp.pt != rp.pb || rp.pl != rp.pr) {
                std::array<uint32_t, 4> pad_d4 = {
                    cur_in_d4[0], cur_in_d4[1], cur_in_d4[2] + rp.pt + rp.pb, cur_in_d4[3] + rp.pl + rp.pr
                };
                uint16_t pad_oid = alloc_interm("", pad_d4, (int)li);
                x1e_npu_graph_op_t pop = {};
                pop.opcode = X1E_NPU_GOP_PAD;
                pop.n_inputs = 1u;
                pop.in[0] = x_tid;
                pop.out = pad_oid;
                pop.p[0] = X1E_NPU_PAD_CONST;
                pop.p[1] = 0u;
                for (int k = 0; k < 4; ++k) pop.p[2 + k] = cur_in_d4[k];
                pop.p[6] = 0u; pop.p[7] = 0u; pop.p[8] = rp.pt; pop.p[9] = rp.pl;
                g_ops.push_back(pop);
                x_tid = pad_oid;
                cur_in_d4 = pad_d4;
                ph = 0u; pw = 0u;
            }
            uint16_t wid = append_ext_wt(L.wt_off, L.wt_bytes, L.wd4);
            uint16_t bid = 0u;
            if (L.has_bias) {
                uint32_t bd4[4] = {1u, 1u, 1u, L.Co};
                bid = append_ext_wt(L.bias_off, L.bias_bytes, bd4);
            }
            uint16_t oid = alloc_interm(L.tops[0], rp.out_d4);
            x1e_npu_graph_op_t op = {};
            const bool is_dw3 = (L.groups == L.Ci && L.Ci == L.Co && L.Ny == 3u && L.Nx == 3u &&
                                 L.sy == L.sx && ph == pw && !L.wt_kw_padded);
            if (is_dw3) {
                op.opcode = X1E_NPU_GOP_DWCONV3_F16;
                op.act = L.fused_act;
                op.n_inputs = L.has_bias ? 3u : 2u;
                op.in[0] = x_tid; op.in[1] = wid; if (L.has_bias) op.in[2] = bid;
                op.out = oid;
                op.p[0] = L.Co; op.p[1] = cur_in_d4[2]; op.p[2] = cur_in_d4[3];
                op.p[3] = L.sx; op.p[4] = pw;
                op.p[5] = rp.out_d4[2]; op.p[6] = rp.out_d4[3]; op.p[7] = cur_in_d4[0];
            } else {
                op.opcode = X1E_NPU_GOP_CONV2D_F16;
                op.act = L.fused_act;
                if (L.wt_kw_padded) op.flags |= (uint16_t)X1E_NPU_CONV_FLAG_KW_PADDED;
                op.n_inputs = L.has_bias ? 3u : 2u;
                op.in[0] = x_tid; op.in[1] = wid; if (L.has_bias) op.in[2] = bid;
                op.out = oid;
                op.p[0] = cur_in_d4[0]; op.p[1] = L.Ci; op.p[2] = cur_in_d4[2]; op.p[3] = cur_in_d4[3];
                op.p[4] = L.Co; op.p[5] = L.Ny; op.p[6] = L.Nx;
                op.p[7] = L.sy; op.p[8] = L.sx; op.p[9] = ph; op.p[10] = pw; op.p[11] = L.groups;
            }
            g_ops.push_back(op);
            reclaim_interms_at((int)li);
        } else if (L.op == EspOpType::Pool) {
            uint32_t ph = rp.pt, pw = rp.pl;
            uint32_t ptype = L.global_pooling ? X1E_NPU_POOL_GLOBAL_AVG
                                              : (L.avg_or_max ? X1E_NPU_POOL_MAX : X1E_NPU_POOL_AVG);
            uint32_t kh = L.global_pooling ? cur_in_d4[2] : L.Ny;
            uint32_t kw = L.global_pooling ? cur_in_d4[3] : L.Nx;
            uint32_t sh = L.global_pooling ? 1u : (L.sy ? L.sy : 1u);
            uint32_t sw = L.global_pooling ? 1u : (L.sx ? L.sx : 1u);
            if (!L.global_pooling && (rp.pt != rp.pb || rp.pl != rp.pr)) {
                std::array<uint32_t, 4> pad_d4 = {
                    cur_in_d4[0], cur_in_d4[1], cur_in_d4[2] + rp.pt + rp.pb, cur_in_d4[3] + rp.pl + rp.pr
                };
                uint16_t pad_oid = alloc_interm("", pad_d4, (int)li);
                float pad_val = (ptype == X1E_NPU_POOL_MAX) ? -65504.0f : 0.0f;
                uint32_t pad_bits = 0u;
                memcpy(&pad_bits, &pad_val, 4u);
                x1e_npu_graph_op_t pop = {};
                pop.opcode = X1E_NPU_GOP_PAD;
                pop.n_inputs = 1u;
                pop.in[0] = x_tid;
                pop.out = pad_oid;
                pop.p[0] = X1E_NPU_PAD_CONST;
                pop.p[1] = pad_bits;
                for (int k = 0; k < 4; ++k) pop.p[2 + k] = cur_in_d4[k];
                pop.p[6] = 0u; pop.p[7] = 0u; pop.p[8] = rp.pt; pop.p[9] = rp.pl;
                g_ops.push_back(pop);
                x_tid = pad_oid;
                cur_in_d4 = pad_d4;
                ph = 0u; pw = 0u;
            }
            uint16_t oid = alloc_interm(L.tops[0], rp.out_d4);
            x1e_npu_graph_op_t op = {};
            op.opcode = X1E_NPU_GOP_POOL;
            op.n_inputs = 1u;
            op.in[0] = x_tid;
            op.out = oid;
            op.p[0] = ptype; op.p[1] = cur_in_d4[0]; op.p[2] = cur_in_d4[1];
            op.p[3] = cur_in_d4[2]; op.p[4] = cur_in_d4[3];
            op.p[5] = kh; op.p[6] = kw; op.p[7] = sh; op.p[8] = sw;
            op.p[9] = ph; op.p[10] = pw;
            g_ops.push_back(op);
            reclaim_interms_at((int)li);
        } else if (L.op == EspOpType::Transpose) {
            uint16_t oid = alloc_interm(L.tops[0], rp.out_d4);
            x1e_npu_graph_op_t op = {};
            op.opcode = X1E_NPU_GOP_TRANSPOSE;
            op.n_inputs = 1u;
            op.in[0] = x_tid;
            op.out = oid;
            for (int k = 0; k < 4; ++k) op.p[k] = cur_in_d4[k];
            for (int k = 0; k < 4; ++k) op.p[4 + k] = L.perm[k];
            g_ops.push_back(op);
            reclaim_interms_at((int)li);
        }
    }

    /* Bind outputs to ext_idx = 3 + n_in + j (rewrite last producer zero-copy when safe) */
    const uint32_t n_in = (uint32_t)dp.in_names.size();
    for (size_t j = 0u; j < dp.out_names.size(); ++j) {
        const std::string &oname = dp.out_names[j];
        if (!tid_map.count(oname)) {
            fail_reason = "missing output blob " + oname;
            return false;
        }
        uint16_t src_tid = tid_map[oname];
        const auto &gt = g_tensors[src_tid];
        RuntimeTensorDesc rd;
        rd.name = oname;
        rd.dtype = "fp16";
        rd.shape = {gt.dims[0], gt.dims[1], gt.dims[2], gt.dims[3]};
        rd.elms = gt.dims[0] * gt.dims[1] * gt.dims[2] * gt.dims[3];
        rd.byte_off = 0u;
        rd.byte_size = rd.elms * 2u;
        out_proc.total_out_bytes += (rd.byte_size + 127u) & ~127u;
        out_proc.outputs.push_back(rd);

        uint32_t out_ext = (uint32_t)(3u + n_in + j);
        bool rewrote = false;
        bool can_rw = (gt.loc == X1E_NPU_TLOC_VTCM_ARENA) ||
                      (gt.loc == X1E_NPU_TLOC_EXT_BUF && gt.ext_idx == 2u);
        if (can_rw) {
            for (int oi = (int)g_ops.size() - 1; oi >= 0; --oi) {
                if (g_ops[oi].out == src_tid) {
                    bool used_later = false;
                    for (size_t oj = (size_t)oi + 1u; oj < g_ops.size(); ++oj) {
                        for (int k = 0; k < g_ops[oj].n_inputs; ++k) {
                            if (g_ops[oj].in[k] == src_tid) used_later = true;
                        }
                    }
                    if (!used_later) {
                        g_tensors[src_tid].loc = X1E_NPU_TLOC_EXT_BUF;
                        g_tensors[src_tid].ext_idx = out_ext;
                        g_tensors[src_tid].byte_offset = 0u;
                        rewrote = true;
                    }
                    break;
                }
            }
        }
        if (!rewrote) {
            x1e_npu_graph_tensor_t ot = gt;
            ot.loc = X1E_NPU_TLOC_EXT_BUF;
            ot.ext_idx = out_ext;
            ot.byte_offset = 0u;
            ot.byte_size = rd.byte_size;
            uint16_t new_out = (uint16_t)g_tensors.size();
            g_tensors.push_back(ot);
            x1e_npu_graph_op_t cpy = {};
            cpy.opcode = X1E_NPU_GOP_RESHAPE_CPY;
            cpy.n_inputs = 1u;
            cpy.in[0] = src_tid;
            cpy.out = new_out;
            g_ops.push_back(cpy);
        }
    }

    if (g_tensors.size() > 1024u || g_ops.size() > 1024u) {
        fail_reason = "espresso graph exceeds 1024 tensor/op limit";
        return false;
    }

    x1e_npu_graph_hdr_t hdr = {};
    hdr.magic = X1E_NPU_GRAPH_MAGIC;
    hdr.version = 1u;
    hdr.n_tensors = (uint16_t)g_tensors.size();
    hdr.n_ops = (uint16_t)g_ops.size();
    hdr.arena_bytes = (vtcm_cursor > 0u) ? ((vtcm_cursor + 4095u) & ~4095u) : 4096u;
    size_t plen = sizeof(hdr) + g_tensors.size() * sizeof(x1e_npu_graph_tensor_t) +
                  g_ops.size() * sizeof(x1e_npu_graph_op_t);
    out_proc.exec_plan.resize(plen);
    memcpy(out_proc.exec_plan.data(), &hdr, sizeof(hdr));
    memcpy(out_proc.exec_plan.data() + sizeof(hdr), g_tensors.data(),
           g_tensors.size() * sizeof(x1e_npu_graph_tensor_t));
    memcpy(out_proc.exec_plan.data() + sizeof(hdr) + g_tensors.size() * sizeof(x1e_npu_graph_tensor_t),
           g_ops.data(), g_ops.size() * sizeof(x1e_npu_graph_op_t));
    return true;
}

} // namespace esp_detail

static inline int ensure_espresso_proc_for_width(const std::shared_ptr<EspressoDynamicPlan> &dp,
                                                 CompiledModelPlan &plan,
                                                 uint32_t want_w,
                                                 std::string &fail_reason) {
    if (!dp || dp->in_names.empty()) {
        fail_reason = "missing EspressoDynamicPlan";
        return -1;
    }
    std::lock_guard<std::mutex> lk(dp->mu);
    auto it = dp->width_to_proc_idx.find(want_w);
    if (it != dp->width_to_proc_idx.end()) {
        return static_cast<int>(it->second);
    }
    if (plan.procs.size() >= EspressoDynamicPlan::kMaxWidthProcs) {
        fail_reason = "espresso dynamic width cache limit reached";
        return -1;
    }
    auto shapes = dp->default_in_shapes;
    shapes[0][3] = want_w;
    SubProc sp;
    if (!esp_detail::compile_subproc_for_shapes(*dp, shapes, sp, fail_reason)) {
        return -1;
    }
    sp.name = "w" + std::to_string(want_w);
    uint32_t new_idx = static_cast<uint32_t>(plan.procs.size());
    plan.procs.push_back(std::move(sp));
    dp->width_to_proc_idx[want_w] = new_idx;
    if (ane_log_enabled()) {
        fprintf(stderr, "[x1e-ane] compiled espresso dynamic width W=%u -> proc=%u ops=%zu\n",
                want_w, new_idx, (plan.procs[new_idx].exec_plan.size() - sizeof(x1e_npu_graph_hdr_t)) / sizeof(x1e_npu_graph_op_t));
    }
    return static_cast<int>(new_idx);
}

static inline uint32_t detect_espresso_width_from_sid(uint32_t in_sid,
                                                      uint32_t out_sid,
                                                      const std::shared_ptr<EspressoDynamicPlan> &dp,
                                                      uint32_t out_w0 = 192u,
                                                      bool *out_ambiguous = nullptr) {
    if (out_ambiguous) *out_ambiguous = false;
    if (!dp || dp->default_in_shapes.empty()) return 0u;
    const auto &def_in_d4 = dp->default_in_shapes[0];
    uint32_t def_w = def_in_d4[3];
    uint32_t hcn = def_in_d4[0] * def_in_d4[1] * def_in_d4[2];
    if (!in_sid || hcn == 0u || def_w == 0u) return def_w;

    IOSurfaceRef in_srf = IOSurfaceLookup(in_sid);
    size_t in_raw_sz = 0u;
    size_t out_cap = 0u;
    if (!in_srf) {
        (void)dsp_query_iosurface_size(in_sid, in_raw_sz);
    }
    if (out_sid) {
        IOSurfaceRef out_srf = IOSurfaceLookup(out_sid);
        if (out_srf) {
            out_cap = IOSurfaceGetAllocSize(out_srf);
            CFRelease(out_srf);
        } else {
            (void)dsp_query_iosurface_size(out_sid, out_cap);
        }
    }
    uint32_t w = resolve_espresso_width_for_surfaces(
        in_srf, in_raw_sz, out_cap, def_w, hcn, out_w0, def_in_d4[0], dp->known_widths, out_ambiguous);
    if (in_srf) CFRelease(in_srf);
    return w;
}

static inline bool compile_espresso_npu_from_plan(const std::shared_ptr<EspressoCpuPlan> &ep,
                                                  std::shared_ptr<CompiledModelPlan> &out_plan,
                                                  std::shared_ptr<EspressoDynamicPlan> &out_dyn,
                                                  std::string &fail_reason) {
    out_plan.reset();
    out_dyn.reset();
    if (!ep || ep->net_path.empty()) {
        fail_reason = "invalid espresso plan";
        return false;
    }
    NSString *netPath = [NSString stringWithUTF8String:ep->net_path.c_str()];
    NSData *netData = decode_espresso_file_data(netPath);
    if (!netData) {
        fail_reason = "cannot read espresso net json";
        return false;
    }
    NSDictionary *netDict = [NSJSONSerialization JSONObjectWithData:netData options:0 error:nil];
    NSArray *layersArr = [netDict isKindOfClass:[NSDictionary class]] ? netDict[@"layers"] : nil;
    if (![layersArr isKindOfClass:[NSArray class]] || layersArr.count == 0) {
        fail_reason = "empty espresso layers";
        return false;
    }

    NSString *storageName = netDict[@"storage"];
    if (![storageName isKindOfClass:[NSString class]] || storageName.length == 0) {
        storageName = @"model.espresso.weights";
    }
    NSString *wtPath = [[netPath stringByDeletingLastPathComponent] stringByAppendingPathComponent:storageName];
    esp_detail::EspWeightsArchive wtArch;
    if (!wtArch.load(wtPath, fail_reason)) {
        return false;
    }

    auto plan = std::make_shared<CompiledModelPlan>();
    plan->checked = true;
    plan->base_path = [[netPath stringByDeletingLastPathComponent] UTF8String];
    auto dp = std::make_shared<EspressoDynamicPlan>();
    dp->net_path = ep->net_path;
    {
        uint64_t ch = 14695981039346656037ULL;
        auto mix_bytes = [&](const void *ptr, size_t n) {
            const uint8_t *b = static_cast<const uint8_t *>(ptr);
            for (size_t i = 0u; i < n; ++i) { ch ^= b[i]; ch *= 1099511628211ULL; }
        };
        mix_bytes(netData.bytes, std::min<size_t>((size_t)netData.length, 262144u));
        uint64_t wlen = wtArch.len;
        mix_bytes(&wlen, sizeof(wlen));
        if (wtArch.base && wtArch.len > 0u) {
            mix_bytes(wtArch.base, std::min<size_t>(wtArch.len, 65536u));
            if (wtArch.len > 65536u) {
                mix_bytes(wtArch.base + wtArch.len - 65536u, 65536u);
            }
        }
        dp->content_hash = ch;
    }

    /* Load default input shapes from .espresso.shape + ep->inputs */
    std::unordered_map<std::string, std::array<uint32_t, 4>> shapeMap;
    if (ep->net_path.size() > 13 &&
        ep->net_path.compare(ep->net_path.size() - 13, 13, ".espresso.net") == 0) {
        std::string shpStr = ep->net_path.substr(0, ep->net_path.size() - 13) + ".espresso.shape";
        NSData *shpData = decode_espresso_file_data([NSString stringWithUTF8String:shpStr.c_str()]);
        if (shpData) {
            NSDictionary *shpDict = [NSJSONSerialization JSONObjectWithData:shpData options:0 error:nil];
            NSDictionary *ls = [shpDict isKindOfClass:[NSDictionary class]] ? shpDict[@"layer_shapes"] : nil;
            if ([ls isKindOfClass:[NSDictionary class]]) {
                for (NSString *k in ls) {
                    if ([ls[k] isKindOfClass:[NSDictionary class]]) {
                        shapeMap[[k UTF8String]] = esp_detail::shape_dict_to_nchw(ls[k]);
                    }
                }
            }
        }
    }

    for (const auto &bs : ep->inputs) {
        dp->in_names.push_back(bs.name);
        auto it = shapeMap.find(bs.name);
        if (it != shapeMap.end()) {
            dp->default_in_shapes.push_back(it->second);
        } else {
            dp->default_in_shapes.push_back({
                static_cast<uint32_t>(std::max<size_t>(1u, bs.n)),
                static_cast<uint32_t>(std::max<size_t>(1u, bs.c)),
                static_cast<uint32_t>(std::max<size_t>(1u, bs.h)),
                static_cast<uint32_t>(std::max<size_t>(1u, bs.w))
            });
        }
    }
    for (const auto &bs : ep->outputs) {
        dp->out_names.push_back(bs.name);
    }

    NSDictionary *confs = [netDict[@"configurations"] isKindOfClass:[NSDictionary class]] ? netDict[@"configurations"] : nil;
    dp->has_dynamic_width = (confs && confs.count > 1 && dp->in_names.size() == 1u);
    if (dp->has_dynamic_width) {
        NSString *inKey = [NSString stringWithUTF8String:dp->in_names[0].c_str()];
        for (NSString *ck in confs) {
            NSDictionary *cd = confs[ck];
            NSDictionary *is = [cd isKindOfClass:[NSDictionary class]] ? cd[@"input_shapes"] : nil;
            NSDictionary *sd = [is isKindOfClass:[NSDictionary class]] ? is[inKey] : nil;
            if ([sd isKindOfClass:[NSDictionary class]]) {
                uint32_t w = esp_detail::json_u32(sd, @"w", 0u);
                if (w > 0u) dp->known_widths.push_back(w);
            }
        }
        std::sort(dp->known_widths.begin(), dp->known_widths.end());
        dp->known_widths.erase(std::unique(dp->known_widths.begin(), dp->known_widths.end()), dp->known_widths.end());
    }

    WtDedupState wt_dedup{plan->host_wt_init, plan->prepacks};
    for (NSDictionary *ld in layersArr) {
        if (![ld isKindOfClass:[NSDictionary class]]) continue;
        NSString *tStr = ld[@"type"];
        if (![tStr isKindOfClass:[NSString class]]) {
            fail_reason = "missing espresso layer type";
            return false;
        }
        EspLayerDesc desc;
        std::string tp = [tStr UTF8String];
        desc.name = [ld[@"name"] isKindOfClass:[NSString class]] ? [ld[@"name"] UTF8String] : tp;
        desc.bottoms = esp_detail::split_comma_names(ld[@"bottom"]);
        desc.tops = esp_detail::split_comma_names(ld[@"top"]);
        if (desc.bottoms.empty() || desc.tops.empty()) {
            fail_reason = "missing bottom/top in layer " + desc.name;
            return false;
        }

        if (tp == "convolution") {
            desc.op = EspOpType::Conv;
            desc.Ci = esp_detail::json_u32(ld, @"K", 0u);
            desc.Co = esp_detail::json_u32(ld, @"C", 0u);
            desc.Nx = esp_detail::json_u32(ld, @"Nx", 1u);
            desc.Ny = esp_detail::json_u32(ld, @"Ny", 1u);
            desc.sx = esp_detail::json_u32(ld, @"stride_x", 1u);
            desc.sy = esp_detail::json_u32(ld, @"stride_y", 1u);
            desc.pl = esp_detail::json_u32(ld, @"pad_l", 0u);
            desc.pr = esp_detail::json_u32(ld, @"pad_r", 0u);
            desc.pt = esp_detail::json_u32(ld, @"pad_t", 0u);
            desc.pb = esp_detail::json_u32(ld, @"pad_b", 0u);
            desc.pad_mode = esp_detail::json_u32(ld, @"pad_mode", 0u);
            desc.groups = std::max<uint32_t>(1u, esp_detail::json_u32(ld, @"n_groups", 1u));
            desc.fused_act = esp_detail::json_u32(ld, @"fused_relu", 0u) ? X1E_NPU_ACT_RELU : X1E_NPU_ACT_NONE;
            if (esp_detail::json_u32(ld, @"fused_tanh", 0u) != 0u) {
                fail_reason = "conv fused_tanh unsupported in " + desc.name;
                return false;
            }
            if (!esp_detail::extract_conv_weights_and_bias(ld, wtArch, wt_dedup, desc, fail_reason)) {
                return false;
            }
        } else if (tp == "pool") {
            desc.op = EspOpType::Pool;
            desc.avg_or_max = esp_detail::json_u32(ld, @"avg_or_max", 1u);
            desc.Nx = esp_detail::json_u32(ld, @"size_x", 1u);
            desc.Ny = esp_detail::json_u32(ld, @"size_y", 1u);
            desc.sx = esp_detail::json_u32(ld, @"stride_x", 1u);
            desc.sy = esp_detail::json_u32(ld, @"stride_y", 1u);
            desc.pl = esp_detail::json_u32(ld, @"pad_l", 0u);
            desc.pr = esp_detail::json_u32(ld, @"pad_r", 0u);
            desc.pt = esp_detail::json_u32(ld, @"pad_t", 0u);
            desc.pb = esp_detail::json_u32(ld, @"pad_b", 0u);
            desc.pad_mode = esp_detail::json_u32(ld, @"pad_mode", 0u);
            desc.top_shape_style = esp_detail::json_u32(ld, @"top_shape_style", 0u);
            desc.global_pooling = esp_detail::json_u32(ld, @"global_pooling", 0u);
        } else if (tp == "transpose") {
            desc.op = EspOpType::Transpose;
            int32_t an = esp_detail::json_i32(ld, @"axis_n", 3);
            int32_t ak = esp_detail::json_i32(ld, @"axis_k", 2);
            int32_t ah = esp_detail::json_i32(ld, @"axis_h", 1);
            int32_t aw = esp_detail::json_i32(ld, @"axis_w", 0);
            if (an < 0 || an > 3 || ak < 0 || ak > 3 || ah < 0 || ah > 3 || aw < 0 || aw > 3) {
                fail_reason = "invalid transpose axis in " + desc.name;
                return false;
            }
            desc.perm[0] = static_cast<uint32_t>(3 - an);
            desc.perm[1] = static_cast<uint32_t>(3 - ak);
            desc.perm[2] = static_cast<uint32_t>(3 - ah);
            desc.perm[3] = static_cast<uint32_t>(3 - aw);
        } else {
            fail_reason = "unsupported espresso layer type: " + tp;
            return false;
        }
        dp->layers.push_back(std::move(desc));
    }

    plan->total_wt_bytes = std::max<uint32_t>(4096u, static_cast<uint32_t>(plan->host_wt_init.size()));

    SubProc initial_sp;
    if (!esp_detail::compile_subproc_for_shapes(*dp, dp->default_in_shapes, initial_sp, fail_reason)) {
        return false;
    }

    if (dp->has_dynamic_width) {
        uint32_t def_w = dp->default_in_shapes[0][3];
        initial_sp.name = "w" + std::to_string(def_w);
        plan->procs.push_back(std::move(initial_sp));
        dp->width_to_proc_idx[def_w] = 0u;
    } else {
        plan->inputs = std::move(initial_sp.inputs);
        plan->outputs = std::move(initial_sp.outputs);
        plan->total_in_bytes = initial_sp.total_in_bytes;
        plan->total_out_bytes = initial_sp.total_out_bytes;
        plan->total_ext_scratch_bytes = initial_sp.total_ext_scratch_bytes;
        plan->exec_plan = std::move(initial_sp.exec_plan);
    }

    plan->supported = true;
    out_plan = std::move(plan);
    out_dyn = std::move(dp);
    return true;
}

} // namespace x1e_ane
