/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * test_ane_coreml_e2e.mm: End-to-end verification of X1EAneBridge via CoreML MLModel
 * (MLModel.availableComputeDevices, CPUOnly vs CPUAndGPU vs All) AND direct
 * _ANEClient verification + 6-process concurrent stress + 5-model A0 baseline bench.
 */
#import <CoreML/CoreML.h>
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
#import <objc/message.h>
#import <objc/runtime.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <vector>

static double now_ms() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec * 1e-6;
}

static void read_cdsp_counters(long long *inv_ok, long long *inv_err) {
    *inv_ok = -1;
    *inv_err = -1;
    char buf[512] = {0};
    size_t sz = sizeof(buf) - 1;
    if (sysctlbyname("debug.x1e_cdsp_stats", buf, &sz, nullptr, 0) == 0) {
        const char *p = strstr(buf, "invOk=");
        if (p) *inv_ok = atoll(p + 6);
        const char *q = strstr(buf, "invErr=");
        if (q) *inv_err = atoll(q + 7);
    }
}

static void print_sys_line(const char *tag) {
    char buf[512] = {0};
    size_t sz = sizeof(buf) - 1;
    if (sysctlbyname("debug.x1e_cdsp_stats", buf, &sz, nullptr, 0) == 0) {
        printf("%s stats: %s\n", tag, buf);
    }
    sz = sizeof(buf) - 1;
    memset(buf, 0, sizeof(buf));
    if (sysctlbyname("hw.x1e_tsens", buf, &sz, nullptr, 0) == 0) {
        printf("%s tsens: %s\n", tag, buf);
    }
}

static IOSurfaceRef create_f16_surface(size_t elms) {
    NSDictionary *props = @{
        (id)kIOSurfaceWidth: @(elms),
        (id)kIOSurfaceHeight: @1,
        (id)kIOSurfaceBytesPerElement: @2,
        (id)kIOSurfaceBytesPerRow: @(elms * 2),
        (id)kIOSurfacePixelFormat: @(0x4C303068u) /* 'L00h' */
    };
    return IOSurfaceCreate((__bridge CFDictionaryRef)props);
}

static int run_ane_direct_eval(NSString *modelPath, const std::vector<__fp16> &inData,
                               size_t outElms, int warmup, int reps,
                               std::vector<float> &outVals, double *avgMsOut, long long *invDeltaOut) {
    dlopen("/System/Library/PrivateFrameworks/AppleNeuralEngine.framework/AppleNeuralEngine", RTLD_LAZY);
    Class clsModel = objc_getClass("_ANEModel");
    Class clsClient = objc_getClass("_ANEClient");
    Class clsReq = objc_getClass("_ANERequest");
    Class clsIO = objc_getClass("_ANEIOSurfaceObject");
    if (!clsModel || !clsClient || !clsReq || !clsIO) return -1;

    id client = ((id(*)(id, SEL))objc_msgSend)(clsClient, sel_registerName("sharedConnection"));
    NSURL *u = [NSURL fileURLWithPath:modelPath];
    id m = ((id(*)(id, SEL, id, id))objc_msgSend)(clsModel, sel_registerName("modelAtURL:key:"), u, @"main");
    NSError *err = nil;
    BOOL ok = ((BOOL(*)(id, SEL, id, id, unsigned int, NSError **))objc_msgSend)(
        client, sel_registerName("loadModel:options:qos:error:"), m, @{}, 0u, &err);
    if (!ok) return -2;

    IOSurfaceRef sIn = create_f16_surface(inData.size());
    IOSurfaceRef sOut = create_f16_surface(outElms);
    IOSurfaceLock(sIn, 0, nullptr);
    memcpy(IOSurfaceGetBaseAddress(sIn), inData.data(), inData.size() * sizeof(__fp16));
    IOSurfaceUnlock(sIn, 0, nullptr);

    id ioIn = ((id(*)(id, SEL, IOSurfaceRef))objc_msgSend)(clsIO, sel_registerName("objectWithIOSurface:"), sIn);
    id ioOut = ((id(*)(id, SEL, IOSurfaceRef))objc_msgSend)(clsIO, sel_registerName("objectWithIOSurface:"), sOut);
    id req = ((id(*)(id, SEL, id, id, id, id, id))objc_msgSend)(
        clsReq, sel_registerName("requestWithInputs:inputIndices:outputs:outputIndices:procedureIndex:"),
        @[ioIn], @[@0], @[ioOut], @[@0], @0);

    long long ok0 = 0, err0 = 0, ok1 = 0, err1 = 0;
    read_cdsp_counters(&ok0, &err0);

    for (int r = 0; r < warmup; ++r) {
        ok = ((BOOL(*)(id, SEL, id, id, id, unsigned int, NSError **))objc_msgSend)(
            client, sel_registerName("evaluateWithModel:options:request:qos:error:"), m, @{}, req, 0u, &err);
        if (!ok) {
            ((BOOL(*)(id, SEL, id, id, unsigned int, NSError **))objc_msgSend)(
                client, sel_registerName("unloadModel:options:qos:error:"), m, @{}, 0u, &err);
            CFRelease(sIn);
            CFRelease(sOut);
            return -3;
        }
    }

    double t0 = now_ms();
    for (int r = 0; r < reps; ++r) {
        ok = ((BOOL(*)(id, SEL, id, id, id, unsigned int, NSError **))objc_msgSend)(
            client, sel_registerName("evaluateWithModel:options:request:qos:error:"), m, @{}, req, 0u, &err);
        if (!ok) {
            ((BOOL(*)(id, SEL, id, id, unsigned int, NSError **))objc_msgSend)(
                client, sel_registerName("unloadModel:options:qos:error:"), m, @{}, 0u, &err);
            CFRelease(sIn);
            CFRelease(sOut);
            return -4;
        }
    }
    double t1 = now_ms();
    read_cdsp_counters(&ok1, &err1);

    outVals.resize(outElms);
    IOSurfaceLock(sOut, kIOSurfaceLockReadOnly, nullptr);
    const __fp16 *po = (const __fp16 *)IOSurfaceGetBaseAddress(sOut);
    for (size_t i = 0; i < outElms; ++i) outVals[i] = (float)po[i];
    IOSurfaceUnlock(sOut, kIOSurfaceLockReadOnly, nullptr);

    ((BOOL(*)(id, SEL, id, id, unsigned int, NSError **))objc_msgSend)(
        client, sel_registerName("unloadModel:options:qos:error:"), m, @{}, 0u, &err);
    CFRelease(sIn);
    CFRelease(sOut);

    if (avgMsOut) *avgMsOut = (t1 - t0) / (double)reps;
    if (invDeltaOut) *invDeltaOut = ok1 - ok0;
    return 0;
}

