#!/usr/bin/env python3
"""Interactive terminal CLI for x64-mac-recomp.

Discovers Windows x86_64 .exe targets (automatically across common Mac folders
or in a user-chosen path/folder), scores compatibility (Godot 3/4 GDScript/C#
and general PE32+ binaries), and builds standalone macOS .app / .dmg bundles.
"""

from __future__ import annotations

import argparse
import os
import shlex
import shutil
import subprocess
import sys
from dataclasses import dataclass
from typing import List, Optional, Tuple

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOLS_DIR = os.path.join(REPO_ROOT, "tools")
RUNTIME_DIR = os.path.join(REPO_ROOT, "runtime")

sys.path.insert(0, TOOLS_DIR)
import audit_pe64  # noqa: E402
import gen_opengl64  # noqa: E402
import gen_vulkan64  # noqa: E402
import recomp_exe  # noqa: E402

SKIP_EXE_TOKENS = (
    "unins", "uninstall", "setup", "redist", "vcredist", "dxsetup",
    "crashhandler", "crashreporter", "unitycrashhandler", "ueprereq",
    "easyanticheat", "battleye", "cefprocess", "webhelper", "updater",
    "bootstrapper", "console.exe", "dotnet-", "steamsetup", "createdump",
)

SKIP_DIR_NAMES = {
    ".git", ".svn", "node_modules", "__pycache__", ".Trash", "Library",
    "Applications", "build", ".venv", "venv", ".cache", "Contents",
}


class C:
    BOLD = "\033[1m"
    DIM = "\033[2m"
    GREEN = "\033[32m"
    YELLOW = "\033[33m"
    CYAN = "\033[36m"
    RED = "\033[31m"
    RESET = "\033[0m"


def use_color() -> bool:
    return sys.stdout.isatty() and not os.environ.get("NO_COLOR")


def fmt(color: str, text: str) -> str:
    return f"{color}{text}{C.RESET}" if use_color() else text


@dataclass
class ScanCandidate:
    plan: recomp_exe.ExePlan
    covered: int
    total: int
    score: float  # 0..100

    @property
    def engine_label(self) -> str:
        if self.plan.is_godot:
            v = f" {self.plan.godot_version}" if self.plan.godot_version else ""
            lang = "C#/.NET" if self.plan.dotnet_src_dir else "GDScript"
            pck = "embedded" if self.plan.embedded_pck_offset is not None else "pck"
            return f"Godot{v} ({lang}, {pck})"
        return "Windows PE64"


def default_scan_roots() -> List[str]:
    home = os.path.expanduser("~")
    cands = [
        os.path.join(home, "Downloads"),
        os.path.join(home, "Desktop"),
        os.path.join(home, "Games"),
        os.path.join(home, "Documents"),
        os.path.join(home, "Library", "Application Support", "Steam", "steamapps", "common"),
    ]
    return [p for p in cands if os.path.isdir(p)]


def is_candidate_exe_name(fn: str) -> bool:
    low = fn.lower()
    if not low.endswith(".exe"):
        return False
    return not any(tok in low for tok in SKIP_EXE_TOKENS)


def discover_exes(roots: List[str], max_depth: int = 3) -> List[str]:
    found: List[str] = []
    seen = set()
    for root in roots:
        if os.path.isfile(root) and root.lower().endswith(".exe"):
            rp = os.path.realpath(root)
            if rp not in seen:
                seen.add(rp)
                found.append(os.path.abspath(root))
            continue
        if not os.path.isdir(root):
            continue
        root = os.path.abspath(root)
        base_depth = root.rstrip(os.sep).count(os.sep)
        for dirpath, dirnames, filenames in os.walk(root):
            depth = dirpath.rstrip(os.sep).count(os.sep) - base_depth
            if depth >= max_depth:
                dirnames[:] = []
            else:
                dirnames[:] = [
                    d for d in sorted(dirnames)
                    if not d.startswith(".") and d not in SKIP_DIR_NAMES and not d.endswith(".app")
                ]
            for fn in sorted(filenames):
                if not is_candidate_exe_name(fn):
                    continue
                full = os.path.join(dirpath, fn)
                rp = os.path.realpath(full)
                if rp in seen:
                    continue
                seen.add(rp)
                found.append(full)
    return found


