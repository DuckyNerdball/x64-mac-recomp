#!/usr/bin/env python3
"""Universal Windows x86_64 .exe -> native Apple Silicon macOS .app / .dmg builder.

Given a Windows PE32+ (.exe) path — especially any Godot 3.x / 4.x game
(GDScript or C#/.NET, Vulkan Forward+/Mobile or OpenGL Compatibility,
external or embedded .pck) as well as general Windows x86_64 binaries — this
script automatically:
  1. Inspects the PE32+ executable, detects Godot (embedded/external .pck,
     C#/.NET data_*_windows_x86_64/, GDExtensions) and side-by-side native DLLs.
  2. For any Godot 4.x C#/.NET game, reflects its exact GodotSharp.dll ABI to
     generate per-game interop trampolines, patches x64 pure-IL DLLs to ARM64
     (0x8664 -> 0xAA64), enables .NET rollForward, and stages libsteam_api64.dylib
     when Steamworks.NET is present.
  3. Extracts the Windows .exe icon (RT_ICON) into a macOS AppIcon.icns.
  4. Statically recompiles the .exe (+ native guest DLLs) into a native ARM64
     Mach-O binary via tools/build64.py.
  5. Packages a standalone macOS .app bundle and compressed .dmg installer
     (with /Applications drag-and-drop symlink) via tools/package_macos_app.py.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Set, Tuple

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOLS_DIR = os.path.join(REPO_ROOT, "tools")
RUNTIME_DIR = os.path.join(REPO_ROOT, "runtime")

sys.path.insert(0, TOOLS_DIR)
import audit_pe64  # noqa: E402
import build64  # noqa: E402
import elfprep64  # noqa: E402
import gen_godot_dotnet64  # noqa: E402
import lift64  # noqa: E402
import package_macos_app  # noqa: E402
import peprep64  # noqa: E402

IMAGE_FILE_MACHINE_AMD64 = 0x8664
IMAGE_FILE_MACHINE_ARM64 = 0xAA64
IMAGE_NT_OPTIONAL_HDR64_MAGIC = 0x20B

# Windows / runtime DLLs handled by host shims — never lift as guest code.
HOST_SHIMMED_DLLS: Set[str] = {
    "kernel32.dll", "kernelbase.dll", "ntdll.dll", "user32.dll", "gdi32.dll",
    "advapi32.dll", "ole32.dll", "oleaut32.dll", "shell32.dll", "shlwapi.dll",
    "version.dll", "winmm.dll", "bcrypt.dll", "ws2_32.dll", "wsock32.dll",
    "dbghelp.dll", "winhttp.dll", "wininet.dll", "d3d11.dll", "dxgi.dll",
    "d3d12.dll", "opengl32.dll", "glu32.dll", "vulkan-1.dll", "imm32.dll",
    "dsound.dll", "rpcrt4.dll", "iphlpapi.dll", "hostfxr.dll", "dwmapi.dll",
    "shcore.dll", "avrt.dll", "crypt32.dll", "hid.dll", "dwrite.dll",
    "uiautomationcore.dll", "uxtheme.dll", "psapi.dll", "setupapi.dll",
    "comdlg32.dll", "comctl32.dll", "dinput8.dll", "d3dcompiler_47.dll",
    "d3dcompiler_43.dll", "xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll",
    "xaudio2_9.dll", "xaudio2_8.dll", "xaudio2_7.dll", "sdl2.dll", "openal32.dll",
    "steam_api64.dll", "ucrtbase.dll", "msvcrt.dll", "vcruntime140.dll",
    "vcruntime140_1.dll", "msvcp140.dll", "msvcp140_1.dll", "msvcp140_2.dll",
    "concrt140.dll", "vcomp140.dll", "coreclr.dll", "clrjit.dll",
    "hostpolicy.dll", "nethost.dll", "mscordaccore.dll", "mscordbi.dll",
    "system.private.corelib.dll",
}

GODOT_REFLECT_CSPROJ = """<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <OutputType>Exe</OutputType>
    <TargetFramework>net{tfm}</TargetFramework>
    <Nullable>disable</Nullable>
    <ImplicitUsings>enable</ImplicitUsings>
  </PropertyGroup>
</Project>
"""

GODOT_REFLECT_CS = r"""using System;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text.Json;

static object DescribeType(Type t) {
    if (t == typeof(void)) return new { kind = "void", size = 0, signed = false, hfa = "" };
    if (t.IsPointer || t.IsByRef) return new { kind = "ptr", size = 8, signed = false, hfa = "" };
    if (t.IsFunctionPointer) return new { kind = "fnptr", size = 8, signed = false, hfa = "" };
    if (t == typeof(float)) return new { kind = "float", size = 4, signed = true, hfa = "" };
    if (t == typeof(double)) return new { kind = "double", size = 8, signed = true, hfa = "" };
    if (t == typeof(IntPtr) || t == typeof(UIntPtr)) return new { kind = "ptr", size = 8, signed = false, hfa = "" };
    if (t.IsEnum) t = Enum.GetUnderlyingType(t);
    if (t == typeof(bool) || t == typeof(byte)) return new { kind = "int", size = 1, signed = false, hfa = "" };
    if (t == typeof(sbyte)) return new { kind = "int", size = 1, signed = true, hfa = "" };
    if (t == typeof(ushort) || t == typeof(char)) return new { kind = "int", size = 2, signed = false, hfa = "" };
    if (t == typeof(short)) return new { kind = "int", size = 2, signed = true, hfa = "" };
    if (t == typeof(uint)) return new { kind = "int", size = 4, signed = false, hfa = "" };
    if (t == typeof(int)) return new { kind = "int", size = 4, signed = true, hfa = "" };
    if (t == typeof(ulong)) return new { kind = "int", size = 8, signed = false, hfa = "" };
    if (t == typeof(long)) return new { kind = "int", size = 8, signed = true, hfa = "" };
    if (t.IsValueType) {
        int sz = 0;
        try { sz = Marshal.SizeOf(t); } catch { sz = 8; }
        var flds = t.GetFields(BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic);
        string hfa = "";
        if (flds.Length >= 2 && flds.Length <= 4) {
            bool allFloat = true;
            foreach (var f in flds) if (f.FieldType != typeof(float)) { allFloat = false; break; }
            if (allFloat && sz == flds.Length * 4) hfa = "f" + flds.Length;
        }
        return new { kind = "struct", size = sz, signed = false, hfa = hfa };
    }
    return new { kind = "ptr", size = 8, signed = false, hfa = "" };
}