static int run_model_compare_all(NSString *modelPath, NSString *inName, NSArray<NSNumber *> *inShape,
                                 NSString *outName, int warmup, int reps, bool require_coreml_all_ane) {
    NSURL *url = [NSURL fileURLWithPath:modelPath];
    NSError *err = nil;

    auto make_cfg = [](MLComputeUnits u) {
        MLModelConfiguration *cfg = [MLModelConfiguration new];
        cfg.computeUnits = u;
        return cfg;
    };

    MLModel *cpuModel = [MLModel modelWithContentsOfURL:url configuration:make_cfg(MLComputeUnitsCPUOnly) error:&err];
    if (!cpuModel) {
        printf("CPU MLModel load failed for %s: %s\n", [modelPath UTF8String], err ? [err.localizedDescription UTF8String] : "nil");
        return -1;
    }
    MLModel *gpuModel = [MLModel modelWithContentsOfURL:url configuration:make_cfg(MLComputeUnitsCPUAndGPU) error:&err];
    MLModel *allModel = [MLModel modelWithContentsOfURL:url configuration:make_cfg(MLComputeUnitsAll) error:&err];
    if (!gpuModel || !allModel) {
        printf("GPU/ALL MLModel load failed for %s\n", [modelPath UTF8String]);
        return -2;
    }

    MLMultiArray *inArr = [[MLMultiArray alloc] initWithShape:inShape dataType:MLMultiArrayDataTypeFloat16 error:&err];
    NSInteger nIn = inArr.count;
    std::vector<__fp16> inVec((size_t)nIn);
    for (NSInteger i = 0; i < nIn; ++i) {
        __fp16 v = (__fp16)(((int)(i % 13) - 6) * 0.08f);
        inArr[i] = @((float)v);
        inVec[(size_t)i] = v;
    }
    id<MLFeatureProvider> fp = [[MLDictionaryFeatureProvider alloc]
        initWithDictionary:@{ inName: [MLFeatureValue featureValueWithMultiArray:inArr] } error:&err];

    auto bench_mlmodel = [&](MLModel *mdl, double *avgMs, std::vector<float> *valsOut, long long *invDelta) -> int {
        long long o0 = 0, e0 = 0, o1 = 0, e1 = 0;
        read_cdsp_counters(&o0, &e0);
        for (int r = 0; r < warmup; ++r) {
            if (![mdl predictionFromFeatures:fp error:&err]) return -1;
        }
        double t0 = now_ms();
        id<MLFeatureProvider> out = nil;
        for (int r = 0; r < reps; ++r) {
            out = [mdl predictionFromFeatures:fp error:&err];
            if (!out) return -1;
        }
        double t1 = now_ms();
        read_cdsp_counters(&o1, &e1);
        MLMultiArray *arr = [out featureValueForName:outName].multiArrayValue;
        if (!arr) return -2;
        if (valsOut) {
            valsOut->resize((size_t)arr.count);
            for (NSInteger i = 0; i < arr.count; ++i) (*valsOut)[(size_t)i] = [arr[i] floatValue];
        }
        *avgMs = (t1 - t0) / (double)reps;
        *invDelta = o1 - o0;
        return 0;
    };

    double cpuMs = 0, gpuMs = 0, allMs = 0, npuMs = 0;
    long long cpuInv = 0, gpuInv = 0, allInv = 0, npuInv = 0;
    std::vector<float> cpuVals, gpuVals, allVals, npuVals;

    if (bench_mlmodel(cpuModel, &cpuMs, &cpuVals, &cpuInv) != 0) { printf("CPU predict fail\n"); return -3; }
    if (bench_mlmodel(gpuModel, &gpuMs, &gpuVals, &gpuInv) != 0) { printf("GPU predict fail\n"); return -4; }
    if (bench_mlmodel(allModel, &allMs, &allVals, &allInv) != 0) { printf("ALL predict fail\n"); return -5; }

    int drc = run_ane_direct_eval(modelPath, inVec, cpuVals.size(), warmup, reps, npuVals, &npuMs, &npuInv);
    if (drc != 0) {
        printf("ANE direct fail rc=%d for %s\n", drc, [[modelPath lastPathComponent] UTF8String]);
        return -6;
    }

    auto max_abs_diff = [](const std::vector<float> &a, const std::vector<float> &b) -> double {
        double m = 0.0;
        for (size_t i = 0; i < a.size(); ++i) {
            double e = fabs((double)a[i] - (double)b[i]);
            if (e > m) m = e;
        }
        return m;
    };

    double errGpu = max_abs_diff(cpuVals, gpuVals);
    double errAll = max_abs_diff(cpuVals, allVals);
    double errNpu = max_abs_diff(cpuVals, npuVals);
    bool pass = (errNpu < 1e-2) && (npuInv > 0) && (!require_coreml_all_ane || allInv > 0);

    printf("MODEL=%-30s elms_out=%-6zu | CPU=%.2fms | GPU=%.2fms(err=%.5f) | MLAll=%.2fms(inv+%lld,err=%.5f) | NPU_Direct=%.2fms(inv+%lld,err=%.5f) | %s\n",
           [[modelPath lastPathComponent] UTF8String], cpuVals.size(),
           cpuMs, gpuMs, errGpu,
           allMs, allInv, errAll,
           npuMs, npuInv, errNpu,
           pass ? "PASS" : "FAIL");
    if (errNpu >= 1e-2) {
        printf("  sample diff (first 8):");
        for (size_t i = 0; i < 8 && i < cpuVals.size(); ++i) {
            printf(" [%zu:cpu=%.5f,npu=%.5f]", i, cpuVals[i], npuVals[i]);
        }
        printf("\n");
    }
    return pass ? 0 : -7;
}