def scan_candidates(roots: List[str], max_depth: int = 3) -> List[ScanCandidate]:
    exes = discover_exes(roots, max_depth=max_depth)
    results: List[ScanCandidate] = []
    for exe in exes:
        try:
            plan = recomp_exe.analyze_exe(exe)
            rep = audit_pe64.audit_target(exe, lift_audit=False)
            total = rep["total_imports"]
            covered = total - rep["missing_imports"]
            score = (100.0 * covered / total) if total > 0 else 100.0
            results.append(ScanCandidate(plan=plan, covered=covered, total=total, score=score))
        except Exception:
            continue
    # Rank Godot games & highest import coverage first.
    results.sort(key=lambda c: (not c.plan.is_godot, -c.score, c.plan.display_name.lower()))
    return results


def parse_user_path(raw: str) -> str:
    raw = raw.strip()
    if not raw:
        return ""
    try:
        parts = shlex.split(raw)
        if len(parts) == 1:
            raw = parts[0]
    except ValueError:
        raw = raw.strip("\"'")
    return os.path.expanduser(raw)


def ensure_prereqs() -> List[Tuple[str, bool, str]]:
    checks: List[Tuple[str, bool, str]] = []
    if sys.platform != "darwin":
        checks.append(("OS hote", True, f"{sys.platform} — mode 5 Cross-OS actif (SSH / GitHub Actions / kit portable)"))
        checks.append(("ssh", bool(shutil.which("ssh")), shutil.which("ssh") or "optionnel pour build Mac distant"))
        checks.append(("gh (GitHub CLI)", bool(shutil.which("gh")), shutil.which("gh") or "optionnel pour build cloud macOS-15"))
        return checks

    vk_inc = os.path.join(RUNTIME_DIR, "vulkan64_gen.inc")
    if not os.path.isfile(vk_inc):
        gen_vulkan64.generate(gen_vulkan64.DEFAULT_VK_XML, vk_inc)
    gl_inc = os.path.join(RUNTIME_DIR, "opengl64_gen.inc")
    if not os.path.isfile(gl_inc):
        gen_opengl64.generate(gl_inc)

    checks.append(("clang", bool(shutil.which("clang")), shutil.which("clang") or "install Xcode CLT"))
    sdl_ok = any(os.path.isfile(p) for p in (
        "/opt/homebrew/lib/libSDL2.dylib", "/opt/homebrew/opt/sdl2-compat/lib/libSDL2-2.0.0.dylib",
        "/usr/local/lib/libSDL2.dylib",
    ))
    checks.append(("SDL2", sdl_ok, "OK" if sdl_ok else "brew install sdl2"))
    mvk_ok = any(os.path.isfile(p) for p in ("/opt/homebrew/lib/libMoltenVK.dylib", "/usr/local/lib/libMoltenVK.dylib"))
    checks.append(("MoltenVK", mvk_ok, "OK" if mvk_ok else "brew install molten-vk"))
    dn = recomp_exe.find_dotnet_root()
    checks.append((".NET ARM64 (Godot C#)", bool(dn), dn or "optionnel: brew install dotnet@9"))
    return checks


def print_banner() -> None:
    print()
    print(fmt(C.BOLD + C.CYAN, "============================================================"))
    print(fmt(C.BOLD + C.CYAN, "   x64-mac-recomp — Windows .exe -> Native macOS .app/.dmg  "))
    print(fmt(C.BOLD + C.CYAN, "   Godot 3/4 (GDScript & C#/.NET) + General Win64 PE32+     "))
    print(fmt(C.BOLD + C.CYAN, "============================================================"))
    print()


