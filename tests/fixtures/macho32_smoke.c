/* Real 32-bit macOS Mach-O i386 E2E fixture:
 * tests libc, Carbon (CoreFoundation, HIToolbox Windows/Menus/Events, QuickDraw, Memory Manager),
 * and Cocoa / Objective-C runtime bridge (NSString, NSMutableDictionary, NSMenu, NSWindow). */
#include <stddef.h>
#include <stdint.h>

typedef struct { int16_t top, left, bottom, right; } Rect16;
typedef struct { uint16_t red, green, blue; } RGBColor16;
typedef struct { uint32_t eventClass, eventKind; } EventTypeSpec32;
typedef struct { float x, y, w, h; } NSRect32;

/* Libc */
extern void *malloc(size_t sz);
extern void  free(void *p);
extern int   strcmp(const char *a, const char *b);
extern int   printf(const char *fmt, ...);
/* CoreFoundation */
extern void *CFStringCreateWithCString(void *alloc, const char *cstr, uint32_t enc);
extern int   CFStringGetLength(void *s);
extern int   CFStringGetCString(void *s, char *buf, int cap, uint32_t enc);
/* Carbon HIToolbox / QuickDraw / Memory */
extern int   CreateNewWindow(uint32_t cls, uint32_t attr, const Rect16 *rc, void **out);
extern int   SetWindowTitleWithCFString(void *w, void *cfstr);
extern int   CopyWindowTitleAsCFString(void *w, void **out);
extern void  ShowWindow(void *w);
extern void  DisposeWindow(void *w);
extern void  SetPortWindowPort(void *w);
extern void  RGBForeColor(const RGBColor16 *c);
extern void  PaintRect(const Rect16 *rc);
extern void  GetCPixel(int16_t h, int16_t v, RGBColor16 *out);
extern int   CreateNewMenu(int16_t id, uint32_t attr, void **out);
extern int   AppendMenuItemTextWithCFString(void *m, void *cfstr, uint32_t attr, uint32_t cmd, uint16_t *idx);
extern int   CountMenuItems(void *m);
extern int   GetMenuItemCommandID(void *m, uint16_t idx, uint32_t *out);
extern void *GetWindowEventTarget(void *w);
extern int   InstallEventHandler(void *tgt, void *upp, uint32_t cnt, const EventTypeSpec32 *specs, void *ud, void **out);
extern void  RunApplicationEventLoop(void);
extern void  QuitApplicationEventLoop(void);
extern void **NewHandle(uint32_t sz);
extern uint32_t GetHandleSize(void **h);
extern void  BlockMoveData(const void *src, void *dst, uint32_t n);
/* Objective-C / Cocoa */
extern void *objc_getClass(const char *name);
extern void *sel_registerName(const char *name);
extern void *objc_msgSend(void *recv, void *sel, ...);

