#ifdef ELF64_ARCH32
#include "runtime32_common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- 32-bit DirectDraw 1..7 (ddraw.dll) COM implementation ---- */

#define DD_MAX_DEVS   8
#define DD_MAX_SURFS  64
#define DD_MAX_PALS   16
#define DD_MAX_CLIPS  16

#define DDSD_CAPS        0x00000001U
#define DDSD_HEIGHT      0x00000002U
#define DDSD_WIDTH       0x00000004U
#define DDSD_PITCH       0x00000008U
#define DDSD_BACKBUFFER  0x00000020U
#define DDSD_PIXELFORMAT 0x00001000U
#define DDSCAPS_PRIMARY  0x00000200U
#define DDSCAPS_COMPLEX  0x00000008U
#define DDBLT_COLORFILL  0x00000400U
#define DDBLT_KEYSRC     0x00008000U
#define DDBLTFAST_SRCCK  0x00000001U

typedef struct {
    int      used;
    int      is_v7;
    uint32_t hwnd;
    uint32_t coop_flags;
    int      mode_w, mode_h, mode_bpp;
    uint32_t primary_obj;
} DDDev32;

typedef struct {
    int      used;
    uint32_t dev_id;
    int      w, h, bpp, pitch;
    uint32_t caps;
    uint32_t guest_pixels; /* 32-bit guest VA for Lock() */
    uint32_t backbuf_obj;  /* attached backbuffer COM obj */
    uint32_t pal_id;       /* attached palette slot (1-based) */
    uint32_t clip_id;      /* attached clipper slot (1-based) */
    uint32_t ckey_lo, ckey_hi;
    int      has_ckey;
    uint32_t *present_buf; /* scratch ARGB8888 for presentation */
} DDSurf32;

typedef struct {
    int      used;
    uint32_t entries[256]; /* ARGB8888 */
} DDPal32;

typedef struct {
    int      used;
    uint32_t hwnd;
} DDClip32;

static DDDev32  g_dd_devs[DD_MAX_DEVS];
static DDSurf32 g_dd_surfs[DD_MAX_SURFS];
static DDPal32  g_dd_pals[DD_MAX_PALS];
static DDClip32 g_dd_clips[DD_MAX_CLIPS];

static uint32_t g_vt_dd1 = 0, g_vt_dd7 = 0, g_vt_surf = 0, g_vt_pal = 0, g_vt_clip = 0;

static DDDev32 *dd_dev_from_obj(uint32_t obj) {
    if (!obj) return NULL;
    uint32_t id = R32(obj + 4U);
    return (id >= 1U && id < DD_MAX_DEVS && g_dd_devs[id].used) ? &g_dd_devs[id] : NULL;
}
static DDSurf32 *dd_surf_from_obj(uint32_t obj) {
    if (!obj) return NULL;
    uint32_t id = R32(obj + 4U);
    return (id >= 1U && id < DD_MAX_SURFS && g_dd_surfs[id].used) ? &g_dd_surfs[id] : NULL;
}
static DDPal32 *dd_pal_from_obj(uint32_t obj) {
    if (!obj) return NULL;
    uint32_t id = R32(obj + 4U);
    return (id >= 1U && id < DD_MAX_PALS && g_dd_pals[id].used) ? &g_dd_pals[id] : NULL;
}
static DDClip32 *dd_clip_from_obj(uint32_t obj) {
    if (!obj) return NULL;
    uint32_t id = R32(obj + 4U);
    return (id >= 1U && id < DD_MAX_CLIPS && g_dd_clips[id].used) ? &g_dd_clips[id] : NULL;
}

static void dd_fill_pixelformat(uint32_t pf_va, int bpp) {
    if (!pf_va) return;
    memset(RT_PTR(pf_va), 0, 32);
    W32(pf_va + 0, 32U);
    if (bpp == 8) {
        W32(pf_va + 4, 0x20U /* DDPF_PALETTEINDEXED8 */ | 0x40U /* DDPF_RGB */);
        W32(pf_va + 12, 8U);
    } else if (bpp == 16) {
        W32(pf_va + 4, 0x40U /* DDPF_RGB */);
        W32(pf_va + 12, 16U);
        W32(pf_va + 16, 0xF800U);
        W32(pf_va + 20, 0x07E0U);
        W32(pf_va + 24, 0x001FU);
    } else {
        W32(pf_va + 4, 0x40U /* DDPF_RGB */);
        W32(pf_va + 12, 32U);
        W32(pf_va + 16, 0x00FF0000U);
        W32(pf_va + 20, 0x0000FF00U);
        W32(pf_va + 24, 0x000000FFU);
    }
}

