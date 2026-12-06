#ifdef ELF64_ARCH32
#include "runtime32_common.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static uint32_t g_last_err32 = 0;
static uint32_t g_tls32[64];
static uint32_t g_tls32_next = 1;

/* Minimal format-string engine translating 32-bit guest stack args & guest string pointers */
static int x86_vformat(char *out, size_t cap, const char *fmt, const CPU64 *c, int arg_idx) {
    size_t pos = 0;
    if (!fmt) { if (cap) out[0] = '\0'; return 0; }
    for (const char *p = fmt; *p; p++) {
        if (*p != '%') {
            if (pos + 1 < cap) out[pos++] = *p;
            continue;
        }
        p++;
        if (*p == '%') { if (pos + 1 < cap) out[pos++] = '%'; continue; }
        char spec[32];
        size_t si = 0;
        spec[si++] = '%';
        while (*p && strchr("-+ #0123456789.*", *p) && si + 3 < sizeof(spec)) spec[si++] = *p++;
        int is_ll = 0;
        while (*p == 'l' || *p == 'h' || *p == 'z') {
            if (*p == 'l') is_ll++;
            p++;
        }
        if (!*p) break;
        char conv = *p;
        char tmp[128];
        int n = 0;
        if (conv == 's') {
            uint32_t sp = x86_arg(c, arg_idx++);
            const char *s = sp ? (const char *)RT_PTR(sp) : "(null)";
            n = snprintf(tmp, sizeof(tmp), "%s", s);
        } else if (conv == 'c') {
            uint32_t ch = x86_arg(c, arg_idx++);
            n = snprintf(tmp, sizeof(tmp), "%c", (int)(ch & 0xFF));
        } else if (conv == 'f' || conv == 'g' || conv == 'e' || conv == 'F' || conv == 'G') {
            uint32_t lo = x86_arg(c, arg_idx++);
            uint32_t hi = x86_arg(c, arg_idx++);
            uint64_t bits = (uint64_t)lo | ((uint64_t)hi << 32);
            double dv; memcpy(&dv, &bits, 8);
            spec[si++] = conv; spec[si] = '\0';
            n = snprintf(tmp, sizeof(tmp), spec, dv);
        } else if (conv == 'd' || conv == 'i') {
            if (is_ll >= 2) {
                uint64_t v = (uint64_t)x86_arg(c, arg_idx) | ((uint64_t)x86_arg(c, arg_idx + 1) << 32);
                arg_idx += 2;
                n = snprintf(tmp, sizeof(tmp), "%lld", (long long)v);
            } else {
                int32_t v = (int32_t)x86_arg(c, arg_idx++);
                spec[si++] = 'd'; spec[si] = '\0';
                n = snprintf(tmp, sizeof(tmp), spec, v);
            }
        } else if (conv == 'u' || conv == 'x' || conv == 'X' || conv == 'p') {
            if (is_ll >= 2) {
                uint64_t v = (uint64_t)x86_arg(c, arg_idx) | ((uint64_t)x86_arg(c, arg_idx + 1) << 32);
                arg_idx += 2;
                n = snprintf(tmp, sizeof(tmp), conv == 'u' ? "%llu" : (conv == 'X' ? "%llX" : "%llx"), (unsigned long long)v);
            } else {
                uint32_t v = x86_arg(c, arg_idx++);
                if (conv == 'p') n = snprintf(tmp, sizeof(tmp), "0x%x", v);
                else { spec[si++] = conv; spec[si] = '\0'; n = snprintf(tmp, sizeof(tmp), spec, v); }
            }
        }
        for (int i = 0; i < n && pos + 1 < cap; i++) out[pos++] = tmp[i];
    }
    if (cap) out[pos] = '\0';
    return (int)pos;
}

