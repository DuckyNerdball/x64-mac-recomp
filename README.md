# x64-mac-recomp

Ahead-of-time static **x86 and x86-64 to C to ARM64 macOS** recompiler for Apple Silicon. Turns Windows (PE32+ x64 and PE32 x86 `.exe`/`.dll`), Linux (ELF64/PIE/``.so``), macOS Intel (Mach-O `x86_64` and legacy `i386`), and VST2 audio plugins (`.vst` / `.dll`) into native ARM64 macOS `.app`, `.dmg`, and `.component` Audio Unit bundles with **no Rosetta, no Wine, no JIT, and no virtualization**.

## Summary

- [Overview](#overview)
- [Demos](#demos)
  - [Unreal Engine 4/5](#unreal-engine-45)
  - [Unity 6 (R.E.P.O.)](#unity-6-repo)
  - [Team Fortress 2](#team-fortress-2)
  - [Portal: Revolution](#portal-revolution)
  - [Godot Games (Any Windows .exe)](#godot-games-any-windows-exe)
  - [32-bit Source Engine (Portal 1 and Portal 2)](#32-bit-source-engine-portal-1-and-portal-2)
- [Requirements](#requirements)
- [Quick Start](#quick-start)
  - [Interactive CLI and Native macOS GUI](#interactive-cli-and-native-macos-gui)
  - [Build Any Windows .exe to .dmg](#build-any-windows-exe-to-dmg)
  - [Building Team Fortress 2](#building-team-fortress-2)
  - [Building Portal: Revolution](#building-portal-revolution)
- [Architecture](#architecture)
- [Verification](#verification)
- [Legal and Disclaimer](#legal-and-disclaimer)

## Overview

**x64-mac-recomp** lifts x86 and x86-64 machine code directly into portable C, compiles it with Clang `-O2` to native ARM64 Mach-O instructions, and maps OS and GPU calls straight onto macOS frameworks:

- **Direct3D 9, Direct3D 11, Direct3D 12, OpenGL, and Vulkan**: Runs 64-bit D3D9 games via DXVK and MoltenVK (with SPIR-V sampler de-aliasing for Apple Metal), 32-bit D3D9 games via a built-in Direct3D 9 SM1/SM2/SM3 bytecode to Apple Metal Shading Language (MSL) backend (`runtime/d3d9_32.m`, including relative constant indexing `c[a0.x + ...]`, `MOVA`, packed vertex formats, and sub-rect font atlas uploads), D3D11 and D3D12/DXGI games (graphics, compute `Dispatch`, DXR ray tracing `TIER_1_1` with Metal BLAS, and Mesh Shaders `TIER_1`) via live DXBC (SM4/SM5/SM5.1) and SM6 DXIL LLVM bitcode (with `BR`/`CMP2`/`PHI`/loop control flow) to MSL translation plus optional Apple Metal Shader Converter (`libmetalirconverter.dylib`) Top-Level Argument Buffer / Root Signature bridge, OpenGL 4.1, and 865+ Vulkan commands (generated from Khronos `vk.xml`) via `libMoltenVK.dylib`.
- **Native macOS OS, Audio, Input, and Engine Bridges**: Bridges Win32 (`kernel32`/`user32`/`ucrtbase`/`msvcp140`, raw mouse input, timers, SEH, `RtlUnwind`/`RtlUnwindEx`) to SDL2, 32-bit and 64-bit GDI text rendering (`ExtTextOutW`, `CreateFontW`, `GetCharABCWidths`) to CoreText/CoreGraphics, XInput (4 controllers and rumble) and DirectInput 8 (`dinput8.dll`) to SDL2 GameController, XAudio2 2.7/2.8/2.9, event-driven WASAPI (`IAudioClient`/`IAudioRenderClient`/`IAudioClock`), and WinMM to CoreAudio/SDL2, Winsock/DNS, dual-mode Steamworks (pass-through to the local native ARM64 `libsteam_api.dylib` with persistent local fallback), Godot 3/4 (including embedded `.pck` extraction and `.NET` `hostfxr`), Unity (`IL2CPP` and native ARM64 `Mono` C# runtime bridge via `runtime/mono_bridge64.c` with bidirectional `InternalCall` trampolines), VST2 (`AEffect` to native ARM64 Audio Unit v2 `.component`), and V8 via JavaScriptCore.
- **32-bit x86 and 64-bit x86-64 Support**: Recompiles 64-bit Windows PE32+, Linux ELF64, and macOS Intel Mach-O `x86_64` (thin and Universal Fat slices, `LC_DYLD_CHAINED_FIXUPS`, `LC_FUNCTION_STARTS`, `LC_DATA_IN_CODE`, `__mod_init_func`, and `LC_MAIN`) into a unified 64-bit VA space, and 32-bit Windows PE32 (`i686`, including multi-DLL `DllMain` init, real TLS, recursive `CRITICAL_SECTION`, tracked `HeapSize`/`HeapReAlloc`, Winsock, and `thiscall` SteamAPI interfaces) and legacy macOS Mach-O (`i386`) into a contiguous 4 GiB virtual arena on Apple Silicon.
- **Standalone Drag-and-Drop macOS App, CLI, and Pre-Flight Audit**: Ships a standalone drag-and-drop `x64-mac-recomp.app` and `.dmg` (`make release-dmg`) bundling the native Cocoa UI, Capstone decoder, SDL2/SDL3/MoltenVK frameworks, headers, and `innoextract`/`7z` extractors with zero Homebrew dependency at runtime. Drop a `.exe`, game folder, `.zip`, `.dmg`, Inno Setup / NSIS installer, Intel `.app`, or `.vst` plugin to run an instant static DRM/anti-cheat pre-flight audit (`tools/audit_pe64.py --preflight`) and build a signed native ARM64 bundle.
- **Native Capstone Binary Lifter and Broad ISA Coverage**: Decodes x86 and x86-64 directly from raw section bytes through a compiled Capstone C bridge (`tools/x86dec.c`, 3.9x faster disassembly than `objdump` with automatic `objdump` fallback), with leaf-function GPR local register promotion (`ARM64 x0..x15`), statically linked MSVC `_setjmp`/`longjmp` lifting, parallel C shard emission, general-purpose 8/16/32/64-bit ops, atomics, string ops, x87 FPU, MMX, SSE/SSE2/SSE3/SSSE3/SSE4.1/SSE4.2, AVX/AVX2, FMA3, F16C, AES-NI, SHA-NI, PCLMULQDQ, BMI1/BMI2, ADX, and FSGSBASE.

## Demos

### Unreal Engine 4/5

*MacBook Pro M4 Pro, native ARM64 Direct3D 11 SM5 graphics and compute on Apple Metal (shown: One-armed cook)*

![One-armed cook (Unreal Engine 4 Windows .exe) 3D character, lighting, and interactive Slate/UMG inventory running natively on Apple Silicon Metal](docs/ue4_oac_demo.jpg)

<sub>Statically recompiles the official Windows 64-bit **One-armed cook** Unreal Engine 4 build (`OAC-Win64-Shipping.exe`, 78 MB, plus 13 ThirdParty DLLs including PhysX3, APEX, NvCloth, Ogg, Vorbis, and TBB) directly to native ARM64 macOS. Runs UE4's full D3D11 SM5 deferred renderer on Apple Metal (GBuffer MRTs, typed `texture_buffer` skeletal bone skinning, `GPUScene` compute shaders, TemporalAA compute with threadgroup shared memory, 3D `32x32x32` ACES filmic tonemapping LUTs, and RGB10A2/RGBA8 swapchain presentation), interactive Slate/UMG UI via Win32 GDI HRGN hit-testing and screen-space input, and live native macOS Steamworks (`libsteam_api.dylib`) matchmaking and P2P networking. Also includes UE4/UE5 project layout staging and a dynamic native ARM64 Epic Online Services (EOS) and Anti-Cheat bridge (`runtime/win32_eos.c`).</sub>

### Unity 6 (R.E.P.O.)

*MacBook Pro M4 Pro, native ARM64 Direct3D 11 SM5, Mono C#, and PhysX 4.1.2 on Apple Metal*

![R.E.P.O. (Unity 6 Windows .exe) main menu, UI text, icons, and 3D scene running natively on Apple Silicon Metal](docs/unity_repo_menu.jpg)

![R.E.P.O. in-game singleplayer truck interior with flashlight lighting, TAXMAN CRT screen, color emojis, textures, and HUD running natively on Apple Silicon Metal](docs/unity_repo_gameplay.jpg)

<sub>Statically recompiles the Windows 64-bit **R.E.P.O.** Unity 6000.3.28f1 build (`REPO.exe` and `UnityPlayer.dll`) directly to native ARM64 macOS via the `Mono` bridge (`runtime/mono_bridge64.c`) and D3D11 SM5-to-Metal renderer (`runtime/d3d11_metal.m`). Runs the main menu, tutorial, and singleplayer levels in 1920x1080 with full 3D textures, deferred rendering, TextMeshPro UI, PhysX 4.1.2 collisions, and native `libsteam_api.dylib` integration.</sub>

### Team Fortress 2

*MacBook Pro M4 Pro, native ARM64 Direct3D 9 (DXVK and MoltenVK Metal)*

![Team Fortress 2 menu, options, and 3D gameplay running natively on Apple Silicon](docs/tf2_demo.gif)

![Steam on macOS showing the 32-bit incompatibility warning for Team Fortress 2 alongside live playtime tracked natively via x64-mac-recomp](docs/tf2_steam_macos.jpg)

<sub>Steam flags **Team Fortress 2** as incompatible on modern macOS because the legacy macOS build was 32-bit. `x64-mac-recomp` statically recompiles the official 64-bit Windows build (`tf_win64.exe` and 31 DLLs) straight to native ARM64 macOS with live Steam playtime, Cloud, and Game Coordinator via `libsteam_api.dylib`, official TF2 fonts via CoreText/CoreGraphics GDI, and XAudio2 to CoreAudio sound. Runs in `-insecure` mode (no VAC): Training, bots, LAN, and non-VAC community servers only (no Valve Casual/Competitive).</sub>

### Portal: Revolution

*MacBook Pro M4 Pro, native ARM64 Metal*

![Portal: Revolution menu, options, loading, and 3D gameplay running natively on Apple Silicon Metal](docs/portal_revolution_demo.gif)

![Portal: Revolution running natively on macOS with live Steam Cloud, playtime, and achievements via native libsteam_api.dylib bridge](docs/portal_revolution_steam_macos.jpg)

<sub>Native macOS Steam integration: Steam detects **Portal: Revolution** as running on macOS with Cloud sync, playtime tracking, and Steam achievements active through the native `libsteam_api.dylib` pass-through bridge.</sub>

### Godot Games (Any Windows `.exe`)

*MacBook Pro M4 Pro, native ARM64 Vulkan (MoltenVK Metal) and OpenGL (shown: Level Up: Game Shop)*

![Level Up: Game Shop (Godot 4 Windows .exe) running natively on Apple Silicon macOS](docs/godot_levelup_demo.jpg)

<sub>Works with **any 64-bit Windows Godot 3 / 4 `.exe`** (GDScript or C#/.NET, external or embedded `.pck`): `make dmg EXE="/path/to/Game.exe"` (or `make` then Auto-scan) statically recompiles the Windows executable into a standalone native ARM64 macOS `.app` and `.dmg`. Also verified live on **Buckshot Roulette** (Windows-only Godot 4.1.1 PE64 with 759 MiB embedded `.pck`, locked at 120 FPS / 8.33 mspf on Apple M4 Pro OpenGL 4.1 Metal with WASAPI audio and live native ARM64 Steamworks).</sub>

### 32-bit Source Engine (Portal 1 and Portal 2)

*MacBook Pro M4 Pro, native ARM64 PE32 static recompilation with built-in D3D9 to Metal backend*

- **Portal 2** (`portal2.exe` and 26 Windows PE32 DLLs): Renders the live 1280x720 loading screen, 3D animated flipping panels, and overgrown GLaDOS chamber main menu with full CoreText VGUI2 menu text on Apple Metal at `120+` FPS (`28,000+` Metal draw calls, SM2/SM3 vertex and pixel shaders compiled to MSL with zero crashes).
- **Portal 1** (`hl2.exe` and 28 Windows PE32 DLLs): Launches directly with standard CLI arguments (`-game portal`), passes full engine, `client.dll`, and `ServerBrowser.dll` initialization, and renders live 1280x720 Relaxation Vault Metal frames with zero crashes.
- *Current limitation*: DRM-encrypted binaries (such as SteamStub `.bind`, Denuvo, or kernel anti-cheat) are flagged upfront by the static pre-flight scanner and are not unpacked or bypassed.

## Requirements

macOS on Apple Silicon (M1/M2/M3/M4) with Xcode Command Line Tools and Homebrew dependencies:

```sh
brew install capstone sdl2 cairo pango molten-vk vulkan-headers lld mono innoextract p7zip
# Or install x64-mac-recomp directly via Homebrew:
brew install --HEAD https://raw.githubusercontent.com/Zertrox123/x64-mac-recomp/main/Formula/x64-mac-recomp.rb
```

## Quick Start

### Interactive CLI and Native macOS GUI

Build the runtime generators and launch the interactive terminal interface, or build the standalone drag-and-drop macOS `.app` and `.dmg`:

```sh
make              # Interactive terminal launcher
make gui          # Quick dev build of the Cocoa GUI at build/x64-mac-recomp.app
make release-dmg  # Standalone zero-Homebrew app + DMG at build/release/x64-mac-recomp.dmg
```

From the `x64-mac-recomp` menu you can:
1. **Auto-scan (Recommended)**: scan your current directory, home directory, or a custom folder for buildable Windows `.exe` targets, score compatibility, and build `.app` / `.dmg` bundles.
2. **Select a specific `.exe` or folder** (drag-and-drop supported).
3. **Run an existing build** from `build/`.
4. **Run the test suite** (`make check`).

You can also jump directly into a scan with `make scan`.

### Build Any Windows .exe to .dmg

To recompile a Windows x86-64 `.exe` (such as a Godot 3/4 GDScript or C# game, or a Win64 PE32+ executable) directly into a standalone `.app` and `.dmg`:

```sh
make dmg EXE="/path/to/Game.exe"
# Optional custom outputs:
make dmg EXE="/path/to/Game.exe" DMG="/path/to/Game.dmg" APP="/Applications/Game.app"
```

### Building Team Fortress 2

This repository contains **no game files or binaries**. Supply your own legal Steam copy of **Team Fortress 2** (free-to-play on Steam, AppID `440`):

1. **Download the Windows x64 Steam depots on macOS**: open the Steam console (`open steam://open/console`) and run:
   ```text
   download_depot 440 441
   download_depot 440 232251
   ```
   Wait until Steam prints `Depot download complete` for both depots.
2. **Build and package the standalone macOS `.app` in one command**:
   ```sh
   ./scripts/build_tf2.sh
   ```
   *(Or pass `--game-dir "/path/to/Team Fortress 2"` if you copied an existing Windows Steam installation.)*
3. **Install and play**:
   ```sh
   cp -Rc "build/release/Team Fortress 2.app" "/Applications/Team Fortress 2.app"
   open -a "Team Fortress 2"
   ```

### Building Portal: Revolution

Supply your own legal Steam copy of **Portal: Revolution** (free on Steam for Portal 2 owners, AppID `601360`):

1. **Download the Windows x64 Steam depots on macOS**: open the Steam console (`open steam://open/console`) and run:
   ```text
   download_depot 601360 601361
   download_depot 601360 601363
   ```
   Wait until Steam prints `Depot download complete` for both depots.
2. **Build and package the standalone macOS `.app` in one command**:
   ```sh
   ./scripts/build_portal_revolution.sh
   ```
   *(Or pass `--game-dir "/path/to/Portal Revolution"` if you copied an existing Windows Steam installation.)*
3. **Play**:
   ```sh
   open "build/release/Portal Revolution.app"
   ```

For custom targets, you can also invoke `tools/build64.py` and `tools/package_macos_app.py` directly.

## Architecture

1. **Frontends and Orchestration (`tools/peprep64.py`, `tools/elfprep64.py`, `tools/machoprep64.py`, `tools/recomp_exe.py`, `tools/recomp_vst2.py`, `tools/build_release_dmg.py`, `tools/cli.py`, `tools/audit_pe64.py`)**
   - Maps all 64-bit modules into a unified 64-bit virtual address space above macOS ARM64's GPU carveout (`0x7000000000+`, 16 KiB aligned, 16 MiB module stride) so guest pointers equal native ARM64 pointers, and maps 32-bit PE32 / Mach-O `i386` modules into a contiguous 4 GiB arena.
   - `peprep64.py`: PE32+ and PE32 `.exe`/`.dll`, `.reloc` (`DIR64`/`HIGHLOW`), cross-DLL imports/exports (ordinals, forwarders, delay-load IATs), `.pdata` `RUNTIME_FUNCTION` roots, PE TLS callbacks and implicit TLS (`gs:[0x58]` / `fs:[0x2c]`), topological `DllMain` init order.
   - `elfprep64.py` and `machoprep64.py`: Linux `ET_DYN`/`ET_EXEC` (`DT_RELA`/`DT_JMPREL`, Variant II TLS, `COPY`, `IRELATIVE`, `init_array`) and macOS Intel Mach-O `x86_64` (thin and Universal Fat slices, `LC_DYLD_CHAINED_FIXUPS`, `LC_FUNCTION_STARTS`, `LC_DATA_IN_CODE`, `__mod_init_func`, `LC_MAIN`).
   - `recomp_exe.py`, `recomp_vst2.py`, `audit_pe64.py`, `package_macos_app.py`, and `build_release_dmg.py`: End-to-end pipeline accepting `.exe`, folders, `.zip`, `.dmg`, Inno Setup / NSIS installers, Intel `.app`, and VST2 `.vst`/`.dll` plugins with static DRM/anti-cheat pre-flight scanning, Godot `.pck` / `.NET` prep, VST2 to Audio Unit `.component` bundling, dylib relocation, icon generation, and ad-hoc code signing.
2. **Static x86 and x86-64 to C Lifter (`tools/x86dec.c`, `tools/x86dec.py`, `tools/lift64.py`, `tools/build64.py`)**
   - Decodes x86 and x86-64 instructions directly from binary bytes via Capstone (`libx86dec.dylib`, with `objdump -d -M intel` fallback), discovers `call` and RIP-relative `lea` callbacks, `.pdata`/symbol/`data_ptrs` roots, interval-safe resync, and cross-chunk jump closure, and shards across parallel C translation units with SHA-256 object caching.
   - Lifts 8/16/32/64-bit GPRs (with 32-to-64 zero-extension), `[rip + disp]`, `fs:`/`gs:` TLS/canary/TEB, PIC switch tables, `lock` atomics (`cmpxchg8b`/`16b`, `xadd`), `rep` string ops, 128-bit `imul`/`idiv`, x87 FPU, MMX, SSE/SSE2/SSE3/SSSE3/SSE4.1/SSE4.2 (`pcmp*`), AVX/AVX2 (including gathers, masked load/store, variable shifts, permutes), FMA3, F16C, AES-NI, SHA-NI, PCLMULQDQ, BMI1/BMI2, ADX, and FSGSBASE.
3. **Runtime and Graphics Bridges (`runtime/`)**
   - **Core**: `cpu64.h`, `runtime64.c`, `main64.c` (exact-VA `mmap`, O(1) dispatch, SysV, Win64, and x86-32 `stdcall`/`cdecl`/`thiscall` invocation, TLS/TEB/PEB, crash backtraces).
   - **Windows 64-bit / Godot / Unity / VST2 / .NET / V8 / EOS**: `win64_abi.h`, `win32_64.c`, `win32_seh.c`, `win32_crt_extra.c`, `win32_ucrt.c`, `win32_compat.c`, `win32_gdi.c`, `win32_audio.c`, `win32_net.c`, `win32_steam.c`, `win32_eos.c`, `win32_godot.c`, `hostfxr_dotnet64.c`, `mono_bridge64.c`, `vst2_au.c`, `cairo_pango64.c`, `v8_jsc64.c`.
   - **Windows 32-bit and Legacy macOS 32-bit**: `runtime32_shims.c`, `win32_ui32.c`, `ddraw32.c`, `d3d9_32.m`, `mac_legacy32.m`.
   - **Graphics**: `dxbc_msl.c`, `dxil_msl.c`, `d3d11_metal.m`, and `d3d12_metal.m` (D3D11 and D3D12/DXGI graphics and compute on Metal), `d3d9_32.m` (32-bit D3D9 SM1/2/3 bytecode to MSL on Metal), `vulkan64.c` and `tools/gen_vulkan64.py` (865+ Vulkan commands via MoltenVK), `opengl64.c` and `tools/gen_opengl64.py` (OpenGL bridge), `sdl2_64.c`, `libc64.c`.

## Verification

```sh
make check
# Or with UndefinedBehaviorSanitizer:
CFLAGS="-fsanitize=undefined -fno-sanitize-recover=all" LDFLAGS="-fsanitize=undefined" make check
```

`make check` runs the Python unit test suite (28 tests) and twelve end-to-end test suites:
- `test-unit`: Lifter (including Capstone 32/64-bit decoder, FIPS-197 AES-128, PCLMULQDQ, BMI2, SSE4.2, AVX/AVX2/FMA3, leaf GPR promotion, signed `bt`/`bts` memory offsets, and MSVC `_setjmp` detection), PE64/ELF64 prep, Godot/Unity detection, static DRM/anti-cheat pre-flight scanner, drop-input resolution, CLI discovery, packaging, and shim generators.
- `test-smoke`: Linux ELF64 PIE and `libcalc.so` (128-bit math, switch tables, SSE2, stack canary, callbacks, `stat`, 4 pthreads with `lock inc`).
- `test-vulkan`: Linux ELF64 through SDL2 and MoltenVK on Apple Silicon GPU.
- `test-win64`: Windows PE32+ `.exe` and `.dll` (`DllMain`, Win64 shadow space, `gs:[0x30]` TEB, heap/virtual memory, `QPC`, `GetProcAddress`, Win32 threads, `CRITICAL_SECTION`, TLS).
- `test-win32`: Windows 32-bit PE32 (`i686`) `.exe` (`stdcall`/`cdecl`, 32-bit virtual arena heap, `fs:[0x18]` TEB, TLS) compiled to native ARM64.
- `test-macho32`: Legacy 32-bit macOS Mach-O (`i386`) executable compiled to native ARM64.
- `test-macho64`: Intel 64-bit macOS Mach-O (`x86_64`) executable (`__mod_init_func`, CoreFoundation, math, pthreads) compiled to native ARM64.
- `test-vst2`: Intel `x86_64` VST2 `.vst` audio plugin statically recompiled into a native ARM64 Audio Unit (`.component`) and verified through `AudioComponentPlugInInterface` DSP rendering.
- `test-mono`: Windows PE64 executable calling real C# managed code via the native ARM64 Mono runtime bridge (`runtime/mono_bridge64.c`), including bidirectional C# `InternalCall` callbacks into lifted Win64 x86-64 code.
- `test-d3d11`: Windows PE32+ Direct3D 11 and DXGI on Apple Metal GPU (DXBC SM4.0 to MSL, clear, triangle draw, and staging readback).
- `test-d3d12`: Windows PE32+ Direct3D 12 and DXGI SwapChain3 on Apple Metal GPU (RootSignature, Graphics PSO with DXBC SM5.0 to MSL, Compute PSO `cs_5_0` `Dispatch`, DXR `TIER_1_1` Metal BLAS build, `CreateStateObject`, `DispatchRays`, Mesh Shaders `TIER_1` `DispatchMesh`, and Fence sync).
- `test-opengl`: Windows PE32+ OpenGL, XInput, and math runtime verification.
- `test-v8`: V8 via JavaScriptCore, DXBC and SM6 DXIL (including `BR`/`CMP2`/`PHI` control flow), DirectInput8 COM, event-driven WASAPI and `IAudioClock`, XAudio2.9, `msvcp140.dll`, SEH, DNS, and Win32 compat runtime tests.

## Legal and Disclaimer

- **Clean-room interoperability tool**: `x64-mac-recomp` is an independent, MIT-licensed static recompiler and runtime bridge. It contains **no copyrighted game assets, binaries, source code, shaders, or proprietary SDK files** from Valve Corporation, Second Face Software, Mike Klubnika, Microsoft, or any third party.
- **Legally owned copies only**: End users must supply their own legally obtained copy of any game they recompile. The Steamworks bridge delegates authentication and initialization (`SteamAPI_InitSafe`) to the user's locally installed native macOS Steam client and does not bypass DRM or ownership checks.
- **Third-party licenses**: The generated Vulkan bridge (`tools/gen_vulkan64.py`) parses Khronos `vk.xml` (Apache-2.0) at build time. When packaging a local `.app` or `.dmg` with `tools/package_macos_app.py`, third-party libraries (SDL2/SDL3 under zlib, Cairo/Pango/GLib/FriBidi under LGPL-2.1, FreeType under FTL/GPL-2.0, and HarfBuzz/Pixman/Fontconfig/libpng under MIT/BSD/zlib) are dynamically linked as separate `.dylib` files inside `Contents/Frameworks/`. Do not redistribute bundles containing third-party copyrighted game files.
- **Trademarks**: *Team Fortress 2*, *Portal*, *Portal 2*, *Steam*, and *Source* are trademarks of Valve Corporation. *Portal: Revolution* and *Strata Source* are trademarks of their respective owners (Second Face Software / Strata Source team). *Unreal Engine* is a trademark of Epic Games, Inc. *One-armed cook* is a trademark of Duhndal. *R.E.P.O.* is a trademark of semiwork. *Buckshot Roulette* is a trademark of Mike Klubnika / CRITICAL REFLEX. *DirectX* and *Windows* are trademarks of Microsoft Corporation. *macOS*, *Apple Silicon*, and *Metal* are trademarks of Apple Inc. This project is unofficial and not affiliated with or endorsed by any of these entities.
