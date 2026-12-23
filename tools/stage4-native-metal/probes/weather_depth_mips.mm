// Regression probe for Weather's VFX depth-mip texture path (2026-12-23).
// Exercises a mipmapped Depth32Float_Stencil8 TILE6_3 render target at 16x16 with 4 mips
// (matching Weather's failing newTextureWithDescriptor: descriptor), per-level render passes,
// a combined depth+stencil pass, and D32F / X32_Stencil8 plane views.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <stdio.h>

static int fail(const char *what) {
    printf("FAIL %s\n", what);
    return 1;
}

int main(void) {
    @autoreleasepool {
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (!dev) return fail("no Metal device");
        printf("DEVICE %s\n", [[dev name] UTF8String]);

        MTLTextureDescriptor *td =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float_Stencil8
                                                               width:16
                                                              height:16
                                                           mipmapped:YES];
        td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        td.storageMode = MTLStorageModePrivate;
        id<MTLTexture> tex = [dev newTextureWithDescriptor:td];
        printf("TEX %p mips=%lu\n", (__bridge void *)tex, (unsigned long)tex.mipmapLevelCount);
        if (!tex) return fail("depth/stencil mip texture creation");

        id<MTLTexture> dview = [tex newTextureViewWithPixelFormat:MTLPixelFormatDepth32Float];
        id<MTLTexture> sview = [tex newTextureViewWithPixelFormat:MTLPixelFormatX32_Stencil8];
        printf("VIEWS depth=%p stencil=%p\n", (__bridge void *)dview, (__bridge void *)sview);
        if (!dview || !sview) return fail("D32F/X32S plane view creation");

        id<MTLCommandQueue> q = [dev newCommandQueue];
        if (!q) return fail("command queue");
        for (NSUInteger level = 0; level < tex.mipmapLevelCount; ++level) {
            MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
            rp.depthAttachment.texture = tex;
            rp.depthAttachment.level = level;
            rp.depthAttachment.loadAction = MTLLoadActionClear;
            rp.depthAttachment.clearDepth = 1.0;
            rp.depthAttachment.storeAction = MTLStoreActionDontCare;
            rp.stencilAttachment.texture = tex;
            rp.stencilAttachment.level = level;
            rp.stencilAttachment.loadAction = MTLLoadActionClear;
            rp.stencilAttachment.clearStencil = 0;
            rp.stencilAttachment.storeAction = MTLStoreActionDontCare;
            id<MTLCommandBuffer> cb = [q commandBuffer];
            id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
            if (!enc) return fail("render encoder at mip level");
            [enc endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            if (cb.status != MTLCommandBufferStatusCompleted) {
                printf("LEVEL %lu status=%ld err=%s\n", (unsigned long)level, (long)cb.status,
                       cb.error ? [[cb.error description] UTF8String] : "none");
                return fail("command buffer at mip level");
            }
            printf("LEVEL %lu ok\n", (unsigned long)level);
        }
        printf("PASS weather_depth_mips\n");
    }
    return 0;
}
