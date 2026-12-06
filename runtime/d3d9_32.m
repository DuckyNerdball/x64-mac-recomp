#ifdef ELF64_ARCH32
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include "runtime32_common.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- 32-bit Direct3D 9 (d3d9.dll) -> Native Apple Metal backend ---- */

#define D3D9_MAX_BUFS    128
#define D3D9_MAX_TEXS    128
#define D3D9_MAX_SURFS   64
#define D3D9_MAX_SHADERS 128
#define D3D9_MAX_PSOS    64

#define D3DFVF_XYZ       0x002U
#define D3DFVF_XYZRHW    0x004U
#define D3DFVF_NORMAL    0x010U
#define D3DFVF_DIFFUSE   0x040U
#define D3DFVF_SPECULAR  0x080U
#define D3DFVF_TEXCOUNT_SHIFT 8U
#define D3DFVF_TEXCOUNT_MASK  0x0F00U

#define D3DTS_VIEW       2U
#define D3DTS_PROJECTION 3U
#define D3DTS_WORLD      256U

typedef struct {
    float pos[4];
    float color[4];
    float uv[2];
    float pad[2];
} D3D9MtlVert;

typedef struct {
    float mvp[16];
    float inv_vp[4]; /* (2/w, 2/h, is_rhw, has_tex) */
} D3D9MtlUniforms;

typedef struct {
    int      used;
    uint32_t size;
    uint32_t fvf;
    uint32_t fmt;
    uint32_t guest_va;
} D3D9Buf;

typedef struct {
    int                   used;
    int                   w, h;
    uint32_t              fmt;
    uint32_t              guest_va;
    __strong id<MTLTexture> mtl_tex;
    uint32_t              surf_obj;
} D3D9Tex;

typedef struct {
    int      used;
    int      w, h;
    uint32_t tex_id;     /* 0 = backbuffer */
    uint32_t guest_va;
} D3D9Surf;

typedef struct {
    int                     used;
    int                     is_ps;
    __strong id<MTLFunction> mtl_fn;
} D3D9Shader;

typedef struct {
    int                                 used;
    uint32_t                            vs_id;
    uint32_t                            ps_id;
    int                                 blend;
    __strong id<MTLRenderPipelineState> pso;
} D3D9PsoCache;

typedef struct {
    int                          ready;
    uint32_t                     hwnd;
    int                          w, h;
    uint32_t                     fvf;
    uint32_t                     stream0_vb;
    uint32_t                     stream0_off;
    uint32_t                     stream0_stride;
    uint32_t                     index_buf;
    uint32_t                     bound_tex0;
    uint32_t                     bound_vs;
    uint32_t                     bound_ps;
    uint32_t                     render_states[256];
    float                        vs_consts[256][4];
    float                        ps_consts[64][4];
    float                        mat_world[16];
    float                        mat_view[16];
    float                        mat_proj[16];
    uint32_t                     backbuf_surf_obj;
    uint32_t                    *readback_buf;
    __strong id<MTLDevice>              mtl_dev;
    __strong id<MTLCommandQueue>        mtl_q;
    __strong id<MTLTexture>             mtl_rt;
    __strong id<MTLFunction>            mtl_default_vs;
    __strong id<MTLFunction>            mtl_default_fs;
    __strong id<MTLRenderPipelineState> mtl_pso;
    __strong id<MTLRenderPipelineState> mtl_pso_blend;
    __strong id<MTLSamplerState>        mtl_samp;
} D3D9State;

static D3D9State    g_d3d9;
static D3D9Buf      g_d3d9_bufs[D3D9_MAX_BUFS];
static D3D9Tex      g_d3d9_texs[D3D9_MAX_TEXS];
static D3D9Surf     g_d3d9_surfs[D3D9_MAX_SURFS];
static D3D9Shader   g_d3d9_shaders[D3D9_MAX_SHADERS];
static D3D9PsoCache g_d3d9_psos[D3D9_MAX_PSOS];

static uint32_t g_vt_d3d9 = 0, g_vt_dev9 = 0, g_vt_buf9 = 0, g_vt_tex9 = 0, g_vt_surf9 = 0, g_vt_shd9 = 0;
static uint32_t g_d3d9_obj = 0, g_dev9_obj = 0;

static const char *k_d3d9_msl =
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct VIn {\n"
    "    float4 pos;\n"
    "    float4 color;\n"
    "    float2 uv;\n"
    "    float2 pad;\n"
    "};\n"
    "struct Uniforms {\n"
    "    float4x4 mvp;\n"
    "    float4   info;\n"
    "};\n"
    "struct VOut {\n"
    "    float4 pos [[position]];\n"
    "    float4 color;\n"
    "    float2 uv;\n"
    "};\n"
    "vertex VOut d3d9_vs(uint vid [[vertex_id]],\n"
    "                    constant VIn *verts [[buffer(0)]],\n"
    "                    constant Uniforms &u [[buffer(1)]]) {\n"
    "    VIn v = verts[vid];\n"
    "    VOut o;\n"
    "    if (u.info.z > 0.5f) {\n"
    "        o.pos = float4(v.pos.x * u.info.x - 1.0f, 1.0f - v.pos.y * u.info.y, v.pos.z, 1.0f);\n"
    "    } else {\n"
    "        o.pos = u.mvp * float4(v.pos.xyz, 1.0f);\n"
    "    }\n"
    "    o.color = v.color;\n"
    "    o.uv = v.uv;\n"
    "    return o;\n"
    "}\n"
    "fragment float4 d3d9_fs(VOut in [[stage_in]],\n"
    "                        constant Uniforms &u [[buffer(1)]],\n"
    "                        texture2d<float> tex0 [[texture(0)]],\n"
    "                        sampler samp0 [[sampler(0)]]) {\n"
    "    float4 c = in.color;\n"
    "    if (u.info.w > 0.5f) c *= tex0.sample(samp0, in.uv);\n"
    "    return c;\n"
    "}\n";

static void mat4_identity(float *m) {
    memset(m, 0, 16 * sizeof(float));
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

static void mat4_mul(float *out, const float *a, const float *b) {
    float r[16];
    for (int row = 0; row < 4; row++) {
        for (int col = 0; col < 4; col++) {
            float s = 0.0f;
            for (int k = 0; k < 4; k++) s += a[row * 4 + k] * b[k * 4 + col];
            r[row * 4 + col] = s;
        }
    }
    memcpy(out, r, sizeof(r));
}

static void d3d9_ensure_metal(int w, int h) {
    if (w < 1) w = 640;
    if (h < 1) h = 480;
    @autoreleasepool {
        if (!g_d3d9.mtl_dev) {
            g_d3d9.mtl_dev = MTLCreateSystemDefaultDevice();
            if (!g_d3d9.mtl_dev) return;
            g_d3d9.mtl_q = [g_d3d9.mtl_dev newCommandQueue];
            NSError *err = nil;
            id<MTLLibrary> lib = [g_d3d9.mtl_dev newLibraryWithSource:[NSString stringWithUTF8String:k_d3d9_msl]
                                                              options:nil error:&err];
            if (lib) {
                g_d3d9.mtl_default_vs = [lib newFunctionWithName:@"d3d9_vs"];
                g_d3d9.mtl_default_fs = [lib newFunctionWithName:@"d3d9_fs"];
                MTLRenderPipelineDescriptor *pd = [[MTLRenderPipelineDescriptor alloc] init];
                pd.vertexFunction = g_d3d9.mtl_default_vs;
                pd.fragmentFunction = g_d3d9.mtl_default_fs;
                pd.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
                g_d3d9.mtl_pso = [g_d3d9.mtl_dev newRenderPipelineStateWithDescriptor:pd error:&err];
                pd.colorAttachments[0].blendingEnabled = YES;
                pd.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
                pd.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
                pd.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorOne;
                pd.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
                g_d3d9.mtl_pso_blend = [g_d3d9.mtl_dev newRenderPipelineStateWithDescriptor:pd error:&err];
            }
            MTLSamplerDescriptor *sd = [[MTLSamplerDescriptor alloc] init];
            sd.minFilter = MTLSamplerMinMagFilterLinear;
            sd.magFilter = MTLSamplerMinMagFilterLinear;
            sd.sAddressMode = MTLSamplerAddressModeRepeat;
            sd.tAddressMode = MTLSamplerAddressModeRepeat;
            g_d3d9.mtl_samp = [g_d3d9.mtl_dev newSamplerStateWithDescriptor:sd];
        }
        if (!g_d3d9.mtl_rt || g_d3d9.w != w || g_d3d9.h != h) {
            g_d3d9.w = w;
            g_d3d9.h = h;
            MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                          width:(NSUInteger)w
                                                                                         height:(NSUInteger)h
                                                                                      mipmapped:NO];
            td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
            td.storageMode = MTLStorageModeShared;
            g_d3d9.mtl_rt = [g_d3d9.mtl_dev newTextureWithDescriptor:td];
            free(g_d3d9.readback_buf);
            g_d3d9.readback_buf = (uint32_t *)calloc((size_t)w * (size_t)h, 4U);
        }
    }
}

static void d3d9_readback_rt(void) {
    if (!g_d3d9.mtl_rt || !g_d3d9.readback_buf) return;
    @autoreleasepool {
        [g_d3d9.mtl_rt getBytes:g_d3d9.readback_buf
                    bytesPerRow:(NSUInteger)g_d3d9.w * 4U
                     fromRegion:MTLRegionMake2D(0, 0, (NSUInteger)g_d3d9.w, (NSUInteger)g_d3d9.h)
                    mipmapLevel:0];
    }
}

/* ---- Generic COM helpers ---- */
static void d9_unk_QI(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t self = x86_arg(c, 0), ppv = x86_arg(c, 2); stdcall_clean(c, 3);
    if (ppv) W32(ppv, self);
    if (self) W32(self + 12U, R32(self + 12U) + 1U);
    c->rax = 0;
}
static void d9_unk_AddRef(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t self = x86_arg(c, 0); stdcall_clean(c, 1);
    uint32_t rc = self ? (R32(self + 12U) + 1U) : 1U;
    if (self) W32(self + 12U, rc);
    c->rax = rc;
}
static void d9_unk_Release(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t self = x86_arg(c, 0); stdcall_clean(c, 1);
    uint32_t rc = (self && R32(self + 12U) > 0U) ? (R32(self + 12U) - 1U) : 0U;
    if (self) W32(self + 12U, rc);
    c->rax = rc;
}
static void d9_ok_1(CPU64 *c, void *ud)  { (void)ud; stdcall_clean(c, 1); c->rax = 0; }
static void d9_ok_2(CPU64 *c, void *ud)  { (void)ud; stdcall_clean(c, 2); c->rax = 0; }
static void d9_ok_3(CPU64 *c, void *ud)  { (void)ud; stdcall_clean(c, 3); c->rax = 0; }
static void d9_ok_4(CPU64 *c, void *ud)  { (void)ud; stdcall_clean(c, 4); c->rax = 0; }
static void d9_ok_5(CPU64 *c, void *ud)  { (void)ud; stdcall_clean(c, 5); c->rax = 0; }
static void d9_ok_6(CPU64 *c, void *ud)  { (void)ud; stdcall_clean(c, 6); c->rax = 0; }
static void d9_ok_7(CPU64 *c, void *ud)  { (void)ud; stdcall_clean(c, 7); c->rax = 0; }
static void d9_ok_8(CPU64 *c, void *ud)  { (void)ud; stdcall_clean(c, 8); c->rax = 0; }
static void d9_ok_9(CPU64 *c, void *ud)  { (void)ud; stdcall_clean(c, 9); c->rax = 0; }
static void d9_ok_10(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 10); c->rax = 0; }

