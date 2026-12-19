/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * ggml-x1e-npu.cpp: Clean-room GGML backend for Snapdragon X Elite (X1E80100)
 * Hexagon v73 NPU via libcdsprpc.dylib (X1ECdspNpu).
 */

#include "ggml.h"
#include "ggml-impl.h"
#include "ggml-backend-impl.h"
#include "ggml-x1e-npu.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <list>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace {

#define X1E_NPU_SKEL_METHOD_GEMM_FP16   1u
#define X1E_NPU_SKEL_METHOD_GEMM_Q4_0   2u
#define X1E_NPU_SKEL_METHOD_PACK_Q4_F16 7u

#define X1E_SCALARS_MAKE(method, in_bufs, out_bufs) \
    ((((uint32_t)(method) & 0x1Fu) << 24) | (((uint32_t)(in_bufs) & 0xFFu) << 16) | (((uint32_t)(out_bufs) & 0xFFu) << 8))

struct x1e_npu_session;
typedef struct x1e_npu_session x1e_npu_session_t;

typedef struct {
    uint32_t buf_id;
    uint32_t cpu_token;
    uint64_t size;
    uint64_t aligned_size;
    uint64_t dsp_iova;
    void    *cpu_ptr;
    int      owned;
} x1e_npu_buf_t;

typedef struct {
    void    *ptr;
    uint64_t len;
    uint32_t buf_id;
    uint32_t offset;
} x1e_npu_arg_t;

struct X1eApi {
    void *dl = nullptr;
    int (*open)(x1e_npu_session_t **, int) = nullptr;
    void (*close)(x1e_npu_session_t *) = nullptr;
    int (*alloc)(x1e_npu_session_t *, size_t, int, x1e_npu_buf_t *) = nullptr;
    int (*import_buf)(x1e_npu_session_t *, void *, size_t, x1e_npu_buf_t *) = nullptr;
    void (*free_buf)(x1e_npu_session_t *, x1e_npu_buf_t *) = nullptr;
    int (*module_open)(x1e_npu_session_t *, const char *, uint32_t *, char *, size_t) = nullptr;
    int (*module_close)(x1e_npu_session_t *, uint32_t) = nullptr;
    int (*invoke)(x1e_npu_session_t *, uint32_t, uint32_t, const x1e_npu_arg_t *, uint32_t) = nullptr;
    int (*perf_vote)(x1e_npu_session_t *, int, uint32_t) = nullptr;
};

struct CachedBuf {
    x1e_npu_buf_t buf{};
    uint32_t      offset = 0;
    size_t        bytes = 0;
    std::list<const void *>::iterator lru_it;
};

struct F16Slab {
    x1e_npu_buf_t buf{};
    size_t        used = 0;
};

struct F16Entry {
    uint32_t buf_id = 0;
    uint32_t offset = 0;
    size_t   bytes = 0;
};

struct X1eRuntime {
    std::mutex mu;
    bool       probed = false;
    bool       available = false;
    int        enabled_env = 1;
    int        f16_cache_enabled = 1;
    int64_t    min_m = 1;
    X1eApi     api{};
    x1e_npu_session_t *sess = nullptr;
    uint32_t   skel = 0;

    x1e_npu_buf_t scratch_a{};
    x1e_npu_buf_t scratch_c{};
    std::vector<float> tmp_f32;

    size_t     cached_bytes = 0;
    size_t     max_cache_bytes = 512ULL << 20;
    size_t     max_q4_entries = 192;
    std::list<const void *> lru;
    std::unordered_map<const void *, CachedBuf> weights;

    size_t     cached_f16_bytes = 0;
    size_t     max_f16_slabs = 24;
    size_t     f16_slab_size = 16ULL << 20;
    std::vector<F16Slab> f16_slabs;
    std::unordered_map<const void *, F16Entry> weights_f16;

    static X1eRuntime & instance() {
        static X1eRuntime inst;
        return inst;
    }

