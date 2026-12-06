/* Real 32-bit Windows PE32 (i686) E2E fixture:
 * tests stdcall Win32 APIs, cdecl CRT, TEB fs:[0x18], TLS,
 * Win32 windows/WndProc/menus/dialogs/GDI, DirectDraw 7, and Direct3D 9 -> Apple Metal. */
#include <stdint.h>

int _fltused = 0;

typedef struct { int32_t left, top, right, bottom; } RECT32;
typedef struct {
    uint32_t style, lpfnWndProc;
    int32_t  cbClsExtra, cbWndExtra;
    uint32_t hInstance, hIcon, hCursor, hbrBackground, lpszMenuName, lpszClassName;
} WNDCLASSA32;
typedef struct {
    uint32_t dwSize, dwFlags, dwHeight, dwWidth;
    int32_t  lPitch;
    uint32_t dwBackBufferCount, dwMipMapCount, dwAlphaBitDepth, dwReserved, lpSurface;
    uint32_t ddckCKDestOverlay[2], ddckCKDestBlt[2], ddckCKSrcOverlay[2], ddckCKSrcBlt[2];
    uint32_t ddpfPixelFormat[8];
    uint32_t ddsCaps[4];
    uint32_t dwTextureStage;
} DDSURFACEDESC2_32;
typedef struct {
    uint32_t BackBufferWidth, BackBufferHeight, BackBufferFormat, BackBufferCount;
    uint32_t MultiSampleType, MultiSampleQuality, SwapEffect, hDeviceWindow;
    int32_t  Windowed, EnableAutoDepthStencil;
    uint32_t AutoDepthStencilFormat, Flags, FullScreen_RefreshRateInHz, PresentationInterval;
} D3DPRESENT_PARAMS32;
typedef struct { int32_t Pitch; uint32_t pBits; } D3DLOCKED_RECT32;
typedef struct { float x, y, z, rhw; uint32_t color; } D3D9Vert;

/* Kernel32 */
__declspec(dllimport) void     __stdcall ExitProcess(uint32_t code);
__declspec(dllimport) void    *__stdcall GetProcessHeap(void);
__declspec(dllimport) void    *__stdcall HeapAlloc(void *h, uint32_t flags, uint32_t bytes);
__declspec(dllimport) int      __stdcall HeapFree(void *h, uint32_t flags, void *ptr);
__declspec(dllimport) uint32_t __stdcall TlsAlloc(void);
__declspec(dllimport) int      __stdcall TlsSetValue(uint32_t idx, void *val);
__declspec(dllimport) void    *__stdcall TlsGetValue(uint32_t idx);
__declspec(dllimport) uint32_t __stdcall GetTickCount(void);
__declspec(dllimport) void     __stdcall RaiseException(uint32_t code, uint32_t flags, uint32_t nargs, const uint32_t *args);
/* User32 */
__declspec(dllimport) uint32_t __stdcall RegisterClassA(const WNDCLASSA32 *wc);
__declspec(dllimport) uint32_t __stdcall CreateWindowExA(uint32_t ex, const char *cls, const char *title,
                                                         uint32_t style, int x, int y, int w, int h,
                                                         uint32_t parent, uint32_t menu, uint32_t inst, void *param);
__declspec(dllimport) int      __stdcall ShowWindow(uint32_t hwnd, int cmd);
__declspec(dllimport) int      __stdcall DestroyWindow(uint32_t hwnd);
__declspec(dllimport) uint32_t __stdcall DefWindowProcA(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp);
__declspec(dllimport) uint32_t __stdcall SendMessageA(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp);
__declspec(dllimport) uint32_t __stdcall CreateMenu(void);
__declspec(dllimport) uint32_t __stdcall CreatePopupMenu(void);
__declspec(dllimport) int      __stdcall AppendMenuA(uint32_t hm, uint32_t fl, uint32_t id, const char *txt);
__declspec(dllimport) int      __stdcall SetMenu(uint32_t hwnd, uint32_t hm);
__declspec(dllimport) uint32_t __stdcall GetSubMenu(uint32_t hm, int pos);
__declspec(dllimport) int      __stdcall GetMenuItemCount(uint32_t hm);
__declspec(dllimport) int32_t  __stdcall DialogBoxParamA(uint32_t inst, const char *tmpl, uint32_t parent,
                                                         void *dlgproc, uint32_t initParam);