static void dd_present_surface(DDSurf32 *s) {
    if (!s || !s->guest_pixels || s->w <= 0 || s->h <= 0) return;
    uint32_t hwnd = 0;
    if (s->clip_id >= 1U && s->clip_id < DD_MAX_CLIPS && g_dd_clips[s->clip_id].used) {
        hwnd = g_dd_clips[s->clip_id].hwnd;
    }
    if (!hwnd && s->dev_id >= 1U && s->dev_id < DD_MAX_DEVS) {
        hwnd = g_dd_devs[s->dev_id].hwnd;
    }
    if (!s->present_buf) {
        s->present_buf = (uint32_t *)malloc((size_t)s->w * (size_t)s->h * 4U);
        if (!s->present_buf) return;
    }
    const uint8_t *src = (const uint8_t *)RT_PTR(s->guest_pixels);
    const DDPal32 *pal = (s->pal_id >= 1U && s->pal_id < DD_MAX_PALS && g_dd_pals[s->pal_id].used)
                         ? &g_dd_pals[s->pal_id] : NULL;
    for (int y = 0; y < s->h; y++) {
        const uint8_t *row = src + (size_t)y * (size_t)s->pitch;
        uint32_t *dst = s->present_buf + (size_t)y * (size_t)s->w;
        if (s->bpp == 8) {
            for (int x = 0; x < s->w; x++) {
                uint8_t idx = row[x];
                dst[x] = pal ? pal->entries[idx] : (0xFF000000U | ((uint32_t)idx << 16) | ((uint32_t)idx << 8) | idx);
            }
        } else if (s->bpp == 16) {
            const uint16_t *r16 = (const uint16_t *)row;
            for (int x = 0; x < s->w; x++) {
                uint16_t p = r16[x];
                uint32_t r = ((p >> 11) & 0x1FU) * 255U / 31U;
                uint32_t g = ((p >> 5) & 0x3FU) * 255U / 63U;
                uint32_t b = (p & 0x1FU) * 255U / 31U;
                dst[x] = 0xFF000000U | (r << 16) | (g << 8) | b;
            }
        } else {
            const uint32_t *r32 = (const uint32_t *)row;
            for (int x = 0; x < s->w; x++) dst[x] = r32[x] | 0xFF000000U;
        }
    }
    win32_ui32_present_argb(hwnd, s->present_buf, s->w, s->h, s->w);
}

/* ---- Common IUnknown methods ---- */
static void dd_unk_QI(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t self = x86_arg(c, 0), ppv = x86_arg(c, 2); stdcall_clean(c, 3);
    if (ppv) W32(ppv, self);
    if (self) W32(self + 12U, R32(self + 12U) + 1U);
    c->rax = 0; /* DD_OK */
}
static void dd_unk_AddRef(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t self = x86_arg(c, 0); stdcall_clean(c, 1);
    uint32_t rc = self ? (R32(self + 12U) + 1U) : 1U;
    if (self) W32(self + 12U, rc);
    c->rax = rc;
}
static void dd_unk_Release(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t self = x86_arg(c, 0); stdcall_clean(c, 1);
    if (!self) { c->rax = 0; return; }
    uint32_t prev = R32(self + 12U);
    uint32_t rc = (prev > 0U) ? (prev - 1U) : 0U;
    W32(self + 12U, rc);
    if (prev == 1U) {
        uint32_t id = R32(self + 4U);
        uint32_t tag = R32(self + 8U);
        if (tag == 0xDD01U && id >= 1U && id < DD_MAX_DEVS) {
            memset(&g_dd_devs[id], 0, sizeof(g_dd_devs[id]));
        } else if (tag == 0xDD02U && id >= 1U && id < DD_MAX_SURFS) {
            free(g_dd_surfs[id].present_buf);
            memset(&g_dd_surfs[id], 0, sizeof(g_dd_surfs[id]));
        } else if (tag == 0xDD03U && id >= 1U && id < DD_MAX_PALS) {
            memset(&g_dd_pals[id], 0, sizeof(g_dd_pals[id]));
        } else if (tag == 0xDD04U && id >= 1U && id < DD_MAX_CLIPS) {
            memset(&g_dd_clips[id], 0, sizeof(g_dd_clips[id]));
        }
    }
    c->rax = rc;
}
static void dd_ok_1(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 1); c->rax = 0; }
static void dd_ok_2(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 2); c->rax = 0; }
static void dd_ok_3(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 3); c->rax = 0; }
static void dd_ok_4(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 4); c->rax = 0; }
static void dd_ok_5(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 5); c->rax = 0; }
static void dd_ok_6(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 6); c->rax = 0; }

