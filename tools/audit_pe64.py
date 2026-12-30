#!/usr/bin/env python3
"""Audit a real Windows x64 game directory (e.g. Portal: Revolution bin/win64).

Runs peprep64 across the game's .exe + .dll graph, compares every unresolved
host DLL import against the shims registered in runtime/*.c/*.m, and optionally
dry-run lifts all modules to rank missing x86_64 instructions by frequency.
"""

from __future__ import annotations

import argparse
import collections
import json
import math
import os
import re
import struct
import sys
import tempfile
from typing import Dict, List, Set, Tuple

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOLS_DIR = os.path.join(REPO_ROOT, "tools")
RUNTIME_DIR = os.path.join(REPO_ROOT, "runtime")

sys.path.insert(0, TOOLS_DIR)
import lift64  # noqa: E402
import peprep64  # noqa: E402
import prep32  # noqa: E402


def collect_implemented_shims() -> Set[str]:
    shims: Set[str] = set()
    pat = re.compile(r'(?:REG|rt_register_shim)\(\s*"([^"]+)"')
    pat_tbl = re.compile(r'\{\s*LIB_[A-Z0-9_]+\s*,\s*"([^"]+)"')
    pat_gl = re.compile(r'\{\s*"(gl[A-Z]\w*)"\s*,\s*sh_gl')
    pat_vk = re.compile(r'\{\s*"(vk[A-Z]\w*)"\s*,\s*vk_tramp_')
    for fn in os.listdir(RUNTIME_DIR):
        if fn in ("libc64.c", "sdl2_64.c"):
            continue
        if fn.endswith((".c", ".m", ".inc")):
            with open(os.path.join(RUNTIME_DIR, fn)) as f:
                txt = f.read()
                shims.update(pat.findall(txt))
                shims.update(pat_tbl.findall(txt))
                shims.update(pat_gl.findall(txt))
                shims.update(pat_vk.findall(txt))
    return shims


def collect_pe_files(target: str, main_exe: str | None = None) -> List[str]:
    if os.path.isfile(target):
        return [os.path.abspath(target)]
    import recomp_exe
    exes, dlls = [], []
    for name in sorted(os.listdir(target)):
        full = os.path.join(target, name)
        if not os.path.isfile(full):
            continue
        low = name.lower()
        if low.endswith(".exe"):
            exes.append(full)
        elif low.endswith(".dll"):
            dlls.append(full)
    if main_exe:
        exes = [p for p in exes if os.path.basename(p).lower() == main_exe.lower()] + [
            p for p in exes if os.path.basename(p).lower() != main_exe.lower()
        ]
    main = exes[0] if exes else None
    main_info = recomp_exe.inspect_pe(main) if main else None
    ref_pe32: bool | None = main_info.is_pe32 if (main_info and (main_info.is_pe32 or main_info.is_pe64)) else None
    filtered_dlls = []
    for p in dlls:
        if recomp_exe.is_host_shimmed_dll(os.path.basename(p)):
            continue
        dinfo = recomp_exe.inspect_pe(p)
        if dinfo.is_managed_il or not (dinfo.is_pe32 or dinfo.is_pe64):
            continue
        if ref_pe32 is None:
            ref_pe32 = dinfo.is_pe32
        elif dinfo.is_pe32 != ref_pe32:
            continue
        filtered_dlls.append(p)
    ordered = ([main] if main else []) + filtered_dlls
    if not ordered:
        raise FileNotFoundError(f"no .exe/.dll found in {target}")
    return ordered


