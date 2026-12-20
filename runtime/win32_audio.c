#include "runtime64.h"
#include "win64_abi.h"
#include <SDL.h>

#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void w_aud_ret0(CPU64 *c, void *ud)    { (void)ud; c->rax = 0; }
static void w_aud_ret1(CPU64 *c, void *ud)    { (void)ud; c->rax = 1; }
static void w_aud_ret_inv(CPU64 *c, void *ud) { (void)ud; c->rax = ~0ULL; }
static void w_aud_ret_err2(CPU64 *c, void *ud){ (void)ud; c->rax = 2; }

static SDL_AudioDeviceID g_sdl_audio_dev = 0;
static void w_waveOutOpen(CPU64 *c, void *ud) {
    (void)ud;
    if (c->rcx) W64(c->rcx, 0x60001ULL);
    if (!g_sdl_audio_dev && !getenv("ELF64_HEADLESS") && c->r8) {
        if (!SDL_WasInit(SDL_INIT_AUDIO)) SDL_InitSubSystem(SDL_INIT_AUDIO);
        SDL_AudioSpec want;
        SDL_zero(want);
        uint16_t ch = R16(c->r8 + 2);
        uint32_t hz = R32(c->r8 + 4);
        uint16_t bits = R16(c->r8 + 14);
        want.freq = (hz >= 8000 && hz <= 96000) ? (int)hz : 44100;
        want.channels = (ch >= 1 && ch <= 2) ? (Uint8)ch : 2;
        want.format = (bits == 8) ? AUDIO_U8 : AUDIO_S16LSB;
        want.samples = 1024;
        g_sdl_audio_dev = SDL_OpenAudioDevice(NULL, 0, &want, NULL, 0);
        if (g_sdl_audio_dev) SDL_PauseAudioDevice(g_sdl_audio_dev, 0);
    }
    c->rax = 0; /* MMSYSERR_NOERROR */
}
static void w_waveOutPrepareHeader(CPU64 *c, void *ud) {
    (void)ud;
    if (c->rdx) W32(c->rdx + 24, R32(c->rdx + 24) | 0x00000002U /* WHDR_PREPARED */);
    c->rax = 0;
}
static void w_waveOutWrite(CPU64 *c, void *ud) {
    (void)ud;
    if (c->rdx) {
        if (g_sdl_audio_dev) {
            uint64_t data_va = R64(c->rdx + 0);
            uint32_t len     = R32(c->rdx + 8);
            if (data_va && len > 0 && SDL_GetQueuedAudioSize(g_sdl_audio_dev) < 65536U) {
                SDL_QueueAudio(g_sdl_audio_dev, (const void *)(uintptr_t)data_va, len);
            }
        }
        W32(c->rdx + 24, R32(c->rdx + 24) | 0x00000001U /* WHDR_DONE */);
    }
    c->rax = 0;
}
static void w_waveOutGetPosition(CPU64 *c, void *ud) {
    (void)ud;
    if (c->rdx) W32(c->rdx + 4, 0);
    c->rax = 0;
}

/* ---- MMDeviceEnumerator + XAudio2 2.9 -> SDL2 Audio Bridge ---- */
typedef struct { const uint64_t *lpVtbl; } AudioComObj;

typedef struct {
    const uint64_t *lpVtbl;
    uint32_t        channels;
    uint32_t        sample_rate;
} XA2MasterVoice;

typedef struct {
    uint64_t end_byte;
    uint64_t ctx_va;
} XA2PendingBuf;

typedef struct {
    const uint64_t   *lpVtbl;
    SDL_AudioDeviceID dev;
    uint32_t          channels;
    uint32_t          sample_rate;
    uint32_t          bits;
    int               is_float;
    float             volume;
    float             freq_ratio;
    uint64_t          cb_va;
    uint64_t          total_submitted;
    uint64_t          samples_played;
    XA2PendingBuf     pend[32];
    int               pend_head;
    int               pend_tail;
    int               pend_count;
    int               draining;
} XA2SourceVoice;

static uint64_t g_vt_mm_enum[8], g_vt_mm_coll[8], g_vt_mm_dev[8], g_vt_prop_store[8];
static uint64_t g_vt_wasapi_client[16], g_vt_wasapi_render[8], g_vt_wasapi_clock[8];
static uint64_t g_vt_xa2[16], g_vt_xa2_27[16], g_vt_xa2_master[24], g_vt_xa2_27_master[24], g_vt_xa2_source[32];
static int      g_audio_vt_ready = 0;
static AudioComObj g_mm_enum_obj, g_mm_coll_obj, g_mm_dev_obj, g_prop_store_obj;

typedef struct {
    const uint64_t   *lpVtbl;
    const uint64_t   *render_vtbl;
    SDL_AudioDeviceID dev;
    uint32_t          sample_rate;
    uint32_t          channels;
    uint32_t          bits;
    uint32_t          frame_bytes;
    uint32_t          buffer_frames;
    uint8_t          *scratch;
    size_t            scratch_cap;
    int               started;
    uint64_t          event_handle;
    uint64_t          frames_written;
    int               ev_thread_running;
    pthread_t         ev_thread;
} WasapiClient;
typedef struct {
    const uint64_t *lpVtbl;
    WasapiClient   *client;
} WasapiRender;
typedef struct {
    const uint64_t *lpVtbl;
    WasapiClient   *client;
} WasapiClock;
#define XA2_MAX_VOICES 64
static XA2SourceVoice *g_xa2_voices[XA2_MAX_VOICES];
static float           g_xa2_master_vol = 1.0f;
static pthread_mutex_t g_xa2_mu = PTHREAD_MUTEX_INITIALIZER;

static uint64_t alloc_utf16_ascii(const char *s) {
    size_t n = strlen(s);
    uint16_t *w = (uint16_t *)calloc(n + 1, sizeof(uint16_t));
    if (!w) return 0;
    for (size_t i = 0; i < n; i++) w[i] = (uint8_t)s[i];
    return (uint64_t)(uintptr_t)w;
}

static void ac_qi(CPU64 *c, void *ud)  { (void)ud; if (c->r8) W64(c->r8, c->rcx); c->rax = 0; }
static void ac_add(CPU64 *c, void *ud) { (void)ud; c->rax = 1; }
static void ac_rel(CPU64 *c, void *ud) { (void)ud; c->rax = 0; }
static void ac_ok(CPU64 *c, void *ud)  { (void)ud; c->rax = 0; }
static void ac_void(CPU64 *c, void *ud){ (void)ud; }

static void mme_EnumAudioEndpoints(CPU64 *c, void *ud) {
    (void)ud;
    if (c->r9) W64(c->r9, (uint64_t)(uintptr_t)&g_mm_coll_obj);
    c->rax = 0;
}
static void mme_GetDefaultAudioEndpoint(CPU64 *c, void *ud) {
    (void)ud;
    if ((uint32_t)c->rdx == 1 /* eCapture */) {
        if (c->r9) W64(c->r9, 0);
        c->rax = 0x80070490ULL; /* E_NOTFOUND */
        return;
    }
    if (c->r9) W64(c->r9, (uint64_t)(uintptr_t)&g_mm_dev_obj);
    c->rax = 0;
}
static void mme_GetDevice(CPU64 *c, void *ud) {
    (void)ud;
    if (c->r8) W64(c->r8, (uint64_t)(uintptr_t)&g_mm_dev_obj);
    c->rax = 0;
}
static void mmc_GetCount(CPU64 *c, void *ud) {
    (void)ud;
    if (c->rdx) W32(c->rdx, 1);
    c->rax = 0;
}
static void mmc_Item(CPU64 *c, void *ud) {
    (void)ud;
    if ((uint32_t)c->rdx == 0 && c->r8) { W64(c->r8, (uint64_t)(uintptr_t)&g_mm_dev_obj); c->rax = 0; }
    else c->rax = 0x80070057ULL;
}

