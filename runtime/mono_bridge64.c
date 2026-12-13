/* Native ARM64 Mono bridge for statically recompiled Win64 Unity Mono games.
 *
 * Bridges mono-2.0-bdwgc.dll / mono.dll C API calls from lifted x86_64 Win64
 * guest code to a native ARM64 libmonosgen-2.0.dylib / libmonobdwgc-2.0.dylib
 * loaded dynamically via dlopen (zero link-time dependency on Mono).
 * Also provides bidirectional InternalCall trampolines so C# code in
 * Assembly-CSharp.dll can call back into lifted x86_64 guest functions. */

#ifndef ELF64_ARCH32
#include "runtime64.h"

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void *g_mono_dl = NULL;
static int   g_mono_tried = 0;

static void *mono_load_lib(void) {
    if (g_mono_tried) return g_mono_dl;
    g_mono_tried = 1;
    const char *env = getenv("ELF64_MONO_DYLIB");
    const char *cands[] = {
        env,
        "/opt/homebrew/opt/mono/lib/libmonosgen-2.0.dylib",
        "/opt/homebrew/lib/libmonosgen-2.0.dylib",
        "/usr/local/opt/mono/lib/libmonosgen-2.0.dylib",
        "/Library/Frameworks/Mono.framework/Versions/Current/lib/libmonosgen-2.0.dylib",
        "libmonobdwgc-2.0.dylib",
        "libmonosgen-2.0.dylib",
    };
    for (size_t i = 0; i < sizeof(cands) / sizeof(cands[0]); i++) {
        if (!cands[i] || !cands[i][0]) continue;
        void *h = dlopen(cands[i], RTLD_NOW | RTLD_GLOBAL);
        if (h) {
            g_mono_dl = h;
            return h;
        }
    }
    return NULL;
}

static void *mono_sym(const char *name) {
    void *h = mono_load_lib();
    return h ? dlsym(h, name) : NULL;
}

/* ---- Bidirectional C# InternalCall -> lifted Win64 x86_64 trampoline table ---- */
#define MONO_MAX_ICALLS 64
static uint64_t g_mono_icall_targets[MONO_MAX_ICALLS];
static size_t   g_mono_icall_count = 0;
static __thread CPU64 *g_mono_tls_cpu = NULL;

static uint64_t mono_icall_dispatch(size_t slot, uint64_t a0, uint64_t a1, uint64_t a2,
                                    uint64_t a3, uint64_t a4, uint64_t a5) {
    uint64_t target = g_mono_icall_targets[slot];
    if (!target) return 0;
    CPU64 *c = g_mono_tls_cpu;
    CPU64 local_cpu;
    if (!c) {
        rt_init_thread_cpu(&local_cpu, 4 * 1024 * 1024);
        c = &local_cpu;
    }
    return rt_invoke_win64(c, target, a0, a1, a2, a3, a4, a5);
}

#define DEFINE_ICALL_TRAMP(N) \
    static uint64_t mono_icall_tramp_##N(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5) { \
        return mono_icall_dispatch(N, a0, a1, a2, a3, a4, a5); \
    }

DEFINE_ICALL_TRAMP(0)  DEFINE_ICALL_TRAMP(1)  DEFINE_ICALL_TRAMP(2)  DEFINE_ICALL_TRAMP(3)
DEFINE_ICALL_TRAMP(4)  DEFINE_ICALL_TRAMP(5)  DEFINE_ICALL_TRAMP(6)  DEFINE_ICALL_TRAMP(7)
DEFINE_ICALL_TRAMP(8)  DEFINE_ICALL_TRAMP(9)  DEFINE_ICALL_TRAMP(10) DEFINE_ICALL_TRAMP(11)
DEFINE_ICALL_TRAMP(12) DEFINE_ICALL_TRAMP(13) DEFINE_ICALL_TRAMP(14) DEFINE_ICALL_TRAMP(15)
DEFINE_ICALL_TRAMP(16) DEFINE_ICALL_TRAMP(17) DEFINE_ICALL_TRAMP(18) DEFINE_ICALL_TRAMP(19)
DEFINE_ICALL_TRAMP(20) DEFINE_ICALL_TRAMP(21) DEFINE_ICALL_TRAMP(22) DEFINE_ICALL_TRAMP(23)
DEFINE_ICALL_TRAMP(24) DEFINE_ICALL_TRAMP(25) DEFINE_ICALL_TRAMP(26) DEFINE_ICALL_TRAMP(27)
DEFINE_ICALL_TRAMP(28) DEFINE_ICALL_TRAMP(29) DEFINE_ICALL_TRAMP(30) DEFINE_ICALL_TRAMP(31)

typedef uint64_t (*MonoIcallTrampFn)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
static const MonoIcallTrampFn k_icall_tramps[32] = {
    mono_icall_tramp_0,  mono_icall_tramp_1,  mono_icall_tramp_2,  mono_icall_tramp_3,
    mono_icall_tramp_4,  mono_icall_tramp_5,  mono_icall_tramp_6,  mono_icall_tramp_7,
    mono_icall_tramp_8,  mono_icall_tramp_9,  mono_icall_tramp_10, mono_icall_tramp_11,
    mono_icall_tramp_12, mono_icall_tramp_13, mono_icall_tramp_14, mono_icall_tramp_15,
    mono_icall_tramp_16, mono_icall_tramp_17, mono_icall_tramp_18, mono_icall_tramp_19,
    mono_icall_tramp_20, mono_icall_tramp_21, mono_icall_tramp_22, mono_icall_tramp_23,
    mono_icall_tramp_24, mono_icall_tramp_25, mono_icall_tramp_26, mono_icall_tramp_27,
    mono_icall_tramp_28, mono_icall_tramp_29, mono_icall_tramp_30, mono_icall_tramp_31,
};

