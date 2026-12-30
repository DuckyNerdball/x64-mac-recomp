#!/usr/bin/env python3
"""Regression tests for tools/lift64.py audit fixes (#001-#019) and small compat additions."""

import os
import subprocess
import sys
import tempfile
import unittest

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO_ROOT, "tools"))

import lift64  # noqa: E402
import x86dec  # noqa: E402


def _lift(text: str, *, addr: int = 0x1000, size: int = 4, is_arch32: bool = False,
          flags_dead: bool = False, local_addrs=None) -> str:
    pfx, mnem, ops = lift64.parse_insn_text(text)
    ins = lift64.Insn(addr, size, text, pfx, mnem, ops)
    return lift64.lift_insn(
        ins, set(local_addrs or ()), False, [], flags_dead=flags_dead, is_arch32=is_arch32
    )


class TestLiftAuditV11(unittest.TestCase):
    def test_hle_prefixes_parsed(self):
        self.assertEqual(lift64.parse_insn_text("xacquire lock cmpxchg dword ptr [rdi], ecx"),
                         ("lock", "cmpxchg", ["dword ptr [rdi]", "ecx"]))
        self.assertEqual(lift64.parse_insn_text("xrelease mov dword ptr [rdi], eax"),
                         ("", "mov", ["dword ptr [rdi]", "eax"]))
        ins = lift64._parse_capstone_line("1000\t5\txacquire lock cmpxchg\tdword ptr [rdi], ecx")
        self.assertIsNotNone(ins)
        self.assertEqual((ins.prefix, ins.mnemonic), ("lock", "cmpxchg"))

    def test_ymm_64x2_dispatch_and_cvt_m64(self):
        for text in (
            "vextracti64x2 xmm0, ymm1, 1",
            "vextractf64x2 xmm0, ymm1, 1",
            "vinserti64x2 ymm0, ymm1, xmm2, 1",
            "vinsertf64x2 ymm0, ymm1, xmm2, 1",
        ):
            code = _lift(text)
            self.assertNotIn("UNIMPL", code, text)
        self.assertIn("R64(", _lift("cvtps2pi mm0, qword ptr [rdi]"))
        self.assertIn("R64(", _lift("cvttps2pi mm0, qword ptr [rdi]"))
        self.assertNotIn("R128(", _lift("cvtps2pi mm0, qword ptr [rdi]"))
        self.assertIn("f_cvt_i32", _lift("cvtpd2pi mm0, xmm1"))
        self.assertIn("f_cvtt_i32", _lift("cvttpd2pi mm0, xmm1"))

    def test_addr32_wrap_and_jcxz(self):
        _, expr = lift64.parse_mem("dword ptr [eax - 4]", 0x1004)
        self.assertIn("(uint64_t)(uint32_t)(", expr)
        _, fsexpr = lift64.parse_mem("dword ptr fs:[eax - 4]", 0x1004)
        self.assertIn("c->fs_base + ((uint64_t)(uint32_t)(", fsexpr)
        jcxz = _lift("jcxz 0x1020", addr=0x1000, size=2, local_addrs={0x1020})
        self.assertEqual(jcxz, "if ((GET16(c->rcx) == 0)) goto L_1020;")

    def test_string_rep_variants_and_addr32(self):
        self.assertIn("while (", _lift("repe movsb"))
        self.assertIn("while (", _lift("repne stosd"))
        self.assertIn("while (", _lift("repz lodsb"))
        m32 = _lift("rep movsd dword ptr [edi], dword ptr [esi]")
        self.assertIn("(c->rcx = (uint32_t)c->rcx)", m32)
        self.assertIn("GET32(c->rdi)", m32)
        self.assertIn("GET32(c->rsi)", m32)

    def test_avx512_fma_uses_fma_calls(self):
        self.assertIn("fmaf(", _lift("vfmadd213ps zmm0, zmm1, zmm2"))
        self.assertIn("fma(", _lift("vfmadd231pd zmm0, zmm1, zmm2"))
        self.assertIn("fmaf(", _lift("vfmaddsub132ps zmm0, zmm1, zmm2"))
        self.assertIn("fma(", _lift("vfmsubadd213pd zmm0, zmm1, zmm2"))

    def test_runtime_semantics_with_clang(self):
        # Compile and run lifted C statements for #001-#004, #006, #008-#016, #019, vpdpbusd, numeric cmp/vcmp.
        stmts = {
            "vblendps": _lift("vblendps ymm0, ymm1, ymm2, 0xa5"),
            "vblendpd": _lift("vblendpd ymm0, ymm1, ymm2, 0x9"),
            "vshufpd": _lift("vshufpd ymm0, ymm1, ymm2, 0x9"),
            "vmpsadbw": _lift("vmpsadbw ymm0, ymm1, ymm2, 0x29"),
            "vpcmpltud": _lift("vpcmpltud k1, zmm0, zmm1"),
            "vcmpgtps": _lift("vcmpgtps k2, zmm0, zmm1"),
            "vcmpneq_oqpd": _lift("vcmpneq_oqpd k3, zmm0, zmm1"),
            "vcvtpd2dq": _lift("vcvtpd2dq xmm0, ymm1"),
            "vcvttpd2dq": _lift("vcvttpd2dq xmm0, ymm1"),
            "cvtps2pi": _lift("cvtps2pi mm0, qword ptr [rdi]"),
            "fisttp16": _lift("fisttp word ptr [rdi]"),
            "fistp32": _lift("fistp dword ptr [rdi]"),
            "fistp64": _lift("fistp qword ptr [rdi]"),
            "vext_k": _lift("vextracti32x4 xmm0 {k1}, zmm1, 1"),
            "vext_kz": _lift("vextracti32x4 xmm0 {k1}{z}, zmm1, 1"),
            "vins_kz": _lift("vinserti32x4 zmm0 {k1}{z}, zmm1, xmm2, 2"),
            "vpermq_k": _lift("vpermq zmm0 {k1}, zmm1, 0x1b"),
            "addr32_ea": lift64.parse_mem("dword ptr [ebx - 4]", 0x1004)[1],
            "rep_movsb": _lift("repe movsb byte ptr [edi], byte ptr [esi]"),
            "xadd_same": _lift("xadd eax, eax"),
            "xadd_mem_same": _lift("xadd qword ptr [rbx], rbx"),
            "vex_zero_zmm": _lift("vaddps ymm0, ymm1, ymm2"),
            "fma_zmm": _lift("vfmadd213ps zmm0, zmm1, zmm2"),
            "fmasub_zmm": _lift("vfmaddsub213ps zmm0, zmm1, zmm2"),
            "shl32_zero": _lift("shl eax, cl"),
            "shl32_dead_zero": _lift("shl eax, cl", flags_dead=True),
            "ror32_zero": _lift("ror eax, cl"),
            "vpdpbusd": _lift("vpdpbusd ymm0, ymm1, ymm2"),
            "cmpps_num": _lift("cmpps xmm0, xmm1, 1"),
            "vcmpps_num": _lift("vcmpps ymm0, ymm1, ymm2, 14"),
        }
        rt_dir = os.path.join(REPO_ROOT, "runtime")
        c_src = f'''#include "cpu64.h"
#include <assert.h>
#include <math.h>
#include <stdlib.h>

int main(void) {{
  CPU64 cpu = {{0}}; CPU64 *c = &cpu;
  uint8_t *mem = (uint8_t *)calloc(1, 0x1000);

  // #001 vblendps imm=0xa5 (lo=0b0101: a0,b1? no bit0=1->b0, a1, b2, a3; hi=0b1010: a0,b1,a2,b3)
  for (int i = 0; i < 4; i++) {{
    c->xmm[1].d[i] = 10 + i; c->ymm_hi[1].d[i] = 20 + i;
    c->xmm[2].d[i] = 100 + i; c->ymm_hi[2].d[i] = 200 + i;
  }}
  {stmts["vblendps"]}
  assert(c->xmm[0].d[0] == 100 && c->xmm[0].d[1] == 11 && c->xmm[0].d[2] == 102 && c->xmm[0].d[3] == 13);
  assert(c->ymm_hi[0].d[0] == 20 && c->ymm_hi[0].d[1] == 201 && c->ymm_hi[0].d[2] == 22 && c->ymm_hi[0].d[3] == 203);

  // #002 vblendpd imm=0x9 (lo=0b01: b0,a1; hi=0b10: a0,b1)
  c->xmm[1].q[0] = 1; c->xmm[1].q[1] = 2; c->ymm_hi[1].q[0] = 3; c->ymm_hi[1].q[1] = 4;
  c->xmm[2].q[0] = 11; c->xmm[2].q[1] = 22; c->ymm_hi[2].q[0] = 33; c->ymm_hi[2].q[1] = 44;
  {stmts["vblendpd"]}
  assert(c->xmm[0].q[0] == 11 && c->xmm[0].q[1] == 2 && c->ymm_hi[0].q[0] == 3 && c->ymm_hi[0].q[1] == 44);

  // #003 vshufpd imm=0x9 (bit0=1->a1, bit1=0->b0, bit2=0->a0, bit3=1->b1)
  {stmts["vshufpd"]}
  assert(c->xmm[0].q[0] == 2 && c->xmm[0].q[1] == 11 && c->ymm_hi[0].q[0] == 3 && c->ymm_hi[0].q[1] == 44);

  // #004 vmpsadbw imm=0x29 (lo imm=1: soff=4,doff=0; hi imm=5: soff=4,doff=4)
  memset(&c->xmm[1], 0, 16); memset(&c->ymm_hi[1], 0, 16);
  memset(&c->xmm[2], 0, 16); memset(&c->ymm_hi[2], 0, 16);
  for (int i = 0; i < 4; i++) {{ c->xmm[1].b[i] = 5; c->ymm_hi[1].b[4 + i] = 7; c->xmm[2].b[4 + i] = 2; c->ymm_hi[2].b[4 + i] = 3; }}
  {stmts["vmpsadbw"]}
  assert(c->xmm[0].w[0] == 12 && c->ymm_hi[0].w[0] == 16);

  // #006 AVX-512 3-op k-reg compares
  memset(&c->xmm[0], 0, 16); memset(&c->xmm[1], 0, 16);
  c->xmm[0].d[0] = 1; c->xmm[1].d[0] = 0xFFFFFFFFU;
  c->xmm[0].d[1] = 0xFFFFFFFFU; c->xmm[1].d[1] = 1;
  {stmts["vpcmpltud"]}
  assert((c->kreg[1] & 3ULL) == 1ULL);
  c->xmm[0].f[0] = 2.0f; c->xmm[1].f[0] = 1.0f;
  c->xmm[0].f[1] = 1.0f; c->xmm[1].f[1] = 2.0f;
  {stmts["vcmpgtps"]}
  assert((c->kreg[2] & 3ULL) == 1ULL);
  c->xmm[0].df[0] = NAN; c->xmm[1].df[0] = 1.0;
  c->xmm[0].df[1] = 3.0; c->xmm[1].df[1] = 2.0;
  {stmts["vcmpneq_oqpd"]}
  assert((c->kreg[3] & 3ULL) == 2ULL);

  // #008 & #009 NaN/Inf/overflow -> INT32_MIN
  c->xmm[1].df[0] = NAN; c->xmm[1].df[1] = INFINITY;
  c->ymm_hi[1].df[0] = 1e20; c->ymm_hi[1].df[1] = 2.6;
  {stmts["vcvtpd2dq"]}
  assert(c->xmm[0].sd[0] == (int32_t)0x80000000U && c->xmm[0].sd[1] == (int32_t)0x80000000U &&
         c->xmm[0].sd[2] == (int32_t)0x80000000U && c->xmm[0].sd[3] == 3);
  {stmts["vcvttpd2dq"]}
  assert(c->xmm[0].sd[0] == (int32_t)0x80000000U && c->xmm[0].sd[3] == 2);
  float fps[2] = {{ NAN, 1e20f }};
  memcpy(mem + 0x100, fps, 8);
  c->rdi = (uint64_t)(uintptr_t)(mem + 0x100);
  {stmts["cvtps2pi"]}
  assert((int32_t)(c->mm[0] & 0xFFFFFFFFU) == (int32_t)0x80000000U &&
         (int32_t)(c->mm[0] >> 32) == (int32_t)0x80000000U);

  // #010 fisttp/fistp indefinite on NaN/Inf/overflow
  c->rdi = (uint64_t)(uintptr_t)(mem + 0x120);
  fpu_push(c, NAN); {stmts["fisttp16"]}
  assert((int16_t)R16(c->rdi) == (int16_t)0x8000);
  fpu_push(c, INFINITY); {stmts["fistp32"]}
  assert((int32_t)R32(c->rdi) == (int32_t)0x80000000U);
  fpu_push(c, 1e30); {stmts["fistp64"]}
  assert((int64_t)R64(c->rdi) == (int64_t)0x8000000000000000ULL);

  // #011 masked/zeroing vextract*, vinsert*, ZMM vpermq
  c->kreg[1] = 0x5ULL;
  c->xmm[0].d[0] = 90; c->xmm[0].d[1] = 91; c->xmm[0].d[2] = 92; c->xmm[0].d[3] = 93;
  c->ymm_hi[1].d[0] = 10; c->ymm_hi[1].d[1] = 11; c->ymm_hi[1].d[2] = 12; c->ymm_hi[1].d[3] = 13;
  {stmts["vext_k"]}
  assert(c->xmm[0].d[0] == 10 && c->xmm[0].d[1] == 91 && c->xmm[0].d[2] == 12 && c->xmm[0].d[3] == 93);
  {stmts["vext_kz"]}
  assert(c->xmm[0].d[0] == 10 && c->xmm[0].d[1] == 0 && c->xmm[0].d[2] == 12 && c->xmm[0].d[3] == 0);
  c->zmm_hi2[2].d[0] = 0;
  c->xmm[2].d[0] = 70; c->xmm[2].d[1] = 71; c->xmm[2].d[2] = 72; c->xmm[2].d[3] = 73;
  c->kreg[1] = (1ULL << 8);
  {stmts["vins_kz"]}
  assert(c->zmm_hi2[0].d[0] == 70 && c->zmm_hi2[0].d[1] == 0 && c->xmm[0].d[0] == 0);
  c->kreg[1] = 0x1ULL;
  c->xmm[0].q[0] = 55; c->xmm[0].q[1] = 66;
  c->xmm[1].q[0] = 1; c->xmm[1].q[1] = 2; c->ymm_hi[1].q[0] = 3; c->ymm_hi[1].q[1] = 4;
  {stmts["vpermq_k"]}
  assert(c->xmm[0].q[0] == 4 && c->xmm[0].q[1] == 66);

  // #012 addr32 wraps [ebx - 4] to 0x00000000fffffffc
  c->rbx = 0x1234000000000000ULL;
  assert(({stmts["addr32_ea"]}) == 0x00000000fffffffcULL);

  // #013 repe movsb with 32-bit operands
  mem[0x200] = 0x41; mem[0x201] = 0x42; mem[0x202] = 0;
  c->rsi = 0xDEAD000000000000ULL | (uint32_t)(uintptr_t)(mem + 0x200);
  c->rdi = 0xBEEF000000000000ULL | (uint32_t)(uintptr_t)(mem + 0x210);
  if ((uintptr_t)(mem + 0x200) < 0x100000000ULL) {{
    c->rcx = 0x1234000000000002ULL; c->df = 0;
    {stmts["rep_movsb"]}
    assert(mem[0x210] == 0x41 && mem[0x211] == 0x42 && c->rcx == 0);
  }}

  // #014 non-lock xadd aliasing
  c->rax = 7;
  {stmts["xadd_same"]}
  assert(c->rax == 14);
  c->rbx = (uint64_t)(uintptr_t)(mem + 0x300);
  W64(c->rbx, 5);
  uint64_t orig_rbx = c->rbx;
  {stmts["xadd_mem_same"]}
  assert(c->rbx == 5 && R64(orig_rbx) == orig_rbx + 5);

  // #015 VEX write clears zmm_hi2 and zmm_hi3
  memset(&c->zmm_hi2[0], 0xAA, 16); memset(&c->zmm_hi3[0], 0xBB, 16);
  {stmts["vex_zero_zmm"]}
  assert(c->zmm_hi2[0].q[0] == 0 && c->zmm_hi2[0].q[1] == 0 && c->zmm_hi3[0].q[0] == 0 && c->zmm_hi3[0].q[1] == 0);

  // #016 AVX-512 single-rounding FMA3 (exact cancellation on 1 + 2^-24)
  float f_a = 1.0f + ldexpf(1.0f, -23);
  c->xmm[0].f[0] = f_a; c->xmm[1].f[0] = f_a; c->xmm[2].f[0] = -1.0f - ldexpf(1.0f, -22);
  {stmts["fma_zmm"]}
  assert(c->xmm[0].f[0] == ldexpf(1.0f, -46));
  c->xmm[0].f[0] = 2.0f; c->xmm[0].f[1] = 2.0f;
  c->xmm[1].f[0] = 3.0f; c->xmm[1].f[1] = 3.0f;
  c->xmm[2].f[0] = 1.0f; c->xmm[2].f[1] = 1.0f;
  {stmts["fmasub_zmm"]}
  assert(c->xmm[0].f[0] == 5.0f && c->xmm[0].f[1] == 7.0f);

  // #019 32-bit shift/rotate with masked count 0 preserves upper 32 bits & flags
  c->rax = 0xDEADBEEF12345678ULL; c->rcx = 32; c->cf = 1; c->zf = 1;
  {stmts["shl32_zero"]}
  assert(c->rax == 0xDEADBEEF12345678ULL && c->cf == 1 && c->zf == 1);
  {stmts["shl32_dead_zero"]}
  assert(c->rax == 0xDEADBEEF12345678ULL);
  {stmts["ror32_zero"]}
  assert(c->rax == 0xDEADBEEF12345678ULL && c->cf == 1);

  // Compat: vpdpbusd (u8 * s8 dot product)
  c->xmm[0].d[0] = 10;
  c->xmm[1].b[0] = 200; c->xmm[1].b[1] = 2; c->xmm[1].b[2] = 0; c->xmm[1].b[3] = 0;
  c->xmm[2].sb[0] = -1; c->xmm[2].sb[1] = 5; c->xmm[2].sb[2] = 0; c->xmm[2].sb[3] = 0;
  {stmts["vpdpbusd"]}
  assert(c->xmm[0].sd[0] == -180);

  // Compat: numeric-immediate cmpps / vcmpps
  c->xmm[0].f[0] = 1.0f; c->xmm[1].f[0] = 2.0f;
  c->xmm[0].f[1] = 3.0f; c->xmm[1].f[1] = 2.0f;
  {stmts["cmpps_num"]}
  assert(c->xmm[0].d[0] == 0xFFFFFFFFU && c->xmm[0].d[1] == 0U);
  c->xmm[1].f[0] = 5.0f; c->ymm_hi[1].f[0] = 5.0f;
  c->xmm[2].f[0] = 2.0f; c->ymm_hi[2].f[0] = 9.0f;
  {stmts["vcmpps_num"]}
  assert(c->xmm[0].d[0] == 0xFFFFFFFFU && c->ymm_hi[0].d[0] == 0U);

  free(mem);
  return 0;
}}
'''
        with tempfile.TemporaryDirectory() as d:
            c_path = os.path.join(d, "audit_v11.c")
            bin_path = os.path.join(d, "audit_v11")
            with open(c_path, "w") as f:
                f.write(c_src)
            r = subprocess.run(["clang", "-O1", f"-I{rt_dir}", c_path, "-lm", "-o", bin_path],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, f"clang failed:\n{r.stderr}")
            rr = subprocess.run([bin_path], capture_output=True, text=True)
            self.assertEqual(rr.returncode, 0, f"runtime assert failed:\n{rr.stderr}")

    def test_prune_jump_table_requires_reg_flow(self):
        base = 0x180000000
        # mov ecx, [rdx + rax*4 + 0x20]; mov rbx, 0; jmp rbx (unrelated register -> NOT a jump table)
        fn = lift64.LiftedFunc(base, "fn", [
            lift64.Insn(base + 0x00, 7, "", "", "mov", ["ecx", "dword ptr [rdx + rax*4 + 0x20]"]),
            lift64.Insn(base + 0x07, 3, "", "", "mov", ["rbx", "0"]),
            lift64.Insn(base + 0x0a, 2, "", "", "jmp", ["rbx"]),
            lift64.Insn(base + 0x0c, 1, "", "", "ret", []),
            lift64.Insn(base + 0x20, 2, "", "", "xor", ["eax", "eax"]),
            lift64.Insn(base + 0x22, 1, "", "", "ret", []),
        ])
        lift64._prune_inline_jump_tables([fn], base, "pe64")
        self.assertEqual(fn.insns[-1].addr, base + 0x22)

    @unittest.skipUnless(x86dec.available(), "needs Capstone (brew install capstone)")
    def test_missed_ext_shard_pic_jt_and_preserves_explicit_missed(self):
        base = 0x180000000
        # 0x00: lea rdx, [rip + 0x19] -> table at 0x20
        # 0x07: movsxd rax, dword ptr [rdx + rcx*4]
        # 0x0b: add rax, rdx
        # 0x0e: jmp rax
        # 0x10: ret
        # 0x11: nop * 15
        # 0x20: 4 RVAs (0x12) that decode as add/adc
        pic_code = bytes.fromhex("488d1519000000" "4863048a" "4803c2" "ffe0" "c3") + b"\x90" * 15
        table = (0x12).to_bytes(4, "little") * 4
        with tempfile.TemporaryDirectory() as d:
            img = os.path.join(d, "pic.img")
            with open(img, "wb") as f:
                f.write(pic_code + table)
            mod = {
                "base": base, "map_addr": base, "image_path": img,
                "exec_ranges": [[base, base + len(pic_code) + len(table)]],
                "code_roots": [], "eh_funcs": [],
            }
            out = os.path.join(d, "ext.c")
            lift64._lift_missed_ext_shard(
                mod, out, "", [base], is_arch32=False, is_pe=True,
                u_sites=set(), u_ov={}, import_addrs=set(), seen_addrs=set(),
            )
            with open(out) as f:
                code = f.read()
        self.assertIn(f"L_{base + 0x10:x}:", code)
        self.assertNotIn(f"L_{base + 0x20:x}:", code)

        # #017: explicit missed target placed inside another function's jt_tail is preserved.
        # stub at 0x00 runs past 0x20 (table) to 0x2b; ref at 0x40 names table at 0x20;
        # fn1 at 0x28 is explicitly in `missed` (real func inside stub's pruned tail [0x20, 0x2b)).
        stub = b"\x90" * 0x1f + b"\xc3" + (0x12).to_bytes(4, "little") * 2 + bytes.fromhex("31c0c3")
        pad = b"\xcc" * (0x40 - len(stub))
        ref = bytes.fromhex("8b8c8220000000" "4803ca" "ffe1" "c3")
        blob = stub + pad + ref
        with tempfile.TemporaryDirectory() as d:
            img = os.path.join(d, "jt_keep.img")
            with open(img, "wb") as f:
                f.write(blob)
            mod = {
                "base": base, "map_addr": base, "image_path": img,
                "exec_ranges": [[base, base + len(blob)]],
                "code_roots": [], "eh_funcs": [],
            }
            out = os.path.join(d, "ext2.c")
            _, meta, _, _ = lift64._lift_missed_ext_shard(
                mod, out, "", [base, base + 0x28, base + 0x40], is_arch32=False, is_pe=True,
                u_sites=set(), u_ov={}, import_addrs=set(), seen_addrs=set(),
            )
        addrs = {a for a, _ in meta}
        self.assertIn(base, addrs)
        self.assertIn(base + 0x28, addrs)
        self.assertIn(base + 0x40, addrs)


if __name__ == "__main__":
    unittest.main()
