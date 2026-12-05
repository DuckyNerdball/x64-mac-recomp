#!/usr/bin/env python3
"""Unit tests for elfprep64.py, lift64.py, and gen_vulkan64.py."""

import os
import sys
import tempfile
import unittest

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO_ROOT, "tools"))

import audit_pe64  # noqa: E402
import cli as recomp_cli  # noqa: E402
import gen_opengl64  # noqa: E402
import gen_status  # noqa: E402
import gen_vulkan64  # noqa: E402
import lift64  # noqa: E402
import peprep64  # noqa: E402
import recomp_exe  # noqa: E402
import struct  # noqa: E402
import subprocess  # noqa: E402


class TestLift64(unittest.TestCase):
    def test_parse_mem_rip_relative(self):
        w, expr = lift64.parse_mem("qword ptr [rip + 0x1125]", 0x700000133B)
        self.assertEqual(w, 64)
        self.assertIn("0x700000133bULL", expr)
        self.assertIn("0x1125ULL", expr)

    def test_parse_mem_fs_canary(self):
        w, expr = lift64.parse_mem("qword ptr fs:[0x28]", 0x7000001000)
        self.assertEqual(w, 64)
        self.assertIn("c->fs_base +", expr)
        self.assertIn("0x28ULL", expr)

    def test_parse_mem_sib_negative_disp(self):
        w, expr = lift64.parse_mem("dword ptr [rbp + rcx*4 - 0x10]", 0x7000001000)
        self.assertEqual(w, 32)
        self.assertIn("c->rbp", expr)
        self.assertIn("c->rcx", expr)
        self.assertIn("* 4ULL", expr)
        self.assertIn("- 0x10ULL", expr)

    def test_32bit_write_zero_extends(self):
        ins = lift64.Insn(0x1000, 3, "mov eax, ebx", "", "mov", ["eax", "ebx"])
        unimpl = []
        code = lift64.lift_insn(ins, {0x1000}, False, unimpl)
        self.assertEqual(unimpl, [])
        self.assertIn("SET32(c->rax", code)

    def test_lock_xadd(self):
        ins = lift64.Insn(0x1000, 5, "lock xadd qword ptr [rdi], rax", "lock", "xadd", ["qword ptr [rdi]", "rax"])
        unimpl = []
        code = lift64.lift_insn(ins, {0x1000}, False, unimpl)
        self.assertEqual(unimpl, [])
        self.assertIn("__atomic_fetch_add", code)

    def test_cmpxchg16b(self):
        ins = lift64.Insn(0x1000, 5, "lock cmpxchg16b xmmword ptr [r9]", "lock", "cmpxchg16b", ["xmmword ptr [r9]"])
        unimpl = []
        code = lift64.lift_insn(ins, {0x1000}, False, unimpl)
        self.assertEqual(unimpl, [])
        self.assertIn("__atomic_compare_exchange_n((__uint128_t *)", code)

    def test_sse_scalar_and_packed(self):
        for txt in (
            "addsd xmm0, xmm1",
            "mulss xmm2, dword ptr [rdi]",
            "xorps xmm0, xmm0",
            "pshufd xmm0, xmm1, 0xe4",
            "pshufb xmm0, xmm1",
            "palignr xmm0, xmm1, 0x4",
            "ptest xmm0, xmm1",
            "pmovzxbd xmm0, dword ptr [rsi]",
            "pmovsxdq xmm1, qword ptr [rcx - 0x10]",
            "cmpltps xmm3, xmmword ptr [rcx + 0x10]",
            "roundss xmm0, xmm1, 0x1",
            "roundps xmm0, xmm1, 0x2",
            "blendvps xmm1, xmm2, xmm0",
            "dpps xmm0, xmm1, 0x71",
            "insertps xmm0, xmm1, 0x10",
            "extractps eax, xmm0, 0x2",
            "pextrd eax, xmm0, 0x2",
            "pinsrd xmm0, eax, 0x1",
        ):
            pfx, mnem, ops = lift64.parse_insn_text(txt)
            ins = lift64.Insn(0x1000, 4, txt, pfx, mnem, ops)
            unimpl = []
            code = lift64.lift_insn(ins, {0x1000}, False, unimpl)
            self.assertEqual(unimpl, [], f"failed on {txt}")
            self.assertTrue(len(code) > 0)

    def test_movsd_mem_xmm_not_string_op(self):
        txt = "movsd qword ptr [rsp + 0x58], xmm1"
        pfx, mnem, ops = lift64.parse_insn_text(txt)
        ins = lift64.Insn(0x1000, 6, txt, pfx, mnem, ops)
        unimpl = []
        code = lift64.lift_insn(ins, {0x1000}, False, unimpl)
        self.assertEqual(unimpl, [])
        self.assertIn("W64(", code)
        self.assertIn("xmm[1].q[0]", code)
        self.assertNotIn("c->rsi", code)

    def test_cet_nop_and_msvc_setjmp(self):
        pfx, mnem, ops = lift64.parse_insn_text("rdsspq r10")
        ins = lift64.Insn(0x1000, 5, "rdsspq r10", pfx, mnem, ops)
        unimpl = []
        self.assertEqual(lift64.lift_insn(ins, {0x1000}, False, unimpl), "/* nop */")
        self.assertEqual(unimpl, [])
        caller = lift64.LiftedFunc(0x2000, "caller", [
            lift64.Insn(0x2000, 5, "call 0x3000", "", "call", ["0x3000"]),
            lift64.Insn(0x2005, 1, "ret", "", "ret", []),
        ])
        code = lift64.emit_function_c(caller, unimpl, {0x3000})
        self.assertIn("sigjmp_buf _sjb_0;", code)
        self.assertIn("rt_setjmp_save(c->rcx, &_sjb_0, c);", code)

    def test_avx_fma_and_crc32(self):
        for txt in (
            "vzeroupper",
            "vzeroall",
            "vmovdqu ymm0, ymmword ptr [rdi]",
            "vmovdqu ymmword ptr [rdi], ymm0",
            "vmovaps ymm1, ymm2",
            "vmovups xmm0, xmmword ptr [rsi]",
            "vmovss xmm0, xmm1, xmm2",
            "vmovsd xmm0, xmm1, xmm2",
            "vaddps ymm0, ymm1, ymm2",
            "vsubpd xmm0, xmm1, xmm2",
            "vmulss xmm0, xmm1, dword ptr [rdi]",
            "vdivsd xmm0, xmm1, xmm2",
            "vpxor ymm0, ymm1, ymm2",
            "vpand xmm0, xmm1, xmm2",
            "vpor ymm0, ymm1, ymmword ptr [rdi]",
            "vpshufd ymm0, ymm1, 0x1b",
            "vinsertf128 ymm0, ymm1, xmm2, 0x1",
            "vextractf128 xmm0, ymm1, 0x1",
            "vbroadcastss ymm0, dword ptr [rdi]",
            "vbroadcastsd ymm0, qword ptr [rdi]",
            "vfmadd213ss xmm0, xmm1, xmm2",
            "vfmadd231sd xmm0, xmm1, xmm2",
            "vfmsub213ss xmm0, xmm1, xmm2",
            "vfnmadd231sd xmm0, xmm1, xmm2",
            "vfmadd213ps ymm0, ymm1, ymm2",
            "vfmadd231pd ymm0, ymm1, ymm2",
            "vcomiss xmm0, xmm1",
            "vucomisd xmm0, xmm1",
            "vcvtdq2pd ymm0, xmm1",
            "vpmovmskb eax, ymm0",
            "crc32 eax, dword ptr [rdi]",
            "crc32 rax, rcx",
        ):
            pfx, mnem, ops = lift64.parse_insn_text(txt)
            ins = lift64.Insn(0x1000, 4, txt, pfx, mnem, ops)
            unimpl = []
            code = lift64.lift_insn(ins, {0x1000}, False, unimpl)
            self.assertEqual(unimpl, [], f"failed on {txt}")
            self.assertTrue(len(code) > 0)

    def test_dead_flag_elimination(self):
        insns = [
            lift64.Insn(0x1000, 3, "xor eax, eax", "", "xor", ["eax", "eax"]),
            lift64.Insn(0x1003, 3, "add rax, rbx", "", "add", ["rax", "rbx"]),
            lift64.Insn(0x1006, 3, "shl rax, 2", "", "shl", ["rax", "2"]),
            lift64.Insn(0x1009, 3, "cmp rax, rcx", "", "cmp", ["rax", "rcx"]),
            lift64.Insn(0x100c, 2, "je 0x1014", "", "je", ["0x1014"]),
            lift64.Insn(0x100e, 3, "add rax, 1", "", "add", ["rax", "1"]),
            lift64.Insn(0x1011, 3, "adc rdx, 0", "", "adc", ["rdx", "0"]),
            lift64.Insn(0x1014, 1, "ret", "", "ret", []),
        ]
        dead = lift64.compute_dead_flags(insns)
        # First three ALU ops are killed by cmp; cmp and add-before-adc stay live.
        self.assertEqual(dead[:5], [True, True, True, False, False])
        self.assertFalse(dead[5])
        unimpl = []
        code = lift64.emit_function_c(lift64.LiftedFunc(0x1000, "f", insns), unimpl)
        self.assertEqual(unimpl, [])
        self.assertNotIn("f_shl(", code)
        self.assertIn("f_add(c, c->rax, 0x1ULL, 64)", code)
        self.assertIn("f_adc(c, c->rdx, 0x0ULL, 64)", code)

    def test_godot4_insns_and_atomics(self):
        for txt, needle in (
            ("xchg dword ptr [r10], ecx", "__atomic_exchange_n"),
            ("mfence", "__atomic_thread_fence"),
            ("cpuid", "0x00980201"),
            ("vcvtph2ps xmm0, xmm1", "rt_f16_to_f32"),
            ("vcvtps2ph xmm0, xmm1, 0x0", "rt_f32_to_f16"),
            ("shrx eax, ecx, edx", ">>"),
            ("bzhi rax, rcx, rdx", "SET64"),
            ("andn eax, ecx, edx", "~"),
            ("movsldup xmm0, xmm1", "xmm[0]"),
            ("blendps xmm0, xmm1, 0x5", "xmm[0]"),
            ("phminposuw xmm0, xmm1", "xmm[0]"),
            ("fpatan", "atan2"),
            ("fsincos", "sin("),
        ):
            pfx, mnem, ops = lift64.parse_insn_text(txt)
            ins = lift64.Insn(0x1000, 4, txt, pfx, mnem, ops)
            unimpl = []
            code = lift64.lift_insn(ins, {0x1000}, False, unimpl)
            self.assertEqual(unimpl, [], f"failed on {txt}")
            self.assertIn(needle, code, f"missing {needle} for {txt}")
        # Verify stack-local [rsp] ops use RS/WS and known direct calls emit fn_...(c).
        insns = [
            lift64.Insn(0x1000, 4, "mov eax, dword ptr [rsp + 0x10]", "", "mov", ["eax", "dword ptr [rsp + 0x10]"]),
            lift64.Insn(0x1004, 4, "mov dword ptr [rsp + 0x18], eax", "", "mov", ["dword ptr [rsp + 0x18]", "eax"]),
            lift64.Insn(0x1008, 5, "call 0x2000", "", "call", ["0x2000"]),
            lift64.Insn(0x100d, 5, "jmp 0x2010", "", "jmp", ["0x2010"]),
        ]
        unimpl = []
        code = lift64.emit_function_c(lift64.LiftedFunc(0x1000, "opt", insns), unimpl, direct_addrs={0x2000, 0x2010})
        self.assertEqual(unimpl, [])
        self.assertIn("RS32(", code)
        self.assertIn("WS32(", code)
        self.assertIn("fn_2000(c);", code)
        self.assertIn("fn_2010(c); return;", code)