/* ---- IDirect3DVertexBuffer9 / IDirect3DIndexBuffer9 ---- */
static void d9b_Lock(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t self = x86_arg(c, 0), off = x86_arg(c, 1), ppb = x86_arg(c, 3);
    stdcall_clean(c, 5);
    uint32_t id = self ? R32(self + 4U) : 0;
    if (id >= 1U && id < D3D9_MAX_BUFS && g_d3d9_bufs[id].used && ppb) {
        W32(ppb, g_d3d9_bufs[id].guest_va + off);
        c->rax = 0;
        return;
    }
    c->rax = 0x80070057U;
}
static void d9b_GetDesc(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t self = x86_arg(c, 0), desc = x86_arg(c, 1); stdcall_clean(c, 2);
    uint32_t id = self ? R32(self + 4U) : 0;
    if (id >= 1U && id < D3D9_MAX_BUFS && g_d3d9_bufs[id].used && desc) {
        memset(RT_PTR(desc), 0, 32);
        W32(desc + 0, g_d3d9_bufs[id].fmt);
        W32(desc + 16, g_d3d9_bufs[id].size);
        W32(desc + 20, g_d3d9_bufs[id].fvf);
    }
    c->rax = 0;
}

/* ---- IDirect3DSurface9 / IDirect3DTexture9 ---- */
static uint32_t d9_alloc_surf(int w, int h, uint32_t tex_id) {
    for (int i = 1; i < D3D9_MAX_SURFS; i++) {
        if (!g_d3d9_surfs[i].used) {
            memset(&g_d3d9_surfs[i], 0, sizeof(g_d3d9_surfs[i]));
            g_d3d9_surfs[i].used = 1;
            g_d3d9_surfs[i].w = w;
            g_d3d9_surfs[i].h = h;
            g_d3d9_surfs[i].tex_id = tex_id;
            return com32_alloc_obj(g_vt_surf9, (uint32_t)i, 0xD905U);
        }
    }
    return 0;
}
static void d9s_GetDesc(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t self = x86_arg(c, 0), desc = x86_arg(c, 1); stdcall_clean(c, 2);
    uint32_t id = self ? R32(self + 4U) : 0;
    if (id >= 1U && id < D3D9_MAX_SURFS && g_d3d9_surfs[id].used && desc) {
        memset(RT_PTR(desc), 0, 32);
        W32(desc + 0, 21U /* D3DFMT_A8R8G8B8 */);
        W32(desc + 24, (uint32_t)g_d3d9_surfs[id].w);
        W32(desc + 28, (uint32_t)g_d3d9_surfs[id].h);
    }
    c->rax = 0;
}
static void d9s_LockRect(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t self = x86_arg(c, 0), lr = x86_arg(c, 1); stdcall_clean(c, 4);
    uint32_t id = self ? R32(self + 4U) : 0;
    if (id < 1U || id >= D3D9_MAX_SURFS || !g_d3d9_surfs[id].used || !lr) { c->rax = 0x80070057U; return; }
    D3D9Surf *sf = &g_d3d9_surfs[id];
    if (sf->tex_id >= 1U && sf->tex_id < D3D9_MAX_TEXS && g_d3d9_texs[sf->tex_id].used) {
        D3D9Tex *tx = &g_d3d9_texs[sf->tex_id];
        W32(lr + 0, (uint32_t)tx->w * 4U);
        W32(lr + 4, tx->guest_va);
    } else {
        if (!sf->guest_va) sf->guest_va = rt_alloc32((size_t)g_d3d9.w * (size_t)g_d3d9.h * 4U);
        d3d9_readback_rt();
        if (g_d3d9.readback_buf) memcpy(RT_PTR(sf->guest_va), g_d3d9.readback_buf, (size_t)g_d3d9.w * (size_t)g_d3d9.h * 4U);
        W32(lr + 0, (uint32_t)g_d3d9.w * 4U);
        W32(lr + 4, sf->guest_va);
    }
    c->rax = 0;
}
static void d9_upload_tex(D3D9Tex *tx) {
    if (!tx || !tx->used || !tx->guest_va || !g_d3d9.mtl_dev) return;
    @autoreleasepool {
        if (!tx->mtl_tex) {
            MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                          width:(NSUInteger)tx->w
                                                                                         height:(NSUInteger)tx->h
                                                                                      mipmapped:NO];
            td.usage = MTLTextureUsageShaderRead;
            td.storageMode = MTLStorageModeShared;
            tx->mtl_tex = [g_d3d9.mtl_dev newTextureWithDescriptor:td];
        }
        if (tx->mtl_tex) {
            [tx->mtl_tex replaceRegion:MTLRegionMake2D(0, 0, (NSUInteger)tx->w, (NSUInteger)tx->h)
                           mipmapLevel:0
                             withBytes:RT_PTR(tx->guest_va)
                           bytesPerRow:(NSUInteger)tx->w * 4U];
        }
    }
}
static void d9s_UnlockRect(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t self = x86_arg(c, 0); stdcall_clean(c, 1);
    uint32_t id = self ? R32(self + 4U) : 0;
    if (id >= 1U && id < D3D9_MAX_SURFS && g_d3d9_surfs[id].used && g_d3d9_surfs[id].tex_id) {
        d9_upload_tex(&g_d3d9_texs[g_d3d9_surfs[id].tex_id]);
    }
    c->rax = 0;
}
static void d9t_GetLevelDesc(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t self = x86_arg(c, 0), desc = x86_arg(c, 2); stdcall_clean(c, 3);
    uint32_t id = self ? R32(self + 4U) : 0;
    if (id >= 1U && id < D3D9_MAX_TEXS && g_d3d9_texs[id].used && desc) {
        memset(RT_PTR(desc), 0, 32);
        W32(desc + 0, g_d3d9_texs[id].fmt);
        W32(desc + 24, (uint32_t)g_d3d9_texs[id].w);
        W32(desc + 28, (uint32_t)g_d3d9_texs[id].h);
    }
    c->rax = 0;
}
static void d9t_GetSurfaceLevel(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t self = x86_arg(c, 0), out = x86_arg(c, 2); stdcall_clean(c, 3);
    uint32_t id = self ? R32(self + 4U) : 0;
    if (id >= 1U && id < D3D9_MAX_TEXS && g_d3d9_texs[id].used && out) {
        if (!g_d3d9_texs[id].surf_obj) {
            g_d3d9_texs[id].surf_obj = d9_alloc_surf(g_d3d9_texs[id].w, g_d3d9_texs[id].h, id);
        }
        W32(out, g_d3d9_texs[id].surf_obj);
        c->rax = 0;
        return;
    }
    c->rax = 0x80070057U;
}
static void d9t_LockRect(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t self = x86_arg(c, 0), lr = x86_arg(c, 2); stdcall_clean(c, 5);
    uint32_t id = self ? R32(self + 4U) : 0;
    if (id >= 1U && id < D3D9_MAX_TEXS && g_d3d9_texs[id].used && lr) {
        W32(lr + 0, (uint32_t)g_d3d9_texs[id].w * 4U);
        W32(lr + 4, g_d3d9_texs[id].guest_va);
        c->rax = 0;
        return;
    }
    c->rax = 0x80070057U;
}
static void d9t_UnlockRect(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t self = x86_arg(c, 0); stdcall_clean(c, 2);
    uint32_t id = self ? R32(self + 4U) : 0;
    if (id >= 1U && id < D3D9_MAX_TEXS && g_d3d9_texs[id].used) d9_upload_tex(&g_d3d9_texs[id]);
    c->rax = 0;
}