/* ---- 32-bit cdecl libc / CRT shims ---- */
static void s32_printf(CPU64 *c, void *ud) {
    (void)ud;
    char buf[4096];
    int n = x86_vformat(buf, sizeof(buf), x86_cstr(x86_arg(c, 0)), c, 1);
    fwrite(buf, 1, (size_t)n, stdout);
    fflush(stdout);
    c->rax = (uint32_t)n;
}
static void s32_sprintf(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t dst = x86_arg(c, 0);
    char buf[4096];
    int n = x86_vformat(buf, sizeof(buf), x86_cstr(x86_arg(c, 1)), c, 2);
    if (dst) memcpy(RT_PTR(dst), buf, (size_t)n + 1);
    c->rax = (uint32_t)n;
}
static void s32_snprintf(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t dst = x86_arg(c, 0), cap = x86_arg(c, 1);
    char buf[4096];
    int n = x86_vformat(buf, sizeof(buf), x86_cstr(x86_arg(c, 2)), c, 3);
    if (dst && cap) {
        size_t copy = (size_t)n < cap - 1 ? (size_t)n : (size_t)(cap - 1);
        memcpy(RT_PTR(dst), buf, copy);
        ((char *)RT_PTR(dst))[copy] = '\0';
    }
    c->rax = (uint32_t)n;
}
static void s32_puts(CPU64 *c, void *ud) {
    (void)ud;
    const char *s = x86_cstr(x86_arg(c, 0));
    int r = puts(s ? s : "");
    fflush(stdout);
    c->rax = (uint32_t)r;
}
static void s32_putchar(CPU64 *c, void *ud) {
    (void)ud;
    c->rax = (uint32_t)putchar((int)(x86_arg(c, 0) & 0xFF));
}
static void s32_malloc(CPU64 *c, void *ud)  { (void)ud; c->rax = rt_alloc32(x86_arg(c, 0)); }
static void s32_calloc(CPU64 *c, void *ud)  { (void)ud; c->rax = rt_alloc32((size_t)x86_arg(c, 0) * x86_arg(c, 1)); }
static void s32_realloc(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t oldp = x86_arg(c, 0), nsz = x86_arg(c, 1);
    uint32_t np = rt_alloc32(nsz);
    if (oldp && np && nsz) memcpy(RT_PTR(np), RT_PTR(oldp), nsz);
    c->rax = np;
}
static void s32_free(CPU64 *c, void *ud)    { (void)ud; c->rax = 0; }
static void s32_memcpy(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t d = x86_arg(c, 0), s = x86_arg(c, 1), n = x86_arg(c, 2);
    if (d && s && n) memmove(RT_PTR(d), RT_PTR(s), n);
    c->rax = d;
}
static void s32_memset(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t d = x86_arg(c, 0), v = x86_arg(c, 1), n = x86_arg(c, 2);
    if (d && n) memset(RT_PTR(d), (int)(v & 0xFF), n);
    c->rax = d;
}
static void s32_strlen(CPU64 *c, void *ud) {
    (void)ud;
    const char *s = x86_cstr(x86_arg(c, 0));
    c->rax = s ? (uint32_t)strlen(s) : 0;
}
static void s32_strcmp(CPU64 *c, void *ud) {
    (void)ud;
    const char *a = x86_cstr(x86_arg(c, 0)), *b = x86_cstr(x86_arg(c, 1));
    c->rax = (uint32_t)(a && b ? strcmp(a, b) : 0);
}
static void s32_write(CPU64 *c, void *ud) {
    (void)ud;
    int fd = (int)x86_arg(c, 0);
    uint32_t buf = x86_arg(c, 1), cnt = x86_arg(c, 2);
    c->rax = (uint32_t)write(fd, buf ? RT_PTR(buf) : "", cnt);
}
static void s32_exit(CPU64 *c, void *ud) {
    (void)ud;
    c->exit_code = (int)(int32_t)x86_arg(c, 0);
    c->halted = 1;
}
static void s32_atoi(CPU64 *c, void *ud) {
    (void)ud;
    const char *s = x86_cstr(x86_arg(c, 0));
    c->rax = (uint32_t)(s ? atoi(s) : 0);
}
static void s32_memcmp(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t a = x86_arg(c, 0), b = x86_arg(c, 1), n = x86_arg(c, 2);
    c->rax = (a && b && n) ? (uint32_t)memcmp(RT_PTR(a), RT_PTR(b), n) : 0;
}

/* ---- 32-bit Win32 stdcall shims ---- */
static void w32_ExitProcess(CPU64 *c, void *ud) {
    (void)ud;
    c->exit_code = (int)(int32_t)x86_arg(c, 0);
    c->halted = 1;
}
static void w32_GetStdHandle(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t which = x86_arg(c, 0);
    stdcall_clean(c, 1);
    c->rax = (which == 0xFFFFFFF5U) ? 1U : ((which == 0xFFFFFFF4U) ? 2U : 0U);
}
static void w32_WriteFile(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t h = x86_arg(c, 0), buf = x86_arg(c, 1), n = x86_arg(c, 2), p_wr = x86_arg(c, 3);
    stdcall_clean(c, 5);
    ssize_t w = (buf && n) ? write((h == 2U) ? 2 : 1, RT_PTR(buf), n) : 0;
    if (p_wr) W32(p_wr, (uint32_t)(w > 0 ? w : 0));
    c->rax = 1;
}
static void w32_GetProcessHeap(CPU64 *c, void *ud) {
    (void)ud;
    c->rax = 0x11110000U;
}
static void w32_HeapAlloc(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t sz = x86_arg(c, 2);
    stdcall_clean(c, 3);
    c->rax = rt_alloc32(sz);
}
static void w32_HeapReAlloc(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t oldp = x86_arg(c, 2), sz = x86_arg(c, 3);
    stdcall_clean(c, 4);
    uint32_t np = rt_alloc32(sz);
    if (oldp && np && sz) memcpy(RT_PTR(np), RT_PTR(oldp), sz);
    c->rax = np;
}
static void w32_HeapFree(CPU64 *c, void *ud) {
    (void)ud;
    stdcall_clean(c, 3);
    c->rax = 1;
}
static void w32_VirtualAlloc(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t sz = x86_arg(c, 1);
    stdcall_clean(c, 4);
    c->rax = rt_alloc32(sz ? sz : 4096U);
}
static void w32_VirtualFree(CPU64 *c, void *ud) {
    (void)ud;
    stdcall_clean(c, 3);
    c->rax = 1;
}
static void w32_GetLastError(CPU64 *c, void *ud) { (void)ud; c->rax = g_last_err32; }
static void w32_SetLastError(CPU64 *c, void *ud) {
    (void)ud;
    g_last_err32 = x86_arg(c, 0);
    stdcall_clean(c, 1);
}
static void w32_GetCurrentProcessId(CPU64 *c, void *ud) { (void)ud; c->rax = (uint32_t)getpid(); }
static void w32_GetCurrentThreadId(CPU64 *c, void *ud)  { (void)ud; c->rax = 1U; }
static void w32_GetTickCount(CPU64 *c, void *ud) {
    (void)ud;
    struct timeval tv; gettimeofday(&tv, NULL);
    c->rax = (uint32_t)(tv.tv_sec * 1000ULL + tv.tv_usec / 1000ULL);
}
static void w32_QueryPerformanceCounter(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t p = x86_arg(c, 0);
    stdcall_clean(c, 1);
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t ns = (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
    if (p) W64(p, ns);
    c->rax = 1;
}
static void w32_QueryPerformanceFrequency(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t p = x86_arg(c, 0);
    stdcall_clean(c, 1);
    if (p) W64(p, 1000000000ULL);
    c->rax = 1;
}
static void w32_Sleep(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t ms = x86_arg(c, 0);
    stdcall_clean(c, 1);
    if (ms) usleep(ms * 1000U);
}
static void w32_GetModuleHandleA(CPU64 *c, void *ud) {
    (void)ud;
    const char *nm = x86_cstr(x86_arg(c, 0));
    stdcall_clean(c, 1);
    c->rax = (uint32_t)rt_find_module_base(nm);
}
static void w32_TlsAlloc(CPU64 *c, void *ud) {
    (void)ud;
    c->rax = (g_tls32_next < 64) ? g_tls32_next++ : 0xFFFFFFFFU;
}
static void w32_TlsGetValue(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t idx = x86_arg(c, 0);
    stdcall_clean(c, 1);
    c->rax = (idx < 64) ? g_tls32[idx] : 0;
}
static void w32_TlsSetValue(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t idx = x86_arg(c, 0), val = x86_arg(c, 1);
    stdcall_clean(c, 2);
    if (idx < 64) g_tls32[idx] = val;
    c->rax = (idx < 64) ? 1 : 0;
}
static void w32_TlsFree(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 1); c->rax = 1; }
static void w32_CsNoop(CPU64 *c, void *ud)  { (void)ud; stdcall_clean(c, 1); }
static void w32_CsSpin(CPU64 *c, void *ud)  { (void)ud; stdcall_clean(c, 2); c->rax = 1; }
static void w32_CsEx(CPU64 *c, void *ud)    { (void)ud; stdcall_clean(c, 3); c->rax = 1; }

