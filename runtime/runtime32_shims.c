#ifdef ELF64_ARCH32
#include "runtime32_common.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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
/* ---- 32-bit Win32 File / Find / Mapping / Thread / Registry handles ---- */
#define F32_HANDLE_BASE  0x2000U
#define F32_MAX_FILES    256
#define FIND32_BASE      0x2400U
#define FIND32_MAX       64
#define MAP32_BASE       0x2600U
#define MAP32_MAX        64
#define THR32_BASE       0x2800U
#define THR32_MAX        64
#define REG32_BASE       0x2A00U
#define REG32_MAX_KEYS   64
#define REG32_MAX_VALS   128

typedef struct { int used, fd; } File32Slot;
typedef struct { int used; DIR *dir; char dirpath[512]; char pat[256]; } Find32Slot;
typedef struct { int used, fd; uint32_t size; } Map32Slot;
typedef struct {
    int used, done;
    pthread_t pt;
    uint32_t entry, param, exit_code;
} Thr32Slot;
typedef struct { int used; char path[256]; } Reg32Key;
typedef struct {
    int used;
    char key[256], name[128];
    uint32_t type, size;
    uint8_t data[512];
} Reg32Val;

static File32Slot g_f32[F32_MAX_FILES];
static Find32Slot g_find32[FIND32_MAX];
static Map32Slot  g_map32[MAP32_MAX];
static Thr32Slot  g_thr32[THR32_MAX];
static Reg32Key   g_reg32_keys[REG32_MAX_KEYS];
static Reg32Val   g_reg32_vals[REG32_MAX_VALS];
static pthread_mutex_t g_f32_mu = PTHREAD_MUTEX_INITIALIZER;

static void w32_norm_path(const char *src, char *out, size_t cap) {
    if (!src || !cap) { if (cap) out[0] = '\0'; return; }
    const char *p = src;
    if (p[0] == '\\' && p[1] == '\\' && p[2] == '?' && p[3] == '\\') p += 4;
    if (isalpha((unsigned char)p[0]) && p[1] == ':' && (p[2] == '\\' || p[2] == '/')) p += 2;
    size_t k = 0;
    for (; *p && k + 1 < cap; p++) out[k++] = (*p == '\\') ? '/' : *p;
    out[k] = '\0';
}

static int f32_to_fd(uint32_t h) {
    if (h == 0U) return 0;
    if (h == 1U) return 1;
    if (h == 2U) return 2;
    if (h >= F32_HANDLE_BASE && h < F32_HANDLE_BASE + F32_MAX_FILES) {
        File32Slot *s = &g_f32[h - F32_HANDLE_BASE];
        return s->used ? s->fd : -1;
    }
    return -1;
}

static uint32_t f32_alloc(int fd) {
    pthread_mutex_lock(&g_f32_mu);
    for (int i = 0; i < F32_MAX_FILES; i++) {
        if (!g_f32[i].used) {
            g_f32[i].used = 1;
            g_f32[i].fd = fd;
            pthread_mutex_unlock(&g_f32_mu);
            return F32_HANDLE_BASE + (uint32_t)i;
        }
    }
    pthread_mutex_unlock(&g_f32_mu);
    return 0xFFFFFFFFU;
}