__declspec(dllimport) int      __stdcall EndDialog(uint32_t hdlg, int32_t res);
__declspec(dllimport) int      __stdcall SetDlgItemInt(uint32_t hdlg, uint32_t id, uint32_t val, int is_signed);
__declspec(dllimport) uint32_t __stdcall GetDlgItemInt(uint32_t hdlg, uint32_t id, int *ok, int is_signed);
__declspec(dllimport) int      __stdcall CheckDlgButton(uint32_t hdlg, uint32_t id, uint32_t chk);
__declspec(dllimport) uint32_t __stdcall IsDlgButtonChecked(uint32_t hdlg, uint32_t id);
/* GDI32 */
__declspec(dllimport) uint32_t __stdcall GetDC(uint32_t hwnd);
__declspec(dllimport) int      __stdcall ReleaseDC(uint32_t hwnd, uint32_t hdc);
__declspec(dllimport) uint32_t __stdcall CreateSolidBrush(uint32_t colorref);
__declspec(dllimport) int      __stdcall FillRect(uint32_t hdc, const RECT32 *rc, uint32_t hbr);
__declspec(dllimport) uint32_t __stdcall GetPixel(uint32_t hdc, int x, int y);
__declspec(dllimport) int      __stdcall DeleteObject(uint32_t hobj);
__declspec(dllimport) uint32_t __stdcall SetTextColor(uint32_t hdc, uint32_t cr);
__declspec(dllimport) int      __stdcall TextOutA(uint32_t hdc, int x, int y, const char *s, int len);
/* DirectDraw & Direct3D 9 */
__declspec(dllimport) int32_t  __stdcall DirectDrawCreateEx(void *guid, void **out, void *iid, void *unk);
__declspec(dllimport) void    *__stdcall Direct3DCreate9(uint32_t sdk_ver);
/* CRT */
__declspec(dllimport) int      __cdecl   printf(const char *fmt, ...);

static volatile int g_wm_create_seen = 0;
static volatile int g_wm_cmd_seen = 0;
static volatile uint32_t g_seh32_code = 0;

static uint32_t __cdecl test_seh32_handler(uint32_t *er, void *frame, void *ctx, void *disp) {
    (void)frame; (void)ctx; (void)disp;
    if (er) g_seh32_code = er[0];
    return 0U; /* ExceptionContinueExecution */
}