/* Win64 stack arg helpers (rsp points at return address; [rsp+0x28]=arg4, [rsp+0x30]=arg5) */
static inline uint64_t m_w64_arg4(CPU64 *c) { return R64(c->rsp + 0x28ULL); }
static inline uint64_t m_w64_arg5(CPU64 *c) { return R64(c->rsp + 0x30ULL); }

/* ---- Generic forwarders for 0..6 integer/pointer arguments ---- */
static void m_fwd0(CPU64 *c, void *ud) {
    typedef uint64_t (*Fn)(void);
    Fn fn = (Fn)mono_sym((const char *)ud);
    g_mono_tls_cpu = c;
    c->rax = fn ? fn() : 0;
}
static void m_fwd1(CPU64 *c, void *ud) {
    typedef uint64_t (*Fn)(uint64_t);
    Fn fn = (Fn)mono_sym((const char *)ud);
    g_mono_tls_cpu = c;
    c->rax = fn ? fn(c->rcx) : 0;
}
static void m_fwd2(CPU64 *c, void *ud) {
    typedef uint64_t (*Fn)(uint64_t, uint64_t);
    Fn fn = (Fn)mono_sym((const char *)ud);
    g_mono_tls_cpu = c;
    c->rax = fn ? fn(c->rcx, c->rdx) : 0;
}
static void m_fwd3(CPU64 *c, void *ud) {
    typedef uint64_t (*Fn)(uint64_t, uint64_t, uint64_t);
    Fn fn = (Fn)mono_sym((const char *)ud);
    g_mono_tls_cpu = c;
    c->rax = fn ? fn(c->rcx, c->rdx, c->r8) : 0;
}
static void m_fwd4(CPU64 *c, void *ud) {
    typedef uint64_t (*Fn)(uint64_t, uint64_t, uint64_t, uint64_t);
    Fn fn = (Fn)mono_sym((const char *)ud);
    g_mono_tls_cpu = c;
    c->rax = fn ? fn(c->rcx, c->rdx, c->r8, c->r9) : 0;
}
static void m_fwd6(CPU64 *c, void *ud) {
    typedef uint64_t (*Fn)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
    Fn fn = (Fn)mono_sym((const char *)ud);
    g_mono_tls_cpu = c;
    c->rax = fn ? fn(c->rcx, c->rdx, c->r8, c->r9, m_w64_arg4(c), m_w64_arg5(c)) : 0;
}

static void m_add_internal_call(CPU64 *c, void *ud) {
    (void)ud;
    typedef void (*AddFn)(const char *, const void *);
    AddFn fn = (AddFn)mono_sym("mono_add_internal_call");
    const char *name = (const char *)(uintptr_t)c->rcx;
    uint64_t guest_fn = c->rdx;
    if (!fn || !name || !guest_fn) return;
    if (rt_is_lifted_code(guest_fn) && g_mono_icall_count < 32) {
        size_t slot = g_mono_icall_count++;
        g_mono_icall_targets[slot] = guest_fn;
        fn(name, (const void *)(uintptr_t)k_icall_tramps[slot]);
    } else {
        fn(name, (const void *)(uintptr_t)guest_fn);
    }
}

void rt_register_mono_bridge64(void) {
    #define M0(nm) rt_register_shim(nm, m_fwd0, (void *)(nm))
    #define M1(nm) rt_register_shim(nm, m_fwd1, (void *)(nm))
    #define M2(nm) rt_register_shim(nm, m_fwd2, (void *)(nm))
    #define M3(nm) rt_register_shim(nm, m_fwd3, (void *)(nm))
    #define M4(nm) rt_register_shim(nm, m_fwd4, (void *)(nm))
    #define M6(nm) rt_register_shim(nm, m_fwd6, (void *)(nm))

    /* Domain, JIT & Assembly loading */
    M1("mono_jit_init");
    M2("mono_jit_init_version");
    M1("mono_jit_cleanup");
    M2("mono_set_dirs");
    M1("mono_set_assemblies_path");
    M1("mono_config_parse");
    M1("mono_jit_set_aot_mode");
    M0("mono_domain_get");
    M0("mono_get_root_domain");
    M2("mono_domain_set");
    M2("mono_domain_assembly_open");
    M1("mono_assembly_get_image");
    M6("mono_image_open_from_data_full");
    M1("mono_image_close");

    /* Reflection, objects & invocation */
    M3("mono_class_from_name");
    M3("mono_class_get_method_from_name");
    M2("mono_class_get_field_from_name");
    M3("mono_field_get_value");
    M3("mono_field_set_value");
    M4("mono_runtime_invoke");
    M2("mono_object_new");
    M1("mono_runtime_object_init");
    M1("mono_object_unbox");
    M1("mono_object_get_class");

    /* Strings, arrays, GC & threads */
    M2("mono_string_new");
    M3("mono_string_new_len");
    M1("mono_string_to_utf8");
    M1("mono_string_chars");
    M1("mono_string_length");
    M1("mono_free");
    M3("mono_array_new");
    M1("mono_array_length");
    M3("mono_array_addr_with_size");
    M1("mono_gc_collect");
    M1("mono_thread_attach");
    M1("mono_thread_detach");
    M0("mono_thread_current");

    /* Bidirectional InternalCall bridge */
    rt_register_shim("mono_add_internal_call", m_add_internal_call, NULL);

    #undef M0
    #undef M1
    #undef M2
    #undef M3
    #undef M4
    #undef M6
}
#endif