static int run_aneclient_50x_stress(NSString *modelPath) {
    dlopen("/System/Library/PrivateFrameworks/AppleNeuralEngine.framework/AppleNeuralEngine", RTLD_LAZY);
    Class clsModel = objc_getClass("_ANEModel");
    Class clsClient = objc_getClass("_ANEClient");
    Class clsReq = objc_getClass("_ANERequest");
    Class clsIO = objc_getClass("_ANEIOSurfaceObject");
    if (!clsModel || !clsClient || !clsReq || !clsIO) return -1;

    id client = ((id(*)(id, SEL))objc_msgSend)(clsClient, sel_registerName("sharedConnection"));
    NSURL *u = [NSURL fileURLWithPath:modelPath];
    int fail = 0;
    double t0 = now_ms();
    for (int it = 0; it < 50; ++it) {
        id m = ((id(*)(id, SEL, id, id))objc_msgSend)(clsModel, sel_registerName("modelAtURL:key:"), u, @"main");
        NSError *err = nil;
        BOOL ok = ((BOOL(*)(id, SEL, id, id, unsigned int, NSError **))objc_msgSend)(
            client, sel_registerName("loadModel:options:qos:error:"), m, @{}, 0u, &err);
        if (!ok) { fail++; continue; }

        IOSurfaceRef sIn = create_f16_surface(16 * 32 * 32);
        IOSurfaceRef sOut = create_f16_surface(16);
        id ioIn = ((id(*)(id, SEL, IOSurfaceRef))objc_msgSend)(clsIO, sel_registerName("objectWithIOSurface:"), sIn);
        id ioOut = ((id(*)(id, SEL, IOSurfaceRef))objc_msgSend)(clsIO, sel_registerName("objectWithIOSurface:"), sOut);
        id req = ((id(*)(id, SEL, id, id, id, id, id))objc_msgSend)(
            clsReq, sel_registerName("requestWithInputs:inputIndices:outputs:outputIndices:procedureIndex:"),
            @[ioIn], @[@0], @[ioOut], @[@0], @0);
        ok = ((BOOL(*)(id, SEL, id, id, id, unsigned int, NSError **))objc_msgSend)(
            client, sel_registerName("evaluateWithModel:options:request:qos:error:"), m, @{}, req, 0u, &err);
        if (!ok) fail++;
        ((BOOL(*)(id, SEL, id, id, unsigned int, NSError **))objc_msgSend)(
            client, sel_registerName("unloadModel:options:qos:error:"), m, @{}, 0u, &err);
        CFRelease(sIn);
        CFRelease(sOut);
    }
    double t1 = now_ms();
    printf("ANE_STRESS_50X_LOAD_EVAL_UNLOAD total=%.2fms (%.2f ms/iter) fail=%d\n", t1 - t0, (t1 - t0) / 50.0, fail);
    return fail;
}