/* ---- IDirectDrawClipper ---- */
static void ddc_GetHWnd(CPU64 *c, void *ud) {
    (void)ud;
    DDClip32 *cl = dd_clip_from_obj(x86_arg(c, 0));
    uint32_t out = x86_arg(c, 1); stdcall_clean(c, 2);
    if (cl && out) W32(out, cl->hwnd);
    c->rax = cl ? 0 : 0x80070057U;
}
static void ddc_SetHWnd(CPU64 *c, void *ud) {
    (void)ud;
    DDClip32 *cl = dd_clip_from_obj(x86_arg(c, 0));
    uint32_t hwnd = x86_arg(c, 2); stdcall_clean(c, 3);
    if (cl) cl->hwnd = hwnd;
    c->rax = cl ? 0 : 0x80070057U;
}

/* ---- IDirectDrawPalette ---- */
static void ddp_SetEntries(CPU64 *c, void *ud) {
    (void)ud;
    DDPal32 *pal = dd_pal_from_obj(x86_arg(c, 0));
    uint32_t start = x86_arg(c, 2), count = x86_arg(c, 3), src = x86_arg(c, 4);
    stdcall_clean(c, 5);
    if (pal && src) {
        const uint8_t *pe = (const uint8_t *)RT_PTR(src);
        for (uint32_t i = 0; i < count && start + i < 256U; i++) {
            uint32_t r = pe[i * 4U + 0U], g = pe[i * 4U + 1U], b = pe[i * 4U + 2U];
            pal->entries[start + i] = 0xFF000000U | (r << 16) | (g << 8) | b;
        }
    }
    c->rax = 0;
}
static void ddp_GetEntries(CPU64 *c, void *ud) {
    (void)ud;
    DDPal32 *pal = dd_pal_from_obj(x86_arg(c, 0));
    uint32_t start = x86_arg(c, 2), count = x86_arg(c, 3), dst = x86_arg(c, 4);
    stdcall_clean(c, 5);
    if (pal && dst) {
        uint8_t *pe = (uint8_t *)RT_PTR(dst);
        for (uint32_t i = 0; i < count && start + i < 256U; i++) {
            uint32_t argb = pal->entries[start + i];
            pe[i * 4U + 0U] = (uint8_t)((argb >> 16) & 0xFFU);
            pe[i * 4U + 1U] = (uint8_t)((argb >> 8) & 0xFFU);
            pe[i * 4U + 2U] = (uint8_t)(argb & 0xFFU);
            pe[i * 4U + 3U] = 0;
        }
    }
    c->rax = 0;
}

/* ---- IDirectDrawSurface / IDirectDrawSurface7 ---- */
static uint32_t dd_alloc_surface(uint32_t dev_id, int w, int h, int bpp, uint32_t caps) {
    int slot = -1;
    for (int i = 1; i < DD_MAX_SURFS; i++) {
        if (!g_dd_surfs[i].used) { slot = i; break; }
    }
    if (slot < 0) return 0;
    DDSurf32 *s = &g_dd_surfs[slot];
    memset(s, 0, sizeof(*s));
    s->used = 1;
    s->dev_id = dev_id;
    s->w = (w > 0) ? w : 640;
    s->h = (h > 0) ? h : 480;
    s->bpp = (bpp == 8 || bpp == 16 || bpp == 32) ? bpp : 32;
    s->caps = caps;
    int bpp_bytes = s->bpp / 8;
    s->pitch = ((s->w * bpp_bytes) + 3) & ~3;
    s->guest_pixels = rt_alloc32((size_t)s->pitch * (size_t)s->h);
    return com32_alloc_obj(g_vt_surf, (uint32_t)slot, 0xDD02U);
}