static volatile int g_carbon_ev_fired = 0;
static int carbon_handler(void *next, void *ev, void *ud) {
    (void)next; (void)ev;
    g_carbon_ev_fired = (int)(uintptr_t)ud;
    QuitApplicationEventLoop();
    return 0;
}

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
    for (int i = 0; i < n; i++) { buf[i] = (i + 1) * 10; acc += buf[i]; }
    free((void *)buf);
    int sq = sum_squares(6);

    /* 1. Carbon CoreFoundation + Window + QuickDraw + Menu + Event Loop + Handle */
    void *cf_title = CFStringCreateWithCString(0, "Carbon32", 0x08000100U);
    int cf_len = CFStringGetLength(cf_title);
    Rect16 wrc = { 20, 20, 148, 148 };
    void *cwnd = 0;
    CreateNewWindow(6U, 0, &wrc, &cwnd);
    SetWindowTitleWithCFString(cwnd, cf_title);
    void *cf_got = 0;
    CopyWindowTitleAsCFString(cwnd, &cf_got);
    char tbuf[64] = "";
    CFStringGetCString(cf_got, tbuf, sizeof(tbuf), 0x08000100U);
    ShowWindow(cwnd);

    SetPortWindowPort(cwnd);
    RGBColor16 red = { 0xE5E5U, 0x3333U, 0x1A1AU };
    Rect16 prc = { 10, 10, 50, 50 };
    RGBForeColor(&red);
    PaintRect(&prc);
    RGBColor16 qd_px = {0};
    GetCPixel(20, 20, &qd_px);

    void *cmenu = 0;
    CreateNewMenu(100, 0, &cmenu);
    AppendMenuItemTextWithCFString(cmenu, cf_title, 0, 0x71756974U /* 'quit' */, 0);
    int mcnt = CountMenuItems(cmenu);
    uint32_t mcmd = 0;
    GetMenuItemCommandID(cmenu, 1, &mcmd);

    EventTypeSpec32 spec = { 0x77696E64U /* 'wind' */, 1U };
    InstallEventHandler(GetWindowEventTarget(cwnd), (void *)carbon_handler, 1, &spec, (void *)99, 0);
    RunApplicationEventLoop();
    DisposeWindow(cwnd);

    void **mh = NewHandle(32);
    uint32_t mh_sz = GetHandleSize(mh);
    const char *src_tag = "MAC32";
    BlockMoveData(src_tag, *mh, 6);
    int mem_ok = (mh_sz == 32 && strcmp((const char *)*mh, "MAC32") == 0);

    /* 2. Cocoa / Objective-C Runtime Bridge */
    void *cls_str  = objc_getClass("NSString");
    void *cls_num  = objc_getClass("NSNumber");
    void *cls_dict = objc_getClass("NSMutableDictionary");
    void *cls_menu = objc_getClass("NSMenu");
    void *cls_item = objc_getClass("NSMenuItem");
    void *s1 = objc_msgSend(cls_str, sel_registerName("stringWithUTF8String:"), "Cocoa");
    void *s2 = objc_msgSend(cls_str, sel_registerName("stringWithUTF8String:"), "32");
    void *s3 = objc_msgSend(s1, sel_registerName("stringByAppendingString:"), s2);
    const char *cocoa_str = (const char *)objc_msgSend(s3, sel_registerName("UTF8String"));

    void *dict = objc_msgSend(cls_dict, sel_registerName("dictionary"));
    void *num42 = objc_msgSend(cls_num, sel_registerName("numberWithInt:"), 42);
    objc_msgSend(dict, sel_registerName("setObject:forKey:"), num42, s1);
    void *got_num = objc_msgSend(dict, sel_registerName("objectForKey:"), s1);
    int cocoa_val = (int)(uintptr_t)objc_msgSend(got_num, sel_registerName("intValue"));

    void *nsm = objc_msgSend(objc_msgSend(cls_menu, sel_registerName("alloc")), sel_registerName("initWithTitle:"), s3);
    void *nsi = objc_msgSend(objc_msgSend(cls_item, sel_registerName("alloc")),
                             sel_registerName("initWithTitle:action:keyEquivalent:"), s1, (void *)0, s2);
    objc_msgSend(nsm, sel_registerName("addItem:"), nsi);

    /* Dynamic NSInvocation Cocoa selectors (not hardcoded in fast-path) */
    int has_pfx = (int)(uintptr_t)objc_msgSend(s3, sel_registerName("hasPrefix:"), s1);
    void *s_up  = objc_msgSend(s3, sel_registerName("uppercaseString"));
    const char *up_str = (const char *)objc_msgSend(s_up, sel_registerName("UTF8String"));
    void *cls_data = objc_getClass("NSData");
    void *dat = objc_msgSend(cls_data, sel_registerName("dataWithBytes:length:"), "ABCD", 4);
    int dat_len = (int)(uintptr_t)objc_msgSend(dat, sel_registerName("length"));

    int ok = (acc == 360 && sq == 91 &&
              cf_len == 8 && strcmp(tbuf, "Carbon32") == 0 &&
              (qd_px.red >> 8) == 0xE5U && (qd_px.green >> 8) == 0x33U && (qd_px.blue >> 8) == 0x1AU &&
              mcnt == 1 && mcmd == 0x71756974U && g_carbon_ev_fired == 99 && mem_ok &&
              cocoa_str != 0 && strcmp(cocoa_str, "Cocoa32") == 0 && cocoa_val == 42 && nsm != 0 &&
              has_pfx == 1 && up_str != 0 && strcmp(up_str, "COCOA32") == 0 && dat_len == 4);
    printf("MACHO32_SMOKE %s acc=%d sq=%d carbon='%s' qd=(%x,%x,%x) ev=%d cocoa='%s':%d inv=('%s',%d)\n",
           ok ? "PASS" : "FAIL", acc, sq, tbuf, qd_px.red >> 8, qd_px.green >> 8, qd_px.blue >> 8,
           g_carbon_ev_fired, cocoa_str ? cocoa_str : "", cocoa_val, up_str ? up_str : "", dat_len);
    return ok ? 0 : 2;
}
