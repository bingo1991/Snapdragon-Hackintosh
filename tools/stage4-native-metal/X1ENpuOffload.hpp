/* SPDX-License-Identifier: MIT */
#pragma once

/*
 * X1ENpuOffload.hpp: Optional Hexagon v73 CDSP heterogeneous offload hooks for
 * NativeAdrenoMetalV2 (macOS 27 arm64e).
 *
 * Safety invariants:
 *   - NEVER activates in WindowServer / Dock / Finder / loginwindow / core UI daemons.
 *   - Disabled unless `NM_V2_NPU_OFFLOAD=1` (explicit runtime switch).
 *   - Weakly loads `/usr/local/lib/libcdsprpc.dylib` via dlopen(RTLD_LAZY).
 *   - Zero-risk fallback: any unsupported dtype, layout, small shape, or prior
 *     uncommitted GPU work in the same commandBuffer falls through untouched to Metal GPU.
 */

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <list>
#include <mutex>
#include <objc/message.h>
#include <objc/runtime.h>
#include <unordered_map>

namespace x1e_metal_npu {

#define X1E_NPU_SKEL_METHOD_GEMM_FP16 1u
#define X1E_NPU_SKEL_SCALARS_MAKE(m, inb, outb) \
    ((((uint32_t)(m) & 0x1Fu) << 24) | (((uint32_t)(inb) & 0xFFu) << 16) | (((uint32_t)(outb) & 0xFFu) << 8))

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

struct NpuRpcApi {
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

static inline bool proc_is_excluded() {
    const char *prog = getprogname();
    if (!prog) return true;
    static const char *const kExcluded[] = {
        "WindowServer", "Dock", "Finder", "loginwindow", "SystemUIServer",
        "ControlCenter", "NotificationCenter", "MTLCompilerService"
    };
    for (const char *p : kExcluded) {
        if (strcmp(prog, p) == 0) return true;
    }
    return false;
}

static inline bool offload_enabled() {
    static int sEn = -1;
    if (sEn >= 0) return sEn != 0;
    if (proc_is_excluded()) {
        sEn = 0;
        return false;
    }
    const char *e = getenv("NM_V2_NPU_OFFLOAD");
    sEn = (e && e[0] == '1') ? 1 : 0;
    return sEn != 0;
}

static inline bool stats_enabled() {
    static int sSt = -1;
    if (sSt < 0) {
        const char *e = getenv("X1E_NPU_OFFLOAD_STATS");
        sSt = (e && e[0] == '1') ? 1 : 0;
    }
    return sSt != 0;
}

struct CachedMap {
    x1e_npu_buf_t buf{};
    size_t bytes = 0;
    std::list<uintptr_t>::iterator it;
};

class NpuOffloadCtx {
public:
    std::mutex mu;
    bool inited = false;
    bool ready = false;
    NpuRpcApi api{};
    x1e_npu_session_t *sess = nullptr;
    uint32_t skel = 0;
    x1e_npu_buf_t scratch_a{};
    x1e_npu_buf_t scratch_b{};
    x1e_npu_buf_t scratch_c{};

    size_t map_bytes = 0;
    size_t max_map_bytes = 256ULL << 20;
    std::list<uintptr_t> lru;
    std::unordered_map<uintptr_t, CachedMap> map_cache;

    std::atomic<uint64_t> matmul_hits{0};
    std::atomic<uint64_t> matmul_fallbacks{0};
    std::atomic<uint64_t> mpsgraph_seen{0};
    std::atomic<uint64_t> fb_dirty_cb{0};
    std::atomic<uint64_t> fb_param{0};
    std::atomic<uint64_t> fb_shape{0};
    std::atomic<uint64_t> fb_storage{0};
    std::atomic<uint64_t> fb_dtype{0};
    std::atomic<uint64_t> fb_layout{0};
    std::atomic<uint64_t> fb_rpc{0};

    static NpuOffloadCtx & instance() {
        static NpuOffloadCtx s;
        return s;
    }

