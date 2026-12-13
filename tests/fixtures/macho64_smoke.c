#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach_time.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_ctor_ran = 0;

__attribute__((constructor))
static void init_hook(void) {
    g_ctor_ran = 77;
}

static int add_fn(int a, int b) { return a + b; }
static int mul_fn(int a, int b) { return a * b; }
typedef int (*BinOp)(int, int);
static BinOp g_ops[2] = { add_fn, mul_fn };

static void *worker(void *arg) {
    int n = *(int *)arg;
    int *res = (int *)malloc(sizeof(int));
    int s = 0;
    for (int i = 1; i <= n; i++) s += i * i;
    *res = s;
    return res;
}

int main(void) {
    int op_sum = g_ops[0](19, 23) + g_ops[1](6, 7); /* 42 + 42 = 84 */

    int arg = 10;
    pthread_t th;
    pthread_create(&th, NULL, worker, &arg);
    void *rv = NULL;
    pthread_join(th, &rv);
    int sq = *(int *)rv; /* 385 */
    free(rv);

    uint64_t t0 = mach_absolute_time();
    uint32_t rnd = arc4random_uniform(1000);
    double h = hypot(3.0, 4.0);

    CFStringRef s = CFStringCreateWithCString(NULL, "MachO64", kCFStringEncodingUTF8);
    long slen = (long)CFStringGetLength(s);
    char buf[32] = {0};
    CFStringGetCString(s, buf, sizeof(buf), kCFStringEncodingUTF8);
    CFRelease(s);

    char msg[64];
    snprintf(msg, sizeof(msg), "%s:%ld", buf, slen);

    printf("MACHO64_SMOKE PASS ctor=%d ops=%d sq=%d hyp=%.1f cf=%s t=%llu r=%u\n",
           g_ctor_ran, op_sum, sq, h, msg, (unsigned long long)(t0 > 0), rnd < 1000);
    return (g_ctor_ran == 77 && op_sum == 84 && sq == 385 && strcmp(msg, "MachO64:7") == 0) ? 0 : 1;
}