static void w32_CreateFileCommon(CPU64 *c, const char *raw_path) {
    uint32_t access = x86_arg(c, 1), disp = x86_arg(c, 4);
    stdcall_clean(c, 7);
    if (!raw_path || !raw_path[0]) { g_last_err32 = 3U; c->rax = 0xFFFFFFFFU; return; }
    char path[1024];
    w32_norm_path(raw_path, path, sizeof(path));
    int want_r = (access & 0x80000000U) != 0;
    int want_w = (access & 0x40000000U) != 0;
    int flags = (want_r && want_w) ? O_RDWR : (want_w ? O_WRONLY : O_RDONLY);
    if (disp == 1U /* CREATE_NEW */) flags |= O_CREAT | O_EXCL;
    else if (disp == 2U /* CREATE_ALWAYS */) flags |= O_CREAT | O_TRUNC;
    else if (disp == 4U /* OPEN_ALWAYS */) flags |= O_CREAT;
    else if (disp == 5U /* TRUNCATE_EXISTING */) flags |= O_TRUNC;
    int fd = open(path, flags, 0644);
    if (fd < 0) {
        g_last_err32 = (errno == ENOENT) ? 2U : 5U;
        c->rax = 0xFFFFFFFFU;
        return;
    }
    uint32_t h = f32_alloc(fd);
    if (h == 0xFFFFFFFFU) { close(fd); g_last_err32 = 4U; }
    c->rax = h;
}
static void w32_CreateFileA(CPU64 *c, void *ud) {
    (void)ud;
    w32_CreateFileCommon(c, x86_cstr(x86_arg(c, 0)));
}
static void w32_CreateFileW(CPU64 *c, void *ud) {
    (void)ud;
    char u8[1024];
    x86_w16_to_u8(x86_arg(c, 0), u8, sizeof(u8));
    w32_CreateFileCommon(c, u8);
}
static void w32_ReadFile(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t h = x86_arg(c, 0), buf = x86_arg(c, 1), n = x86_arg(c, 2), p_rd = x86_arg(c, 3);
    stdcall_clean(c, 5);
    int fd = f32_to_fd(h);
    if (fd < 0 || !buf) { g_last_err32 = 6U; c->rax = 0; return; }
    ssize_t r = read(fd, RT_PTR(buf), n);
    if (r < 0) { g_last_err32 = 5U; if (p_rd) W32(p_rd, 0); c->rax = 0; return; }
    if (p_rd) W32(p_rd, (uint32_t)r);
    c->rax = 1;
}
static void w32_WriteFile(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t h = x86_arg(c, 0), buf = x86_arg(c, 1), n = x86_arg(c, 2), p_wr = x86_arg(c, 3);
    stdcall_clean(c, 5);
    int fd = f32_to_fd(h);
    if (fd < 0) fd = (h == 2U) ? 2 : 1;
    ssize_t w = (buf && n) ? write(fd, RT_PTR(buf), n) : 0;
    if (p_wr) W32(p_wr, (uint32_t)(w > 0 ? w : 0));
    c->rax = (w >= 0) ? 1U : 0U;
}
static void w32_SetFilePointer(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t h = x86_arg(c, 0); int32_t lo = (int32_t)x86_arg(c, 1);
    uint32_t p_hi = x86_arg(c, 2), mm = x86_arg(c, 3);
    stdcall_clean(c, 4);
    int fd = f32_to_fd(h);
    if (fd < 0) { c->rax = 0xFFFFFFFFU; return; }
    int64_t dist = lo;
    if (p_hi) dist |= ((int64_t)(int32_t)R32(p_hi)) << 32;
    int whence = (mm == 1U) ? SEEK_CUR : ((mm == 2U) ? SEEK_END : SEEK_SET);
    off_t res = lseek(fd, (off_t)dist, whence);
    if (res < 0) { g_last_err32 = 25U; c->rax = 0xFFFFFFFFU; return; }
    if (p_hi) W32(p_hi, (uint32_t)((uint64_t)res >> 32));
    c->rax = (uint32_t)res;
}
static void w32_SetEndOfFile(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t h = x86_arg(c, 0); stdcall_clean(c, 1);
    int fd = f32_to_fd(h);
    if (fd < 0) { c->rax = 0; return; }
    off_t cur = lseek(fd, 0, SEEK_CUR);
    c->rax = (cur >= 0 && ftruncate(fd, cur) == 0) ? 1U : 0U;
}
static void w32_FlushFileBuffers(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t h = x86_arg(c, 0); stdcall_clean(c, 1);
    int fd = f32_to_fd(h);
    if (fd >= 3) fsync(fd);
    c->rax = 1;
}
static void w32_CloseHandle(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t h = x86_arg(c, 0); stdcall_clean(c, 1);
    pthread_mutex_lock(&g_f32_mu);
    if (h >= F32_HANDLE_BASE && h < F32_HANDLE_BASE + F32_MAX_FILES) {
        File32Slot *s = &g_f32[h - F32_HANDLE_BASE];
        if (s->used) { if (s->fd >= 3) close(s->fd); s->used = 0; s->fd = -1; }
    } else if (h >= MAP32_BASE && h < MAP32_BASE + MAP32_MAX) {
        g_map32[h - MAP32_BASE].used = 0;
    } else if (h >= THR32_BASE && h < THR32_BASE + THR32_MAX) {
        g_thr32[h - THR32_BASE].used = 0;
    }
    pthread_mutex_unlock(&g_f32_mu);
    c->rax = 1;
}
static void w32_GetFileAttributesA(CPU64 *c, void *ud) {
    (void)ud;
    const char *raw = x86_cstr(x86_arg(c, 0)); stdcall_clean(c, 1);
    if (!raw || !raw[0]) { g_last_err32 = 2U; c->rax = 0xFFFFFFFFU; return; }
    char p[1024]; w32_norm_path(raw, p, sizeof(p));
    struct stat st;
    if (stat(p, &st) != 0) { g_last_err32 = 2U; c->rax = 0xFFFFFFFFU; return; }
    c->rax = S_ISDIR(st.st_mode) ? 0x10U : 0x80U;
}
static void w32_GetFileInformationByHandle(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t h = x86_arg(c, 0), out = x86_arg(c, 1); stdcall_clean(c, 2);
    int fd = f32_to_fd(h);
    struct stat st;
    if (fd < 0 || !out || fstat(fd, &st) != 0) { c->rax = 0; return; }
    memset(RT_PTR(out), 0, 52);
    W32(out + 0, S_ISDIR(st.st_mode) ? 0x10U : 0x80U);
    W32(out + 32, (uint32_t)((uint64_t)st.st_size >> 32));
    W32(out + 36, (uint32_t)st.st_size);
    W32(out + 40, 1U);
    W32(out + 44, (uint32_t)((uint64_t)st.st_ino >> 32));
    W32(out + 48, (uint32_t)st.st_ino);
    c->rax = 1;
}
static void w32_GetFullPathNameA(CPU64 *c, void *ud) {
    (void)ud;
    const char *raw = x86_cstr(x86_arg(c, 0));
    uint32_t cap = x86_arg(c, 1), buf = x86_arg(c, 2), fpart = x86_arg(c, 3);
    stdcall_clean(c, 4);
    char p[1024], full[1024];
    w32_norm_path(raw ? raw : "", p, sizeof(p));
    if (p[0] == '/') snprintf(full, sizeof(full), "%s", p);
    else {
        char cwd[512] = "/";
        if (!getcwd(cwd, sizeof(cwd))) strcpy(cwd, "/");
        snprintf(full, sizeof(full), "%s/%s", cwd, p);
    }
    size_t n = strlen(full);
    if (buf && cap > 0) {
        size_t cp = (n < cap - 1) ? n : (size_t)(cap - 1);
        memcpy(RT_PTR(buf), full, cp);
        ((char *)RT_PTR(buf))[cp] = '\0';
        if (fpart) {
            const char *sl = strrchr((const char *)RT_PTR(buf), '/');
            W32(fpart, sl ? (buf + (uint32_t)(sl - (const char *)RT_PTR(buf) + 1)) : buf);
        }
        c->rax = (uint32_t)cp;
    } else c->rax = (uint32_t)(n + 1);
}
static void w32_GetCurrentDirectoryW(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t cap = x86_arg(c, 0), dst = x86_arg(c, 1); stdcall_clean(c, 2);
    char cwd[1024] = "/";
    if (!getcwd(cwd, sizeof(cwd))) strcpy(cwd, "/");
    size_t n = strlen(cwd);
    if (!dst || cap == 0) { c->rax = (uint32_t)(n + 1); return; }
    c->rax = (uint32_t)x86_u8_to_w16(cwd, dst, cap);
}
static void w32_DeleteFileA(CPU64 *c, void *ud) {
    (void)ud;
    const char *raw = x86_cstr(x86_arg(c, 0)); stdcall_clean(c, 1);
    char p[1024]; w32_norm_path(raw ? raw : "", p, sizeof(p));
    c->rax = (unlink(p) == 0) ? 1U : 0U;
}
static void w32_CopyFileA(CPU64 *c, void *ud) {
    (void)ud;
    const char *rs = x86_cstr(x86_arg(c, 0)), *rd = x86_cstr(x86_arg(c, 1));
    uint32_t fail_if = x86_arg(c, 2);
    stdcall_clean(c, 3);
    char s[1024], d[1024];
    w32_norm_path(rs ? rs : "", s, sizeof(s));
    w32_norm_path(rd ? rd : "", d, sizeof(d));
    int fdi = open(s, O_RDONLY);
    if (fdi < 0) { c->rax = 0; return; }
    int fdo = open(d, O_WRONLY | O_CREAT | (fail_if ? O_EXCL : O_TRUNC), 0644);
    if (fdo < 0) { close(fdi); c->rax = 0; return; }
    uint8_t tmp[4096];
    ssize_t r;
    int ok = 1;
    while ((r = read(fdi, tmp, sizeof(tmp))) > 0) {
        if (write(fdo, tmp, (size_t)r) != r) { ok = 0; break; }
    }
    close(fdi); close(fdo);
    c->rax = (uint32_t)ok;
}
static void w32_fill_finddata(uint32_t fd_va, const char *dir, const char *name) {
    if (!fd_va) return;
    memset(RT_PTR(fd_va), 0, 320);
    char full[1024];
    snprintf(full, sizeof(full), "%s/%s", dir, name);
    struct stat st;
    if (stat(full, &st) == 0) {
        W32(fd_va + 0, S_ISDIR(st.st_mode) ? 0x10U : 0x80U);
        W32(fd_va + 28, (uint32_t)((uint64_t)st.st_size >> 32));
        W32(fd_va + 32, (uint32_t)st.st_size);
    }
    snprintf((char *)RT_PTR(fd_va + 44), 260, "%s", name);
}
static void w32_FindFirstFileExA(CPU64 *c, void *ud) {
    (void)ud;
    const char *raw = x86_cstr(x86_arg(c, 0));
    uint32_t out = x86_arg(c, 2);
    stdcall_clean(c, 6);
    if (!raw || !raw[0]) { g_last_err32 = 2U; c->rax = 0xFFFFFFFFU; return; }
    char norm[1024]; w32_norm_path(raw, norm, sizeof(norm));
    char dirp[512] = ".", pat[256] = "*";
    char *sl = strrchr(norm, '/');
    if (sl) {
        size_t dl = (size_t)(sl - norm);
        if (dl == 0) strcpy(dirp, "/");
        else { if (dl >= sizeof(dirp)) dl = sizeof(dirp) - 1; memcpy(dirp, norm, dl); dirp[dl] = '\0'; }
        snprintf(pat, sizeof(pat), "%s", sl + 1);
    } else snprintf(pat, sizeof(pat), "%s", norm);
    DIR *dp = opendir(dirp);
    if (!dp) { g_last_err32 = 3U; c->rax = 0xFFFFFFFFU; return; }
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (fnmatch(pat, de->d_name, 0) == 0) {
            for (int i = 0; i < FIND32_MAX; i++) {
                if (!g_find32[i].used) {
                    g_find32[i].used = 1;
                    g_find32[i].dir = dp;
                    snprintf(g_find32[i].dirpath, sizeof(g_find32[i].dirpath), "%s", dirp);
                    snprintf(g_find32[i].pat, sizeof(g_find32[i].pat), "%s", pat);
                    w32_fill_finddata(out, dirp, de->d_name);
                    c->rax = FIND32_BASE + (uint32_t)i;
                    return;
                }
            }
            break;
        }
    }
    closedir(dp);
    g_last_err32 = 2U;
    c->rax = 0xFFFFFFFFU;
}
static void w32_FindNextFileA(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t h = x86_arg(c, 0), out = x86_arg(c, 1); stdcall_clean(c, 2);
    if (h < FIND32_BASE || h >= FIND32_BASE + FIND32_MAX || !g_find32[h - FIND32_BASE].used) { c->rax = 0; return; }
    Find32Slot *fs = &g_find32[h - FIND32_BASE];
    struct dirent *de;
    while ((de = readdir(fs->dir)) != NULL) {
        if (fnmatch(fs->pat, de->d_name, 0) == 0) {
            w32_fill_finddata(out, fs->dirpath, de->d_name);
            c->rax = 1;
            return;
        }
    }
    g_last_err32 = 18U /* ERROR_NO_MORE_FILES */;
    c->rax = 0;
}
static void w32_FindClose(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t h = x86_arg(c, 0); stdcall_clean(c, 1);
    if (h >= FIND32_BASE && h < FIND32_BASE + FIND32_MAX && g_find32[h - FIND32_BASE].used) {
        if (g_find32[h - FIND32_BASE].dir) closedir(g_find32[h - FIND32_BASE].dir);
        g_find32[h - FIND32_BASE].used = 0;
    }
    c->rax = 1;
}
static void w32_CreateFileMappingA(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t hfile = x86_arg(c, 0), sz_lo = x86_arg(c, 4);
    stdcall_clean(c, 6);
    int fd = (hfile == 0xFFFFFFFFU) ? -1 : f32_to_fd(hfile);
    if (fd >= 0 && sz_lo == 0) {
        struct stat st;
        if (fstat(fd, &st) == 0) sz_lo = (uint32_t)st.st_size;
    }
    for (int i = 0; i < MAP32_MAX; i++) {
        if (!g_map32[i].used) {
            g_map32[i].used = 1;
            g_map32[i].fd = fd;
            g_map32[i].size = sz_lo ? sz_lo : 4096U;
            c->rax = MAP32_BASE + (uint32_t)i;
            return;
        }
    }
    c->rax = 0;
}
static void w32_MapViewOfFile(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t hm = x86_arg(c, 0), off_lo = x86_arg(c, 3), nbytes = x86_arg(c, 4);
    stdcall_clean(c, 5);
    if (hm < MAP32_BASE || hm >= MAP32_BASE + MAP32_MAX || !g_map32[hm - MAP32_BASE].used) { c->rax = 0; return; }
    Map32Slot *m = &g_map32[hm - MAP32_BASE];
    uint32_t sz = nbytes ? nbytes : m->size;
    uint32_t va = rt_alloc32(sz ? sz : 4096U);
    if (va && m->fd >= 0) (void)pread(m->fd, RT_PTR(va), sz, (off_t)off_lo);
    c->rax = va;
}

