__declspec(dllimport) int printf(const char *fmt, ...);

__declspec(dllimport) void *mono_jit_init(const char *file);
__declspec(dllimport) void  mono_jit_cleanup(void *domain);
__declspec(dllimport) void  mono_add_internal_call(const char *name, const void *method);
__declspec(dllimport) void *mono_domain_assembly_open(void *domain, const char *name);
__declspec(dllimport) void *mono_assembly_get_image(void *assembly);
__declspec(dllimport) void *mono_class_from_name(void *image, const char *ns, const char *name);
__declspec(dllimport) void *mono_class_get_method_from_name(void *klass, const char *name, int param_count);
__declspec(dllimport) void *mono_runtime_invoke(void *method, void *obj, void **params, void **exc);
__declspec(dllimport) void *mono_object_unbox(void *obj);

static int guest_engine_mul(int a, int b) {
    return a * b;
}

static int guest_engine_packed(int a, int b, int c, int d, int e, int f, int g, int h,
                               int base_vertex, int lod, unsigned char flags, unsigned short index,
                               int final_value) {
    return a == 1 && b == 2 && c == 3 && d == 4 && e == 5 && f == 6 && g == 7 && h == 8 &&
           base_vertex == -321 && lod == 17 && flags == 0x9a && index == 12345 && final_value == 56789;
}

int main(int argc, char **argv) {
    if (argc < 2) { printf("missing assembly path\n"); return 2; }
    void *dom = mono_jit_init("RecompMonoTest");
    if (!dom) { printf("mono_jit_init failed\n"); return 1; }
    mono_add_internal_call("RecompGame.Script::EngineMul", (const void *)guest_engine_mul);
    mono_add_internal_call("RecompGame.Script::EnginePacked", (const void *)guest_engine_packed);
    void *asm_h = mono_domain_assembly_open(dom, argv[1]);
    if (!asm_h) { printf("mono_domain_assembly_open failed\n"); return 1; }
    void *img = mono_assembly_get_image(asm_h);
    void *cls = mono_class_from_name(img, "RecompGame", "Script");
    void *mth = mono_class_get_method_from_name(cls, "RunLogic", 1);
    int arg = 5;
    void *params[1] = { &arg };
    void *exc = 0;
    void *res = mono_runtime_invoke(mth, 0, params, &exc);
    int val = res ? *(int *)mono_object_unbox(res) : -1;
    printf("MONO_BRIDGE64 PASS val=%d exc=%p\n", val, exc);
    mono_jit_cleanup(dom);
    return (val == 42 && exc == 0) ? 0 : 1;
}