    bool ensure_ready() {
        std::lock_guard<std::mutex> lk(mu);
        if (probed) return available && (enabled_env != 0);
        probed = true;

        if (const char *ev = std::getenv("GGML_X1E_NPU")) {
            enabled_env = std::atoi(ev);
        }
        if (const char *fc = std::getenv("GGML_X1E_NPU_F16_CACHE")) {
            f16_cache_enabled = std::atoi(fc);
        }
        if (const char *mm = std::getenv("GGML_X1E_NPU_MIN_M")) {
            min_m = std::max<int64_t>(1, std::atoll(mm));
        }
        if (enabled_env == 0) {
            return false;
        }

        const char *lib_path = std::getenv("X1E_CDSPRPC_PATH");
        if (!lib_path || !*lib_path) lib_path = "/usr/local/lib/libcdsprpc.dylib";

        api.dl = dlopen(lib_path, RTLD_LAZY);
        if (!api.dl) {
            return false;
        }
        api.open         = (decltype(api.open))dlsym(api.dl, "x1e_npu_open");
        api.close        = (decltype(api.close))dlsym(api.dl, "x1e_npu_close");
        api.alloc        = (decltype(api.alloc))dlsym(api.dl, "x1e_npu_alloc");
        api.import_buf   = (decltype(api.import_buf))dlsym(api.dl, "x1e_npu_import");
        api.free_buf     = (decltype(api.free_buf))dlsym(api.dl, "x1e_npu_free");
        api.module_open  = (decltype(api.module_open))dlsym(api.dl, "x1e_npu_module_open");
        api.module_close = (decltype(api.module_close))dlsym(api.dl, "x1e_npu_module_close");
        api.invoke       = (decltype(api.invoke))dlsym(api.dl, "x1e_npu_invoke");
        api.perf_vote    = (decltype(api.perf_vote))dlsym(api.dl, "x1e_npu_perf_vote");

        if (!api.open || !api.alloc || !api.free_buf || !api.module_open || !api.invoke) {
            return false;
        }

        if (api.open(&sess, 1) != 0 || !sess) {
            return false;
        }
        if (api.perf_vote) {
            api.perf_vote(sess, 1, 8);
        }
        char errbuf[128] = {0};
        if (api.module_open(sess, "file:///libx1e_npu_skel.so?x1e_npu_skel_handle_invoke",
                            &skel, errbuf, sizeof(errbuf)) != 0 || !skel) {
            if (api.perf_vote) api.perf_vote(sess, 0, 0);
            api.close(sess);
            sess = nullptr;
            return false;
        }

        available = true;
        GGML_LOG_INFO("ggml-x1e-npu: Hexagon v73 CDSP active (skel=0x%x, min_m=%lld, f16_cache=%d)\n",
                      skel, (long long)min_m, f16_cache_enabled);
        return true;
    }

    bool ensure_scratch(x1e_npu_buf_t & buf, size_t need) {
        if (buf.buf_id && buf.size >= need) return true;
        x1e_npu_buf_t fresh{};
        size_t alloc_sz = std::max<size_t>(need, 8ULL << 20);
        if (api.alloc(sess, alloc_sz, 0, &fresh) != 0) {
            return false;
        }
        if (buf.buf_id) api.free_buf(sess, &buf);
        buf = fresh;
        return true;
    }

    bool alloc_f16_slab_region(size_t bytes, uint32_t & out_buf_id, uint32_t & out_off) {
        if (bytes > f16_slab_size) return false;
        const size_t aligned = (bytes + 4095ULL) & ~4095ULL;
        for (auto & s : f16_slabs) {
            if (s.used + aligned <= s.buf.size) {
                out_buf_id = s.buf.buf_id;
                out_off = (uint32_t)s.used;
                s.used += aligned;
                return true;
            }
        }
        if (f16_slabs.size() >= max_f16_slabs) {
            return false;
        }
        F16Slab slab{};
        if (api.alloc(sess, f16_slab_size, 0, &slab.buf) != 0) {
            return false;
        }
        out_buf_id = slab.buf.buf_id;
        out_off = 0u;
        slab.used = aligned;
        f16_slabs.push_back(slab);
        return true;
    }