static void w32_GetSystemTimeAsFileTime(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t p = x86_arg(c, 0);
    stdcall_clean(c, 1);
    struct timeval tv; gettimeofday(&tv, NULL);
    uint64_t ft = ((uint64_t)tv.tv_sec + 11644473600ULL) * 10000000ULL + (uint64_t)tv.tv_usec * 10ULL;
    if (p) W64(p, ft);
}
static void w32_IsProcessorFeaturePresent(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t feat = x86_arg(c, 0);
    stdcall_clean(c, 1);
    c->rax = (feat == 6 || feat == 10 || feat == 12 || feat == 17) ? 1U : 0U; /* SSE/SSE2/NX/XSAVE */
}
static void w32_FlsAlloc(CPU64 *c, void *ud) {
    (void)ud;
    stdcall_clean(c, 1);
    c->rax = (g_tls32_next < 64) ? g_tls32_next++ : 0xFFFFFFFFU;
}
static void w32_HeapCreate(CPU64 *c, void *ud)  { (void)ud; stdcall_clean(c, 3); c->rax = 0x11110000U; }
static void w32_HeapDestroy(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 1); c->rax = 1; }
static void w32_HeapSize(CPU64 *c, void *ud)    { (void)ud; stdcall_clean(c, 3); c->rax = 0; }
static void w32_VirtualProtect(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t p_old = x86_arg(c, 3);
    stdcall_clean(c, 4);
    if (p_old) W32(p_old, 0x40U /* PAGE_EXECUTE_READWRITE */);
    c->rax = 1;
}
static void w32_VirtualQuery(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t addr = x86_arg(c, 0), buf = x86_arg(c, 1), len = x86_arg(c, 2);
    stdcall_clean(c, 3);
    if (buf && len >= 28) {
        memset(RT_PTR(buf), 0, 28);
        W32(buf + 0, addr & ~0xFFFU);
        W32(buf + 4, addr & ~0xFFFU);
        W32(buf + 8, 0x04U);
        W32(buf + 12, 0x10000U);
        W32(buf + 16, 0x1000U /* MEM_COMMIT */);
        W32(buf + 20, 0x04U /* PAGE_READWRITE */);
        W32(buf + 24, 0x20000U /* MEM_PRIVATE */);
        c->rax = 28;
    } else c->rax = 0;
}
static size_t w32_w16_to_u8(uint32_t wp, char *out, size_t cap) {
    if (!wp || !cap) { if (cap) out[0] = '\0'; return 0; }
    const uint16_t *s = (const uint16_t *)RT_PTR(wp);
    size_t i = 0;
    while (s[i] && i + 1 < cap) { out[i] = (char)(s[i] & 0x7F); i++; }
    out[i] = '\0';
    return i;
}
static void w32_GetModuleHandleW(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t wp = x86_arg(c, 0);
    stdcall_clean(c, 1);
    if (!wp) { c->rax = (uint32_t)rt_find_module_base(NULL); return; }
    char name[256]; w32_w16_to_u8(wp, name, sizeof(name));
    c->rax = (uint32_t)rt_find_module_base(name);
}
static void w32_GetModuleHandleExA(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t flags = x86_arg(c, 0), nm = x86_arg(c, 1), out = x86_arg(c, 2);
    stdcall_clean(c, 3);
    uint32_t base = (flags & 4U) ? (uint32_t)rt_find_module_base(NULL) : (uint32_t)rt_find_module_base(x86_cstr(nm));
    if (out) W32(out, base);
    c->rax = base ? 1U : 0U;
}
static void w32_GetModuleHandleExW(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t flags = x86_arg(c, 0), wp = x86_arg(c, 1), out = x86_arg(c, 2);
    stdcall_clean(c, 3);
    uint32_t base = 0;
    if ((flags & 4U) || !wp) base = (uint32_t)rt_find_module_base(NULL);
    else { char nm[256]; w32_w16_to_u8(wp, nm, sizeof(nm)); base = (uint32_t)rt_find_module_base(nm); }
    if (out) W32(out, base);
    c->rax = base ? 1U : 0U;
}
static void w32_LoadLibraryA(CPU64 *c, void *ud) {
    (void)ud;
    const char *nm = x86_cstr(x86_arg(c, 0));
    stdcall_clean(c, 1);
    uint32_t b = (uint32_t)rt_find_module_base(nm);
    c->rax = b ? b : 0x77000000U;
}
static void w32_LoadLibraryW(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t wp = x86_arg(c, 0);
    stdcall_clean(c, 1);
    char nm[256]; w32_w16_to_u8(wp, nm, sizeof(nm));
    uint32_t b = (uint32_t)rt_find_module_base(nm);
    c->rax = b ? b : 0x77000000U;
}
static void w32_LoadLibraryExA(CPU64 *c, void *ud) {
    (void)ud;
    const char *nm = x86_cstr(x86_arg(c, 0));
    stdcall_clean(c, 3);
    uint32_t b = (uint32_t)rt_find_module_base(nm);
    c->rax = b ? b : 0x77000000U;
}
static void w32_LoadLibraryExW(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t wp = x86_arg(c, 0);
    stdcall_clean(c, 3);
    char nm[256]; w32_w16_to_u8(wp, nm, sizeof(nm));
    uint32_t b = (uint32_t)rt_find_module_base(nm);
    c->rax = b ? b : 0x77000000U;
}
static void w32_GetProcAddress(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t mod = x86_arg(c, 0), np = x86_arg(c, 1);
    stdcall_clean(c, 2);
    if (np < 0x10000U) { c->rax = 0; return; }
    const char *name = x86_cstr(np);
    uint64_t a = mod ? rt_lookup_export_in_module((uint64_t)mod, name) : 0;
    if (!a) a = rt_lookup_export(name);
    if (!a) {
        void *sud = NULL;
        RTShimFn fn = rt_find_shim(name, &sud);
        if (fn) a = rt_alloc_dynamic_thunk(name, fn, sud);
    }
    c->rax = (uint32_t)a;
}
static void w32_GetModuleFileNameA(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t buf = x86_arg(c, 1), sz = x86_arg(c, 2);
    stdcall_clean(c, 3);
    const char *p = "C:\\app.exe";
    size_t n = strlen(p);
    if (buf && sz) {
        size_t cp = (n < sz - 1) ? n : (sz - 1);
        memcpy(RT_PTR(buf), p, cp);
        ((char *)RT_PTR(buf))[cp] = '\0';
        c->rax = (uint32_t)cp;
    } else c->rax = 0;
}
static void w32_GetModuleFileNameW(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t buf = x86_arg(c, 1), sz = x86_arg(c, 2);
    stdcall_clean(c, 3);
    const char *p = "C:\\app.exe";
    size_t n = strlen(p);
    if (buf && sz) {
        size_t cp = (n < sz - 1) ? n : (sz - 1);
        uint16_t *w = (uint16_t *)RT_PTR(buf);
        for (size_t i = 0; i < cp; i++) w[i] = (uint8_t)p[i];
        w[cp] = 0;
        c->rax = (uint32_t)cp;
    } else c->rax = 0;
}
static uint32_t g_cmdline32_a = 0, g_cmdline32_w = 0, g_env32_a = 0, g_env32_w = 0;
static void w32_GetCommandLineA(CPU64 *c, void *ud) {
    (void)ud;
    if (!g_cmdline32_a) { g_cmdline32_a = rt_alloc32(32); strcpy((char *)RT_PTR(g_cmdline32_a), "app.exe"); }
    c->rax = g_cmdline32_a;
}
static void w32_GetCommandLineW(CPU64 *c, void *ud) {
    (void)ud;
    if (!g_cmdline32_w) {
        g_cmdline32_w = rt_alloc32(64);
        const char *s = "app.exe";
        uint16_t *w = (uint16_t *)RT_PTR(g_cmdline32_w);
        for (size_t i = 0; i <= strlen(s); i++) w[i] = (uint8_t)s[i];
    }
    c->rax = g_cmdline32_w;
}
static void w32_GetEnvironmentStrings(CPU64 *c, void *ud) {
    (void)ud;
    if (!g_env32_a) { g_env32_a = rt_alloc32(16); memset(RT_PTR(g_env32_a), 0, 16); }
    c->rax = g_env32_a;
}
static void w32_GetEnvironmentStringsW(CPU64 *c, void *ud) {
    (void)ud;
    if (!g_env32_w) { g_env32_w = rt_alloc32(16); memset(RT_PTR(g_env32_w), 0, 16); }
    c->rax = g_env32_w;
}
static void w32_GetStartupInfo(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t lp = x86_arg(c, 0);
    stdcall_clean(c, 1);
    if (lp) { memset(RT_PTR(lp), 0, 68); W32(lp, 68U); }
}
static void w32_GetFileType(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t h = x86_arg(c, 0);
    stdcall_clean(c, 1);
    c->rax = (h <= 2U) ? 2U /* FILE_TYPE_CHAR */ : 1U /* FILE_TYPE_DISK */;
}
static void w32_GetACP(CPU64 *c, void *ud) { (void)ud; c->rax = 65001U; }
static void w32_GetCPInfo(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t lp = x86_arg(c, 1);
    stdcall_clean(c, 2);
    if (lp) { memset(RT_PTR(lp), 0, 20); W32(lp, 1U); ((uint8_t *)RT_PTR(lp))[4] = '?'; }
    c->rax = 1;
}
static void w32_MultiByteToWideChar(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t src_p = x86_arg(c, 2); int cb = (int)(int32_t)x86_arg(c, 3);
    uint32_t dst_p = x86_arg(c, 4); int cch = (int)(int32_t)x86_arg(c, 5);
    stdcall_clean(c, 6);
    if (!src_p) { c->rax = 0; return; }
    const uint8_t *s = (const uint8_t *)RT_PTR(src_p);
    int n = (cb < 0) ? (int)strlen((const char *)s) + 1 : cb;
    if (!dst_p || cch == 0) { c->rax = (uint32_t)n; return; }
    int out = (n < cch) ? n : cch;
    uint16_t *d = (uint16_t *)RT_PTR(dst_p);
    for (int i = 0; i < out; i++) d[i] = s[i];
    c->rax = (uint32_t)out;
}
static void w32_WideCharToMultiByte(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t src_p = x86_arg(c, 2); int cch = (int)(int32_t)x86_arg(c, 3);
    uint32_t dst_p = x86_arg(c, 4); int cb = (int)(int32_t)x86_arg(c, 5);
    stdcall_clean(c, 8);
    if (!src_p) { c->rax = 0; return; }
    const uint16_t *s = (const uint16_t *)RT_PTR(src_p);
    int n = 0;
    if (cch < 0) { while (s[n]) n++; n++; } else n = cch;
    if (!dst_p || cb == 0) { c->rax = (uint32_t)n; return; }
    int out = (n < cb) ? n : cb;
    uint8_t *d = (uint8_t *)RT_PTR(dst_p);
    for (int i = 0; i < out; i++) d[i] = (uint8_t)(s[i] < 128 ? s[i] : '?');
    c->rax = (uint32_t)out;
}
static void w32_GetStringTypeW(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t src_p = x86_arg(c, 1); int cch = (int)(int32_t)x86_arg(c, 2);
    uint32_t out_p = x86_arg(c, 3);
    stdcall_clean(c, 4);
    if (!src_p || !out_p) { c->rax = 0; return; }
    const uint16_t *s = (const uint16_t *)RT_PTR(src_p);
    uint16_t *d = (uint16_t *)RT_PTR(out_p);
    int n = (cch < 0) ? 0 : cch;
    if (cch < 0) { while (s[n]) n++; n++; }
    for (int i = 0; i < n; i++) {
        uint16_t ch = s[i], t = 0;
        if (ch < 128) {
            if (isupper(ch)) t |= 0x0001;
            if (islower(ch)) t |= 0x0002;
            if (isdigit(ch)) t |= 0x0004;
            if (isspace(ch)) t |= 0x0008;
            if (ispunct(ch)) t |= 0x0010;
            if (iscntrl(ch)) t |= 0x0020;
            if (ch == ' ' || ch == '\t') t |= 0x0040;
            if (isxdigit(ch)) t |= 0x0080;
            if (isalpha(ch)) t |= 0x0100;
        }
        d[i] = t;
    }
    c->rax = 1;
}
static void w32_EncodePointer(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t p = x86_arg(c, 0);
    stdcall_clean(c, 1);
    c->rax = p;
}
static void w32_GetCurrentProcess(CPU64 *c, void *ud) { (void)ud; c->rax = 0xFFFFFFFFU; }
static void w32_GetCurrentThread(CPU64 *c, void *ud)  { (void)ud; c->rax = 0xFFFFFFFEU; }
static void w32_TerminateProcess(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t code = x86_arg(c, 1);
    stdcall_clean(c, 2);
    c->exit_code = (int)(int32_t)code;
    c->halted = 1;
    c->rax = 1;
}
static void w32_GetSystemInfo(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t lp = x86_arg(c, 0);
    stdcall_clean(c, 1);
    if (lp) {
        memset(RT_PTR(lp), 0, 36);
        W32(lp + 4, 4096U);
        W32(lp + 8, 0x10000U);
        W32(lp + 12, 0x7FFEFFFFU);
        W32(lp + 16, 0xFU);
        W32(lp + 20, 4U);
        W32(lp + 24, 586U);
        W32(lp + 28, 65536U);
    }
}
static void w32_GetVersion(CPU64 *c, void *ud) { (void)ud; c->rax = 0x23F00206U; }
static void w32_GetVersionEx(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t lp = x86_arg(c, 0);
    stdcall_clean(c, 1);
    if (lp) { W32(lp + 4, 10U); W32(lp + 8, 0U); W32(lp + 12, 19045U); W32(lp + 16, 2U); }
    c->rax = 1;
}
static void w32_OutputDebugStringA(CPU64 *c, void *ud) {
    (void)ud;
    const char *s = x86_cstr(x86_arg(c, 0));
    stdcall_clean(c, 1);
    if (s && getenv("ELF64_TRACE")) fprintf(stderr, "[dbg32] %s", s);
}
static void w32_RaiseException(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t code = x86_arg(c, 0), flags = x86_arg(c, 1);
    uint32_t nargs = x86_arg(c, 2), args_va = x86_arg(c, 3);
    stdcall_clean(c, 4);
    if (code == 0x406D1388U) return; /* SetThreadName */
    if (nargs > 15U) nargs = 15U;
    uint32_t er = rt_alloc32(80U);
    uint32_t ctx = rt_alloc32(716U);
    uint32_t disp = rt_alloc32(16U);
    W32(er + 0U, code);
    W32(er + 4U, flags);
    W32(er + 12U, R32((uint32_t)c->rsp));
    W32(er + 16U, nargs);
    for (uint32_t i = 0; i < nargs && args_va; i++) W32(er + 20U + i * 4U, R32(args_va + i * 4U));
    /* Populate i386 CONTEXT register fields (+0x9C..+0xC4). */
    W32(ctx + 0x00U, 0x00010007U);
    W32(ctx + 0x9CU, (uint32_t)c->rdi);
    W32(ctx + 0xA0U, (uint32_t)c->rsi);
    W32(ctx + 0xA4U, (uint32_t)c->rbx);
    W32(ctx + 0xA8U, (uint32_t)c->rdx);
    W32(ctx + 0xACU, (uint32_t)c->rcx);
    W32(ctx + 0xB0U, (uint32_t)c->rax);
    W32(ctx + 0xB4U, (uint32_t)c->rbp);
    W32(ctx + 0xB8U, R32((uint32_t)c->rsp));
    W32(ctx + 0xC4U, (uint32_t)c->rsp + 4U);
    /* Walk 32-bit FS:[0] EXCEPTION_REGISTRATION_RECORD chain: [0]=Next, [4]=Handler. */
    uint32_t node = c->fs_base ? R32((uint32_t)c->fs_base) : 0xFFFFFFFFU;
    for (int depth = 0; depth < 64 && node && node != 0xFFFFFFFFU; depth++) {
        uint32_t next = R32(node + 0U);
        uint32_t hdl  = R32(node + 4U);
        if (hdl && rt_is_lifted_code((uint64_t)hdl)) {
            uint32_t hargs[4] = { er, node, ctx, disp };
            uint32_t d = rt_invoke_x86(c, hdl, 4, hargs);
            if (d == 0U /* ExceptionContinueExecution */) {
                c->rax = R32(ctx + 0xB0U);
                c->rcx = R32(ctx + 0xACU);
                c->rdx = R32(ctx + 0xA8U);
                c->rbx = R32(ctx + 0xA4U);
                return;
            }
        }
        node = next;
    }
}
static void w32_InterlockedInc(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t p = x86_arg(c, 0); stdcall_clean(c, 1);
    uint32_t v = p ? (R32(p) + 1U) : 0; if (p) W32(p, v); c->rax = v;
}
static void w32_InterlockedDec(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t p = x86_arg(c, 0); stdcall_clean(c, 1);
    uint32_t v = p ? (R32(p) - 1U) : 0; if (p) W32(p, v); c->rax = v;
}
static void w32_InterlockedXchg(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t p = x86_arg(c, 0), nv = x86_arg(c, 1); stdcall_clean(c, 2);
    uint32_t old = p ? R32(p) : 0; if (p) W32(p, nv); c->rax = old;
}
static void w32_InterlockedCmpXchg(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t p = x86_arg(c, 0), nv = x86_arg(c, 1), cmp = x86_arg(c, 2); stdcall_clean(c, 3);
    uint32_t old = p ? R32(p) : 0; if (p && old == cmp) W32(p, nv); c->rax = old;
}
static void w32_ret0_0(CPU64 *c, void *ud) { (void)ud; c->rax = 0; }
static void w32_ret0_1(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 1); c->rax = 0; }
static void w32_ret1_1(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 1); c->rax = 1; }
static void w32_ret0_6(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 6); c->rax = 0; }
static void w32_ret0_9(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 9); c->rax = 0; }