/* ---- IDirect3DDevice9 core rendering ---- */
static void d9_fill_caps(uint32_t caps_va) {
    if (!caps_va) return;
    memset(RT_PTR(caps_va), 0, 304);
    W32(caps_va + 0, 1U /* D3DDEVTYPE_HAL */);
    W32(caps_va + 88, 4096U /* MaxTextureWidth */);
    W32(caps_va + 92, 4096U /* MaxTextureHeight */);
    W32(caps_va + 148, 8U /* MaxSimultaneousTextures */);
    W32(caps_va + 172, 1048576U /* MaxPrimitiveCount */);
    W32(caps_va + 176, 1048576U /* MaxVertexIndex */);
    W32(caps_va + 184, 8U /* MaxStreams */);
    W32(caps_va + 196, 0xFFFE0300U /* VS 3.0 */);
    W32(caps_va + 200, 256U /* MaxVertexShaderConst */);
    W32(caps_va + 204, 0xFFFF0300U /* PS 3.0 */);
}

static void d9d_GetDirect3D(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 1); stdcall_clean(c, 2);
    if (out) W32(out, g_d3d9_obj);
    c->rax = 0;
}
static void d9d_GetDeviceCaps(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 1); stdcall_clean(c, 2);
    d9_fill_caps(out);
    c->rax = 0;
}
static void d9d_GetAvailableTextureMem(CPU64 *c, void *ud) {
    (void)ud; stdcall_clean(c, 1); c->rax = 512U * 1024U * 1024U;
}
static void d9d_GetDisplayMode(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 2); stdcall_clean(c, 3);
    if (out) { W32(out + 0, (uint32_t)g_d3d9.w); W32(out + 4, (uint32_t)g_d3d9.h); W32(out + 8, 60U); W32(out + 12, 22U); }
    c->rax = 0;
}
static void d9d_Reset(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t pp = x86_arg(c, 1); stdcall_clean(c, 2);
    int w = pp ? (int)R32(pp + 0) : g_d3d9.w;
    int h = pp ? (int)R32(pp + 4) : g_d3d9.h;
    if (w > 0 && h > 0) d3d9_ensure_metal(w, h);
    c->rax = 0;
}
static void d9d_Present(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t h_ov = x86_arg(c, 3); stdcall_clean(c, 5);
    d3d9_readback_rt();
    if (g_d3d9.readback_buf) {
        win32_ui32_present_argb(h_ov ? h_ov : g_d3d9.hwnd, g_d3d9.readback_buf, g_d3d9.w, g_d3d9.h, g_d3d9.w);
    }
    c->rax = 0;
}
static void d9d_GetBackBuffer(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 4); stdcall_clean(c, 5);
    if (!g_d3d9.backbuf_surf_obj) g_d3d9.backbuf_surf_obj = d9_alloc_surf(g_d3d9.w, g_d3d9.h, 0);
    if (out) W32(out, g_d3d9.backbuf_surf_obj);
    c->rax = 0;
}
static void d9d_GetRenderTarget(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 2); stdcall_clean(c, 3);
    if (!g_d3d9.backbuf_surf_obj) g_d3d9.backbuf_surf_obj = d9_alloc_surf(g_d3d9.w, g_d3d9.h, 0);
    if (out) W32(out, g_d3d9.backbuf_surf_obj);
    c->rax = 0;
}
static void d9d_CreateTexture(CPU64 *c, void *ud) {
    (void)ud;
    int w = (int)x86_arg(c, 1), h = (int)x86_arg(c, 2);
    uint32_t fmt = x86_arg(c, 5), out = x86_arg(c, 7);
    stdcall_clean(c, 9);
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    for (int i = 1; i < D3D9_MAX_TEXS; i++) {
        if (!g_d3d9_texs[i].used) {
            g_d3d9_texs[i].used = 1;
            g_d3d9_texs[i].w = w;
            g_d3d9_texs[i].h = h;
            g_d3d9_texs[i].fmt = fmt ? fmt : 21U;
            g_d3d9_texs[i].guest_va = rt_alloc32((size_t)w * (size_t)h * 4U);
            g_d3d9_texs[i].mtl_tex = nil;
            g_d3d9_texs[i].surf_obj = 0;
            if (out) W32(out, com32_alloc_obj(g_vt_tex9, (uint32_t)i, 0xD904U));
            c->rax = 0;
            return;
        }
    }
    c->rax = 0x8007000EU;
}
static void d9d_CreateBufferCommon(CPU64 *c, uint32_t len, uint32_t fvf, uint32_t fmt, uint32_t out) {
    if (len == 0) len = 64;
    for (int i = 1; i < D3D9_MAX_BUFS; i++) {
        if (!g_d3d9_bufs[i].used) {
            g_d3d9_bufs[i].used = 1;
            g_d3d9_bufs[i].size = len;
            g_d3d9_bufs[i].fvf = fvf;
            g_d3d9_bufs[i].fmt = fmt;
            g_d3d9_bufs[i].guest_va = rt_alloc32(len);
            if (out) W32(out, com32_alloc_obj(g_vt_buf9, (uint32_t)i, 0xD903U));
            c->rax = 0;
            return;
        }
    }
    c->rax = 0x8007000EU;
}
static void d9d_CreateVertexBuffer(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t len = x86_arg(c, 1), fvf = x86_arg(c, 3), out = x86_arg(c, 5);
    stdcall_clean(c, 7);
    d9d_CreateBufferCommon(c, len, fvf, 0, out);
}
static void d9d_CreateIndexBuffer(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t len = x86_arg(c, 1), fmt = x86_arg(c, 3), out = x86_arg(c, 5);
    stdcall_clean(c, 7);
    d9d_CreateBufferCommon(c, len, 0, fmt, out);
}
static void d9d_Clear(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t flags = x86_arg(c, 3), col = x86_arg(c, 4);
    stdcall_clean(c, 7);
    if ((flags & 1U /* D3DCLEAR_TARGET */) && g_d3d9.mtl_q && g_d3d9.mtl_rt) {
        double a = (double)((col >> 24) & 0xFFU) / 255.0;
        double r = (double)((col >> 16) & 0xFFU) / 255.0;
        double g = (double)((col >> 8) & 0xFFU) / 255.0;
        double b = (double)(col & 0xFFU) / 255.0;
        @autoreleasepool {
            id<MTLCommandBuffer> cb = [g_d3d9.mtl_q commandBuffer];
            MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
            rp.colorAttachments[0].texture = g_d3d9.mtl_rt;
            rp.colorAttachments[0].loadAction = MTLLoadActionClear;
            rp.colorAttachments[0].storeAction = MTLStoreActionStore;
            rp.colorAttachments[0].clearColor = MTLClearColorMake(r, g, b, a);
            id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
            [enc endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
        }
    }
    c->rax = 0;
}
static void d9d_SetTransform(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t st = x86_arg(c, 1), mp = x86_arg(c, 2); stdcall_clean(c, 3);
    if (mp) {
        if (st == D3DTS_WORLD) memcpy(g_d3d9.mat_world, RT_PTR(mp), 64);
        else if (st == D3DTS_VIEW) memcpy(g_d3d9.mat_view, RT_PTR(mp), 64);
        else if (st == D3DTS_PROJECTION) memcpy(g_d3d9.mat_proj, RT_PTR(mp), 64);
    }
    c->rax = 0;
}
static void d9d_SetRenderState(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t st = x86_arg(c, 1), val = x86_arg(c, 2); stdcall_clean(c, 3);
    if (st < 256U) g_d3d9.render_states[st] = val;
    c->rax = 0;
}
static void d9d_GetRenderState(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t st = x86_arg(c, 1), out = x86_arg(c, 2); stdcall_clean(c, 3);
    if (out) W32(out, (st < 256U) ? g_d3d9.render_states[st] : 0U);
    c->rax = 0;
}
static void d9d_SetTexture(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t stage = x86_arg(c, 1), tex_obj = x86_arg(c, 2); stdcall_clean(c, 3);
    if (stage == 0U) g_d3d9.bound_tex0 = tex_obj ? R32(tex_obj + 4U) : 0U;
    c->rax = 0;
}
static void d9d_SetFVF(CPU64 *c, void *ud) {
    (void)ud;
    g_d3d9.fvf = x86_arg(c, 1); stdcall_clean(c, 2);
    c->rax = 0;
}
static void d9d_GetFVF(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 1); stdcall_clean(c, 2);
    if (out) W32(out, g_d3d9.fvf);
    c->rax = 0;
}
static void d9d_SetStreamSource(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t stream = x86_arg(c, 1), vb = x86_arg(c, 2), off = x86_arg(c, 3), stride = x86_arg(c, 4);
    stdcall_clean(c, 5);
    if (stream == 0U) {
        g_d3d9.stream0_vb = vb ? R32(vb + 4U) : 0U;
        g_d3d9.stream0_off = off;
        g_d3d9.stream0_stride = stride;
    }
    c->rax = 0;
}
static void d9d_SetIndices(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t ib = x86_arg(c, 1); stdcall_clean(c, 2);
    g_d3d9.index_buf = ib ? R32(ib + 4U) : 0U;
    c->rax = 0;
}

