#!/usr/bin/env python3
"""Native Capstone x86/x86_64 binary decoder wrapper for lift64.py.

Loads (or auto-builds) build/libx86dec.dylib backed by libcapstone so
lift64.py decodes raw executable section bytes directly in-process instead of
spawning objdump and regex-parsing text output.
"""

from __future__ import annotations

import ctypes
import os
import subprocess
import threading
from typing import List, Optional, Tuple

_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
_LOCK = threading.Lock()
_LIB: Optional[ctypes.CDLL] = None
_HANDLE: Optional[int] = None
_TRIED = False


def _find_capstone_prefix() -> Optional[Tuple[str, str]]:
    for prefix in (
        os.environ.get("CAPSTONE_PREFIX", ""),
        "/opt/homebrew/opt/capstone",
        "/usr/local/opt/capstone",
        "/opt/homebrew",
        "/usr/local",
        "/usr",
    ):
        if not prefix:
            continue
        inc = os.path.join(prefix, "include")
        lib = os.path.join(prefix, "lib")
        if os.path.isfile(os.path.join(inc, "capstone", "capstone.h")):
            for cand in ("libcapstone.5.dylib", "libcapstone.dylib", "libcapstone.so.5", "libcapstone.so"):
                if os.path.isfile(os.path.join(lib, cand)):
                    return inc, lib
    return None


def _ensure_lib() -> Optional[Tuple[ctypes.CDLL, int]]:
    global _LIB, _HANDLE, _TRIED
    if os.environ.get("ELF64_USE_OBJDUMP") == "1":
        return None
    if _TRIED:
        return (_LIB, _HANDLE) if (_LIB is not None and _HANDLE) else None
    with _LOCK:
        if _TRIED:
            return (_LIB, _HANDLE) if (_LIB is not None and _HANDLE) else None
        _TRIED = True
        src = os.path.join(_ROOT, "tools", "x86dec.c")
        build_lib = os.path.join(_ROOT, "build", "libx86dec.dylib")
        candidates = [
            os.environ.get("X86DEC_LIB", ""),
            build_lib,
            os.path.join(_ROOT, "Frameworks", "libx86dec.dylib"),
            os.path.join(os.path.dirname(_ROOT), "Frameworks", "libx86dec.dylib"),
            os.path.join(os.path.dirname(os.path.dirname(_ROOT)), "Frameworks", "libx86dec.dylib"),
        ]
        lib_path = next((p for p in candidates if p and os.path.isfile(p)), None)
        # Recompile build/libx86dec.dylib if missing or older than x86dec.c.
        if (lib_path is None or (lib_path == build_lib and os.path.isfile(src) and os.path.getmtime(src) > os.path.getmtime(build_lib))):
            cs = _find_capstone_prefix()
            if cs and os.path.isfile(src):
                inc, libdir = cs
                os.makedirs(os.path.dirname(build_lib), exist_ok=True)
                cmd = [
                    "clang", "-O2", "-shared", "-fPIC",
                    f"-I{inc}", src, f"-L{libdir}", "-lcapstone",
                    f"-Wl,-rpath,{libdir}", "-o", build_lib,
                ]
                try:
                    subprocess.check_call(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                    lib_path = build_lib
                except (OSError, subprocess.CalledProcessError):
                    lib_path = lib_path if (lib_path and os.path.isfile(lib_path)) else None
        if not lib_path:
            return None
        try:
            lib = ctypes.CDLL(lib_path)
            lib.x86dec_open.argtypes = []
            lib.x86dec_open.restype = ctypes.c_void_p
            lib.x86dec_close.argtypes = [ctypes.c_void_p]
            lib.x86dec_close.restype = None
            lib.x86dec_decode.argtypes = [
                ctypes.c_void_p,
                ctypes.c_int,
                ctypes.c_char_p,
                ctypes.c_size_t,
                ctypes.c_uint64,
                ctypes.c_size_t,
                ctypes.POINTER(ctypes.c_size_t),
            ]
            lib.x86dec_decode.restype = ctypes.c_void_p
            lib.x86dec_free.argtypes = [ctypes.c_void_p]
            lib.x86dec_free.restype = None
            h = lib.x86dec_open()
            if not h:
                return None
            _LIB = lib
            _HANDLE = h
            return _LIB, _HANDLE
        except OSError:
            return None


def available() -> bool:
    return _ensure_lib() is not None


def decode_raw(data: bytes, vaddr: int, is_arch32: bool, max_insns: int = 0) -> Optional[str]:
    """Decode raw bytes at virtual address `vaddr` into TSV lines:
    `<hex_addr>\\t<size>\\t<mnemonic>\\t<op_str>\\n`. Returns None if unavailable."""
    pair = _ensure_lib()
    if pair is None or not data:
        return "" if pair is not None else None
    lib, handle = pair
    out_len = ctypes.c_size_t(0)
    # Capstone handle is not thread-safe for concurrent cs_disasm_iter; guard or open per-call.
    # For multi-module parallel decoding, open a cheap per-call handle when lock is contended.
    if _LOCK.acquire(blocking=False):
        try:
            ptr = lib.x86dec_decode(handle, 1 if is_arch32 else 0, data, len(data), vaddr, max_insns, ctypes.byref(out_len))
        finally:
            _LOCK.release()
    else:
        th = lib.x86dec_open()
        if not th:
            return None
        try:
            ptr = lib.x86dec_decode(th, 1 if is_arch32 else 0, data, len(data), vaddr, max_insns, ctypes.byref(out_len))
        finally:
            lib.x86dec_close(th)
    if not ptr:
        return ""
    try:
        return ctypes.string_at(ptr, out_len.value).decode("ascii")
    finally:
        lib.x86dec_free(ptr)


def decode_insns(data: bytes, vaddr: int, is_arch32: bool, max_insns: int = 0) -> Optional[List[Tuple[int, int, str, str]]]:
    raw = decode_raw(data, vaddr, is_arch32, max_insns=max_insns)
    if raw is None:
        return None
    out: List[Tuple[int, int, str, str]] = []
    for line in raw.splitlines():
        parts = line.split("\t", 3)
        if len(parts) == 4:
            out.append((int(parts[0], 16), int(parts[1]), parts[2], parts[3]))
    return out