/* ---- WASAPI IAudioClient / IAudioRenderClient -> SDL2 Audio ---- */
static void wasapi_GetMixFormat(CPU64 *c, void *ud) {
    (void)ud;
    if (!c->rdx) { c->rax = 0x80004003ULL; return; }
    uint8_t *wf = (uint8_t *)calloc(1, 40);
    /* WAVEFORMATEX: IEEE_FLOAT, 2ch, 48000 Hz, 32-bit */
    uint16_t tag = 3, ch = 2, align = 8, bits = 32, cb = 0;
    uint32_t hz = 48000, bps = 48000 * 8;
    memcpy(wf + 0,  &tag,   2); memcpy(wf + 2,  &ch,    2);
    memcpy(wf + 4,  &hz,    4); memcpy(wf + 8,  &bps,   4);
    memcpy(wf + 12, &align, 2); memcpy(wf + 14, &bits,  2);
    memcpy(wf + 16, &cb,    2);
    W64(c->rdx, (uint64_t)(uintptr_t)wf);
    c->rax = 0;
}
static void wasapi_IsFormatSupported(CPU64 *c, void *ud) {
    (void)ud;
    if (c->r9) W64(c->r9, 0);
    c->rax = 0; /* S_OK */
}
static void wasapi_Initialize(CPU64 *c, void *ud) {
    (void)ud;
    WasapiClient *wc = (WasapiClient *)(uintptr_t)c->rcx;
    uint64_t fmt_va = win64_arg_i(c, 5);
    wc->channels = 2; wc->sample_rate = 48000; wc->bits = 32;
    int is_float = 1;
    if (fmt_va) {
        uint16_t tag = R16(fmt_va + 0);
        uint16_t ch  = R16(fmt_va + 2);
        uint32_t hz  = R32(fmt_va + 4);
        uint16_t bits = R16(fmt_va + 14);
        if (ch >= 1 && ch <= 8) wc->channels = ch;
        if (hz >= 8000 && hz <= 192000) wc->sample_rate = hz;
        if (bits == 16 || bits == 32) wc->bits = bits;
        is_float = (tag == 3) || (tag == 0xFFFE && wc->bits == 32);
    }
    wc->frame_bytes = wc->channels * (wc->bits / 8);
    wc->buffer_frames = 2048;
    wc->scratch_cap = (size_t)wc->buffer_frames * wc->frame_bytes;
    wc->scratch = (uint8_t *)calloc(1, wc->scratch_cap);
    if (!getenv("ELF64_HEADLESS")) {
        if (!SDL_WasInit(SDL_INIT_AUDIO)) SDL_InitSubSystem(SDL_INIT_AUDIO);
        SDL_AudioSpec want;
        SDL_zero(want);
        want.freq = (int)wc->sample_rate;
        want.channels = (Uint8)(wc->channels > 2 ? 2 : wc->channels);
        want.format = (is_float && wc->bits == 32) ? AUDIO_F32SYS : (wc->bits == 32 ? AUDIO_S32LSB : AUDIO_S16LSB);
        want.samples = 1024;
        wc->dev = SDL_OpenAudioDevice(NULL, 0, &want, NULL, 0);
    }
    c->rax = 0;
}
static void wasapi_GetBufferSize(CPU64 *c, void *ud) {
    (void)ud;
    WasapiClient *wc = (WasapiClient *)(uintptr_t)c->rcx;
    if (c->rdx) W32(c->rdx, wc ? wc->buffer_frames : 2048);
    c->rax = 0;
}
static void wasapi_GetCurrentPadding(CPU64 *c, void *ud) {
    (void)ud;
    WasapiClient *wc = (WasapiClient *)(uintptr_t)c->rcx;
    uint32_t pad = 0;
    if (wc && wc->dev && wc->frame_bytes) {
        uint32_t q = SDL_GetQueuedAudioSize(wc->dev) / wc->frame_bytes;
        pad = q > wc->buffer_frames ? wc->buffer_frames : q;
    }
    if (c->rdx) W32(c->rdx, pad);
    c->rax = 0;
}
static void wasapi_GetDevicePeriod(CPU64 *c, void *ud) {
    (void)ud;
    if (c->rdx) W64(c->rdx, 100000ULL); /* 10 ms in 100ns units */
    if (c->r8)  W64(c->r8,  30000ULL);
    c->rax = 0;
}
static void wasapi_signal_event(uint64_t hev) {
    if (!hev) return;
    void *ud = NULL;
    RTShimFn set_ev = rt_find_shim("SetEvent", &ud);
    if (set_ev) {
        CPU64 tmp;
        memset(&tmp, 0, sizeof(tmp));
        tmp.rcx = hev;
        set_ev(&tmp, ud);
    }
}
static void *wasapi_event_pump(void *arg) {
    WasapiClient *wc = (WasapiClient *)arg;
    while (wc->ev_thread_running) {
        if (wc->started && wc->event_handle) {
            uint32_t pad = 0;
            if (wc->dev && wc->frame_bytes) pad = SDL_GetQueuedAudioSize(wc->dev) / wc->frame_bytes;
            if (pad < wc->buffer_frames) wasapi_signal_event(wc->event_handle);
        }
        usleep(10000); /* 10 ms period */
    }
    return NULL;
}
static void wasapi_GetStreamLatency(CPU64 *c, void *ud) {
    (void)ud;
    if (c->rdx) W64(c->rdx, 100000ULL); /* 10 ms */
    c->rax = 0;
}
static void wasapi_SetEventHandle(CPU64 *c, void *ud) {
    (void)ud;
    WasapiClient *wc = (WasapiClient *)(uintptr_t)c->rcx;
    if (wc) {
        wc->event_handle = c->rdx;
        if (wc->event_handle && wc->started) wasapi_signal_event(wc->event_handle);
    }
    c->rax = 0;
}
static void wasapi_Start(CPU64 *c, void *ud) {
    (void)ud;
    WasapiClient *wc = (WasapiClient *)(uintptr_t)c->rcx;
    if (wc) {
        wc->started = 1;
        if (wc->dev) SDL_PauseAudioDevice(wc->dev, 0);
        if (wc->event_handle) {
            wasapi_signal_event(wc->event_handle);
            if (!wc->ev_thread_running) {
                wc->ev_thread_running = 1;
                pthread_create(&wc->ev_thread, NULL, wasapi_event_pump, wc);
                pthread_detach(wc->ev_thread);
            }
        }
    }
    c->rax = 0;
}
static void wasapi_Stop(CPU64 *c, void *ud) {
    (void)ud;
    WasapiClient *wc = (WasapiClient *)(uintptr_t)c->rcx;
    if (wc) { wc->started = 0; wc->ev_thread_running = 0; if (wc->dev) SDL_PauseAudioDevice(wc->dev, 1); }
    c->rax = 0;
}
static void wasapi_Reset(CPU64 *c, void *ud) {
    (void)ud;
    WasapiClient *wc = (WasapiClient *)(uintptr_t)c->rcx;
    if (wc) {
        wc->frames_written = 0;
        if (wc->dev) SDL_ClearQueuedAudio(wc->dev);
    }
    c->rax = 0;
}
static void wasapi_clock_GetFrequency(CPU64 *c, void *ud) {
    (void)ud;
    WasapiClock *clk = (WasapiClock *)(uintptr_t)c->rcx;
    if (c->rdx) W64(c->rdx, (clk && clk->client && clk->client->sample_rate) ? clk->client->sample_rate : 48000ULL);
    c->rax = 0;
}
static void wasapi_clock_GetPosition(CPU64 *c, void *ud) {
    (void)ud;
    WasapiClock *clk = (WasapiClock *)(uintptr_t)c->rcx;
    if (c->rdx) W64(c->rdx, (clk && clk->client) ? clk->client->frames_written : 0ULL);
    if (c->r8)  W64(c->r8, 0ULL);
    c->rax = 0;
}
static void wasapi_GetService(CPU64 *c, void *ud) {
    (void)ud;
    WasapiClient *wc = (WasapiClient *)(uintptr_t)c->rcx;
    /* IID_IAudioRenderClient = {F294ACFC-3146-4483-A7BF-ADDCA7C260E2} */
    static const uint8_t k_render[16] = {
        0xFC,0xAC,0x94,0xF2, 0x46,0x31, 0x83,0x44, 0xA7,0xBF, 0xAD,0xDC,0xA7,0xC2,0x60,0xE2
    };
    /* IID_IAudioClock = {CD63314F-3FBA-4A1B-812C-EF96358728E7} */
    static const uint8_t k_clock[16] = {
        0x4F,0x31,0x63,0xCD, 0xBA,0x3F, 0x1B,0x4A, 0x81,0x2C, 0xEF,0x96,0x35,0x87,0x28,0xE7
    };
    if (c->rdx && memcmp((const void *)(uintptr_t)c->rdx, k_render, 16) == 0 && c->r8) {
        WasapiRender *wr = (WasapiRender *)calloc(1, sizeof(WasapiRender));
        wr->lpVtbl = g_vt_wasapi_render;
        wr->client = wc;
        W64(c->r8, (uint64_t)(uintptr_t)wr);
        c->rax = 0;
        return;
    }
    if (c->rdx && memcmp((const void *)(uintptr_t)c->rdx, k_clock, 16) == 0 && c->r8) {
        WasapiClock *clk = (WasapiClock *)calloc(1, sizeof(WasapiClock));
        clk->lpVtbl = g_vt_wasapi_clock;
        clk->client = wc;
        W64(c->r8, (uint64_t)(uintptr_t)clk);
        c->rax = 0;
        return;
    }
    if (c->r8) W64(c->r8, 0);
    c->rax = 0x80004002ULL;
}
static void wasapi_GetBuffer(CPU64 *c, void *ud) {
    (void)ud;
    WasapiRender *wr = (WasapiRender *)(uintptr_t)c->rcx;
    WasapiClient *wc = wr ? wr->client : NULL;
    uint32_t nframes = (uint32_t)c->rdx;
    if (!wc || !c->r8) { c->rax = 0x80070057ULL; return; }
    size_t need = (size_t)nframes * wc->frame_bytes;
    if (need > wc->scratch_cap) {
        wc->scratch = (uint8_t *)realloc(wc->scratch, need);
        wc->scratch_cap = need;
    }
    memset(wc->scratch, 0, need);
    W64(c->r8, (uint64_t)(uintptr_t)wc->scratch);
    c->rax = 0;
}
static void wasapi_ReleaseBuffer(CPU64 *c, void *ud) {
    (void)ud;
    WasapiRender *wr = (WasapiRender *)(uintptr_t)c->rcx;
    WasapiClient *wc = wr ? wr->client : NULL;
    uint32_t nframes = (uint32_t)c->rdx;
    uint32_t flags   = (uint32_t)c->r8;
    if (wc && nframes > 0) {
        wc->frames_written += nframes;
        if (wc->dev && wc->scratch) {
            size_t bytes = (size_t)nframes * wc->frame_bytes;
            if (flags & 2U /* AUDCLNT_BUFFERFLAGS_SILENT */) memset(wc->scratch, 0, bytes);
            if (SDL_GetQueuedAudioSize(wc->dev) < (uint32_t)(wc->buffer_frames * wc->frame_bytes * 4U)) {
                SDL_QueueAudio(wc->dev, wc->scratch, (Uint32)bytes);
            }
        }
    }
    c->rax = 0;
}
static void mmd_Activate(CPU64 *c, void *ud) {
    (void)ud;
    uint64_t iid_va = c->rdx;
    uint64_t ppv = win64_arg_i(c, 4);
    /* IID_IAudioClient = {1CB9AD4C-DBFA-4C32-B178-C2F568A703B2} */
    static const uint8_t k_ac[16] = {
        0x4C,0xAD,0xB9,0x1C, 0xFA,0xDB, 0x32,0x4C, 0xB1,0x78, 0xC2,0xF5,0x68,0xA7,0x03,0xB2
    };
    if (iid_va && ppv && memcmp((const void *)(uintptr_t)iid_va, k_ac, 16) == 0) {
        WasapiClient *wc = (WasapiClient *)calloc(1, sizeof(WasapiClient));
        wc->lpVtbl = g_vt_wasapi_client;
        W64(ppv, (uint64_t)(uintptr_t)wc);
        c->rax = 0;
        return;
    }
    if (ppv) W64(ppv, 0);
    c->rax = 0x80004002ULL; /* E_NOINTERFACE */
}
static void mmd_OpenPropertyStore(CPU64 *c, void *ud) {
    (void)ud;
    if (c->r8) W64(c->r8, (uint64_t)(uintptr_t)&g_prop_store_obj);
    c->rax = 0;
}
static void mmd_GetId(CPU64 *c, void *ud) {
    (void)ud;
    if (c->rdx) W64(c->rdx, alloc_utf16_ascii("default"));
    c->rax = 0;
}
static void mmd_GetState(CPU64 *c, void *ud) {
    (void)ud;
    if (c->rdx) W32(c->rdx, 1); /* DEVICE_STATE_ACTIVE */
    c->rax = 0;
}
static void ps_GetCount(CPU64 *c, void *ud) { (void)ud; if (c->rdx) W32(c->rdx, 1); c->rax = 0; }
static void ps_GetValue(CPU64 *c, void *ud) {
    (void)ud;
    if (c->r8) {
        memset((void *)(uintptr_t)c->r8, 0, 24);
        uint32_t fmt0 = c->rdx ? R32(c->rdx) : 0U;
        /* PKEY_AudioEngine_DeviceFormat = {F19F064D-082C-4E27-BC73-6882A1BB8E4C}, pid=0 */
        if (fmt0 == 0xF19F064DU) {
            uint8_t *wfx = (uint8_t *)calloc(1, 40);
            /* WAVEFORMATEXTENSIBLE: 48000 Hz stereo float32 */
            W16((uint64_t)(uintptr_t)(wfx + 0), 0xFFFE);
            W16((uint64_t)(uintptr_t)(wfx + 2), 2);
            W32((uint64_t)(uintptr_t)(wfx + 4), 48000);
            W32((uint64_t)(uintptr_t)(wfx + 8), 48000 * 8);
            W16((uint64_t)(uintptr_t)(wfx + 12), 8);
            W16((uint64_t)(uintptr_t)(wfx + 14), 32);
            W16((uint64_t)(uintptr_t)(wfx + 16), 22);
            W16((uint64_t)(uintptr_t)(wfx + 18), 32);
            W32((uint64_t)(uintptr_t)(wfx + 20), 3); /* SPEAKER_FRONT_LEFT | RIGHT */
            static const uint8_t k_ieee[16] = {
                0x03,0x00,0x00,0x00, 0x00,0x00, 0x10,0x00, 0x80,0x00, 0x00,0xAA,0x00,0x38,0x9B,0x71
            };
            memcpy(wfx + 24, k_ieee, 16);
            W16(c->r8 + 0, 65 /* VT_BLOB */);
            W32(c->r8 + 8, 40);
            W64(c->r8 + 16, (uint64_t)(uintptr_t)wfx);
        } else {
            W16(c->r8 + 0, 31 /* VT_LPWSTR */);
            W64(c->r8 + 8, alloc_utf16_ascii("Apple Silicon Audio"));
        }
    }
    c->rax = 0;
}