    bool get_weight_f16_from_q4(const void *ptr, const x1e_npu_buf_t & q4_buf, uint32_t q4_off,
                                size_t q4_bytes, uint32_t N, uint32_t K,
                                uint32_t & out_buf_id, uint32_t & out_off) {
        const size_t f16_bytes = (size_t)N * (size_t)K * sizeof(ggml_fp16_t);
        if (f16_bytes > f16_slab_size) return false;

        auto it = weights_f16.find(ptr);
        if (it != weights_f16.end()) {
            if (it->second.bytes == f16_bytes) {
                out_buf_id = it->second.buf_id;
                out_off = it->second.offset;
                return true;
            }
            return false;
        }

        uint32_t bid = 0u, off = 0u;
        if (!alloc_f16_slab_region(f16_bytes, bid, off)) {
            return false;
        }

        uint32_t prm[4] = { N, K, 0u, 0u };
        x1e_npu_arg_t args[3] = {
            { prm, sizeof(prm), 0u, 0u },
            { nullptr, q4_bytes, q4_buf.buf_id, q4_off },
            { nullptr, f16_bytes, bid, off },
        };
        const uint32_t sc = X1E_SCALARS_MAKE(X1E_NPU_SKEL_METHOD_PACK_Q4_F16, 2u, 1u);
        if (api.invoke(sess, skel, sc, args, 10000u) != 0) {
            GGML_LOG_ERROR("ggml-x1e-npu: PACK_Q4_F16 failed for N=%u K=%u\n", N, K);
            return false;
        }

        weights_f16.emplace(ptr, F16Entry{ bid, off, f16_bytes });
        cached_f16_bytes += f16_bytes;
        out_buf_id = bid;
        out_off = off;
        return true;
    }

    bool get_weight_buf(const void *ptr, size_t bytes, x1e_npu_buf_t & out_buf, uint32_t & out_off) {
        auto it = weights.find(ptr);
        if (it != weights.end() && it->second.bytes == bytes) {
            lru.splice(lru.begin(), lru, it->second.lru_it);
            out_buf = it->second.buf;
            out_off = it->second.offset;
            return true;
        }
        if (it != weights.end()) {
            cached_bytes -= it->second.bytes;
            lru.erase(it->second.lru_it);
            api.free_buf(sess, &it->second.buf);
            weights.erase(it);
        }

        while ((cached_bytes + bytes > max_cache_bytes || weights.size() >= max_q4_entries) && !lru.empty()) {
            const void *old_key = lru.back();
            lru.pop_back();
            auto oit = weights.find(old_key);
            if (oit != weights.end()) {
                cached_bytes -= oit->second.bytes;
                api.free_buf(sess, &oit->second.buf);
                weights.erase(oit);
            }
        }

        CachedBuf cb{};
        cb.bytes = bytes;
        bool ok = false;
        if (api.import_buf) {
            uintptr_t va = (uintptr_t)ptr;
            uintptr_t page = va & ~4095ULL;
            uint32_t off = (uint32_t)(va - page);
            size_t map_sz = (off + bytes + 4095ULL) & ~4095ULL;
            if (api.import_buf(sess, (void *)page, map_sz, &cb.buf) == 0) {
                cb.offset = off;
                ok = true;
            }
        }
        if (!ok) {
            if (api.alloc(sess, bytes, 0, &cb.buf) == 0) {
                std::memcpy(cb.buf.cpu_ptr, ptr, bytes);
                cb.offset = 0;
                ok = true;
            }
        }
        if (!ok) return false;

        lru.push_front(ptr);
        cb.lru_it = lru.begin();
        weights.emplace(ptr, cb);
        cached_bytes += bytes;
        out_buf = cb.buf;
        out_off = cb.offset;
        return true;
    }

    ~X1eRuntime() {
        std::lock_guard<std::mutex> lk(mu);
        if (!sess) return;
        for (auto & kv : weights) {
            api.free_buf(sess, &kv.second.buf);
        }
        weights.clear();
        lru.clear();
        for (auto & s : f16_slabs) {
            if (s.buf.buf_id) api.free_buf(sess, &s.buf);
        }
        f16_slabs.clear();
        weights_f16.clear();
        if (scratch_a.buf_id) api.free_buf(sess, &scratch_a);
        if (scratch_c.buf_id) api.free_buf(sess, &scratch_c);
        if (skel && api.module_close) api.module_close(sess, skel);
        if (api.perf_vote) api.perf_vote(sess, 0, 0);
        api.close(sess);
        sess = nullptr;
    }
};