static void dds_Blt(CPU64 *c, void *ud) {
    (void)ud;
    DDSurf32 *dst = dd_surf_from_obj(x86_arg(c, 0));
    uint32_t drc = x86_arg(c, 1);
    DDSurf32 *src = dd_surf_from_obj(x86_arg(c, 2));
    uint32_t src_rc = x86_arg(c, 3);
    uint32_t flags = x86_arg(c, 4), fx = x86_arg(c, 5);
    stdcall_clean(c, 6);
    if (!dst || !dst->guest_pixels) { c->rax = 0x80070057U; return; }
    int raw_dx0 = drc ? (int)(int32_t)R32(drc + 0) : 0;
    int raw_dy0 = drc ? (int)(int32_t)R32(drc + 4) : 0;
    int raw_dx1 = drc ? (int)(int32_t)R32(drc + 8) : dst->w;
    int raw_dy1 = drc ? (int)(int32_t)R32(drc + 12) : dst->h;
    int dx0 = (raw_dx0 < 0) ? 0 : raw_dx0;
    int dy0 = (raw_dy0 < 0) ? 0 : raw_dy0;
    int dx1 = (raw_dx1 > dst->w) ? dst->w : raw_dx1;
    int dy1 = (raw_dy1 > dst->h) ? dst->h : raw_dy1;
    if (dx0 >= dx1 || dy0 >= dy1) { c->rax = 0; return; }
    uint8_t *dp = (uint8_t *)RT_PTR(dst->guest_pixels);
    if ((flags & DDBLT_COLORFILL) && fx) {
        uint32_t fill = R32(fx + 80U); /* DDBLTFX::dwFillColor */
        for (int y = dy0; y < dy1; y++) {
            uint8_t *row = dp + (size_t)y * (size_t)dst->pitch;
            if (dst->bpp == 8) memset(row + dx0, (int)(fill & 0xFFU), (size_t)(dx1 - dx0));
            else if (dst->bpp == 16) {
                uint16_t *r16 = (uint16_t *)row;
                for (int x = dx0; x < dx1; x++) r16[x] = (uint16_t)fill;
            } else {
                uint32_t *r32 = (uint32_t *)row;
                for (int x = dx0; x < dx1; x++) r32[x] = fill;
            }
        }
    } else if (src && src->guest_pixels && dst->bpp == src->bpp) {
        int sx0 = src_rc ? (int)(int32_t)R32(src_rc + 0) : 0;
        int sy0 = src_rc ? (int)(int32_t)R32(src_rc + 4) : 0;
        int sx1 = src_rc ? (int)(int32_t)R32(src_rc + 8) : src->w;
        int sy1 = src_rc ? (int)(int32_t)R32(src_rc + 12) : src->h;
        int sw = sx1 - sx0, sh = sy1 - sy0, dw = raw_dx1 - raw_dx0, dh = raw_dy1 - raw_dy0;
        if (sw > 0 && sh > 0 && dw > 0 && dh > 0) {
            const uint8_t *sp = (const uint8_t *)RT_PTR(src->guest_pixels);
            int use_ck = (flags & DDBLT_KEYSRC) && src->has_ckey;
            int rev_y = (src == dst && raw_dy0 > sy0);
            int rev_x = (src == dst && raw_dx0 > sx0);
            for (int yi = 0; yi < dy1 - dy0; yi++) {
                int ty = rev_y ? (dy1 - 1 - yi) : (dy0 + yi);
                int fy = sy0 + (int)(((int64_t)(ty - raw_dy0) * sh) / dh);
                if (fy < 0 || fy >= src->h) continue;
                for (int xi = 0; xi < dx1 - dx0; xi++) {
                    int tx = rev_x ? (dx1 - 1 - xi) : (dx0 + xi);
                    int fx_i = sx0 + (int)(((int64_t)(tx - raw_dx0) * sw) / dw);
                    if (fx_i < 0 || fx_i >= src->w) continue;
                    if (dst->bpp == 32) {
                        uint32_t p = ((const uint32_t *)(sp + (size_t)fy * (size_t)src->pitch))[fx_i];
                        if (use_ck && p >= src->ckey_lo && p <= src->ckey_hi) continue;
                        ((uint32_t *)(dp + (size_t)ty * (size_t)dst->pitch))[tx] = p;
                    } else if (dst->bpp == 16) {
                        uint16_t p = ((const uint16_t *)(sp + (size_t)fy * (size_t)src->pitch))[fx_i];
                        if (use_ck && p >= src->ckey_lo && p <= src->ckey_hi) continue;
                        ((uint16_t *)(dp + (size_t)ty * (size_t)dst->pitch))[tx] = p;
                    } else {
                        uint8_t p = sp[(size_t)fy * (size_t)src->pitch + (size_t)fx_i];
                        if (use_ck && p >= src->ckey_lo && p <= src->ckey_hi) continue;
                        dp[(size_t)ty * (size_t)dst->pitch + (size_t)tx] = p;
                    }
                }
            }
        }
    }
    if (dst->caps & DDSCAPS_PRIMARY) dd_present_surface(dst);
    c->rax = 0;
}

