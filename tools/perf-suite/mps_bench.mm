// SPDX-License-Identifier: MIT
// MPS & MPSGraph Compute Microbenchmark for Adreno X1-85 / Apple Silicon comparison
// Build on macOS:
//   clang++ -O2 -std=c++17 -fobjc-arc -framework Foundation -framework Metal -framework MetalPerformanceShaders -framework MetalPerformanceShadersGraph mps_bench.mm -o mps_bench

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <MetalPerformanceShaders/MetalPerformanceShaders.h>
#import <MetalPerformanceShadersGraph/MetalPerformanceShadersGraph.h>
#include <mach/mach_time.h>
#include <cstdio>
#include <vector>
#include <cmath>

static double now_ms() {
    static mach_timebase_info_data_t tb = {0, 0};
    if (tb.denom == 0) mach_timebase_info(&tb);
    return (double)mach_absolute_time() * (double)tb.numer / (double)tb.denom / 1e6;
}

static void logCaps(id<MTLDevice> dev) {
    printf("DEVICE: %s | unified=%d | maxThreads=(%lu,%lu,%lu) | tgMem=%zu\n",
           dev.name.UTF8String, dev.hasUnifiedMemory ? 1 : 0,
           (unsigned long)dev.maxThreadsPerThreadgroup.width,
           (unsigned long)dev.maxThreadsPerThreadgroup.height,
           (unsigned long)dev.maxThreadsPerThreadgroup.depth,
           dev.maxThreadgroupMemoryLength);
    printf("FAMILIES: Common3=%d Mac2=%d Metal3=%d Apple6=%d Apple7=%d Apple8=%d\n",
           [dev supportsFamily:MTLGPUFamilyCommon3],
           [dev supportsFamily:MTLGPUFamilyMac2],
           [dev supportsFamily:MTLGPUFamilyMetal3],
           [dev supportsFamily:MTLGPUFamilyApple6],
           [dev supportsFamily:MTLGPUFamilyApple7],
           [dev supportsFamily:MTLGPUFamilyApple8]);
}

static void benchMPSNDArrayMatMul(id<MTLDevice> dev, id<MTLCommandQueue> q,
                                  NSUInteger M, NSUInteger N, NSUInteger K,
                                  MPSDataType dt, const char *tag) {
    NSUInteger elemSz = (dt == MPSDataTypeFloat16) ? 2 : 4;
    MPSNDArrayDescriptor *dA = [MPSNDArrayDescriptor descriptorWithDataType:dt shape:@[@(M), @(K)]];
    MPSNDArrayDescriptor *dB = [MPSNDArrayDescriptor descriptorWithDataType:dt shape:@[@(K), @(N)]];
    MPSNDArrayDescriptor *dC = [MPSNDArrayDescriptor descriptorWithDataType:dt shape:@[@(M), @(N)]];
    MPSNDArray *A = [[MPSNDArray alloc] initWithDevice:dev descriptor:dA];
    MPSNDArray *B = [[MPSNDArray alloc] initWithDevice:dev descriptor:dB];
    MPSNDArray *C = [[MPSNDArray alloc] initWithDevice:dev descriptor:dC];

    if (dt == MPSDataTypeFloat32) {
        std::vector<float> va(M*K), vb(K*N);
        for (size_t i = 0; i < va.size(); i++) va[i] = (float)(i & 7) * 0.1f;
        for (size_t i = 0; i < vb.size(); i++) vb[i] = (float)((i+3) & 7) * 0.1f;
        [A writeBytes:va.data() strideBytes:nil];
        [B writeBytes:vb.data() strideBytes:nil];
    } else {
        std::vector<__fp16> va(M*K), vb(K*N);
        for (size_t i = 0; i < va.size(); i++) va[i] = (__fp16)((float)(i & 7) * 0.1f);
        for (size_t i = 0; i < vb.size(); i++) vb[i] = (__fp16)((float)((i+3) & 7) * 0.1f);
        [A writeBytes:va.data() strideBytes:nil];
        [B writeBytes:vb.data() strideBytes:nil];
    }
    (void)elemSz;

    MPSNDArrayMatrixMultiplication *mm =
        [[MPSNDArrayMatrixMultiplication alloc] initWithDevice:dev sourceCount:2];

    auto runOnce = [&]() {
        id<MTLCommandBuffer> cb = [q commandBuffer];
        [mm encodeToCommandBuffer:cb sourceArrays:@[A, B] destinationArray:C];
        [cb commit];
        [cb waitUntilCompleted];
        if (cb.error) {
            fprintf(stderr, "MPS MatMul %s error: %s\n", tag, cb.error.localizedDescription.UTF8String);
        }
    };
    runOnce(); // warmup

    const int reps = 10;
    double t0 = now_ms();
    id<MTLCommandBuffer> cb = [q commandBuffer];
    for (int r = 0; r < reps; r++) {
        [mm encodeToCommandBuffer:cb sourceArrays:@[A, B] destinationArray:C];
    }
    [cb commit];
    [cb waitUntilCompleted];
    double dt_ms = now_ms() - t0;
    double gflops = 2.0 * (double)M * (double)N * (double)K * reps / 1e9 / (dt_ms / 1000.0);

    float c0 = 0.0f;
    if (dt == MPSDataTypeFloat32) {
        std::vector<float> vc(M*N);
        [C readBytes:vc.data() strideBytes:nil];
        c0 = vc[0];
    } else {
        std::vector<__fp16> vc(M*N);
        [C readBytes:vc.data() strideBytes:nil];
        c0 = (float)vc[0];
    }
    printf("MPS_MATMUL_%s (%lux%lux%lu): %.2f GFLOPS (%.2f ms for %d reps, C[0]=%.2f)\n",
           tag, (unsigned long)M, (unsigned long)N, (unsigned long)K, gflops, dt_ms, reps, c0);
}