static bool ggml_x1e_npu_mul_mat(struct ggml_tensor * dst) {
    X1eRuntime & rt = X1eRuntime::instance();
    if (!rt.ensure_ready()) return false;

    const struct ggml_tensor * src0 = dst->src[0];
    const struct ggml_tensor * src1 = dst->src[1];

    const int64_t K = src0->ne[0];
    const int64_t N = src0->ne[1];
    const int64_t M = src1->ne[1];
    const size_t  w_bytes = (size_t)N * (size_t)src0->nb[1];
    const size_t  c_bytes = (size_t)M * (size_t)N * sizeof(float);

    std::lock_guard<std::mutex> lk(rt.mu);

    x1e_npu_buf_t w_buf{};
    uint32_t w_off = 0;
    if (!rt.get_weight_buf(src0->data, w_bytes, w_buf, w_off)) {
        return false;
    }

    if (src0->type == GGML_TYPE_Q4_0) {
        if (M >= 16 && (K & 63) == 0 && rt.f16_cache_enabled) {
            uint32_t f16_bid = 0u, f16_off = 0u;
            if (rt.get_weight_f16_from_q4(src0->data, w_buf, w_off, w_bytes,
                                          (uint32_t)N, (uint32_t)K, f16_bid, f16_off)) {
                const size_t af16_bytes = (size_t)M * (size_t)K * sizeof(ggml_fp16_t);
                const size_t cf16_bytes = (size_t)M * (size_t)N * sizeof(ggml_fp16_t);
                if (rt.ensure_scratch(rt.scratch_a, af16_bytes) &&
                    rt.ensure_scratch(rt.scratch_c, cf16_bytes)) {
                    if (src1->type == GGML_TYPE_F16) {
                        std::memcpy(rt.scratch_a.cpu_ptr, src1->data, af16_bytes);
                    } else if (src1->type == GGML_TYPE_F32) {
                        ggml_fp32_to_fp16_row((const float *)src1->data,
                                               (ggml_fp16_t *)rt.scratch_a.cpu_ptr, M * K);
                    } else {
                        const auto * tr = ggml_get_type_traits(src1->type);
                        if (!tr || !tr->to_float) return false;
                        rt.tmp_f32.resize((size_t)M * (size_t)K);
                        for (int64_t m = 0; m < M; ++m) {
                            tr->to_float((const char *)src1->data + m * src1->nb[1],
                                         rt.tmp_f32.data() + m * K, K);
                        }
                        ggml_fp32_to_fp16_row(rt.tmp_f32.data(),
                                               (ggml_fp16_t *)rt.scratch_a.cpu_ptr, M * K);
                    }
                    uint32_t prm[4] = { (uint32_t)M, (uint32_t)N, (uint32_t)K, 1u };
                    x1e_npu_arg_t args[4] = {
                        { prm, sizeof(prm), 0u, 0u },
                        { nullptr, af16_bytes, rt.scratch_a.buf_id, 0u },
                        { nullptr, (size_t)N * (size_t)K * sizeof(ggml_fp16_t), f16_bid, f16_off },
                        { nullptr, cf16_bytes, rt.scratch_c.buf_id, 0u },
                    };
                    const uint32_t sc = X1E_SCALARS_MAKE(X1E_NPU_SKEL_METHOD_GEMM_FP16, 3u, 1u);
                    if (rt.api.invoke(rt.sess, rt.skel, sc, args, 10000u) == 0) {
                        ggml_fp16_to_fp32_row((const ggml_fp16_t *)rt.scratch_c.cpu_ptr,
                                               (float *)dst->data, M * N);
                        return true;
                    }
                    GGML_LOG_ERROR("ggml-x1e-npu: GEMM_FP16(f=1) failed M=%lld N=%lld K=%lld\n",
                                   (long long)M, (long long)N, (long long)K);
                }
            }
        }

        const size_t a_bytes = (size_t)M * (size_t)K * sizeof(float);
        if (!rt.ensure_scratch(rt.scratch_a, a_bytes) ||
            !rt.ensure_scratch(rt.scratch_c, c_bytes)) {
            GGML_LOG_ERROR("ggml-x1e-npu: ensure_scratch failed M=%lld N=%lld K=%lld a=%zu c=%zu\n",
                           (long long)M, (long long)N, (long long)K, a_bytes, c_bytes);
            return false;
        }
        if (src1->type == GGML_TYPE_F32) {
            std::memcpy(rt.scratch_a.cpu_ptr, src1->data, a_bytes);
        } else {
            const auto * tr = ggml_get_type_traits(src1->type);
            if (!tr || !tr->to_float) return false;
            float * ap = (float *)rt.scratch_a.cpu_ptr;
            for (int64_t m = 0; m < M; ++m) {
                tr->to_float((const char *)src1->data + m * src1->nb[1], ap + m * K, K);
            }
        }

        uint32_t prm[4] = { (uint32_t)M, (uint32_t)N, (uint32_t)K, 0u };
        x1e_npu_arg_t args[4] = {
            { prm, sizeof(prm), 0u, 0u },
            { nullptr, a_bytes, rt.scratch_a.buf_id, 0u },
            { nullptr, w_bytes, w_buf.buf_id, w_off },
            { nullptr, c_bytes, rt.scratch_c.buf_id, 0u },
        };
        const uint32_t sc = X1E_SCALARS_MAKE(X1E_NPU_SKEL_METHOD_GEMM_Q4_0, 3u, 1u);
        if (rt.api.invoke(rt.sess, rt.skel, sc, args, 10000u) != 0) {
            GGML_LOG_ERROR("ggml-x1e-npu: GEMM_Q4_0 invoke failed M=%lld N=%lld K=%lld\n",
                           (long long)M, (long long)N, (long long)K);
            return false;
        }
        std::memcpy(dst->data, rt.scratch_c.cpu_ptr, c_bytes);
        return true;
    }

    if (src0->type == GGML_TYPE_F16) {
        const size_t a_bytes = (size_t)M * (size_t)K * sizeof(ggml_fp16_t);
        const size_t cf16_bytes = (size_t)M * (size_t)N * sizeof(ggml_fp16_t);
        if (!rt.ensure_scratch(rt.scratch_a, a_bytes) ||
            !rt.ensure_scratch(rt.scratch_c, cf16_bytes)) {
            return false;
        }
        if (src1->type == GGML_TYPE_F16) {
            std::memcpy(rt.scratch_a.cpu_ptr, src1->data, a_bytes);
        } else if (src1->type == GGML_TYPE_F32) {
            ggml_fp32_to_fp16_row((const float *)src1->data, (ggml_fp16_t *)rt.scratch_a.cpu_ptr, M * K);
        } else {
            return false;
        }

        uint32_t prm[4] = { (uint32_t)M, (uint32_t)N, (uint32_t)K, 1u };
        x1e_npu_arg_t args[4] = {
            { prm, sizeof(prm), 0u, 0u },
            { nullptr, a_bytes, rt.scratch_a.buf_id, 0u },
            { nullptr, w_bytes, w_buf.buf_id, w_off },
            { nullptr, cf16_bytes, rt.scratch_c.buf_id, 0u },
        };
        const uint32_t sc = X1E_SCALARS_MAKE(X1E_NPU_SKEL_METHOD_GEMM_FP16, 3u, 1u);
        if (rt.api.invoke(rt.sess, rt.skel, sc, args, 10000u) != 0) {
            return false;
        }
        ggml_fp16_to_fp32_row((const ggml_fp16_t *)rt.scratch_c.cpu_ptr, (float *)dst->data, M * N);
        return true;
    }

    return false;
}