static void xa2_fire_buf_end(CPU64 *c, XA2SourceVoice *v, uint64_t ctx_va) {
    if (!v || !v->cb_va) return;
    uint64_t vt = R64(v->cb_va);
    if (!vt) return;
    uint64_t fn = R64(vt + 0x20); /* IXAudio2VoiceCallback::OnBufferEnd */
    if (fn > 0x10000ULL) rt_invoke_win64(c, fn, v->cb_va, ctx_va, 0, 0, 0, 0);
}

static void xa2_drain_voice_claimed(CPU64 *c, XA2SourceVoice *v, int force_all) {
    uint64_t done_ctx[32];
    int n_done = 0;
    pthread_mutex_lock(&g_xa2_mu);
    if (v->pend_count > 0) {
        uint32_t queued = v->dev ? SDL_GetQueuedAudioSize(v->dev) : 0;
        uint64_t played = (v->total_submitted > queued) ? (v->total_submitted - queued) : 0;
        int limit = (!force_all && !v->dev) ? 1 : 32;
        while (v->pend_count > 0 && n_done < limit) {
            XA2PendingBuf top = v->pend[v->pend_head];
            /* Keep ~93ms (16 KiB) pre-buffered in CoreAudio to prevent underrun crackle. */
            if (!force_all && v->dev && top.end_byte > played + 16384ULL) break;
            v->pend_head = (v->pend_head + 1) & 31;
            v->pend_count--;
            done_ctx[n_done++] = top.ctx_va;
        }
    }
    pthread_mutex_unlock(&g_xa2_mu);
    for (int i = 0; i < n_done; i++) xa2_fire_buf_end(c, v, done_ctx[i]);
    __atomic_store_n(&v->draining, 0, __ATOMIC_RELEASE);
}