/* ---- 32-bit Threading & Sync ---- */
static void *thr32_trampoline(void *arg) {
    Thr32Slot *t = (Thr32Slot *)arg;
    CPU64 tc;
    memset(&tc, 0, sizeof(tc));
    uint32_t stk = rt_alloc32(256U * 1024U);
    uint32_t teb = rt_alloc32(4096U);
    W32(teb + 0x00U, 0xFFFFFFFFU);
    W32(teb + 0x04U, stk + 256U * 1024U);
    W32(teb + 0x08U, stk);
    W32(teb + 0x18U, teb);
    tc.fs_base = teb;
    tc.rsp = stk + 256U * 1024U - 64U;
    uint32_t a[1] = { t->param };
    t->exit_code = t->entry ? rt_invoke_x86(&tc, t->entry, 1, a) : 0U;
    t->done = 1;
    return NULL;
}
static void w32_CreateThread(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t start = x86_arg(c, 2), param = x86_arg(c, 3), ptid = x86_arg(c, 5);
    stdcall_clean(c, 6);
    pthread_mutex_lock(&g_f32_mu);
    int slot = -1;
    for (int i = 0; i < THR32_MAX; i++) if (!g_thr32[i].used) { slot = i; break; }
    if (slot < 0) { pthread_mutex_unlock(&g_f32_mu); c->rax = 0; return; }
    Thr32Slot *t = &g_thr32[slot];
    memset(t, 0, sizeof(*t));
    t->used = 1; t->entry = start; t->param = param;
    pthread_mutex_unlock(&g_f32_mu);
    if (pthread_create(&t->pt, NULL, thr32_trampoline, t) != 0) {
        t->used = 0; c->rax = 0; return;
    }
    uint32_t h = THR32_BASE + (uint32_t)slot;
    if (ptid) W32(ptid, h);
    c->rax = h;
}
static void w32_WaitForSingleObject(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t h = x86_arg(c, 0); stdcall_clean(c, 2);
    if (h >= THR32_BASE && h < THR32_BASE + THR32_MAX && g_thr32[h - THR32_BASE].used) {
        Thr32Slot *t = &g_thr32[h - THR32_BASE];
        if (!t->done) { pthread_join(t->pt, NULL); t->done = 1; }
    }
    c->rax = 0; /* WAIT_OBJECT_0 */
}
static void w32_WaitForMultipleObjects(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t cnt = x86_arg(c, 0), handles = x86_arg(c, 1);
    stdcall_clean(c, 4);
    for (uint32_t i = 0; i < cnt && handles && i < 64U; i++) {
        uint32_t h = R32(handles + i * 4U);
        if (h >= THR32_BASE && h < THR32_BASE + THR32_MAX && g_thr32[h - THR32_BASE].used) {
            Thr32Slot *t = &g_thr32[h - THR32_BASE];
            if (!t->done) { pthread_join(t->pt, NULL); t->done = 1; }
        }
    }
    c->rax = 0;
}
static void w32_GetExitCodeThread(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t h = x86_arg(c, 0), out = x86_arg(c, 1); stdcall_clean(c, 2);
    uint32_t ec = 0;
    if (h >= THR32_BASE && h < THR32_BASE + THR32_MAX && g_thr32[h - THR32_BASE].used) {
        ec = g_thr32[h - THR32_BASE].done ? g_thr32[h - THR32_BASE].exit_code : 259U /* STILL_ACTIVE */;
    }
    if (out) W32(out, ec);
    c->rax = 1;
}