static const char * ggml_backend_x1e_npu_get_name(ggml_backend_t backend) {
    GGML_UNUSED(backend);
    return "X1ENPU";
}

static void ggml_backend_x1e_npu_free(ggml_backend_t backend) {
    delete backend;
}

static enum ggml_status ggml_backend_x1e_npu_graph_compute(ggml_backend_t backend, struct ggml_cgraph * cgraph) {
    GGML_UNUSED(backend);
    for (int i = 0; i < cgraph->n_nodes; i++) {
        struct ggml_tensor * node = cgraph->nodes[i];
        if ((node->flags & GGML_TENSOR_FLAG_COMPUTE) == 0) {
            continue;
        }
        switch (node->op) {
            case GGML_OP_MUL_MAT:
                if (!ggml_x1e_npu_mul_mat(node)) {
                    return GGML_STATUS_FAILED;
                }
                break;
            case GGML_OP_NONE:
            case GGML_OP_RESHAPE:
            case GGML_OP_VIEW:
            case GGML_OP_PERMUTE:
            case GGML_OP_TRANSPOSE:
                break;
            default:
                return GGML_STATUS_FAILED;
        }
    }
    return GGML_STATUS_SUCCESS;
}

static struct ggml_backend_i x1e_npu_backend_i = {
    /* .get_name                = */ ggml_backend_x1e_npu_get_name,
    /* .free                    = */ ggml_backend_x1e_npu_free,
    /* .set_tensor_async        = */ nullptr,
    /* .get_tensor_async        = */ nullptr,
    /* .set_tensor_2d_async     = */ nullptr,
    /* .get_tensor_2d_async     = */ nullptr,
    /* .cpy_tensor_async        = */ nullptr,
    /* .synchronize             = */ nullptr,
    /* .graph_plan_create       = */ nullptr,
    /* .graph_plan_free         = */ nullptr,
    /* .graph_plan_update       = */ nullptr,
    /* .graph_plan_compute      = */ nullptr,
    /* .graph_compute           = */ ggml_backend_x1e_npu_graph_compute,
    /* .event_record            = */ nullptr,
    /* .event_wait              = */ nullptr,
    /* .graph_optimize          = */ nullptr,
};