static uint32_t __stdcall test_wndproc(uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp) {
    if (msg == 0x0001U) { g_wm_create_seen = 1; return 0; }
    if (msg == 0x0111U && (wp & 0xFFFFU) == 1001U) { g_wm_cmd_seen = 1; return 42; }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static uint32_t __stdcall test_dlgproc(uint32_t hdlg, uint32_t msg, uint32_t wp, uint32_t lp) {
    (void)wp;
    if (msg == 0x0110U /* WM_INITDIALOG */) {
        int ok = 0;
        SetDlgItemInt(hdlg, 201U, lp + 10U, 0);
        CheckDlgButton(hdlg, 202U, 1U);
        uint32_t v = GetDlgItemInt(hdlg, 201U, &ok, 0);
        uint32_t chk = IsDlgButtonChecked(hdlg, 202U);
        EndDialog(hdlg, (ok && chk == 1U) ? (int32_t)v : -1);
        return 1;
    }
    return 0;
}

static __attribute__((noinline)) int fib32(int n) {
    int a = 0, b = 1;
    for (int i = 0; i < n; i++) { int t = a + b; a = b; b = t; }
    return a;
}

typedef int32_t (__stdcall *DD7_SetCoopFn)(void *, uint32_t, uint32_t);
typedef int32_t (__stdcall *DD7_SetModeFn)(void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
typedef int32_t (__stdcall *DD7_CreateSurfFn)(void *, DDSURFACEDESC2_32 *, void **, void *);
typedef int32_t (__stdcall *DDS_GetAttFn)(void *, uint32_t *, void **);
typedef int32_t (__stdcall *DDS_LockFn)(void *, void *, DDSURFACEDESC2_32 *, uint32_t, void *);
typedef int32_t (__stdcall *DDS_UnlockFn)(void *, void *);
typedef int32_t (__stdcall *DDS_FlipFn)(void *, void *, uint32_t);

typedef int32_t (__stdcall *D9_GetIdentFn)(void *, uint32_t, uint32_t, void *);
typedef int32_t (__stdcall *D9_CreateDevFn)(void *, uint32_t, uint32_t, uint32_t, uint32_t, D3DPRESENT_PARAMS32 *, void **);
typedef int32_t (__stdcall *D9D_ClearFn)(void *, uint32_t, void *, uint32_t, uint32_t, float, uint32_t);
typedef int32_t (__stdcall *D9D_SimpleFn)(void *);
typedef int32_t (__stdcall *D9D_SetFvfFn)(void *, uint32_t);
typedef int32_t (__stdcall *D9D_DrawUpFn)(void *, uint32_t, uint32_t, const void *, uint32_t);
typedef int32_t (__stdcall *D9D_PresentFn)(void *, void *, void *, uint32_t, void *);
typedef int32_t (__stdcall *D9D_GetBBFn)(void *, uint32_t, uint32_t, uint32_t, void **);
typedef int32_t (__stdcall *D9S_LockFn)(void *, D3DLOCKED_RECT32 *, void *, uint32_t);
typedef int32_t (__stdcall *D9S_UnlockFn)(void *);
typedef int32_t (__stdcall *D9D_CreateShdFn)(void *, const uint32_t *, void **);
typedef int32_t (__stdcall *D9D_SetShdFn)(void *, void *);
typedef int32_t (__stdcall *D9D_SetConstFFn)(void *, uint32_t, const float *, uint32_t);

int __cdecl main(void) {
    /* 1. Core Win32 kernel32/TLS/TEB */
    void *heap = GetProcessHeap();
    uint32_t *arr = (uint32_t *)HeapAlloc(heap, 0, 16 * sizeof(uint32_t));
    if (!arr) ExitProcess(1);
    uint32_t sum = 0;
    for (uint32_t i = 0; i < 16; i++) { arr[i] = i * i + 1U; sum += arr[i]; }
    HeapFree(heap, 0, arr);

    uint32_t tls_i = TlsAlloc();
    TlsSetValue(tls_i, (void *)(uintptr_t)0x1234ABCDU);
    uint32_t tls_v = (uint32_t)(uintptr_t)TlsGetValue(tls_i);
    uint32_t teb_self = 0;
    __asm__ volatile("mov %%fs:0x18, %0" : "=r"(teb_self));
    int f10 = fib32(10);
    uint32_t tick = GetTickCount();

    /* 2. Win32 Window + Menu + Dialog + GDI */
    WNDCLASSA32 wc = {0};
    wc.lpfnWndProc = (uint32_t)(uintptr_t)test_wndproc;
    wc.lpszClassName = (uint32_t)(uintptr_t)"Smoke32Cls";
    uint32_t atom = RegisterClassA(&wc);
    uint32_t hmenu = CreateMenu();
    uint32_t hsub  = CreatePopupMenu();
    AppendMenuA(hsub, 0, 1001U, "Exit");
    AppendMenuA(hmenu, 0x10U /* MF_POPUP */, hsub, "File");
    uint32_t hwnd = CreateWindowExA(0, "Smoke32Cls", "Win32 32-bit Test", 0, 0, 0, 128, 128, 0, hmenu, 0, 0);
    ShowWindow(hwnd, 5);
    uint32_t cmd_ret = SendMessageA(hwnd, 0x0111U, 1001U, 0);
    int menu_ok = (GetSubMenu(hmenu, 0) == hsub && GetMenuItemCount(hsub) == 1);
    int32_t dlg_res = DialogBoxParamA(0, "DLG1", hwnd, (void *)test_dlgproc, 67U);

    uint32_t hdc = GetDC(hwnd);
    uint32_t br  = CreateSolidBrush(0x00448822U); /* R=0x22, G=0x88, B=0x44 */
    RECT32 rc = { 0, 0, 128, 128 };
    FillRect(hdc, &rc, br);
    uint32_t gdi_px = GetPixel(hdc, 10, 10);
    /* Native CoreText glyph rendering test */
    uint32_t blk = CreateSolidBrush(0x00000000U);
    RECT32 trc = { 4, 4, 48, 28 };
    FillRect(hdc, &trc, blk);
    SetTextColor(hdc, 0x00FFFFFFU);
    TextOutA(hdc, 8, 8, "HI", 2);
    int ct_lit = 0;
    for (int ty = 8; ty < 24; ty++) {
        for (int tx = 8; tx < 36; tx++) {
            if ((GetPixel(hdc, tx, ty) & 0x00FFFFFFU) != 0U) ct_lit++;
        }
    }
    DeleteObject(blk);
    DeleteObject(br);
    ReleaseDC(hwnd, hdc);

    /* 3. DirectDraw 7 double-buffered Flip */
    void *dd7 = 0;
    DirectDrawCreateEx(0, &dd7, 0, 0);
    uint32_t *dd_vt = dd7 ? *(uint32_t **)dd7 : 0;
    uint32_t dd_px = 0;
    if (dd_vt) {
        ((DD7_SetCoopFn)(uintptr_t)dd_vt[20])(dd7, hwnd, 8U);
        ((DD7_SetModeFn)(uintptr_t)dd_vt[21])(dd7, 128, 128, 32, 0, 0);
        DDSURFACEDESC2_32 sd = {0};
        sd.dwSize = sizeof(sd);
        sd.dwFlags = 1U | 0x20U; /* DDSD_CAPS | DDSD_BACKBUFFERCOUNT */
        sd.dwBackBufferCount = 1;
        sd.ddsCaps[0] = 0x200U | 0x8U | 0x10U; /* PRIMARY | COMPLEX | FLIP */
        void *primary = 0, *back = 0;
        ((DD7_CreateSurfFn)(uintptr_t)dd_vt[6])(dd7, &sd, &primary, 0);
        if (primary) {
            uint32_t *svt = *(uint32_t **)primary;
            uint32_t bcaps[4] = { 4U, 0, 0, 0 };
            ((DDS_GetAttFn)(uintptr_t)svt[12])(primary, bcaps, &back);
            if (back) {
                DDSURFACEDESC2_32 ld = {0}; ld.dwSize = sizeof(ld);
                ((DDS_LockFn)(uintptr_t)svt[25])(back, 0, &ld, 1U, 0);
                if (ld.lpSurface) *(uint32_t *)(uintptr_t)ld.lpSurface = 0x00112233U;
                ((DDS_UnlockFn)(uintptr_t)svt[32])(back, 0);
                ((DDS_FlipFn)(uintptr_t)svt[11])(primary, 0, 0);
                DDSURFACEDESC2_32 pd = {0}; pd.dwSize = sizeof(pd);
                ((DDS_LockFn)(uintptr_t)svt[25])(primary, 0, &pd, 1U, 0);
                if (pd.lpSurface) dd_px = *(uint32_t *)(uintptr_t)pd.lpSurface;
                ((DDS_UnlockFn)(uintptr_t)svt[32])(primary, 0);
            }
        }
    }

    /* 4. Direct3D 9 -> Apple Metal Clear + DrawPrimitiveUP + SM3.0 Shader + GPU Readback */
    void *d3d9 = Direct3DCreate9(32U);
    uint32_t *d9_vt = d3d9 ? *(uint32_t **)d3d9 : 0;
    uint32_t d9_bg = 0, d9_tri = 0, d9_shd = 0;
    char gpu_name[64] = "";
    if (d9_vt) {
        static uint8_t ident[1100];
        ((D9_GetIdentFn)(uintptr_t)d9_vt[5])(d3d9, 0, 0, ident);
        for (int i = 0; i < 63 && ident[512 + i]; i++) gpu_name[i] = (char)ident[512 + i];
        D3DPRESENT_PARAMS32 pp = {0};
        pp.BackBufferWidth = 128; pp.BackBufferHeight = 128; pp.Windowed = 1; pp.hDeviceWindow = hwnd;
        void *dev = 0;
        ((D9_CreateDevFn)(uintptr_t)d9_vt[16])(d3d9, 0, 1U, hwnd, 0x40U, &pp, &dev);
        if (dev) {
            uint32_t *dv = *(uint32_t **)dev;
            ((D9D_ClearFn)(uintptr_t)dv[43])(dev, 0, 0, 1U, 0xFF1A33CCU, 1.0f, 0);
            ((D9D_SimpleFn)(uintptr_t)dv[41])(dev);
            ((D9D_SetFvfFn)(uintptr_t)dv[89])(dev, 0x04U | 0x40U /* XYZRHW | DIFFUSE */);
            D3D9Vert tri[3] = {
                { 64.0f,  16.0f, 0.5f, 1.0f, 0xFFE5CC1AU },
                { 112.0f, 112.0f, 0.5f, 1.0f, 0xFFE5CC1AU },
                { 16.0f,  112.0f, 0.5f, 1.0f, 0xFFE5CC1AU },
            };
            ((D9D_DrawUpFn)(uintptr_t)dv[83])(dev, 4U /* TRIANGLELIST */, 1U, tri, sizeof(D3D9Vert));
            ((D9D_SimpleFn)(uintptr_t)dv[42])(dev);
            ((D9D_PresentFn)(uintptr_t)dv[17])(dev, 0, 0, hwnd, 0);
            void *bb = 0;
            ((D9D_GetBBFn)(uintptr_t)dv[18])(dev, 0, 0, 0, &bb);
            if (bb) {
                uint32_t *bv = *(uint32_t **)bb;
                D3DLOCKED_RECT32 lr = {0};
                ((D9S_LockFn)(uintptr_t)bv[13])(bb, &lr, 0, 0);
                if (lr.pBits) {
                    const uint8_t *px = (const uint8_t *)(uintptr_t)lr.pBits;
                    d9_bg  = *(const uint32_t *)(px + 2 * lr.Pitch + 2 * 4);
                    d9_tri = *(const uint32_t *)(px + 64 * lr.Pitch + 64 * 4);
                }
                ((D9S_UnlockFn)(uintptr_t)bv[14])(bb);

                /* Now compile & execute real D3D9 SM3.0 VS+PS bytecode natively on Apple Metal */
                static const uint32_t vs3_bc[] = { 0xFFFE0300U, 0x02000001U, 0xC00F0000U, 0x90E40000U, 0x0000FFFFU };
                static const uint32_t ps3_bc[] = { 0xFFFF0300U, 0x02000001U, 0x800F0800U, 0xA0E40000U, 0x0000FFFFU };
                void *vs3 = 0, *ps3 = 0;
                ((D9D_CreateShdFn)(uintptr_t)dv[91])(dev, vs3_bc, &vs3);
                ((D9D_CreateShdFn)(uintptr_t)dv[106])(dev, ps3_bc, &ps3);
                ((D9D_SetShdFn)(uintptr_t)dv[92])(dev, vs3);
                ((D9D_SetShdFn)(uintptr_t)dv[107])(dev, ps3);
                const float c0[4] = { 0.2f, 0.8f, 0.4f, 1.0f }; /* -> 0x33CC66 */
                ((D9D_SetConstFFn)(uintptr_t)dv[109])(dev, 0, c0, 1);
                ((D9D_SetFvfFn)(uintptr_t)dv[89])(dev, 0x02U /* D3DFVF_XYZ */);
                const float fs_tri[9] = { -1.0f, -1.0f, 0.0f,  3.0f, -1.0f, 0.0f,  -1.0f, 3.0f, 0.0f };
                ((D9D_DrawUpFn)(uintptr_t)dv[83])(dev, 4U, 1U, fs_tri, 12U);
                ((D9S_LockFn)(uintptr_t)bv[13])(bb, &lr, 0, 0);
                if (lr.pBits) {
                    const uint8_t *px = (const uint8_t *)(uintptr_t)lr.pBits;
                    d9_shd = *(const uint32_t *)(px + 64 * lr.Pitch + 64 * 4);
                }
                ((D9S_UnlockFn)(uintptr_t)bv[14])(bb);
            }
        }
    }

    /* 5. Real 32-bit FS:[0] SEH exception chain dispatch */
    uint32_t prev_seh = 0;
    __asm__ volatile("mov %%fs:0, %0" : "=r"(prev_seh));
    uint32_t seh_node[2] = { prev_seh, (uint32_t)(uintptr_t)test_seh32_handler };
    uint32_t node_va = (uint32_t)(uintptr_t)seh_node;
    __asm__ volatile("mov %0, %%fs:0" : : "r"(node_va));
    RaiseException(0xE0001234U, 0, 0, 0);
    __asm__ volatile("mov %0, %%fs:0" : : "r"(prev_seh));

    DestroyWindow(hwnd);

    int ok = (sum == 1256U && tls_v == 0x1234ABCDU && teb_self != 0 && f10 == 55 && tick != 0 &&
              atom != 0 && g_wm_create_seen == 1 && g_wm_cmd_seen == 1 && cmd_ret == 42U &&
              menu_ok && dlg_res == 77 && gdi_px == 0x00448822U && ct_lit > 10 &&
              dd_px == 0x00112233U && g_seh32_code == 0xE0001234U &&
              (d9_bg & 0x00FFFFFFU) == 0x001A33CCU && (d9_tri & 0x00FFFFFFU) == 0x00E5CC1AU &&
              (d9_shd & 0x00FFFFFFU) == 0x0033CC66U);
    printf("WIN32_SMOKE %s sum=%u fib10=%d tls=0x%x teb=0x%x dlg=%d gdi=0x%x ct=%d ddraw=0x%x d3d9=(%06x,%06x,sm3=%06x) seh=0x%x gpu='%s'\n",
           ok ? "PASS" : "FAIL", sum, f10, tls_v, teb_self, dlg_res, gdi_px, ct_lit, dd_px,
           d9_bg & 0xFFFFFFU, d9_tri & 0xFFFFFFU, d9_shd & 0xFFFFFFU, g_seh32_code, gpu_name);
    ExitProcess(ok ? 0 : 2);
    return 0;
}