static void xa2_drain_voice(CPU64 *c, XA2SourceVoice *v, int force_all) {
    if (!v) return;
    if (__atomic_exchange_n(&v->draining, 1, __ATOMIC_ACQ_REL)) return;
    xa2_drain_voice_claimed(c, v, force_all);
}

void win32_poll_audio_callbacks(CPU64 *c) {
    for (int i = 0; i < XA2_MAX_VOICES; i++) {
        pthread_mutex_lock(&g_xa2_mu);
        XA2SourceVoice *v = g_xa2_voices[i];
        int claimed = (v && !__atomic_exchange_n(&v->draining, 1, __ATOMIC_ACQ_REL));
        pthread_mutex_unlock(&g_xa2_mu);
        if (claimed) xa2_drain_voice_claimed(c, v, 0);
    }
}

static void xa2_CreateSubmixVoice(CPU64 *c, void *ud) {
    (void)ud;
    uint64_t pp = c->rdx;
    uint32_t ch = (uint32_t)c->r8;
    uint32_t hz = (uint32_t)c->r9;
    XA2MasterVoice *sv = (XA2MasterVoice *)calloc(1, sizeof(XA2MasterVoice));
    sv->lpVtbl = g_vt_xa2_master;
    sv->channels = ch ? ch : 2;
    sv->sample_rate = hz ? hz : 48000;
    if (pp) W64(pp, (uint64_t)(uintptr_t)sv);
    c->rax = 0;
}