static int run_aneclient_worker(NSString *modelPath, int iters_per_proc) {
    dlopen("/System/Library/PrivateFrameworks/AppleNeuralEngine.framework/AppleNeuralEngine", RTLD_LAZY);
    Class clsModel = objc_getClass("_ANEModel");
    Class clsClient = objc_getClass("_ANEClient");
    Class clsReq = objc_getClass("_ANERequest");
    Class clsIO = objc_getClass("_ANEIOSurfaceObject");
    if (!clsModel || !clsClient || !clsReq || !clsIO) return 2;
    id client = ((id(*)(id, SEL))objc_msgSend)(clsClient, sel_registerName("sharedConnection"));
    NSURL *u = [NSURL fileURLWithPath:modelPath];
    int fail = 0;
    for (int it = 0; it < iters_per_proc; ++it) {
        id m = ((id(*)(id, SEL, id, id))objc_msgSend)(clsModel, sel_registerName("modelAtURL:key:"), u, @"main");
        NSError *err = nil;
        BOOL ok = ((BOOL(*)(id, SEL, id, id, unsigned int, NSError **))objc_msgSend)(
            client, sel_registerName("loadModel:options:qos:error:"), m, @{}, 0u, &err);
        if (!ok) { fail++; continue; }
        IOSurfaceRef sIn = create_f16_surface(16 * 32 * 32);
        IOSurfaceRef sOut = create_f16_surface(16);
        id ioIn = ((id(*)(id, SEL, IOSurfaceRef))objc_msgSend)(clsIO, sel_registerName("objectWithIOSurface:"), sIn);
        id ioOut = ((id(*)(id, SEL, IOSurfaceRef))objc_msgSend)(clsIO, sel_registerName("objectWithIOSurface:"), sOut);
        id req = ((id(*)(id, SEL, id, id, id, id, id))objc_msgSend)(
            clsReq, sel_registerName("requestWithInputs:inputIndices:outputs:outputIndices:procedureIndex:"),
            @[ioIn], @[@0], @[ioOut], @[@0], @0);
        ok = ((BOOL(*)(id, SEL, id, id, id, unsigned int, NSError **))objc_msgSend)(
            client, sel_registerName("evaluateWithModel:options:request:qos:error:"), m, @{}, req, 0u, &err);
        if (!ok) fail++;
        ((BOOL(*)(id, SEL, id, id, unsigned int, NSError **))objc_msgSend)(
            client, sel_registerName("unloadModel:options:qos:error:"), m, @{}, 0u, &err);
        CFRelease(sIn);
        CFRelease(sOut);
    }
    return fail ? 1 : 0;
}