static uint32_t d9_prim_vert_count(uint32_t ptype, uint32_t pcnt) {
    if (ptype == 1U /* POINTLIST */) return pcnt;
    if (ptype == 2U /* LINELIST */) return pcnt * 2U;
    if (ptype == 3U /* LINESTRIP */) return pcnt + 1U;
    if (ptype == 4U /* TRIANGLELIST */) return pcnt * 3U;
    if (ptype == 5U /* TRIANGLESTRIP */ || ptype == 6U /* TRIANGLEFAN */) return pcnt + 2U;
    return pcnt * 3U;
}

static void d9_unpack_vertex(const uint8_t *src, uint32_t fvf, D3D9MtlVert *out) {
    memset(out, 0, sizeof(*out));
    out->color[0] = out->color[1] = out->color[2] = out->color[3] = 1.0f;
    size_t off = 0;
    if (fvf & D3DFVF_XYZRHW) {
        memcpy(out->pos, src + off, 16);
        off += 16;
    } else {
        memcpy(out->pos, src + off, 12);
        out->pos[3] = 1.0f;
        off += 12;
    }
    if (fvf & D3DFVF_NORMAL) off += 12;
    if (fvf & D3DFVF_DIFFUSE) {
        uint32_t col = 0;
        memcpy(&col, src + off, 4);
        off += 4;
        out->color[0] = (float)((col >> 16) & 0xFFU) / 255.0f;
        out->color[1] = (float)((col >> 8) & 0xFFU) / 255.0f;
        out->color[2] = (float)(col & 0xFFU) / 255.0f;
        out->color[3] = (float)((col >> 24) & 0xFFU) / 255.0f;
    }
    if (fvf & D3DFVF_SPECULAR) off += 4;
    if ((fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT) {
        memcpy(out->uv, src + off, 8);
    }
}

/* ---- Native D3D9 SM 1.1 / 2.0 / 3.0 Bytecode -> Metal Shading Language (MSL) Compiler ---- */
static void d9_fmt_reg(char *buf, size_t cap, uint32_t tok, int is_ps, int is_dst) {
    uint32_t rnum = tok & 0x7FFU;
    uint32_t rtype = ((tok >> 28) & 0x7U) | ((tok >> 8) & 0x18U);
    const char *base = "r[0]";
    char tmp[32];
    switch (rtype) {
        case 0: snprintf(tmp, sizeof(tmp), "r[%u]", rnum & 31U); base = tmp; break;
        case 1: /* D3DSPR_INPUT */
            if (!is_ps) {
                if (rnum == 0) base = "in_v0";
                else if (rnum == 1) base = "in_v1";
                else base = "in_v2";
            } else {
                base = (rnum == 0) ? "in.color" : "float4(in.uv, 0.0f, 1.0f)";
            }
            break;
        case 2: snprintf(tmp, sizeof(tmp), "c[%u]", is_ps ? (rnum & 63U) : (rnum & 255U)); base = tmp; break;
        case 3: base = is_ps ? "float4(in.uv, 0.0f, 1.0f)" : "r[0]"; break;
        case 4: base = "oPos"; break;
        case 5: base = "oD0"; break;
        case 6: base = (rnum == 0 && !is_ps) ? "oT0" : "oD0"; break;
        case 8: base = "oC0"; break;
        default: base = "r[0]"; break;
    }
    if (is_dst) {
        uint32_t mask = (tok >> 16) & 0xFU;
        if (mask == 0 || mask == 0xFU) snprintf(buf, cap, "%s", base);
        else {
            char sw[6] = ".";
            int k = 1;
            if (mask & 1U) sw[k++] = 'x';
            if (mask & 2U) sw[k++] = 'y';
            if (mask & 4U) sw[k++] = 'z';
            if (mask & 8U) sw[k++] = 'w';
            sw[k] = '\0';
            snprintf(buf, cap, "%s%s", base, sw);
        }
        return;
    }
    static const char ch[4] = {'x', 'y', 'z', 'w'};
    uint32_t sw = (tok >> 16) & 0xFFU;
    uint32_t mod = (tok >> 24) & 0xFU;
    char sws[6];
    if (sw == 0xE4U) sws[0] = '\0';
    else {
        sws[0] = '.';
        sws[1] = ch[sw & 3U];
        sws[2] = ch[(sw >> 2) & 3U];
        sws[3] = ch[(sw >> 4) & 3U];
        sws[4] = ch[(sw >> 6) & 3U];
        sws[5] = '\0';
    }
    if (mod == 1U) snprintf(buf, cap, "(-(%s%s))", base, sws);
    else if (mod == 11U) snprintf(buf, cap, "abs(%s%s)", base, sws);
    else if (mod == 12U) snprintf(buf, cap, "(-abs(%s%s))", base, sws);
    else snprintf(buf, cap, "%s%s", base, sws);
}

static const char *d9_mask_swiz(uint32_t dst_tok) {
    uint32_t m = (dst_tok >> 16) & 0xFU;
    if (m == 0 || m == 0xFU) return "";
    static const char *const k_tbl[16] = {
        "", ".x", ".y", ".xy", ".z", ".xz", ".yz", ".xyz",
        ".w", ".xw", ".yw", ".xyw", ".zw", ".xzw", ".yzw", ""
    };
    return k_tbl[m];
}

static id<MTLFunction> d9_compile_bytecode(const uint32_t *bc, int expect_ps) {
    if (!bc || !g_d3d9.mtl_dev) return nil;
    uint32_t ver = bc[0];
    int is_ps = ((ver >> 16) == 0xFFFFU);
    int is_vs = ((ver >> 16) == 0xFFFEU);
    if (!is_ps && !is_vs) return nil;
    if (expect_ps != is_ps) return nil;

    size_t cap = 32768, pos = 0;
    char *src = (char *)malloc(cap);
    if (!src) return nil;
    #define EMIT(...) do { \
        if (pos + 256 < cap) pos += (size_t)snprintf(src + pos, cap - pos, __VA_ARGS__); \
    } while (0)

    EMIT("#include <metal_stdlib>\nusing namespace metal;\n"
         "struct VIn { float4 pos; float4 color; float2 uv; float2 pad; };\n"
         "struct Uniforms { float4x4 mvp; float4 info; };\n"
         "struct VOut { float4 pos [[position]]; float4 color; float2 uv; };\n");
    if (!is_ps) {
        EMIT("vertex VOut d3d9_user_vs(uint vid [[vertex_id]],\n"
             "                         constant VIn *verts [[buffer(0)]],\n"
             "                         constant Uniforms &u [[buffer(1)]],\n"
             "                         constant float4 *c [[buffer(2)]]) {\n"
             "    VIn v = verts[vid];\n"
             "    float4 r[32]; for (int i=0;i<32;i++) r[i]=float4(0.0f);\n"
             "    float4 in_v0 = float4(v.pos.xyz, 1.0f);\n"
             "    float4 in_v1 = v.color;\n"
             "    float4 in_v2 = float4(v.uv, 0.0f, 1.0f);\n"
             "    float4 oPos = float4(0.0f, 0.0f, 0.0f, 1.0f);\n"
             "    float4 oD0 = v.color;\n"
             "    float4 oT0 = float4(v.uv, 0.0f, 1.0f);\n");
    } else {
        EMIT("fragment float4 d3d9_user_fs(VOut in [[stage_in]],\n"
             "                             constant Uniforms &u [[buffer(1)]],\n"
             "                             constant float4 *c [[buffer(3)]],\n"
             "                             texture2d<float> tex0 [[texture(0)]],\n"
             "                             sampler samp0 [[sampler(0)]]) {\n"
             "    float4 r[32]; for (int i=0;i<32;i++) r[i]=float4(0.0f);\n"
             "    float4 oC0 = in.color;\n");
    }

    size_t idx = 1;
    for (int guard = 0; guard < 4096; guard++) {
        uint32_t tok = bc[idx++];
        uint32_t op = tok & 0xFFFFU;
        if (op == 0xFFFFU /* D3DSIO_END */) break;
        if (op == 0xFFFEU /* D3DSIO_COMMENT */) {
            idx += (tok >> 16) & 0x7FFFU;
            continue;
        }
        uint32_t nparam = (tok >> 24) & 0xFU;
        if (op == 81U /* D3DSIO_DEF */) {
            uint32_t dst = bc[idx++];
            float f[4];
            memcpy(f, &bc[idx], 16);
            idx += 4;
            uint32_t rnum = dst & 0x7FFU;
            if ((dst & 0x70000000U) == 0x20000000U) {
                /* Shader-embedded constant def c# */
                EMIT("    /* def c%u */ float4 def_c%u = float4(%.7gf, %.7gf, %.7gf, %.7gf);\n",
                     rnum, rnum, f[0], f[1], f[2], f[3]);
                (void)rnum;
            }
            continue;
        }
        if (op == 31U /* D3DSIO_DCL */) {
            idx += (nparam ? nparam : 2U);
            continue;
        }
        if (op == 0U /* NOP */) continue;
        if (nparam == 0 || nparam > 6U) break;
        uint32_t p[6] = {0};
        for (uint32_t k = 0; k < nparam; k++) p[k] = bc[idx++];
        char dst[64], s0[64] = "float4(0.0f)", s1[64] = "float4(0.0f)", s2[64] = "float4(0.0f)";
        d9_fmt_reg(dst, sizeof(dst), p[0], is_ps, 1);
        if (nparam > 1) d9_fmt_reg(s0, sizeof(s0), p[1], is_ps, 0);
        if (nparam > 2) d9_fmt_reg(s1, sizeof(s1), p[2], is_ps, 0);
        if (nparam > 3) d9_fmt_reg(s2, sizeof(s2), p[3], is_ps, 0);
        const char *ms = d9_mask_swiz(p[0]);
        int sat = ((p[0] >> 20) & 1U) != 0;
        char rhs[256] = "float4(0.0f)";
        switch (op) {
            case 1:  snprintf(rhs, sizeof(rhs), "(%s)", s0); break;
            case 2:  snprintf(rhs, sizeof(rhs), "((%s) + (%s))", s0, s1); break;
            case 3:  snprintf(rhs, sizeof(rhs), "((%s) - (%s))", s0, s1); break;
            case 4:  snprintf(rhs, sizeof(rhs), "((%s) * (%s) + (%s))", s0, s1, s2); break;
            case 5:  snprintf(rhs, sizeof(rhs), "((%s) * (%s))", s0, s1); break;
            case 6:  snprintf(rhs, sizeof(rhs), "(1.0f / (%s))", s0); break;
            case 7:  snprintf(rhs, sizeof(rhs), "rsqrt(%s)", s0); break;
            case 8:  snprintf(rhs, sizeof(rhs), "float4(dot((%s).xyz, (%s).xyz))", s0, s1); break;
            case 9:  snprintf(rhs, sizeof(rhs), "float4(dot((%s), (%s)))", s0, s1); break;
            case 10: snprintf(rhs, sizeof(rhs), "min((%s), (%s))", s0, s1); break;
            case 11: snprintf(rhs, sizeof(rhs), "max((%s), (%s))", s0, s1); break;
            case 12: snprintf(rhs, sizeof(rhs), "step((%s), (%s) - 1e-6f)", s0, s1); break;
            case 13: snprintf(rhs, sizeof(rhs), "step((%s), (%s))", s1, s0); break;
            case 18: snprintf(rhs, sizeof(rhs), "mix((%s), (%s), (%s))", s2, s1, s0); break;
            case 19: snprintf(rhs, sizeof(rhs), "fract(%s)", s0); break;
            case 35: snprintf(rhs, sizeof(rhs), "abs(%s)", s0); break;
            case 36: snprintf(rhs, sizeof(rhs), "float4(normalize((%s).xyz), 0.0f)", s0); break;
            case 66: snprintf(rhs, sizeof(rhs), "tex0.sample(samp0, (%s).xy)", s0); break;
            default: continue;
        }
        if (sat) EMIT("    { float4 _t = saturate(%s); %s = _t%s; }\n", rhs, dst, ms);
        else     EMIT("    { float4 _t = (%s); %s = _t%s; }\n", rhs, dst, ms);
    }

    if (!is_ps) {
        EMIT("    VOut o; o.pos = oPos; o.color = oD0; o.uv = oT0.xy; return o;\n}\n");
    } else {
        EMIT("    return oC0;\n}\n");
    }
    #undef EMIT

    id<MTLFunction> fn = nil;
    @autoreleasepool {
        NSError *err = nil;
        id<MTLLibrary> lib = [g_d3d9.mtl_dev newLibraryWithSource:[NSString stringWithUTF8String:src]
                                                          options:nil error:&err];
        if (lib) fn = [lib newFunctionWithName:(is_ps ? @"d3d9_user_fs" : @"d3d9_user_vs")];
    }
    free(src);
    return fn;
}

