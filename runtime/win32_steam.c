#include "runtime64.h"
#include "win64_abi.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void w_steam_ret0(CPU64 *c, void *ud) { (void)ud; c->rax = 0; }
static void w_steam_ret1(CPU64 *c, void *ud) { (void)ud; c->rax = 1; }

/* ---- Native macOS ARM64 libsteam_api.dylib bridge ---- */
static void *g_steam_dl = NULL;
static int   g_steam_dl_tried = 0;
static uint64_t g_steam_ctx_gen = 1;
static uint64_t g_steam_vt[128];
static int      g_steam_vt_init = 0;

typedef struct {
    uint64_t *lpVtbl;
    void     *real_obj;
    char      ver[48];
} SteamProxy;

static SteamProxy *g_steam_proxies[64];
static int g_steam_proxy_cnt = 0;
static pthread_mutex_t g_steam_mu = PTHREAD_MUTEX_INITIALIZER;

static void *steam_dl(void) {
    if (g_steam_dl_tried) return g_steam_dl;
    g_steam_dl_tried = 1;
    const char *env = getenv("ELF64_STEAM_DYLIB");
    if (env && *env) g_steam_dl = dlopen(env, RTLD_LAZY | RTLD_LOCAL);
    if (!g_steam_dl) {
        const char *home = getenv("HOME");
        if (home && *home) {
            char p[1024];
            snprintf(p, sizeof(p),
                     "%s/Library/Application Support/Steam/Steam.AppBundle/Steam/Contents/MacOS/"
                     "Frameworks/Steam Helper.app/Contents/MacOS/libsteam_api.dylib", home);
            g_steam_dl = dlopen(p, RTLD_LAZY | RTLD_LOCAL);
        }
    }
    return g_steam_dl;
}

static uint64_t steam_wrap_iface(void *real_obj, const char *ver);

static int looks_like_steam_ver(uint64_t va) {
    if (va < 0x100000ULL) return 0;
    const char *s = (const char *)(uintptr_t)va;
    return (strncmp(s, "Steam", 5) == 0 || strncmp(s, "STEAM", 5) == 0);
}

static void steam_noop_cb(void) {}

static void steam_vt_trampoline(CPU64 *c, void *ud) {
    size_t slot = (size_t)(uintptr_t)ud;
    SteamProxy *px = (SteamProxy *)(uintptr_t)c->rcx;
    if (!px || !px->real_obj) { c->rax = 0; return; }
    int is_csteamid_sret =
        ((strncasecmp(px->ver, "SteamUser", 9) == 0 && px->ver[9] >= '0' && px->ver[9] <= '9' && slot == 2) ||
         (strncasecmp(px->ver, "SteamApps", 9) == 0 && slot == 17));
    void **rvt = *(void ***)px->real_obj;
    /* Itanium ABI puts 2 vtable slots (D1, D0) for virtual ~ISteamHTMLSurface(); MSVC puts 1. */
    if (strncmp(px->ver, "STEAMHTMLSURFACE", 16) == 0) {
        if (slot == 0) { c->rax = 0; return; }
        slot += 1;
    }
    /* shortcut: return NULL from ISteamNetworkingSockets::CreateFakeUDPPort (slot 46) because it returns a native ARM64 ISteamNetworkingFakeUDPPort* whose messages contain native m_pfnRelease callbacks; wrap FakeUDPPort + SteamNetworkingMessage_t if Valve SDR FakeIP is needed. */
    if (strncmp(px->ver, "SteamNetworkingSockets", 22) == 0 && slot == 46) {
        c->rax = 0;
        return;
    }
    typedef uint64_t (*Arm64Fn)(uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t);
    Arm64Fn fn = (Arm64Fn)rvt[slot];
    if (is_csteamid_sret) {
        uint64_t id = fn((uint64_t)(uintptr_t)px->real_obj, c->r8, c->r9,
                         win64_arg_i(c, 4), win64_arg_i(c, 5), win64_arg_i(c, 6), 0, 0);
        if (c->rdx) W64(c->rdx, id);
        c->rax = c->rdx;
        return;
    }
    /* Never hand raw guest x86_64 callback pointers (e.g. SetDebugOutputFunction/SetWarningMessageHook) to native ARM64 steamclient.dylib. */
    uint64_t a1 = rt_is_lifted_code(c->rdx) ? (uint64_t)(uintptr_t)steam_noop_cb : c->rdx;
    uint64_t a2 = rt_is_lifted_code(c->r8)  ? (uint64_t)(uintptr_t)steam_noop_cb : c->r8;
    uint64_t a3 = rt_is_lifted_code(c->r9)  ? (uint64_t)(uintptr_t)steam_noop_cb : c->r9;
    uint64_t r = fn((uint64_t)(uintptr_t)px->real_obj, a1, a2, a3,
                    win64_arg_i(c, 4), win64_arg_i(c, 5), win64_arg_i(c, 6), win64_arg_i(c, 7));
    if (r && strncmp(px->ver, "SteamClient", 11) == 0) {
        const char *subver = NULL;
        if (looks_like_steam_ver(c->r9)) subver = (const char *)(uintptr_t)c->r9;
        else if (looks_like_steam_ver(c->r8)) subver = (const char *)(uintptr_t)c->r8;
        if (subver) r = steam_wrap_iface((void *)(uintptr_t)r, subver);
    }
    c->rax = r;
}