/* ---- 32-bit Time, Locale, Misc Kernel32 ---- */
static void w32_tm_to_sys(const struct tm *tm, uint32_t ms, uint32_t out) {
    if (!out) return;
    W16(out + 0, (uint16_t)(tm->tm_year + 1900));
    W16(out + 2, (uint16_t)(tm->tm_mon + 1));
    W16(out + 4, (uint16_t)tm->tm_wday);
    W16(out + 6, (uint16_t)tm->tm_mday);
    W16(out + 8, (uint16_t)tm->tm_hour);
    W16(out + 10, (uint16_t)tm->tm_min);
    W16(out + 12, (uint16_t)tm->tm_sec);
    W16(out + 14, (uint16_t)ms);
}
static void w32_GetLocalTime(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 0); stdcall_clean(c, 1);
    struct timeval tv; gettimeofday(&tv, NULL);
    struct tm tm; localtime_r(&tv.tv_sec, &tm);
    w32_tm_to_sys(&tm, (uint32_t)(tv.tv_usec / 1000), out);
}
static void w32_FileTimeToLocalFileTime(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t src = x86_arg(c, 0), dst = x86_arg(c, 1); stdcall_clean(c, 2);
    if (src && dst) { W32(dst, R32(src)); W32(dst + 4, R32(src + 4)); }
    c->rax = 1;
}
static void w32_FileTimeToSystemTime(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t src = x86_arg(c, 0), dst = x86_arg(c, 1); stdcall_clean(c, 2);
    uint64_t ft = src ? ((uint64_t)R32(src) | ((uint64_t)R32(src + 4) << 32)) : 0;
    time_t secs = (ft > 116444736000000000ULL) ? (time_t)((ft - 116444736000000000ULL) / 10000000ULL) : 0;
    struct tm tm; gmtime_r(&secs, &tm);
    w32_tm_to_sys(&tm, 0, dst);
    c->rax = 1;
}
static void w32_GetTimeZoneInformation(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 0); stdcall_clean(c, 1);
    if (out) memset(RT_PTR(out), 0, 172);
    c->rax = 0;
}
static void w32_CompareStringW(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t s1 = x86_arg(c, 2); int c1 = (int)(int32_t)x86_arg(c, 3);
    uint32_t s2 = x86_arg(c, 4); int c2 = (int)(int32_t)x86_arg(c, 5);
    stdcall_clean(c, 6);
    if (!s1 || !s2) { c->rax = 2U; return; }
    const uint16_t *a = (const uint16_t *)RT_PTR(s1), *b = (const uint16_t *)RT_PTR(s2);
    int i = 0;
    while ((c1 < 0 ? a[i] : i < c1) && (c2 < 0 ? b[i] : i < c2)) {
        if (a[i] != b[i]) { c->rax = (a[i] < b[i]) ? 1U : 3U; return; }
        i++;
    }
    int ea = (c1 < 0) ? (a[i] == 0) : (i >= c1);
    int eb = (c2 < 0) ? (b[i] == 0) : (i >= c2);
    c->rax = (ea && eb) ? 2U : (ea ? 1U : 3U);
}
static void w32_GetLocaleInfoA(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t buf = x86_arg(c, 2), cap = x86_arg(c, 3); stdcall_clean(c, 4);
    const char *v = "en-US";
    if (!buf || cap == 0) { c->rax = (uint32_t)(strlen(v) + 1); return; }
    snprintf((char *)RT_PTR(buf), cap, "%s", v);
    c->rax = (uint32_t)(strlen((char *)RT_PTR(buf)) + 1);
}
static void w32_GetLocaleInfoW(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t buf = x86_arg(c, 2), cap = x86_arg(c, 3); stdcall_clean(c, 4);
    const char *v = "en-US";
    if (!buf || cap == 0) { c->rax = (uint32_t)(strlen(v) + 1); return; }
    c->rax = (uint32_t)x86_u8_to_w16(v, buf, cap) + 1U;
}
static void w32_GetUserDefaultLCID(CPU64 *c, void *ud) { (void)ud; c->rax = 0x0409U; }
static void w32_GetDateFormatA(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t dst = x86_arg(c, 4), cap = x86_arg(c, 5); stdcall_clean(c, 6);
    const char *v = "01/01/2026";
    if (!dst || cap == 0) { c->rax = (uint32_t)(strlen(v) + 1); return; }
    snprintf((char *)RT_PTR(dst), cap, "%s", v);
    c->rax = (uint32_t)(strlen((char *)RT_PTR(dst)) + 1);
}
static void w32_GetTimeFormatA(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t dst = x86_arg(c, 4), cap = x86_arg(c, 5); stdcall_clean(c, 6);
    const char *v = "12:00:00";
    if (!dst || cap == 0) { c->rax = (uint32_t)(strlen(v) + 1); return; }
    snprintf((char *)RT_PTR(dst), cap, "%s", v);
    c->rax = (uint32_t)(strlen((char *)RT_PTR(dst)) + 1);
}
static void w32_SetEnvA(CPU64 *c, void *ud) {
    (void)ud;
    const char *k = x86_cstr(x86_arg(c, 0)), *v = x86_cstr(x86_arg(c, 1));
    stdcall_clean(c, 2);
    if (k && k[0]) { if (v) setenv(k, v, 1); else unsetenv(k); }
    c->rax = 1;
}
static void w32_SetEnvW(CPU64 *c, void *ud) {
    (void)ud;
    char k[256], v[1024];
    x86_w16_to_u8(x86_arg(c, 0), k, sizeof(k));
    uint32_t vp = x86_arg(c, 1);
    stdcall_clean(c, 2);
    if (k[0]) {
        if (vp) { x86_w16_to_u8(vp, v, sizeof(v)); setenv(k, v, 1); }
        else unsetenv(k);
    }
    c->rax = 1;
}
static void w32_GetConsoleMode(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 1); stdcall_clean(c, 2);
    if (out) W32(out, 3U);
    c->rax = 1;
}
static void w32_WriteConsoleW(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t wp = x86_arg(c, 1), n = x86_arg(c, 2), p_wr = x86_arg(c, 3);
    stdcall_clean(c, 5);
    char tmp[1024];
    if (wp && n) {
        size_t lim = (n < sizeof(tmp) - 1) ? n : sizeof(tmp) - 1;
        const uint16_t *w = (const uint16_t *)RT_PTR(wp);
        for (size_t i = 0; i < lim; i++) tmp[i] = (w[i] < 128) ? (char)w[i] : '?';
        (void)write(1, tmp, lim);
    }
    if (p_wr) W32(p_wr, n);
    c->rax = 1;
}
static void w32_FormatMessageA(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t flags = x86_arg(c, 0), msg_id = x86_arg(c, 2), buf = x86_arg(c, 4), cap = x86_arg(c, 5);
    stdcall_clean(c, 7);
    char msg[128];
    int n = snprintf(msg, sizeof(msg), "Win32 error %u", msg_id);
    if ((flags & 0x100U /* FORMAT_MESSAGE_ALLOCATE_BUFFER */) && buf) {
        uint32_t p = rt_alloc32((size_t)n + 1);
        memcpy(RT_PTR(p), msg, (size_t)n + 1);
        W32(buf, p);
        c->rax = (uint32_t)n;
        return;
    }
    if (buf && cap > 0) {
        size_t cp = ((size_t)n < cap - 1) ? (size_t)n : (size_t)(cap - 1);
        memcpy(RT_PTR(buf), msg, cp);
        ((char *)RT_PTR(buf))[cp] = '\0';
        c->rax = (uint32_t)cp;
        return;
    }
    c->rax = 0;
}
static void w32_lstrcpyA(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t dst = x86_arg(c, 0), src = x86_arg(c, 1); stdcall_clean(c, 2);
    if (dst && src) strcpy((char *)RT_PTR(dst), (const char *)RT_PTR(src));
    c->rax = dst;
}
static void w32_lstrlenA(CPU64 *c, void *ud) {
    (void)ud;
    const char *s = x86_cstr(x86_arg(c, 0)); stdcall_clean(c, 1);
    c->rax = s ? (uint32_t)strlen(s) : 0;
}
static void w32_GetDriveType(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 1); c->rax = 3U /* DRIVE_FIXED */; }
static void w32_SetHandleCount(CPU64 *c, void *ud) { (void)ud; uint32_t n = x86_arg(c, 0); stdcall_clean(c, 1); c->rax = n; }
static void w32_ret1_2(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 2); c->rax = 1; }
static void w32_ret0_4(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 4); c->rax = 0; }
static void w32_ret1_4(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 4); c->rax = 1; }
static void w32_ret0_10(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 10); c->rax = 0; }

