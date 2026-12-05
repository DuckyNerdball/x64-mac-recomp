#include <stdint.h>

int _fltused = 0;

typedef void *HWND;
typedef void *HDC;
typedef void *HGLRC;
typedef void *HANDLE;

__declspec(dllimport) void  ExitProcess(uint32_t code);
__declspec(dllimport) HWND  CreateWindowExA(uint32_t ex, const char *cls, const char *title, uint32_t style,
                                            int x, int y, int w, int h, HWND parent, void *menu, void *inst, void *param);
__declspec(dllimport) HDC   GetDC(HWND h);
__declspec(dllimport) int   ChoosePixelFormat(HDC hdc, const void *pfd);
__declspec(dllimport) int   SetPixelFormat(HDC hdc, int fmt, const void *pfd);
__declspec(dllimport) int   SwapBuffers(HDC hdc);
__declspec(dllimport) HGLRC wglCreateContext(HDC hdc);
__declspec(dllimport) int   wglMakeCurrent(HDC hdc, HGLRC ctx);
__declspec(dllimport) int   wglDeleteContext(HGLRC ctx);
__declspec(dllimport) void *wglGetProcAddress(const char *name);
__declspec(dllimport) void  glClearColor(float r, float g, float b, float a);
__declspec(dllimport) void  glClear(uint32_t mask);
__declspec(dllimport) void  glFinish(void);
__declspec(dllimport) void  glReadPixels(int x, int y, int w, int h, uint32_t fmt, uint32_t type, void *data);
__declspec(dllimport) const char *glGetString(uint32_t name);

__declspec(dllimport) int    OpenClipboard(HWND h);
__declspec(dllimport) int    EmptyClipboard(void);
__declspec(dllimport) HANDLE SetClipboardData(uint32_t fmt, HANDLE h);
__declspec(dllimport) HANDLE GetClipboardData(uint32_t fmt);
__declspec(dllimport) int    CloseClipboard(void);
__declspec(dllimport) uint32_t XInputGetState(uint32_t idx, void *state);
__declspec(dllimport) uint32_t D3D12CreateDevice(void *adapter, uint32_t fl, const void *riid, void **out);

__declspec(dllimport) double pow(double a, double b);
__declspec(dllimport) float  sqrtf(float x);
__declspec(dllimport) float  fmaxf(float a, float b);
__declspec(dllimport) int    printf(const char *fmt, ...);

static int str_eq(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) { if (*a++ != *b++) return 0; }
    return *a == *b;
}

int main(void) {
    HWND hwnd = CreateWindowExA(0, "GLSmoke", "GLSmoke", 0, 0, 0, 64, 64, 0, 0, 0, 0);
    HDC hdc = GetDC(hwnd);
    uint8_t pfd[40] = {0};
    int pf = ChoosePixelFormat(hdc, pfd);
    if (!pf || !SetPixelFormat(hdc, pf, pfd)) {
        printf("OPENGL_SMOKE64 FAIL pf\n");
        ExitProcess(1);
    }

    typedef HGLRC (*PFN_wglCreateContextAttribsARB)(HDC, HGLRC, const int *);
    PFN_wglCreateContextAttribsARB create_attribs =
        (PFN_wglCreateContextAttribsARB)wglGetProcAddress("wglCreateContextAttribsARB");
    HGLRC ctx = 0;
    if (create_attribs) {
        int attribs[] = { 0x2091, 3, 0x2092, 3, 0x9126, 1, 0 };
        ctx = create_attribs(hdc, 0, attribs);
    }
    if (!ctx) ctx = wglCreateContext(hdc);
    if (!ctx || !wglMakeCurrent(hdc, ctx)) {
        printf("OPENGL_SMOKE64 FAIL ctx\n");
        ExitProcess(2);
    }

    const char *ver = glGetString(0x1F02 /* GL_VERSION */);
    glClearColor(0.25f, 0.50f, 0.75f, 1.0f);
    glClear(0x00004000 /* GL_COLOR_BUFFER_BIT */);
    glFinish();
    uint8_t px[4] = {0, 0, 0, 0};
    glReadPixels(16, 16, 1, 1, 0x1908 /* GL_RGBA */, 0x1401 /* GL_UNSIGNED_BYTE */, px);
    SwapBuffers(hdc);
    wglMakeCurrent(0, 0);
    wglDeleteContext(ctx);

    /* Clipboard round-trip */
    static char clip_in[] = "godot_universal_ok";
    OpenClipboard(hwnd);
    EmptyClipboard();
    SetClipboardData(1 /* CF_TEXT */, clip_in);
    const char *clip_out = (const char *)GetClipboardData(1);
    int clip_ok = str_eq(clip_out, clip_in);
    CloseClipboard();

    /* XInput + D3D12 graceful fallback + UCRT math */
    uint8_t xstate[16] = {0};
    uint32_t xr = XInputGetState(0, xstate);
    void *d12 = 0;
    uint32_t d12r = D3D12CreateDevice(0, 0xb000, 0, &d12);
    double p = pow(2.0, 10.0);
    float m = fmaxf(sqrtf(81.0f), 4.0f);

    if (px[0] < 55 || px[0] > 72 || px[1] < 120 || px[1] > 136 || px[2] < 183 || px[2] > 200 ||
        !clip_ok || d12r != 0 || d12 == 0 || (int)p != 1024 || (int)m != 9) {
        printf("OPENGL_SMOKE64 FAIL px=(%u,%u,%u) clip=%d d12=0x%x p=%d m=%d\n",
               px[0], px[1], px[2], clip_ok, d12r, (int)p, (int)m);
        ExitProcess(3);
    }
    printf("OPENGL_SMOKE64 PASS ver='%s' px=(%u,%u,%u) clip=%d xinput=%u d12=0x%x math=%d/%d\n",
           ver ? ver : "?", px[0], px[1], px[2], clip_ok, xr, d12r, (int)p, (int)m);
    ExitProcess(0);
    return 0;
}