static id<MTLRenderPipelineState> d9_get_active_pso(void) {
    int blend = g_d3d9.render_states[27 /* D3DRS_ALPHABLENDENABLE */] != 0;
    if (!g_d3d9.bound_vs && !g_d3d9.bound_ps) {
        return (blend && g_d3d9.mtl_pso_blend) ? g_d3d9.mtl_pso_blend : g_d3d9.mtl_pso;
    }
    for (int i = 0; i < D3D9_MAX_PSOS; i++) {
        if (g_d3d9_psos[i].used && g_d3d9_psos[i].vs_id == g_d3d9.bound_vs &&
            g_d3d9_psos[i].ps_id == g_d3d9.bound_ps && g_d3d9_psos[i].blend == blend) {
            return g_d3d9_psos[i].pso;
        }
    }
    id<MTLFunction> vfn = (g_d3d9.bound_vs && g_d3d9.bound_vs < D3D9_MAX_SHADERS && g_d3d9_shaders[g_d3d9.bound_vs].mtl_fn)
                          ? g_d3d9_shaders[g_d3d9.bound_vs].mtl_fn : g_d3d9.mtl_default_vs;
    id<MTLFunction> ffn = (g_d3d9.bound_ps && g_d3d9.bound_ps < D3D9_MAX_SHADERS && g_d3d9_shaders[g_d3d9.bound_ps].mtl_fn)
                          ? g_d3d9_shaders[g_d3d9.bound_ps].mtl_fn : g_d3d9.mtl_default_fs;
    if (!vfn || !ffn) return g_d3d9.mtl_pso;
    @autoreleasepool {
        NSError *err = nil;
        MTLRenderPipelineDescriptor *pd = [[MTLRenderPipelineDescriptor alloc] init];
        pd.vertexFunction = vfn;
        pd.fragmentFunction = ffn;
        pd.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        if (blend) {
            pd.colorAttachments[0].blendingEnabled = YES;
            pd.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
            pd.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
            pd.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorOne;
            pd.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
        }
        id<MTLRenderPipelineState> pso = [g_d3d9.mtl_dev newRenderPipelineStateWithDescriptor:pd error:&err];
        if (!pso) return g_d3d9.mtl_pso;
        for (int i = 0; i < D3D9_MAX_PSOS; i++) {
            if (!g_d3d9_psos[i].used) {
                g_d3d9_psos[i].used = 1;
                g_d3d9_psos[i].vs_id = g_d3d9.bound_vs;
                g_d3d9_psos[i].ps_id = g_d3d9.bound_ps;
                g_d3d9_psos[i].blend = blend;
                g_d3d9_psos[i].pso = pso;
                break;
            }
        }
        return pso;
    }
}