static void xa2_CreateMasteringVoice(CPU64 *c, void *ud) {
    int is_27 = (ud != NULL);
    uint64_t pp = c->rdx;
    uint32_t ch = (uint32_t)c->r8;
    uint32_t hz = (uint32_t)c->r9;
    XA2MasterVoice *mv = (XA2MasterVoice *)calloc(1, sizeof(XA2MasterVoice));
    mv->lpVtbl = is_27 ? g_vt_xa2_27_master : g_vt_xa2_master;
    mv->channels = ch ? ch : 2;
    mv->sample_rate = hz ? hz : 44100;
    if (pp) W64(pp, (uint64_t)(uintptr_t)mv);
    c->rax = 0;
}
static void xa27_GetDeviceCount(CPU64 *c, void *ud) {
    (void)ud;
    if (c->rdx) W32(c->rdx, 1);
    c->rax = 0;
}
static void xa27_GetDeviceDetails(CPU64 *c, void *ud) {
    (void)ud;
    uint64_t out = c->r8;
    if (!out) { c->rax = 0x80070057ULL; return; }
    memset((void *)(uintptr_t)out, 0, 0x430);
    const char *id = "default";
    const char *nm = "Apple Silicon Audio";
    for (int i = 0; id[i]; i++) W16(out + (uint64_t)i * 2ULL, (uint8_t)id[i]);
    for (int i = 0; nm[i]; i++) W16(out + 0x200ULL + (uint64_t)i * 2ULL, (uint8_t)nm[i]);
    W32(out + 0x400, 0x0FU);   /* GlobalDefaultDevice */
    W16(out + 0x404, 1);       /* WAVE_FORMAT_PCM */
    W16(out + 0x406, 2);       /* nChannels = 2 */
    W32(out + 0x408, 44100);   /* nSamplesPerSec */
    W32(out + 0x40C, 176400);  /* nAvgBytesPerSec */
    W16(out + 0x410, 4);       /* nBlockAlign */
    W16(out + 0x412, 16);      /* wBitsPerSample */
    c->rax = 0;
}
static void xa27m_GetVoiceDetails(CPU64 *c, void *ud) {
    (void)ud;
    XA2MasterVoice *mv = (XA2MasterVoice *)(uintptr_t)c->rcx;
    if (c->rdx && mv) {
        W32(c->rdx + 0, 0);
        W32(c->rdx + 4, mv->channels);
        W32(c->rdx + 8, mv->sample_rate);
    }
}
static void xa2_CreateSourceVoice(CPU64 *c, void *ud) {
    (void)ud;
    uint64_t pp = c->rdx;
    uint64_t wfx = c->r8;
    uint64_t cb_va = win64_arg_i(c, 5);
    XA2SourceVoice *sv = (XA2SourceVoice *)calloc(1, sizeof(XA2SourceVoice));
    sv->lpVtbl = g_vt_xa2_source;
    sv->volume = 1.0f;
    sv->freq_ratio = 1.0f;
    sv->cb_va = cb_va;
    uint16_t tag = wfx ? R16(wfx + 0) : 1;
    uint16_t ch  = wfx ? R16(wfx + 2) : 2;
    uint32_t hz  = wfx ? R32(wfx + 4) : 44100;
    uint16_t bits = wfx ? R16(wfx + 14) : 16;
    int is_flt = (tag == 3) || (tag == 0xFFFE && bits == 32 && wfx && R32(wfx + 24) == 3);
    sv->channels = (ch >= 1 && ch <= 6) ? ch : 2;
    sv->sample_rate = (hz >= 8000 && hz <= 96000) ? hz : 44100;
    sv->bits = (bits == 8 || bits == 16 || bits == 32) ? bits : 16;
    sv->is_float = is_flt;
    if (!getenv("ELF64_HEADLESS")) {
        if (!SDL_WasInit(SDL_INIT_AUDIO)) SDL_InitSubSystem(SDL_INIT_AUDIO);
        SDL_AudioSpec want;
        SDL_zero(want);
        want.freq = (int)sv->sample_rate;
        want.channels = (Uint8)sv->channels;
        want.format = is_flt ? AUDIO_F32LSB : ((sv->bits == 8) ? AUDIO_U8 : AUDIO_S16LSB);
        want.samples = 512;
        sv->dev = SDL_OpenAudioDevice(NULL, 0, &want, NULL, 0);
        if (getenv("ELF64_IO_LOG"))
            fprintf(stderr, "[audio] XAudio2 CreateSourceVoice %uHz %uch %ubit flt=%d dev=%u cb=0x%llx\n",
                    sv->sample_rate, sv->channels, sv->bits, is_flt, (unsigned)sv->dev, (unsigned long long)cb_va);
    }
    pthread_mutex_lock(&g_xa2_mu);
    for (int i = 0; i < XA2_MAX_VOICES; i++) {
        if (!g_xa2_voices[i]) { g_xa2_voices[i] = sv; break; }
    }
    pthread_mutex_unlock(&g_xa2_mu);
    if (pp) W64(pp, (uint64_t)(uintptr_t)sv);
    c->rax = 0;
}
static void xa2_GetPerfData(CPU64 *c, void *ud) {
    (void)ud;
    if (c->rdx) memset((void *)(uintptr_t)c->rdx, 0, 64);
}
static void xa2m_GetVoiceDetails(CPU64 *c, void *ud) {
    (void)ud;
    XA2MasterVoice *mv = (XA2MasterVoice *)(uintptr_t)c->rcx;
    if (c->rdx && mv) {
        W32(c->rdx + 0, 0); W32(c->rdx + 4, 0);
        W32(c->rdx + 8, mv->channels); W32(c->rdx + 12, mv->sample_rate);
    }
}
static void xa2m_GetChannelMask(CPU64 *c, void *ud) {
    (void)ud;
    if (c->rdx) W32(c->rdx, 3 /* SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT */);
    c->rax = 0;
}
static void xa2s_GetVoiceDetails(CPU64 *c, void *ud) {
    (void)ud;
    XA2SourceVoice *sv = (XA2SourceVoice *)(uintptr_t)c->rcx;
    if (c->rdx && sv) {
        W32(c->rdx + 0, 0); W32(c->rdx + 4, 0);
        W32(c->rdx + 8, sv->channels); W32(c->rdx + 12, sv->sample_rate);
    }
}
static void xa2s_SetVolume(CPU64 *c, void *ud) {
    (void)ud;
    XA2SourceVoice *sv = (XA2SourceVoice *)(uintptr_t)c->rcx;
    if (sv) { float v; memcpy(&v, &c->xmm[1], 4); sv->volume = v; }
    c->rax = 0;
}
static void xa2s_GetVolume(CPU64 *c, void *ud) {
    (void)ud;
    XA2SourceVoice *sv = (XA2SourceVoice *)(uintptr_t)c->rcx;
    if (c->rdx && sv) { uint32_t u; memcpy(&u, &sv->volume, 4); W32(c->rdx, u); }
}
static void xa2m_SetVolume(CPU64 *c, void *ud) {
    (void)ud;
    float v; memcpy(&v, &c->xmm[1], 4);
    if (v >= 0.0f && v <= 4.0f) g_xa2_master_vol = v;
    c->rax = 0;
}
static void xa2m_GetVolume(CPU64 *c, void *ud) {
    (void)ud;
    if (c->rdx) { uint32_t u; memcpy(&u, &g_xa2_master_vol, 4); W32(c->rdx, u); }
}
static void xa2s_SetFreqRatio(CPU64 *c, void *ud) {
    (void)ud;
    XA2SourceVoice *sv = (XA2SourceVoice *)(uintptr_t)c->rcx;
    if (sv) { float r; memcpy(&r, &c->xmm[1], 4); if (r > 0.0f) sv->freq_ratio = r; }
    c->rax = 0;
}
static void xa2s_DestroyVoice(CPU64 *c, void *ud) {
    (void)ud;
    XA2SourceVoice *sv = (XA2SourceVoice *)(uintptr_t)c->rcx;
    if (!sv) return;
    pthread_mutex_lock(&g_xa2_mu);
    for (int i = 0; i < XA2_MAX_VOICES; i++) {
        if (g_xa2_voices[i] == sv) g_xa2_voices[i] = NULL;
    }
    SDL_AudioDeviceID dev = sv->dev;
    sv->dev = 0;
    pthread_mutex_unlock(&g_xa2_mu);
    while (__atomic_load_n(&sv->draining, __ATOMIC_ACQUIRE)) sched_yield();
    if (dev) SDL_CloseAudioDevice(dev);
    free(sv);
}
static void xa2s_Start(CPU64 *c, void *ud) {
    (void)ud;
    XA2SourceVoice *sv = (XA2SourceVoice *)(uintptr_t)c->rcx;
    if (sv && sv->dev) SDL_PauseAudioDevice(sv->dev, 0);
    c->rax = 0;
}
static void xa2s_Stop(CPU64 *c, void *ud) {
    (void)ud;
    XA2SourceVoice *sv = (XA2SourceVoice *)(uintptr_t)c->rcx;
    if (sv && sv->dev) SDL_PauseAudioDevice(sv->dev, 1);
    c->rax = 0;
}
static void xa2s_SubmitSourceBuffer(CPU64 *c, void *ud) {
    (void)ud;
    XA2SourceVoice *sv = (XA2SourceVoice *)(uintptr_t)c->rcx;
    uint64_t buf_va = c->rdx;
    if (sv && buf_va) {
        uint32_t bytes  = R32(buf_va + 4);
        uint64_t data   = R64(buf_va + 8);
        /* xaudio2.h uses #pragma pack(push, 1), so pContext sits at +36 (0x24). */
        uint64_t ctx_va = R64(buf_va + 36);
        pthread_mutex_lock(&g_xa2_mu);
        if (sv->dev && data && bytes > 0) {
            if (!sv->is_float && sv->bits == 16 && sv->volume >= 0.0f && sv->volume < 0.999f) {
                int16_t tmp[2048];
                uint32_t n = bytes / 2;
                const int16_t *src = (const int16_t *)(uintptr_t)data;
                uint32_t pos = 0;
                while (pos < n) {
                    uint32_t chunk = (n - pos > 2048) ? 2048 : (n - pos);
                    for (uint32_t i = 0; i < chunk; i++) tmp[i] = (int16_t)(src[pos + i] * sv->volume);
                    SDL_QueueAudio(sv->dev, tmp, chunk * 2);
                    pos += chunk;
                }
            } else {
                SDL_QueueAudio(sv->dev, (const void *)(uintptr_t)data, bytes);
            }
            sv->total_submitted += bytes;
        }
        uint32_t bpf = (sv->channels ? sv->channels : 2) * ((sv->bits ? sv->bits : 16) / 8);
        if (bpf) sv->samples_played += bytes / bpf;
        if (sv->pend_count < 32) {
            sv->pend[sv->pend_tail] = (XA2PendingBuf){ sv->total_submitted, ctx_va };
            sv->pend_tail = (sv->pend_tail + 1) & 31;
            sv->pend_count++;
        }
        pthread_mutex_unlock(&g_xa2_mu);
    }
    c->rax = 0;
}
static void xa2s_FlushSourceBuffers(CPU64 *c, void *ud) {
    (void)ud;
    XA2SourceVoice *sv = (XA2SourceVoice *)(uintptr_t)c->rcx;
    if (sv) {
        if (sv->dev) SDL_ClearQueuedAudio(sv->dev);
        xa2_drain_voice(c, sv, 1);
    }
    c->rax = 0;
}
static void xa2s_GetState(CPU64 *c, void *ud) {
    (void)ud;
    XA2SourceVoice *sv = (XA2SourceVoice *)(uintptr_t)c->rcx;
    if (sv) xa2_drain_voice(c, sv, 0);
    if (c->rdx && sv) {
        /* xaudio2.h uses #pragma pack(push, 1), so SamplesPlayed sits at +12. */
        W64(c->rdx + 0, 0);
        W32(c->rdx + 8, (uint32_t)sv->pend_count);
        W64(c->rdx + 12, sv->samples_played);
    }
}
static void xa2s_GetFreqRatio(CPU64 *c, void *ud) {
    (void)ud;
    XA2SourceVoice *sv = (XA2SourceVoice *)(uintptr_t)c->rcx;
    float r = (sv && sv->freq_ratio > 0.0f) ? sv->freq_ratio : 1.0f;
    if (c->rdx) { uint32_t u; memcpy(&u, &r, 4); W32(c->rdx, u); }
}