def print_candidates(cands: List[ScanCandidate]) -> None:
    if not cands:
        print(fmt(C.YELLOW, "Aucun executable Windows x86_64 (.exe) compatible trouve."))
        return
    print(fmt(C.BOLD, f"  #  {'Nom':28s} {'Moteur':28s} {'Imports':14s} Chemin"))
    print("  " + "-" * 96)
    for idx, c in enumerate(cands, 1):
        pct = f"{c.covered}/{c.total} ({c.score:.0f}%)"
        col = C.GREEN if c.score >= 95.0 else (C.YELLOW if c.score >= 75.0 else C.RED)
        home = os.path.expanduser("~")
        disp_path = c.plan.exe_path.replace(home, "~", 1)
        print(f"  {fmt(C.BOLD, str(idx).rjust(2))}  {c.plan.display_name[:28]:28s} {c.engine_label[:28]:28s} {fmt(col, f'{pct:14s}')} {fmt(C.DIM, disp_path)}")
    print()


def ask(prompt: str, default: str = "") -> str:
    suf = f" [{default}]" if default else ""
    try:
        val = input(f"{prompt}{suf}: ").strip()
    except (EOFError, KeyboardInterrupt):
        print()
        return ""
    return val if val else default


def build_action_for(cand: ScanCandidate) -> None:
    plan = cand.plan
    print()
    print(fmt(C.BOLD, f"Selection : {plan.display_name} ({cand.engine_label})"))
    print(f"  Fichier : {plan.exe_path}")
    print(f"  Imports : {cand.covered}/{cand.total} ({cand.score:.0f}%)")
    print()
    print("  1) Build .dmg + installer dans /Applications (Recommande)")
    print("  2) Build .dmg uniquement (dans ~/Downloads)")
    print("  3) Build & lancer directement")
    print("  4) Audit detaille (imports manquants)")
    print("  0) Retour")
    choice = ask("Choix", "1")
    if choice == "0" or not choice:
        return

    safe_name = plan.display_name.replace(":", "").replace("/", "").strip() or plan.slug
    default_dmg = os.path.join(os.path.expanduser("~"), "Downloads", f"{safe_name}.dmg")
    default_app = os.path.join("/Applications", f"{safe_name}.app")

    cmd = [sys.executable, os.path.join(TOOLS_DIR, "recomp_exe.py"), plan.exe_path]
    if choice == "1":
        dmg = parse_user_path(ask("Destination .dmg", default_dmg))
        app = parse_user_path(ask("Destination .app", default_app))
        cmd += ["--app", app, "--dmg", dmg]
    elif choice == "2":
        dmg = parse_user_path(ask("Destination .dmg", default_dmg))
        cmd += ["--dmg", dmg]
    elif choice == "3":
        cmd += ["--no-dmg", "--run"]
    elif choice == "4":
        cmd += ["--audit"]
    else:
        return

    print()
    print(fmt(C.CYAN, "-> " + " ".join(shlex.quote(a) for a in cmd)))
    print()
    rc = subprocess.call(cmd)
    if rc == 0:
        print(fmt(C.GREEN + C.BOLD, "\nTermine avec succes !"))
    else:
        print(fmt(C.RED + C.BOLD, f"\nEchec (code {rc})."))
    print()


def menu_existing_builds() -> None:
    bdir = os.path.join(REPO_ROOT, "build")
    if not os.path.isdir(bdir):
        print(fmt(C.YELLOW, "Aucun build existant dans build/."))
        return
    entries = []
    for name in sorted(os.listdir(bdir)):
        run_sh = os.path.join(bdir, name, "run.sh")
        if os.path.isfile(run_sh):
            entries.append((name, run_sh))
    if not entries:
        print(fmt(C.YELLOW, "Aucun build lancable trouve dans build/*/run.sh."))
        return
    print()
    for i, (name, run_sh) in enumerate(entries, 1):
        print(f"  {i}) {name} ({run_sh})")
    print("  0) Retour")
    sel = ask("Lancer quel build ?", "0")
    if sel.isdigit() and 1 <= int(sel) <= len(entries):
        subprocess.call([entries[int(sel) - 1][1]])