class TestGenVulkan64(unittest.TestCase):
    def test_vk_xml_parses_core_commands(self):
        if not os.path.exists(gen_vulkan64.DEFAULT_VK_XML):
            self.skipTest("vk.xml not installed")
        cmds, _ = gen_vulkan64.parse_vk_xml(gen_vulkan64.DEFAULT_VK_XML)
        self.assertGreater(len(cmds), 500)
        self.assertEqual(cmds["vkCreateInstance"], ("u", ["p", "p", "p"]))
        self.assertEqual(cmds["vkCmdSetViewport"], ("v", ["p", "u", "u", "p"]))
        self.assertEqual(cmds["vkCmdSetDepthBias"], ("v", ["p", "f", "f", "f"]))
        with tempfile.TemporaryDirectory() as d:
            out = os.path.join(d, "vk.inc")
            ncmds, nsigs = gen_vulkan64.generate(gen_vulkan64.DEFAULT_VK_XML, out)
            self.assertGreater(ncmds, 500)
            self.assertGreater(nsigs, 30)


class TestPePrep64(unittest.TestCase):
    def test_pe64_prepare_and_lift_cross_dll(self):
        lld_link = "/opt/homebrew/bin/lld-link"
        if not os.path.exists(lld_link):
            self.skipTest("lld-link not installed")
        with tempfile.TemporaryDirectory() as d:
            dll_c = os.path.join(d, "helper.c")
            dll_o = os.path.join(d, "helper.obj")
            dll_p = os.path.join(d, "helper.dll")
            dll_lib = os.path.join(d, "helper.lib")
            exe_c = os.path.join(d, "app.c")
            exe_o = os.path.join(d, "app.obj")
            exe_p = os.path.join(d, "app.exe")

            with open(dll_c, "w") as f:
                f.write("__declspec(dllexport) int helper_add(int a, int b) { return a + b + 5; }\n")
            with open(exe_c, "w") as f:
                f.write(
                    "__declspec(dllimport) int helper_add(int a, int b);\n"
                    "int main(void) { return helper_add(10, 20); }\n"
                )
            subprocess.check_call(["clang", "-target", "x86_64-pc-windows-msvc", "-O2", "-c", dll_c, "-o", dll_o])
            subprocess.check_call([lld_link, "/dll", "/noentry", f"/implib:{dll_lib}", dll_o, f"/out:{dll_p}"])
            subprocess.check_call(["clang", "-target", "x86_64-pc-windows-msvc", "-O2", "-c", exe_c, "-o", exe_o])
            subprocess.check_call([lld_link, "/entry:main", "/subsystem:console", exe_o, dll_lib, f"/out:{exe_p}"])

            prep_dir = os.path.join(d, "prep")
            lift_dir = os.path.join(d, "lift")
            layout = peprep64.prepare_pe_modules([exe_p, dll_p], prep_dir)
            self.assertEqual(layout["format"], "pe64")
            self.assertEqual(layout["abi"], "win64")
            self.assertEqual(len(layout["modules"]), 2)
            # helper_add resolved inside guest DLL -> 0 external host imports!
            self.assertEqual(len(layout["imports"]), 0)
            self.assertIn("helper_add", layout["modules"][1]["exports"])

            res = lift64.lift_layout(os.path.join(prep_dir, "layout.json"), lift_dir, shards=2, strict=True)
            self.assertEqual(res["unimpl"], [])
            self.assertGreaterEqual(res["funcs"], 2)

            rep = audit_pe64.audit_target(d, main_exe="app.exe", lift_audit=True)
            self.assertEqual(rep["modules"], 2)
            self.assertEqual(rep["missing_imports"], 0)
            self.assertEqual(rep["unimpl_mnemonics"], [])
            self.assertIn("D3D11CreateDeviceAndSwapChain", audit_pe64.collect_implemented_shims())