static void d9d_CreateShaderCommon(CPU64 *c, int is_ps) {
    uint32_t fn_va = x86_arg(c, 1), out = x86_arg(c, 2);
    stdcall_clean(c, 3);
    if (!fn_va || !out) { c->rax = 0x80070057U; return; }
    for (int i = 1; i < D3D9_MAX_SHADERS; i++) {
        if (!g_d3d9_shaders[i].used) {
            g_d3d9_shaders[i].used = 1;
            g_d3d9_shaders[i].is_ps = is_ps;
            g_d3d9_shaders[i].mtl_fn = d9_compile_bytecode((const uint32_t *)RT_PTR(fn_va), is_ps);
            W32(out, com32_alloc_obj(g_vt_shd9, (uint32_t)i, is_ps ? 0xD907U : 0xD906U));
            c->rax = 0;
            return;
        }
    }
    c->rax = 0x8007000EU;
}
static void d9d_CreateVertexShader(CPU64 *c, void *ud) { (void)ud; d9d_CreateShaderCommon(c, 0); }
static void d9d_CreatePixelShader(CPU64 *c, void *ud)  { (void)ud; d9d_CreateShaderCommon(c, 1); }
static void d9d_SetVertexShader(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t sh = x86_arg(c, 1); stdcall_clean(c, 2);
    g_d3d9.bound_vs = sh ? R32(sh + 4U) : 0U;
    c->rax = 0;
}
static void d9d_GetVertexShader(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 1); stdcall_clean(c, 2);
    if (out) W32(out, 0);
    c->rax = 0;
}
static void d9d_SetPixelShader(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t sh = x86_arg(c, 1); stdcall_clean(c, 2);
    g_d3d9.bound_ps = sh ? R32(sh + 4U) : 0U;
    c->rax = 0;
}
static void d9d_GetPixelShader(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 1); stdcall_clean(c, 2);
    if (out) W32(out, 0);
    c->rax = 0;
}
static void d9d_SetVSConstF(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t start = x86_arg(c, 1), data = x86_arg(c, 2), cnt = x86_arg(c, 3);
    stdcall_clean(c, 4);
    if (data && start < 256U) {
        if (start + cnt > 256U) cnt = 256U - start;
        memcpy(g_d3d9.vs_consts[start], RT_PTR(data), cnt * 16U);
    }
    c->rax = 0;
}
static void d9d_GetVSConstF(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t start = x86_arg(c, 1), data = x86_arg(c, 2), cnt = x86_arg(c, 3);
    stdcall_clean(c, 4);
    if (data && start < 256U) {
        if (start + cnt > 256U) cnt = 256U - start;
        memcpy(RT_PTR(data), g_d3d9.vs_consts[start], cnt * 16U);
    }
    c->rax = 0;
}
static void d9d_SetPSConstF(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t start = x86_arg(c, 1), data = x86_arg(c, 2), cnt = x86_arg(c, 3);
    stdcall_clean(c, 4);
    if (data && start < 64U) {
        if (start + cnt > 64U) cnt = 64U - start;
        memcpy(g_d3d9.ps_consts[start], RT_PTR(data), cnt * 16U);
    }
    c->rax = 0;
}
static void d9d_GetPSConstF(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t start = x86_arg(c, 1), data = x86_arg(c, 2), cnt = x86_arg(c, 3);
    stdcall_clean(c, 4);
    if (data && start < 64U) {
        if (start + cnt > 64U) cnt = 64U - start;
        memcpy(RT_PTR(data), g_d3d9.ps_consts[start], cnt * 16U);
    }
    c->rax = 0;
}

