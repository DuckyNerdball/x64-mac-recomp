#ifdef ELF64_ARCH32
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include "runtime32_common.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- 32-bit Direct3D 9 (d3d9.dll) -> Native Apple Metal backend ---- */

#define D3D9_MAX_BUFS    2048
#define D3D9_MAX_TEXS    4096
#define D3D9_MAX_SURFS   4096
#define D3D9_MAX_SHADERS 4096
#define D3D9_MAX_PSOS    1024
#define D3D9_MAX_VDECLS  256
#define D3D9_MAX_STAGES  16
#define D3D9_MAX_MRTS    4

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
    float normal[4];
    float color[4];
    float uv[4]; /* xy = uv0, zw = uv1 */
} D3D9MtlVert;

typedef struct {
    uint16_t stream;
    uint16_t offset;
    uint8_t  type;
    uint8_t  method;
    uint8_t  usage;
    uint8_t  usage_idx;
} D3D9VertElem;

typedef struct {
    int          used;
    int          count;
    D3D9VertElem elems[16];
} D3D9VDecl;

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
    int                     used;
    int                     w, h;
    uint32_t                fmt;
    uint32_t                usage;
    uint32_t                guest_va;
    __strong id<MTLTexture> mtl_tex;
    uint32_t                surf_obj;
} D3D9Tex;

typedef struct {
    int      used;
    int      w, h;
    uint32_t tex_id;     /* 0 = backbuffer */
    uint32_t guest_va;
} D3D9Surf;

typedef struct {
    int                      used;
    int                      is_ps;
    int                      mrt_count;
    __strong id<MTLFunction> mtl_fn;
} D3D9Shader;

typedef struct {
    int                                 used;
    uint32_t                            vs_id;
    uint32_t                            ps_id;
    int                                 blend;
    uint32_t                            src_blend;
    uint32_t                            dst_blend;
    int                                 has_depth;
    int                                 mrt_count;
    __strong id<MTLRenderPipelineState> pso;
} D3D9PsoCache;

