/* Minimal native ARM64 mock of libEOSSDK-Mac-Shipping.dylib for UBSan unit tests. */
#include <stdint.h>
#include <string.h>

typedef void (*EosCb)(const void *data);

typedef struct {
    int32_t     ResultCode;
    int32_t     _pad;
    void       *ClientData;
    void       *LocalUserId;
    void       *ContinuanceToken;
} MockLoginInfo;

typedef struct {
    void       *ClientData;
    const void *MessageData;
    uint32_t    MessageDataSizeBytes;
    uint32_t    _pad;
} MockAcMsgInfo;

static int   g_plat_dummy = 0x504C4154;
static int   g_conn_dummy = 0x434F4E4E;
static int   g_ac_dummy   = 0x41434C49;
static int   g_uid_dummy  = 0x55534552;

static EosCb g_login_cb = NULL;
static void *g_login_cd = NULL;
static EosCb g_ac_msg_cb = NULL;
static void *g_ac_msg_cd = NULL;
static int   g_ac_session_active = 0;

int32_t EOS_Initialize(const void *opts) {
    if (!opts) return 10;
    const uint8_t *p = (const uint8_t *)opts;
    /* Bridge must clear guest allocator function pointers at offsets +8, +16, +24. */
    uint64_t f0 = 0, f1 = 0, f2 = 0;
    memcpy(&f0, p + 8, 8);
    memcpy(&f1, p + 16, 8);
    memcpy(&f2, p + 24, 8);
    if (f0 || f1 || f2) return 20;
    return 0; /* EOS_Success */
}

void *EOS_Platform_Create(const void *opts) {
    if (!opts) return NULL;
    const uint8_t *p = (const uint8_t *)opts;
    int32_t ver = 0;
    memcpy(&ver, p, 4);
    /* Verify Windows CacheDirectory was normalized to POSIX slashes (no backslashes). */
    if (ver >= 6) {
        const char *cache = NULL;
        memcpy(&cache, p + 96, 8);
        if (!cache || strchr(cache, '\\') != NULL) return NULL;
    }
    /* Verify Windows RTCOptions->PlatformSpecificOptions was cleared. */
    if (ver >= 11) {
        const uint8_t *rtc = NULL;
        memcpy(&rtc, p + 112, 8);
        if (rtc) {
            void *ps = NULL;
            memcpy(&ps, rtc + 8, 8);
            if (ps != NULL) return NULL;
        }
    }
    return &g_plat_dummy;
}

void *EOS_Platform_GetConnectInterface(void *plat) {
    return (plat == &g_plat_dummy) ? &g_conn_dummy : NULL;
}

void *EOS_Platform_GetAntiCheatClientInterface(void *plat) {
    return (plat == &g_plat_dummy) ? &g_ac_dummy : NULL;
}

void EOS_Connect_Login(void *conn, const void *opts, void *client_data, EosCb cb) {
    (void)opts;
    if (conn != &g_conn_dummy) return;
    g_login_cb = cb;
    g_login_cd = client_data;
}

uint64_t EOS_AntiCheatClient_AddNotifyMessageToServer(void *ac, const void *opts, void *client_data, EosCb cb) {
    (void)opts;
    if (ac != &g_ac_dummy) return 0;
    g_ac_msg_cb = cb;
    g_ac_msg_cd = client_data;
    return 77ULL;
}

int32_t EOS_AntiCheatClient_AddExternalIntegrityCatalog(void *ac, const void *opts) {
    if (ac != &g_ac_dummy || !opts) return 10;
    const char *path = NULL;
    memcpy(&path, (const uint8_t *)opts + 8, 8);
    if (!path || strchr(path, '\\') != NULL) return 21;
    return 0;
}

int32_t EOS_AntiCheatClient_BeginSession(void *ac, const void *opts) {
    (void)opts;
    if (ac != &g_ac_dummy) return 10;
    g_ac_session_active = 1;
    return 0;
}

int32_t EOS_AntiCheatClient_EndSession(void *ac, const void *opts) {
    (void)opts;
    if (ac != &g_ac_dummy) return 10;
    g_ac_session_active = 0;
    return 0;
}

void EOS_Platform_Tick(void *plat) {
    if (plat != &g_plat_dummy) return;
    if (g_login_cb) {
        EosCb cb = g_login_cb;
        g_login_cb = NULL;
        MockLoginInfo info = { 0, 0, g_login_cd, &g_uid_dummy, NULL };
        cb(&info);
    }
    if (g_ac_session_active && g_ac_msg_cb) {
        static const uint8_t pkt[4] = { 0xEA, 0xC1, 0x20, 0x26 };
        MockAcMsgInfo msg = { g_ac_msg_cd, pkt, 4, 0 };
        g_ac_msg_cb(&msg);
        g_ac_session_active = 0;
    }
}

const char *EOS_EResult_ToString(int32_t res) {
    return (res == 0) ? "EOS_Success" : "EOS_MockError";
}