/* ---- 32-bit SteamAPI (steam_api.dll cdecl + MSVC thiscall interfaces) ---- */
static uint32_t g_steam32_vt = 0;
static uint32_t g_steam32_objs[8];
static uint32_t g_steam32_persona_va = 0;
static uint32_t g_steam32_lang_va = 0;

static void steam32_thiscall_vcall(CPU64 *c, void *ud) {
    size_t slot = (size_t)(uintptr_t)ud;
    uint32_t obj = (uint32_t)c->rcx; /* MSVC 32-bit thiscall passes 'this' in ECX */
    uint32_t kind = obj ? R32(obj + 4U) : 0;
    if (kind == 1U /* User */) {
        if (slot == 1) { c->rax = 1; return; } /* BLoggedOn */
        if (slot == 2) { /* GetSteamID(hidden sret at [esp+4], cleans 1 arg) */
            uint32_t sret = x86_arg(c, 0);
            stdcall_clean(c, 1);
            if (sret) { W32(sret, 0x00000001U); W32(sret + 4U, 0x01100001U); }
            c->rax = sret;
            return;
        }
    } else if (kind == 2U /* Friends */ && slot == 0) {
        if (!g_steam32_persona_va) {
            g_steam32_persona_va = rt_alloc32(64);
            const char *u = getenv("USER");
            snprintf((char *)RT_PTR(g_steam32_persona_va), 64, "%s", (u && u[0]) ? u : "Player");
        }
        c->rax = g_steam32_persona_va;
        return;
    } else if (kind == 3U /* Apps */) {
        if (slot == 0 || slot == 6 || slot == 7) { if (slot >= 6) stdcall_clean(c, 1); c->rax = 1; return; }
        if (slot == 4) {
            if (!g_steam32_lang_va) { g_steam32_lang_va = rt_alloc32(32); strcpy((char *)RT_PTR(g_steam32_lang_va), "english"); }
            c->rax = g_steam32_lang_va;
            return;
        }
    } else if (kind == 4U /* Utils */ && slot == 8) {
        const char *aid = getenv("SteamAppId");
        c->rax = (aid && aid[0]) ? (uint32_t)strtoul(aid, NULL, 10) : 480U;
        return;
    } else if (kind == 5U /* UserStats */ && (slot == 0 || slot == 10)) {
        c->rax = 1;
        return;
    }
    c->rax = 0;
}