/* ---- 32-bit Advapi32 Registry ---- */
static uint32_t reg32_open_key(const char *sub) {
    for (int i = 0; i < REG32_MAX_KEYS; i++) {
        if (g_reg32_keys[i].used && strcasecmp(g_reg32_keys[i].path, sub) == 0) return REG32_BASE + (uint32_t)i;
    }
    for (int i = 0; i < REG32_MAX_KEYS; i++) {
        if (!g_reg32_keys[i].used) {
            g_reg32_keys[i].used = 1;
            snprintf(g_reg32_keys[i].path, sizeof(g_reg32_keys[i].path), "%s", sub);
            return REG32_BASE + (uint32_t)i;
        }
    }
    return 0;
}
static void w32_RegOpenKeyExA(CPU64 *c, void *ud) {
    (void)ud;
    const char *sub = x86_cstr(x86_arg(c, 1)); uint32_t out = x86_arg(c, 4);
    stdcall_clean(c, 5);
    uint32_t hk = reg32_open_key(sub ? sub : "");
    if (out) W32(out, hk);
    c->rax = hk ? 0U : 2U;
}
static void w32_RegCreateKeyExA(CPU64 *c, void *ud) {
    (void)ud;
    const char *sub = x86_cstr(x86_arg(c, 1)); uint32_t out = x86_arg(c, 7), disp = x86_arg(c, 8);
    stdcall_clean(c, 9);
    uint32_t hk = reg32_open_key(sub ? sub : "");
    if (out) W32(out, hk);
    if (disp) W32(disp, 1U);
    c->rax = hk ? 0U : 5U;
}
static void w32_RegSetValueExA(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t hk = x86_arg(c, 0); const char *name = x86_cstr(x86_arg(c, 1));
    uint32_t type = x86_arg(c, 3), data = x86_arg(c, 4), cb = x86_arg(c, 5);
    stdcall_clean(c, 6);
    if (hk < REG32_BASE || hk >= REG32_BASE + REG32_MAX_KEYS || !g_reg32_keys[hk - REG32_BASE].used) { c->rax = 6U; return; }
    const char *kp = g_reg32_keys[hk - REG32_BASE].path;
    const char *vn = name ? name : "";
    int idx = -1;
    for (int i = 0; i < REG32_MAX_VALS; i++) {
        if (g_reg32_vals[i].used && strcasecmp(g_reg32_vals[i].key, kp) == 0 && strcasecmp(g_reg32_vals[i].name, vn) == 0) { idx = i; break; }
        if (!g_reg32_vals[i].used && idx < 0) idx = i;
    }
    if (idx >= 0) {
        g_reg32_vals[idx].used = 1;
        snprintf(g_reg32_vals[idx].key, sizeof(g_reg32_vals[idx].key), "%s", kp);
        snprintf(g_reg32_vals[idx].name, sizeof(g_reg32_vals[idx].name), "%s", vn);
        g_reg32_vals[idx].type = type;
        uint32_t cp = (cb <= sizeof(g_reg32_vals[idx].data)) ? cb : (uint32_t)sizeof(g_reg32_vals[idx].data);
        g_reg32_vals[idx].size = cp;
        if (data && cp) memcpy(g_reg32_vals[idx].data, RT_PTR(data), cp);
    }
    c->rax = 0;
}
static void w32_RegQueryValueExA(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t hk = x86_arg(c, 0); const char *name = x86_cstr(x86_arg(c, 1));
    uint32_t ptype = x86_arg(c, 3), pdata = x86_arg(c, 4), pcb = x86_arg(c, 5);
    stdcall_clean(c, 6);
    if (hk < REG32_BASE || hk >= REG32_BASE + REG32_MAX_KEYS || !g_reg32_keys[hk - REG32_BASE].used) { c->rax = 2U; return; }
    const char *kp = g_reg32_keys[hk - REG32_BASE].path;
    const char *vn = name ? name : "";
    for (int i = 0; i < REG32_MAX_VALS; i++) {
        if (g_reg32_vals[i].used && strcasecmp(g_reg32_vals[i].key, kp) == 0 && strcasecmp(g_reg32_vals[i].name, vn) == 0) {
            if (ptype) W32(ptype, g_reg32_vals[i].type);
            uint32_t cap = pcb ? R32(pcb) : 0;
            if (pcb) W32(pcb, g_reg32_vals[i].size);
            if (pdata && cap >= g_reg32_vals[i].size) memcpy(RT_PTR(pdata), g_reg32_vals[i].data, g_reg32_vals[i].size);
            c->rax = 0;
            return;
        }
    }
    c->rax = 2U;
}