static void dds_BltFast(CPU64 *c, void *ud) {
    (void)ud;
    DDSurf32 *dst = dd_surf_from_obj(x86_arg(c, 0));
    int dx = (int)x86_arg(c, 1), dy = (int)x86_arg(c, 2);
    DDSurf32 *src = dd_surf_from_obj(x86_arg(c, 3));
    uint32_t src_rc = x86_arg(c, 4), trans = x86_arg(c, 5);
    stdcall_clean(c, 6);
    if (!dst || !src || !dst->guest_pixels || !src->guest_pixels || dst->bpp != src->bpp) { c->rax = 0; return; }
    int sx0 = src_rc ? (int)(int32_t)R32(src_rc + 0) : 0;
    int sy0 = src_rc ? (int)(int32_t)R32(src_rc + 4) : 0;
    int sx1 = src_rc ? (int)(int32_t)R32(src_rc + 8) : src->w;
    int sy1 = src_rc ? (int)(int32_t)R32(src_rc + 12) : src->h;
    int bw = sx1 - sx0, bh = sy1 - sy0;
    const uint8_t *sp = (const uint8_t *)RT_PTR(src->guest_pixels);
    uint8_t *dp = (uint8_t *)RT_PTR(dst->guest_pixels);
    int use_ck = (trans & DDBLTFAST_SRCCK) && src->has_ckey;
    int rev_y = (src == dst && dy > sy0);
    int rev_x = (src == dst && dx > sx0);
    for (int yi = 0; yi < bh; yi++) {
        int y = rev_y ? (bh - 1 - yi) : yi;
        int ty = dy + y, fy = sy0 + y;
        if (ty < 0 || ty >= dst->h || fy < 0 || fy >= src->h) continue;
        for (int xi = 0; xi < bw; xi++) {
            int x = rev_x ? (bw - 1 - xi) : xi;
            int tx = dx + x, fx_i = sx0 + x;
            if (tx < 0 || tx >= dst->w || fx_i < 0 || fx_i >= src->w) continue;
            if (dst->bpp == 32) {
                uint32_t p = ((const uint32_t *)(sp + (size_t)fy * (size_t)src->pitch))[fx_i];
                if (use_ck && p >= src->ckey_lo && p <= src->ckey_hi) continue;
                ((uint32_t *)(dp + (size_t)ty * (size_t)dst->pitch))[tx] = p;
            } else if (dst->bpp == 16) {
                uint16_t p = ((const uint16_t *)(sp + (size_t)fy * (size_t)src->pitch))[fx_i];
                if (use_ck && p >= src->ckey_lo && p <= src->ckey_hi) continue;
                ((uint16_t *)(dp + (size_t)ty * (size_t)dst->pitch))[tx] = p;
            } else {
                uint8_t p = sp[(size_t)fy * (size_t)src->pitch + (size_t)fx_i];
                if (use_ck && p >= src->ckey_lo && p <= src->ckey_hi) continue;
                dp[(size_t)ty * (size_t)dst->pitch + (size_t)tx] = p;
            }
        }
    }
    if (dst->caps & DDSCAPS_PRIMARY) dd_present_surface(dst);
    c->rax = 0;
}

static void dds_Flip(CPU64 *c, void *ud) {
    (void)ud;
    DDSurf32 *front = dd_surf_from_obj(x86_arg(c, 0));
    stdcall_clean(c, 3);
    if (front && front->backbuf_obj) {
        DDSurf32 *back = dd_surf_from_obj(front->backbuf_obj);
        if (back && back->guest_pixels && front->guest_pixels && back->pitch == front->pitch && back->h == front->h) {
            uint32_t tmp = front->guest_pixels;
            front->guest_pixels = back->guest_pixels;
            back->guest_pixels = tmp;
        }
    }
    if (front) dd_present_surface(front);
    c->rax = 0;
}

static void dds_GetAttachedSurface(CPU64 *c, void *ud) {
    (void)ud;
    DDSurf32 *s = dd_surf_from_obj(x86_arg(c, 0));
    uint32_t out_pp = x86_arg(c, 2); stdcall_clean(c, 3);
    if (!s || !s->backbuf_obj || !out_pp) { c->rax = 0x887600FFU; return; }
    W32(out_pp, s->backbuf_obj);
    c->rax = 0;
}

static void dds_Lock(CPU64 *c, void *ud) {
    (void)ud;
    DDSurf32 *s = dd_surf_from_obj(x86_arg(c, 0));
    uint32_t ddsd = x86_arg(c, 2); stdcall_clean(c, 5);
    if (!s || !ddsd) { c->rax = 0x80070057U; return; }
    W32(ddsd + 4, DDSD_WIDTH | DDSD_HEIGHT | DDSD_PITCH | DDSD_PIXELFORMAT | DDSD_CAPS);
    W32(ddsd + 8, (uint32_t)s->h);
    W32(ddsd + 12, (uint32_t)s->w);
    W32(ddsd + 16, (uint32_t)s->pitch);
    W32(ddsd + 36, s->guest_pixels);
    dd_fill_pixelformat(ddsd + 72U, s->bpp);
    W32(ddsd + 104, s->caps);
    c->rax = 0;
}

static void dds_Unlock(CPU64 *c, void *ud) {
    (void)ud;
    DDSurf32 *s = dd_surf_from_obj(x86_arg(c, 0)); stdcall_clean(c, 2);
    if (s && (s->caps & DDSCAPS_PRIMARY)) dd_present_surface(s);
    c->rax = 0;
}