static uint32_t steam32_get_obj(uint32_t kind) {
    if (!g_steam32_vt) {
        RTShimFn fns[32];
        for (int i = 0; i < 32; i++) fns[i] = steam32_thiscall_vcall;
        g_steam32_vt = rt_alloc32(32U * 4U);
        for (size_t i = 0; i < 32; i++) {
            W32(g_steam32_vt + (uint32_t)i * 4U,
                (uint32_t)rt_alloc_dynamic_thunk("ISteam32::vcall", steam32_thiscall_vcall, (void *)(uintptr_t)i));
        }
        (void)fns;
    }
    if (kind < 8U && !g_steam32_objs[kind]) {
        g_steam32_objs[kind] = com32_alloc_obj(g_steam32_vt, kind, 0x5732U);
    }
    return (kind < 8U) ? g_steam32_objs[kind] : 0;
}
static void s32_steam_ret1(CPU64 *c, void *ud)     { (void)ud; c->rax = 1; }
static void s32_steam_ret0(CPU64 *c, void *ud)     { (void)ud; c->rax = 0; }
static void s32_SteamUser(CPU64 *c, void *ud)      { (void)ud; c->rax = steam32_get_obj(1U); }
static void s32_SteamFriends(CPU64 *c, void *ud)   { (void)ud; c->rax = steam32_get_obj(2U); }
static void s32_SteamApps(CPU64 *c, void *ud)      { (void)ud; c->rax = steam32_get_obj(3U); }
static void s32_SteamUtils(CPU64 *c, void *ud)     { (void)ud; c->rax = steam32_get_obj(4U); }
static void s32_SteamUserStats(CPU64 *c, void *ud) { (void)ud; c->rax = steam32_get_obj(5U); }
static void s32_SteamRemote(CPU64 *c, void *ud)    { (void)ud; c->rax = steam32_get_obj(6U); }