    bool ensure_ready_locked() {
        if (inited) return ready;
        inited = true;
        api.dl = dlopen("/usr/local/lib/libcdsprpc.dylib", RTLD_LAZY);
        if (!api.dl) return false;
        api.open         = (decltype(api.open))dlsym(api.dl, "x1e_npu_open");
        api.close        = (decltype(api.close))dlsym(api.dl, "x1e_npu_close");
        api.alloc        = (decltype(api.alloc))dlsym(api.dl, "x1e_npu_alloc");
        api.import_buf   = (decltype(api.import_buf))dlsym(api.dl, "x1e_npu_import");
        api.free_buf     = (decltype(api.free_buf))dlsym(api.dl, "x1e_npu_free");
        api.module_open  = (decltype(api.module_open))dlsym(api.dl, "x1e_npu_module_open");
        api.module_close = (decltype(api.module_close))dlsym(api.dl, "x1e_npu_module_close");
        api.invoke       = (decltype(api.invoke))dlsym(api.dl, "x1e_npu_invoke");
        api.perf_vote    = (decltype(api.perf_vote))dlsym(api.dl, "x1e_npu_perf_vote");
        if (!api.open || !api.alloc || !api.free_buf || !api.module_open || !api.invoke) return false;
        if (api.open(&sess, 1) != 0 || !sess) return false;
        if (api.perf_vote) api.perf_vote(sess, 1, 8);
        char err[128] = {0};
        if (api.module_open(sess, "file:///libx1e_npu_skel.so?x1e_npu_skel_handle_invoke",
                            &skel, err, sizeof(err)) != 0 || !skel) {
            if (api.perf_vote) api.perf_vote(sess, 0, 0);
            api.close(sess);
            sess = nullptr;
            return false;
        }
        api.alloc(sess, 8ULL << 20, 0, &scratch_a);
        api.alloc(sess, 8ULL << 20, 0, &scratch_b);
        api.alloc(sess, 8ULL << 20, 0, &scratch_c);
        ready = (scratch_a.buf_id && scratch_b.buf_id && scratch_c.buf_id);
        return ready;
    }

    bool ensure_scratch(x1e_npu_buf_t & b, size_t need) {
        if (b.buf_id && b.size >= need) return true;
        if (b.buf_id) api.free_buf(sess, &b);
        return api.alloc(sess, (need + 4095ULL) & ~4095ULL, 0, &b) == 0;
    }