static object DescribeFnPtr(Type t) {
    if (t.IsFunctionPointer) {
        var ret = DescribeType(t.GetFunctionPointerReturnType());
        var parms = new List<object>();
        foreach (var p in t.GetFunctionPointerParameterTypes()) parms.Add(DescribeType(p));
        return new { ret, parms };
    }
    return new { ret = new { kind = "void", size = 0, signed = false, hfa = "" }, parms = new List<object>() };
}

static List<object> DumpStruct(Type st) {
    var list = new List<object>();
    foreach (var f in st.GetFields(BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic)) {
        list.Add(new { name = f.Name, type = DescribeFnPtr(f.FieldType) });
    }
    return list;
}

static Type FindTypeByName(Assembly asm, string shortName) {
    foreach (var t in asm.GetTypes()) {
        if (t.Name == shortName) return t;
        foreach (var nt in t.GetNestedTypes(BindingFlags.Public | BindingFlags.NonPublic)) {
            if (nt.Name == shortName) return nt;
        }
    }
    throw new Exception(shortName + " type not found in " + asm.Location);
}

string dllPath = args[0];
string outPath = args[1];
var asm = Assembly.LoadFrom(dllPath);
Type mcType = FindTypeByName(asm, "ManagedCallbacks");
Type ucType = FindTypeByName(asm, "UnmanagedCallbacks");