void rt_register_x86_32(void) {
    #define REG(name, fn) rt_register_shim(name, fn, NULL)
    /* cdecl libc / CRT (with and without Mach-O leading '_') */
    REG("printf", s32_printf);   REG("_printf", s32_printf);
    REG("sprintf", s32_sprintf); REG("_sprintf", s32_sprintf);
    REG("snprintf", s32_snprintf); REG("_snprintf", s32_snprintf); REG("_snprintf", s32_snprintf);
    REG("puts", s32_puts);       REG("_puts", s32_puts);
    REG("putchar", s32_putchar); REG("_putchar", s32_putchar);
    REG("malloc", s32_malloc);   REG("_malloc", s32_malloc);
    REG("calloc", s32_calloc);   REG("_calloc", s32_calloc);
    REG("realloc", s32_realloc); REG("_realloc", s32_realloc);
    REG("free", s32_free);       REG("_free", s32_free);
    REG("memcpy", s32_memcpy);   REG("_memcpy", s32_memcpy);
    REG("memmove", s32_memcpy);  REG("_memmove", s32_memcpy);
    REG("memset", s32_memset);   REG("_memset", s32_memset);
    REG("strlen", s32_strlen);   REG("_strlen", s32_strlen);
    REG("strcmp", s32_strcmp);   REG("_strcmp", s32_strcmp);
    REG("memcmp", s32_memcmp);   REG("_memcmp", s32_memcmp);
    REG("write", s32_write);     REG("_write", s32_write);
    REG("exit", s32_exit);       REG("_exit", s32_exit);       REG("__exit", s32_exit);
    REG("atoi", s32_atoi);       REG("_atoi", s32_atoi);
    /* Win32 stdcall kernel32 */
    REG("ExitProcess", w32_ExitProcess);
    REG("GetStdHandle", w32_GetStdHandle);
    REG("WriteFile", w32_WriteFile);
    REG("WriteConsoleA", w32_WriteFile);
    REG("GetProcessHeap", w32_GetProcessHeap);
    REG("HeapAlloc", w32_HeapAlloc);
    REG("HeapReAlloc", w32_HeapReAlloc);
    REG("HeapFree", w32_HeapFree);
    REG("VirtualAlloc", w32_VirtualAlloc);
    REG("VirtualFree", w32_VirtualFree);
    REG("GetLastError", w32_GetLastError);
    REG("SetLastError", w32_SetLastError);
    REG("GetCurrentProcessId", w32_GetCurrentProcessId);
    REG("GetCurrentThreadId", w32_GetCurrentThreadId);
    REG("GetTickCount", w32_GetTickCount);
    REG("QueryPerformanceCounter", w32_QueryPerformanceCounter);
    REG("QueryPerformanceFrequency", w32_QueryPerformanceFrequency);
    REG("Sleep", w32_Sleep);
    REG("GetModuleHandleA", w32_GetModuleHandleA);
    REG("TlsAlloc", w32_TlsAlloc);
    REG("TlsGetValue", w32_TlsGetValue);
    REG("TlsSetValue", w32_TlsSetValue);
    REG("TlsFree", w32_TlsFree);
    REG("InitializeCriticalSection", w32_CsNoop);
    REG("InitializeCriticalSectionAndSpinCount", w32_CsSpin);
    REG("InitializeCriticalSectionEx", w32_CsEx);
    REG("EnterCriticalSection", w32_CsNoop);
    REG("LeaveCriticalSection", w32_CsNoop);
    REG("DeleteCriticalSection", w32_CsNoop);
    REG("GetSystemTimeAsFileTime", w32_GetSystemTimeAsFileTime);
    REG("IsProcessorFeaturePresent", w32_IsProcessorFeaturePresent);
    REG("FlsAlloc", w32_FlsAlloc);
    REG("FlsGetValue", w32_TlsGetValue);
    REG("FlsSetValue", w32_TlsSetValue);
    REG("FlsFree", w32_TlsFree);
    REG("HeapCreate", w32_HeapCreate);
    REG("HeapDestroy", w32_HeapDestroy);
    REG("HeapSize", w32_HeapSize);
    REG("VirtualProtect", w32_VirtualProtect);
    REG("VirtualQuery", w32_VirtualQuery);
    REG("GetModuleHandleW", w32_GetModuleHandleW);
    REG("GetModuleHandleExA", w32_GetModuleHandleExA);
    REG("GetModuleHandleExW", w32_GetModuleHandleExW);
    REG("GetModuleFileNameA", w32_GetModuleFileNameA);
    REG("GetModuleFileNameW", w32_GetModuleFileNameW);
    REG("LoadLibraryA", w32_LoadLibraryA);
    REG("LoadLibraryW", w32_LoadLibraryW);
    REG("LoadLibraryExA", w32_LoadLibraryExA);
    REG("LoadLibraryExW", w32_LoadLibraryExW);
    REG("FreeLibrary", w32_ret1_1);
    REG("GetProcAddress", w32_GetProcAddress);
    REG("GetCommandLineA", w32_GetCommandLineA);
    REG("GetCommandLineW", w32_GetCommandLineW);
    REG("GetEnvironmentStrings", w32_GetEnvironmentStrings);
    REG("GetEnvironmentStringsW", w32_GetEnvironmentStringsW);
    REG("FreeEnvironmentStringsA", w32_ret1_1);
    REG("FreeEnvironmentStringsW", w32_ret1_1);
    REG("GetStartupInfoA", w32_GetStartupInfo);
    REG("GetStartupInfoW", w32_GetStartupInfo);
    REG("GetFileType", w32_GetFileType);
    REG("GetACP", w32_GetACP);
    REG("GetOEMCP", w32_GetACP);
    REG("IsValidCodePage", w32_ret1_1);
    REG("GetCPInfo", w32_GetCPInfo);
    REG("MultiByteToWideChar", w32_MultiByteToWideChar);
    REG("WideCharToMultiByte", w32_WideCharToMultiByte);
    REG("GetStringTypeW", w32_GetStringTypeW);
    REG("LCMapStringW", w32_ret0_6);
    REG("LCMapStringEx", w32_ret0_9);
    REG("EncodePointer", w32_EncodePointer);
    REG("DecodePointer", w32_EncodePointer);
    REG("SetUnhandledExceptionFilter", w32_ret0_1);
    REG("UnhandledExceptionFilter", w32_ret0_1);
    REG("IsDebuggerPresent", w32_ret0_0);
    REG("GetCurrentProcess", w32_GetCurrentProcess);
    REG("GetCurrentThread", w32_GetCurrentThread);
    REG("TerminateProcess", w32_TerminateProcess);
    REG("CloseHandle", w32_ret1_1);
    REG("GetSystemInfo", w32_GetSystemInfo);
    REG("GetNativeSystemInfo", w32_GetSystemInfo);
    REG("GetVersion", w32_GetVersion);
    REG("GetVersionExA", w32_GetVersionEx);
    REG("GetVersionExW", w32_GetVersionEx);
    REG("OutputDebugStringA", w32_OutputDebugStringA);
    REG("OutputDebugStringW", w32_ret0_1);
    REG("RaiseException", w32_RaiseException);
    REG("InterlockedIncrement", w32_InterlockedInc);
    REG("InterlockedDecrement", w32_InterlockedDec);
    REG("InterlockedExchange", w32_InterlockedXchg);
    REG("InterlockedCompareExchange", w32_InterlockedCmpXchg);
    /* 32-bit SteamAPI */
    REG("SteamAPI_Init", s32_steam_ret1);
    REG("SteamAPI_InitSafe", s32_steam_ret1);
    REG("SteamAPI_InitFlat", s32_steam_ret0);
    REG("SteamAPI_Shutdown", s32_steam_ret0);
    REG("SteamAPI_RunCallbacks", s32_steam_ret0);
    REG("SteamAPI_IsSteamRunning", s32_steam_ret1);
    REG("SteamAPI_RestartAppIfNecessary", s32_steam_ret0);
    REG("SteamAPI_RegisterCallback", s32_steam_ret0);
    REG("SteamAPI_UnregisterCallback", s32_steam_ret0);
    REG("SteamAPI_RegisterCallResult", s32_steam_ret0);
    REG("SteamAPI_UnregisterCallResult", s32_steam_ret0);
    REG("SteamUser", s32_SteamUser);
    REG("SteamFriends", s32_SteamFriends);
    REG("SteamApps", s32_SteamApps);
    REG("SteamUtils", s32_SteamUtils);
    REG("SteamUserStats", s32_SteamUserStats);
    REG("SteamRemoteStorage", s32_SteamRemote);
    #undef REG
    rt_register_win32_ui32();
    rt_register_ddraw32();
    rt_register_d3d9_32();
    rt_register_mac_legacy32();
}
#endif