typedef struct {
    int                          ready;
    uint32_t                     hwnd;
    int                          w, h;
    uint32_t                     fvf;
    uint32_t                     bound_vdecl;
    uint32_t                     stream0_vb;
    uint32_t                     stream0_off;
    uint32_t                     stream0_stride;
    uint32_t                     index_buf;
    uint32_t                     bound_tex[D3D9_MAX_STAGES];
    uint32_t                     rt_surf[D3D9_MAX_MRTS]; /* surf_id, 0 = backbuffer for [0], none for [1..3] */
    uint32_t                     bound_vs;
    uint32_t                     bound_ps;
    uint32_t                     render_states[256];
    float                        vs_consts[256][4];
    float                        ps_consts[256][4];
    float                        mat_world[16];
    float                        mat_view[16];
    float                        mat_proj[16];
    int                          vp_set;
    uint32_t                     vp_x, vp_y, vp_w, vp_h;
    float                        vp_minz, vp_maxz;
    int                          scissor_set;
    int32_t                      sc_l, sc_t, sc_r, sc_b;
    uint32_t                     backbuf_surf_obj;
    uint32_t                     ds_surf_obj;
    uint32_t                     bound_ds_surf_obj;
    uint32_t                    *readback_buf;
    __strong id<MTLDevice>              mtl_dev;
    __strong id<MTLCommandQueue>        mtl_q;
    __strong id<MTLTexture>             mtl_rt;
    __strong id<MTLTexture>             mtl_depth;
    __strong id<MTLTexture>             mtl_dummy_tex;
    __strong id<MTLDepthStencilState>   mtl_dss_off;
    __strong id<MTLDepthStencilState>   mtl_dss_on;
    __strong id<MTLDepthStencilState>   mtl_dss_ro;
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
static D3D9VDecl    g_d3d9_vdecls[D3D9_MAX_VDECLS];

static uint32_t g_vt_d3d9 = 0, g_vt_dev9 = 0, g_vt_buf9 = 0, g_vt_tex9 = 0, g_vt_cube9 = 0, g_vt_surf9 = 0, g_vt_shd9 = 0, g_vt_vdecl9 = 0, g_vt_query9 = 0, g_vt_swap9 = 0, g_vt_sb9 = 0;
static uint32_t g_d3d9_obj = 0, g_dev9_obj = 0, g_swap9_obj = 0;

static const char *k_d3d9_msl =
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct VIn {\n"
    "    float4 pos;\n"
    "    float4 normal;\n"
    "    float4 color;\n"
    "    float4 uv;\n"
    "};\n"
    "struct Uniforms {\n"
    "    float4x4 mvp;\n"
    "    float4   info;\n"
    "};\n"
    "struct VOut {\n"
    "    float4 pos [[position]];\n"
    "    float4 color;\n"
    "    float4 uv;\n"
    "    float4 normal;\n"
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
    "    o.normal = v.normal;\n"
    "    return o;\n"
    "}\n"
    "fragment float4 d3d9_fs(VOut in [[stage_in]],\n"
    "                        constant Uniforms &u [[buffer(1)]],\n"
    "                        texture2d<float> tex0 [[texture(0)]],\n"
    "                        sampler samp0 [[sampler(0)]]) {\n"
    "    float4 c = in.color;\n"
    "    if (u.info.w > 0.5f) c *= tex0.sample(samp0, in.uv.xy);\n"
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

static MTLPixelFormat d9_fmt_to_mtl(uint32_t fmt) {
    switch (fmt) {
        case 0x31545844U: return MTLPixelFormatBC1_RGBA; /* DXT1 */
        case 0x33545844U: return MTLPixelFormatBC2_RGBA; /* DXT3 */
        case 0x35545844U: return MTLPixelFormatBC3_RGBA; /* DXT5 */
        case 113U:        return MTLPixelFormatRGBA16Float; /* A16B16G16R16F */
        case 114U:        return MTLPixelFormatR32Float;    /* R32F */
        case 116U:        return MTLPixelFormatRGBA32Float; /* A32B32G32R32F */
        default:          return MTLPixelFormatBGRA8Unorm;
    }
}
static int d9_fmt_is_bc(uint32_t fmt) {
    return fmt == 0x31545844U || fmt == 0x33545844U || fmt == 0x35545844U;
}
static size_t d9_row_pitch(uint32_t fmt, int w) {
    if (w < 1) w = 1;
    if (fmt == 0x31545844U) return (size_t)((w + 3) / 4) * 8U;
    if (fmt == 0x33545844U || fmt == 0x35545844U) return (size_t)((w + 3) / 4) * 16U;
    if (fmt == 113U) return (size_t)w * 8U;
    if (fmt == 116U) return (size_t)w * 16U;
    return (size_t)w * 4U;
}
static size_t d9_tex_bytes(uint32_t fmt, int w, int h) {
    if (h < 1) h = 1;
    size_t rows = d9_fmt_is_bc(fmt) ? (size_t)((h + 3) / 4) : (size_t)h;
    return d9_row_pitch(fmt, w) * rows;
}
static MTLBlendFactor d9_blend_to_mtl(uint32_t b, MTLBlendFactor def) {
    switch (b) {
        case 1U: return MTLBlendFactorZero;
        case 2U: return MTLBlendFactorOne;
        case 3U: return MTLBlendFactorSourceColor;
        case 4U: return MTLBlendFactorOneMinusSourceColor;
        case 5U: return MTLBlendFactorSourceAlpha;
        case 6U: return MTLBlendFactorOneMinusSourceAlpha;
        case 7U: return MTLBlendFactorDestinationAlpha;
        case 8U: return MTLBlendFactorOneMinusDestinationAlpha;
        case 9U: return MTLBlendFactorDestinationColor;
        case 10U: return MTLBlendFactorOneMinusDestinationColor;
        default: return def;
    }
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
                pd.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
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

            MTLDepthStencilDescriptor *dsd = [[MTLDepthStencilDescriptor alloc] init];
            dsd.depthCompareFunction = MTLCompareFunctionAlways;
            dsd.depthWriteEnabled = NO;
            g_d3d9.mtl_dss_off = [g_d3d9.mtl_dev newDepthStencilStateWithDescriptor:dsd];
            dsd.depthCompareFunction = MTLCompareFunctionLessEqual;
            dsd.depthWriteEnabled = YES;
            g_d3d9.mtl_dss_on = [g_d3d9.mtl_dev newDepthStencilStateWithDescriptor:dsd];
            dsd.depthWriteEnabled = NO;
            g_d3d9.mtl_dss_ro = [g_d3d9.mtl_dev newDepthStencilStateWithDescriptor:dsd];

            MTLTextureDescriptor *dt = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                          width:1 height:1 mipmapped:NO];
            dt.usage = MTLTextureUsageShaderRead;
            dt.storageMode = MTLStorageModeShared;
            g_d3d9.mtl_dummy_tex = [g_d3d9.mtl_dev newTextureWithDescriptor:dt];
            uint32_t white = 0xFFFFFFFFU;
            [g_d3d9.mtl_dummy_tex replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:&white bytesPerRow:4];
            g_d3d9.render_states[14 /* D3DRS_ZWRITEENABLE */] = 1U;
            g_d3d9.render_states[19 /* D3DRS_SRCBLEND */] = 5U;
            g_d3d9.render_states[20 /* D3DRS_DESTBLEND */] = 6U;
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
            MTLTextureDescriptor *zd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float
                                                                                          width:(NSUInteger)w
                                                                                         height:(NSUInteger)h
                                                                                      mipmapped:NO];
            zd.usage = MTLTextureUsageRenderTarget;
            zd.storageMode = MTLStorageModePrivate;
            g_d3d9.mtl_depth = [g_d3d9.mtl_dev newTextureWithDescriptor:zd];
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
static void d9_ensure_tex_mtl(D3D9Tex *tx) {
    if (!tx || !tx->used || !g_d3d9.mtl_dev || tx->mtl_tex) return;
    @autoreleasepool {
        MTLPixelFormat pf = d9_fmt_to_mtl(tx->fmt);
        MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pf
                                                                                      width:(NSUInteger)tx->w
                                                                                     height:(NSUInteger)tx->h
                                                                                  mipmapped:NO];
        td.usage = MTLTextureUsageShaderRead | (d9_fmt_is_bc(tx->fmt) ? 0 : MTLTextureUsageRenderTarget);
        td.storageMode = MTLStorageModeShared;
        tx->mtl_tex = [g_d3d9.mtl_dev newTextureWithDescriptor:td];
    }
}
static void d9s_LockRect(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t self = x86_arg(c, 0), lr = x86_arg(c, 1); stdcall_clean(c, 4);
    uint32_t id = self ? R32(self + 4U) : 0;
    if (id < 1U || id >= D3D9_MAX_SURFS || !g_d3d9_surfs[id].used || !lr) { c->rax = 0x80070057U; return; }
    D3D9Surf *sf = &g_d3d9_surfs[id];
    if (sf->tex_id >= 1U && sf->tex_id < D3D9_MAX_TEXS && g_d3d9_texs[sf->tex_id].used) {
        D3D9Tex *tx = &g_d3d9_texs[sf->tex_id];
        size_t pitch = d9_row_pitch(tx->fmt, tx->w);
        if (tx->mtl_tex && (tx->usage & 1U /* D3DUSAGE_RENDERTARGET */) && !d9_fmt_is_bc(tx->fmt)) {
            @autoreleasepool {
                [tx->mtl_tex getBytes:RT_PTR(tx->guest_va)
                          bytesPerRow:pitch
                           fromRegion:MTLRegionMake2D(0, 0, (NSUInteger)tx->w, (NSUInteger)tx->h)
                          mipmapLevel:0];
            }
        }
        W32(lr + 0, (uint32_t)pitch);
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
    d9_ensure_tex_mtl(tx);
    @autoreleasepool {
        if (tx->mtl_tex) {
            [tx->mtl_tex replaceRegion:MTLRegionMake2D(0, 0, (NSUInteger)tx->w, (NSUInteger)tx->h)
                           mipmapLevel:0
                             withBytes:RT_PTR(tx->guest_va)
                           bytesPerRow:d9_row_pitch(tx->fmt, tx->w)];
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
        W32(lr + 0, (uint32_t)d9_row_pitch(g_d3d9_texs[id].fmt, g_d3d9_texs[id].w));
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
static uint32_t g_d3d9_present_count = 0, g_d3d9_draw_count = 0, g_d3d9_clear_count = 0, g_d3d9_last_clear = 0;
static void d9d_Present(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t h_ov = x86_arg(c, 3); stdcall_clean(c, 5);
    g_d3d9_present_count++;
    d3d9_readback_rt();
    if (g_d3d9.readback_buf) {
        win32_ui32_present_argb(h_ov ? h_ov : g_d3d9.hwnd, g_d3d9.readback_buf, g_d3d9.w, g_d3d9.h, g_d3d9.w);
        const char *dump = getenv("ELF64_D3D9_DUMP");
        if (dump && dump[0] && (g_d3d9_present_count == 1 || g_d3d9_present_count == 10 || g_d3d9_present_count == 30)) {
            FILE *fp = fopen(dump, "wb");
            if (fp) {
                fprintf(fp, "P6\n%d %d\n255\n", g_d3d9.w, g_d3d9.h);
                for (int i = 0; i < g_d3d9.w * g_d3d9.h; i++) {
                    uint32_t px = g_d3d9.readback_buf[i];
                    uint8_t rgb[3] = { (uint8_t)((px >> 16) & 0xFF), (uint8_t)((px >> 8) & 0xFF), (uint8_t)(px & 0xFF) };
                    fwrite(rgb, 1, 3, fp);
                }
                fclose(fp);
            }
        }
    }
    if (getenv("ELF64_D3D9_TRACE") && (g_d3d9_present_count <= 5 || (g_d3d9_present_count % 30) == 0)) {
        fprintf(stderr, "[D3D9-Metal] Present #%u (%dx%d) draws=%u clears=%u last_clear=0x%08x vs=%u ps=%u rt0=%u\n",
                g_d3d9_present_count, g_d3d9.w, g_d3d9.h, g_d3d9_draw_count, g_d3d9_clear_count, g_d3d9_last_clear,
                g_d3d9.bound_vs, g_d3d9.bound_ps, g_d3d9.rt_surf[0]);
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
static id<MTLTexture> d9_get_rt_tex(int idx) {
    if (idx < 0 || idx >= D3D9_MAX_MRTS) return nil;
    uint32_t sid = g_d3d9.rt_surf[idx];
    if (sid == 0U) return (idx == 0) ? g_d3d9.mtl_rt : nil;
    if (sid < D3D9_MAX_SURFS && g_d3d9_surfs[sid].used) {
        uint32_t tid = g_d3d9_surfs[sid].tex_id;
        if (tid == 0U) return g_d3d9.mtl_rt;
        if (tid < D3D9_MAX_TEXS && g_d3d9_texs[tid].used) {
            d9_ensure_tex_mtl(&g_d3d9_texs[tid]);
            return g_d3d9_texs[tid].mtl_tex;
        }
    }
    return (idx == 0) ? g_d3d9.mtl_rt : nil;
}
static void d9d_SetRenderTarget(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t idx = x86_arg(c, 1), surf_obj = x86_arg(c, 2); stdcall_clean(c, 3);
    if (idx < D3D9_MAX_MRTS) {
        g_d3d9.rt_surf[idx] = surf_obj ? R32(surf_obj + 4U) : 0U;
    }
    c->rax = 0;
}
static void d9d_GetRenderTarget(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t idx = x86_arg(c, 1), out = x86_arg(c, 2); stdcall_clean(c, 3);
    if (!g_d3d9.backbuf_surf_obj) g_d3d9.backbuf_surf_obj = d9_alloc_surf(g_d3d9.w, g_d3d9.h, 0);
    if (out) {
        uint32_t sid = (idx < D3D9_MAX_MRTS) ? g_d3d9.rt_surf[idx] : 0U;
        if (sid && sid < D3D9_MAX_SURFS && g_d3d9_surfs[sid].used && g_d3d9_surfs[sid].tex_id) {
            W32(out, g_d3d9_texs[g_d3d9_surfs[sid].tex_id].surf_obj);
        } else {
            W32(out, (idx == 0) ? g_d3d9.backbuf_surf_obj : 0U);
        }
    }
    c->rax = 0;
}
static void d9d_SetDepthStencilSurface(CPU64 *c, void *ud) {
    (void)ud;
    g_d3d9.bound_ds_surf_obj = x86_arg(c, 1); stdcall_clean(c, 2);
    c->rax = 0;
}
static void d9d_GetDepthStencilSurface(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 1); stdcall_clean(c, 2);
    if (!g_d3d9.ds_surf_obj) g_d3d9.ds_surf_obj = d9_alloc_surf(g_d3d9.w, g_d3d9.h, 0);
    if (!g_d3d9.bound_ds_surf_obj) g_d3d9.bound_ds_surf_obj = g_d3d9.ds_surf_obj;
    if (out) W32(out, g_d3d9.bound_ds_surf_obj);
    c->rax = 0;
}
static void d9d_CreateDepthStencilSurface(CPU64 *c, void *ud) {
    (void)ud;
    int w = (int)x86_arg(c, 1), h = (int)x86_arg(c, 2);
    uint32_t out = x86_arg(c, 7); stdcall_clean(c, 9);
    if (out) W32(out, d9_alloc_surf(w > 0 ? w : 1, h > 0 ? h : 1, 0));
    c->rax = 0;
}
static void d9d_CreateOffscreenPlainSurface(CPU64 *c, void *ud) {
    (void)ud;
    int w = (int)x86_arg(c, 1), h = (int)x86_arg(c, 2);
    uint32_t out = x86_arg(c, 5); stdcall_clean(c, 7);
    if (out) W32(out, d9_alloc_surf(w > 0 ? w : 1, h > 0 ? h : 1, 0));
    c->rax = 0;
}
static void d9_res_GetDevice(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 1); stdcall_clean(c, 2);
    if (out) W32(out, g_dev9_obj);
    c->rax = 0;
}
static void d9q_GetType(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t self = x86_arg(c, 0); stdcall_clean(c, 1);
    c->rax = self ? R32(self + 4U) : 8U;
}
static void d9q_GetDataSize(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 1); c->rax = 4U; }
static void d9q_GetData(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t p = x86_arg(c, 1), sz = x86_arg(c, 2); stdcall_clean(c, 4);
    if (p && sz >= 4U) W32(p, 1U);
    else if (p && sz >= 1U) W8(p, 1U);
    c->rax = 0; /* S_OK */
}
static void d9d_CreateQuery(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t qtype = x86_arg(c, 1), out = x86_arg(c, 2); stdcall_clean(c, 3);
    if (out) W32(out, com32_alloc_obj(g_vt_query9, qtype, 0xD908U));
    c->rax = 0;
}
static void d9d_CreateStateBlock(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 2); stdcall_clean(c, 3);
    if (out) W32(out, com32_alloc_obj(g_vt_sb9, 0U, 0xD909U));
    c->rax = 0;
}
static void d9sc_Present(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t h_ov = x86_arg(c, 3); stdcall_clean(c, 6);
    d3d9_readback_rt();
    if (g_d3d9.readback_buf)
        win32_ui32_present_argb(h_ov ? h_ov : g_d3d9.hwnd, g_d3d9.readback_buf, g_d3d9.w, g_d3d9.h, g_d3d9.w);
    c->rax = 0;
}
static void d9sc_GetBackBuffer(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 3); stdcall_clean(c, 4);
    if (!g_d3d9.backbuf_surf_obj) g_d3d9.backbuf_surf_obj = d9_alloc_surf(g_d3d9.w, g_d3d9.h, 0);
    if (out) W32(out, g_d3d9.backbuf_surf_obj);
    c->rax = 0;
}
static void d9d_GetSwapChain(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 2); stdcall_clean(c, 3);
    if (!g_swap9_obj) g_swap9_obj = com32_alloc_obj(g_vt_swap9, 0U, 0xD90AU);
    if (out) W32(out, g_swap9_obj);
    c->rax = 0;
}
static void d9cube_GetCubeMapSurface(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t self = x86_arg(c, 0), out = x86_arg(c, 3); stdcall_clean(c, 4);
    uint32_t id = self ? R32(self + 4U) : 0U;
    if (id && id < D3D9_MAX_TEXS && g_d3d9_texs[id].used) {
        if (!g_d3d9_texs[id].surf_obj)
            g_d3d9_texs[id].surf_obj = d9_alloc_surf(g_d3d9_texs[id].w, g_d3d9_texs[id].h, id);
        if (out) W32(out, g_d3d9_texs[id].surf_obj);
        c->rax = 0; return;
    }
    if (out) W32(out, d9_alloc_surf(64, 64, 0));
    c->rax = 0;
}
static void d9cube_LockRect(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t self = x86_arg(c, 0), out = x86_arg(c, 3); stdcall_clean(c, 6);
    uint32_t id = self ? R32(self + 4U) : 0U;
    if (id && id < D3D9_MAX_TEXS && g_d3d9_texs[id].used && out) {
        W32(out + 0, (uint32_t)(g_d3d9_texs[id].w * 4));
        W32(out + 4, g_d3d9_texs[id].guest_va);
    }
    c->rax = 0;
}
static void d9d_CreateCubeTexture(CPU64 *c, void *ud) {
    (void)ud;
    int edge = (int)x86_arg(c, 1);
    uint32_t usage = x86_arg(c, 3), fmt = x86_arg(c, 4), out = x86_arg(c, 6);
    stdcall_clean(c, 8);
    if (edge < 1) edge = 1;
    for (int i = 1; i < D3D9_MAX_TEXS; i++) {
        if (!g_d3d9_texs[i].used) {
            g_d3d9_texs[i].used = 1; g_d3d9_texs[i].w = edge; g_d3d9_texs[i].h = edge;
            g_d3d9_texs[i].fmt = fmt ? fmt : 21U; g_d3d9_texs[i].usage = usage;
            g_d3d9_texs[i].guest_va = rt_alloc32((size_t)edge * (size_t)edge * 4U);
            g_d3d9_texs[i].mtl_tex = nil; g_d3d9_texs[i].surf_obj = 0;
            if (out) W32(out, com32_alloc_obj(g_vt_cube9, (uint32_t)i, 0xD904U));
            c->rax = 0; return;
        }
    }
    if (out) W32(out, 0);
    c->rax = 0x8007000EU;
}
static void d9d_CreateVolumeTexture(CPU64 *c, void *ud) {
    (void)ud;
    int w = (int)x86_arg(c, 1), h = (int)x86_arg(c, 2);
    uint32_t usage = x86_arg(c, 5), fmt = x86_arg(c, 6), out = x86_arg(c, 8);
    stdcall_clean(c, 10);
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    for (int i = 1; i < D3D9_MAX_TEXS; i++) {
        if (!g_d3d9_texs[i].used) {
            g_d3d9_texs[i].used = 1; g_d3d9_texs[i].w = w; g_d3d9_texs[i].h = h;
            g_d3d9_texs[i].fmt = fmt ? fmt : 21U; g_d3d9_texs[i].usage = usage;
            g_d3d9_texs[i].guest_va = rt_alloc32((size_t)w * (size_t)h * 4U);
            g_d3d9_texs[i].mtl_tex = nil; g_d3d9_texs[i].surf_obj = 0;
            if (out) W32(out, com32_alloc_obj(g_vt_tex9, (uint32_t)i, 0xD904U));
            c->rax = 0; return;
        }
    }
    if (out) W32(out, 0);
    c->rax = 0x8007000EU;
}
static void d9d_CreateRenderTarget(CPU64 *c, void *ud) {
    (void)ud;
    int w = (int)x86_arg(c, 1), h = (int)x86_arg(c, 2);
    uint32_t fmt = x86_arg(c, 3), out = x86_arg(c, 7);
    stdcall_clean(c, 9);
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    for (int i = 1; i < D3D9_MAX_TEXS; i++) {
        if (!g_d3d9_texs[i].used) {
            g_d3d9_texs[i].used = 1;
            g_d3d9_texs[i].w = w; g_d3d9_texs[i].h = h;
            g_d3d9_texs[i].fmt = fmt ? fmt : 21U;
            g_d3d9_texs[i].usage = 1U;
            g_d3d9_texs[i].guest_va = rt_alloc32(d9_tex_bytes(g_d3d9_texs[i].fmt, w, h));
            g_d3d9_texs[i].mtl_tex = nil;
            d9_ensure_tex_mtl(&g_d3d9_texs[i]);
            g_d3d9_texs[i].surf_obj = d9_alloc_surf(w, h, (uint32_t)i);
            if (out) W32(out, g_d3d9_texs[i].surf_obj);
            c->rax = 0;
            return;
        }
    }
    c->rax = 0x8007000EU;
}
static void d9d_CreateTexture(CPU64 *c, void *ud) {
    (void)ud;
    int w = (int)x86_arg(c, 1), h = (int)x86_arg(c, 2);
    uint32_t usage = x86_arg(c, 4), fmt = x86_arg(c, 5), out = x86_arg(c, 7);
    stdcall_clean(c, 9);
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    for (int i = 1; i < D3D9_MAX_TEXS; i++) {
        if (!g_d3d9_texs[i].used) {
            g_d3d9_texs[i].used = 1;
            g_d3d9_texs[i].w = w;
            g_d3d9_texs[i].h = h;
            g_d3d9_texs[i].fmt = fmt ? fmt : 21U;
            g_d3d9_texs[i].usage = usage;
            g_d3d9_texs[i].guest_va = rt_alloc32(d9_tex_bytes(g_d3d9_texs[i].fmt, w, h));
            g_d3d9_texs[i].mtl_tex = nil;
            g_d3d9_texs[i].surf_obj = 0;
            if (usage & 1U) d9_ensure_tex_mtl(&g_d3d9_texs[i]);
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
    uint32_t flags = x86_arg(c, 3), col = x86_arg(c, 4), z_bits = x86_arg(c, 5);
    stdcall_clean(c, 7);
    g_d3d9_clear_count++; g_d3d9_last_clear = col;
    float zval = 1.0f;
    memcpy(&zval, &z_bits, 4);
    id<MTLTexture> rt0 = d9_get_rt_tex(0);
    if (g_d3d9.mtl_q && rt0 && (flags & 3U)) {
        double a = (double)((col >> 24) & 0xFFU) / 255.0;
        double r = (double)((col >> 16) & 0xFFU) / 255.0;
        double g = (double)((col >> 8) & 0xFFU) / 255.0;
        double b = (double)(col & 0xFFU) / 255.0;
        @autoreleasepool {
            id<MTLCommandBuffer> cb = [g_d3d9.mtl_q commandBuffer];
            MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
            for (int i = 0; i < D3D9_MAX_MRTS; i++) {
                id<MTLTexture> rti = d9_get_rt_tex(i);
                if (!rti) continue;
                rp.colorAttachments[(NSUInteger)i].texture = rti;
                rp.colorAttachments[(NSUInteger)i].loadAction = (flags & 1U) ? MTLLoadActionClear : MTLLoadActionLoad;
                rp.colorAttachments[(NSUInteger)i].storeAction = MTLStoreActionStore;
                rp.colorAttachments[(NSUInteger)i].clearColor = MTLClearColorMake(r, g, b, a);
            }
            if ((flags & 2U /* D3DCLEAR_ZBUFFER */) && g_d3d9.mtl_depth &&
                g_d3d9.mtl_depth.width == rt0.width && g_d3d9.mtl_depth.height == rt0.height) {
                rp.depthAttachment.texture = g_d3d9.mtl_depth;
                rp.depthAttachment.loadAction = MTLLoadActionClear;
                rp.depthAttachment.storeAction = MTLStoreActionStore;
                rp.depthAttachment.clearDepth = (double)zval;
            }
            id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
            [enc endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
        }
    }
    c->rax = 0;
}
static void d9d_SetViewport(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t vp = x86_arg(c, 1); stdcall_clean(c, 2);
    if (vp) {
        g_d3d9.vp_set = 1;
        g_d3d9.vp_x = R32(vp + 0); g_d3d9.vp_y = R32(vp + 4);
        g_d3d9.vp_w = R32(vp + 8); g_d3d9.vp_h = R32(vp + 12);
        uint32_t mn = R32(vp + 16), mx = R32(vp + 20);
        memcpy(&g_d3d9.vp_minz, &mn, 4); memcpy(&g_d3d9.vp_maxz, &mx, 4);
    }
    c->rax = 0;
}
static void d9d_GetViewport(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t vp = x86_arg(c, 1); stdcall_clean(c, 2);
    if (vp) {
        W32(vp + 0, g_d3d9.vp_set ? g_d3d9.vp_x : 0U);
        W32(vp + 4, g_d3d9.vp_set ? g_d3d9.vp_y : 0U);
        W32(vp + 8, g_d3d9.vp_set ? g_d3d9.vp_w : (uint32_t)g_d3d9.w);
        W32(vp + 12, g_d3d9.vp_set ? g_d3d9.vp_h : (uint32_t)g_d3d9.h);
        float mn = g_d3d9.vp_set ? g_d3d9.vp_minz : 0.0f, mx = g_d3d9.vp_set ? g_d3d9.vp_maxz : 1.0f;
        uint32_t mnb, mxb; memcpy(&mnb, &mn, 4); memcpy(&mxb, &mx, 4);
        W32(vp + 16, mnb); W32(vp + 20, mxb);
    }
    c->rax = 0;
}
static void d9d_SetScissorRect(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t rc = x86_arg(c, 1); stdcall_clean(c, 2);
    if (rc) {
        g_d3d9.scissor_set = 1;
        g_d3d9.sc_l = (int32_t)R32(rc + 0); g_d3d9.sc_t = (int32_t)R32(rc + 4);
        g_d3d9.sc_r = (int32_t)R32(rc + 8); g_d3d9.sc_b = (int32_t)R32(rc + 12);
    }
    c->rax = 0;
}
static void d9d_StretchRect(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t src_obj = x86_arg(c, 1), dst_obj = x86_arg(c, 3); stdcall_clean(c, 6);
    uint32_t sid = src_obj ? R32(src_obj + 4U) : 0U, did = dst_obj ? R32(dst_obj + 4U) : 0U;
    id<MTLTexture> st = (sid && sid < D3D9_MAX_SURFS && g_d3d9_surfs[sid].tex_id)
                        ? g_d3d9_texs[g_d3d9_surfs[sid].tex_id].mtl_tex : g_d3d9.mtl_rt;
    id<MTLTexture> dt = (did && did < D3D9_MAX_SURFS && g_d3d9_surfs[did].tex_id)
                        ? g_d3d9_texs[g_d3d9_surfs[did].tex_id].mtl_tex : g_d3d9.mtl_rt;
    if (g_d3d9.mtl_q && st && dt && st != dt) {
        NSUInteger cw = (st.width < dt.width) ? st.width : dt.width;
        NSUInteger ch = (st.height < dt.height) ? st.height : dt.height;
        @autoreleasepool {
            id<MTLCommandBuffer> cb = [g_d3d9.mtl_q commandBuffer];
            id<MTLBlitCommandEncoder> bl = [cb blitCommandEncoder];
            [bl copyFromTexture:st sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                     sourceSize:MTLSizeMake(cw, ch, 1) toTexture:dt destinationSlice:0 destinationLevel:0
              destinationOrigin:MTLOriginMake(0, 0, 0)];
            [bl endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
        }
    }
    c->rax = 0;
}
static void d9d_ColorFill(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t surf_obj = x86_arg(c, 1), col = x86_arg(c, 3); stdcall_clean(c, 4);
    uint32_t sid = surf_obj ? R32(surf_obj + 4U) : 0U;
    id<MTLTexture> dt = (sid && sid < D3D9_MAX_SURFS && g_d3d9_surfs[sid].tex_id)
                        ? g_d3d9_texs[g_d3d9_surfs[sid].tex_id].mtl_tex : g_d3d9.mtl_rt;
    if (g_d3d9.mtl_q && dt) {
        @autoreleasepool {
            id<MTLCommandBuffer> cb = [g_d3d9.mtl_q commandBuffer];
            MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
            rp.colorAttachments[0].texture = dt;
            rp.colorAttachments[0].loadAction = MTLLoadActionClear;
            rp.colorAttachments[0].storeAction = MTLStoreActionStore;
            rp.colorAttachments[0].clearColor = MTLClearColorMake(
                (double)((col >> 16) & 0xFFU) / 255.0, (double)((col >> 8) & 0xFFU) / 255.0,
                (double)(col & 0xFFU) / 255.0, (double)((col >> 24) & 0xFFU) / 255.0);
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
    if (stage < D3D9_MAX_STAGES) g_d3d9.bound_tex[stage] = tex_obj ? R32(tex_obj + 4U) : 0U;
    c->rax = 0;
}
static void d9d_CreateVertexDeclaration(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t elems_va = x86_arg(c, 1), out = x86_arg(c, 2); stdcall_clean(c, 3);
    if (!elems_va || !out) { c->rax = 0x80070057U; return; }
    for (int i = 1; i < D3D9_MAX_VDECLS; i++) {
        if (!g_d3d9_vdecls[i].used) {
            D3D9VDecl *vd = &g_d3d9_vdecls[i];
            memset(vd, 0, sizeof(*vd));
            vd->used = 1;
            for (int k = 0; k < 16; k++) {
                uint32_t ea = elems_va + (uint32_t)k * 8U;
                uint16_t stream = R16(ea + 0);
                uint8_t type = R8(ea + 4);
                if (stream == 0xFFU || type == 17U /* D3DDECLTYPE_UNUSED */) break;
                vd->elems[vd->count].stream = stream;
                vd->elems[vd->count].offset = R16(ea + 2);
                vd->elems[vd->count].type = type;
                vd->elems[vd->count].method = R8(ea + 5);
                vd->elems[vd->count].usage = R8(ea + 6);
                vd->elems[vd->count].usage_idx = R8(ea + 7);
                vd->count++;
            }
            W32(out, com32_alloc_obj(g_vt_vdecl9, (uint32_t)i, 0xD908U));
            c->rax = 0;
            return;
        }
    }
    c->rax = 0x8007000EU;
}
static void d9d_SetVertexDeclaration(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t vd = x86_arg(c, 1); stdcall_clean(c, 2);
    g_d3d9.bound_vdecl = vd ? R32(vd + 4U) : 0U;
    c->rax = 0;
}
static void d9d_GetVertexDeclaration(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 1); stdcall_clean(c, 2);
    if (out) W32(out, 0);
    c->rax = 0;
}
static void d9d_SetFVF(CPU64 *c, void *ud) {
    (void)ud;
    g_d3d9.fvf = x86_arg(c, 1);
    g_d3d9.bound_vdecl = 0;
    stdcall_clean(c, 2);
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

static void d9_unpack_elem(const uint8_t *p, uint8_t type, float dst[4]) {
    dst[0] = dst[1] = dst[2] = 0.0f; dst[3] = 1.0f;
    switch (type) {
        case 0: memcpy(dst, p, 4); break;                 /* FLOAT1 */
        case 1: memcpy(dst, p, 8); break;                 /* FLOAT2 */
        case 2: memcpy(dst, p, 12); break;                /* FLOAT3 */
        case 3: memcpy(dst, p, 16); break;                /* FLOAT4 */
        case 4: {                                         /* D3DCOLOR (BGRA8) */
            uint32_t col = 0; memcpy(&col, p, 4);
            dst[0] = (float)((col >> 16) & 0xFFU) / 255.0f;
            dst[1] = (float)((col >> 8) & 0xFFU) / 255.0f;
            dst[2] = (float)(col & 0xFFU) / 255.0f;
            dst[3] = (float)((col >> 24) & 0xFFU) / 255.0f;
            break;
        }
        case 5: /* UBYTE4 */
            dst[0] = (float)p[0]; dst[1] = (float)p[1]; dst[2] = (float)p[2]; dst[3] = (float)p[3];
            break;
        case 8: /* UBYTE4N */
            dst[0] = (float)p[0] / 255.0f; dst[1] = (float)p[1] / 255.0f;
            dst[2] = (float)p[2] / 255.0f; dst[3] = (float)p[3] / 255.0f;
            break;
        case 9: { /* SHORT2N */
            int16_t s[2]; memcpy(s, p, 4);
            dst[0] = (float)s[0] / 32767.0f; dst[1] = (float)s[1] / 32767.0f;
            break;
        }
        default: memcpy(dst, p, 12); break;
    }
}

static void d9_unpack_vertex(const uint8_t *src, uint32_t fvf, D3D9MtlVert *out) {
    memset(out, 0, sizeof(*out));
    out->color[0] = out->color[1] = out->color[2] = out->color[3] = 1.0f;
    out->pos[3] = 1.0f;
    out->normal[2] = 1.0f;
    if (g_d3d9.bound_vdecl >= 1U && g_d3d9.bound_vdecl < D3D9_MAX_VDECLS && g_d3d9_vdecls[g_d3d9.bound_vdecl].used) {
        const D3D9VDecl *vd = &g_d3d9_vdecls[g_d3d9.bound_vdecl];
        for (int i = 0; i < vd->count; i++) {
            const D3D9VertElem *e = &vd->elems[i];
            if (e->stream != 0) continue;
            float v[4];
            d9_unpack_elem(src + e->offset, e->type, v);
            if (e->usage == 0 /* POSITION */ || e->usage == 9 /* POSITIONT */) memcpy(out->pos, v, 16);
            else if (e->usage == 3 /* NORMAL */) memcpy(out->normal, v, 16);
            else if (e->usage == 10 /* COLOR */ && e->usage_idx == 0) memcpy(out->color, v, 16);
            else if (e->usage == 5 /* TEXCOORD */) {
                if (e->usage_idx == 0) { out->uv[0] = v[0]; out->uv[1] = v[1]; }
                else if (e->usage_idx == 1) { out->uv[2] = v[0]; out->uv[3] = v[1]; }
            }
        }
        return;
    }
    size_t off = 0;
    if (fvf & D3DFVF_XYZRHW) {
        memcpy(out->pos, src + off, 16);
        off += 16;
    } else {
        memcpy(out->pos, src + off, 12);
        out->pos[3] = 1.0f;
        off += 12;
    }
    if (fvf & D3DFVF_NORMAL) { memcpy(out->normal, src + off, 12); off += 12; }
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
    uint32_t tcnt = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
    if (tcnt >= 1U) { memcpy(&out->uv[0], src + off, 8); off += 8; }
    if (tcnt >= 2U) { memcpy(&out->uv[2], src + off, 8); }
}

/* ---- Native D3D9 SM 1.1 / 2.0 / 3.0 Bytecode -> Metal Shading Language (MSL) Compiler ---- */
static void d9_fmt_reg(char *buf, size_t cap, uint32_t tok, int is_ps, int is_dst,
                       int is_sm3, const uint8_t def_mask[256]) {
    uint32_t rnum = tok & 0x7FFU;
    uint32_t rtype = ((tok >> 28) & 0x7U) | ((tok >> 8) & 0x18U);
    const char *base = "r[0]";
    char tmp[32];
    switch (rtype) {
        case 0: snprintf(tmp, sizeof(tmp), "r[%u]", rnum & 31U); base = tmp; break;
        case 1: /* D3DSPR_INPUT */
            if (!is_ps) {
                snprintf(tmp, sizeof(tmp), "in_v[%u]", rnum & 15U);
                base = tmp;
            } else {
                if (rnum == 0) base = "in.color";
                else if (rnum == 1) base = "float4(in.uv.xy, 0.0f, 1.0f)";
                else if (rnum == 2) base = "in.normal";
                else base = "float4(in.uv.zw, 0.0f, 1.0f)";
            }
            break;
        case 2: {
            uint32_t ci = rnum & 255U;
            if (def_mask && def_mask[ci]) snprintf(tmp, sizeof(tmp), "def_c%u", ci);
            else snprintf(tmp, sizeof(tmp), "c[%u]", ci);
            base = tmp;
            break;
        }
        case 3: /* D3DSPR_TEXTURE (PS) / D3DSPR_ADDR (VS) */
            if (is_ps) base = (rnum == 0) ? "float4(in.uv.xy, 0.0f, 1.0f)" : "float4(in.uv.zw, 0.0f, 1.0f)";
            else base = "a0";
            break;
        case 4: base = "oPos"; break;
        case 5: base = "oD0"; break;
        case 6: /* D3DSPR_TEXCRDOUT (SM1/2) vs D3DSPR_OUTPUT (SM3) */
            if (!is_ps) {
                if (!is_sm3) {
                    base = (rnum == 0) ? "oT0" : "oN0";
                } else {
                    if (rnum == 0) base = "oPos";
                    else if (rnum == 1) base = "oD0";
                    else if (rnum == 2) base = "oT0";
                    else base = "oN0";
                }
            } else base = "oC0";
            break;
        case 8: /* D3DSPR_COLOROUT (MRT oC0..oC3) */
            snprintf(tmp, sizeof(tmp), "oC%u", rnum & 3U);
            base = tmp;
            break;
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
    else if (mod == 2U) snprintf(buf, cap, "((%s%s) - 0.5f)", base, sws);
    else if (mod == 3U) snprintf(buf, cap, "(-((%s%s) - 0.5f))", base, sws);
    else if (mod == 4U) snprintf(buf, cap, "(2.0f * (%s%s) - 1.0f)", base, sws);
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

static id<MTLFunction> d9_compile_bytecode(const uint32_t *bc, int expect_ps, int *out_mrt_count) {
    if (out_mrt_count) *out_mrt_count = 1;
    if (!bc || !g_d3d9.mtl_dev) return nil;
    uint32_t ver = bc[0];
    int is_ps = ((ver >> 16) == 0xFFFFU);
    int is_vs = ((ver >> 16) == 0xFFFEU);
    int is_sm3 = ((ver & 0xFF00U) >= 0x0300U);
    if (!is_ps && !is_vs) return nil;
    if (expect_ps != is_ps) return nil;

    /* Pre-scan for D3DSIO_DEF constants, D3DSIO_DCL VS input usages, and MRT oC1..oC3 */
    uint8_t def_mask[256] = {0};
    float def_vals[256][4];
    int8_t v_usage[16];
    for (int i = 0; i < 16; i++) v_usage[i] = -1;
    int max_mrt = 0;
    {
        size_t sidx = 1;
        for (int g = 0; g < 4096; g++) {
            uint32_t tok = bc[sidx++];
            uint32_t op = tok & 0xFFFFU;
            if (op == 0xFFFFU) break;
            if (op == 0xFFFEU) { sidx += (tok >> 16) & 0x7FFFU; continue; }
            uint32_t np = (tok >> 24) & 0xFU;
            if (op == 81U /* DEF */) {
                uint32_t dst = bc[sidx++];
                uint32_t rnum = dst & 255U;
                memcpy(def_vals[rnum], &bc[sidx], 16);
                def_mask[rnum] = 1;
                sidx += 4;
                continue;
            }
            if (op == 31U /* DCL */) {
                uint32_t dlen = np ? np : 2U;
                if (!is_ps && dlen >= 2U) {
                    uint32_t u = bc[sidx] & 0x1FU;
                    uint32_t d = bc[sidx + 1U];
                    uint32_t rt = ((d >> 28) & 0x7U) | ((d >> 8) & 0x18U);
                    if (rt == 1U) v_usage[d & 15U] = (int8_t)u;
                }
                sidx += dlen;
                continue;
            }
            if (op == 0U || op == 42U || op == 43U || op == 39U) continue;
            if (np == 0 || np > 6U) break;
            uint32_t dst = bc[sidx];
            uint32_t rt = ((dst >> 28) & 0x7U) | ((dst >> 8) & 0x18U);
            if (is_ps && rt == 8U) {
                int ci = (int)(dst & 3U);
                if (ci > max_mrt) max_mrt = ci;
            }
            sidx += np;
        }
    }
    int mrt_cnt = is_ps ? (max_mrt + 1) : 1;
    if (out_mrt_count) *out_mrt_count = mrt_cnt;

    size_t cap = 65536, pos = 0;
    char *src = (char *)malloc(cap);
    if (!src) return nil;
    #define EMIT(...) do { \
        if (pos + 512 < cap) pos += (size_t)snprintf(src + pos, cap - pos, __VA_ARGS__); \
    } while (0)

    EMIT("#include <metal_stdlib>\nusing namespace metal;\n"
         "struct VIn { float4 pos; float4 normal; float4 color; float4 uv; };\n"
         "struct Uniforms { float4x4 mvp; float4 info; };\n"
         "struct VOut { float4 pos [[position]]; float4 color; float4 uv; float4 normal; };\n");
    if (is_ps && mrt_cnt > 1) {
        EMIT("struct FOut {\n");
        for (int m = 0; m < mrt_cnt; m++) EMIT("    float4 c%d [[color(%d)]];\n", m, m);
        EMIT("};\n");
    }
    if (!is_ps) {
        EMIT("vertex VOut d3d9_user_vs(uint vid [[vertex_id]],\n"
             "                         constant VIn *verts [[buffer(0)]],\n"
             "                         constant Uniforms &u [[buffer(1)]],\n"
             "                         constant float4 *c [[buffer(2)]]) {\n"
             "    VIn v = verts[vid];\n"
             "    float4 r[32]; for (int i=0;i<32;i++) r[i]=float4(0.0f);\n"
             "    float4 a0 = float4(0.0f);\n"
             "    float4 in_v[16]; for (int i=0;i<16;i++) in_v[i]=float4(0.0f,0.0f,0.0f,1.0f);\n"
             "    in_v[0] = float4(v.pos.xyz, 1.0f); in_v[1] = v.color; in_v[2] = v.uv; in_v[3] = v.normal;\n");
        for (int vi = 0; vi < 16; vi++) {
            if (v_usage[vi] == 0)      EMIT("    in_v[%d] = float4(v.pos.xyz, 1.0f);\n", vi);
            else if (v_usage[vi] == 3) EMIT("    in_v[%d] = v.normal;\n", vi);
            else if (v_usage[vi] == 5) EMIT("    in_v[%d] = v.uv;\n", vi);
            else if (v_usage[vi] == 10) EMIT("    in_v[%d] = v.color;\n", vi);
        }
        EMIT("    float4 oPos = float4(0.0f, 0.0f, 0.0f, 1.0f);\n"
             "    float4 oD0 = v.color;\n"
             "    float4 oT0 = v.uv;\n"
             "    float4 oN0 = v.normal;\n"
             "    (void)a0; (void)in_v; (void)oN0; (void)u;\n");
    } else {
        EMIT("fragment %s d3d9_user_fs(VOut in [[stage_in]],\n"
             "                             constant Uniforms &u [[buffer(1)]],\n"
             "                             constant float4 *c [[buffer(3)]],\n"
             "                             texture2d<float> tex0 [[texture(0)]],\n"
             "                             texture2d<float> tex1 [[texture(1)]],\n"
             "                             texture2d<float> tex2 [[texture(2)]],\n"
             "                             texture2d<float> tex3 [[texture(3)]],\n"
             "                             texture2d<float> tex4 [[texture(4)]],\n"
             "                             texture2d<float> tex5 [[texture(5)]],\n"
             "                             texture2d<float> tex6 [[texture(6)]],\n"
             "                             texture2d<float> tex7 [[texture(7)]],\n"
             "                             sampler samp0 [[sampler(0)]]) {\n"
             "    float4 r[32]; for (int i=0;i<32;i++) r[i]=float4(0.0f);\n"
             "    float4 oC0 = in.color, oC1 = float4(0.0f), oC2 = float4(0.0f), oC3 = float4(0.0f);\n"
             "    (void)u; (void)c; (void)oC1; (void)oC2; (void)oC3;\n",
             (mrt_cnt > 1) ? "FOut" : "float4");
    }
    for (int ci = 0; ci < 256; ci++) {
        if (def_mask[ci]) {
            EMIT("    const float4 def_c%d = float4((float)(%.9g), (float)(%.9g), (float)(%.9g), (float)(%.9g));\n",
                 ci, def_vals[ci][0], def_vals[ci][1], def_vals[ci][2], def_vals[ci][3]);
        }
    }

    size_t idx = 1;
    int brace_depth = 0;
    for (int guard = 0; guard < 4096; guard++) {
        uint32_t tok = bc[idx++];
        uint32_t op = tok & 0xFFFFU;
        if (op == 0xFFFFU /* D3DSIO_END */) break;
        if (op == 0xFFFEU /* D3DSIO_COMMENT */) {
            idx += (tok >> 16) & 0x7FFFU;
            continue;
        }
        uint32_t nparam = (tok >> 24) & 0xFU;
        if (op == 81U /* D3DSIO_DEF */) { idx += 5; continue; }
        if (op == 31U /* D3DSIO_DCL */) { idx += (nparam ? nparam : 2U); continue; }
        if (op == 0U /* NOP */) continue;
        if (op == 42U /* ELSE */) { if (brace_depth > 0) EMIT("    } else {\n"); continue; }
        if (op == 43U /* ENDIF */ || op == 39U /* ENDREP */) {
            if (brace_depth > 0) { EMIT("    }\n"); brace_depth--; }
            continue;
        }
        if (nparam == 0 || nparam > 6U) break;
        uint32_t p[6] = {0};
        for (uint32_t k = 0; k < nparam; k++) p[k] = bc[idx++];
        if (op == 40U /* IF */) {
            char a0[64]; d9_fmt_reg(a0, sizeof(a0), p[0], is_ps, 0, is_sm3, def_mask);
            EMIT("    if ((%s).x != 0.0f) {\n", a0); brace_depth++; continue;
        }
        if (op == 41U /* IFC */) {
            char a0[64], a1[64];
            d9_fmt_reg(a0, sizeof(a0), p[0], is_ps, 0, is_sm3, def_mask);
            d9_fmt_reg(a1, sizeof(a1), p[1], is_ps, 0, is_sm3, def_mask);
            uint32_t cmp_op = (tok >> 16) & 7U;
            const char *cop = ">";
            if (cmp_op == 2) cop = "=="; else if (cmp_op == 3) cop = ">=";
            else if (cmp_op == 4) cop = "<"; else if (cmp_op == 5) cop = "!=";
            else if (cmp_op == 6) cop = "<=";
            EMIT("    if ((%s).x %s (%s).x) {\n", a0, cop, a1); brace_depth++; continue;
        }
        if (op == 38U /* REP */) {
            EMIT("    for (int _rep%d = 0; _rep%d < 4; _rep%d++) {\n", guard, guard, guard);
            brace_depth++; continue;
        }
        if (op == 65U /* TEXKILL */ && is_ps) {
            char a0[64]; d9_fmt_reg(a0, sizeof(a0), p[0], is_ps, 0, is_sm3, def_mask);
            EMIT("    if (any((%s).xyz < 0.0f)) discard_fragment();\n", a0);
            continue;
        }
        char dst[64], s0[64] = "float4(0.0f)", s1[64] = "float4(0.0f)", s2[64] = "float4(0.0f)";
        d9_fmt_reg(dst, sizeof(dst), p[0], is_ps, 1, is_sm3, def_mask);
        if (nparam > 1) d9_fmt_reg(s0, sizeof(s0), p[1], is_ps, 0, is_sm3, def_mask);
        if (nparam > 2) d9_fmt_reg(s1, sizeof(s1), p[2], is_ps, 0, is_sm3, def_mask);
        if (nparam > 3) d9_fmt_reg(s2, sizeof(s2), p[3], is_ps, 0, is_sm3, def_mask);
        const char *ms = d9_mask_swiz(p[0]);
        int sat = ((p[0] >> 20) & 1U) != 0;
        char rhs[384] = "float4(0.0f)";
        switch (op) {
            case 1:  snprintf(rhs, sizeof(rhs), "(%s)", s0); break;
            case 2:  snprintf(rhs, sizeof(rhs), "((%s) + (%s))", s0, s1); break;
            case 3:  snprintf(rhs, sizeof(rhs), "((%s) - (%s))", s0, s1); break;
            case 4:  snprintf(rhs, sizeof(rhs), "((%s) * (%s) + (%s))", s0, s1, s2); break;
            case 5:  snprintf(rhs, sizeof(rhs), "((%s) * (%s))", s0, s1); break;
            case 6:  snprintf(rhs, sizeof(rhs), "(1.0f / (%s))", s0); break;
            case 7:  snprintf(rhs, sizeof(rhs), "rsqrt(max(abs(%s), 1e-12f))", s0); break;
            case 8:  snprintf(rhs, sizeof(rhs), "float4(dot((%s).xyz, (%s).xyz))", s0, s1); break;
            case 9:  snprintf(rhs, sizeof(rhs), "float4(dot((%s), (%s)))", s0, s1); break;
            case 10: snprintf(rhs, sizeof(rhs), "min((%s), (%s))", s0, s1); break;
            case 11: snprintf(rhs, sizeof(rhs), "max((%s), (%s))", s0, s1); break;
            case 12: snprintf(rhs, sizeof(rhs), "step((%s), (%s) - 1e-6f)", s0, s1); break;
            case 13: snprintf(rhs, sizeof(rhs), "step((%s), (%s))", s1, s0); break;
            case 14: case 47: snprintf(rhs, sizeof(rhs), "log2(max(abs(%s), 1e-12f))", s0); break;
            case 15: case 46: snprintf(rhs, sizeof(rhs), "exp2(%s)", s0); break;
            case 16: snprintf(rhs, sizeof(rhs), "float4(1.0f, max((%s).x, 0.0f), ((%s).x > 0.0f && (%s).y > 0.0f) ? pow((%s).y, clamp((%s).w, -128.0f, 128.0f)) : 0.0f, 1.0f)", s0, s0, s0, s0, s0); break;
            case 18: snprintf(rhs, sizeof(rhs), "mix((%s), (%s), (%s))", s2, s1, s0); break;
            case 19: snprintf(rhs, sizeof(rhs), "fract(%s)", s0); break;
            case 20: { /* M4x4 */
                uint32_t cn = p[2] & 255U;
                snprintf(rhs, sizeof(rhs), "float4(dot(%s,c[%u]),dot(%s,c[%u]),dot(%s,c[%u]),dot(%s,c[%u]))",
                         s0, cn, s0, (cn+1)&255U, s0, (cn+2)&255U, s0, (cn+3)&255U);
                break;
            }
            case 21: { /* M4x3 */
                uint32_t cn = p[2] & 255U;
                snprintf(rhs, sizeof(rhs), "float4(dot(%s,c[%u]),dot(%s,c[%u]),dot(%s,c[%u]),1.0f)",
                         s0, cn, s0, (cn+1)&255U, s0, (cn+2)&255U);
                break;
            }
            case 22: { /* M3x4 */
                uint32_t cn = p[2] & 255U;
                snprintf(rhs, sizeof(rhs), "float4(dot((%s).xyz,c[%u].xyz),dot((%s).xyz,c[%u].xyz),dot((%s).xyz,c[%u].xyz),dot((%s).xyz,c[%u].xyz))",
                         s0, cn, s0, (cn+1)&255U, s0, (cn+2)&255U, s0, (cn+3)&255U);
                break;
            }
            case 23: { /* M3x3 */
                uint32_t cn = p[2] & 255U;
                snprintf(rhs, sizeof(rhs), "float4(dot((%s).xyz,c[%u].xyz),dot((%s).xyz,c[%u].xyz),dot((%s).xyz,c[%u].xyz),1.0f)",
                         s0, cn, s0, (cn+1)&255U, s0, (cn+2)&255U);
                break;
            }
            case 32: snprintf(rhs, sizeof(rhs), "float4(pow(max(abs((%s).x), 1e-12f), (%s).x))", s0, s1); break;
            case 33: snprintf(rhs, sizeof(rhs), "float4(cross((%s).xyz, (%s).xyz), 0.0f)", s0, s1); break;
            case 35: snprintf(rhs, sizeof(rhs), "abs(%s)", s0); break;
            case 36: snprintf(rhs, sizeof(rhs), "float4(normalize((%s).xyz), 0.0f)", s0); break;
            case 37: snprintf(rhs, sizeof(rhs), "float4(cos((%s).x), sin((%s).x), 0.0f, 1.0f)", s0, s0); break;
            case 66: { /* TEXLD (multi-sampler!) */
                uint32_t samp = (nparam > 2) ? (p[2] & 7U) : 0U;
                if (is_ps) snprintf(rhs, sizeof(rhs), "tex%u.sample(samp0, (%s).xy)", samp, s0);
                else snprintf(rhs, sizeof(rhs), "float4(1.0f)");
                break;
            }
            case 80: snprintf(rhs, sizeof(rhs), "select((%s), (%s), (%s) > 0.5f)", s2, s1, s0); break;
            case 88: snprintf(rhs, sizeof(rhs), "select((%s), (%s), (%s) >= 0.0f)", s2, s1, s0); break;
            case 89: snprintf(rhs, sizeof(rhs), "float4(dot((%s).xy, (%s).xy) + (%s).x)", s0, s1, s2); break;
            case 92: snprintf(rhs, sizeof(rhs), is_ps ? "dfdx(%s)" : "float4(0.0f)", s0); break;
            case 93: snprintf(rhs, sizeof(rhs), is_ps ? "dfdy(%s)" : "float4(0.0f)", s0); break;
            case 95: { /* TEXLDL */
                uint32_t samp = (nparam > 2) ? (p[2] & 7U) : 0U;
                if (is_ps) snprintf(rhs, sizeof(rhs), "tex%u.sample(samp0, (%s).xy, level((%s).w))", samp, s0, s0);
                else snprintf(rhs, sizeof(rhs), "float4(1.0f)");
                break;
            }
            default: continue;
        }
        if (sat) EMIT("    { float4 _t = saturate(%s); %s = _t%s; }\n", rhs, dst, ms);
        else     EMIT("    { float4 _t = (%s); %s = _t%s; }\n", rhs, dst, ms);
    }
    while (brace_depth-- > 0) EMIT("    }\n");

    if (!is_ps) {
        EMIT("    VOut o; o.pos = oPos; o.color = oD0; o.uv = oT0; o.normal = oN0; return o;\n}\n");
    } else if (mrt_cnt > 1) {
        EMIT("    FOut fo;\n");
        for (int m = 0; m < mrt_cnt; m++) EMIT("    fo.c%d = oC%d;\n", m, m);
        EMIT("    return fo;\n}\n");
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
        else if (err && getenv("ELF64_D3D9_TRACE")) {
            static int nerr = 0;
            if (++nerr <= 5) fprintf(stderr, "[D3D9-MSL] compile err (ps=%d): %s\n", is_ps, err.localizedDescription.UTF8String);
        }
    }
    free(src);
    return fn;
}

static id<MTLRenderPipelineState> d9_get_active_pso(int has_depth, int mrt_cnt) {
    int blend = g_d3d9.render_states[27 /* D3DRS_ALPHABLENDENABLE */] != 0;
    uint32_t sb = g_d3d9.render_states[19 /* D3DRS_SRCBLEND */];
    uint32_t db = g_d3d9.render_states[20 /* D3DRS_DESTBLEND */];
    if (!g_d3d9.bound_vs && !g_d3d9.bound_ps && has_depth && mrt_cnt == 1 && (!blend || (sb == 5U && db == 6U))) {
        return (blend && g_d3d9.mtl_pso_blend) ? g_d3d9.mtl_pso_blend : g_d3d9.mtl_pso;
    }
    for (int i = 0; i < D3D9_MAX_PSOS; i++) {
        if (g_d3d9_psos[i].used && g_d3d9_psos[i].vs_id == g_d3d9.bound_vs &&
            g_d3d9_psos[i].ps_id == g_d3d9.bound_ps && g_d3d9_psos[i].blend == blend &&
            g_d3d9_psos[i].src_blend == sb && g_d3d9_psos[i].dst_blend == db &&
            g_d3d9_psos[i].has_depth == has_depth && g_d3d9_psos[i].mrt_count == mrt_cnt) {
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
        for (int m = 0; m < mrt_cnt && m < D3D9_MAX_MRTS; m++) {
            id<MTLTexture> rtm = d9_get_rt_tex(m);
            pd.colorAttachments[(NSUInteger)m].pixelFormat = rtm ? rtm.pixelFormat : MTLPixelFormatBGRA8Unorm;
            if (blend && m == 0) {
                pd.colorAttachments[0].blendingEnabled = YES;
                pd.colorAttachments[0].sourceRGBBlendFactor = d9_blend_to_mtl(sb, MTLBlendFactorSourceAlpha);
                pd.colorAttachments[0].destinationRGBBlendFactor = d9_blend_to_mtl(db, MTLBlendFactorOneMinusSourceAlpha);
                pd.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorOne;
                pd.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
            }
        }
        if (has_depth) pd.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
        id<MTLRenderPipelineState> pso = [g_d3d9.mtl_dev newRenderPipelineStateWithDescriptor:pd error:&err];
        if (!pso) return g_d3d9.mtl_pso;
        for (int i = 0; i < D3D9_MAX_PSOS; i++) {
            if (!g_d3d9_psos[i].used) {
                g_d3d9_psos[i].used = 1;
                g_d3d9_psos[i].vs_id = g_d3d9.bound_vs;
                g_d3d9_psos[i].ps_id = g_d3d9.bound_ps;
                g_d3d9_psos[i].blend = blend;
                g_d3d9_psos[i].src_blend = sb;
                g_d3d9_psos[i].dst_blend = db;
                g_d3d9_psos[i].has_depth = has_depth;
                g_d3d9_psos[i].mrt_count = mrt_cnt;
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
            int mrt = 1;
            g_d3d9_shaders[i].used = 1;
            g_d3d9_shaders[i].is_ps = is_ps;
            g_d3d9_shaders[i].mtl_fn = d9_compile_bytecode((const uint32_t *)RT_PTR(fn_va), is_ps, &mrt);
            g_d3d9_shaders[i].mrt_count = mrt;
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
    if (data && start < 256U) {
        if (start + cnt > 256U) cnt = 256U - start;
        memcpy(g_d3d9.ps_consts[start], RT_PTR(data), cnt * 16U);
    }
    c->rax = 0;
}
static void d9d_GetPSConstF(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t start = x86_arg(c, 1), data = x86_arg(c, 2), cnt = x86_arg(c, 3);
    stdcall_clean(c, 4);
    if (data && start < 256U) {
        if (start + cnt > 256U) cnt = 256U - start;
        memcpy(RT_PTR(data), g_d3d9.ps_consts[start], cnt * 16U);
    }
    c->rax = 0;
}

static void d9_submit_draw(uint32_t ptype, uint32_t pcnt, const uint8_t *vbase, uint32_t stride,
                           const uint8_t *idx_ptr, int idx_32, int base_v) {
    id<MTLTexture> rt0 = d9_get_rt_tex(0);
    if (!g_d3d9.mtl_q || !rt0 || !g_d3d9.mtl_pso || !vbase || stride == 0 || pcnt == 0) return;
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
    u.inv_vp[0] = 2.0f / (float)rt0.width;
    u.inv_vp[1] = 2.0f / (float)rt0.height;
    u.inv_vp[2] = (!g_d3d9.bound_vdecl && (g_d3d9.fvf & D3DFVF_XYZRHW)) ? 1.0f : 0.0f;
    id<MTLTexture> tex0 = nil;
    if (g_d3d9.bound_tex[0] >= 1U && g_d3d9.bound_tex[0] < D3D9_MAX_TEXS && g_d3d9_texs[g_d3d9.bound_tex[0]].used) {
        tex0 = g_d3d9_texs[g_d3d9.bound_tex[0]].mtl_tex;
    }
    u.inv_vp[3] = tex0 ? 1.0f : 0.0f;

    MTLPrimitiveType mt = MTLPrimitiveTypeTriangle;
    if (ptype == 1U) mt = MTLPrimitiveTypePoint;
    else if (ptype == 2U) mt = MTLPrimitiveTypeLine;
    else if (ptype == 3U) mt = MTLPrimitiveTypeLineStrip;
    else if (ptype == 5U) mt = MTLPrimitiveTypeTriangleStrip;

    int ps_mrt = (g_d3d9.bound_ps && g_d3d9.bound_ps < D3D9_MAX_SHADERS && g_d3d9_shaders[g_d3d9.bound_ps].used)
                 ? g_d3d9_shaders[g_d3d9.bound_ps].mrt_count : 1;
    if (ps_mrt < 1) ps_mrt = 1;
    if (ps_mrt > D3D9_MAX_MRTS) ps_mrt = D3D9_MAX_MRTS;
    int has_depth = (g_d3d9.mtl_depth && g_d3d9.mtl_depth.width == rt0.width && g_d3d9.mtl_depth.height == rt0.height);

    @autoreleasepool {
        id<MTLCommandBuffer> cb = [g_d3d9.mtl_q commandBuffer];
        MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
        for (int m = 0; m < ps_mrt; m++) {
            id<MTLTexture> rtm = d9_get_rt_tex(m);
            if (!rtm) rtm = rt0;
            rp.colorAttachments[(NSUInteger)m].texture = rtm;
            rp.colorAttachments[(NSUInteger)m].loadAction = MTLLoadActionLoad;
            rp.colorAttachments[(NSUInteger)m].storeAction = MTLStoreActionStore;
        }
        if (has_depth) {
            rp.depthAttachment.texture = g_d3d9.mtl_depth;
            rp.depthAttachment.loadAction = MTLLoadActionLoad;
            rp.depthAttachment.storeAction = MTLStoreActionStore;
        }
        id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
        id<MTLRenderPipelineState> pso = d9_get_active_pso(has_depth, ps_mrt);
        [enc setRenderPipelineState:pso];
        if (has_depth) {
            int z_en = g_d3d9.render_states[7 /* D3DRS_ZENABLE */] != 0;
            int z_wr = g_d3d9.render_states[14 /* D3DRS_ZWRITEENABLE */] != 0;
            id<MTLDepthStencilState> dss = !z_en ? g_d3d9.mtl_dss_off : (z_wr ? g_d3d9.mtl_dss_on : g_d3d9.mtl_dss_ro);
            if (dss) [enc setDepthStencilState:dss];
        }
        uint32_t cull = g_d3d9.render_states[22 /* D3DRS_CULLMODE */];
        if (cull == 2U /* CW */) [enc setCullMode:MTLCullModeFront];
        else if (cull == 3U /* CCW */) [enc setCullMode:MTLCullModeBack];
        else [enc setCullMode:MTLCullModeNone];
        if (g_d3d9.vp_set && g_d3d9.vp_w > 0 && g_d3d9.vp_h > 0 &&
            g_d3d9.vp_x + g_d3d9.vp_w <= rt0.width && g_d3d9.vp_y + g_d3d9.vp_h <= rt0.height) {
            MTLViewport vp = { (double)g_d3d9.vp_x, (double)g_d3d9.vp_y, (double)g_d3d9.vp_w, (double)g_d3d9.vp_h,
                               (double)g_d3d9.vp_minz, (double)g_d3d9.vp_maxz };
            [enc setViewport:vp];
        }
        if (g_d3d9.render_states[174 /* D3DRS_SCISSORTESTENABLE */] && g_d3d9.scissor_set) {
            int32_t l = g_d3d9.sc_l < 0 ? 0 : g_d3d9.sc_l;
            int32_t t = g_d3d9.sc_t < 0 ? 0 : g_d3d9.sc_t;
            int32_t r = g_d3d9.sc_r > (int32_t)rt0.width ? (int32_t)rt0.width : g_d3d9.sc_r;
            int32_t b = g_d3d9.sc_b > (int32_t)rt0.height ? (int32_t)rt0.height : g_d3d9.sc_b;
            if (r > l && b > t) {
                MTLScissorRect sr = { (NSUInteger)l, (NSUInteger)t, (NSUInteger)(r - l), (NSUInteger)(b - t) };
                [enc setScissorRect:sr];
            }
        }
        id<MTLBuffer> vbuf = [g_d3d9.mtl_dev newBufferWithBytes:verts
                                                         length:nverts * sizeof(D3D9MtlVert)
                                                        options:MTLResourceStorageModeShared];
        [enc setVertexBuffer:vbuf offset:0 atIndex:0];
        [enc setVertexBytes:&u length:sizeof(u) atIndex:1];
        [enc setVertexBytes:g_d3d9.vs_consts length:sizeof(g_d3d9.vs_consts) atIndex:2];
        [enc setFragmentBytes:&u length:sizeof(u) atIndex:1];
        [enc setFragmentBytes:g_d3d9.ps_consts length:sizeof(g_d3d9.ps_consts) atIndex:3];
        for (int s = 0; s < D3D9_MAX_STAGES; s++) {
            uint32_t tid = g_d3d9.bound_tex[s];
            id<MTLTexture> t = (tid >= 1U && tid < D3D9_MAX_TEXS && g_d3d9_texs[tid].used && g_d3d9_texs[tid].mtl_tex)
                               ? g_d3d9_texs[tid].mtl_tex : g_d3d9.mtl_dummy_tex;
            if (t) [enc setFragmentTexture:t atIndex:(NSUInteger)s];
        }
        if (g_d3d9.mtl_samp) [enc setFragmentSamplerState:g_d3d9.mtl_samp atIndex:0];
        [enc drawPrimitives:mt vertexStart:0 vertexCount:nverts];
        g_d3d9_draw_count++;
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
        d9_ok_3, d9d_GetSwapChain, d9_ok_1, d9d_Reset, d9d_Present,  /* 13..17 */
        d9d_GetBackBuffer, d9_ok_3, d9_ok_2, d9_ok_4, d9_ok_3, /* 18..22 */
        d9d_CreateTexture, d9d_CreateVolumeTexture, d9d_CreateCubeTexture, /* 23..25 */
        d9d_CreateVertexBuffer, d9d_CreateIndexBuffer,      /* 26..27 */
        d9d_CreateRenderTarget, d9d_CreateDepthStencilSurface, d9_ok_5, d9_ok_3, d9_ok_3, d9_ok_3, /* 28..33 */
        d9d_StretchRect, d9d_ColorFill, d9d_CreateOffscreenPlainSurface, d9d_SetRenderTarget, d9d_GetRenderTarget, d9d_SetDepthStencilSurface, d9d_GetDepthStencilSurface, /* 34..40 */
        d9_ok_1, d9_ok_1, d9d_Clear,                        /* 41..43 */
        d9d_SetTransform, d9_ok_3, d9_ok_3, d9d_SetViewport, d9d_GetViewport, /* 44..48 */
        d9_ok_2, d9_ok_2, d9_ok_3, d9_ok_3, d9_ok_3, d9_ok_3, d9_ok_3, d9_ok_3, /* 49..56 */
        d9d_SetRenderState, d9d_GetRenderState,             /* 57..58 */
        d9d_CreateStateBlock, d9_ok_1, d9_ok_2, d9_ok_2, d9_ok_2, d9_ok_3, d9d_SetTexture, /* 59..65 */
        d9_ok_4, d9_ok_4, d9_ok_4, d9_ok_4, d9_ok_2,        /* 66..70 */
        d9_ok_3, d9_ok_3, d9_ok_2, d9_ok_2, d9d_SetScissorRect, d9_ok_2, /* 71..76 */
        d9_ok_2, d9_ok_1, d9_ok_2, d9_ok_1,                 /* 77..80 */
        d9d_DrawPrimitive, d9d_DrawIndexedPrimitive,        /* 81..82 */
        d9d_DrawPrimitiveUP, d9d_DrawIndexedPrimitiveUP,    /* 83..84 */
        d9_ok_7, d9d_CreateVertexDeclaration, d9d_SetVertexDeclaration, d9d_GetVertexDeclaration, d9d_SetFVF, d9d_GetFVF, /* 85..90 */
        d9d_CreateVertexShader, d9d_SetVertexShader, d9d_GetVertexShader, /* 91..93 */
        d9d_SetVSConstF, d9d_GetVSConstF, d9_ok_4, d9_ok_4, d9_ok_4, d9_ok_4, /* 94..99 */
        d9d_SetStreamSource, d9_ok_5, d9_ok_3, d9_ok_3, d9d_SetIndices, d9_ok_2, /* 100..105 */
        d9d_CreatePixelShader, d9d_SetPixelShader, d9d_GetPixelShader, d9d_SetPSConstF, d9d_GetPSConstF, d9_ok_4, d9_ok_4, d9_ok_4, d9_ok_4, /* 106..114 */
        d9_ok_4, d9_ok_4, d9_ok_2, d9d_CreateQuery          /* 115..118 */
    };
    static const RTShimFn buf_fns[14] = {
        d9_unk_QI, d9_unk_AddRef, d9_unk_Release,
        d9_res_GetDevice, d9_ok_5, d9_ok_4, d9_ok_2, d9_ok_2, d9_ok_1, d9_ok_1, d9_ok_1,
        d9b_Lock, d9_ok_1, d9b_GetDesc
    };
    static const RTShimFn tex_fns[22] = {
        d9_unk_QI, d9_unk_AddRef, d9_unk_Release,
        d9_res_GetDevice, d9_ok_5, d9_ok_4, d9_ok_2, d9_ok_2, d9_ok_1, d9_ok_1, d9_ok_1,
        d9_ok_2, d9_ok_1, d9_ok_1, d9_ok_2, d9_ok_1, d9_ok_1,
        d9t_GetLevelDesc, d9t_GetSurfaceLevel, d9t_LockRect, d9t_UnlockRect, d9_ok_2
    };
    static const RTShimFn cube_fns[22] = {
        d9_unk_QI, d9_unk_AddRef, d9_unk_Release,
        d9_res_GetDevice, d9_ok_5, d9_ok_4, d9_ok_2, d9_ok_2, d9_ok_1, d9_ok_1, d9_ok_1,
        d9_ok_2, d9_ok_1, d9_ok_1, d9_ok_2, d9_ok_1, d9_ok_1,
        d9t_GetLevelDesc, d9cube_GetCubeMapSurface, d9cube_LockRect, d9_ok_3, d9_ok_3
    };
    static const RTShimFn surf_fns[17] = {
        d9_unk_QI, d9_unk_AddRef, d9_unk_Release,
        d9_res_GetDevice, d9_ok_5, d9_ok_4, d9_ok_2, d9_ok_2, d9_ok_1, d9_ok_1, d9_ok_1,
        d9_ok_3, d9s_GetDesc, d9s_LockRect, d9s_UnlockRect, d9_ok_2, d9_ok_2
    };
    static const RTShimFn shd_fns[5] = {
        d9_unk_QI, d9_unk_AddRef, d9_unk_Release, d9_res_GetDevice, d9_ok_3
    };
    static const RTShimFn query_fns[8] = {
        d9_unk_QI, d9_unk_AddRef, d9_unk_Release,
        d9_res_GetDevice, d9q_GetType, d9q_GetDataSize, d9_ok_2, d9q_GetData
    };
    static const RTShimFn swap_fns[10] = {
        d9_unk_QI, d9_unk_AddRef, d9_unk_Release,
        d9sc_Present, d9_ok_2, d9sc_GetBackBuffer, d9_ok_2, d9d_GetDisplayMode, d9_res_GetDevice, d9_ok_2
    };
    static const RTShimFn sb_fns[6] = {
        d9_unk_QI, d9_unk_AddRef, d9_unk_Release,
        d9_res_GetDevice, d9_ok_1, d9_ok_1
    };
    g_vt_d3d9   = com32_build_vtable("IDirect3D9", d9_fns, 17);
    g_vt_dev9   = com32_build_vtable("IDirect3DDevice9", dev_fns, 119);
    g_vt_buf9   = com32_build_vtable("IDirect3DBuffer9", buf_fns, 14);
    g_vt_tex9   = com32_build_vtable("IDirect3DTexture9", tex_fns, 22);
    g_vt_cube9  = com32_build_vtable("IDirect3DCubeTexture9", cube_fns, 22);
    g_vt_surf9  = com32_build_vtable("IDirect3DSurface9", surf_fns, 17);
    g_vt_shd9   = com32_build_vtable("IDirect3DShader9", shd_fns, 5);
    g_vt_vdecl9 = com32_build_vtable("IDirect3DVertexDeclaration9", shd_fns, 5);
    g_vt_query9 = com32_build_vtable("IDirect3DQuery9", query_fns, 8);
    g_vt_swap9  = com32_build_vtable("IDirect3DSwapChain9", swap_fns, 10);
    g_vt_sb9    = com32_build_vtable("IDirect3DStateBlock9", sb_fns, 6);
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

static void s32_D3DPERF_SetOptions(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 1); }
static void s32_D3DPERF_BeginEvent(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 2); c->rax = 0; }
static void s32_D3DPERF_EndEvent(CPU64 *c, void *ud)   { (void)ud; c->rax = 0; }

/* ---- Minimal D3DX9 (32-bit) math, buffer, texture & shader helpers ---- */
static uint32_t g_vt_d3dxbuf = 0;
static void d3dxbuf_GetBufferPointer(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t self = x86_arg(c, 0); stdcall_clean(c, 1);
    c->rax = self ? R32(self + 4U) : 0;
}
static void d3dxbuf_GetBufferSize(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t self = x86_arg(c, 0); stdcall_clean(c, 1);
    c->rax = self ? R32(self + 8U) : 0;
}
static uint32_t d3dx_make_buffer(uint32_t nbytes) {
    if (!g_vt_d3dxbuf) {
        static const RTShimFn bfns[5] = {
            d9_unk_QI, d9_unk_AddRef, d9_unk_Release, d3dxbuf_GetBufferPointer, d3dxbuf_GetBufferSize
        };
        g_vt_d3dxbuf = com32_build_vtable("ID3DXBuffer", bfns, 5);
    }
    uint32_t mem = rt_alloc32(nbytes ? nbytes : 16U);
    return com32_alloc_obj(g_vt_d3dxbuf, mem, nbytes);
}
static void s32_D3DXCreateBuffer(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t nbytes = x86_arg(c, 0), out = x86_arg(c, 1); stdcall_clean(c, 2);
    if (out) W32(out, d3dx_make_buffer(nbytes));
    c->rax = 0;
}
static void s32_D3DXMatrixMultiply(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t po = x86_arg(c, 0), pa = x86_arg(c, 1), pb = x86_arg(c, 2); stdcall_clean(c, 3);
    if (po && pa && pb) {
        float a[16], b[16], r[16];
        memcpy(a, RT_PTR(pa), 64); memcpy(b, RT_PTR(pb), 64);
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++)
                r[i * 4 + j] = a[i * 4 + 0] * b[0 * 4 + j] + a[i * 4 + 1] * b[1 * 4 + j]
                             + a[i * 4 + 2] * b[2 * 4 + j] + a[i * 4 + 3] * b[3 * 4 + j];
        memcpy(RT_PTR(po), r, 64);
    }
    c->rax = po;
}
static void s32_D3DXMatrixLookAtLH(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t po = x86_arg(c, 0), pe = x86_arg(c, 1), pa = x86_arg(c, 2), pu = x86_arg(c, 3);
    stdcall_clean(c, 4);
    if (po && pe && pa && pu) {
        float e[3], a[3], u[3];
        memcpy(e, RT_PTR(pe), 12); memcpy(a, RT_PTR(pa), 12); memcpy(u, RT_PTR(pu), 12);
        float zx = a[0] - e[0], zy = a[1] - e[1], zz = a[2] - e[2];
        float zl = sqrtf(zx * zx + zy * zy + zz * zz);
        if (zl > 1e-6f) { zx /= zl; zy /= zl; zz /= zl; } else { zz = 1.0f; }
        float xx = u[1] * zz - u[2] * zy, xy = u[2] * zx - u[0] * zz, xz = u[0] * zy - u[1] * zx;
        float xl = sqrtf(xx * xx + xy * xy + xz * xz);
        if (xl > 1e-6f) { xx /= xl; xy /= xl; xz /= xl; } else { xx = 1.0f; }
        float yx = zy * xz - zz * xy, yy = zz * xx - zx * xz, yz = zx * xy - zy * xx;
        float m[16] = {
            xx, yx, zx, 0.0f,
            xy, yy, zy, 0.0f,
            xz, yz, zz, 0.0f,
            -(xx * e[0] + xy * e[1] + xz * e[2]),
            -(yx * e[0] + yy * e[1] + yz * e[2]),
            -(zx * e[0] + zy * e[1] + zz * e[2]),
            1.0f
        };
        memcpy(RT_PTR(po), m, 64);
    }
    c->rax = po;
}
static void s32_D3DXMatrixOrthoLH(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t po = x86_arg(c, 0), uw = x86_arg(c, 1), uh = x86_arg(c, 2), uzn = x86_arg(c, 3), uzf = x86_arg(c, 4);
    stdcall_clean(c, 5);
    if (po) {
        float w, h, zn, zf;
        memcpy(&w, &uw, 4); memcpy(&h, &uh, 4); memcpy(&zn, &uzn, 4); memcpy(&zf, &uzf, 4);
        float dz = (zf - zn); if (fabsf(dz) < 1e-6f) dz = 1.0f;
        float m[16] = {
            (fabsf(w) > 1e-6f) ? 2.0f / w : 1.0f, 0, 0, 0,
            0, (fabsf(h) > 1e-6f) ? 2.0f / h : 1.0f, 0, 0,
            0, 0, 1.0f / dz, 0,
            0, 0, zn / (zn - zf), 1.0f
        };
        memcpy(RT_PTR(po), m, 64);
    }
    c->rax = po;
}
static uint32_t d3dx_alloc_tex(int w, int h) {
    for (uint32_t i = 1; i < D3D9_MAX_TEXS; i++) {
        if (!g_d3d9_texs[i].used) {
            g_d3d9_texs[i].used = 1;
            g_d3d9_texs[i].w = w;
            g_d3d9_texs[i].h = h;
            g_d3d9_texs[i].fmt = 21U;
            g_d3d9_texs[i].usage = 0;
            g_d3d9_texs[i].guest_va = rt_alloc32((size_t)w * (size_t)h * 4U);
            g_d3d9_texs[i].surf_obj = 0;
            return i;
        }
    }
    return 1U;
}
static void s32_D3DXCreateTextureFromFileInMemory(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 3); stdcall_clean(c, 4);
    d3d9_init_vtables();
    uint32_t id = d3dx_alloc_tex(64, 64);
    if (out) W32(out, com32_alloc_obj(g_vt_tex9, id, 0xD904U));
    c->rax = 0;
}
static void s32_D3DXCreateTextureFromFileInMemoryEx(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t w = x86_arg(c, 3), h = x86_arg(c, 4), pinfo = x86_arg(c, 12), out = x86_arg(c, 14);
    stdcall_clean(c, 15);
    d3d9_init_vtables();
    if (w == 0 || w > 2048U) w = 64;
    if (h == 0 || h > 2048U) h = 64;
    uint32_t id = d3dx_alloc_tex((int)w, (int)h);
    if (pinfo) { W32(pinfo + 0, w); W32(pinfo + 4, h); W32(pinfo + 8, 1); W32(pinfo + 12, 1); W32(pinfo + 16, 21U); }
    if (out) W32(out, com32_alloc_obj(g_vt_tex9, id, 0xD904U));
    c->rax = 0;
}
static void s32_D3DXCreateCubeTextureFromFileInMemory(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 3); stdcall_clean(c, 4);
    d3d9_init_vtables();
    uint32_t id = d3dx_alloc_tex(64, 64);
    if (out) W32(out, com32_alloc_obj(g_vt_cube9, id, 0xD90AU));
    c->rax = 0;
}
static void s32_D3DXSaveSurfaceToFileInMemory(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 0); stdcall_clean(c, 5);
    if (out) W32(out, d3dx_make_buffer(64U));
    c->rax = 0;
}
static void s32_D3DXCompileShader(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t ppSh = x86_arg(c, 7), ppErr = x86_arg(c, 8), ppCt = x86_arg(c, 9);
    stdcall_clean(c, 10);
    if (ppSh) W32(ppSh, d3dx_make_buffer(16U));
    if (ppErr) W32(ppErr, 0);
    if (ppCt) W32(ppCt, 0);
    c->rax = 0x80004005U; /* E_FAIL when shader text needs HLSL compiler */
}
static void s32_d3dx_efail_7(CPU64 *c, void *ud)  { (void)ud; stdcall_clean(c, 7);  c->rax = 0x80004005U; }
static void s32_d3dx_efail_8(CPU64 *c, void *ud)  { (void)ud; stdcall_clean(c, 8);  c->rax = 0x80004005U; }
static void s32_d3dx_efail_9(CPU64 *c, void *ud)  { (void)ud; stdcall_clean(c, 9);  c->rax = 0x80004005U; }
static void s32_d3dx_efail_12(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 12); c->rax = 0x80004005U; }

static const Shim32Entry k_d3d9_32_shims[] = {
    {"Direct3DCreate9", s32_Direct3DCreate9},
    {"Direct3DCreate9Ex", s32_Direct3DCreate9Ex},
    {"D3DPERF_SetOptions", s32_D3DPERF_SetOptions},
    {"D3DPERF_BeginEvent", s32_D3DPERF_BeginEvent},
    {"D3DPERF_EndEvent", s32_D3DPERF_EndEvent},
    {"D3DXCreateBuffer", s32_D3DXCreateBuffer},
    {"D3DXMatrixMultiply", s32_D3DXMatrixMultiply},
    {"D3DXMatrixLookAtLH", s32_D3DXMatrixLookAtLH},
    {"D3DXMatrixOrthoLH", s32_D3DXMatrixOrthoLH},
    {"D3DXCreateTextureFromFileInMemory", s32_D3DXCreateTextureFromFileInMemory},
    {"D3DXCreateTextureFromFileInMemoryEx", s32_D3DXCreateTextureFromFileInMemoryEx},
    {"D3DXCreateCubeTextureFromFileInMemory", s32_D3DXCreateCubeTextureFromFileInMemory},
    {"D3DXSaveSurfaceToFileInMemory", s32_D3DXSaveSurfaceToFileInMemory},
    {"D3DXCompileShader", s32_D3DXCompileShader},
    {"D3DXCreateEffect", s32_d3dx_efail_9},
    {"D3DXCreateEffectFromFileA", s32_d3dx_efail_8},
    {"D3DXCreateEffectCompiler", s32_d3dx_efail_7},
    {"D3DXCreateRenderToSurface", s32_d3dx_efail_7},
    {"D3DXCreateFontA", s32_d3dx_efail_12},
};

void rt_register_d3d9_32(void) {
    rt_register_table32(k_d3d9_32_shims, sizeof(k_d3d9_32_shims) / sizeof(k_d3d9_32_shims[0]));
}
#endif