static uint64_t steam_wrap_iface(void *real_obj, const char *ver) {
    if (!real_obj) return 0;
    pthread_mutex_lock(&g_steam_mu);
    if (!g_steam_vt_init) {
        for (size_t i = 0; i < 128; i++) {
            g_steam_vt[i] = rt_alloc_dynamic_thunk("ISteam::vcall", steam_vt_trampoline, (void *)(uintptr_t)i);
        }
        g_steam_vt_init = 1;
    }
    for (int i = 0; i < g_steam_proxy_cnt; i++) {
        if (g_steam_proxies[i]->real_obj == real_obj) {
            uint64_t res = (uint64_t)(uintptr_t)g_steam_proxies[i];
            pthread_mutex_unlock(&g_steam_mu);
            return res;
        }
    }
    SteamProxy *px = (SteamProxy *)calloc(1, sizeof(SteamProxy));
    px->lpVtbl = g_steam_vt;
    px->real_obj = real_obj;
    if (ver) snprintf(px->ver, sizeof(px->ver), "%s", ver);
    if (g_steam_proxy_cnt < 64) g_steam_proxies[g_steam_proxy_cnt++] = px;
    pthread_mutex_unlock(&g_steam_mu);
    return (uint64_t)(uintptr_t)px;
}

static void ensure_steam_appid_env(void) {
    if (getenv("SteamAppId") && getenv("SteamAppId")[0]) return;
    const char *root = getenv("ELF64_WIN_ROOT");
    char p[1024];
    snprintf(p, sizeof(p), "%s/steam_appid.txt", (root && *root) ? root : ".");
    FILE *f = fopen(p, "r");
    if (!f) return;
    char buf[32] = {0};
    if (fgets(buf, sizeof(buf), f)) {
        char *nl = strpbrk(buf, "\r\n \t");
        if (nl) *nl = '\0';
        if (buf[0]) { setenv("SteamAppId", buf, 0); setenv("SteamGameId", buf, 0); }
    }
    fclose(f);
}

