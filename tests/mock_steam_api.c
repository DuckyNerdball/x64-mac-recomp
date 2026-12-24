/* Minimal stand-in for Valve's macOS libsteam_api.dylib: pack(4) callbacks and flat C methods. */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#pragma pack(push, 4)
typedef struct { int32_t user, id; uint8_t *param; int32_t size; } CallbackMsg;
typedef struct { int32_t result; uint64_t lobby; } LobbyCreated;
typedef struct { uint64_t call; int32_t id; uint32_t size; } CallCompleted;
#pragma pack(pop)

static LobbyCreated  g_lobby = { 1, 0x0186000012345678ULL };
static CallCompleted g_done  = { 77, 513, sizeof(LobbyCreated) };
static int g_next = 0;
static float g_stat = 0;

bool SteamAPI_Init(void) { return true; }
int32_t SteamAPI_GetHSteamUser(void) { return 1; }
int32_t SteamAPI_GetHSteamPipe(void) { return 1; }
bool SteamAPI_ManualDispatch_GetNextCallback(int32_t pipe, CallbackMsg *m) {
    (void)pipe;
    if (g_next > 1) return false;
    m->user = 1;
    m->id = g_next ? 703 : 513;
    m->param = g_next ? (uint8_t *)&g_done : (uint8_t *)&g_lobby;
    m->size = g_next ? (int)sizeof(g_done) : (int)sizeof(g_lobby);
    g_next++;
    return true;
}
bool SteamAPI_ManualDispatch_GetAPICallResult(int32_t pipe, uint64_t call, void *out, int size, int id, bool *failed) {
    (void)pipe;
    if (call != 77 || id != 513 || size != (int)sizeof(g_lobby)) return false; /* Steam rejects a wrong size */
    memcpy(out, &g_lobby, sizeof(g_lobby));
    *failed = false;
    return true;
}
bool SteamAPI_ISteamUtils_GetAPICallResult(void *self, uint64_t call, void *out, int size, int id, bool *failed) {
    return self == (void *)0x4242424242 && SteamAPI_ManualDispatch_GetAPICallResult(1, call, out, size, id, failed);
}
bool SteamAPI_ISteamApps_BIsDlcInstalled(void *self, uint32_t app) { return self == (void *)0x4242424242 && app == 5; }
bool SteamAPI_ISteamUserStats_SetStatFloat(void *self, const char *name, float v) {
    (void)self;
    g_stat = v;
    return strcmp(name, "km") == 0;
}
float mock_stat(void) { return g_stat; }