def audit_target(target: str | List[str], main_exe: str | None = None, lift_audit: bool = False) -> dict:
    pes = [os.path.abspath(p) for p in target] if isinstance(target, (list, tuple)) else collect_pe_files(target, main_exe=main_exe)
    impl_shims = collect_implemented_shims()

    with tempfile.TemporaryDirectory(prefix="pe64_audit_") as tmp:
        is_pe32 = prep32.detect_binary_kind(pes[0]) == "pe32"
        if is_pe32:
            layout = prep32.prepare_pe32_modules(pes, tmp)
        else:
            layout = peprep64.prepare_pe_modules(pes, tmp)
        by_dll = collections.defaultdict(list)
        missing_by_dll = collections.defaultdict(list)
        for imp in layout["imports"]:
            dll = imp.get("dll") or "?"
            sym = imp["name"]
            by_dll[dll].append(sym)
            if sym not in impl_shims and f"{dll}!{sym}" not in impl_shims and not sym.startswith("EOS_"):
                missing_by_dll[dll].append(sym)

        unimpl_counts = collections.Counter()
        total_funcs = 0
        if lift_audit:
            res = lift64.lift_layout(os.path.join(tmp, "layout.json"), os.path.join(tmp, "lift"), shards=4, strict=False)
            total_funcs = res["funcs"]
            for item in res["unimpl"]:
                if hasattr(item, "mnemonic"):
                    mnem = item.mnemonic.lower()
                else:
                    insn_txt = item.split(":", 1)[1].strip() if ":" in item else item
                    mnem = insn_txt.split(None, 1)[0].lower() if insn_txt else "?"
                unimpl_counts[mnem] += 1

        return {
            "format": "PE32" if is_pe32 else "PE64",
            "modules": len(layout["modules"]),
            "total_imports": len(layout["imports"]),
            "missing_imports": sum(len(v) for v in missing_by_dll.values()),
            "by_dll": {k: sorted(v) for k, v in sorted(by_dll.items())},
            "missing_by_dll": {k: sorted(v) for k, v in sorted(missing_by_dll.items())},
            "total_funcs": total_funcs,
            "unimpl_mnemonics": unimpl_counts.most_common(30),
        }


def _shannon_entropy(data: bytes) -> float:
    if not data:
        return 0.0
    counts = [0] * 256
    for b in data:
        counts[b] += 1
    n = float(len(data))
    ent = 0.0
    for c in counts:
        if c:
            p = c / n
            ent -= p * math.log2(p)
    return ent


def _inspect_pe_headers(path: str) -> Dict[str, object]:
    """Read PE sections, entry RVA, subsystem, and export/string markers without executing anything."""
    info: Dict[str, object] = {
        "is_pe": False, "subsystem": 0, "entry_rva": 0,
        "sections": [], "exports_vst2": False, "has_denuvo_str": False,
    }
    try:
        with open(path, "rb") as f:
            raw = f.read()
    except OSError:
        return info
    if len(raw) < 0x40 or raw[:2] != b"MZ":
        return info
    pe_off = struct.unpack_from("<I", raw, 0x3C)[0]
    if pe_off + 24 > len(raw) or raw[pe_off : pe_off + 4] != b"PE\x00\x00":
        return info
    info["is_pe"] = True
    _mach, nsec, _ts, _psym, _nsym, opt_sz, _chars = struct.unpack_from("<HHIIIHH", raw, pe_off + 4)
    opt_off = pe_off + 24
    if opt_off + 96 <= len(raw):
        opt_magic = struct.unpack_from("<H", raw, opt_off)[0]
        entry_rva = struct.unpack_from("<I", raw, opt_off + 16)[0]
        subsystem = struct.unpack_from("<H", raw, opt_off + 68)[0] if opt_magic in (0x10B, 0x20B) else 0
        info["entry_rva"] = entry_rva
        info["subsystem"] = subsystem
    sec_off = opt_off + opt_sz
    secs = []
    for i in range(nsec):
        so = sec_off + i * 40
        if so + 40 > len(raw):
            break
        sname = raw[so : so + 8].split(b"\x00", 1)[0].decode("ascii", errors="replace")
        vsize, va, rsize, rptr, _, _, _, _, schars = struct.unpack_from("<IIIIIIHHI", raw, so + 8)
        sample = raw[rptr : min(rptr + rsize, rptr + 262144, len(raw))] if rsize > 0 else b""
        ent = _shannon_entropy(sample) if sample else 0.0
        secs.append({"name": sname, "va": va, "vsize": vsize, "rsize": rsize, "chars": schars, "entropy": round(ent, 2)})
    info["sections"] = secs
    info["exports_vst2"] = (b"VSTPluginMain" in raw)
    info["has_denuvo_str"] = (b".denuvo" in raw)
    return info