static void init_audio_vtables(void) {
    if (g_audio_vt_ready) return;
    g_audio_vt_ready = 1;
    uint64_t t_qi   = rt_alloc_dynamic_thunk("Audio::QI", ac_qi, NULL);
    uint64_t t_add  = rt_alloc_dynamic_thunk("Audio::AddRef", ac_add, NULL);
    uint64_t t_rel  = rt_alloc_dynamic_thunk("Audio::Release", ac_rel, NULL);
    uint64_t t_ok   = rt_alloc_dynamic_thunk("Audio::OK", ac_ok, NULL);
    uint64_t t_void = rt_alloc_dynamic_thunk("Audio::Void", ac_void, NULL);
    for (int i = 0; i < 8; i++)  { g_vt_mm_enum[i] = t_ok; g_vt_mm_coll[i] = t_ok; g_vt_mm_dev[i] = t_ok; g_vt_prop_store[i] = t_ok; g_vt_wasapi_render[i] = t_ok; g_vt_wasapi_clock[i] = t_ok; }
    for (int i = 0; i < 16; i++) { g_vt_xa2[i] = t_ok; g_vt_xa2_27[i] = t_ok; g_vt_wasapi_client[i] = t_ok; }
    for (int i = 0; i < 24; i++) { g_vt_xa2_master[i] = t_ok; g_vt_xa2_27_master[i] = t_ok; }
    for (int i = 0; i < 32; i++) g_vt_xa2_source[i] = t_ok;
    #define IUNK(vt) do { (vt)[0]=t_qi; (vt)[1]=t_add; (vt)[2]=t_rel; } while(0)
    IUNK(g_vt_mm_enum); IUNK(g_vt_mm_coll); IUNK(g_vt_mm_dev); IUNK(g_vt_prop_store);
    IUNK(g_vt_wasapi_client); IUNK(g_vt_wasapi_render); IUNK(g_vt_wasapi_clock);
    IUNK(g_vt_xa2); IUNK(g_vt_xa2_27);
    #undef IUNK
    g_vt_wasapi_client[3]  = rt_alloc_dynamic_thunk("IAudioClient::Initialize", wasapi_Initialize, NULL);
    g_vt_wasapi_client[4]  = rt_alloc_dynamic_thunk("IAudioClient::GetBufferSize", wasapi_GetBufferSize, NULL);
    g_vt_wasapi_client[5]  = rt_alloc_dynamic_thunk("IAudioClient::GetStreamLatency", wasapi_GetStreamLatency, NULL);
    g_vt_wasapi_client[6]  = rt_alloc_dynamic_thunk("IAudioClient::GetCurrentPadding", wasapi_GetCurrentPadding, NULL);
    g_vt_wasapi_client[7]  = rt_alloc_dynamic_thunk("IAudioClient::IsFormatSupported", wasapi_IsFormatSupported, NULL);
    g_vt_wasapi_client[8]  = rt_alloc_dynamic_thunk("IAudioClient::GetMixFormat", wasapi_GetMixFormat, NULL);
    g_vt_wasapi_client[9]  = rt_alloc_dynamic_thunk("IAudioClient::GetDevicePeriod", wasapi_GetDevicePeriod, NULL);
    g_vt_wasapi_client[10] = rt_alloc_dynamic_thunk("IAudioClient::Start", wasapi_Start, NULL);
    g_vt_wasapi_client[11] = rt_alloc_dynamic_thunk("IAudioClient::Stop", wasapi_Stop, NULL);
    g_vt_wasapi_client[12] = rt_alloc_dynamic_thunk("IAudioClient::Reset", wasapi_Reset, NULL);
    g_vt_wasapi_client[13] = rt_alloc_dynamic_thunk("IAudioClient::SetEventHandle", wasapi_SetEventHandle, NULL);
    g_vt_wasapi_client[14] = rt_alloc_dynamic_thunk("IAudioClient::GetService", wasapi_GetService, NULL);
    g_vt_wasapi_render[3]  = rt_alloc_dynamic_thunk("IAudioRenderClient::GetBuffer", wasapi_GetBuffer, NULL);
    g_vt_wasapi_render[4]  = rt_alloc_dynamic_thunk("IAudioRenderClient::ReleaseBuffer", wasapi_ReleaseBuffer, NULL);
    g_vt_wasapi_clock[3]   = rt_alloc_dynamic_thunk("IAudioClock::GetFrequency", wasapi_clock_GetFrequency, NULL);
    g_vt_wasapi_clock[4]   = rt_alloc_dynamic_thunk("IAudioClock::GetPosition", wasapi_clock_GetPosition, NULL);
    g_vt_mm_enum[3] = rt_alloc_dynamic_thunk("IMMDeviceEnumerator::EnumAudioEndpoints", mme_EnumAudioEndpoints, NULL);
    g_vt_mm_enum[4] = rt_alloc_dynamic_thunk("IMMDeviceEnumerator::GetDefaultAudioEndpoint", mme_GetDefaultAudioEndpoint, NULL);
    g_vt_mm_enum[5] = rt_alloc_dynamic_thunk("IMMDeviceEnumerator::GetDevice", mme_GetDevice, NULL);
    g_vt_mm_coll[3] = rt_alloc_dynamic_thunk("IMMDeviceCollection::GetCount", mmc_GetCount, NULL);
    g_vt_mm_coll[4] = rt_alloc_dynamic_thunk("IMMDeviceCollection::Item", mmc_Item, NULL);
    g_vt_mm_dev[3]  = rt_alloc_dynamic_thunk("IMMDevice::Activate", mmd_Activate, NULL);
    g_vt_mm_dev[4]  = rt_alloc_dynamic_thunk("IMMDevice::OpenPropertyStore", mmd_OpenPropertyStore, NULL);
    g_vt_mm_dev[5]  = rt_alloc_dynamic_thunk("IMMDevice::GetId", mmd_GetId, NULL);
    g_vt_mm_dev[6]  = rt_alloc_dynamic_thunk("IMMDevice::GetState", mmd_GetState, NULL);
    g_vt_prop_store[3] = rt_alloc_dynamic_thunk("IPropertyStore::GetCount", ps_GetCount, NULL);
    g_vt_prop_store[5] = rt_alloc_dynamic_thunk("IPropertyStore::GetValue", ps_GetValue, NULL);
    g_mm_enum_obj.lpVtbl = g_vt_mm_enum; g_mm_coll_obj.lpVtbl = g_vt_mm_coll;
    g_mm_dev_obj.lpVtbl  = g_vt_mm_dev;  g_prop_store_obj.lpVtbl = g_vt_prop_store;

    g_vt_xa2[4]  = t_void;
    g_vt_xa2[5]  = rt_alloc_dynamic_thunk("IXAudio2::CreateSourceVoice", xa2_CreateSourceVoice, NULL);
    g_vt_xa2[6]  = rt_alloc_dynamic_thunk("IXAudio2::CreateSubmixVoice", xa2_CreateSubmixVoice, NULL);
    g_vt_xa2[7]  = rt_alloc_dynamic_thunk("IXAudio2::CreateMasteringVoice", xa2_CreateMasteringVoice, NULL);
    g_vt_xa2[9]  = t_void;
    g_vt_xa2[11] = rt_alloc_dynamic_thunk("IXAudio2::GetPerformanceData", xa2_GetPerfData, NULL);
    g_vt_xa2[12] = t_void;

    g_vt_xa2_27[3]  = rt_alloc_dynamic_thunk("IXAudio2_27::GetDeviceCount", xa27_GetDeviceCount, NULL);
    g_vt_xa2_27[4]  = rt_alloc_dynamic_thunk("IXAudio2_27::GetDeviceDetails", xa27_GetDeviceDetails, NULL);
    g_vt_xa2_27[7]  = t_void;
    g_vt_xa2_27[8]  = g_vt_xa2[5];
    g_vt_xa2_27[9]  = g_vt_xa2[6];
    g_vt_xa2_27[10] = rt_alloc_dynamic_thunk("IXAudio2_27::CreateMasteringVoice", xa2_CreateMasteringVoice, (void *)1);
    g_vt_xa2_27[12] = t_void;
    g_vt_xa2_27[14] = g_vt_xa2[11];
    g_vt_xa2_27[15] = t_void;

    g_vt_xa2_master[0]  = rt_alloc_dynamic_thunk("IXAudio2MasteringVoice::GetVoiceDetails", xa2m_GetVoiceDetails, NULL);
    g_vt_xa2_master[12] = rt_alloc_dynamic_thunk("IXAudio2MasteringVoice::SetVolume", xa2m_SetVolume, NULL);
    g_vt_xa2_master[13] = rt_alloc_dynamic_thunk("IXAudio2MasteringVoice::GetVolume", xa2m_GetVolume, NULL);
    g_vt_xa2_master[18] = t_void;
    g_vt_xa2_master[19] = rt_alloc_dynamic_thunk("IXAudio2MasteringVoice::GetChannelMask", xa2m_GetChannelMask, NULL);

    g_vt_xa2_27_master[0]  = rt_alloc_dynamic_thunk("IXAudio2MasteringVoice27::GetVoiceDetails", xa27m_GetVoiceDetails, NULL);
    g_vt_xa2_27_master[12] = g_vt_xa2_master[12];
    g_vt_xa2_27_master[13] = g_vt_xa2_master[13];
    g_vt_xa2_27_master[18] = t_void;

    g_vt_xa2_source[0]  = rt_alloc_dynamic_thunk("IXAudio2SourceVoice::GetVoiceDetails", xa2s_GetVoiceDetails, NULL);
    g_vt_xa2_source[12] = rt_alloc_dynamic_thunk("IXAudio2SourceVoice::SetVolume", xa2s_SetVolume, NULL);
    g_vt_xa2_source[13] = rt_alloc_dynamic_thunk("IXAudio2SourceVoice::GetVolume", xa2s_GetVolume, NULL);
    g_vt_xa2_source[18] = rt_alloc_dynamic_thunk("IXAudio2SourceVoice::DestroyVoice", xa2s_DestroyVoice, NULL);
    g_vt_xa2_source[19] = rt_alloc_dynamic_thunk("IXAudio2SourceVoice::Start", xa2s_Start, NULL);
    g_vt_xa2_source[20] = rt_alloc_dynamic_thunk("IXAudio2SourceVoice::Stop", xa2s_Stop, NULL);
    g_vt_xa2_source[21] = rt_alloc_dynamic_thunk("IXAudio2SourceVoice::SubmitSourceBuffer", xa2s_SubmitSourceBuffer, NULL);
    g_vt_xa2_source[22] = rt_alloc_dynamic_thunk("IXAudio2SourceVoice::FlushSourceBuffers", xa2s_FlushSourceBuffers, NULL);
    g_vt_xa2_source[25] = rt_alloc_dynamic_thunk("IXAudio2SourceVoice::GetState", xa2s_GetState, NULL);
    g_vt_xa2_source[26] = rt_alloc_dynamic_thunk("IXAudio2SourceVoice::SetFrequencyRatio", xa2s_SetFreqRatio, NULL);
    g_vt_xa2_source[27] = rt_alloc_dynamic_thunk("IXAudio2SourceVoice::GetFrequencyRatio", xa2s_GetFreqRatio, NULL);
}

