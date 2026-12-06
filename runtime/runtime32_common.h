#ifndef ELF64_RECOMP_RUNTIME32_COMMON_H
#define ELF64_RECOMP_RUNTIME32_COMMON_H

#ifdef ELF64_ARCH32

#include "runtime64.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* 32-bit x86 cdecl / stdcall stack argument helpers.
 * At shim entry, [esp] = 32-bit return address, [esp+4] = arg0, [esp+8] = arg1, ... */
static inline uint32_t x86_arg(const CPU64 *c, int idx) {
    return R32((uint32_t)(c->rsp + 4U + (uint32_t)idx * 4U));
}

static inline float x86_arg_f32(const CPU64 *c, int idx) {
    uint32_t bits = x86_arg(c, idx);
    float f = 0.0f;
    memcpy(&f, &bits, 4);
    return f;
}

static inline const char *x86_cstr(uint32_t ptr) {
    return ptr ? (const char *)RT_PTR(ptr) : NULL;
}

static inline void stdcall_clean(CPU64 *c, int nargs) {
    uint32_t ret = R32((uint32_t)c->rsp);
    c->rsp = (uint32_t)(c->rsp + (uint32_t)nargs * 4U);
    W32((uint32_t)c->rsp, ret);
}

/* UTF-16LE <-> UTF-8 helpers operating on 32-bit guest virtual addresses. */
static inline size_t x86_w16_to_u8(uint32_t wptr, char *dst, size_t cap) {
    if (!dst || cap == 0) return 0;
    if (!wptr) { dst[0] = '\0'; return 0; }
    const uint16_t *src = (const uint16_t *)RT_PTR(wptr);
    size_t out = 0;
    while (*src) {
        uint32_t cp = *src++;
        if (cp >= 0xD800U && cp <= 0xDBFFU && src[0] >= 0xDC00U && src[0] <= 0xDFFFU) {
            cp = 0x10000U + (((cp - 0xD800U) << 10) | ((uint32_t)(*src++) - 0xDC00U));
        }
        if (cp < 0x80U) {
            if (out + 1 >= cap) break;
            dst[out++] = (char)cp;
        } else if (cp < 0x800U) {
            if (out + 2 >= cap) break;
            dst[out++] = (char)(0xC0U | (cp >> 6));
            dst[out++] = (char)(0x80U | (cp & 0x3FU));
        } else if (cp < 0x10000U) {
            if (out + 3 >= cap) break;
            dst[out++] = (char)(0xE0U | (cp >> 12));
            dst[out++] = (char)(0x80U | ((cp >> 6) & 0x3FU));
            dst[out++] = (char)(0x80U | (cp & 0x3FU));
        } else {
            if (out + 4 >= cap) break;
            dst[out++] = (char)(0xF0U | (cp >> 18));
            dst[out++] = (char)(0x80U | ((cp >> 12) & 0x3FU));
            dst[out++] = (char)(0x80U | ((cp >> 6) & 0x3FU));
            dst[out++] = (char)(0x80U | (cp & 0x3FU));
        }
    }
    dst[out] = '\0';
    return out;
}

