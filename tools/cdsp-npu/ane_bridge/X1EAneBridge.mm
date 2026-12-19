/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * X1EAneBridge.mm: Clean-room Graph-Level Apple Neural Engine (_ANEDeviceInfo + _ANEClient)
 * bridge targeting Snapdragon X Elite Hexagon v73 HMX CDSP via x1e-npud + EXEC_GRAPH.
 *
 * Controls:
 *   - Enabled by `X1E_ANE_BRIDGE=1` (opt-in) or flag file `/usr/local/etc/x1e_ane_bridge.enabled`.
 *   - Explicitly disabled by `X1E_ANE_BRIDGE=0`.
 *   - Excludes desktop/system daemons (WindowServer, Dock, Finder, loginwindow, aned, etc.).
 *   - Zero silent memcpy fallbacks: unsupported MIL graphs return NO cleanly so CoreML falls back.
 */
#include "X1EAneCore.hpp"

namespace {

using namespace x1e_ane;

static bool is_excluded_process() {
    const char *prog = getprogname();
    if (!prog) return false;
    static const char *kBlack[] = {
        "WindowServer", "Dock", "Finder", "loginwindow",
        "aned", "aneuserd", "mediaanalysisd", "Spotlight", "mds", "mds_stores"
    };
    for (const char *s : kBlack) {
        if (strcmp(prog, s) == 0) return true;
    }
    return false;
}

static bool bridge_enabled() {
    static int val = -1;
    if (val < 0) {
        if (is_excluded_process()) {
            val = 0;
            return false;
        }
        if (const char *e = getenv("X1E_ANE_BRIDGE")) {
            val = (atoi(e) != 0) ? 1 : 0;
            return val == 1;
        }
        if (access("/usr/local/etc/x1e_ane_bridge.enabled", F_OK) == 0) {
            val = 1;
            return true;
        }
        val = 0;
    }
    return val == 1;
}


/* ==================== _ANEDeviceInfo + _ANEClient Swizzles ==================== */

static BOOL (*orig_hasANE)(id, SEL) = nullptr;
static unsigned int (*orig_numANEs)(id, SEL) = nullptr;
static unsigned int (*orig_numANECores)(id, SEL) = nullptr;
static id (*orig_aneSubType)(id, SEL) = nullptr;
static id (*orig_aneArch)(id, SEL) = nullptr;

static BOOL x1e_hasANE(id self, SEL _cmd) { return bridge_enabled() ? YES : (orig_hasANE ? orig_hasANE(self, _cmd) : NO); }
static unsigned int x1e_numANEs(id self, SEL _cmd) { return bridge_enabled() ? 1u : (orig_numANEs ? orig_numANEs(self, _cmd) : 0u); }
static unsigned int x1e_numANECores(id self, SEL _cmd) { return bridge_enabled() ? 16u : (orig_numANECores ? orig_numANECores(self, _cmd) : 0u); }
static id x1e_aneSubType(id self, SEL _cmd) { return bridge_enabled() ? @"h15" : (orig_aneSubType ? orig_aneSubType(self, _cmd) : @"h11"); }
static id x1e_aneArch(id self, SEL _cmd) { return bridge_enabled() ? @"h15" : (orig_aneArch ? orig_aneArch(self, _cmd) : @"h11"); }

static BOOL (*orig_compileModel)(id, SEL, id, id, unsigned int, NSError **) = nullptr;
static BOOL (*orig_loadModel)(id, SEL, id, id, unsigned int, NSError **) = nullptr;
static BOOL (*orig_loadModelNew)(id, SEL, id, id, id, unsigned int, NSError **) = nullptr;
static BOOL (*orig_doLoadModel)(id, SEL, id, id, unsigned int, NSError **) = nullptr;
static BOOL (*orig_doLoadModelNew)(id, SEL, id, id, id, unsigned int, NSError **) = nullptr;
static BOOL (*orig_unloadModel)(id, SEL, id, id, unsigned int, NSError **) = nullptr;
static BOOL (*orig_mapIOSurfaces)(id, SEL, id, id, BOOL, NSError **) = nullptr;
static void (*orig_unmapIOSurfaces)(id, SEL, id, id) = nullptr;
static BOOL (*orig_evalWithModel)(id, SEL, id, id, id, unsigned int, NSError **) = nullptr;
static BOOL (*orig_doEvalDirect)(id, SEL, id, id, id, unsigned int, NSError **) = nullptr;
static BOOL (*orig_evalRealTime)(id, SEL, id, id, id, unsigned int, NSError **) = nullptr;
static BOOL (*orig_echo)(id, SEL, id) = nullptr;
static BOOL (*orig_compiledExists)(id, SEL, id) = nullptr;
static BOOL (*orig_compiledExistsCache)(id, SEL, id) = nullptr;
static BOOL (*orig_compiledExistsHash)(id, SEL, id) = nullptr;

static BOOL register_and_prepare_model(id model, NSError **err) {
    if (!model) return NO;
    uintptr_t key = (uintptr_t)(__bridge void *)model;
    std::shared_ptr<CompiledModelPlan> plan;
    {
        auto &st = g_state();
        std::lock_guard<std::mutex> lk(st.mu);
        auto it = st.models.find(key);
        if (it != st.models.end()) plan = it->second;
    }
    if (!plan) {
        NSURL *u = ((id(*)(id, SEL))objc_msgSend)(model, sel_registerName("modelURL"));
        plan = compile_mil_from_url(u);
        auto &st = g_state();
        std::lock_guard<std::mutex> lk(st.mu);
        st.models[key] = plan;
    }
    if (!plan->supported || !prepare_plan_on_dsp(plan)) {
        if (ane_log_enabled()) fprintf(stderr, "[x1e-ane] loadModel reject: %s\n", plan->fail_reason.c_str());
        if (err) {
            *err = [NSError errorWithDomain:@"com.x1e.anebridge" code:-1
                                   userInfo:@{NSLocalizedDescriptionKey: @"MIL graph unsupported on HMX NPU"}];
        }
        return NO;
    }
    return YES;
}

static BOOL x1e_compileModel(id self, SEL _cmd, id model, id options, unsigned int qos, NSError **err) {
    if (!bridge_enabled() && orig_compileModel) return orig_compileModel(self, _cmd, model, options, qos, err);
    return register_and_prepare_model(model, err);
}
static BOOL x1e_loadModel(id self, SEL _cmd, id model, id options, unsigned int qos, NSError **err) {
    if (!bridge_enabled() && orig_loadModel) return orig_loadModel(self, _cmd, model, options, qos, err);
    return register_and_prepare_model(model, err);
}
static BOOL x1e_loadModelNew(id self, SEL _cmd, id model, id options, id instParams, unsigned int qos, NSError **err) {
    if (!bridge_enabled() && orig_loadModelNew) return orig_loadModelNew(self, _cmd, model, options, instParams, qos, err);
    return register_and_prepare_model(model, err);
}
static BOOL x1e_doLoadModel(id self, SEL _cmd, id model, id options, unsigned int qos, NSError **err) {
    if (!bridge_enabled() && orig_doLoadModel) return orig_doLoadModel(self, _cmd, model, options, qos, err);
    return register_and_prepare_model(model, err);
}
static BOOL x1e_doLoadModelNew(id self, SEL _cmd, id model, id options, id instParams, unsigned int qos, NSError **err) {
    if (!bridge_enabled() && orig_doLoadModelNew) return orig_doLoadModelNew(self, _cmd, model, options, instParams, qos, err);
    return register_and_prepare_model(model, err);
}
static BOOL x1e_unloadModel(id self, SEL _cmd, id model, id options, unsigned int qos, NSError **err) {
    if (!bridge_enabled() && orig_unloadModel) return orig_unloadModel(self, _cmd, model, options, qos, err);
    if (model) {
        auto &st = g_state();
        std::lock_guard<std::mutex> lk(st.mu);
        uintptr_t key = (uintptr_t)(__bridge void *)model;
        auto it = st.models.find(key);
        if (it != st.models.end()) {
            st.release_plan_bufs(*it->second);
            st.models.erase(it);
        }
    }
    return YES;
}
static BOOL x1e_mapIOSurfaces(id self, SEL _cmd, id model, id req, BOOL cacheInf, NSError **err) {
    if (!bridge_enabled() && orig_mapIOSurfaces) return orig_mapIOSurfaces(self, _cmd, model, req, cacheInf, err);
    return YES;
}
static void x1e_unmapIOSurfaces(id self, SEL _cmd, id model, id req) {
    if (!bridge_enabled() && orig_unmapIOSurfaces) orig_unmapIOSurfaces(self, _cmd, model, req);
}
static BOOL x1e_evalWithModel(id self, SEL _cmd, id model, id options, id req, unsigned int qos, NSError **err) {
    if (!bridge_enabled() && orig_evalWithModel) return orig_evalWithModel(self, _cmd, model, options, req, qos, err);
    return run_ane_request(model, req, err) ? YES : NO;
}
static BOOL x1e_doEvalDirect(id self, SEL _cmd, id model, id options, id req, unsigned int qos, NSError **err) {
    if (!bridge_enabled() && orig_doEvalDirect) return orig_doEvalDirect(self, _cmd, model, options, req, qos, err);
    return run_ane_request(model, req, err) ? YES : NO;
}
static BOOL x1e_evalRealTime(id self, SEL _cmd, id model, id options, id req, unsigned int qos, NSError **err) {
    if (!bridge_enabled() && orig_evalRealTime) return orig_evalRealTime(self, _cmd, model, options, req, qos, err);
    return run_ane_request(model, req, err) ? YES : NO;
}
static BOOL x1e_echo(id self, SEL _cmd, id arg) {
    if (!bridge_enabled()) return orig_echo ? orig_echo(self, _cmd, arg) : NO;
    auto &st = g_state();
    std::lock_guard<std::mutex> lk(st.mu);
    return st.ensure_dsp() ? YES : NO;
}
static BOOL x1e_compiledExists(id self, SEL _cmd, id m) {
    return bridge_enabled() ? YES : (orig_compiledExists ? orig_compiledExists(self, _cmd, m) : NO);
}
static BOOL x1e_compiledExistsCache(id self, SEL _cmd, id m) {
    return bridge_enabled() ? YES : (orig_compiledExistsCache ? orig_compiledExistsCache(self, _cmd, m) : NO);
}
static BOOL x1e_compiledExistsHash(id self, SEL _cmd, id m) {
    return bridge_enabled() ? YES : (orig_compiledExistsHash ? orig_compiledExistsHash(self, _cmd, m) : NO);
}

template <typename Fn>
static void swizzle_cls_method(Class cls, bool is_meta, const char *sel_name, Fn replacement, Fn *out_orig) {
    if (!cls) return;
    SEL sel = sel_registerName(sel_name);
    Method m = is_meta ? class_getClassMethod(cls, sel) : class_getInstanceMethod(cls, sel);
    if (!m) return;
    IMP old_imp = method_setImplementation(m, (IMP)replacement);
    if (out_orig) *out_orig = (Fn)old_imp;
}

__attribute__((constructor))
static void x1e_ane_bridge_init() {
    if (!bridge_enabled()) return;
    dlopen("/System/Library/PrivateFrameworks/AppleNeuralEngine.framework/AppleNeuralEngine", RTLD_LAZY);
    Class info = objc_getClass("_ANEDeviceInfo");
    if (info) {
        swizzle_cls_method(info, true, "hasANE", x1e_hasANE, &orig_hasANE);
        swizzle_cls_method(info, true, "numANEs", x1e_numANEs, &orig_numANEs);
        swizzle_cls_method(info, true, "numANECores", x1e_numANECores, &orig_numANECores);
        swizzle_cls_method(info, true, "aneSubType", x1e_aneSubType, &orig_aneSubType);
        swizzle_cls_method(info, true, "aneArchitectureType", x1e_aneArch, &orig_aneArch);
    }
    Class client = objc_getClass("_ANEClient");
    if (client) {
        swizzle_cls_method(client, false, "compileModel:options:qos:error:", x1e_compileModel, &orig_compileModel);
        swizzle_cls_method(client, false, "loadModel:options:qos:error:", x1e_loadModel, &orig_loadModel);
        swizzle_cls_method(client, false, "loadModelNewInstance:options:modelInstParams:qos:error:", x1e_loadModelNew, &orig_loadModelNew);
        swizzle_cls_method(client, false, "doLoadModel:options:qos:error:", x1e_doLoadModel, &orig_doLoadModel);
        swizzle_cls_method(client, false, "doLoadModelNewInstance:options:modelInstParams:qos:error:", x1e_doLoadModelNew, &orig_doLoadModelNew);
        swizzle_cls_method(client, false, "unloadModel:options:qos:error:", x1e_unloadModel, &orig_unloadModel);
        swizzle_cls_method(client, false, "mapIOSurfacesWithModel:request:cacheInference:error:", x1e_mapIOSurfaces, &orig_mapIOSurfaces);
        swizzle_cls_method(client, false, "unmapIOSurfacesWithModel:request:", x1e_unmapIOSurfaces, &orig_unmapIOSurfaces);
        swizzle_cls_method(client, false, "evaluateWithModel:options:request:qos:error:", x1e_evalWithModel, &orig_evalWithModel);
        swizzle_cls_method(client, false, "doEvaluateDirectWithModel:options:request:qos:error:", x1e_doEvalDirect, &orig_doEvalDirect);
        swizzle_cls_method(client, false, "evaluateRealTimeWithModel:options:request:error:", x1e_evalRealTime, &orig_evalRealTime);
        swizzle_cls_method(client, false, "echo:", x1e_echo, &orig_echo);
        swizzle_cls_method(client, false, "compiledModelExistsFor:", x1e_compiledExists, &orig_compiledExists);
        swizzle_cls_method(client, false, "compiledModelExistsInCacheFor:", x1e_compiledExistsCache, &orig_compiledExistsCache);
        swizzle_cls_method(client, false, "compiledModelExistsMatchingHash:", x1e_compiledExistsHash, &orig_compiledExistsHash);
    }
    if (ane_log_enabled()) {
        fprintf(stderr, "[x1e-ane] Graph-level MIL->HMX bridge active (pid=%d prog=%s)\n", getpid(), getprogname());
    }
}

} // namespace