def menu_cross_os_dmg() -> None:
    print()
    print(fmt(C.BOLD + C.CYAN, "Mode 5 — Build un .dmg depuis Windows / Linux (ou binaire Linux ELF64)"))
    print("  1) Build cloud GitHub Actions (runner macos-15 Apple Silicon — sans posseder de Mac)")
    print("  2) Build a distance sur un Mac en SSH (user@mac -> recupere le .dmg ici)")
    print("  3) Preparer un kit portable localement (lift x86_64->C + PCK + finish_dmg_on_macos.sh)")
    print("  4) Recompiler un binaire Linux ELF64 (.x86_64) en .dmg (local sur macOS)")
    print("  0) Retour")
    sub = ask("Choix", "1")
    if sub == "0" or not sub:
        return

    if sub == "1":
        url = ask("URL directe du .exe ou archive .zip/.tar.gz du jeu")
        if not url:
            return
        app_name = ask("Nom de l'app macOS (optionnel)", "")
        exe_rel = ask("Chemin relatif du .exe dans l'archive (vide = auto)", "")
        cmd = ["gh", "workflow", "run", "build-dmg.yml", "-f", f"archive_url={url}"]
        if app_name:
            cmd += ["-f", f"app_name={app_name}"]
        if exe_rel:
            cmd += ["-f", f"exe_relpath={exe_rel}"]
        if shutil.which("gh"):
            print(fmt(C.CYAN, "-> " + " ".join(shlex.quote(a) for a in cmd)))
            rc = subprocess.call(cmd, cwd=REPO_ROOT)
            if rc == 0:
                print(fmt(C.GREEN, "Workflow lance ! Telecharge le .dmg depuis GitHub Actions -> Artifacts (macos-dmg)."))
        else:
            print(fmt(C.YELLOW, "\nGitHub CLI (gh) n'est pas installe. Lance le workflow depuis GitHub > Actions > 'Build macOS DMG (Cross-OS)'"))
            print("Ou installe gh et execute :")
            print("  " + " ".join(shlex.quote(a) for a in cmd))
        print()
    elif sub == "2":
        exe = parse_user_path(ask("Chemin local du .exe (ou binaire Linux x86_64)"))
        if not exe or not os.path.isfile(exe):
            print(fmt(C.RED, f"Fichier introuvable : {exe}\n"))
            return
        remote = ask("Hote Mac SSH (ex: user@macbook.local)")
        if not remote:
            return
        remote_repo = ask("Chemin de x64-mac-recomp sur le Mac", "~/x64-mac-recomp")
        cmd = [
            sys.executable, os.path.join(TOOLS_DIR, "recomp_exe.py"), exe,
            "--remote-mac", remote, "--remote-repo", remote_repo,
        ]
        print(fmt(C.CYAN, "-> " + " ".join(shlex.quote(a) for a in cmd)))
        subprocess.call(cmd)
        print()
    elif sub == "3":
        exe = parse_user_path(ask("Chemin du .exe (ou binaire Linux x86_64)"))
        if not exe or not os.path.isfile(exe):
            print(fmt(C.RED, f"Fichier introuvable : {exe}\n"))
            return
        cmd = [sys.executable, os.path.join(TOOLS_DIR, "recomp_exe.py"), exe, "--prepare-only"]
        print(fmt(C.CYAN, "-> " + " ".join(shlex.quote(a) for a in cmd)))
        subprocess.call(cmd)
        print()
    elif sub == "4":
        elf = parse_user_path(ask("Chemin du binaire Linux ELF64 (ex: MonJeu.x86_64)"))
        if not elf or not os.path.isfile(elf):
            print(fmt(C.RED, f"Fichier introuvable : {elf}\n"))
            return
        cmd = [sys.executable, os.path.join(TOOLS_DIR, "recomp_exe.py"), elf]
        print(fmt(C.CYAN, "-> " + " ".join(shlex.quote(a) for a in cmd)))
        subprocess.call(cmd)
        print()