static void w_XAudio2Create(CPU64 *c, void *ud) {
    (void)ud;
    init_audio_vtables();
    AudioComObj *xa = (AudioComObj *)calloc(1, sizeof(AudioComObj));
    xa->lpVtbl = g_vt_xa2;
    if (c->rcx) W64(c->rcx, (uint64_t)(uintptr_t)xa);
    if (getenv("ELF64_IO_LOG")) fprintf(stderr, "[audio] XAudio2Create -> %p\n", (void *)xa);
    c->rax = 0;
}

static void w_PropVariantClear(CPU64 *c, void *ud) {
    (void)ud;
    if (c->rcx) {
        uint16_t vt = R16(c->rcx);
        if (vt == 31 /* VT_LPWSTR */) {
            uint64_t p = R64(c->rcx + 8);
            if (p) free((void *)(uintptr_t)p);
        } else if (vt == 65 /* VT_BLOB */) {
            uint64_t p = R64(c->rcx + 16);
            if (p) free((void *)(uintptr_t)p);
        }
        memset((void *)(uintptr_t)c->rcx, 0, 24);
    }
    c->rax = 0;
}

static void w_CoCreateInstance(CPU64 *c, void *ud) {
    (void)ud;
    uint64_t clsid_va = c->rcx;
    uint64_t ppv = win64_arg_i(c, 4);
    /* CLSID_MMDeviceEnumerator = {BCDE0395-E52F-467C-8E3D-C4579291692E} */
    static const uint8_t k_mmdev[16] = {
        0x95,0x03,0xDE,0xBC, 0x2F,0xE5, 0x7C,0x46, 0x8E,0x3D,0xC4,0x57,0x92,0x91,0x69,0x2E
    };
    /* CLSID_XAudio2 (2.7) = {5A508685-A254-4FBA-9B82-9A24B00306AF} */
    static const uint8_t k_xa2_27[16] = {
        0x85,0x86,0x50,0x5A, 0x54,0xA2, 0xBA,0x4F, 0x9B,0x82,0x9A,0x24,0xB0,0x03,0x06,0xAF
    };
    if (clsid_va && memcmp((const void *)(uintptr_t)clsid_va, k_mmdev, 16) == 0) {
        init_audio_vtables();
        if (ppv) W64(ppv, (uint64_t)(uintptr_t)&g_mm_enum_obj);
        c->rax = 0; /* S_OK */
        return;
    }
    if (clsid_va && memcmp((const void *)(uintptr_t)clsid_va, k_xa2_27, 16) == 0) {
        init_audio_vtables();
        AudioComObj *xa = (AudioComObj *)calloc(1, sizeof(AudioComObj));
        xa->lpVtbl = g_vt_xa2_27;
        if (ppv) W64(ppv, (uint64_t)(uintptr_t)xa);
        if (getenv("ELF64_IO_LOG")) fprintf(stderr, "[audio] CoCreateInstance(CLSID_XAudio2_27) -> %p\n", (void *)xa);
        c->rax = 0; /* S_OK */
        return;
    }
    if (ppv) W64(ppv, 0);
    c->rax = 0x80004002ULL; /* E_NOINTERFACE */
}