static void d9_submit_draw(uint32_t ptype, uint32_t pcnt, const uint8_t *vbase, uint32_t stride,
                           const uint8_t *idx_ptr, int idx_32, int base_v) {
    if (!g_d3d9.mtl_q || !g_d3d9.mtl_rt || !g_d3d9.mtl_pso || !vbase || stride == 0 || pcnt == 0) return;
    uint32_t nverts = d9_prim_vert_count(ptype, pcnt);
    if (nverts == 0 || nverts > 65536U) return;
    D3D9MtlVert *verts = (D3D9MtlVert *)calloc(nverts, sizeof(D3D9MtlVert));
    if (!verts) return;
    for (uint32_t i = 0; i < nverts; i++) {
        uint32_t vi = i;
        if (idx_ptr) {
            if (idx_32) { uint32_t v32 = 0; memcpy(&v32, idx_ptr + i * 4U, 4); vi = (uint32_t)((int)v32 + base_v); }
            else        { uint16_t v16 = 0; memcpy(&v16, idx_ptr + i * 2U, 2); vi = (uint32_t)((int)v16 + base_v); }
        } else {
            vi = (uint32_t)((int)i + base_v);
        }
        d9_unpack_vertex(vbase + (size_t)vi * (size_t)stride, g_d3d9.fvf, &verts[i]);
    }

    D3D9MtlUniforms u;
    float wv[16];
    mat4_mul(wv, g_d3d9.mat_world, g_d3d9.mat_view);
    mat4_mul(u.mvp, wv, g_d3d9.mat_proj);
    u.inv_vp[0] = 2.0f / (float)g_d3d9.w;
    u.inv_vp[1] = 2.0f / (float)g_d3d9.h;
    u.inv_vp[2] = (g_d3d9.fvf & D3DFVF_XYZRHW) ? 1.0f : 0.0f;
    id<MTLTexture> tex = nil;
    if (g_d3d9.bound_tex0 >= 1U && g_d3d9.bound_tex0 < D3D9_MAX_TEXS && g_d3d9_texs[g_d3d9.bound_tex0].used) {
        tex = g_d3d9_texs[g_d3d9.bound_tex0].mtl_tex;
    }
    u.inv_vp[3] = tex ? 1.0f : 0.0f;

    MTLPrimitiveType mt = MTLPrimitiveTypeTriangle;
    if (ptype == 1U) mt = MTLPrimitiveTypePoint;
    else if (ptype == 2U) mt = MTLPrimitiveTypeLine;
    else if (ptype == 3U) mt = MTLPrimitiveTypeLineStrip;
    else if (ptype == 5U) mt = MTLPrimitiveTypeTriangleStrip;

    @autoreleasepool {
        id<MTLCommandBuffer> cb = [g_d3d9.mtl_q commandBuffer];
        MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
        rp.colorAttachments[0].texture = g_d3d9.mtl_rt;
        rp.colorAttachments[0].loadAction = MTLLoadActionLoad;
        rp.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
        id<MTLRenderPipelineState> pso = d9_get_active_pso();
        [enc setRenderPipelineState:pso];
        id<MTLBuffer> vbuf = [g_d3d9.mtl_dev newBufferWithBytes:verts
                                                         length:nverts * sizeof(D3D9MtlVert)
                                                        options:MTLResourceStorageModeShared];
        [enc setVertexBuffer:vbuf offset:0 atIndex:0];
        [enc setVertexBytes:&u length:sizeof(u) atIndex:1];
        [enc setVertexBytes:g_d3d9.vs_consts length:sizeof(g_d3d9.vs_consts) atIndex:2];
        [enc setFragmentBytes:&u length:sizeof(u) atIndex:1];
        [enc setFragmentBytes:g_d3d9.ps_consts length:sizeof(g_d3d9.ps_consts) atIndex:3];
        if (tex) [enc setFragmentTexture:tex atIndex:0];
        if (g_d3d9.mtl_samp) [enc setFragmentSamplerState:g_d3d9.mtl_samp atIndex:0];
        [enc drawPrimitives:mt vertexStart:0 vertexCount:nverts];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
    }
    free(verts);
}

static void d9d_DrawPrimitive(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t pt = x86_arg(c, 1), start = x86_arg(c, 2), cnt = x86_arg(c, 3);
    stdcall_clean(c, 4);
    uint32_t id = g_d3d9.stream0_vb;
    if (id >= 1U && id < D3D9_MAX_BUFS && g_d3d9_bufs[id].used) {
        const uint8_t *base = (const uint8_t *)RT_PTR(g_d3d9_bufs[id].guest_va + g_d3d9.stream0_off);
        d9_submit_draw(pt, cnt, base, g_d3d9.stream0_stride, NULL, 0, (int)start);
    }
    c->rax = 0;
}
static void d9d_DrawIndexedPrimitive(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t pt = x86_arg(c, 1); int base_v = (int)(int32_t)x86_arg(c, 2);
    uint32_t start_i = x86_arg(c, 5), cnt = x86_arg(c, 6);
    stdcall_clean(c, 7);
    uint32_t vbid = g_d3d9.stream0_vb, ibid = g_d3d9.index_buf;
    if (vbid >= 1U && vbid < D3D9_MAX_BUFS && g_d3d9_bufs[vbid].used &&
        ibid >= 1U && ibid < D3D9_MAX_BUFS && g_d3d9_bufs[ibid].used) {
        int is32 = (g_d3d9_bufs[ibid].fmt == 102U /* D3DFMT_INDEX32 */);
        const uint8_t *vb = (const uint8_t *)RT_PTR(g_d3d9_bufs[vbid].guest_va + g_d3d9.stream0_off);
        const uint8_t *ib = (const uint8_t *)RT_PTR(g_d3d9_bufs[ibid].guest_va) + start_i * (is32 ? 4U : 2U);
        d9_submit_draw(pt, cnt, vb, g_d3d9.stream0_stride, ib, is32, base_v);
    }
    c->rax = 0;
}
static void d9d_DrawPrimitiveUP(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t pt = x86_arg(c, 1), cnt = x86_arg(c, 2), vptr = x86_arg(c, 3), stride = x86_arg(c, 4);
    stdcall_clean(c, 5);
    if (vptr) d9_submit_draw(pt, cnt, (const uint8_t *)RT_PTR(vptr), stride, NULL, 0, 0);
    c->rax = 0;
}
static void d9d_DrawIndexedPrimitiveUP(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t pt = x86_arg(c, 1), cnt = x86_arg(c, 4), iptr = x86_arg(c, 5), ifmt = x86_arg(c, 6);
    uint32_t vptr = x86_arg(c, 7), stride = x86_arg(c, 8);
    stdcall_clean(c, 9);
    if (vptr && iptr) {
        d9_submit_draw(pt, cnt, (const uint8_t *)RT_PTR(vptr), stride,
                       (const uint8_t *)RT_PTR(iptr), ifmt == 102U, 0);
    }
    c->rax = 0;
}

/* ---- IDirect3D9 ---- */
static void d9_GetAdapterCount(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 1); c->rax = 1; }
static void d9_GetAdapterIdentifier(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 3); stdcall_clean(c, 4);
    if (out) {
        memset(RT_PTR(out), 0, 1088);
        @autoreleasepool {
            id<MTLDevice> dev = g_d3d9.mtl_dev ? g_d3d9.mtl_dev : MTLCreateSystemDefaultDevice();
            const char *gpu = (dev && dev.name) ? [dev.name UTF8String] : "Apple Metal GPU";
            snprintf((char *)RT_PTR(out + 0), 512, "d3d9_metal");
            snprintf((char *)RT_PTR(out + 512), 512, "%s", gpu);
            snprintf((char *)RT_PTR(out + 1024), 32, "\\\\.\\DISPLAY1");
        }
    }
    c->rax = 0;
}
static void d9_GetAdapterModeCount(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 3); c->rax = 1; }
static void d9_EnumAdapterModes(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 4); stdcall_clean(c, 5);
    if (out) { W32(out + 0, 1280U); W32(out + 4, 720U); W32(out + 8, 60U); W32(out + 12, 22U); }
    c->rax = 0;
}
static void d9_GetAdapterDisplayMode(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 2); stdcall_clean(c, 3);
    if (out) { W32(out + 0, 1280U); W32(out + 4, 720U); W32(out + 8, 60U); W32(out + 12, 22U); }
    c->rax = 0;
}
static void d9_GetDeviceCaps(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 3); stdcall_clean(c, 4);
    d9_fill_caps(out);
    c->rax = 0;
}
static void d9_GetAdapterMonitor(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 2); c->rax = 1; }
static void d9_CreateDevice(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t hwnd = x86_arg(c, 3), pp = x86_arg(c, 5), out = x86_arg(c, 6);
    stdcall_clean(c, 7);
    int w = pp ? (int)R32(pp + 0) : 0;
    int h = pp ? (int)R32(pp + 4) : 0;
    uint32_t pp_hwnd = pp ? R32(pp + 24) : 0;
    uint32_t use_hwnd = pp_hwnd ? pp_hwnd : hwnd;
    if (w <= 0 || h <= 0) win32_ui32_get_client_size(use_hwnd, &w, &h);
    g_d3d9.hwnd = use_hwnd;
    mat4_identity(g_d3d9.mat_world);
    mat4_identity(g_d3d9.mat_view);
    mat4_identity(g_d3d9.mat_proj);
    d3d9_ensure_metal(w, h);
    g_d3d9.ready = 1;
    if (!g_dev9_obj) g_dev9_obj = com32_alloc_obj(g_vt_dev9, 1U, 0xD902U);
    if (out) W32(out, g_dev9_obj);
    c->rax = 0;
}

