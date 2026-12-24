#include "runtime64.h"

#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv, char **envp) {
    rt_init(argc, argv, envp);

    CPU64 cpu;
    rt_init_thread_cpu(&cpu, 8 * 1024 * 1024);

#ifdef ELF64_ARCH32
    uint32_t argv32 = rt_alloc32((size_t)(argc + 1) * 4U);
    for (int i = 0; i < argc; i++) {
        size_t slen = strlen(argv[i]) + 1;
        uint32_t s32 = rt_alloc32(slen);
        memcpy(RT_PTR(s32), argv[i], slen);
        W32(argv32 + (uint32_t)i * 4U, s32);
    }
    W32(argv32 + (uint32_t)argc * 4U, 0);
    if (g_rt_is_win64) {
        uint32_t main_hmod = g_rt_module_count > 0 ? (uint32_t)g_rt_modules[0].map_addr : 0;
        for (size_t i = 0; i < g_rt_init_array_count; i++) {
            uint32_t tls_args[3] = { main_hmod, 1U, 0U };
            rt_invoke_x86(&cpu, (uint32_t)g_rt_init_array[i], 3, tls_args);
            if (cpu.halted) return cpu.exit_code;
        }
        /* Run guest 32-bit DllMain(hModule, DLL_PROCESS_ATTACH=1, NULL) for each loaded DLL.
         * Initialize foundational runtime DLLs (tier0/vstdlib) first if present. */
        uint8_t dll_done[256] = {0};
        for (int pass = 0; pass < 3; pass++) {
            for (size_t i = 0; i < g_rt_dll_init_count && i < 256; i++) {
                if (dll_done[i]) continue;
                const char *dn = g_rt_dll_inits[i].name ? g_rt_dll_inits[i].name : "";
                if (pass == 0 && strcasecmp(dn, "tier0.dll") != 0) continue;
                if (pass == 1 && strcasecmp(dn, "vstdlib.dll") != 0) continue;
                dll_done[i] = 1;
                uint32_t dll_args[3] = { (uint32_t)g_rt_dll_inits[i].hmodule, 1U, 0U };
                if (getenv("ELF64_TRACE")) {
                    fprintf(stderr, "[dllmain32] %s entry=0x%x hmod=0x%x\n",
                            dn, (uint32_t)g_rt_dll_inits[i].entry, (uint32_t)g_rt_dll_inits[i].hmodule);
                }
                rt_invoke_x86(&cpu, (uint32_t)g_rt_dll_inits[i].entry, 3, dll_args);
                if (cpu.halted) return cpu.exit_code;
            }
        }
    }
    uint32_t target32 = (uint32_t)(g_rt_main_addr ? g_rt_main_addr : g_rt_entry_addr);
    if (!target32) {
        fprintf(stderr, "x64-mac-recomp: no 32-bit x86 entry point found\n");
        return 1;
    }
    uint32_t main_args[2] = { (uint32_t)argc, argv32 };
    uint32_t ret32 = rt_invoke_x86(&cpu, target32, 2, main_args);
    return cpu.halted ? cpu.exit_code : (int)(int32_t)ret32;
#else
    if (g_rt_is_win64) {
        uint64_t main_hmod = g_rt_module_count > 0 ? g_rt_modules[0].map_addr : 0;
        /* Run PE TLS callbacks: void NTAPI cb(PVOID DllHandle, DWORD Reason, PVOID Reserved) */
        for (size_t i = 0; i < g_rt_init_array_count; i++) {
            rt_invoke_win64(&cpu, g_rt_init_array[i], main_hmod, 1 /* DLL_PROCESS_ATTACH */, 0, 0, 0, 0);
            if (cpu.halted) return cpu.exit_code;
        }
        /* Run guest DllMain(hModule, DLL_PROCESS_ATTACH=1, NULL) for each loaded DLL. */
        for (size_t i = 0; i < g_rt_dll_init_count; i++) {
            rt_invoke_win64(&cpu, g_rt_dll_inits[i].entry,
                            g_rt_dll_inits[i].hmodule, 1, 0, 0, 0, 0);
            if (cpu.halted) return cpu.exit_code;
            g_rt_dlls_attached = i + 1;
        }
        uint64_t target = g_rt_main_addr ? g_rt_main_addr : g_rt_entry_addr;
        if (!target) {
            fprintf(stderr, "x64-mac-recomp: no PE64 entry point found\n");
            return 1;
        }
        uint64_t ret = rt_invoke_win64(&cpu, target,
                                       (uint64_t)argc, (uint64_t)(uintptr_t)argv,
                                       (uint64_t)(uintptr_t)envp, 0, 0, 0);
        return cpu.halted ? cpu.exit_code : (int)(int32_t)ret;
    }

    /* ELF64 / System V AMD64 startup */
    for (size_t i = 0; i < g_rt_irelative_count; i++) {
        uint64_t resolved = rt_invoke64(&cpu, g_rt_irelatives[i].resolver, 0, 0, 0, 0, 0, 0);
        W64(g_rt_irelatives[i].got, resolved);
    }

    for (size_t i = 0; i < g_rt_init_array_count; i++) {
        rt_invoke64(&cpu, g_rt_init_array[i],
                    (uint64_t)argc, (uint64_t)(uintptr_t)argv, (uint64_t)(uintptr_t)envp,
                    0, 0, 0);
        if (cpu.halted) return cpu.exit_code;
    }

    if (g_rt_main_addr) {
        uint64_t ret = rt_invoke64(&cpu, g_rt_main_addr,
                                   (uint64_t)argc, (uint64_t)(uintptr_t)argv, (uint64_t)(uintptr_t)envp,
                                   0, 0, 0);
        return cpu.halted ? cpu.exit_code : (int)(int32_t)ret;
    }

    if (g_rt_entry_addr) {
        int envc = 0;
        while (envp && envp[envc]) envc++;
        push64(&cpu, 0); push64(&cpu, 0);
        push64(&cpu, 0);
        for (int i = envc - 1; i >= 0; i--) push64(&cpu, (uint64_t)(uintptr_t)envp[i]);
        push64(&cpu, 0);
        for (int i = argc - 1; i >= 0; i--) push64(&cpu, (uint64_t)(uintptr_t)argv[i]);
        push64(&cpu, (uint64_t)argc);
        rt_call(&cpu, g_rt_entry_addr);
        return cpu.halted ? cpu.exit_code : (int)(int32_t)cpu.rax;
    }

    fprintf(stderr, "x64-mac-recomp: no main symbol or entry point found\n");
    return 1;
#endif
}
