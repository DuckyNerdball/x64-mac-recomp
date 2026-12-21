# Per-Format Quick-Start Guides

Short, tested command recipes for every binary format **x64-mac-recomp** supports on Apple Silicon (M1–M4). For the full compatibility table, see [COMPATIBILITY.md](COMPATIBILITY.md). For Steam `download_depot` examples, see [ARCHITECTURE.md](ARCHITECTURE.md#steam-depot-recipes).

## Prerequisites

- **No-CLI / easiest:** download the latest standalone `.dmg` from [GitHub Releases](https://github.com/Zertrox123/x64-mac-recomp/releases/latest) (bundles dependencies, no Homebrew required).
- **Building from source (Homebrew):**
  ```sh
  xcode-select --install
  brew install capstone sdl2 cairo pango molten-vk vulkan-headers lld mono innoextract p7zip
  git clone https://github.com/Zertrox123/x64-mac-recomp.git
  cd x64-mac-recomp
  make build
  ```

### MacPorts vs Homebrew

Current status: **`Makefile` and `tools/build64.py` assume Homebrew paths (`/opt/homebrew`).** MacPorts (`/opt/local`) is not auto-detected yet.

- If you use MacPorts only, prefer the **standalone release `.dmg`** (no package manager required).
- If building from source with MacPorts, `pkg-config` is already queried in `tools/build64.py`, so ensure `PKG_CONFIG_PATH=/opt/local/lib/pkgconfig` and symlink/adjust the remaining `/opt/homebrew` references in `Makefile` (`capstone`, `SDL2`, `lib`).

---

## 1. Windows x64 (`PE32+` `.exe` / `.dll`)

The main automated pipeline handles Godot 3/4 (GDScript & C#/.NET), Unity Mono, Unreal Engine 4/5, Source 64-bit, installers (Inno Setup / NSIS), `.zip`, and folders.

```sh
# 1. Pre-flight scan (checks engine, DLLs, missing imports, DRM/anti-cheat flags)
python3 tools/recomp_exe.py "/path/to/Game.exe" --audit

# 2. Optional: also check for unimplemented x86-64 instructions
python3 tools/recomp_exe.py "/path/to/Game.exe" --audit --lift-audit

# 3. Recompile and package into a native ARM64 .app + .dmg
python3 tools/recomp_exe.py "/path/to/Game.exe" --name "My Game" --app "/Applications/My Game.app"
# Or via Make:
make dmg EXE="/path/to/Game.exe"
```

Useful flags: `--no-dmg` (skip `.dmg`), `--relink` (reuse cached lifted C shards, relink runtime only), `--shards N`, `--opt -O1|-O2`, `-j N`, `--strict` (fail on any unimplemented opcode), `--run`.

For Steam titles with dedicated recipes, run `./scripts/build_tf2.sh` or `./scripts/build_portal_revolution.sh`.

---

## 2. Windows 32-bit (`PE32` `i686` `.exe`)

32-bit Windows binaries are automatically detected by `prep32.detect_binary_kind()` and mapped into a contiguous 4 GiB virtual arena with the built-in D3D9 SM1–3 → Metal backend.

```sh
# Packaged .app/.dmg flow (same entrypoint as Win64)
python3 tools/recomp_exe.py "/path/to/Game32.exe" --name "My 32-bit Game"

# Or raw ARM64 Mach-O binary via build64.py (pass side-by-side DLLs after the .exe)
python3 tools/build64.py -w build/my_win32 -o build/my_win32/game_arm64 \
  "/path/to/Game32.exe" "/path/to/helper.dll"
```

Verify the 32-bit toolchain works on your machine with:

```sh
make test-win32
```

---

## 3. Linux ELF64 (`x86_64` executables & `.so` libraries)

`tools/build64.py` invokes `tools/elfprep64.py` automatically when given an ELF64 binary. Pass the main binary first, followed by any required guest `.so` files.

```sh
python3 tools/build64.py -w build/my_linux_app -o build/my_linux_app/app_arm64 \
  "/path/to/app" "/path/to/libfoo.so"

# Run the resulting native ARM64 binary
./build/my_linux_app/app_arm64
```

Verify with:

```sh
make test-smoke
make test-vulkan
```

---

## 4. macOS Intel (`x86_64`) & Legacy 32-bit (`i386` Mach-O)

Both thin and Universal Fat slices are detected automatically by `tools/build64.py` (`machoprep64.py` for `x86_64`, `prep32.py` for `i386`). This is aimed at preserving legacy Intel/32-bit macOS apps and games ahead of Rosetta 2's deprecation timeline.

```sh
# Intel x86_64 or legacy 32-bit i386 Mach-O binary
python3 tools/build64.py -w build/my_mac_app -o build/my_mac_app/app_arm64 \
  "/path/to/MyApp.app/Contents/MacOS/MyApp"
```

Verify both pipelines with:

```sh
make test-macho64
make test-macho32
```

---

## 5. VST2 Audio Plugins (`.vst` / `.dll` → Audio Unit `.component`)

Recompiles an `x86_64` VST2 plugin (macOS Intel `.vst` bundle or Windows PE64 `.dll`) into a native ARM64 Audio Unit v2 (`.component`), ad-hoc signed.

```sh
python3 tools/recomp_vst2.py "/path/to/MySynth.vst" \
  -w build/my_synth \
  -o "$HOME/Library/Audio/Plug-Ins/Components/MySynth.component" \
  --name "MySynth" \
  --type aumu   # aufx for effects (default), aumu for synths/instruments
```

Verify with:

```sh
make test-vst2
```

---

## Current Limitations

Be aware of what **x64-mac-recomp** does **not** do today:

- **No kernel anti-cheat or VAC:** anti-cheat-protected online games (EAC, BattlEye, TF2 VAC servers) are not supported and never bypassed.
- **No DRM bypass:** SteamStub-encrypted binaries and Denuvo are detected by pre-flight scanning (`tools/audit_pe64.py`) and refused. Steamworks delegates authentication to your local native macOS Steam client.
- **No heavy JIT parity:** dynamic/self-modifying code goes through `runtime/dyn_x86_64.c` (interpreter fallback), which works for small stubs/runtime thunks but is not suited for JIT-heavy engines or browsers.
- **Incomplete Win32/D3D12 tail:** large recent AAA games may hit unimplemented APIs or shader ops. See [`docs/status.json`](status.json) (currently **916/916** tracked library imports, **314/314** tracked ISA ops, **53/54** DXBC SM4/5 opcodes) and report real-world results in [COMPATIBILITY.md](COMPATIBILITY.md).
- **Ad-hoc signing:** generated `.app`/`.component` bundles are ad-hoc signed (`codesign --sign -`). If Gatekeeper blocks first launch, run `xattr -cr "/path/to/App.app"`.