class TestGenStatus(unittest.TestCase):
    def test_squarify_and_svg_bounds(self):
        rects = gen_status.squarify_layout([("a", 50.0), ("b", 30.0), ("c", 20.0)], 0, 0, 400, 200)
        self.assertEqual(len(rects), 3)
        total_area = sum(rw * rh for _, _, _, rw, rh in rects)
        self.assertAlmostEqual(total_area, 80000.0, places=2)
        svg = gen_status.render_full_svg({"kernel32": (10, 20)}, {"GPR": (5, 5)})
        self.assertIn("<svg", svg)
        self.assertIn("kernel32", svg)
        self.assertIn("GPR", svg)


class TestPackageMacOSApp(unittest.TestCase):
    def test_clone_tree_deref_and_skip(self):
        import package_macos_app
        with tempfile.TemporaryDirectory() as d:
            src = os.path.join(d, "src")
            ext = os.path.join(d, "ext")
            dst = os.path.join(d, "dst")
            os.makedirs(os.path.join(src, "cfg"))
            os.makedirs(ext)
            with open(os.path.join(ext, "real.bin"), "wb") as f:
                f.write(b"DATA")
            os.symlink(os.path.join(ext, "real.bin"), os.path.join(src, "linked.bin"))
            with open(os.path.join(src, "cfg", "video.txt"), "w") as f:
                f.write("skipme")
            n = package_macos_app.clone_tree_deref(src, dst, {"cfg/video.txt"})
            self.assertEqual(n, 1)
            out_f = os.path.join(dst, "linked.bin")
            self.assertTrue(os.path.isfile(out_f) and not os.path.islink(out_f))
            with open(out_f, "rb") as rf:
                self.assertEqual(rf.read(), b"DATA")
            self.assertFalse(os.path.exists(os.path.join(dst, "cfg", "video.txt")))


