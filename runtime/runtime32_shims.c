#ifdef ELF64_ARCH32
#include "runtime64.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

/* 32-bit x86 cdecl / stdcall argument helpers.
 * At shim entry, [esp] = 32-bit return address, [esp+4] = arg0, [esp+8] = arg1, ... */
static inline uint32_t x86_arg(const CPU64 *c, int idx) {
    return R32((uint32_t)(c->rsp + 4U + (uint32_t)idx * 4U));
}
static inline const char *x86_cstr(uint32_t ptr) {
    return ptr ? (const char *)RT_PTR(ptr) : NULL;
}
static inline void stdcall_clean(CPU64 *c, int nargs) {
    uint32_t ret = R32((uint32_t)c->rsp);
    c->rsp = (uint32_t)(c->rsp + (uint32_t)nargs * 4U);
    W32((uint32_t)c->rsp, ret);
}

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
    REG("EnterCriticalSection", w32_CsNoop);
    REG("LeaveCriticalSection", w32_CsNoop);
    REG("DeleteCriticalSection", w32_CsNoop);
    #undef REG
}
#endif
