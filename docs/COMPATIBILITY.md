# Compatibility Matrix

Public tracker of games, engines, and binary formats tested with **x64-mac-recomp**.

- **Submit a report:** open a [Compatibility Report](https://github.com/Zertrox123/x64-mac-recomp/issues/new?template=compatibility.yml) issue using the standardized form.
- **Methodology:** only entries backed by direct captures, build scripts, or automated CI suites are listed here. Unmeasured numbers (FPS, 1% lows, BuildID) are marked `—` rather than estimated.
- **Status legend:** `Completed` (finishable end-to-end) · `Playable` (normal gameplay, minor issues) · `In-game` (loads into gameplay with notable bugs) · `Boots` (menu/title only) · `Broken` (fails to launch/render).

## Games & Applications

| Title | Target / AppID | Engine & Graphics API | Hardware Tested | Status | Measured FPS | Known Issues | Proof |
| --- | --- | --- | --- | --- | --- | --- | --- |
| **Buckshot Roulette** | Win64 PE32+ | Godot 3/4 | M4 Pro (macOS) | Playable | 120 FPS (reported in README) | — | [README](../README.md#godot-34--32-bit-source-engine) |
| **Level Up Game Shop** | Win64 PE32+ | Godot 3/4 | M4 Pro (macOS) | In-game | — | — | [Screenshot](godot_levelup_demo.jpg) |
| **One-armed cook** | Win64 PE32+ (78 MB + 13 DLLs) | UE4/5 · D3D11 SM5 deferred · EOS + Steamworks | M4 Pro (macOS) | In-game | — | — | [Screenshot](ue4_oac_demo.jpg) |
| **R.E.P.O.** | Win64 PE32+ | Unity 6 (`6000.3.28f1`) · Mono · D3D11 SM5 → Metal · PhysX 4.1.2 | M4 Pro (macOS) | In-game | — | — | [Menu](unity_repo_menu.jpg) · [Gameplay](unity_repo_gameplay.jpg) |
| **Portal: Revolution** | Win64 PE32+ · Steam `601360` | Source · `libsteam_api.dylib` (Cloud, playtime, achievements) | M4 Pro (macOS) | Playable | — | Requires own Steam depots (`601361`, `601363`) | [GIF](portal_revolution_demo.gif) · [Steam](portal_revolution_steam_macos.jpg) · [Recipe](../scripts/build_portal_revolution.sh) |
| **Team Fortress 2** | Win64 PE32+ (`tf_win64.exe` + 31 DLLs) · Steam `440` | Source · DXVK/MoltenVK · XAudio2 · CoreText GDI | M4 Pro (macOS) | In-game (alpha) | — | **`-insecure` only (no VAC)**; requires depots `441`, `232251` | [GIF](tf2_demo.gif) · [Steam](tf2_steam_macos.jpg) · [Recipe](../scripts/build_tf2.sh) |
| **Portal** | Win32 PE32 | Source · D3D9 SM1–3 → Metal | M4 Pro (macOS) | In-game | — | — | [README](../README.md#godot-34--32-bit-source-engine) |
| **Portal 2** | Win32 PE32 | Source · D3D9 SM1–3 → Metal | M4 Pro (macOS) | In-game | — | — | [README](../README.md#godot-34--32-bit-source-engine) |

> **Need reproducible numbers?** See the benchmark protocol in [DEEP_DIVE.md](DEEP_DIVE.md#benchmark-protocol-reproducible) to contribute FPS, 1% lows, RAM/CPU, and compile-time comparisons against Rosetta 2, CrossOver, and Parallels.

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