/* ---- 32-bit RPCRT4 (UUID) / Winsock / Shell32 ---- */
static void w32_UuidCreate(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t out = x86_arg(c, 0); stdcall_clean(c, 1);
    if (out) {
        uint8_t b[16];
        arc4random_buf(b, 16);
        b[6] = (uint8_t)((b[6] & 0x0FU) | 0x40U);
        b[8] = (uint8_t)((b[8] & 0x3FU) | 0x80U);
        memcpy(RT_PTR(out), b, 16);
    }
    c->rax = 0;
}
static void w32_UuidToStringA(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t u = x86_arg(c, 0), out = x86_arg(c, 1); stdcall_clean(c, 2);
    if (u && out) {
        const uint8_t *b = (const uint8_t *)RT_PTR(u);
        uint32_t s = rt_alloc32(40);
        snprintf((char *)RT_PTR(s), 40, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                 b[3], b[2], b[1], b[0], b[5], b[4], b[7], b[6], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
        W32(out, s);
    }
    c->rax = 0;
}
static void w32_UuidFromStringA(CPU64 *c, void *ud) {
    (void)ud;
    const char *s = x86_cstr(x86_arg(c, 0)); uint32_t out = x86_arg(c, 1);
    stdcall_clean(c, 2);
    if (s && out) {
        unsigned int d1 = 0, d2 = 0, d3 = 0, b[8] = {0};
        if (sscanf(s, "%8x-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x",
                   &d1, &d2, &d3, &b[0], &b[1], &b[2], &b[3], &b[4], &b[5], &b[6], &b[7]) == 11) {
            W32(out + 0, d1); W16(out + 4, (uint16_t)d2); W16(out + 6, (uint16_t)d3);
            for (int i = 0; i < 8; i++) W8(out + 8 + (uint32_t)i, (uint8_t)b[i]);
        }
    }
    c->rax = 0;
}
static void w32_htonl(CPU64 *c, void *ud) { (void)ud; uint32_t v = x86_arg(c, 0); stdcall_clean(c, 1); c->rax = htonl(v); }
static void w32_htons(CPU64 *c, void *ud) { (void)ud; uint16_t v = (uint16_t)x86_arg(c, 0); stdcall_clean(c, 1); c->rax = htons(v); }
static void w32_ntohl(CPU64 *c, void *ud) { (void)ud; uint32_t v = x86_arg(c, 0); stdcall_clean(c, 1); c->rax = ntohl(v); }
static void w32_ntohs(CPU64 *c, void *ud) { (void)ud; uint16_t v = (uint16_t)x86_arg(c, 0); stdcall_clean(c, 1); c->rax = ntohs(v); }
static void w32_gethostname(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t buf = x86_arg(c, 0), len = x86_arg(c, 1); stdcall_clean(c, 2);
    c->rax = (buf && len && gethostname((char *)RT_PTR(buf), len) == 0) ? 0U : 0xFFFFFFFFU;
}
static void w32_WSAStartup(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t ver = x86_arg(c, 0), out = x86_arg(c, 1); stdcall_clean(c, 2);
    if (out) { memset(RT_PTR(out), 0, 400); W16(out + 0, (uint16_t)ver); W16(out + 2, 0x0202U); }
    c->rax = 0;
}
static void w32_ShellExecuteA(CPU64 *c, void *ud) { (void)ud; stdcall_clean(c, 6); c->rax = 33U; }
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
        c->rax = 255U; /* GetCurrentBatteryPower */
        return;
    } else if (kind == 4U /* Utils */ && slot == 9) {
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
static uint32_t steam32_kind_from_name(const char *ver) {
    if (!ver) return 7U;
    if (strstr(ver, "SteamUserStats")) return 5U;
    if (strstr(ver, "SteamUser")) return 1U;
    if (strstr(ver, "SteamFriends")) return 2U;
    if (strstr(ver, "SteamApps") || strstr(ver, "STEAMAPPS")) return 3U;
    if (strstr(ver, "SteamUtils")) return 4U;
    if (strstr(ver, "STEAMREMOTESTORAGE")) return 6U;
    return 7U;
}
static void s32_SteamInternal_ContextInit(CPU64 *c, void *ud) {
    (void)ud;
    uint32_t p = x86_arg(c, 0); /* cdecl: [0]=pFn, [4]=counter, [8]=ctx */
    if (p) {
        uint32_t pfn = R32(p + 0U);
        uint32_t cnt = R32(p + 4U);
        uint32_t ctx = p + 8U;
        if (cnt != 1U) {
            W32(p + 4U, 1U);
            if (pfn && rt_is_lifted_code((uint64_t)pfn)) {
                uint32_t args[1] = { ctx };
                rt_invoke_x86(c, pfn, 1, args);
            }
        }
        c->rax = ctx;
        return;
    }
    c->rax = 0;
}
static void s32_SteamInternal_CreateInterface(CPU64 *c, void *ud) {
    (void)ud;
    const char *ver = x86_cstr(x86_arg(c, 0));
    c->rax = steam32_get_obj(steam32_kind_from_name(ver));
}
static void s32_SteamInternal_FindOrCreateUserInterface(CPU64 *c, void *ud) {
    (void)ud;
    const char *ver = x86_cstr(x86_arg(c, 1));
    c->rax = steam32_get_obj(steam32_kind_from_name(ver));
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
    REG("CloseHandle", w32_CloseHandle);
    REG("GetSystemInfo", w32_GetSystemInfo);
    REG("GetNativeSystemInfo", w32_GetSystemInfo);
    REG("GetVersion", w32_GetVersion);
    REG("GetVersionExA", w32_GetVersionEx);
    REG("GetVersionExW", w32_GetVersionEx);
    REG("OutputDebugStringA", w32_OutputDebugStringA);
    REG("OutputDebugStringW", w32_ret0_1);
    REG("RaiseException", w32_RaiseException);
    REG("RtlUnwind", w32_ret0_4);
    REG("InterlockedIncrement", w32_InterlockedInc);
    REG("InterlockedDecrement", w32_InterlockedDec);
    REG("InterlockedExchange", w32_InterlockedXchg);
    REG("InterlockedCompareExchange", w32_InterlockedCmpXchg);
    /* File I/O, Threading, Time, Locale, Misc Kernel32 */
    REG("CreateFileA", w32_CreateFileA);
    REG("CreateFileW", w32_CreateFileW);
    REG("ReadFile", w32_ReadFile);
    REG("SetFilePointer", w32_SetFilePointer);
    REG("SetEndOfFile", w32_SetEndOfFile);
    REG("FlushFileBuffers", w32_FlushFileBuffers);
    REG("GetFileAttributesA", w32_GetFileAttributesA);
    REG("GetFileInformationByHandle", w32_GetFileInformationByHandle);
    REG("GetFullPathNameA", w32_GetFullPathNameA);
    REG("GetCurrentDirectoryW", w32_GetCurrentDirectoryW);
    REG("CopyFileA", w32_CopyFileA);
    REG("DeleteFileA", w32_DeleteFileA);
    REG("FindFirstFileExA", w32_FindFirstFileExA);
    REG("FindNextFileA", w32_FindNextFileA);
    REG("FindClose", w32_FindClose);
    REG("CreateFileMappingA", w32_CreateFileMappingA);
    REG("MapViewOfFile", w32_MapViewOfFile);
    REG("UnmapViewOfFile", w32_ret1_1);
    REG("GetDriveTypeA", w32_GetDriveType);
    REG("GetDriveTypeW", w32_GetDriveType);
    REG("PeekNamedPipe", w32_ret0_6);
    REG("CreateThread", w32_CreateThread);
    REG("WaitForSingleObject", w32_WaitForSingleObject);
    REG("WaitForMultipleObjects", w32_WaitForMultipleObjects);
    REG("GetExitCodeThread", w32_GetExitCodeThread);
    REG("ResumeThread", w32_ret0_1);
    REG("CreateProcessA", w32_ret0_10);
    REG("GetLocalTime", w32_GetLocalTime);
    REG("FileTimeToLocalFileTime", w32_FileTimeToLocalFileTime);
    REG("FileTimeToSystemTime", w32_FileTimeToSystemTime);
    REG("GetTimeZoneInformation", w32_GetTimeZoneInformation);
    REG("CompareStringW", w32_CompareStringW);
    REG("GetLocaleInfoA", w32_GetLocaleInfoA);
    REG("GetLocaleInfoW", w32_GetLocaleInfoW);
    REG("GetUserDefaultLCID", w32_GetUserDefaultLCID);
    REG("IsValidLocale", w32_ret1_2);
    REG("EnumSystemLocalesA", w32_ret1_2);
    REG("GetDateFormatA", w32_GetDateFormatA);
    REG("GetTimeFormatA", w32_GetTimeFormatA);
    REG("SetEnvironmentVariableA", w32_SetEnvA);
    REG("SetEnvironmentVariableW", w32_SetEnvW);
    REG("GetConsoleCP", w32_GetACP);
    REG("GetConsoleMode", w32_GetConsoleMode);
    REG("WriteConsoleW", w32_WriteConsoleW);
    REG("SetStdHandle", w32_ret1_2);
    REG("SetHandleCount", w32_SetHandleCount);
    REG("HeapSetInformation", w32_ret1_4);
    REG("LocalFree", w32_ret0_1);
    REG("FormatMessageA", w32_FormatMessageA);
    REG("lstrcpyA", w32_lstrcpyA);
    REG("lstrlenA", w32_lstrlenA);
    REG("wsprintfA", s32_sprintf);
    /* Advapi32 Registry */
    REG("RegOpenKeyExA", w32_RegOpenKeyExA);
    REG("RegCreateKeyExA", w32_RegCreateKeyExA);
    REG("RegQueryValueExA", w32_RegQueryValueExA);
    REG("RegSetValueExA", w32_RegSetValueExA);
    REG("RegCloseKey", w32_ret0_1);
    /* RPCRT4 / Winsock / Shell32 */
    REG("UuidCreate", w32_UuidCreate);
    REG("UuidToStringA", w32_UuidToStringA);
    REG("UuidFromStringA", w32_UuidFromStringA);
    REG("RpcStringFreeA", w32_ret0_1);
    REG("htonl", w32_htonl);   REG("#8", w32_htonl);   REG("wsock32.dll!#8", w32_htonl);
    REG("htons", w32_htons);   REG("#9", w32_htons);   REG("wsock32.dll!#9", w32_htons);
    REG("ntohl", w32_ntohl);   REG("#14", w32_ntohl);  REG("wsock32.dll!#14", w32_ntohl);
    REG("ntohs", w32_ntohs);   REG("#15", w32_ntohs);  REG("wsock32.dll!#15", w32_ntohs);
    REG("gethostname", w32_gethostname); REG("#52", w32_gethostname); REG("wsock32.dll!#52", w32_gethostname);
    REG("WSAStartup", w32_WSAStartup); REG("#115", w32_WSAStartup); REG("wsock32.dll!#115", w32_WSAStartup);
    REG("WSACleanup", w32_ret0_0);     REG("#116", w32_ret0_0);     REG("wsock32.dll!#116", w32_ret0_0);
    REG("ShellExecuteA", w32_ShellExecuteA);
    REG("ShellExecuteExA", w32_ret1_1);
    /* 32-bit SteamAPI */
    REG("SteamAPI_Init", s32_steam_ret1);
    REG("SteamAPI_InitSafe", s32_steam_ret1);
    REG("SteamAPI_InitFlat", s32_steam_ret0);
    REG("SteamAPI_Shutdown", s32_steam_ret0);
    REG("SteamAPI_RunCallbacks", s32_steam_ret0);
    REG("SteamAPI_IsSteamRunning", s32_steam_ret1);
    REG("SteamAPI_RestartAppIfNecessary", s32_steam_ret0);
    REG("SteamAPI_SetTryCatchCallbacks", s32_steam_ret0);
    REG("SteamAPI_GetHSteamUser", s32_steam_ret1);
    REG("SteamAPI_GetHSteamPipe", s32_steam_ret1);
    REG("SteamGameServer_GetHSteamUser", s32_steam_ret0);
    REG("SteamGameServer_GetHSteamPipe", s32_steam_ret0);
    REG("SteamInternal_ContextInit", s32_SteamInternal_ContextInit);
    REG("SteamInternal_CreateInterface", s32_SteamInternal_CreateInterface);
    REG("SteamInternal_FindOrCreateUserInterface", s32_SteamInternal_FindOrCreateUserInterface);
    REG("SteamInternal_FindOrCreateGameServerInterface", s32_steam_ret0);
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