static inline size_t x86_u8_to_w16(const char *src, uint32_t wptr, size_t cap) {
    if (!wptr || cap == 0) return 0;
    uint16_t *dst = (uint16_t *)RT_PTR(wptr);
    if (!src) { dst[0] = 0; return 0; }
    const uint8_t *s = (const uint8_t *)src;
    size_t out = 0;
    while (*s && out + 1 < cap) {
        uint8_t b0 = *s++;
        uint32_t cp;
        if (b0 < 0x80U) cp = b0;
        else if ((b0 & 0xE0U) == 0xC0U && (s[0] & 0xC0U) == 0x80U) {
            cp = ((uint32_t)(b0 & 0x1FU) << 6) | (uint32_t)(s[0] & 0x3FU);
            s += 1;
        } else if ((b0 & 0xF0U) == 0xE0U && (s[0] & 0xC0U) == 0x80U && (s[1] & 0xC0U) == 0x80U) {
            cp = ((uint32_t)(b0 & 0x0FU) << 12) | ((uint32_t)(s[0] & 0x3FU) << 6) | (uint32_t)(s[1] & 0x3FU);
            s += 2;
        } else if ((b0 & 0xF8U) == 0xF0U && (s[0] & 0xC0U) == 0x80U &&
                   (s[1] & 0xC0U) == 0x80U && (s[2] & 0xC0U) == 0x80U) {
            cp = ((uint32_t)(b0 & 0x07U) << 18) | ((uint32_t)(s[0] & 0x3FU) << 12) |
                 ((uint32_t)(s[1] & 0x3FU) << 6) | (uint32_t)(s[2] & 0x3FU);
            s += 3;
        } else cp = b0;
        if (cp <= 0xFFFFU) {
            dst[out++] = (uint16_t)cp;
        } else if (cp <= 0x10FFFFU) {
            if (out + 2 >= cap) break;
            cp -= 0x10000U;
            dst[out++] = (uint16_t)(0xD800U + (cp >> 10));
            dst[out++] = (uint16_t)(0xDC00U + (cp & 0x3FFU));
        }
    }
    dst[out] = 0;
    return out;
}

/* Declarative 32-bit shim registration table. */
typedef struct {
    const char *name;
    RTShimFn    fn;
} Shim32Entry;

static inline void rt_register_table32(const Shim32Entry *tbl, size_t count) {
    for (size_t i = 0; i < count; i++) {
        rt_register_shim(tbl[i].name, tbl[i].fn, NULL);
    }
}

/* 32-bit COM vtable/object builder (32-bit guest VA -> [vtable_va, host_id/tag]). */
static inline uint32_t com32_build_vtable(const char *prefix, const RTShimFn *fns, size_t count) {
    uint32_t vt = rt_alloc32(count * 4U);
    for (size_t i = 0; i < count; i++) {
        uint32_t thunk = fns[i] ? (uint32_t)rt_alloc_dynamic_thunk(prefix, fns[i], NULL) : 0U;
        W32(vt + (uint32_t)i * 4U, thunk);
    }
    return vt;
}

static inline uint32_t com32_alloc_obj(uint32_t vtable_va, uint32_t slot_id, uint32_t tag) {
    uint32_t obj = rt_alloc32(16U);
    W32(obj + 0U, vtable_va);
    W32(obj + 4U, slot_id);
    W32(obj + 8U, tag);
    W32(obj + 12U, 1U); /* refcount */
    return obj;
}

/* Cross-module 32-bit window presentation hooks (defined in win32_ui32.c). */
void     win32_ui32_get_client_size(uint32_t hwnd, int *out_w, int *out_h);
void     win32_ui32_present_argb(uint32_t hwnd, const uint32_t *argb, int w, int h, int pitch_px);
uint32_t win32_ui32_readback_pixel(uint32_t hwnd, int x, int y);
int      win32_ui32_is_headless(void);
void     win32_ui32_post_command(uint32_t hwnd, uint32_t cmd_id);

/* Native AppKit & CoreText UI bridge hooks (defined in mac_legacy32.m). */
int      mac32_native_alert(const char *caption, const char *text, uint32_t mb_type);
void     mac32_native_sync_win32_menu(uint32_t hwnd, const char **top_titles, int top_count,
                                      const char **item_titles, const uint32_t *item_ids,
                                      const int *item_top_idx, int item_count);
void     mac32_native_draw_text_argb(uint32_t *argb, int w, int h, int x, int y,
                                     const char *text, uint32_t color_argb);

/* 32-bit subsystem registration entry points. */
void rt_register_win32_ui32(void);
void rt_register_ddraw32(void);
void rt_register_d3d9_32(void);
void rt_register_mac_legacy32(void);

#endif /* ELF64_ARCH32 */
#endif /* ELF64_RECOMP_RUNTIME32_COMMON_H */