static void dds_GetSurfaceDesc(CPU64 *c, void *ud) {
    (void)ud;
    DDSurf32 *s = dd_surf_from_obj(x86_arg(c, 0));
    uint32_t ddsd = x86_arg(c, 1); stdcall_clean(c, 2);
    if (!s || !ddsd) { c->rax = 0x80070057U; return; }
    W32(ddsd + 4, DDSD_WIDTH | DDSD_HEIGHT | DDSD_PITCH | DDSD_PIXELFORMAT | DDSD_CAPS);
    W32(ddsd + 8, (uint32_t)s->h);
    W32(ddsd + 12, (uint32_t)s->w);
    W32(ddsd + 16, (uint32_t)s->pitch);
    dd_fill_pixelformat(ddsd + 72U, s->bpp);
    W32(ddsd + 104, s->caps);
    c->rax = 0;
}

static void dds_GetPixelFormat(CPU64 *c, void *ud) {
    (void)ud;
    DDSurf32 *s = dd_surf_from_obj(x86_arg(c, 0));
    uint32_t pf = x86_arg(c, 1); stdcall_clean(c, 2);
    if (s && pf) dd_fill_pixelformat(pf, s->bpp);
    c->rax = s ? 0 : 0x80070057U;
}
static void dds_SetColorKey(CPU64 *c, void *ud) {
    (void)ud;
    DDSurf32 *s = dd_surf_from_obj(x86_arg(c, 0));
    uint32_t ck = x86_arg(c, 2); stdcall_clean(c, 3);
    if (s && ck) { s->ckey_lo = R32(ck); s->ckey_hi = R32(ck + 4U); s->has_ckey = 1; }
    c->rax = 0;
}
static void dds_SetPalette(CPU64 *c, void *ud) {
    (void)ud;
    DDSurf32 *s = dd_surf_from_obj(x86_arg(c, 0));
    uint32_t pal_obj = x86_arg(c, 1); stdcall_clean(c, 2);
    if (s) s->pal_id = pal_obj ? R32(pal_obj + 4U) : 0;
    c->rax = 0;
}
static void dds_SetClipper(CPU64 *c, void *ud) {
    (void)ud;
    DDSurf32 *s = dd_surf_from_obj(x86_arg(c, 0));
    uint32_t clip_obj = x86_arg(c, 1); stdcall_clean(c, 2);
    if (s) s->clip_id = clip_obj ? R32(clip_obj + 4U) : 0;
    c->rax = 0;
}

