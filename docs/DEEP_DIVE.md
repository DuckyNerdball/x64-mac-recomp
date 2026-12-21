# Inside x64-mac-recomp: Static x86/x86-64 → ARM64 Recompilation on macOS

> **Why this document exists:** early discussions on Reddit rightly asked two fair questions — *"Isn't `runtime/win32_64.c` just reimplementing Wine badly?"* and *"Where are the benchmarks?"*. This document gives an honest, code-grounded answer to both, explains the architecture tradeoffs, and defines a reproducible benchmark protocol.

---

## 1. The Pipeline: Why AOT C Lifting (No JIT, No Rosetta, No Wine)

`x64-mac-recomp` translates `x86` / `x86_64` binaries (PE32+, PE32, ELF64, Mach-O `x86_64`/`i386`) ahead of time into sharded C source files, compiles them with Apple `clang` to native ARM64 Mach-O, and links them against thin host shims and native macOS frameworks.

```text
  PE32+ / PE32 / ELF64 / Mach-O
               │
               ▼
  [1] Prep & Relocation (peprep64 / elfprep64 / machoprep64 / prep32)
      Unified VA map above GPU carveout (0x7000000000+) or 4 GiB 32-bit arena
               │
               ▼
  [2] Disassembly & Static Lifting (x86dec.c Capstone -> lift64.py)
      .pdata / symbol / callback discovery -> sharded C translation units
               │
               ▼
  [3] Parallel clang (SHA-256 cached) + Native Runtime & Metal/MoltenVK
               │
               ▼
      Native ARM64 .app / .dmg / .component (ad-hoc signed, no JIT)
```

### Why no JIT?
- **No dynamic code-generation overhead or warmup stutter** at runtime — `clang` runs full ARM64 instruction scheduling and register allocation once, offline.
- **No `MAP_JIT` requirement** for lifted guest code, keeping binaries compatible with strict macOS W^X and signed-bundle workflows.
- **Content-addressed caching:** `tools/build64.py` hashes each shard's `cflags` + source bytes with SHA-256 so runtime edits (`--relink`) don't recompile gigabytes of lifted game code.

### Exact-VA `mmap` (why guest pointers equal host pointers)
- **64-bit guests:** modules are relocated into a unified virtual address space starting above macOS ARM64's GPU carveout (`0x7000000000+`, 16 KiB aligned, 16 MiB stride). Guest pointers pass straight into native C/Metal/MoltenVK calls with zero pointer marshalling or software MMU lookup.
- **32-bit guests (PE32 / Mach-O `i386`):** mapped into a single contiguous 4 GiB virtual arena reserved once in `runtime/runtime64.c`.

---

## 2. Memory Ordering: x86-64 TSO vs ARM64 Weak Memory

One of the easiest ways for a static recompiler to break real multithreaded games is emitting plain C loads/stores for ARM64.

In **`runtime/cpu64.h`**, memory accesses are split into two explicit tiers:

- **Stack-local accesses (`RS8..RS64` / `WS8..WS64`):** thread-private `[rsp ± imm]` slots use plain `memcpy` with **no cross-thread barrier** — keeping hot prologue/epilogue and local-variable traffic fast.
- **General/shared memory accesses (`R8..R64` / `W8..W64` on `__aarch64__`):** emit `__atomic_load_n(..., __ATOMIC_ACQUIRE)` (`LDAPR`) and `__atomic_store_n(..., __ATOMIC_RELEASE)` (`STLR`) on naturally aligned addresses (falling back to `memcpy` when unaligned). This prevents spinlocks, `std::atomic`, and lock-free queues from reordering across threads or getting hoisted out of spin loops.

In **`tools/lift64.py`**, explicit ordering and atomic instructions lower directly to GCC/Clang atomic builtins:

- `mfence` → `__atomic_thread_fence(__ATOMIC_SEQ_CST)`
- `sfence` → `__atomic_thread_fence(__ATOMIC_RELEASE)`
- `lfence` → `__atomic_thread_fence(__ATOMIC_ACQUIRE)`
- `lock`-prefixed ALU/bit ops (`cmpxchg`, `cmpxchg8b`, `cmpxchg16b`, `xadd`, `bts`/`btr`/`btc`, `inc`/`dec`, `add`/`sub`/`and`/`or`/`xor`) and memory `xchg` (implicitly `lock` on x86) → `__ATOMIC_SEQ_CST` builtins (`__atomic_compare_exchange_n`, `__atomic_fetch_*`, `__atomic_exchange_n`).

**Tradeoff:** issuing `LDAPR`/`STLR` on every aligned non-stack guest load/store is conservative compared to Rosetta 2's hardware TSO mode on Apple Silicon. It guarantees correctness without requiring kernel-level TSO toggles, at the cost of some memory-bound throughput where escape analysis can't prove thread-locality.

---

## 3. Addressing the `"win32_64.c` / Reimplementing Wine" Critique Honestly

Here is the blunt reality:

1. **You cannot run a Windows `.exe` without an OS/ABI bridge.** Even if you lift every single x86-64 instruction to perfect ARM64, the game still calls `CreateFileW`, `VirtualAlloc`, `D3D11CreateDevice`, and `SteamAPI_Init`.
2. **Where this differs from Wine:** there is no x86 Wine prefix, no `wineserver` process, no dynamic PE loader at runtime, and no translation of Wine's own DLLs through Rosetta. Calls go directly from lifted ARM64 code into **native macOS ARM64 frameworks**: Metal, CoreText, CoreAudio, JavaScriptCore (for V8), MoltenVK, native ARM64 `Mono`, and native `libsteam_api.dylib`.
3. **Where the critique is completely fair:** several runtime files grew quickly during bring-up and are currently monolithic:
   - `runtime/runtime32_shims.c` (3,485 lines)
   - `runtime/win32_crt_extra.c` (3,406 lines)
   - `runtime/win32_compat.c` (2,851 lines)
   - `runtime/v8_jsc64.c` (2,396 lines)
   - `runtime/win32_64.c` (2,300 lines)
   
   Splitting those by subsystem (windowing, sync/threading, filesystem, CRT, COM) is worthwhile maintenance work, and it is documented openly here rather than glossed over.
4. **What about self-modifying / JIT code?** `runtime/dyn_x86_64.c` provides a compact dynamic x86-64 fallback interpreter for runtime stubs and small generated thunks. It keeps games that emit small trampolines working, but it is **not** a replacement for a full JIT compiler.

---

## 4. Graphics Translation Tradeoffs

| Guest API | Backend | Main Tradeoff |
| --- | --- | --- |
| D3D11 (SM4/SM5) | `dxbc_msl.c` + `d3d11_metal.m` (Metal) | Low overhead; `53/54` tracked DXBC ops in `docs/status.json`; edge-case shader quirks can still occur |
| D3D12 (SM6) | `dxil_msl.c` + `d3d12_metal.m` (Metal) | Covers PSOs, DXR `TIER_1_1` BLAS, Mesh Shaders `TIER_1` in CI; complex AAA D3D12 titles are not yet broadly verified |
| D3D9 (SM1–3) | `d3d9_32.m` (Metal) | Built-in for 32-bit titles like Portal 1 & Portal 2 |
| Vulkan | `vulkan64.c` (generated from `vk.xml`) → MoltenVK | Zero pointer marshalling on 64-bit; limited by MoltenVK feature gaps |
| OpenGL | `opengl64.c` → macOS OpenGL / SDL2 | Works for compatibility targets; bounded by Apple's deprecated OpenGL 4.1 |

---

## 5. Benchmark Protocol (Reproducible)

