# x64-mac-recomp

Ahead-of-time static **x86 and x86-64 to C to ARM64 macOS** recompiler for Apple Silicon. Turns Windows (PE32+ x64 and PE32 x86 `.exe`/`.dll`), Linux (ELF64/PIE/`.so`), macOS Intel (`x86_64` and legacy `i386`), and VST2 audio plugins into native ARM64 `.app`, `.dmg`, and `.component` bundles with **no Rosetta, no Wine, no JIT, and no virtualization**.

## Overview

**x64-mac-recomp** lifts x86 and x86-64 binaries to portable C, compiles them with Clang `-O2` to native ARM64 macOS code, and maps OS and GPU calls directly to Apple frameworks.

- **Graphics** D3D9 (DXVK or built-in SM1–3 to Metal), D3D11/D3D12 (DXBC/DXIL to Metal, compute, DXR, mesh shaders), OpenGL 4.1, and Vulkan via MoltenVK.
- **OS & Engines** Win32, GDI (CoreText), audio (XAudio2, WASAPI, WinMM to CoreAudio), controllers (XInput/DirectInput to SDL2), Steamworks, Unity (Mono/IL2CPP), Godot 3/4, Unreal Engine 4/5, V8 (JavaScriptCore), and VST2 to Audio Unit (`.component`).
- **Targets** 64-bit Windows PE32+, Linux ELF64, macOS Intel `x86_64`, plus 32-bit Windows PE32 and legacy macOS `i386`.
- **App & Lifter** Standalone drag-and-drop macOS `.app`/`.dmg` with DRM/anti-cheat pre-flight scanning and a Capstone-based lifter (x87, MMX, SSE through AVX2, FMA3, AES/SHA, BMI, atomics).

## Demos

All demos captured on MacBook Pro M4 Pro running native ARM64 Metal.

### Unreal Engine 4/5 (One-armed cook)

![One-armed cook running natively on Apple Silicon Metal](docs/ue4_oac_demo.jpg)

78 MB Win64 build plus 13 DLLs, D3D11 SM5 deferred rendering, Slate/UMG UI, EOS bridge, and live Steamworks.

### Unity 6 (R.E.P.O.)

| Main menu | In-game |
| --- | --- |
| ![R.E.P.O. main menu on Apple Silicon Metal](docs/unity_repo_menu.jpg) | ![R.E.P.O. gameplay on Apple Silicon Metal](docs/unity_repo_gameplay.jpg) |

Unity 6000.3.28f1 via native ARM64 `Mono`, D3D11 SM5 to Metal, PhysX 4.1.2, and `libsteam_api.dylib`.

### Team Fortress 2

| Gameplay | Steam on macOS |
| --- | --- |
| ![Team Fortress 2 running natively on Apple Silicon](docs/tf2_demo.gif) | ![Steam showing live playtime for TF2](docs/tf2_steam_macos.jpg) |

64-bit Windows build (`tf_win64.exe` + 31 DLLs), DXVK/MoltenVK, CoreText GDI, XAudio2 (`-insecure` mode only, no VAC).

### Portal Revolution

| Gameplay | Steam on macOS |
| --- | --- |
| ![Portal Revolution running natively on Apple Silicon Metal](docs/portal_revolution_demo.gif) | ![Steam Cloud and achievements via libsteam_api.dylib](docs/portal_revolution_steam_macos.jpg) |

Native macOS Steam integration with Cloud sync, playtime, and achievements via `libsteam_api.dylib`.

### Godot 3/4 & 32-bit Source Engine

![Level Up Game Shop running natively on Apple Silicon macOS](docs/godot_levelup_demo.jpg)

Works with 64-bit Windows Godot 3/4 `.exe` builds (including **Buckshot Roulette** at 120 FPS), plus 32-bit PE32 **Portal 1** and **Portal 2** via built-in D3D9 SM1–3 to Metal. DRM-encrypted binaries (SteamStub, Denuvo, kernel anti-cheat) are flagged by pre-flight scanning and never bypassed.

## Requirements

macOS on Apple Silicon (M1–M4) with Xcode Command Line Tools and Homebrew.

```sh
brew install capstone sdl2 cairo pango molten-vk vulkan-headers lld mono innoextract p7zip
# Or install via Homebrew
brew install --HEAD https://raw.githubusercontent.com/Zertrox123/x64-mac-recomp/main/Formula/x64-mac-recomp.rb
```

## Quick Start

```sh
make              # Interactive terminal launcher
make gui          # Cocoa GUI at build/x64-mac-recomp.app
make release-dmg  # Standalone zero-Homebrew app + DMG
make dmg EXE="/path/to/Game.exe"
./scripts/build_tf2.sh
./scripts/build_portal_revolution.sh
make check        # 32 unit tests + 12 E2E suites
```

See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) for Steam `download_depot` recipes, CLI menu details, full module architecture, and test suite breakdown.

## Legal

MIT-licensed clean-room interoperability tool containing **no copyrighted game files, binaries, or proprietary SDKs**. Supply your own legally obtained copies (Steamworks delegates auth to your local native Steam client and never bypasses DRM). Third-party libraries packaged inside `.app`/`.dmg` remain dynamically linked under their own licenses (zlib, LGPL-2.1, FTL/GPL-2.0, MIT/BSD, Apache-2.0). All game, engine, and platform names are trademarks of their respective owners and this project is unofficial.