/* ---- IDirectDraw / IDirectDraw7 ---- */
static void dd_CreateClipper(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 2); stdcall_clean(c, 4);
    for (int i = 1; i < DD_MAX_CLIPS; i++) {
        if (!g_dd_clips[i].used) {
            memset(&g_dd_clips[i], 0, sizeof(g_dd_clips[i]));
            g_dd_clips[i].used = 1;
            if (out) W32(out, com32_alloc_obj(g_vt_clip, (uint32_t)i, 0xDD04U));
            c->rax = 0;
            return;
        }
    }
    c->rax = 0x8007000EU;
}
static void dd_CreatePalette(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t tbl = x86_arg(c, 2), out = x86_arg(c, 3); stdcall_clean(c, 5);
    for (int i = 1; i < DD_MAX_PALS; i++) {
        if (!g_dd_pals[i].used) {
            memset(&g_dd_pals[i], 0, sizeof(g_dd_pals[i]));
            g_dd_pals[i].used = 1;
            if (tbl) {
                const uint8_t *pe = (const uint8_t *)RT_PTR(tbl);
                for (int k = 0; k < 256; k++) {
                    g_dd_pals[i].entries[k] = 0xFF000000U | ((uint32_t)pe[k * 4] << 16) |
                                              ((uint32_t)pe[k * 4 + 1] << 8) | pe[k * 4 + 2];
                }
            }
            if (out) W32(out, com32_alloc_obj(g_vt_pal, (uint32_t)i, 0xDD03U));
            c->rax = 0;
            return;
        }
    }
    c->rax = 0x8007000EU;
}
static void dd_CreateSurface(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t dev_obj = x86_arg(c, 0), ddsd = x86_arg(c, 1), out = x86_arg(c, 2);
    stdcall_clean(c, 4);
    DDDev32 *dev = dd_dev_from_obj(dev_obj);
    if (!dev || !ddsd || !out) { c->rax = 0x80070057U; return; }
    uint32_t dev_id = R32(dev_obj + 4U);
    uint32_t flags = R32(ddsd + 4U);
    uint32_t caps = (flags & DDSD_CAPS) ? R32(ddsd + 104U) : 0U;
    int w = (flags & DDSD_WIDTH) ? (int)R32(ddsd + 12U) : dev->mode_w;
    int h = (flags & DDSD_HEIGHT) ? (int)R32(ddsd + 8U) : dev->mode_h;
    int bpp = (flags & DDSD_PIXELFORMAT) ? (int)R32(ddsd + 72U + 12U) : dev->mode_bpp;
    if (w <= 0 || h <= 0) win32_ui32_get_client_size(dev->hwnd, &w, &h);
    if (bpp != 8 && bpp != 16 && bpp != 32) bpp = dev->mode_bpp;
    uint32_t sobj = dd_alloc_surface(dev_id, w, h, bpp, caps);
    if (!sobj) { c->rax = 0x8007000EU; return; }
    if ((caps & DDSCAPS_PRIMARY) && ((flags & DDSD_BACKBUFFER) || (caps & DDSCAPS_COMPLEX))) {
        DDSurf32 *ps = dd_surf_from_obj(sobj);
        if (ps) ps->backbuf_obj = dd_alloc_surface(dev_id, w, h, bpp, 0x00000004U /* DDSCAPS_BACKBUFFER */);
    }
    if (caps & DDSCAPS_PRIMARY) dev->primary_obj = sobj;
    W32(out, sobj);
    c->rax = 0;
}
static void dd_GetDisplayMode(CPU64 *c, void *ud) {
    (void)ud;
    DDDev32 *dev = dd_dev_from_obj(x86_arg(c, 0));
    uint32_t ddsd = x86_arg(c, 1); stdcall_clean(c, 2);
    if (dev && ddsd) {
        W32(ddsd + 4, DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT);
        W32(ddsd + 8, (uint32_t)dev->mode_h);
        W32(ddsd + 12, (uint32_t)dev->mode_w);
        dd_fill_pixelformat(ddsd + 72U, dev->mode_bpp);
    }
    c->rax = 0;
}
static void dd_SetCooperativeLevel(CPU64 *c, void *ud) {
    (void)ud;
    DDDev32 *dev = dd_dev_from_obj(x86_arg(c, 0));
    uint32_t hwnd = x86_arg(c, 1), fl = x86_arg(c, 2); stdcall_clean(c, 3);
    if (dev) {
        dev->hwnd = hwnd; dev->coop_flags = fl;
        if (hwnd) win32_ui32_get_client_size(hwnd, &dev->mode_w, &dev->mode_h);
    }
    c->rax = 0;
}
static void dd1_SetDisplayMode(CPU64 *c, void *ud) {
    (void)ud;
    DDDev32 *dev = dd_dev_from_obj(x86_arg(c, 0));
    int w = (int)x86_arg(c, 1), h = (int)x86_arg(c, 2), bpp = (int)x86_arg(c, 3);
    stdcall_clean(c, 4);
    if (dev && w > 0 && h > 0) { dev->mode_w = w; dev->mode_h = h; dev->mode_bpp = bpp ? bpp : 32; }
    c->rax = 0;
}
static void dd7_SetDisplayMode(CPU64 *c, void *ud) {
    (void)ud;
    DDDev32 *dev = dd_dev_from_obj(x86_arg(c, 0));
    int w = (int)x86_arg(c, 1), h = (int)x86_arg(c, 2), bpp = (int)x86_arg(c, 3);
    stdcall_clean(c, 6);
    if (dev && w > 0 && h > 0) { dev->mode_w = w; dev->mode_h = h; dev->mode_bpp = bpp ? bpp : 32; }
    c->rax = 0;
}
static void dd_GetAvailableVidMem(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t pTot = x86_arg(c, 2), pFree = x86_arg(c, 3); stdcall_clean(c, 4);
    if (pTot) W32(pTot, 256U * 1024U * 1024U);
    if (pFree) W32(pFree, 256U * 1024U * 1024U);
    c->rax = 0;
}