def interactive_loop() -> int:
    print_banner()
    checks = ensure_prereqs()
    for name, ok, note in checks:
        icon = fmt(C.GREEN, "OK") if ok else fmt(C.YELLOW, "MANQUANT")
        print(f"  [{icon}] {name:22s} {fmt(C.DIM, note)}")
    print()

    while True:
        print(fmt(C.BOLD, "Que veux-tu faire ?"))
        print(f"  1) {fmt(C.GREEN + C.BOLD, 'Scan automatique du Mac (Recommande)')} — trouve les .exe buildables en .dmg")
        print("  2) Choisir un fichier .exe ou un dossier (glisser-deposer supporte)")
        print("  3) Relancer un jeu deja compile (build/)")
        print("  4) Lancer la suite de tests (make check)")
        print("  5) Creer un .dmg depuis Windows / Linux (Cross-OS : Cloud GitHub / SSH Mac / kit portable / ELF64)")
        print("  0) Quitter")
        default_opt = "5" if sys.platform != "darwin" else "1"
        choice = ask("Choix", default_opt)

        if choice == "0" or choice.lower() in ("q", "quit", "exit"):
            return 0
        elif choice == "1":
            roots = default_scan_roots()
            print(fmt(C.CYAN, f"\nScan en cours ({len(roots)} dossiers)..."))
            cands = scan_candidates(roots, max_depth=3)
            print_candidates(cands)
            if cands:
                sel = ask("Numero du jeu a build/auditer (0 = retour)", "1")
                if sel.isdigit() and 1 <= int(sel) <= len(cands):
                    build_action_for(cands[int(sel) - 1])
        elif choice == "2":
            raw = ask("Chemin vers un .exe ou un dossier")
            p = parse_user_path(raw)
            if not p or not os.path.exists(p):
                print(fmt(C.RED, f"Chemin introuvable : {p}\n"))
                continue
            print(fmt(C.CYAN, f"\nAnalyse de {p}..."))
            cands = scan_candidates([p], max_depth=4)
            print_candidates(cands)
            if len(cands) == 1:
                build_action_for(cands[0])
            elif len(cands) > 1:
                sel = ask("Numero du jeu a build/auditer (0 = retour)", "1")
                if sel.isdigit() and 1 <= int(sel) <= len(cands):
                    build_action_for(cands[int(sel) - 1])
        elif choice == "3":
            menu_existing_builds()
        elif choice == "4":
            subprocess.call(["make", "-C", REPO_ROOT, "check"])
            print()
        elif choice == "5":
            menu_cross_os_dmg()
        else:
            print(fmt(C.YELLOW, "Choix invalide.\n"))


def main() -> int:
    ap = argparse.ArgumentParser(description="Interactive CLI for x64-mac-recomp (.exe -> macOS .app/.dmg).")
    ap.add_argument("--scan", nargs="?", const="__AUTO__", help="Non-interactive scan (default: common Mac folders, or pass a path)")
    ap.add_argument("--depth", type=int, default=3, help="Max directory scan depth (default: 3)")
    args = ap.parse_args()

    if args.scan is not None:
        roots = default_scan_roots() if args.scan == "__AUTO__" else [parse_user_path(args.scan)]
        cands = scan_candidates(roots, max_depth=args.depth)
        print_candidates(cands)
        return 0

    return interactive_loop()


if __name__ == "__main__":
    raise SystemExit(main())