def preflight_scan(target: str) -> dict:
    """Static pre-flight compatibility audit: DRM, kernel anti-cheat, packers, drivers, and engine."""
    target = os.path.abspath(target)
    is_dir = os.path.isdir(target)
    root_dir = target if is_dir else os.path.dirname(target)
    main_file = target if os.path.isfile(target) else None

    blockers: List[dict] = []
    warnings: List[dict] = []
    engines: List[str] = []
    kind = "unknown"

    # Scan directory entries (up to depth 2) for anti-cheat, engine, and runtime markers;
    # for a single file, avoid walking the parent dir for unrelated sibling anti-cheat files.
    found_files: List[str] = []
    if is_dir:
        for dirpath, dirnames, filenames in os.walk(root_dir):
            rel = os.path.relpath(dirpath, root_dir)
            depth = 0 if rel == "." else rel.count(os.sep) + 1
            if depth > 2:
                dirnames[:] = []
                continue
            for fn in filenames:
                found_files.append(os.path.join(dirpath, fn))

    low_names = {os.path.basename(p).lower(): p for p in found_files}
    engine_names = (
        set(low_names)
        if is_dir
        else (
            {fn.lower() for fn in os.listdir(root_dir) if os.path.isfile(os.path.join(root_dir, fn))}
            if os.path.isdir(root_dir)
            else set()
        )
    )
    if main_file is None:
        try:
            pes = collect_pe_files(root_dir)
            main_file = pes[0]
        except FileNotFoundError:
            main_file = None

    if main_file and os.path.isfile(main_file):
        kind = prep32.detect_binary_kind(main_file)
        pe = _inspect_pe_headers(main_file)
        if pe["is_pe"]:
            if main_file.lower().endswith(".img"):
                blockers.append({
                    "code": "INTERNAL_IMG",
                    "title": "Internal memory image (.img)",
                    "detail": "Drop the original .exe or game folder instead of an internal prep .img file.",
                })
            if pe["subsystem"] == 1 or main_file.lower().endswith(".sys"):
                blockers.append({
                    "code": "KERNEL_DRIVER",
                    "title": "Windows kernel-mode driver (.sys)",
                    "detail": "Kernel drivers require Windows NT kernel APIs (ntoskrnl.exe) and cannot run as user-space macOS apps.",
                })
            entry_rva = int(pe["entry_rva"])
            for sec in pe["sections"]:
                sn = sec["name"]
                sn_low = sn.lower()
                in_sec = (sec["va"] <= entry_rva < sec["va"] + max(sec["vsize"], sec["rsize"]))
                if sn_low == ".bind":
                    blockers.append({
                        "code": "DRM_STEAMSTUB",
                        "title": "SteamStub DRM (.bind encrypted wrapper)",
                        "detail": "Executable is wrapped in Valve SteamStub DRM (.bind section"
                                  + (", entry point inside .bind" if in_sec else "")
                                  + "). Encrypted DRM executables are not supported.",
                    })
                elif sn_low in (".denuvo", ".arch"):
                    blockers.append({
                        "code": "DRM_DENUVO",
                        "title": "Denuvo Anti-Tamper DRM",
                        "detail": f"Detected Denuvo protected section '{sn}'. Protected binaries cannot be statically lifted.",
                    })
                elif sn_low in ("upx0", "upx1", "upx2"):
                    warnings.append({
                        "code": "PACKER_UPX",
                        "title": "UPX packed executable",
                        "detail": f"Section '{sn}' indicates UPX compression. Unpack with `upx -d` before recompiling.",
                    })
                elif sn_low.startswith(".vmp") or sn_low in (".themida", ".enigma1", ".enigma2"):
                    blockers.append({
                        "code": "PROTECTOR_VM",
                        "title": f"Virtualized/obfuscated executable ({sn})",
                        "detail": f"Section '{sn}' indicates VMProtect/Themida/Enigma protection that blocks static lifting.",
                    })
                elif (sec["chars"] & 0x20000000) and sec["entropy"] >= 7.5 and sec["rsize"] >= 65536:
                    warnings.append({
                        "code": "HIGH_ENTROPY_CODE",
                        "title": f"High-entropy code section '{sn}' ({sec['entropy']} bits/byte)",
                        "detail": "Executable section looks compressed or encrypted, which may prevent static lifting.",
                    })
            if pe["has_denuvo_str"] and not any(b["code"] == "DRM_DENUVO" for b in blockers):
                blockers.append({
                    "code": "DRM_DENUVO",
                    "title": "Denuvo Anti-Tamper marker detected",
                    "detail": "Binary contains Denuvo Anti-Tamper markers and cannot be statically lifted.",
                })
            if pe["exports_vst2"]:
                engines.append("VST2 Audio Plugin")

    # Anti-cheat detection across the game directory
    has_eos_sdk = "eossdk-win64-shipping.dll" in low_names
    eos_ac_hits = [os.path.basename(p) for nm, p in low_names.items() if "easyanticheat_eos" in nm]
    if eos_ac_hits and has_eos_sdk:
        warnings.append({
            "code": "ANTICHEAT_EOS_MAC",
            "title": "EOS Easy Anti-Cheat (native macOS ARM64 bridge)",
            "detail": (
                f"Detected EOS Anti-Cheat ({', '.join(sorted(eos_ac_hits)[:4])}). "
                "Calls are bridged dynamically to native libEOSSDK-Mac-Shipping.dylib (1.16.4+); "
                "multiplayer servers also require the developer to authorize macOS EAC on Epic's backend."
            ),
        })

    ac_rules: List[Tuple[str, str, Tuple[str, ...]]] = [
        ("ANTICHEAT_EAC", "Easy Anti-Cheat", ("easyanticheat", "eac_launcher")),
        ("ANTICHEAT_BATTLEYE", "BattlEye Anti-Cheat", ("beclient", "beservice", "bedaisy")),
        ("ANTICHEAT_VANGUARD", "Riot Vanguard", ("vgk.sys", "vgc.exe")),
        ("ANTICHEAT_GAMEGUARD", "nProtect GameGuard", ("gamemon.des", "npggnt.des")),
    ]
    for code, label, needles in ac_rules:
        hits = [
            os.path.basename(p)
            for nm, p in low_names.items()
            if any(nd in nm for nd in needles) and not (code == "ANTICHEAT_EAC" and has_eos_sdk and "easyanticheat_eos" in nm)
        ]
        if hits:
            blockers.append({
                "code": code,
                "title": f"{label} detected",
                "detail": f"Found kernel/anti-cheat component(s): {', '.join(sorted(hits)[:4])}. Anti-cheat games are not supported.",
            })

    if has_eos_sdk:
        engines.append("Epic Online Services (Native ARM64 EOS + Anti-Cheat bridge)")

    # Engine detection
    if "gameassembly.dll" in engine_names:
        engines.append("Unity (IL2CPP)")
    if "mono-2.0-bdwgc.dll" in engine_names or "mono.dll" in engine_names or "assembly-csharp.dll" in engine_names:
        engines.append("Unity (Mono via ARM64 Mono bridge)")
    if "tier0.dll" in engine_names or "shaderapidx9.dll" in engine_names:
        engines.append("Valve Source Engine (D3D9 -> Metal)")
    if any(nm.endswith(".pck") for nm in engine_names):
        engines.append("Godot Engine")
    if (
        any("ue4" in nm or "unreal" in nm or nm.endswith("-win64-shipping.exe") for nm in engine_names)
        or (is_dir and os.path.isdir(os.path.join(root_dir, "Engine", "Binaries")))
    ):
        engines.append("Unreal Engine")
    if "data.win" in engine_names or "game.unx" in engine_names:
        engines.append("GameMaker")
    if "nw.dll" in engine_names or (is_dir and (os.path.isfile(os.path.join(root_dir, "www", "js", "rpg_core.js")) or os.path.isfile(os.path.join(root_dir, "js", "rmmz_core.js")))):
        engines.append("RPG Maker / NW.js")
    if "love.dll" in engine_names:
        engines.append("Love2D")
    if is_dir and os.path.isdir(os.path.join(root_dir, "renpy")):
        engines.append("Ren'Py")

    # Deduplicate blockers by code
    dedup_b, seen_b = [], set()
    for b in blockers:
        if b["code"] not in seen_b:
            seen_b.add(b["code"])
            dedup_b.append(b)

    status = "blocked" if dedup_b else ("warning" if warnings else "ready")
    return {
        "target": target,
        "main_file": main_file,
        "format": kind,
        "status": status,
        "engines": engines,
        "blockers": dedup_b,
        "warnings": warnings,
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="Audit a Windows x64 game directory for PE64 static recompilation.")
    ap.add_argument("target", help="Directory containing .exe/.dll files (e.g. bin/win64) or single PE64 file")
    ap.add_argument("--main", help="Preferred main .exe filename")
    ap.add_argument("--lift", action="store_true", help="Also dry-run lift all modules and rank missing instructions")
    ap.add_argument("--preflight", action="store_true", help="Run fast DRM / anti-cheat / packer / engine pre-flight check only")
    ap.add_argument("--json", action="store_true", help="Output pre-flight report as JSON")
    args = ap.parse_args()

    if args.preflight:
        pf = preflight_scan(args.target)
        if args.json:
            print(json.dumps(pf, indent=2))
        else:
            print(f"Pre-flight [{pf['status'].upper()}]: {pf['target']} (format={pf['format']})")
            if pf["engines"]:
                print(f"  Engine(s): {', '.join(pf['engines'])}")
            for b in pf["blockers"]:
                print(f"  BLOCKER [{b['code']}]: {b['title']} ({b['detail']})")
            for w in pf["warnings"]:
                print(f"  WARNING [{w['code']}]: {w['title']} ({w['detail']})")
        return 2 if pf["status"] == "blocked" else 0

    rep = audit_target(args.target, main_exe=args.main, lift_audit=args.lift)
    covered = rep["total_imports"] - rep["missing_imports"]
    print(f"{rep['format']} Audit: {rep['modules']} module(s), {rep['total_imports']} host import(s) ({covered} covered, {rep['missing_imports']} missing)")
    print("\nMissing host imports by DLL:")
    for dll, syms in sorted(rep["missing_by_dll"].items(), key=lambda kv: -len(kv[1])):
        preview = ", ".join(syms[:12]) + (f", ... (+{len(syms) - 12})" if len(syms) > 12 else "")
        print(f"  {dll:28s} ({len(syms):3d}): {preview}")
    if args.lift:
        print(f"\nLifted functions: {rep['total_funcs']}")
        if rep["unimpl_mnemonics"]:
            print("Top missing x86_64 mnemonics:")
            for mnem, cnt in rep["unimpl_mnemonics"]:
                print(f"  {mnem:16s} {cnt}")
        else:
            print("All x86_64 instructions covered (0 unimplemented)!")
    return 0


if __name__ == "__main__":
    sys.exit(main())