void rt_register_win32_audio(void) {
    #define REG(name, fn) rt_register_shim(name, fn, NULL)
    REG("waveOutOpen", w_waveOutOpen); REG("waveOutPrepareHeader", w_waveOutPrepareHeader);
    REG("waveOutWrite", w_waveOutWrite); REG("waveOutUnprepareHeader", w_aud_ret0);
    REG("waveOutReset", w_aud_ret0); REG("waveOutClose", w_aud_ret0);
    REG("waveOutGetPosition", w_waveOutGetPosition); REG("waveOutGetDevCapsA", w_aud_ret_err2); REG("waveOutGetDevCapsW", w_aud_ret_err2);
    REG("waveOutGetErrorTextW", w_aud_ret0);
    REG("waveInGetNumDevs", w_aud_ret0); REG("waveInGetDevCapsA", w_aud_ret_err2); REG("waveInGetDevCapsW", w_aud_ret_err2);
    REG("waveInOpen", w_aud_ret_err2); REG("waveInClose", w_aud_ret0); REG("waveInReset", w_aud_ret0);
    REG("waveInStart", w_aud_ret0); REG("waveInStop", w_aud_ret0);
    REG("waveInPrepareHeader", w_aud_ret0); REG("waveInUnprepareHeader", w_aud_ret0); REG("waveInAddBuffer", w_aud_ret0);
    REG("midiOutGetNumDevs", w_aud_ret0); REG("midiOutGetDevCapsA", w_aud_ret_err2); REG("midiOutGetDevCapsW", w_aud_ret_err2);
    REG("midiOutGetErrorTextW", w_aud_ret0); REG("midiInGetErrorTextW", w_aud_ret0);
    REG("midiOutSetVolume", w_aud_ret0); REG("midiStreamOpen", w_aud_ret_err2); REG("midiStreamClose", w_aud_ret0);
    REG("midiStreamOut", w_aud_ret0); REG("midiStreamPause", w_aud_ret0); REG("midiStreamProperty", w_aud_ret0);
    REG("midiStreamRestart", w_aud_ret0); REG("midiStreamStop", w_aud_ret0);
    REG("PlaySoundA", w_aud_ret1);
    REG("joyGetNumDevs", w_aud_ret0); REG("joyGetDevCapsA", w_aud_ret_err2); REG("joyGetPosEx", w_aud_ret_err2);
    REG("mixerGetNumDevs", w_aud_ret0); REG("mixerOpen", w_aud_ret_err2); REG("mixerClose", w_aud_ret0);
    REG("mixerGetDevCapsA", w_aud_ret_err2); REG("mixerGetLineInfoA", w_aud_ret_err2);
    REG("mixerGetLineControlsA", w_aud_ret_err2); REG("mixerGetControlDetailsA", w_aud_ret_err2);
    REG("mixerSetControlDetails", w_aud_ret_err2);
    REG("dsound.dll!#1", w_aud_ret_inv); REG("dsound.dll!#2", w_aud_ret0);
    REG("dsound.dll!#3", w_aud_ret0); REG("dsound.dll!#6", w_aud_ret_inv);
    REG("dsound.dll!#8", w_aud_ret0); REG("dsound.dll!#9", w_aud_ret0);
    REG("dsound.dll!#11", w_aud_ret_inv); REG("dsound.dll!#12", w_aud_ret_inv);
    REG("DirectSoundEnumerateA", w_aud_ret0); REG("DirectSoundCreate", w_aud_ret_inv);
    REG("DirectSoundCaptureCreate", w_aud_ret_inv);
    REG("xaudio2_9redist.dll!#1", w_XAudio2Create); REG("XAudio2Create", w_XAudio2Create);
    REG("xaudio2_9.dll!#1", w_XAudio2Create); REG("xaudio2_8.dll!#1", w_XAudio2Create);
    REG("XAudio2CreateWithVersionInfo", w_XAudio2Create);
    REG("CreateAudioVolumeMeter", w_aud_ret0); REG("CreateAudioReverb", w_aud_ret0);
    REG("CoCreateInstance", w_CoCreateInstance);
    REG("PropVariantClear", w_PropVariantClear);
    REG("iplContextCreate", w_aud_ret_err2); REG("iplHRTFCreate", w_aud_ret_err2);
    REG("iplBinauralEffectCreate", w_aud_ret_err2); REG("iplBinauralEffectApply", w_aud_ret0);
    REG("iplBinauralEffectRelease", w_aud_ret0); REG("iplDirectEffectCreate", w_aud_ret_err2);
    REG("iplDirectEffectApply", w_aud_ret0); REG("iplAudioBufferInterleave", w_aud_ret0);
    #undef REG
}
