# Compatibility Matrix

Public tracker of games, engines, and binary formats tested with **x64-mac-recomp**.

- **Submit a report:** open a [Compatibility Report](https://github.com/Zertrox123/x64-mac-recomp/issues/new?template=compatibility.yml) issue using the standardized form.
- **Methodology:** only entries backed by direct captures, build scripts, or automated CI suites are listed here. Unmeasured numbers (FPS, 1% lows, BuildID) are marked `—` rather than estimated.
- **Status legend:** `Completed` (finishable end-to-end) · `Playable` (normal gameplay, minor issues) · `In-game` (loads into gameplay with notable bugs) · `Boots` (menu/title only) · `Broken` (fails to launch/render).

## Games & Applications

| Title | Hardware Tested | Status | Measured FPS | Known Issues | Proof |
| --- | --- | --- | --- | --- | --- |
| **Among Us** | M4 Pro (macOS) | Boots | 120 FPS | Stalls at 0% loading after EOS offline fallback (`UnrecognizedResponse`) & Addressables check; Discord stub | [Loading](unity_among_us_loading.jpg) |
| **Buckshot Roulette** | M4 Pro (macOS) | Playable | 120 FPS | — | [Visual demos](#visual-demos) |
| **Lethal Company** | M4 Pro (macOS) | In-game | — | LAN co-op & voice work; Steam join untested. ~10 s pause on moon gen | [Menu](unity_lc_menu.jpg) · [Ship](unity_lc_ingame.jpg) · [Exterior](unity_lc_exterior.jpg) |
| **Level Up Game Shop** | M4 Pro (macOS) | In-game | — | — | [Screenshot](godot_levelup_demo.jpg) |
| **One-armed cook** | M4 Pro (macOS) | In-game | — | — | [Screenshot](ue4_oac_demo.jpg) |
| **PEAK** | M4 Pro (macOS) | In-game | 15–29 FPS | Menu & airport spawn work (walk, look, mic/Photon Voice); some airport floors/counters missing. Managed Burst fallback; offline only | [Menu](unity_peak_menu.jpg) · [Airport](unity_peak_airport.jpg) · [Lobby](unity_peak_lobby.jpg) |
| **Phasmophobia** | M4 Pro (macOS) | In-game | — | Solo/private lobby & Vivox send work; 2nd-player audio, ghost speech & tutorial untested. Extra DLLs: `libRecognissimo.dll`, `opus_egpv.dll`, `AudioIn.dll` | [Splash](unity_phasmo_splash.jpg) · [Gameplay](unity_phasmo_house.jpg) |
| **Portal** | M4 Pro (macOS) | In-game | — | — | [Visual demos](#visual-demos) |
| **Portal 2** | M4 Pro (macOS) | In-game | 155–200 FPS | — | [Visual demos](#visual-demos) |
| **Portal: Revolution** | M4 Pro (macOS) | Playable | — | Requires depots `601361`, `601363` | [GIF](portal_revolution_demo.gif) · [Steam](portal_revolution_steam_macos.jpg) · [Recipe](../scripts/build_portal_revolution.sh) |
| **R.E.P.O.** | M4 Pro (macOS) | In-game | — | Solo/private lobby & mic work; 2nd player, voice chat & full extract untested. GPU-heavy outdoors | [Menu](unity_repo_menu.jpg) · [Gameplay](unity_repo_gameplay.jpg) |
| **Schedule I** | M4 Pro (macOS) | In-game | 60–67 FPS | Solo intro & RV spawn work (walk, look, phone). White Steam avatar; co-op & full progression untested | [Menu](unity_schedule1_menu.jpg) · [Gameplay](unity_schedule1_gameplay.jpg) · [Phone](unity_schedule1_phone.jpg) |
| **Team Fortress 2** | M4 Pro (macOS) | In-game (alpha) | — | **`-insecure` only (no VAC)**; depots `441`, `232251` | [GIF](tf2_demo.gif) · [Steam](tf2_steam_macos.jpg) · [Recipe](../scripts/build_tf2.sh) |

> **Need reproducible numbers?** See the benchmark protocol in [DEEP_DIVE.md](DEEP_DIVE.md#benchmark-protocol-reproducible) to contribute FPS, 1% lows, RAM/CPU, and compile-time comparisons against Rosetta 2, CrossOver, and Parallels.

## Visual Demos

All captures below were recorded on a MacBook Pro M4 Pro running native ARM64 Metal.

### Unreal Engine 4/5 — One-armed cook

![One-armed cook running natively on Apple Silicon Metal](ue4_oac_demo.jpg)

78 MB Win64 build plus 13 DLLs, D3D11 SM5 deferred rendering, Slate/UMG UI, EOS bridge, and live Steamworks.

### Unity 6 — R.E.P.O.

| Main menu | In-game |
| --- | --- |
| ![R.E.P.O. main menu on Apple Silicon Metal](unity_repo_menu.jpg) | ![R.E.P.O. gameplay on Apple Silicon Metal](unity_repo_gameplay.jpg) |

Unity 6000.3.28f1 via native ARM64 `Mono`, D3D11 SM5 to Metal, PhysX 4.1.2, and `libsteam_api.dylib`.

### Unity 2022.3 — Schedule I

| Main menu | In-game | Phone UI |
| --- | --- | --- |
| ![Schedule I main menu on Apple Silicon Metal](unity_schedule1_menu.jpg) | ![Schedule I RV gameplay on Apple Silicon Metal](unity_schedule1_gameplay.jpg) | ![Schedule I phone UI with DOF blur on Apple Silicon Metal](unity_schedule1_phone.jpg) |

Unity 2022.3.62f2 (`IL2CPP`), D3D11 SM5 to Metal, ~60–67 FPS at `1800×1169` on M4 Pro.

### Unity 6 — PEAK & Among Us

| PEAK main menu | PEAK airport spawn | PEAK lobby walk | Among Us loading |
| --- | --- | --- | --- |
| ![PEAK 3D main menu on Apple Silicon Metal](unity_peak_menu.jpg) | ![PEAK airport lobby spawn on Apple Silicon Metal](unity_peak_airport.jpg) | ![PEAK walking forward in airport lobby](unity_peak_lobby.jpg) | ![Among Us loading screen on Apple Silicon Metal](unity_among_us_loading.jpg) |

**PEAK** (`6000.3.15f1`, Mono, managed Burst fallback, real Steamworks auth) runs ~29 FPS in menu and ~15–18 FPS in the airport (`1280×720`); **Among Us** (`2022.3.44f1`, IL2CPP) hits ~120 FPS on the loading screen but stalls at 0% without native `EOSSDK`.

### Source (Win64) — Team Fortress 2

| Gameplay | Steam on macOS |
| --- | --- |
| ![Team Fortress 2 running natively on Apple Silicon](tf2_demo.gif) | ![Steam showing live playtime for TF2](tf2_steam_macos.jpg) |

64-bit Windows build (`tf_win64.exe` + 31 DLLs), DXVK/MoltenVK, CoreText GDI, XAudio2 (`-insecure` mode only, no VAC).

### Source (Win64) — Portal: Revolution

| Gameplay | Steam on macOS |
| --- | --- |
| ![Portal Revolution running natively on Apple Silicon Metal](portal_revolution_demo.gif) | ![Steam Cloud and achievements via libsteam_api.dylib](portal_revolution_steam_macos.jpg) |

Native macOS Steam integration with Cloud sync, playtime, and achievements via `libsteam_api.dylib`.

### Godot 3/4 & 32-bit Source Engine

![Level Up Game Shop running natively on Apple Silicon macOS](godot_levelup_demo.jpg)

Works with 64-bit Windows Godot 3/4 `.exe` builds (including **Buckshot Roulette** at 120 FPS), plus 32-bit PE32 **Portal 1** and **Portal 2** via built-in D3D9 SM1–3 to Metal. DRM-encrypted binaries (SteamStub, Denuvo, kernel anti-cheat) are flagged by pre-flight scanning and never bypassed.

## Automated CI Format & API Coverage

Verified on every push/PR in [`.github/workflows/ci.yml`](../.github/workflows/ci.yml) (`macos-15`, Apple Silicon):

| Suite | Binary Format | What It Verifies |
| --- | --- | --- |
| `test-unit` | Lifter / Prep / Packaging | Capstone 32/64-bit decoding, AES-128, PCLMULQDQ, BMI2, SSE4.2, AVX/AVX2/FMA3, atomics, PE64/ELF64 prep, pre-flight DRM scan, CLI discovery, packaging |
| `test-smoke` | Linux ELF64 PIE + `.so` | 128-bit math, switch tables, SSE2, stack canary, callbacks, `stat`, 4 pthreads with `lock inc` |
| `test-vulkan` | Linux ELF64 | SDL2 + MoltenVK on Apple Silicon GPU |
| `test-win64` | Windows PE32+ `.exe` + `.dll` | `DllMain`, Win64 shadow space, TEB, heap/virtual memory, `QPC`, threads, `CRITICAL_SECTION`, TLS, `.pdata` SEH |
| `test-win32` | Windows PE32 (`i686`) `.exe` | `stdcall`/`cdecl`, 4 GiB arena heap, TEB, TLS, D3D9 SM3/RTT, SEH |
| `test-macho32` | Legacy macOS Mach-O `i386` | 32-bit Intel binary recompiled to native ARM64 |
| `test-macho64` | Intel macOS Mach-O `x86_64` | `__mod_init_func`, CoreFoundation, math, pthreads |
| `test-vst2` | Intel `x86_64` VST2 `.vst` | Native ARM64 Audio Unit (`.component`) via `AudioComponentPlugInInterface` |
| `test-mono` | Windows PE32+ + C# | Real managed code via `runtime/mono_bridge64.c` with bidirectional `InternalCall` |
| `test-d3d11` | Windows PE32+ D3D11 + DXGI | DXBC SM4.0 → MSL on Metal, clear, triangle draw, staging readback |
| `test-d3d12` | Windows PE32+ D3D12 + SwapChain3 | Graphics/Compute PSO, DXR `TIER_1_1` BLAS, Mesh Shaders `TIER_1`, Fence sync |
| `test-opengl` | Windows PE32+ OpenGL | OpenGL, XInput, and math runtime checks |
| `test-v8` | Runtime shim suite | V8 via JavaScriptCore, DXBC & SM6 DXIL, DirectInput8 COM, WASAPI/`IAudioClock`, XAudio2.9, `msvcp140.dll`, SEH, DNS, EOS mock |

## Not Currently Supported

- **Kernel anti-cheat & VAC-protected online play** (e.g., EAC, BattlEye, Vanguard, TF2 VAC servers) — never bypassed.
- **Complex DRM** (SteamStub-encrypted binaries, Denuvo) — flagged by `tools/audit_pe64.py` pre-flight scanning and never bypassed.
- **Heavy unbridgeable JIT workloads** — `runtime/dyn_x86_64.c` provides a fallback interpreter for small runtime/JIT stubs, not native-speed JIT compilation.
- **Recent AAA titles requiring unimplemented D3D12/Shader/Win32 subsystems** — see `docs/status.json` for current library and DXBC coverage counts.