static ggml_guid_t ggml_backend_x1e_npu_guid(void) {
    static ggml_guid guid = { 0x58, 0x31, 0x45, 0x4e, 0x50, 0x55, 0x73, 0x01,
                              0x48, 0x45, 0x58, 0x41, 0x47, 0x4f, 0x4e, 0x73 };
    return &guid;
}

static const char * ggml_backend_x1e_npu_device_get_name(ggml_backend_dev_t dev) {
    GGML_UNUSED(dev);
    return "X1ENPU";
}

static const char * ggml_backend_x1e_npu_device_get_description(ggml_backend_dev_t dev) {
    GGML_UNUSED(dev);
    return "Snapdragon X Elite Hexagon v73 NPU";
}

static void ggml_backend_x1e_npu_device_get_memory(ggml_backend_dev_t dev, size_t * free, size_t * total) {
    GGML_UNUSED(dev);
    *free  = 0;
    *total = 0;
}

static enum ggml_backend_dev_type ggml_backend_x1e_npu_device_get_type(ggml_backend_dev_t dev) {
    GGML_UNUSED(dev);
    return GGML_BACKEND_DEVICE_TYPE_ACCEL;
}

static ggml_backend_buffer_type_t ggml_backend_x1e_npu_device_get_buffer_type(ggml_backend_dev_t dev) {
    GGML_UNUSED(dev);
    return ggml_backend_cpu_buffer_type();
}

static ggml_backend_buffer_t ggml_backend_x1e_npu_device_buffer_from_host_ptr(
    ggml_backend_dev_t dev, void * ptr, size_t size, size_t max_tensor_size) {
    GGML_UNUSED(dev);
    return ggml_backend_cpu_buffer_from_ptr(ptr, size);
    GGML_UNUSED(max_tensor_size);
}

static ggml_backend_t ggml_backend_x1e_npu_device_init_backend(ggml_backend_dev_t dev, const char * params) {
    GGML_UNUSED(dev);
    GGML_UNUSED(params);
    return ggml_backend_x1e_npu_init();
}

static void ggml_backend_x1e_npu_device_get_props(ggml_backend_dev_t dev, struct ggml_backend_dev_props * props) {
    props->name        = ggml_backend_x1e_npu_device_get_name(dev);
    props->description = ggml_backend_x1e_npu_device_get_description(dev);
    props->type        = ggml_backend_x1e_npu_device_get_type(dev);
    ggml_backend_x1e_npu_device_get_memory(dev, &props->memory_free, &props->memory_total);
    props->caps = {
        /* .async                 = */ false,
        /* .host_buffer           = */ false,
        /* .buffer_from_host_ptr  = */ true,
        /* .events                = */ false,
        /* .mmap_support          = */ true,
        /* .fast_async_host_input = */ false,
    };
}

static bool ggml_backend_x1e_npu_device_supports_op(ggml_backend_dev_t dev, const struct ggml_tensor * op) {
    GGML_UNUSED(dev);
    if (op->op != GGML_OP_MUL_MAT) return false;
    X1eRuntime & rt = X1eRuntime::instance();
    if (!rt.ensure_ready()) return false;

    const struct ggml_tensor * src0 = op->src[0];
    const struct ggml_tensor * src1 = op->src[1];

    if (src0->ne[2] != 1 || src0->ne[3] != 1 || src1->ne[2] != 1 || src1->ne[3] != 1) {
        return false;
    }
    if (!ggml_is_contiguous(src0) || !ggml_is_contiguous(src1)) {
        return false;
    }
    if (src0->type != GGML_TYPE_Q4_0 && src0->type != GGML_TYPE_F16) {
        return false;
    }
    if (src0->ne[0] < 64 || (src0->ne[0] & 31) != 0 || src0->ne[1] < 64) {
        return false;
    }
    if (src1->ne[1] < rt.min_m) {
        return false;
    }
    if (src1->type != GGML_TYPE_F32 && (src0->type != GGML_TYPE_F16 || src1->type != GGML_TYPE_F16)) {
        return false;
    }
    if (op->type != GGML_TYPE_F32 || !ggml_is_contiguous(op)) {
        return false;
    }
    return true;
}