No benchmark numbers are claimed in this document until captured with the protocol below. Every measurement must record:
- **Hardware & OS:** exact Mac model (e.g., M4 Pro 24 GB), macOS version, power mode (plugged in).
- **Resolution & preset:** e.g., `1280×720` windowed (matching all runners), VSync off, identical scene/save.
- **Tool versions:** `x64-mac-recomp` commit SHA, CrossOver version (+ DXMT/D3DMetal setting), Parallels version, Rosetta 2 (macOS version).
- **Capture method:** `MTL_HUD_ENABLED=1` for FPS / frametime / memory overlay; `/usr/bin/time -l` for peak RSS and CPU time; wall-clock build time for cold vs `--relink` builds.

```sh
# Capture Metal Performance HUD + peak RSS/CPU for a recompiled app
MTL_HUD_ENABLED=1 /usr/bin/time -l "/Applications/My Game.app/Contents/MacOS/launcher"

# Measure cold build time
/usr/bin/time -p python3 tools/recomp_exe.py "/path/to/Game.exe" --no-dmg
```

### Results Template (Fill via PR or Compatibility Issue)

| Title & Scene | Runner | Avg FPS | 1% Low FPS | Peak RSS (MB) | Cold Build Time | Notes |
| --- | --- | --- | --- | --- | --- | --- |
| *TBD (e.g., Portal: Revolution)* | `x64-mac-recomp` | — | — | — | — | — |
| *TBD* | CrossOver | — | — | — | N/A | — |
| *TBD* | Rosetta 2 (if Mac build exists) | — | — | — | N/A | — |
| *TBD* | Parallels | — | — | — | N/A | — |

---

## 6. Show HN Draft (Ready to Post Once Benchmarks Are Filled)

**Title:** `Show HN: x64-mac-recomp – Static x86/x86-64 to ARM64 recompiler for macOS (no Rosetta, no Wine)`

**Body:**
> I've been building x64-mac-recomp (MIT), an ahead-of-time static recompiler that lifts Windows PE32+/PE32, Linux ELF64, macOS Intel/i386 Mach-O, and VST2 plugins into sharded C, compiles them with Apple clang to native ARM64 Mach-O, and links against native macOS frameworks (Metal, MoltenVK, CoreText, CoreAudio, JavaScriptCore, ARM64 Mono).
>
> Key design choices:
> - Exact-VA `mmap` above macOS ARM64's GPU carveout (`0x7000000000+`) so 64-bit guest pointers equal host pointers (4 GiB contiguous arena for 32-bit).
> - Two-tier memory accesses for ARM64 vs x86-64 TSO: barrier-free `memcpy` for thread-private stack slots, `LDAPR`/`STLR` (`__ATOMIC_ACQUIRE`/`RELEASE`) for aligned shared accesses, and `__ATOMIC_SEQ_CST` builtins for `lock`/`mfence`/`xchg`.
> - No JIT for lifted code; SHA-256 content-addressed shard caching for fast `--relink` iteration; `dyn_x86_64.c` interpreter fallback for tiny runtime stubs.
>
> Tested across 13 automated CI suites (`macos-15`) plus real games: Portal: Revolution, Team Fortress 2 (`-insecure` only, no VAC), R.E.P.O. (Unity 6 + Mono), One-armed cook (UE4/5 D3D11), Godot 3/4 (Buckshot Roulette, Level Up Game Shop), and 32-bit Portal 1/2.
>
> Honest limitations and tech debt:
> - Still needs a Win32/D3D shim layer — several runtime files (`win32_64.c`, `win32_crt_extra.c`, `runtime32_shims.c`) are monolithic and due for splitting.
> - No kernel anti-cheat/VAC, no DRM bypass (SteamStub/Denuvo are flagged and rejected).
> - [INSERT VERIFIED BENCHMARK LINK / NUMBERS BEFORE POSTING]
>
> Repo: https://github.com/Zertrox123/x64-mac-recomp
> Compatibility matrix: https://github.com/Zertrox123/x64-mac-recomp/blob/main/docs/COMPATIBILITY.md
> Deep dive: https://github.com/Zertrox123/x64-mac-recomp/blob/main/docs/DEEP_DIVE.md
