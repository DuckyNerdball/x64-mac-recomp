/* Real 32-bit macOS Mach-O i386 E2E fixture:
 * compiled with `clang -target i386-apple-darwin -O2`, packed into a genuine
 * MH_EXECUTE Mach-O i386 binary with LC_SEGMENT + LC_SYMTAB + LC_DYSYMTAB + LC_MAIN. */
#include <stddef.h>
#include <stdint.h>

extern void *malloc(size_t sz);
extern void  free(void *p);
extern int   printf(const char *fmt, ...);

static __attribute__((noinline)) int sum_squares(int n) {
    int s = 0;
    for (int i = 1; i <= n; i++) s += i * i;
    return s;
}

int main(int argc, char **argv) {
    (void)argv;
    int n = (argc > 0) ? 8 : 4;
    volatile int *buf = (volatile int *)malloc((size_t)n * sizeof(int));
    if (!buf) return 1;
    int acc = 0;
    for (int i = 0; i < n; i++) {
        buf[i] = (i + 1) * 10;
        acc += buf[i];
    }
    free((void *)buf);
    int sq = sum_squares(6);
    int ok = (acc == 360 && sq == 91);
    printf("MACHO32_SMOKE %s acc=%d sq=%d\n", ok ? "PASS" : "FAIL", acc, sq);
    return ok ? 0 : 2;
}