static int run_aneclient_multiproc_stress(const char *self_exe, NSString *modelPath, int n_procs, int iters_per_proc) {
    long long ok0 = 0, err0 = 0, ok1 = 0, err1 = 0;
    read_cdsp_counters(&ok0, &err0);
    std::vector<pid_t> pids((size_t)n_procs);
    char it_buf[16];
    snprintf(it_buf, sizeof(it_buf), "%d", iters_per_proc);
    const char *mpath = [modelPath UTF8String];
    double t0 = now_ms();
    for (int p = 0; p < n_procs; ++p) {
        pid_t pid = fork();
        if (pid == 0) {
            char *args[] = { const_cast<char *>(self_exe), const_cast<char *>("--worker"),
                             const_cast<char *>(mpath), it_buf, nullptr };
            execv(self_exe, args);
            _exit(127);
        }
        pids[(size_t)p] = pid;
    }
    int proc_fail = 0;
    for (int p = 0; p < n_procs; ++p) {
        int st = 0;
        waitpid(pids[(size_t)p], &st, 0);
        if (!(WIFEXITED(st) && WEXITSTATUS(st) == 0)) proc_fail++;
    }
    double t1 = now_ms();
    read_cdsp_counters(&ok1, &err1);
    printf("ANE_MULTIPROC_%dX%d total=%.2fms proc_fail=%d invOk+%lld invErr+%lld\n",
           n_procs, iters_per_proc, t1 - t0, proc_fail, ok1 - ok0, err1 - err0);
    return (proc_fail == 0 && (err1 - err0) == 0) ? 0 : 1;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc >= 4 && strcmp(argv[1], "--worker") == 0) {
            return run_aneclient_worker([NSString stringWithUTF8String:argv[2]], atoi(argv[3]));
        }
        bool bench_mode = false;
        NSString *dir = @"/tmp/x1e_coreml_models";
        for (int i = 1; i < argc; ++i) {
            if (strcmp(argv[i], "--bench") == 0) {
                bench_mode = true;
            } else {
                dir = [NSString stringWithUTF8String:argv[i]];
            }
        }
        print_sys_line("Before");

        NSArray *devs = [MLModel availableComputeDevices];
        printf("MLModel.availableComputeDevices count=%lu:\n", (unsigned long)devs.count);
        for (id d in devs) printf("  - %s\n", [[d description] UTF8String]);

        if (bench_mode) {
            int rc = 0;
            rc |= run_model_compare_all([dir stringByAppendingPathComponent:@"bench_resnet50_block.mlmodelc"],
                                        @"x", @[@1, @64, @56, @56], @"y", 2, 10, false);
            rc |= run_model_compare_all([dir stringByAppendingPathComponent:@"bench_mobilenetv3_block.mlmodelc"],
                                        @"x", @[@1, @32, @56, @56], @"y", 2, 10, false);
            rc |= run_model_compare_all([dir stringByAppendingPathComponent:@"bench_vit_b16_block.mlmodelc"],
                                        @"x", @[@1, @196, @768], @"y", 2, 10, false);
            rc |= run_model_compare_all([dir stringByAppendingPathComponent:@"bench_bert_base_layer.mlmodelc"],
                                        @"x", @[@1, @128, @768], @"y", 2, 10, false);
            rc |= run_model_compare_all([dir stringByAppendingPathComponent:@"bench_whisper_tiny_enc.mlmodelc"],
                                        @"x", @[@1, @256, @384], @"y", 2, 10, false);
            print_sys_line("After");
            return rc ? 1 : 0;
        }

        int rc1 = run_model_compare_all([dir stringByAppendingPathComponent:@"cnn_e2e.mlmodelc"],
                                        @"x", @[@1, @16, @32, @32], @"y", 2, 10, false);
        int rc2 = run_model_compare_all([dir stringByAppendingPathComponent:@"transformer_e2e.mlmodelc"],
                                        @"x", @[@1, @32, @64], @"y", 2, 10, false);

        NSString *sysModel = @"/System/Library/Frameworks/MusicUnderstanding.framework/Versions/A/Resources/KeyModel.mlmodelc";
        if ([[NSFileManager defaultManager] fileExistsAtPath:sysModel]) {
            MLModelConfiguration *cfg = [MLModelConfiguration new];
            cfg.computeUnits = MLComputeUnitsAll;
            NSError *err = nil;
            MLModel *km = [MLModel modelWithContentsOfURL:[NSURL fileURLWithPath:sysModel] configuration:cfg error:&err];
            printf("SYS_KEYMODEL_FALLBACK_LOAD ok=%d\n", km ? 1 : 0);
        }

        int rc3 = run_aneclient_50x_stress([dir stringByAppendingPathComponent:@"cnn_e2e.mlmodelc"]);
        int rc4 = run_aneclient_multiproc_stress(argv[0], [dir stringByAppendingPathComponent:@"cnn_e2e.mlmodelc"], 6, 20);
        print_sys_line("After");
        return (rc1 || rc2 || rc3 || rc4) ? 1 : 0;
    }
}
