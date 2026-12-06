/* Real 32-bit Windows PE32 (i686) E2E fixture:
 * tests stdcall Win32 APIs, cdecl CRT, 32-bit heap pointers, TEB fs:[0x18], TLS, and math. */
#include <stdint.h>

__declspec(dllimport) void     __stdcall ExitProcess(uint32_t code);
__declspec(dllimport) void    *__stdcall GetProcessHeap(void);
__declspec(dllimport) void    *__stdcall HeapAlloc(void *h, uint32_t flags, uint32_t bytes);
__declspec(dllimport) int      __stdcall HeapFree(void *h, uint32_t flags, void *ptr);
__declspec(dllimport) uint32_t __stdcall TlsAlloc(void);
__declspec(dllimport) int      __stdcall TlsSetValue(uint32_t idx, void *val);
__declspec(dllimport) void    *__stdcall TlsGetValue(uint32_t idx);
__declspec(dllimport) uint32_t __stdcall GetTickCount(void);
__declspec(dllimport) int      __cdecl   printf(const char *fmt, ...);

static __attribute__((noinline)) int fib32(int n) {
    int a = 0, b = 1;
    for (int i = 0; i < n; i++) {
        int t = a + b;
        a = b;
        b = t;
    }
    return a;
}

int __cdecl main(void) {
    void *heap = GetProcessHeap();
    uint32_t *arr = (uint32_t *)HeapAlloc(heap, 0, 16 * sizeof(uint32_t));
    if (!arr) ExitProcess(1);
    uint32_t sum = 0;
    for (uint32_t i = 0; i < 16; i++) {
        arr[i] = i * i + 1U;
        sum += arr[i];
    }
    HeapFree(heap, 0, arr);

    uint32_t tls_i = TlsAlloc();
    TlsSetValue(tls_i, (void *)(uintptr_t)0x1234ABCDU);
    uint32_t tls_v = (uint32_t)(uintptr_t)TlsGetValue(tls_i);

    uint32_t teb_self = 0;
    __asm__ volatile("mov %%fs:0x18, %0" : "=r"(teb_self));

    int f10 = fib32(10);
    uint32_t tick = GetTickCount();
    int ok = (sum == 1256U && tls_v == 0x1234ABCDU && teb_self != 0 && f10 == 55 && tick != 0);
    printf("WIN32_SMOKE %s sum=%u fib10=%d tls=0x%x teb=0x%x\n",
           ok ? "PASS" : "FAIL", sum, f10, tls_v, teb_self);
    ExitProcess(ok ? 0 : 2);
    return 0;
}