static bool ggml_backend_x1e_npu_device_supports_buft(ggml_backend_dev_t dev, ggml_backend_buffer_type_t buft) {
    GGML_UNUSED(dev);
    return ggml_backend_buft_is_host(buft);
}

static const struct ggml_backend_device_i ggml_backend_x1e_npu_device_i = {
    /* .get_name             = */ ggml_backend_x1e_npu_device_get_name,
    /* .get_description      = */ ggml_backend_x1e_npu_device_get_description,
    /* .get_memory           = */ ggml_backend_x1e_npu_device_get_memory,
    /* .get_type             = */ ggml_backend_x1e_npu_device_get_type,
    /* .get_props            = */ ggml_backend_x1e_npu_device_get_props,
    /* .init_backend         = */ ggml_backend_x1e_npu_device_init_backend,
    /* .get_buffer_type      = */ ggml_backend_x1e_npu_device_get_buffer_type,
    /* .get_host_buffer_type = */ nullptr,
    /* .buffer_from_host_ptr = */ ggml_backend_x1e_npu_device_buffer_from_host_ptr,
    /* .supports_op          = */ ggml_backend_x1e_npu_device_supports_op,
    /* .supports_buft        = */ ggml_backend_x1e_npu_device_supports_buft,
    /* .offload_op           = */ nullptr,
    /* .event_new            = */ nullptr,
    /* .event_free           = */ nullptr,
    /* .event_synchronize    = */ nullptr,
};

static const char * ggml_backend_x1e_npu_reg_get_name(ggml_backend_reg_t reg) {
    GGML_UNUSED(reg);
    return "X1ENPU";
}

static size_t ggml_backend_x1e_npu_reg_get_device_count(ggml_backend_reg_t reg) {
    GGML_UNUSED(reg);
    return 1;
}

static ggml_backend_dev_t ggml_backend_x1e_npu_reg_get_device(ggml_backend_reg_t reg, size_t index) {
    GGML_ASSERT(index == 0);
    static ggml_backend_device dev = {
        /* .iface   = */ ggml_backend_x1e_npu_device_i,
        /* .reg     = */ reg,
        /* .context = */ nullptr,
    };
    return &dev;
}

static void * ggml_backend_x1e_npu_get_proc_address(ggml_backend_reg_t reg, const char * name) {
    GGML_UNUSED(reg);
    GGML_UNUSED(name);
    return nullptr;
}

static const struct ggml_backend_reg_i ggml_backend_x1e_npu_reg_i = {
    /* .get_name         = */ ggml_backend_x1e_npu_reg_get_name,
    /* .get_device_count = */ ggml_backend_x1e_npu_reg_get_device_count,
    /* .get_device       = */ ggml_backend_x1e_npu_reg_get_device,
    /* .get_proc_address = */ ggml_backend_x1e_npu_get_proc_address,
};

} // namespace

ggml_backend_t ggml_backend_x1e_npu_init(void) {
    ggml_backend_t backend = new ggml_backend {
        /* .guid    = */ ggml_backend_x1e_npu_guid(),
        /* .iface   = */ x1e_npu_backend_i,
        /* .device  = */ ggml_backend_reg_dev_get(ggml_backend_x1e_npu_reg(), 0),
        /* .context = */ nullptr,
    };
    return backend;
}

bool ggml_backend_is_x1e_npu(ggml_backend_t backend) {
    return backend != nullptr && ggml_guid_matches(backend->guid, ggml_backend_x1e_npu_guid());
}

ggml_backend_reg_t ggml_backend_x1e_npu_reg(void) {
    static struct ggml_backend_reg reg = {
        /* .api_version = */ GGML_BACKEND_API_VERSION,
        /* .iface       = */ ggml_backend_x1e_npu_reg_i,
        /* .context     = */ nullptr,
    };
    return &reg;
}

GGML_BACKEND_DL_IMPL(ggml_backend_x1e_npu_reg)