    ~NpuOffloadCtx() {
        if (stats_enabled() && (matmul_hits.load() || matmul_fallbacks.load() || mpsgraph_seen.load())) {
            fprintf(stderr,
                    "[NM-V2-NPU] matmul_hits=%llu fallbacks=%llu mpsgraph_seen=%llu "
                    "(dirty_cb=%llu param=%llu shape=%llu storage=%llu dtype=%llu layout=%llu rpc=%llu)\n",
                    (unsigned long long)matmul_hits.load(),
                    (unsigned long long)matmul_fallbacks.load(),
                    (unsigned long long)mpsgraph_seen.load(),
                    (unsigned long long)fb_dirty_cb.load(),
                    (unsigned long long)fb_param.load(),
                    (unsigned long long)fb_shape.load(),
                    (unsigned long long)fb_storage.load(),
                    (unsigned long long)fb_dtype.load(),
                    (unsigned long long)fb_layout.load(),
                    (unsigned long long)fb_rpc.load());
        }
        std::lock_guard<std::mutex> lk(mu);
        if (!sess) return;
        for (auto & kv : map_cache) api.free_buf(sess, &kv.second.buf);
        map_cache.clear();
        lru.clear();
        if (scratch_a.buf_id) api.free_buf(sess, &scratch_a);
        if (scratch_b.buf_id) api.free_buf(sess, &scratch_b);
        if (scratch_c.buf_id) api.free_buf(sess, &scratch_c);
        if (skel && api.module_close) api.module_close(sess, skel);
        if (api.perf_vote) api.perf_vote(sess, 0, 0);
        api.close(sess);
        sess = nullptr;
    }
};

static void (*orig_mps_matmul_encode)(id, SEL, id, id, id, id) = nullptr;
static void (*orig_mps_nd_matmul_encode)(id, SEL, id, id, id) = nullptr;
static void (*orig_mps_graph_run)(id, SEL, id, id, id, id) = nullptr;
static id   (*orig_mps_graph_run_tensors)(id, SEL, id, id, id, id) = nullptr;

// Helper invoked only when commandBuffer has zero prior GPU work recorded (caller can provide callback)
using CmdBufCleanFn = bool (*)(id cmdBuf);
static CmdBufCleanFn gCmdBufCleanFn = nullptr;

static bool try_npu_matmul(id self, id cmdBuf, id leftMat, id rightMat, id resultMat) {
    if (!offload_enabled()) return false;
    NpuOffloadCtx & statCtx = NpuOffloadCtx::instance();
    if (gCmdBufCleanFn && !gCmdBufCleanFn(cmdBuf)) {
        statCtx.fb_dirty_cb.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }

    const NSUInteger M = ((NSUInteger(*)(id, SEL))objc_msgSend)(self, sel_registerName("M"));
    const NSUInteger N = ((NSUInteger(*)(id, SEL))objc_msgSend)(self, sel_registerName("N"));
    const NSUInteger K = ((NSUInteger(*)(id, SEL))objc_msgSend)(self, sel_registerName("K"));
    const NSUInteger batch = ((NSUInteger(*)(id, SEL))objc_msgSend)(self, sel_registerName("batchSize"));
    const double alpha = ((double(*)(id, SEL))objc_msgSend)(self, sel_registerName("alpha"));
    const double beta = ((double(*)(id, SEL))objc_msgSend)(self, sel_registerName("beta"));
    const BOOL transA = ((BOOL(*)(id, SEL))objc_msgSend)(self, sel_registerName("transA"));
    const BOOL transB = ((BOOL(*)(id, SEL))objc_msgSend)(self, sel_registerName("transB"));

    if (batch > 1 || transA || alpha != 1.0 || beta != 0.0) {
        statCtx.fb_param.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }
    // Cost gate: offload medium/large GEMM where RPC setup is amortized (>= 64M MACs)
    const uint64_t macs = (uint64_t)M * (uint64_t)N * (uint64_t)K;
    if (M < 128 || N < 128 || K < 128 || macs < (64ULL << 20)) {
        statCtx.fb_shape.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }

    id<MTLBuffer> bufA = ((id<MTLBuffer>(*)(id, SEL))objc_msgSend)(leftMat, sel_registerName("data"));
    id<MTLBuffer> bufB = ((id<MTLBuffer>(*)(id, SEL))objc_msgSend)(rightMat, sel_registerName("data"));
    id<MTLBuffer> bufC = ((id<MTLBuffer>(*)(id, SEL))objc_msgSend)(resultMat, sel_registerName("data"));
    if (!bufA || !bufB || !bufC ||
        bufA.storageMode == MTLStorageModePrivate ||
        bufB.storageMode == MTLStorageModePrivate ||
        bufC.storageMode == MTLStorageModePrivate) {
        statCtx.fb_storage.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }

    const uint32_t dtA = ((uint32_t(*)(id, SEL))objc_msgSend)(leftMat, sel_registerName("dataType"));
    const uint32_t dtB = ((uint32_t(*)(id, SEL))objc_msgSend)(rightMat, sel_registerName("dataType"));
    const uint32_t dtC = ((uint32_t(*)(id, SEL))objc_msgSend)(resultMat, sel_registerName("dataType"));
    // MPSDataTypeFloat16 = 0x10000010
    if (dtA != 0x10000010u || dtB != 0x10000010u || dtC != 0x10000010u) {
        statCtx.fb_dtype.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }

    const NSUInteger offA = ((NSUInteger(*)(id, SEL))objc_msgSend)(leftMat, sel_registerName("offset"));
    const NSUInteger offB = ((NSUInteger(*)(id, SEL))objc_msgSend)(rightMat, sel_registerName("offset"));
    const NSUInteger offC = ((NSUInteger(*)(id, SEL))objc_msgSend)(resultMat, sel_registerName("offset"));
    const NSUInteger rbA = ((NSUInteger(*)(id, SEL))objc_msgSend)(leftMat, sel_registerName("rowBytes"));
    const NSUInteger rbB = ((NSUInteger(*)(id, SEL))objc_msgSend)(rightMat, sel_registerName("rowBytes"));
    const NSUInteger rbC = ((NSUInteger(*)(id, SEL))objc_msgSend)(resultMat, sel_registerName("rowBytes"));
    const NSUInteger bCols = transB ? K : N;
    const NSUInteger bRows = transB ? N : K;
    if (rbA != K * 2u || rbB != bCols * 2u || rbC != N * 2u) {
        statCtx.fb_layout.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }

    const void *pA = (const uint8_t *)bufA.contents + offA;
    const void *pB = (const uint8_t *)bufB.contents + offB;
    void *pC = (uint8_t *)bufC.contents + offC;
    if (!pA || !pB || !pC) {
        statCtx.fb_storage.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }

    std::lock_guard<std::mutex> lk(statCtx.mu);
    if (!statCtx.ensure_ready_locked()) {
        statCtx.fb_rpc.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }

    const size_t aBytes = (size_t)M * K * 2u;
    const size_t bBytes = (size_t)bRows * bCols * 2u;
    const size_t cBytes = (size_t)M * N * 2u;
    if (!statCtx.ensure_scratch(statCtx.scratch_a, aBytes) ||
        !statCtx.ensure_scratch(statCtx.scratch_b, bBytes) ||
        !statCtx.ensure_scratch(statCtx.scratch_c, cBytes)) {
        statCtx.fb_rpc.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }
    memcpy(statCtx.scratch_a.cpu_ptr, pA, aBytes);
    memcpy(statCtx.scratch_b.cpu_ptr, pB, bBytes);

    uint32_t prm[4] = { (uint32_t)M, (uint32_t)N, (uint32_t)K, transB ? 1u : 0u };
    x1e_npu_arg_t args[4] = {
        { prm, sizeof(prm), 0u, 0u },
        { nullptr, aBytes, statCtx.scratch_a.buf_id, 0u },
        { nullptr, bBytes, statCtx.scratch_b.buf_id, 0u },
        { nullptr, cBytes, statCtx.scratch_c.buf_id, 0u },
    };
    const uint32_t sc = X1E_NPU_SKEL_SCALARS_MAKE(X1E_NPU_SKEL_METHOD_GEMM_FP16, 3u, 1u);
    if (statCtx.api.invoke(statCtx.sess, statCtx.skel, sc, args, 10000u) != 0) {
        statCtx.fb_rpc.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }
    memcpy(pC, statCtx.scratch_c.cpu_ptr, cBytes);
    statCtx.matmul_hits.fetch_add(1u, std::memory_order_relaxed);
    return true;
}

static void x1e_mps_matmul_encode(id self, SEL _cmd, id cmdBuf, id leftMat, id rightMat, id resultMat) {
    if (try_npu_matmul(self, cmdBuf, leftMat, rightMat, resultMat)) {
        return;
    }
    if (offload_enabled()) {
        NpuOffloadCtx::instance().matmul_fallbacks.fetch_add(1u, std::memory_order_relaxed);
    }
    if (orig_mps_matmul_encode) {
        orig_mps_matmul_encode(self, _cmd, cmdBuf, leftMat, rightMat, resultMat);
    }
}

static bool try_npu_nd_matmul(id self, id cmdBuf, NSArray *srcs, id dstArr) {
    static Class sNdMmCls = objc_getClass("MPSNDArrayMatrixMultiplication");
    if (!offload_enabled() || !sNdMmCls || ![self isKindOfClass:sNdMmCls]) return false;
    NpuOffloadCtx & statCtx = NpuOffloadCtx::instance();
    if (gCmdBufCleanFn && !gCmdBufCleanFn(cmdBuf)) {
        statCtx.fb_dirty_cb.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }
    if (!srcs || srcs.count < 2 || !dstArr) {
        statCtx.fb_param.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }
    const double alpha = ((double(*)(id, SEL))objc_msgSend)(self, sel_registerName("alpha"));
    const double beta  = ((double(*)(id, SEL))objc_msgSend)(self, sel_registerName("beta"));
    if (alpha != 1.0 || (srcs.count >= 3 && beta != 0.0)) {
        statCtx.fb_param.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }

    id aArr = srcs[0], bArr = srcs[1];
    const NSUInteger ndA = ((NSUInteger(*)(id, SEL))objc_msgSend)(aArr, sel_registerName("numberOfDimensions"));
    const NSUInteger ndB = ((NSUInteger(*)(id, SEL))objc_msgSend)(bArr, sel_registerName("numberOfDimensions"));
    const NSUInteger ndC = ((NSUInteger(*)(id, SEL))objc_msgSend)(dstArr, sel_registerName("numberOfDimensions"));
    if (ndA != 2 || ndB != 2 || ndC != 2) {
        statCtx.fb_layout.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }

    const uint32_t dtA = ((uint32_t(*)(id, SEL))objc_msgSend)(aArr, sel_registerName("dataType"));
    const uint32_t dtB = ((uint32_t(*)(id, SEL))objc_msgSend)(bArr, sel_registerName("dataType"));
    const uint32_t dtC = ((uint32_t(*)(id, SEL))objc_msgSend)(dstArr, sel_registerName("dataType"));
    if (dtA != 0x10000010u || dtB != 0x10000010u || dtC != 0x10000010u) {
        statCtx.fb_dtype.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }

    const NSUInteger K = ((NSUInteger(*)(id, SEL, NSUInteger))objc_msgSend)(aArr, sel_registerName("lengthOfDimension:"), 0);
    const NSUInteger M = ((NSUInteger(*)(id, SEL, NSUInteger))objc_msgSend)(aArr, sel_registerName("lengthOfDimension:"), 1);
    const NSUInteger N = ((NSUInteger(*)(id, SEL, NSUInteger))objc_msgSend)(bArr, sel_registerName("lengthOfDimension:"), 0);
    const NSUInteger Kb = ((NSUInteger(*)(id, SEL, NSUInteger))objc_msgSend)(bArr, sel_registerName("lengthOfDimension:"), 1);
    if (Kb != K || M < 128 || N < 128 || K < 128 || ((uint64_t)M * N * K) < (64ULL << 20)) {
        statCtx.fb_shape.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }

    std::lock_guard<std::mutex> lk(statCtx.mu);
    if (!statCtx.ensure_ready_locked()) {
        statCtx.fb_rpc.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }
    const size_t aBytes = (size_t)M * K * 2u;
    const size_t bBytes = (size_t)K * N * 2u;
    const size_t cBytes = (size_t)M * N * 2u;
    if (!statCtx.ensure_scratch(statCtx.scratch_a, aBytes) ||
        !statCtx.ensure_scratch(statCtx.scratch_b, bBytes) ||
        !statCtx.ensure_scratch(statCtx.scratch_c, cBytes)) {
        statCtx.fb_rpc.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }
    ((void(*)(id, SEL, void *, NSInteger *))objc_msgSend)(aArr, sel_registerName("readBytes:strideBytes:"), statCtx.scratch_a.cpu_ptr, nullptr);
    ((void(*)(id, SEL, void *, NSInteger *))objc_msgSend)(bArr, sel_registerName("readBytes:strideBytes:"), statCtx.scratch_b.cpu_ptr, nullptr);
    uint32_t prm[4] = { (uint32_t)M, (uint32_t)N, (uint32_t)K, 0u };
    x1e_npu_arg_t args[4] = {
        { prm, sizeof(prm), 0u, 0u },
        { nullptr, aBytes, statCtx.scratch_a.buf_id, 0u },
        { nullptr, bBytes, statCtx.scratch_b.buf_id, 0u },
        { nullptr, cBytes, statCtx.scratch_c.buf_id, 0u },
    };
    const uint32_t sc = X1E_NPU_SKEL_SCALARS_MAKE(X1E_NPU_SKEL_METHOD_GEMM_FP16, 3u, 1u);
    if (statCtx.api.invoke(statCtx.sess, statCtx.skel, sc, args, 10000u) != 0) {
        statCtx.fb_rpc.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }
    ((void(*)(id, SEL, const void *, NSInteger *))objc_msgSend)(dstArr, sel_registerName("writeBytes:strideBytes:"), statCtx.scratch_c.cpu_ptr, nullptr);
    statCtx.matmul_hits.fetch_add(1u, std::memory_order_relaxed);
    return true;
}

static void x1e_mps_nd_matmul_encode(id self, SEL _cmd, id cmdBuf, id srcs, id dstArr) {
    if (try_npu_nd_matmul(self, cmdBuf, srcs, dstArr)) {
        return;
    }
    if (offload_enabled()) {
        static Class sNdMmCls = objc_getClass("MPSNDArrayMatrixMultiplication");
        if (sNdMmCls && [self isKindOfClass:sNdMmCls]) {
            NpuOffloadCtx::instance().matmul_fallbacks.fetch_add(1u, std::memory_order_relaxed);
        }
    }
    if (orig_mps_nd_matmul_encode) {
        orig_mps_nd_matmul_encode(self, _cmd, cmdBuf, srcs, dstArr);
    }
}

static void x1e_mps_graph_run(id self, SEL _cmd, id queue, id feeds, id targetOps, id resultsDict) {
    if (offload_enabled()) {
        NpuOffloadCtx::instance().mpsgraph_seen.fetch_add(1u, std::memory_order_relaxed);
    }
    if (orig_mps_graph_run) {
        orig_mps_graph_run(self, _cmd, queue, feeds, targetOps, resultsDict);
    }
}

static id x1e_mps_graph_run_tensors(id self, SEL _cmd, id queue, id feeds, id targetTensors, id targetOps) {
    if (offload_enabled()) {
        NpuOffloadCtx::instance().mpsgraph_seen.fetch_add(1u, std::memory_order_relaxed);
    }
    return orig_mps_graph_run_tensors ? orig_mps_graph_run_tensors(self, _cmd, queue, feeds, targetTensors, targetOps) : nil;
}

static inline void x1e_npu_offload_install_once(CmdBufCleanFn cleanFn) {
    if (!offload_enabled()) return;
    static std::once_flag sOnce;
    std::call_once(sOnce, [cleanFn]() {
        gCmdBufCleanFn = cleanFn;
        dlopen("/System/Library/Frameworks/MetalPerformanceShaders.framework/MetalPerformanceShaders", RTLD_LAZY);
        dlopen("/System/Library/Frameworks/MetalPerformanceShadersGraph.framework/MetalPerformanceShadersGraph", RTLD_LAZY);
        if (Class mm = objc_getClass("MPSMatrixMultiplication")) {
            Method m = class_getInstanceMethod(mm, sel_registerName("encodeToCommandBuffer:leftMatrix:rightMatrix:resultMatrix:"));
            if (m) orig_mps_matmul_encode = (decltype(orig_mps_matmul_encode))method_setImplementation(m, (IMP)x1e_mps_matmul_encode);
        }
        if (Class ndm = objc_getClass("MPSNDArrayMatrixMultiplication")) {
            Method m = class_getInstanceMethod(ndm, sel_registerName("encodeToCommandBuffer:sourceArrays:destinationArray:"));
            if (m) orig_mps_nd_matmul_encode = (decltype(orig_mps_nd_matmul_encode))method_setImplementation(m, (IMP)x1e_mps_nd_matmul_encode);
        }
        if (Class mg = objc_getClass("MPSGraph")) {
            Method m = class_getInstanceMethod(mg, sel_registerName("runWithMTLCommandQueue:feeds:targetOperations:resultsDictionary:"));
            if (m) orig_mps_graph_run = (decltype(orig_mps_graph_run))method_setImplementation(m, (IMP)x1e_mps_graph_run);
            Method m2 = class_getInstanceMethod(mg, sel_registerName("runWithMTLCommandQueue:feeds:targetTensors:targetOperations:"));
            if (m2) orig_mps_graph_run_tensors = (decltype(orig_mps_graph_run_tensors))method_setImplementation(m2, (IMP)x1e_mps_graph_run_tensors);
        }
    });
}

} // namespace x1e_metal_npu