static void d3d9_init_vtables(void) {
    if (g_vt_d3d9) return;
    static const RTShimFn d9_fns[17] = {
        d9_unk_QI, d9_unk_AddRef, d9_unk_Release,
        d9_ok_2, d9_GetAdapterCount, d9_GetAdapterIdentifier, d9_GetAdapterModeCount,
        d9_EnumAdapterModes, d9_GetAdapterDisplayMode, d9_ok_6, d9_ok_7,
        d9_ok_7, d9_ok_6, d9_ok_5, d9_GetDeviceCaps, d9_GetAdapterMonitor, d9_CreateDevice
    };
    static const RTShimFn dev_fns[119] = {
        d9_unk_QI, d9_unk_AddRef, d9_unk_Release,           /* 0..2 */
        d9_ok_1, d9d_GetAvailableTextureMem, d9_ok_1,       /* 3..5 */
        d9d_GetDirect3D, d9d_GetDeviceCaps, d9d_GetDisplayMode, /* 6..8 */
        d9_ok_2, d9_ok_4, d9_ok_4, d9_ok_2,                 /* 9..12 */
        d9_ok_3, d9_ok_3, d9_ok_1, d9d_Reset, d9d_Present,  /* 13..17 */
        d9d_GetBackBuffer, d9_ok_3, d9_ok_2, d9_ok_4, d9_ok_3, /* 18..22 */
        d9d_CreateTexture, d9_ok_10, d9_ok_8,               /* 23..25 */
        d9d_CreateVertexBuffer, d9d_CreateIndexBuffer,      /* 26..27 */
        d9_ok_9, d9_ok_9, d9_ok_5, d9_ok_3, d9_ok_3, d9_ok_3, /* 28..33 */
        d9_ok_6, d9_ok_4, d9_ok_7, d9_ok_3, d9d_GetRenderTarget, d9_ok_2, d9_ok_2, /* 34..40 */
        d9_ok_1, d9_ok_1, d9d_Clear,                        /* 41..43 */
        d9d_SetTransform, d9_ok_3, d9_ok_3, d9_ok_2, d9_ok_2, /* 44..48 */
        d9_ok_2, d9_ok_2, d9_ok_3, d9_ok_3, d9_ok_3, d9_ok_3, d9_ok_3, d9_ok_3, /* 49..56 */
        d9d_SetRenderState, d9d_GetRenderState,             /* 57..58 */
        d9_ok_3, d9_ok_1, d9_ok_2, d9_ok_2, d9_ok_2, d9_ok_3, d9d_SetTexture, /* 59..65 */
        d9_ok_4, d9_ok_4, d9_ok_4, d9_ok_4, d9_ok_2,        /* 66..70 */
        d9_ok_3, d9_ok_3, d9_ok_2, d9_ok_2, d9_ok_2, d9_ok_2, /* 71..76 */
        d9_ok_2, d9_ok_1, d9_ok_2, d9_ok_1,                 /* 77..80 */
        d9d_DrawPrimitive, d9d_DrawIndexedPrimitive,        /* 81..82 */
        d9d_DrawPrimitiveUP, d9d_DrawIndexedPrimitiveUP,    /* 83..84 */
        d9_ok_7, d9_ok_3, d9_ok_2, d9_ok_2, d9d_SetFVF, d9d_GetFVF, /* 85..90 */
        d9d_CreateVertexShader, d9d_SetVertexShader, d9d_GetVertexShader, /* 91..93 */
        d9d_SetVSConstF, d9d_GetVSConstF, d9_ok_4, d9_ok_4, d9_ok_4, d9_ok_4, /* 94..99 */
        d9d_SetStreamSource, d9_ok_5, d9_ok_3, d9_ok_3, d9d_SetIndices, d9_ok_2, /* 100..105 */
        d9d_CreatePixelShader, d9d_SetPixelShader, d9d_GetPixelShader, d9d_SetPSConstF, d9d_GetPSConstF, d9_ok_4, d9_ok_4, d9_ok_4, d9_ok_4, /* 106..114 */
        d9_ok_4, d9_ok_4, d9_ok_2, d9_ok_3                  /* 115..118 */
    };
    static const RTShimFn buf_fns[14] = {
        d9_unk_QI, d9_unk_AddRef, d9_unk_Release,
        d9_ok_2, d9_ok_5, d9_ok_4, d9_ok_2, d9_ok_2, d9_ok_1, d9_ok_1, d9_ok_1,
        d9b_Lock, d9_ok_1, d9b_GetDesc
    };
    static const RTShimFn tex_fns[22] = {
        d9_unk_QI, d9_unk_AddRef, d9_unk_Release,
        d9_ok_2, d9_ok_5, d9_ok_4, d9_ok_2, d9_ok_2, d9_ok_1, d9_ok_1, d9_ok_1,
        d9_ok_2, d9_ok_1, d9_ok_1, d9_ok_2, d9_ok_1, d9_ok_1,
        d9t_GetLevelDesc, d9t_GetSurfaceLevel, d9t_LockRect, d9t_UnlockRect, d9_ok_2
    };
    static const RTShimFn surf_fns[17] = {
        d9_unk_QI, d9_unk_AddRef, d9_unk_Release,
        d9_ok_2, d9_ok_5, d9_ok_4, d9_ok_2, d9_ok_2, d9_ok_1, d9_ok_1, d9_ok_1,
        d9_ok_3, d9s_GetDesc, d9s_LockRect, d9s_UnlockRect, d9_ok_2, d9_ok_2
    };
    static const RTShimFn shd_fns[5] = {
        d9_unk_QI, d9_unk_AddRef, d9_unk_Release, d9_ok_2, d9_ok_3
    };
    g_vt_d3d9  = com32_build_vtable("IDirect3D9", d9_fns, 17);
    g_vt_dev9  = com32_build_vtable("IDirect3DDevice9", dev_fns, 119);
    g_vt_buf9  = com32_build_vtable("IDirect3DBuffer9", buf_fns, 14);
    g_vt_tex9  = com32_build_vtable("IDirect3DTexture9", tex_fns, 22);
    g_vt_surf9 = com32_build_vtable("IDirect3DSurface9", surf_fns, 17);
    g_vt_shd9  = com32_build_vtable("IDirect3DShader9", shd_fns, 5);
}

static void s32_Direct3DCreate9(CPU64 *c, void *ud) {
    (void)ud;
    stdcall_clean(c, 1);
    d3d9_init_vtables();
    if (!g_d3d9_obj) g_d3d9_obj = com32_alloc_obj(g_vt_d3d9, 1U, 0xD901U);
    c->rax = g_d3d9_obj;
}
static void s32_Direct3DCreate9Ex(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 1); stdcall_clean(c, 2);
    d3d9_init_vtables();
    if (!g_d3d9_obj) g_d3d9_obj = com32_alloc_obj(g_vt_d3d9, 1U, 0xD901U);
    if (out) W32(out, g_d3d9_obj);
    c->rax = 0;
}

static const Shim32Entry k_d3d9_32_shims[] = {
    {"Direct3DCreate9", s32_Direct3DCreate9},
    {"Direct3DCreate9Ex", s32_Direct3DCreate9Ex},
};

void rt_register_d3d9_32(void) {
    rt_register_table32(k_d3d9_32_shims, sizeof(k_d3d9_32_shims) / sizeof(k_d3d9_32_shims[0]));
}
#endif