static void benchMPSGraphConv(id<MTLDevice> dev, id<MTLCommandQueue> q,
                              NSUInteger H, NSUInteger W, NSUInteger Cin, NSUInteger Cout,
                              NSUInteger groups, MPSDataType dt, const char *tag) {
    MPSGraph *graph = [MPSGraph new];
    MPSGraphTensor *x = [graph placeholderWithShape:@[@1, @(H), @(W), @(Cin)] dataType:dt name:@"x"];
    MPSGraphTensor *w = [graph placeholderWithShape:@[@3, @3, @(Cin / groups), @(Cout)] dataType:dt name:@"w"];
    MPSGraphConvolution2DOpDescriptor *desc =
        [MPSGraphConvolution2DOpDescriptor descriptorWithStrideInX:1 strideInY:1
                                                   dilationRateInX:1 dilationRateInY:1
                                                            groups:groups
                                                      paddingStyle:MPSGraphPaddingStyleTF_SAME
                                                        dataLayout:MPSGraphTensorNamedDataLayoutNHWC
                                                     weightsLayout:MPSGraphTensorNamedDataLayoutHWIO];
    MPSGraphTensor *y = [graph convolution2DWithSourceTensor:x weightsTensor:w descriptor:desc name:@"conv"];

    size_t xCount = H * W * Cin;
    size_t wCount = 9 * (Cin / groups) * Cout;
    NSData *xData = nil, *wData = nil;
    if (dt == MPSDataTypeFloat32) {
        std::vector<float> vx(xCount, 0.1f), vw(wCount, 0.05f);
        xData = [NSData dataWithBytes:vx.data() length:vx.size()*4];
        wData = [NSData dataWithBytes:vw.data() length:vw.size()*4];
    } else {
        std::vector<__fp16> vx(xCount, (__fp16)0.1f), vw(wCount, (__fp16)0.05f);
        xData = [NSData dataWithBytes:vx.data() length:vx.size()*2];
        wData = [NSData dataWithBytes:vw.data() length:vw.size()*2];
    }

    MPSNDArrayDescriptor *dx = [MPSNDArrayDescriptor descriptorWithDataType:dt shape:@[@1, @(H), @(W), @(Cin)]];
    MPSNDArrayDescriptor *dw = [MPSNDArrayDescriptor descriptorWithDataType:dt shape:@[@3, @3, @(Cin / groups), @(Cout)]];
    MPSNDArray *ax = [[MPSNDArray alloc] initWithDevice:dev descriptor:dx];
    MPSNDArray *aw = [[MPSNDArray alloc] initWithDevice:dev descriptor:dw];
    [ax writeBytes:(void*)xData.bytes strideBytes:nil];
    [aw writeBytes:(void*)wData.bytes strideBytes:nil];
    MPSGraphTensorData *tdX = [[MPSGraphTensorData alloc] initWithMPSNDArray:ax];
    MPSGraphTensorData *tdW = [[MPSGraphTensorData alloc] initWithMPSNDArray:aw];

    NSDictionary *feeds = @{x: tdX, w: tdW};
    // Warmup
    NSDictionary *res0 = [graph runWithMTLCommandQueue:q feeds:feeds targetTensors:@[y] targetOperations:nil];
    (void)res0;

    const int reps = 10;
    double t0 = now_ms();
    for (int r = 0; r < reps; r++) {
        @autoreleasepool {
            NSDictionary *res = [graph runWithMTLCommandQueue:q feeds:feeds targetTensors:@[y] targetOperations:nil];
            (void)res;
        }
    }
    double dt_ms = now_ms() - t0;
    double flops = 2.0 * (double)H * (double)W * 9.0 * (double)(Cin / groups) * (double)Cout * reps;
    printf("MPSGRAPH_%s (%lux%lu C=%lu->%lu g=%lu): %.2f GFLOPS (%.2f ms for %d reps)\n",
           tag, (unsigned long)H, (unsigned long)W, (unsigned long)Cin, (unsigned long)Cout,
           (unsigned long)groups, flops / 1e9 / (dt_ms / 1000.0), dt_ms, reps);
}

int main() {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (!dev) { fprintf(stderr, "No Metal device\n"); return 1; }
        logCaps(dev);
        id<MTLCommandQueue> q = [dev newCommandQueue];
        benchMPSNDArrayMatMul(dev, q, 1024, 1024, 1024, MPSDataTypeFloat32, "FP32");
        benchMPSNDArrayMatMul(dev, q, 1024, 1024, 1024, MPSDataTypeFloat16, "FP16");
        benchMPSGraphConv(dev, q, 256, 256, 64, 64, 1, MPSDataTypeFloat32, "CONV3X3_FP32");
        benchMPSGraphConv(dev, q, 256, 256, 64, 64, 1, MPSDataTypeFloat16, "CONV3X3_FP16");
        benchMPSGraphConv(dev, q, 256, 256, 64, 64, 64, MPSDataTypeFloat32, "DWCONV3X3_FP32");
        benchMPSGraphConv(dev, q, 256, 256, 64, 64, 64, MPSDataTypeFloat16, "DWCONV3X3_FP16");
    }
    return 0;
}
