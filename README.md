# x64-mac-recomp

Ahead-of-time static **x86 / x86-64 -> C -> ARM64 macOS** recompiler for Apple Silicon — turns Windows (PE32+ x64 & PE32 x86 `.exe`/`.dll`), Linux (ELF64/PIE/``.so``), and legacy 32-bit macOS (Mach-O `i386`) binaries into native ARM64 macOS `.app` / `.dmg` bundles with **no Rosetta, no Wine, no JIT, and no virtualization**.

## Summary

- [Overview](#overview)
- [Demos](#demos)
  - [Team Fortress 2](#team-fortress-2)
  - [Portal: Revolution](#portal-revolution)
  - [Godot Games (Any Windows .exe)](#godot-games-any-windows-exe)
- [Requirements](#requirements)
- [Quick Start](#quick-start)
  - [Interactive CLI](#interactive-cli)
  - [Build Any Windows .exe to .dmg](#build-any-windows-exe-to-dmg)
  - [Building Team Fortress 2](#building-team-fortress-2)
  - [Building Portal: Revolution](#building-portal-revolution)
- [Architecture](#architecture)
- [Verification](#verification)
- [Legal & Disclaimer](#legal--disclaimer)

## Overview

**x64-mac-recomp** lifts x86-64 machine code directly into portable C, compiles it with Clang `-O2` to native ARM64 Mach-O instructions, and maps OS and GPU calls straight onto macOS frameworks:

- **Direct3D 9, Direct3D 11, Direct3D 12, OpenGL, and Vulkan**: Runs D3D9 games via DXVK -> MoltenVK (with SPIR-V sampler de-aliasing for Apple Metal), D3D11 and D3D12/DXGI games (graphics, compute `Dispatch`, DXR ray tracing `TIER_1_1` + Metal BLAS, and Mesh Shaders `TIER_1`) via live DXBC (SM4/SM5/SM5.1) + SM6 DXIL LLVM bitcode (with `BR`/`CMP2`/`PHI`/loop control flow) -> Apple Metal Shading Language (MSL) translation plus optional Apple Metal Shader Converter (`libmetalirconverter.dylib`) Top-Level Argument Buffer / Root Signature bridge, OpenGL 4.1, and 865+ Vulkan commands (generated from Khronos `vk.xml`) via `libMoltenVK.dylib`.
- **Native macOS OS, Audio, Input & Engine Bridges**: Bridges Win32 (`kernel32`/`user32`/`ucrtbase`/`msvcp140`, raw mouse input, timers, SEH) to SDL2, GDI text rendering to CoreText/CoreGraphics, XInput (4 controllers + rumble) and DirectInput 8 (`dinput8.dll`) to SDL2 GameController, XAudio2 2.7/2.8/2.9, event-driven WASAPI (`IAudioClient`/`IAudioRenderClient`/`IAudioClock`), and WinMM to CoreAudio/SDL2, Winsock/DNS, Steamworks to the local native `libsteam_api.dylib`, Godot 3/4 (including embedded `.pck` extraction and `.NET` `hostfxr`), Unity (`IL2CPP` & `Mono` detection + `*_Data/` staging), and V8 via JavaScriptCore.
- **32-bit x86 & 64-bit x86-64 Support**: Recompiles 64-bit Windows PE32+ / Linux ELF64 into a unified 64-bit VA space AND 32-bit Windows PE32 (`i686`) / legacy macOS Mach-O (`i386`, including Universal Fat slices) into a contiguous 4 GiB virtual arena on Apple Silicon.
- **CLI, Homebrew & Native macOS Drag-and-Drop GUI**: Includes a Homebrew formula (`Formula/x64-mac-recomp.rb`), an interactive terminal CLI (`make` / `x64-mac-recomp`), and a native Cocoa drag-and-drop macOS app (`make gui`) that audits compatibility and builds ad-hoc signed `.app` bundles and drag-to-Applications `.dmg` images with zero Homebrew dependency at runtime.
- **Optimized Lifter & Broad ISA Coverage**: Supports leaf-function GPR local register promotion (`ARM64 x0..x15`), parallel C shard emission, general-purpose 8/16/32/64-bit ops, atomics, string ops, x87 FPU, SSE/SSE2/SSE3/SSSE3/SSE4.1/SSE4.2, AVX/AVX2, FMA3, F16C, AES-NI, SHA-NI, PCLMULQDQ, BMI1/BMI2, ADX, and FSGSBASE.

## Demos

### Team Fortress 2

*MacBook Pro M4 Pro — native ARM64 Direct3D 9 (DXVK -> MoltenVK Metal)*

![Team Fortress 2 menu, options, and 3D gameplay running natively on Apple Silicon](docs/tf2_demo.gif)

![Steam on macOS showing the 32-bit incompatibility warning for Team Fortress 2 alongside live playtime tracked natively via x64-mac-recomp](docs/tf2_steam_macos.jpg)

<sub>Steam flags **Team Fortress 2** as incompatible on modern macOS because the legacy macOS build was 32-bit — `x64-mac-recomp` statically recompiles the official 64-bit Windows build (`tf_win64.exe` + 31 DLLs) straight to native ARM64 macOS with live Steam playtime, Cloud, and Game Coordinator via `libsteam_api.dylib`, official TF2 fonts via CoreText/CoreGraphics GDI, and XAudio2 -> CoreAudio sound. Runs in `-insecure` mode (no VAC): Training, bots, LAN, and non-VAC community servers only (no Valve Casual/Competitive).</sub>

### Portal: Revolution

*MacBook Pro M4 Pro — native ARM64 Metal*

![Portal: Revolution menu, options, loading, and 3D gameplay running natively on Apple Silicon Metal](docs/portal_revolution_demo.gif)

![Portal: Revolution running natively on macOS with live Steam Cloud, playtime, and achievements via native libsteam_api.dylib bridge](docs/portal_revolution_steam_macos.jpg)

<sub>Native macOS Steam integration — Steam detects **Portal: Revolution** as running on macOS with Cloud sync, playtime tracking, and Steam achievements active through the native `libsteam_api.dylib` pass-through bridge.</sub>

### Godot Games (Any Windows `.exe`)

*MacBook Pro M4 Pro — native ARM64 Vulkan (MoltenVK Metal) & OpenGL (shown: Level Up: Game Shop)*

![Level Up: Game Shop (Godot 4 Windows .exe) running natively on Apple Silicon macOS](docs/godot_levelup_demo.jpg)

<sub>Works with **any 64-bit Windows Godot 3 / 4 `.exe`** (GDScript or C#/.NET, external or embedded `.pck`): `make dmg EXE="/path/to/Game.exe"` (or `make` -> Auto-scan) statically recompiles the Windows executable into a standalone native ARM64 macOS `.app` and `.dmg`.</sub>

## Requirements

macOS on Apple Silicon (M1/M2/M3/M4) with Xcode Command Line Tools and Homebrew dependencies:

```sh
brew install sdl2 cairo pango molten-vk vulkan-headers lld
# Or install x64-mac-recomp directly via Homebrew:
brew install --HEAD https://raw.githubusercontent.com/Zertrox123/x64-mac-recomp/main/Formula/x64-mac-recomp.rb
```

## Quick Start

### Interactive CLI & Native macOS GUI

Build the runtime generators and launch the interactive terminal interface, or build the native macOS drag-and-drop app:

```sh
make          # Interactive terminal launcher
make gui      # Builds native Cocoa drag-and-drop app -> build/x64-mac-recomp.app
```

From the `x64-mac-recomp` menu you can:
1. **Auto-scan (Recommended)** — scan your current directory, home directory, or a custom folder for buildable Windows `.exe` targets, score compatibility, and build `.app` / `.dmg` bundles.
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

1. **Download the Windows x64 Steam depots on macOS** — open the Steam console (`open steam://open/console`) and run:
   ```text
   download_depot 440 441
   download_depot 440 232251
   ```
   Wait until Steam prints `Depot download complete` for both depots.
2. **Build & package the standalone macOS `.app` in one command**:
   ```sh
   ./scripts/build_tf2.sh
   ```
   *(Or pass `--game-dir "/path/to/Team Fortress 2"` if you copied an existing Windows Steam installation.)*
3. **Install & play**:
   ```sh
   cp -Rc "build/release/Team Fortress 2.app" "/Applications/Team Fortress 2.app"
   open -a "Team Fortress 2"
   ```

### Building Portal: Revolution

Supply your own legal Steam copy of **Portal: Revolution** (free on Steam for Portal 2 owners, AppID `601360`):

1. **Download the Windows x64 Steam depots on macOS** — open the Steam console (`open steam://open/console`) and run:
   ```text
   download_depot 601360 601361
   download_depot 601360 601363
   ```
   Wait until Steam prints `Depot download complete` for both depots.
2. **Build & package the standalone macOS `.app` in one command**:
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

1. **Frontends & Orchestration (`tools/peprep64.py`, `tools/elfprep64.py`, `tools/recomp_exe.py`, `tools/cli.py`, `tools/audit_pe64.py`)**
   - Maps all modules into a unified 64-bit virtual address space above macOS ARM64's GPU carveout (`0x7000000000+`, 16 KiB aligned, 16 MiB module stride) so guest pointers equal native ARM64 pointers.
   - `peprep64.py`: PE32+ `.exe`/`.dll`, `.reloc` (`DIR64`/`HIGHLOW`), cross-DLL imports/exports (ordinals, forwarders, delay-load IATs), `.pdata` `RUNTIME_FUNCTION` roots, PE TLS callbacks & implicit TLS (`gs:[0x58]`), topological `DllMain` init order.
   - `elfprep64.py`: `ET_DYN`/`ET_EXEC`, `DT_RELA`/`DT_JMPREL`, Variant II TLS (`TPOFF64`/`DTPMOD64`/`DTPOFF64`), `COPY`, `IRELATIVE`, multi-`.so` lookup, `init_array`/`fini_array`.
   - `recomp_exe.py` & `package_macos_app.py`: End-to-end `.exe` -> `.app` / `.dmg` pipeline including Godot embedded `.pck` extraction, `.NET` IL/hostfxr prep, dylib relocation, icon generation, and ad-hoc code signing.
2. **Static x86-64 -> C Lifter (`tools/lift64.py`, `tools/build64.py`)**
   - Disassembles via `objdump -d -M intel`, discovers `call` + RIP-relative `lea` callbacks + `.pdata`/symbol/`data_ptrs` roots + cross-chunk jump closure, and shards across parallel C translation units with SHA-256 object caching.
   - Lifts 8/16/32/64-bit GPRs (with 32->64 zero-extension), `[rip + disp]`, `fs:`/`gs:` TLS/canary/TEB, PIC switch tables, `lock` atomics (`cmpxchg8b`/`16b`, `xadd`), `rep` string ops, 128-bit `imul`/`idiv`, x87 FPU, SSE/SSE2/SSE3/SSSE3/SSE4.1/SSE4.2 (`pcmp*`), AVX/AVX2 (including gathers, masked load/store, variable shifts, permutes), FMA3, F16C, AES-NI, SHA-NI, PCLMULQDQ, BMI1/BMI2, ADX, and FSGSBASE.
3. **Runtime & Graphics Bridges (`runtime/`)**
   - **Core**: `cpu64.h`, `runtime64.c`, `main64.c` (exact-VA `mmap`, O(1) dispatch, SysV + Win64 ABI invocation, TLS/TEB/PEB, crash backtraces).
   - **Windows / Godot / .NET / V8**: `win64_abi.h`, `win32_64.c`, `win32_crt_extra.c`, `win32_ucrt.c`, `win32_compat.c`, `win32_gdi.c`, `win32_audio.c`, `win32_net.c`, `win32_steam.c`, `win32_godot.c`, `hostfxr_dotnet64.c`, `cairo_pango64.c`, `v8_jsc64.c`.
   - **Graphics**: `dxbc_msl.c` + `dxil_msl.c` + `d3d11_metal.m` + `d3d12_metal.m` (D3D11 & D3D12/DXGI graphics + compute -> Metal), `vulkan64.c` + `tools/gen_vulkan64.py` (865+ Vulkan commands -> MoltenVK), `opengl64.c` + `tools/gen_opengl64.py` (OpenGL bridge), `sdl2_64.c`, `libc64.c`.

## Verification

```sh
make check
# Or with UndefinedBehaviorSanitizer:
CFLAGS="-fsanitize=undefined -fno-sanitize-recover=all" LDFLAGS="-fsanitize=undefined" make check
```

`make check` runs the Python unit test suite (23 tests) and nine end-to-end test suites:
- `test-unit`: Lifter (including FIPS-197 AES-128, PCLMULQDQ, BMI2, SSE4.2, AVX/AVX2/FMA3, leaf GPR promotion), PE64/ELF64 prep, Godot/Unity detection, CLI discovery, packaging, and shim generators.
- `test-smoke`: Linux ELF64 PIE + `libcalc.so` (128-bit math, switch tables, SSE2, stack canary, callbacks, `stat`, 4 pthreads + `lock inc`).
- `test-vulkan`: Linux ELF64 -> SDL2 -> MoltenVK on Apple Silicon GPU.
- `test-win64`: Windows PE32+ `.exe` + `.dll` (`DllMain`, Win64 shadow space, `gs:[0x30]` TEB, heap/virtual memory, `QPC`, `GetProcAddress`, Win32 threads, `CRITICAL_SECTION`, TLS).
- `test-win32`: Windows 32-bit PE32 (`i686`) `.exe` (`stdcall`/`cdecl`, 32-bit virtual arena heap, `fs:[0x18]` TEB, TLS) -> native ARM64.
- `test-macho32`: Legacy 32-bit macOS Mach-O (`i386`) executable -> native ARM64.
- `test-d3d11`: Windows PE32+ Direct3D 11 + DXGI -> Apple Metal GPU (DXBC SM4.0 -> MSL, clear + triangle draw + staging readback).
- `test-d3d12`: Windows PE32+ Direct3D 12 + DXGI SwapChain3 -> Apple Metal GPU (RootSignature, Graphics PSO with DXBC SM5.0 -> MSL, Compute PSO `cs_5_0` `Dispatch`, DXR `TIER_1_1` Metal BLAS build + `CreateStateObject` + `DispatchRays`, Mesh Shaders `TIER_1` `DispatchMesh`, Fence sync).
- `test-opengl`: Windows PE32+ OpenGL + XInput + math runtime verification.
- `test-v8`: V8 -> JavaScriptCore, DXBC + SM6 DXIL (including `BR`/`CMP2`/`PHI` control flow), DirectInput8 COM, event-driven WASAPI + `IAudioClock`, XAudio2.9, `msvcp140.dll`, SEH, DNS, and Win32 compat runtime tests.

## Legal & Disclaimer

- **Clean-room interoperability tool**: `x64-mac-recomp` is an independent, MIT-licensed static recompiler and runtime bridge. It contains **no copyrighted game assets, binaries, source code, shaders, or proprietary SDK files** from Valve Corporation, Second Face Software, Microsoft, or any third party.
- **Legally owned copies only**: End users must supply their own legally obtained copy of any game they recompile. The Steamworks bridge delegates authentication and initialization (`SteamAPI_InitSafe`) to the user's locally installed native macOS Steam client and does not bypass DRM or ownership checks.
- **Third-party licenses**: The generated Vulkan bridge (`tools/gen_vulkan64.py`) parses Khronos `vk.xml` (Apache-2.0) at build time. When packaging a local `.app` or `.dmg` with `tools/package_macos_app.py`, third-party libraries (SDL2/SDL3 under zlib; Cairo/Pango/GLib/FriBidi under LGPL-2.1; FreeType under FTL/GPL-2.0; HarfBuzz/Pixman/Fontconfig/libpng under MIT/BSD/zlib) are dynamically linked as separate `.dylib` files inside `Contents/Frameworks/` — do not redistribute bundles containing third-party copyrighted game files.
- **Trademarks**: *Team Fortress 2*, *Portal*, *Portal 2*, *Steam*, and *Source* are trademarks of Valve Corporation. *Portal: Revolution* and *Strata Source* are trademarks of their respective owners (Second Face Software / Strata Source team). *DirectX* and *Windows* are trademarks of Microsoft Corporation. *macOS*, *Apple Silicon*, and *Metal* are trademarks of Apple Inc. This project is unofficial and not affiliated with or endorsed by any of these entities.

---

*If you find this project useful and would like to support its development, you can optionally contribute via [PayPal](https://www.paypal.me/OJoudi).*