var payload = new {
    managed_callbacks = new { fields = DumpStruct(mcType) },
    unmanaged_callbacks = new { fields = DumpStruct(ucType) },
};
File.WriteAllText(outPath, JsonSerializer.Serialize(payload, new JsonSerializerOptions { WriteIndented = true }));
"""

STEAM_STUB_C = r"""#include <stdint.h>
#include <stdbool.h>
bool SteamAPI_Init(void) { return false; }
bool SteamAPI_InitFlat(char *err) { if (err) err[0] = '\0'; return false; }
bool SteamAPI_RestartAppIfNecessary(uint32_t app_id) { (void)app_id; return false; }
void SteamAPI_Shutdown(void) {}
void SteamAPI_RunCallbacks(void) {}
bool SteamAPI_IsSteamRunning(void) { return false; }
int32_t SteamAPI_GetHSteamPipe(void) { return 0; }
int32_t SteamAPI_GetHSteamUser(void) { return 0; }
int32_t GetHSteamPipe(void) { return 0; }
int32_t GetHSteamUser(void) { return 0; }
"""


@dataclass
class PeInfo:
    path: str
    is_pe64: bool = False
    is_dll: bool = False
    is_managed_il: bool = False
    machine: int = 0
    size_of_image: int = 0
    file_size: int = 0


@dataclass
class ExePlan:
    exe_path: str
    game_root: str
    display_name: str
    slug: str
    is_elf64: bool = False
    is_godot: bool = False
    godot_version: str = ""
    embedded_pck_offset: Optional[int] = None
    embedded_pck_size: int = 0
    external_pck: Optional[str] = None
    dotnet_src_dir: Optional[str] = None
    guest_dlls: List[str] = field(default_factory=list)
    needs_steam_dylib: bool = False


def is_elf64_x86_64(path: str) -> bool:
    with open(path, "rb") as f:
        hdr = f.read(20)
    return len(hdr) >= 20 and hdr[:4] == b"\x7fELF" and hdr[4] == 2 and struct.unpack_from("<H", hdr, 18)[0] == 62


def inspect_pe(path: str) -> PeInfo:
    info = PeInfo(path=path, file_size=os.path.getsize(path))
    with open(path, "rb") as f:
        head = f.read(4096)
        if len(head) < 0x100 or head[:2] != b"MZ":
            return info
        pe_off = struct.unpack_from("<I", head, 0x3C)[0]
        if pe_off + 264 > len(head):
            f.seek(pe_off)
            pe_hdr = f.read(264)
        else:
            pe_hdr = head[pe_off : pe_off + 264]
        if len(pe_hdr) < 160 or pe_hdr[:4] != b"PE\x00\x00":
            return info
        machine, _nsec, _ts, _sym, _nsym, _optsz, chars = struct.unpack_from("<HHIIIHH", pe_hdr, 4)
        magic = struct.unpack_from("<H", pe_hdr, 24)[0]
        info.machine = machine
        info.is_dll = bool(chars & 0x2000)
        if machine == IMAGE_FILE_MACHINE_AMD64 and magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC:
            info.is_pe64 = True
            info.size_of_image = struct.unpack_from("<I", pe_hdr, 24 + 56)[0]
            num_rva = struct.unpack_from("<I", pe_hdr, 24 + 108)[0]
            if num_rva > 14 and len(pe_hdr) >= 24 + 112 + 15 * 8:
                clr_rva, clr_sz = struct.unpack_from("<II", pe_hdr, 24 + 112 + 14 * 8)
                info.is_managed_il = clr_rva != 0 and clr_sz != 0
        elif magic == 0x10B:  # PE32 (AnyCPU managed DLLs use PE32 + CLR header)
            num_rva = struct.unpack_from("<I", pe_hdr, 24 + 92)[0]
            if num_rva > 14 and len(pe_hdr) >= 24 + 96 + 15 * 8:
                clr_rva, clr_sz = struct.unpack_from("<II", pe_hdr, 24 + 96 + 14 * 8)
                info.is_managed_il = clr_rva != 0 and clr_sz != 0
    return info


def detect_embedded_pck(exe_path: str) -> Tuple[Optional[int], int]:
    """Detect a Godot embedded PCK appended to the end of an .exe.

    Godot appends: <PCK starting with 'GDPC'> <uint64 pck_size> 'GDPC'.
    Returns (pck_offset, pck_size) or (None, 0).
    """
    sz = os.path.getsize(exe_path)
    if sz < 16:
        return None, 0
    with open(exe_path, "rb") as f:
        f.seek(sz - 12)
        tail = f.read(12)
        if tail[8:12] != b"GDPC":
            return None, 0
        pck_size = struct.unpack_from("<Q", tail, 0)[0]
        if pck_size < 16 or pck_size > sz - 12:
            return None, 0
        off = sz - 12 - pck_size
        f.seek(off)
        if f.read(4) == b"GDPC":
            return off, pck_size
    return None, 0


def clean_display_name(exe_path: str) -> Tuple[str, str]:
    stem = os.path.splitext(os.path.basename(exe_path))[0]
    for suf in (".x86_64", "_x86_64", ".win64", "_win64", ".windows", "-windows", "_x64", ".x64"):
        if stem.lower().endswith(suf):
            stem = stem[: -len(suf)]
            break
    display = stem.replace("_", " ").strip() or "RecompiledApp"
    slug = re.sub(r"[^a-zA-Z0-9]+", "_", display).strip("_").lower() or "app"
    return display, slug


def is_host_shimmed_dll(filename: str) -> bool:
    low = filename.lower()
    if low in HOST_SHIMMED_DLLS:
        return True
    if low.startswith("api-ms-win-") or low.startswith("ext-ms-win-"):
        return True
    return False


def analyze_exe(exe_path: str) -> ExePlan:
    exe_path = os.path.abspath(exe_path)
    if not os.path.isfile(exe_path):
        raise FileNotFoundError(f"Executable not found: {exe_path}")
    pe = inspect_pe(exe_path)
    elf64_ok = (not pe.is_pe64) and is_elf64_x86_64(exe_path)
    if not pe.is_pe64 and not elf64_ok:
        if pe.is_managed_il:
            raise ValueError(f"{exe_path}: pure-IL .NET executable (run directly with 'dotnet' instead of x86_64 recompilation)")
        raise ValueError(f"{exe_path}: expected Windows PE32+ (.exe) or Linux ELF64 x86_64 executable (got machine=0x{pe.machine:x})")

    game_root = os.path.dirname(exe_path)
    display, slug = clean_display_name(exe_path)
    plan = ExePlan(exe_path=exe_path, game_root=game_root, display_name=display, slug=slug, is_elf64=elf64_ok)

    # 1. Embedded PCK check
    pck_off, pck_sz = detect_embedded_pck(exe_path)
    if pck_off is not None:
        plan.is_godot = True
        plan.embedded_pck_offset = pck_off
        plan.embedded_pck_size = pck_sz

    # 2. External .pck check
    stem = os.path.splitext(os.path.basename(exe_path))[0]
    cand_pck = os.path.join(game_root, f"{stem}.pck")
    if os.path.isfile(cand_pck):
        plan.is_godot = True
        plan.external_pck = cand_pck
    else:
        for fn in sorted(os.listdir(game_root)):
            if fn.lower().endswith(".pck") and os.path.isfile(os.path.join(game_root, fn)):
                plan.is_godot = True
                plan.external_pck = os.path.join(game_root, fn)
                break

    # 3. Godot C#/.NET directory check (data_*_windows_x86_64/GodotSharp.dll or sibling GodotSharp.dll)
    for entry in sorted(os.listdir(game_root)):
        full = os.path.join(game_root, entry)
        if os.path.isdir(full) and os.path.isfile(os.path.join(full, "GodotSharp.dll")):
            plan.is_godot = True
            plan.dotnet_src_dir = full
            break
    if not plan.dotnet_src_dir and os.path.isfile(os.path.join(game_root, "GodotSharp.dll")):
        plan.is_godot = True
        plan.dotnet_src_dir = game_root

    # 4. Godot signature probe inside PE (handles console/headless or custom-named PCK)
    if not plan.is_godot:
        with open(exe_path, "rb") as f:
            chunk = f.read(min(pe.file_size, 32 * 1024 * 1024))
        if b"Godot Engine" in chunk or b"godot_main" in chunk or b"GodotSharp" in chunk:
            plan.is_godot = True
        m = re.search(rb"Godot Engine v([0-9]+\.[0-9]+(?:\.[0-9]+)?)", chunk)
        if m:
            plan.godot_version = m.group(1).decode("ascii", errors="ignore")
    else:
        with open(exe_path, "rb") as f:
            chunk = f.read(min(pe.file_size, 32 * 1024 * 1024))
        m = re.search(rb"Godot Engine v([0-9]+\.[0-9]+(?:\.[0-9]+)?)", chunk)
        if m:
            plan.godot_version = m.group(1).decode("ascii", errors="ignore")

    # 5. Discover native x86_64 side-by-side guest DLLs (GDExtensions, game logic DLLs)
    scan_dirs = [game_root]
    for sub in ("bin", os.path.join("bin", "win64"), os.path.join("bin", "x64")):
        sd = os.path.join(game_root, sub)
        if os.path.isdir(sd):
            scan_dirs.append(sd)

    seen_dlls: Set[str] = set()
    for d in scan_dirs:
        for fn in sorted(os.listdir(d)):
            if not fn.lower().endswith(".dll"):
                continue
            low = fn.lower()
            if low == "steam_api64.dll":
                plan.needs_steam_dylib = True
            if is_host_shimmed_dll(fn) or low in seen_dlls:
                continue
            full = os.path.join(d, fn)
            if not os.path.isfile(full):
                continue
            dinfo = inspect_pe(full)
            if dinfo.is_pe64 and not dinfo.is_managed_il:
                plan.guest_dlls.append(full)
                seen_dlls.add(low)

    if plan.dotnet_src_dir:
        for fn in os.listdir(plan.dotnet_src_dir):
            if "steamworks" in fn.lower() or fn.lower() == "steam_api64.dll":
                plan.needs_steam_dylib = True

    return plan


def find_dotnet_root() -> Optional[str]:
    candidates = [
        os.environ.get("DOTNET_ROOT", ""),
        "/opt/homebrew/opt/dotnet@9/libexec",
        "/opt/homebrew/opt/dotnet/libexec",
        "/usr/local/share/dotnet",
        os.path.expanduser("~/.dotnet"),
    ]
    for root in candidates:
        if not root or not os.path.isdir(root):
            continue
        fxr = os.path.join(root, "host", "fxr")
        shared = os.path.join(root, "shared", "Microsoft.NETCore.App")
        if os.path.isdir(fxr) and os.path.isdir(shared):
            return root
    return None


def find_dotnet_sdk_major(dotnet_root: str) -> str:
    sdk_dir = os.path.join(dotnet_root, "sdk")
    if os.path.isdir(sdk_dir):
        vers = sorted(d for d in os.listdir(sdk_dir) if d and d[0].isdigit())
        if vers:
            return vers[-1].split(".")[0] + ".0"
    return "9.0"


def patch_il_machine_to_arm64(dll_path: str) -> bool:
    """Patch a pure-IL managed assembly tagged AMD64 (0x8664) -> ARM64 (0xAA64)."""
    info = inspect_pe(dll_path)
    if not (info.is_managed_il and info.machine == IMAGE_FILE_MACHINE_AMD64):
        return False
    with open(dll_path, "r+b") as f:
        f.seek(0x3C)
        pe_off = struct.unpack("<I", f.read(4))[0]
        f.seek(pe_off + 4)
        cur = struct.unpack("<H", f.read(2))[0]
        if cur != IMAGE_FILE_MACHINE_AMD64:
            return False
        f.seek(pe_off + 4)
        f.write(struct.pack("<H", IMAGE_FILE_MACHINE_ARM64))
    return True


def stage_steam_dylib(dst_dir: str) -> None:
    steam_candidates = [
        os.path.expanduser(
            "~/Library/Application Support/Steam/Steam.AppBundle/Steam/Contents/MacOS/"
            "Frameworks/Steam Helper.app/Contents/MacOS/libsteam_api.dylib"
        ),
    ]
    dst_a = os.path.join(dst_dir, "libsteam_api64.dylib")
    dst_b = os.path.join(dst_dir, "steam_api64.dylib")
    for cand in steam_candidates:
        if os.path.isfile(cand):
            shutil.copy2(cand, dst_a)
            shutil.copy2(cand, dst_b)
            return
    # Fallback: compile a clean offline ARM64 Steam stub dylib on the fly.
    with tempfile.TemporaryDirectory(prefix="steam_stub_") as tmp:
        src = os.path.join(tmp, "steam_stub.c")
        with open(src, "w", encoding="utf-8") as f:
            f.write(STEAM_STUB_C)
        subprocess.check_call(
            ["clang", "-O2", "-shared", "-install_name", "@loader_path/libsteam_api64.dylib", src, "-o", dst_a]
        )
        shutil.copy2(dst_a, dst_b)


def reflect_godot_dotnet_abi(godot_sharp_dll: str, work_dir: str, dotnet_root: str) -> Optional[str]:
    """Reflect GodotSharp.dll to emit a game-specific hostfxr_dotnet_gen.inc."""
    dotnet_bin = os.path.join(dotnet_root, "dotnet")
    if not os.path.isfile(dotnet_bin):
        dotnet_bin = shutil.which("dotnet") or ""
    if not dotnet_bin or not os.path.isdir(os.path.join(dotnet_root, "sdk")):
        return None

    h = hashlib.sha256(open(godot_sharp_dll, "rb").read()).hexdigest()[:16]
    inc_dir = os.path.join(work_dir, "inc")
    os.makedirs(inc_dir, exist_ok=True)
    inc_out = os.path.join(inc_dir, "hostfxr_dotnet_gen.inc")
    stamp = os.path.join(inc_dir, f"abi_{h}.json")
    if os.path.isfile(inc_out) and os.path.isfile(stamp):
        return inc_dir

    proj_dir = os.path.join(work_dir, "reflect_godot")
    os.makedirs(proj_dir, exist_ok=True)
    tfm = find_dotnet_sdk_major(dotnet_root)
    with open(os.path.join(proj_dir, "ReflectGodot.csproj"), "w", encoding="utf-8") as f:
        f.write(GODOT_REFLECT_CSPROJ.format(tfm=tfm))
    with open(os.path.join(proj_dir, "Program.cs"), "w", encoding="utf-8") as f:
        f.write(GODOT_REFLECT_CS)

    env = dict(os.environ)
    env["DOTNET_ROOT"] = dotnet_root
    env["DOTNET_CLI_TELEMETRY_OPTOUT"] = "1"
    r = subprocess.run(
        [dotnet_bin, "run", "--project", proj_dir, "-c", "Release", "--", godot_sharp_dll, stamp],
        env=env,
        capture_output=True,
        text=True,
    )
    if r.returncode != 0 or not os.path.isfile(stamp):
        print(
            f"recomp_exe: warning: GodotSharp.dll reflection failed (falling back to built-in ABI): "
            f"{(r.stderr or r.stdout).strip()[:200]}",
            file=sys.stderr,
        )
        return None
    gen_godot_dotnet64.generate(stamp, inc_out)
    print(f"recomp_exe: generated per-game Godot .NET ABI -> {inc_out}")
    return inc_dir


def find_dotnet_runtime_version(dotnet_root: str) -> Tuple[str, Set[str]]:
    shared = os.path.join(dotnet_root, "shared", "Microsoft.NETCore.App")
    vers = sorted(
        (d for d in os.listdir(shared) if d and d[0].isdigit() and os.path.isdir(os.path.join(shared, d))),
        key=lambda v: [int(x) for x in re.findall(r"\d+", v)],
    )
    if not vers:
        return "9.0.0", set()
    ver = vers[-1]
    vdir = os.path.join(shared, ver)
    bcl = {fn.lower() for fn in os.listdir(vdir) if fn.lower().endswith(".dll")}
    return ver, bcl


def prepare_godot_dotnet(plan: ExePlan, work_dir: str) -> Tuple[Optional[str], Optional[str], Optional[str]]:
    """Stage ARM64 managed assemblies + runtimeconfig and generate per-game ABI inc.

    Returns (dotnet_stage_dir, dotnet_root, extra_inc_dir).
    """
    if not plan.dotnet_src_dir:
        return None, None, None
    dotnet_root = find_dotnet_root()
    if not dotnet_root:
        raise RuntimeError(
            "Godot C#/.NET game detected, but ARM64 .NET runtime was not found. "
            "Install it via: brew install dotnet@9"
        )

    rt_ver, bcl_dlls = find_dotnet_runtime_version(dotnet_root)
    dst = os.path.join(work_dir, "dotnet_arm64")
    if os.path.exists(dst):
        shutil.rmtree(dst)
    os.makedirs(dst, exist_ok=True)
    patched = []
    for fn in sorted(os.listdir(plan.dotnet_src_dir)):
        src = os.path.join(plan.dotnet_src_dir, fn)
        if not os.path.isfile(src):
            continue
        low = fn.lower()
        if low.endswith(".dll"):
            # Skip Windows self-contained BCL DLLs so native macOS ARM64 Microsoft.NETCore.App provides them.
            if low in bcl_dlls or low.startswith(("system.", "microsoft.")) and low != "microsoft.extensions.logging.abstractions.dll":
                continue
            info = inspect_pe(src)
            if not info.is_managed_il:
                continue  # skip Windows x64 native hostfxr.dll / coreclr.dll / etc.
            out_f = os.path.join(dst, fn)
            shutil.copy2(src, out_f)
            if patch_il_machine_to_arm64(out_f):
                patched.append(fn)
        elif low.endswith(".runtimeconfig.json") or low.endswith(".deps.json"):
            stem = fn[: -len(".runtimeconfig.json")] if low.endswith(".runtimeconfig.json") else fn[: -len(".deps.json")]
            out_f = os.path.join(dst, f"{stem}.runtimeconfig.json")
            tfm = "net" + ".".join(rt_ver.split(".")[:2])
            cfg = {
                "runtimeOptions": {
                    "tfm": tfm,
                    "rollForward": "LatestMajor",
                    "framework": {"name": "Microsoft.NETCore.App", "version": rt_ver},
                }
            }
            with open(out_f, "w", encoding="utf-8") as f:
                json.dump(cfg, f, indent=2)
        elif low.endswith(".pdb"):
            shutil.copy2(src, os.path.join(dst, fn))

    if patched:
        print(f"recomp_exe: patched x64 pure-IL assemblies to ARM64: {', '.join(patched)}")
    if plan.needs_steam_dylib:
        stage_steam_dylib(dst)

    gs_dll = os.path.join(dst, "GodotSharp.dll")
    extra_inc = reflect_godot_dotnet_abi(gs_dll, work_dir, dotnet_root) if os.path.isfile(gs_dll) else None
    return dst, dotnet_root, extra_inc


def extract_exe_icon(exe_path: str, work_dir: str) -> Optional[str]:
    """Extract the highest-resolution RT_ICON from a PE32+ executable into AppIcon.icns."""
    try:
        with open(exe_path, "rb") as f:
            raw = f.read()
        if len(raw) < 0x100 or raw[:2] != b"MZ":
            return None
        pe_off = struct.unpack_from("<I", raw, 0x3C)[0]
        if raw[pe_off : pe_off + 4] != b"PE\x00\x00":
            return None
        _mach, nsec, _ts, _sym, _nsym, opt_sz, _ch = struct.unpack_from("<HHIIIHH", raw, pe_off + 4)
        opt_off = pe_off + 24
        magic = struct.unpack_from("<H", raw, opt_off)[0]
        dd_off = opt_off + (112 if magic == 0x20B else 96)
        rsrc_rva, rsrc_sz = struct.unpack_from("<II", raw, dd_off + 2 * 8)
        if not rsrc_rva or not rsrc_sz:
            return None

        sections = []
        sec_off = opt_off + opt_sz
        for i in range(nsec):
            _, vsize, vaddr, raw_sz, raw_ptr, _, _, _, _, _ = struct.unpack_from(
                "<8sIIIIIIHHI", raw, sec_off + i * 40
            )
            sections.append((vaddr, max(vsize, raw_sz), raw_ptr, raw_sz))

        def rva_to_off(rva: int) -> Optional[int]:
            for vaddr, span, raw_ptr, raw_sz in sections:
                if vaddr <= rva < vaddr + span:
                    d = rva - vaddr
                    return (raw_ptr + d) if d < raw_sz else None
            return None

        rsrc_base = rva_to_off(rsrc_rva)
        if rsrc_base is None:
            return None

        def read_dir(off: int) -> List[Tuple[int, int]]:
            if off + 16 > len(raw):
                return []
            _, _, _, _, n_named, n_id = struct.unpack_from("<IIHHHH", raw, off)
            entries = []
            for i in range(n_named + n_id):
                eoff = off + 16 + i * 8
                if eoff + 8 > len(raw):
                    break
                name_id, data_off = struct.unpack_from("<II", raw, eoff)
                entries.append((name_id, data_off))
            return entries

        icons: List[bytes] = []
        for tid, toff in read_dir(rsrc_base):
            if tid != 3 or not (toff & 0x80000000):  # RT_ICON = 3
                continue
            for _iid, ioff in read_dir(rsrc_base + (toff & 0x7FFFFFFF)):
                if not (ioff & 0x80000000):
                    continue
                for _lid, loff in read_dir(rsrc_base + (ioff & 0x7FFFFFFF)):
                    if loff & 0x80000000:
                        continue
                    de = rsrc_base + loff
                    if de + 16 > len(raw):
                        continue
                    drva, dsz, _, _ = struct.unpack_from("<IIII", raw, de)
                    doff = rva_to_off(drva)
                    if doff is not None and doff + dsz <= len(raw) and dsz >= 40:
                        icons.append(raw[doff : doff + dsz])

        if not icons:
            return None

        # Prefer PNG-encoded 256x256 icon, otherwise wrap largest DIB icon in a 1-entry .ico.
        png_icons = [b for b in icons if b[:8] == b"\x89PNG\r\n\x1a\n"]
        icon_src = os.path.join(work_dir, "icon_src.png")
        if png_icons:
            best = max(png_icons, key=len)
            with open(icon_src, "wb") as f:
                f.write(best)
        else:
            best = max(icons, key=len)
            w = struct.unpack_from("<i", best, 4)[0]
            h = abs(struct.unpack_from("<i", best, 8)[0]) // 2
            bpp = struct.unpack_from("<H", best, 14)[0]
            ico_path = os.path.join(work_dir, "icon_src.ico")
            hdr = struct.pack("<HHH", 0, 1, 1)
            entry = struct.pack("<BBBBHHII", w & 0xFF, h & 0xFF, 0, 0, 1, bpp, len(best), 22)
            with open(ico_path, "wb") as f:
                f.write(hdr + entry + best)
            subprocess.check_call(["sips", "-s", "format", "png", ico_path, "--out", icon_src],
                                  stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

        iconset = os.path.join(work_dir, "AppIcon.iconset")
        if os.path.exists(iconset):
            shutil.rmtree(iconset)
        os.makedirs(iconset, exist_ok=True)
        for sz in (16, 32, 64, 128, 256, 512):
            for scale in (1, 2):
                px = sz * scale
                if px > 1024:
                    continue
                suf = f"@{scale}x" if scale > 1 else ""
                out_png = os.path.join(iconset, f"icon_{sz}x{sz}{suf}.png")
                subprocess.check_call(
                    ["sips", "-z", str(px), str(px), icon_src, "--out", out_png],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                )
        icns = os.path.join(work_dir, "AppIcon.icns")
        subprocess.check_call(["iconutil", "-c", "icns", iconset, "-o", icns],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        return icns if os.path.isfile(icns) else None
    except Exception:
        return None


def stage_game_dir(plan: ExePlan, work_dir: str) -> str:
    """Create a lean staging directory for .app/.dmg bundling (avoids shipping unused 100MB+ Windows EXEs)."""
    stage = os.path.join(work_dir, "game_stage")
    if os.path.exists(stage):
        shutil.rmtree(stage)
    os.makedirs(stage, exist_ok=True)

    exe_name = os.path.basename(plan.exe_path)
    exe_stem = os.path.splitext(exe_name)[0]

    skip: Set[str] = set()
    # Guard against infinite recursion if work_dir lives inside game_root.
    real_root = os.path.realpath(plan.game_root)
    real_work = os.path.realpath(work_dir)
    if real_work.startswith(real_root + os.sep):
        skip.add(os.path.normpath(os.path.relpath(real_work, real_root)))

    if plan.is_godot:
        skip.add(exe_name)
        if plan.dotnet_src_dir and os.path.dirname(plan.dotnet_src_dir) == plan.game_root:
            skip.add(os.path.basename(plan.dotnet_src_dir))
        for gdll in plan.guest_dlls:
            try:
                skip.add(os.path.relpath(gdll, plan.game_root))
            except ValueError:
                pass
        package_macos_app.clone_tree_deref(plan.game_root, stage, skip)

        # Create 0-byte .exe placeholder so GetModuleFileNameW / FileAccess::exists probes succeed.
        open(os.path.join(stage, exe_name), "wb").close()

        # If PCK was embedded inside the Windows .exe, extract it as <exe_stem>.pck.
        if plan.embedded_pck_offset is not None and plan.embedded_pck_size > 0:
            pck_dst = os.path.join(stage, f"{exe_stem}.pck")
            if not os.path.exists(pck_dst):
                with open(plan.exe_path, "rb") as src_f, open(pck_dst, "wb") as dst_f:
                    src_f.seek(plan.embedded_pck_offset)
                    rem = plan.embedded_pck_size
                    while rem > 0:
                        buf = src_f.read(min(rem, 4 * 1024 * 1024))
                        if not buf:
                            break
                        dst_f.write(buf)
                        rem -= len(buf)
                print(
                    f"recomp_exe: extracted embedded Godot PCK ({plan.embedded_pck_size // (1024 * 1024)} MiB) -> {pck_dst}"
                )

        # Keep tiny placeholders in data_*_windows_x86_64/ for Godot .NET presence checks.
        if plan.dotnet_src_dir and os.path.dirname(plan.dotnet_src_dir) == plan.game_root:
            drel = os.path.basename(plan.dotnet_src_dir)
            dstage = os.path.join(stage, drel)
            os.makedirs(dstage, exist_ok=True)
            open(os.path.join(dstage, "hostfxr.dll"), "wb").close()
            for fn in os.listdir(plan.dotnet_src_dir):
                for suf in (".runtimeconfig.json", ".deps.json"):
                    if fn.endswith(suf):
                        base_dll = fn[: -len(suf)] + ".dll"
                        open(os.path.join(dstage, base_dll), "wb").close()
        return stage

    # General Windows .exe: clone the whole game directory so embedded resources / sibling files stay accessible.
    package_macos_app.clone_tree_deref(plan.game_root, stage, skip)
    return stage


def choose_build_params(pe_paths: List[str], shards: int, opt: str) -> Tuple[int, str]:
    total_mb = sum(os.path.getsize(p) for p in pe_paths) / (1024 * 1024)
    if shards <= 0:
        if total_mb >= 40:
            shards = 64
        elif total_mb >= 10:
            shards = 24
        else:
            shards = 8
    if not opt:
        opt = "-O1" if total_mb >= 15 else "-O2"
    return shards, opt


def write_run_script(work_dir: str, out_bin: str, game_dir: str, dotnet_dir: Optional[str], dotnet_root: Optional[str]) -> str:
    sh_path = os.path.join(work_dir, "run.sh")
    lines = [
        "#!/usr/bin/env bash",
        "set -euo pipefail",
        f'export ELF64_WIN_ROOT="{game_dir}"',
        f'export ELF64_IMG_DIR="{os.path.join(work_dir, "prep")}"',
    ]
    if dotnet_dir:
        lines.append(f'export ELF64_DOTNET_DIR="{dotnet_dir}"')
        lines.append(f'export DYLD_FALLBACK_LIBRARY_PATH="{dotnet_dir}:/opt/homebrew/lib"')
    if dotnet_root:
        lines.append(f'export DOTNET_ROOT="{dotnet_root}"')
    lines.append(f'cd "{game_dir}"')
    lines.append(f'exec "{out_bin}" "$@"')
    with open(sh_path, "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    os.chmod(sh_path, 0o755)
    return sh_path


def run_remote_mac_build(plan: ExePlan, args: argparse.Namespace) -> int:
    """Upload the target game directory to a remote macOS host over SSH, build the .dmg, and pull it back."""
    remote = args.remote_mac
    remote_dir = f"~/x64-mac-recomp-remote/{plan.slug}"
    remote_repo = args.remote_repo or "~/x64-mac-recomp"
    exe_rel = os.path.basename(plan.exe_path)
    safe_name = re.sub(r"[:/\\]+", "", plan.display_name).strip() or plan.slug
    local_dmg = os.path.abspath(args.dmg or f"{safe_name}.dmg")
    remote_dmg = f"{remote_dir}/{safe_name}.dmg"

    print(f"recomp_exe: syncing {plan.game_root} -> {remote}:{remote_dir}/game")
    subprocess.check_call(["ssh", remote, f"mkdir -p {remote_dir}/game"])
    if shutil.which("rsync"):
        subprocess.check_call(["rsync", "-az", "--info=progress2", f"{plan.game_root}/", f"{remote}:{remote_dir}/game/"])
    else:
        subprocess.check_call(["scp", "-r", plan.game_root, f"{remote}:{remote_dir}/game"])

    name_flag = f"--name {shlex.quote(plan.display_name)}" if args.name else ""
    remote_cmd = (
        f"cd {remote_repo} && python3 tools/recomp_exe.py "
        f"{remote_dir}/game/{shlex.quote(exe_rel)} -w {remote_dir}/work "
        f"--dmg {shlex.quote(remote_dmg)} {name_flag}"
    )
    print(f"recomp_exe: building .dmg remotely on {remote}...")
    subprocess.check_call(["ssh", remote, remote_cmd])
    os.makedirs(os.path.dirname(local_dmg), exist_ok=True)
    print(f"recomp_exe: downloading {remote}:{remote_dmg} -> {local_dmg}")
    subprocess.check_call(["scp", f"{remote}:{remote_dmg}", local_dmg])
    print(f"recomp_exe: remote .dmg ready -> {local_dmg}")
    return 0


def run_prepare_only(plan: ExePlan, pe_paths: List[str], work_dir: str, shards: int, opt: str) -> int:
    """Cross-platform Stage 1 (works on Windows, Linux, and macOS): prep + lift C + stage game + macOS finish script."""
    prep_dir = os.path.join(work_dir, "prep")
    lift_dir = os.path.join(work_dir, "lifted")
    os.makedirs(prep_dir, exist_ok=True)
    os.makedirs(lift_dir, exist_ok=True)
    if plan.is_elf64:
        elfprep64.prepare_modules(pe_paths, prep_dir)
    else:
        peprep64.prepare_pe_modules(pe_paths, prep_dir)
    lifted = lift64.lift_layout(os.path.join(prep_dir, "layout.json"), lift_dir, shards=shards, strict=False)
    with open(os.path.join(lift_dir, "shards.json"), "w", encoding="utf-8") as f:
        json.dump({"manifest": lifted["manifest"], "shards": lifted["shards"]}, f)
    staged_game = stage_game_dir(plan, work_dir)
    safe_name = re.sub(r"[:/\\]+", "", plan.display_name).strip() or plan.slug
    finish_sh = os.path.join(work_dir, "finish_dmg_on_macos.sh")
    with open(finish_sh, "w", encoding="utf-8") as f:
        f.write(
            "#!/usr/bin/env bash\nset -euo pipefail\n"
            "# Copy this work directory onto any Apple Silicon Mac inside x64-mac-recomp and run:\n"
            'DIR="$(cd "$(dirname "$0")" && pwd)"\n'
            f'REPO="${{1:-$(dirname "$(dirname "$DIR")")}}"\n'
            f'python3 "$REPO/tools/build64.py" --relink -w "$DIR" -o "$DIR/{plan.slug}_recomp" --opt={opt}\n'
            f'python3 "$REPO/tools/package_macos_app.py" --app "$DIR/{safe_name}.app" '
            f'--binary "$DIR/{plan.slug}_recomp" --prep-dir "$DIR/prep" '
            f'--game-root "$DIR/game_stage" --name "{plan.display_name}" --dmg "$DIR/{safe_name}.dmg"\n'
        )
    os.chmod(finish_sh, 0o755)
    print(f"recomp_exe: portable lifted kit ready in {work_dir}")
    print(f"recomp_exe:   - lifted C shards : {lift_dir} ({len(lifted['shards'])} shards, {lifted['funcs']} funcs)")
    print(f"recomp_exe:   - staged game     : {staged_game}")
    print(f"recomp_exe:   - macOS finisher  : {finish_sh}")
    return 0


def run_pipeline(args: argparse.Namespace) -> int:
    plan = analyze_exe(args.exe)
    if args.name:
        plan.display_name = args.name
        plan.slug = re.sub(r"[^a-zA-Z0-9]+", "_", args.name).strip("_").lower() or plan.slug

    kind = "Godot" if plan.is_godot else ("Linux ELF64" if plan.is_elf64 else "Windows PE64")
    if plan.godot_version:
        kind += f" v{plan.godot_version}"
    if plan.dotnet_src_dir:
        kind += " (C#/.NET)"
    elif plan.is_godot:
        kind += " (GDScript)"
    if plan.embedded_pck_offset is not None:
        kind += f" [embedded PCK: {plan.embedded_pck_size // (1024 * 1024)} MiB]"
    elif plan.external_pck:
        kind += f" [external PCK: {os.path.basename(plan.external_pck)}]"

    print(f"recomp_exe: {plan.display_name} — {kind}")
    print(f"recomp_exe: main={plan.exe_path} (+{len(plan.guest_dlls)} native guest DLL(s))")

    pe_paths = [plan.exe_path] + plan.guest_dlls

    if args.audit:
        rep = audit_pe64.audit_target(plan.exe_path, lift_audit=args.lift_audit)
        covered = rep["total_imports"] - rep["missing_imports"]
        print(
            f"recomp_exe audit: {rep['total_imports']} host import(s) "
            f"({covered} covered, {rep['missing_imports']} missing)"
        )
        for dll, syms in sorted(rep["missing_by_dll"].items(), key=lambda kv: -len(kv[1])):
            preview = ", ".join(syms[:10]) + (f", ... (+{len(syms) - 10})" if len(syms) > 10 else "")
            print(f"  {dll:30s} ({len(syms):3d}): {preview}")
        if args.lift_audit:
            print(f"Lifted functions: {rep['total_funcs']}")
            for mnem, cnt in rep["unimpl_mnemonics"]:
                print(f"  {mnem:16s} {cnt}")
        return 0

    if args.remote_mac:
        return run_remote_mac_build(plan, args)

    work_dir = os.path.abspath(args.work_dir or os.path.join(REPO_ROOT, "build", plan.slug))
    os.makedirs(work_dir, exist_ok=True)
    shards, opt = choose_build_params(pe_paths, args.shards, args.opt)

    if args.prepare_only:
        return run_prepare_only(plan, pe_paths, work_dir, shards, opt)

    if sys.platform != "darwin":
        print(
            "recomp_exe: native Apple Silicon .app/.dmg linking requires macOS frameworks (Metal/Cocoa/hdiutil).\n"
            "  From Windows/Linux, use one of these Cross-OS options:\n"
            "    1. Remote Mac over SSH : python3 tools/recomp_exe.py <exe> --remote-mac user@mac-host\n"
            "    2. Portable lift kit   : python3 tools/recomp_exe.py <exe> --prepare-only\n"
            "    3. GitHub Actions CI   : gh workflow run build-dmg.yml -f archive_url=<URL>",
            file=sys.stderr,
        )
        return 2

    # 1. Prepare Godot .NET (if C# game)
    dotnet_dir, dotnet_root, extra_inc_dir = prepare_godot_dotnet(plan, work_dir)

    # 2. Static recompile (.exe/ELF64 + native guest DLLs -> native ARM64 Mach-O)
    out_bin = os.path.join(work_dir, f"{plan.slug}_recomp")
    print(f"recomp_exe: compiling with shards={shards} opt={opt} work_dir={work_dir}")
    build64.build_elf64(
        pe_paths,
        work_dir,
        out_bin,
        shards=shards,
        jobs=args.jobs,
        opt=opt,
        strict=args.strict,
        relink=args.relink,
        extra_inc_dir=extra_inc_dir,
    )

    # 3. Stage game files & extract .exe icon
    staged_game = stage_game_dir(plan, work_dir)
    icon_icns = args.icon or extract_exe_icon(plan.exe_path, work_dir)
    run_sh = write_run_script(work_dir, out_bin, staged_game, dotnet_dir, dotnet_root)
    print(f"recomp_exe: native binary -> {out_bin}")
    print(f"recomp_exe: run script    -> {run_sh}")

    # 4. Package standalone .app + .dmg (default unless --no-dmg and no --app)
    want_dmg = not args.no_dmg
    want_app = bool(args.app) or want_dmg
    if want_app:
        safe_app_name = re.sub(r"[:/\\]+", "", plan.display_name).strip() or plan.slug
        app_path = os.path.abspath(args.app) if args.app else os.path.join(work_dir, f"{safe_app_name}.app")
        dmg_path = (
            os.path.abspath(args.dmg)
            if args.dmg
            else (os.path.abspath(f"{safe_app_name}.dmg") if want_dmg else None)
        )
        bundle_id = args.bundle_id or f"com.elf64recomp.{re.sub(r'[^a-z0-9]', '', plan.slug) or 'app'}"
        package_macos_app.package_app(
            app_path=app_path,
            binary=out_bin,
            prep_dir=os.path.join(work_dir, "prep"),
            game_root=staged_game,
            name=plan.display_name,
            bundle_id=bundle_id,
            icon=icon_icns,
            default_args=args.arg or [],
            dotnet_dir=dotnet_dir,
            dotnet_runtime=dotnet_root if dotnet_dir else None,
            dmg_path=dmg_path,
        )

    if args.run:
        print(f"recomp_exe: launching {run_sh}")
        return subprocess.call([run_sh])
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Recompile any Windows x86_64 .exe (Godot 3/4 GDScript/C# or general Win64) into a native Apple Silicon .app + .dmg."
    )
    ap.add_argument("exe", help="Path to the Windows x86_64 .exe file")
    ap.add_argument("--name", help="Display name for the macOS .app / .dmg (default: derived from .exe)")
    ap.add_argument("--bundle-id", help="macOS CFBundleIdentifier")
    ap.add_argument("--work-dir", "-w", help="Build cache/working directory (default: build/<slug>)")
    ap.add_argument("--app", help="Output .app bundle path (e.g. '/Applications/My Game.app')")
    ap.add_argument("--dmg", help="Output .dmg path (default: ./<Name>.dmg)")
    ap.add_argument("--no-dmg", action="store_true", help="Skip creating .dmg (build binary / .app only)")
    ap.add_argument("--icon", help="Optional custom .icns icon (default: auto-extracted from .exe)")
    ap.add_argument("--arg", action="append", help="Default launch argument baked into .app (repeatable)")
    ap.add_argument("--shards", type=int, default=0, help="Lifted C shard count (0 = auto)")
    ap.add_argument("--opt", default="", help="Clang opt level for lifted code (default: auto -O1/-O2)")
    ap.add_argument("-j", "--jobs", type=int, default=0, help="Parallel clang jobs")
    ap.add_argument("--relink", action="store_true", help="Reuse cached lifted C shards and relink runtime only")
    ap.add_argument("--strict", action="store_true", help="Fail on any unimplemented x86_64 instruction")
    ap.add_argument("--audit", action="store_true", help="Inspect .exe, Godot/DLL detection, and missing imports without building")
    ap.add_argument("--lift-audit", action="store_true", help="With --audit, also check unimplemented x86_64 instructions")
    ap.add_argument("--prepare-only", action="store_true", help="Cross-OS (Win/Linux/Mac): prep + lift C shards + stage game + macOS finish script")
    ap.add_argument("--remote-mac", help="Cross-OS (Win/Linux): SSH target (user@mac-host) to build and fetch the .dmg")
    ap.add_argument("--remote-repo", help="Path to x64-mac-recomp on --remote-mac (default: ~/x64-mac-recomp)")
    ap.add_argument("--run", action="store_true", help="Launch the recompiled app after building")
    return run_pipeline(ap.parse_args())


if __name__ == "__main__":
    raise SystemExit(main())