static void dd_init_vtables(void) {
    if (g_vt_dd1) return;
    static const RTShimFn dd1_fns[23] = {
        dd_unk_QI, dd_unk_AddRef, dd_unk_Release,
        dd_ok_1, dd_CreateClipper, dd_CreatePalette, dd_CreateSurface, dd_ok_3,
        dd_ok_5, dd_ok_5, dd_ok_1, dd_ok_3, dd_GetDisplayMode, dd_ok_3,
        dd_ok_2, dd_ok_2, dd_ok_2, dd_ok_2, dd_ok_2, dd_ok_1,
        dd_SetCooperativeLevel, dd1_SetDisplayMode, dd_ok_3
    };
    static const RTShimFn dd7_fns[30] = {
        dd_unk_QI, dd_unk_AddRef, dd_unk_Release,
        dd_ok_1, dd_CreateClipper, dd_CreatePalette, dd_CreateSurface, dd_ok_3,
        dd_ok_5, dd_ok_5, dd_ok_1, dd_ok_3, dd_GetDisplayMode, dd_ok_3,
        dd_ok_2, dd_ok_2, dd_ok_2, dd_ok_2, dd_ok_2, dd_ok_1,
        dd_SetCooperativeLevel, dd7_SetDisplayMode, dd_ok_3,
        dd_GetAvailableVidMem, dd_ok_3, dd_ok_1, dd_ok_1, dd_ok_3, dd_ok_4, dd_ok_3
    };
    static const RTShimFn surf_fns[49] = {
        dd_unk_QI, dd_unk_AddRef, dd_unk_Release,
        dd_ok_2, dd_ok_2, dds_Blt, dd_ok_4, dds_BltFast,
        dd_ok_3, dd_ok_3, dd_ok_4, dds_Flip, dds_GetAttachedSurface,
        dd_ok_2, dd_ok_2, dd_ok_2, dd_ok_3, dd_ok_2, dd_ok_2, dd_ok_3, dd_ok_2,
        dds_GetPixelFormat, dds_GetSurfaceDesc, dd_ok_3, dd_ok_1,
        dds_Lock, dd_ok_2, dd_ok_1, dds_SetClipper, dds_SetColorKey,
        dd_ok_3, dds_SetPalette, dds_Unlock,
        dd_ok_6, dd_ok_2, dd_ok_3, dd_ok_2, dd_ok_2, dd_ok_2, dd_ok_3,
        dd_ok_5, dd_ok_4, dd_ok_2, dd_ok_2, dd_ok_1, dd_ok_2, dd_ok_2, dd_ok_2, dd_ok_2
    };
    static const RTShimFn pal_fns[7] = {
        dd_unk_QI, dd_unk_AddRef, dd_unk_Release,
        dd_ok_2, ddp_GetEntries, dd_ok_4, ddp_SetEntries
    };
    static const RTShimFn clip_fns[9] = {
        dd_unk_QI, dd_unk_AddRef, dd_unk_Release,
        dd_ok_4, ddc_GetHWnd, dd_ok_3, dd_ok_2, dd_ok_3, ddc_SetHWnd
    };
    g_vt_dd1  = com32_build_vtable("IDirectDraw", dd1_fns, 23);
    g_vt_dd7  = com32_build_vtable("IDirectDraw7", dd7_fns, 30);
    g_vt_surf = com32_build_vtable("IDirectDrawSurface7", surf_fns, 49);
    g_vt_pal  = com32_build_vtable("IDirectDrawPalette", pal_fns, 7);
    g_vt_clip = com32_build_vtable("IDirectDrawClipper", clip_fns, 9);
}

static uint32_t dd_create_dev(int is_v7) {
    dd_init_vtables();
    for (int i = 1; i < DD_MAX_DEVS; i++) {
        if (!g_dd_devs[i].used) {
            memset(&g_dd_devs[i], 0, sizeof(g_dd_devs[i]));
            g_dd_devs[i].used = 1;
            g_dd_devs[i].is_v7 = is_v7;
            g_dd_devs[i].mode_w = 640;
            g_dd_devs[i].mode_h = 480;
            g_dd_devs[i].mode_bpp = 32;
            return com32_alloc_obj(is_v7 ? g_vt_dd7 : g_vt_dd1, (uint32_t)i, 0xDD01U);
        }
    }
    return 0;
}

static void s32_DirectDrawCreate(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t pp = x86_arg(c, 1); stdcall_clean(c, 3);
    uint32_t obj = dd_create_dev(0);
    if (pp) W32(pp, obj);
    c->rax = obj ? 0 : 0x8007000EU;
}
static void s32_DirectDrawCreateEx(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t pp = x86_arg(c, 1); stdcall_clean(c, 4);
    uint32_t obj = dd_create_dev(1);
    if (pp) W32(pp, obj);
    c->rax = obj ? 0 : 0x8007000EU;
}
static void s32_DirectDrawEnumerate(CPU64 *c, void *ud)   { (void)ud; stdcall_clean(c, 2); c->rax = 0; }
static void s32_DirectDrawEnumerateEx(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 3); c->rax = 0; }

static const Shim32Entry k_ddraw32_shims[] = {
    {"DirectDrawCreate", s32_DirectDrawCreate},
    {"DirectDrawCreateEx", s32_DirectDrawCreateEx},
    {"DirectDrawEnumerateA", s32_DirectDrawEnumerate},
    {"DirectDrawEnumerateW", s32_DirectDrawEnumerate},
    {"DirectDrawEnumerateExA", s32_DirectDrawEnumerateEx},
    {"DirectDrawEnumerateExW", s32_DirectDrawEnumerateEx},
};

void rt_register_ddraw32(void) {
    rt_register_table32(k_ddraw32_shims, sizeof(k_ddraw32_shims) / sizeof(k_ddraw32_shims[0]));
}
#endif