class TestGenOpenGL64(unittest.TestCase):
    def test_generate_opengl_shims(self):
        with tempfile.TemporaryDirectory() as d:
            out = os.path.join(d, "gl.inc")
            n = gen_opengl64.generate(out)
            self.assertGreaterEqual(n, 800)
            with open(out) as f:
                txt = f.read()
            self.assertIn("sh_glClearColor(", txt)
            self.assertIn("win64_arg_f(c, 0)", txt)
            self.assertIn("sh_glReadPixels(", txt)
            self.assertIn("g_gl_gen_shims[]", txt)


class TestRecompExe(unittest.TestCase):
    @staticmethod
    def _make_fake_pe64(managed: bool = False, is_dll: bool = False) -> bytes:
        buf = bytearray(512)
        buf[0:2] = b"MZ"
        struct.pack_into("<I", buf, 0x3C, 0x80)
        buf[0x80:0x84] = b"PE\x00\x00"
        chars = 0x2000 if is_dll else 0x0002
        struct.pack_into("<HHIIIHH", buf, 0x84, 0x8664, 0, 0, 0, 0, 240, chars)
        opt = 0x80 + 24
        struct.pack_into("<H", buf, opt, 0x20B)
        struct.pack_into("<I", buf, opt + 56, 0x4000)
        struct.pack_into("<I", buf, opt + 108, 16)
        if managed:
            struct.pack_into("<II", buf, opt + 112 + 14 * 8, 0x2000, 0x48)
        return bytes(buf)

    def test_embedded_godot_pck_and_staging(self):
        with tempfile.TemporaryDirectory() as d:
            exe = os.path.join(d, "My_Game.x86_64.exe")
            pck_payload = b"GDPC" + b"\x02\x00\x00\x00" + b"GODOT_TEST_PCK_DATA" * 4
            with open(exe, "wb") as f:
                f.write(self._make_fake_pe64())
                f.write(pck_payload)
                f.write(struct.pack("<Q", len(pck_payload)))
                f.write(b"GDPC")
            # Add a host-shimmed DLL (skipped), a managed DLL (skipped), and a native GDExtension DLL (kept).
            with open(os.path.join(d, "steam_api64.dll"), "wb") as f:
                f.write(self._make_fake_pe64(is_dll=True))
            with open(os.path.join(d, "ManagedMod.dll"), "wb") as f:
                f.write(self._make_fake_pe64(managed=True, is_dll=True))
            with open(os.path.join(d, "libmyext.windows.dll"), "wb") as f:
                f.write(self._make_fake_pe64(is_dll=True))

            plan = recomp_exe.analyze_exe(exe)
            self.assertTrue(plan.is_godot)
            self.assertEqual(plan.display_name, "My Game")
            self.assertEqual(plan.embedded_pck_size, len(pck_payload))
            self.assertTrue(plan.needs_steam_dylib)
            self.assertEqual([os.path.basename(p) for p in plan.guest_dlls], ["libmyext.windows.dll"])

            work = os.path.join(d, "work")
            stage = recomp_exe.stage_game_dir(plan, work)
            extracted = os.path.join(stage, "My_Game.x86_64.pck")
            self.assertTrue(os.path.isfile(extracted))
            with open(extracted, "rb") as rf:
                self.assertEqual(rf.read(), pck_payload)
            # Placeholder exe is 0 bytes so .dmg does not ship duplicate Windows binary.
            self.assertEqual(os.path.getsize(os.path.join(stage, "My_Game.x86_64.exe")), 0)

    def test_patch_il_machine_to_arm64(self):
        with tempfile.TemporaryDirectory() as d:
            dll = os.path.join(d, "Steamworks.NET.dll")
            with open(dll, "wb") as f:
                f.write(self._make_fake_pe64(managed=True, is_dll=True))
            self.assertTrue(recomp_exe.patch_il_machine_to_arm64(dll))
            info = recomp_exe.inspect_pe(dll)
            self.assertEqual(info.machine, recomp_exe.IMAGE_FILE_MACHINE_ARM64)


class TestCli(unittest.TestCase):
    def test_parse_path_and_discover_filters(self):
        self.assertEqual(
            recomp_cli.parse_user_path(r"/tmp/My\ Game/Level\ Up.exe"),
            "/tmp/My Game/Level Up.exe",
        )
        self.assertEqual(
            recomp_cli.parse_user_path("'/tmp/My Game/app.exe'"),
            "/tmp/My Game/app.exe",
        )
        with tempfile.TemporaryDirectory() as d:
            good = os.path.join(d, "CoolGame.exe")
            bad1 = os.path.join(d, "unins000.exe")
            bad2 = os.path.join(d, "SteamSetup.exe")
            for p in (good, bad1, bad2):
                open(p, "wb").close()
            found = recomp_cli.discover_exes([d], max_depth=2)
            self.assertEqual(found, [good])


if __name__ == "__main__":
    unittest.main()