static void w_SteamAPI_InitSafe(CPU64 *c, void *ud) {
    (void)ud;
    ensure_steam_appid_env();
    void *dl = steam_dl();
    if (!dl) { c->rax = 0; return; }
    typedef bool (*Fn)(void);
    Fn fn = (Fn)dlsym(dl, "SteamAPI_InitSafe");
    bool ok = fn ? fn() : false;
    if (ok) g_steam_ctx_gen++;
    c->rax = ok ? 1 : 0;
}
static void w_SteamAPI_Shutdown(CPU64 *c, void *ud) {
    (void)ud;
    void *dl = steam_dl();
    typedef void (*Fn)(void);
    Fn fn = dl ? (Fn)dlsym(dl, "SteamAPI_Shutdown") : NULL;
    if (fn) fn();
    c->rax = 0;
}
static void w_SteamAPI_RunCallbacks(CPU64 *c, void *ud) {
    (void)ud;
    void *dl = steam_dl();
    typedef void (*Fn)(void);
    Fn fn = dl ? (Fn)dlsym(dl, "SteamAPI_RunCallbacks") : NULL;
    if (fn) fn();
    c->rax = 0;
}
static void w_SteamAPI_GetHSteamUser(CPU64 *c, void *ud) {
    (void)ud;
    void *dl = steam_dl();
    typedef int32_t (*Fn)(void);
    Fn fn = dl ? (Fn)dlsym(dl, "SteamAPI_GetHSteamUser") : NULL;
    c->rax = fn ? (uint64_t)(uint32_t)fn() : 0;
}
static void w_SteamAPI_GetHSteamPipe(CPU64 *c, void *ud) {
    (void)ud;
    void *dl = steam_dl();
    typedef int32_t (*Fn)(void);
    Fn fn = dl ? (Fn)dlsym(dl, "SteamAPI_GetHSteamPipe") : NULL;
    c->rax = fn ? (uint64_t)(uint32_t)fn() : 0;
}
static void w_SteamInternal_CreateInterface(CPU64 *c, void *ud) {
    (void)ud;
    void *dl = steam_dl();
    const char *ver = (const char *)(uintptr_t)c->rcx;
    typedef void *(*Fn)(const char *);
    Fn fn = dl ? (Fn)dlsym(dl, "SteamInternal_CreateInterface") : NULL;
    void *obj = (fn && ver) ? fn(ver) : NULL;
    c->rax = steam_wrap_iface(obj, ver);
}
static void w_SteamInternal_FindOrCreateUserInterface(CPU64 *c, void *ud) {
    (void)ud;
    void *dl = steam_dl();
    int32_t huser = (int32_t)c->rcx;
    const char *ver = (const char *)(uintptr_t)c->rdx;
    typedef void *(*Fn)(int32_t, const char *);
    Fn fn = dl ? (Fn)dlsym(dl, "SteamInternal_FindOrCreateUserInterface") : NULL;
    void *obj = (fn && ver) ? fn(huser, ver) : NULL;
    c->rax = steam_wrap_iface(obj, ver);
}
static void w_SteamInternal_ContextInit(CPU64 *c, void *ud) {
    (void)ud;
    /* Steamworks ContextInitData: [0]=guest init_fn, [8]=counter, [16]=interface_ptr(s). */
    uint64_t ctx = c->rcx;
    if (!ctx) { c->rax = 0; return; }
    uint64_t init_fn = R64(ctx);
    uint64_t gen = R64(ctx + 8);
    if (gen != g_steam_ctx_gen) {
        W64(ctx + 8, g_steam_ctx_gen);
        W64(ctx + 16, 0);
        if (init_fn) {
            uint64_t saved_rcx = c->rcx, saved_rsp = c->rsp;
            c->rcx = ctx + 16;
            c->rsp = (c->rsp - 48ULL) & ~15ULL;
            push64(c, 0ULL);
            rt_call(c, init_fn);
            c->rsp = saved_rsp;
            c->rcx = saved_rcx;
        }
    }
    c->rax = ctx + 16;
}
static void w_SteamAPI_GetSteamInstallPath(CPU64 *c, void *ud) {
    (void)ud;
    static char path[1024];
    if (!path[0]) {
        const char *home = getenv("HOME");
        snprintf(path, sizeof(path), "%s/Library/Application Support/Steam", home ? home : "");
    }
    c->rax = (uint64_t)(uintptr_t)path;
}

void rt_register_win32_steam(void) {
    #define REG(name, fn) rt_register_shim(name, fn, NULL)
    REG("SteamAPI_Init", w_SteamAPI_InitSafe);
    REG("SteamAPI_InitSafe", w_SteamAPI_InitSafe);
    REG("SteamAPI_Shutdown", w_SteamAPI_Shutdown);
    REG("SteamAPI_RunCallbacks", w_SteamAPI_RunCallbacks);
    REG("SteamAPI_GetHSteamUser", w_SteamAPI_GetHSteamUser);
    REG("SteamAPI_GetHSteamPipe", w_SteamAPI_GetHSteamPipe);
    REG("SteamAPI_GetSteamInstallPath", w_SteamAPI_GetSteamInstallPath);
    REG("SteamInternal_ContextInit", w_SteamInternal_ContextInit);
    REG("SteamInternal_CreateInterface", w_SteamInternal_CreateInterface);
    REG("SteamInternal_FindOrCreateUserInterface", w_SteamInternal_FindOrCreateUserInterface);
    REG("SteamAPI_IsSteamRunning", w_steam_ret1);
    REG("SteamAPI_RestartAppIfNecessary", w_steam_ret0);
    REG("SteamAPI_SetTryCatchCallbacks", w_steam_ret0);
    REG("SteamAPI_RegisterCallback", w_steam_ret0);
    REG("SteamAPI_UnregisterCallback", w_steam_ret0);
    REG("SteamAPI_RegisterCallResult", w_steam_ret0);
    REG("SteamAPI_UnregisterCallResult", w_steam_ret0);
    REG("SteamAPI_SetBreakpadAppID", w_steam_ret0);
    REG("SteamAPI_SetMiniDumpComment", w_steam_ret0);
    REG("SteamAPI_UseBreakpadCrashHandler", w_steam_ret0);
    REG("SteamAPI_WriteMiniDump", w_steam_ret0);
    REG("SteamInternal_FindOrCreateGameServerInterface", w_steam_ret0);
    REG("SteamInternal_GameServer_Init", w_steam_ret0);
    REG("SteamGameServer_GetHSteamUser", w_steam_ret0);
    REG("SteamGameServer_GetHSteamPipe", w_steam_ret0);
    REG("SteamGameServer_RunCallbacks", w_steam_ret0);
    REG("SteamGameServer_Shutdown", w_steam_ret0);
    REG("SteamGameServer_BSecure", w_steam_ret0);
    REG("SteamGameServer_GetIPCCallCount", w_steam_ret0);
    #undef REG
}
