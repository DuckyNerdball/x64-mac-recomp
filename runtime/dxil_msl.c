#include "dxbc_msl.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* Pure-C SM6 DXIL (LLVM 3.7 bitstream) -> Apple Metal Shading Language translator.
 * Parses real LLVM 3.7 bitcode ('B','C',0xC0,0xDE) inside a DXIL container chunk
 * (TYPE_BLOCK, CONSTANTS_BLOCK, VALUE_SYMTAB_BLOCK, FUNCTION_BLOCK) and emits MSL
 * for Vertex, Pixel, and Compute shaders with zero external dependencies.
 */

typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} DxilSB;

static void dsb_appendf(DxilSB *sb, const char *fmt, ...) {
    va_list ap, again;
    va_start(ap, fmt);
    va_copy(again, ap);
    int n = vsnprintf(sb->data ? sb->data + sb->len : NULL, sb->cap - sb->len, fmt, ap);
    va_end(ap);
    if (n > 0 && sb->len + (size_t)n + 1 > sb->cap) {
        size_t ncap = sb->cap ? sb->cap * 2 : 4096;
        while (ncap < sb->len + (size_t)n + 1) ncap *= 2;
        sb->data = (char *)realloc(sb->data, ncap);
        sb->cap = ncap;
        vsnprintf(sb->data + sb->len, sb->cap - sb->len, fmt, again);
    }
    va_end(again);
    if (n > 0) sb->len += (size_t)n;
}

static uint32_t d_rd32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

/* ---- LLVM 3.7 Bitstream Reader ---- */
typedef struct {
    const uint8_t *buf;
    size_t         size_bits;
    size_t         pos;
} BitReader;

static int br_eof(const BitReader *r) { return r->pos >= r->size_bits; }

static uint64_t br_read(BitReader *r, unsigned nbits) {
    if (nbits == 0) return 0;
    if (nbits > 64) nbits = 64;
    uint64_t out = 0;
    for (unsigned i = 0; i < nbits && r->pos < r->size_bits; i++) {
        size_t byte_i = r->pos >> 3;
        unsigned bit_i = (unsigned)(r->pos & 7);
        if ((r->buf[byte_i] >> bit_i) & 1U) out |= (1ULL << i);
        r->pos++;
    }
    return out;
}

static uint64_t br_vbr(BitReader *r, unsigned width) {
    if (width < 2) width = 2;
    if (width > 64) width = 64;
    uint64_t out = 0;
    unsigned shift = 0;
    uint64_t mask = (1ULL << (width - 1)) - 1ULL;
    for (int iter = 0; iter < 12 && !br_eof(r); iter++) {
        uint64_t chunk = br_read(r, width);
        if (shift < 64) out |= (chunk & mask) << shift;
        if (!(chunk & (1ULL << (width - 1)))) break;
        if (shift >= 64 - (width - 1)) { shift = 64; }
        else { shift += (width - 1); }
    }
    return out;
}

static void br_align32(BitReader *r) {
    size_t rem = r->pos & 31;
    if (rem) r->pos += (32 - rem);
}

static char decode_char6(uint64_t v) {
    if (v < 26) return (char)('a' + v);
    if (v < 52) return (char)('A' + (v - 26));
    if (v < 62) return (char)('0' + (v - 52));
    if (v == 62) return '.';
    return '_';
}

typedef struct {
    uint8_t  enc; /* 0=lit, 1=fixed, 2=vbr, 3=array, 4=char6, 5=blob */
    uint64_t data;
} AbbrevOp;

typedef struct {
    AbbrevOp ops[32];
    int      nops;
} AbbrevDef;

typedef struct {
    uint32_t  block_id;
    unsigned  abbrev_len;
    AbbrevDef abbrevs[64];
    int       nabbrevs;
} BlockFrame;

#define DXIL_MAX_VALS 2048
typedef enum {
    DV_NONE = 0,
    DV_FLOAT,
    DV_INT,
    DV_BOOL,
    DV_FUNC,
    DV_FLOAT4,
} DxilValKind;

typedef struct {
    DxilValKind kind;
    int         is_const;
    int         from_cb;
    int         res_class; /* 0=SRV, 1=UAV, 2=CBV, 3=Sampler */
    uint32_t    res_reg;
    float       fval;
    int64_t     ival;
    char        expr[128];
    char        name[64];
} DxilVal;

typedef struct {
    DxilVal  vals[DXIL_MAX_VALS];
    uint8_t  declared[DXIL_MAX_VALS];
    int      nvals;
    int      global_end;
    int      cur_type_is_fp;
    int      type_is_fp[256];
    int      ntypes;
    int      emitted_stmts;
    uint32_t uav_mask;
    uint32_t cb_mask;
    uint32_t srv_mask;
    int      cur_bb;
    int      num_bbs;
    int      bb_cap;
    int      has_cfg;
    DxilSB   decls;
    DxilSB   phi_commits;
    DxilSB  *bb_body;
} DxilMod;

static DxilSB *dxil_cur_sb(DxilMod *m) {
    int idx = (m->cur_bb >= 0) ? m->cur_bb : 0;
    if (idx >= m->bb_cap) {
        int ncap = m->bb_cap ? m->bb_cap * 2 : 64;
        while (ncap <= idx) ncap *= 2;
        DxilSB *nb = (DxilSB *)realloc(m->bb_body, (size_t)ncap * sizeof(DxilSB));
        if (!nb) {
            if (!m->bb_body) return &m->decls;
            idx = m->bb_cap - 1;
        } else {
            memset(nb + m->bb_cap, 0, (size_t)(ncap - m->bb_cap) * sizeof(DxilSB));
            m->bb_body = nb;
            m->bb_cap = ncap;
        }
    }
    if (idx + 1 > m->num_bbs) m->num_bbs = idx + 1;
    return &m->bb_body[idx];
}

static void dxil_flush_phis(DxilMod *m) {
    if (m->phi_commits.len == 0 || !m->phi_commits.data) return;
    dsb_appendf(dxil_cur_sb(m), "%s", m->phi_commits.data);
    m->phi_commits.len = 0;
    m->phi_commits.data[0] = '\0';
}

static void dxil_ensure_decl(DxilMod *m, const char *ty, int vid) {
    if (vid < 0 || vid >= DXIL_MAX_VALS || m->declared[vid]) return;
    const char *init = (strcmp(ty, "float") == 0) ? "0.0f" :
                       (strcmp(ty, "float4") == 0) ? "float4(0.0)" :
                       (strcmp(ty, "bool") == 0) ? "false" : "0u";
    dsb_appendf(&m->decls, "    %s t_%d = %s;\n", ty, vid, init);
    m->declared[vid] = 1;
}

static void dxil_emit_assign(DxilMod *m, const char *ty, int dst, const char *rhs_fmt, ...) {
    char rhs[512];
    va_list ap;
    va_start(ap, rhs_fmt);
    vsnprintf(rhs, sizeof(rhs), rhs_fmt, ap);
    va_end(ap);
    dxil_ensure_decl(m, ty, dst);
    dsb_appendf(dxil_cur_sb(m), "    t_%d = %s;\n", dst, rhs);
    m->emitted_stmts++;
}

static void dxil_fmt_sem_attr(const DxbcSigElem *e, char *out, size_t cap) {
    char clean[32];
    size_t j = 0;
    for (size_t i = 0; e->semantic[i] && j + 1 < sizeof(clean); i++) {
        char c = e->semantic[i];
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_') clean[j++] = c;
    }
    clean[j] = '\0';
    if (!clean[0]) snprintf(out, cap, "loc%u", e->reg & 31U);
    else           snprintf(out, cap, "sem_%s_%u", clean, e->semantic_index);
}

static int64_t decode_signed_vbr(uint64_t u) {
    return (u & 1ULL) ? -(int64_t)(u >> 1) : (int64_t)(u >> 1);
}

static const char *dxil_val_expr(const DxilMod *m, int vid, char buf[64]) {
    if (vid < 0 || vid >= m->nvals) { snprintf(buf, 64, "0.0f"); return buf; }
    const DxilVal *v = &m->vals[vid];
    if (v->expr[0]) return v->expr;
    if (v->is_const) {
        if (v->kind == DV_FLOAT) {
            uint32_t bits;
            memcpy(&bits, &v->fval, 4);
            snprintf(buf, 64, "as_type<float>(0x%08Xu)", bits);
            return buf;
        }
        snprintf(buf, 64, "%lld", (long long)v->ival);
        return buf;
    }
    snprintf(buf, 64, "t_%d", vid);
    return buf;
}

static int dxil_rel_id(const DxilMod *m, uint64_t op) {
    int cur = m->nvals;
    return cur - (int)op;
}

static int dxil_call_is_void(int dxop, const char *fname) {
    if (dxop == 5 || dxop == 67 || dxop == 69 || dxop == 80 || dxop == 82 ||
        dxop == 106 || dxop == 140 || dxop == 142 || dxop == 143 || dxop == 144) return 1;
    return fname && (strncmp(fname, "dx.op.store", 11) == 0 ||
                     strncmp(fname, "dx.op.bufferStore", 17) == 0 ||
                     strncmp(fname, "dx.op.rawBufferStore", 20) == 0 ||
                     strncmp(fname, "dx.op.textureStore", 18) == 0 ||
                     strncmp(fname, "dx.op.barrier", 13) == 0 ||
                     strncmp(fname, "dx.op.discard", 13) == 0);
}

static void dxil_handle_record(DxilMod *m, uint32_t block_id, uint32_t code,
                               const uint64_t *ops, int nops, const DxbcTranslated *sig) {
    static const char ch4[4] = {'x', 'y', 'z', 'w'};
    if (block_id == 17 /* TYPE_BLOCK */) {
        if (code == 1 /* NUMENTRY */ || code == 19 /* STRUCT_NAME */) return;
        if (m->ntypes < 256) {
            /* FLOAT=3, DOUBLE=4, HALF=10 */
            m->type_is_fp[m->ntypes++] = (code == 3 || code == 4 || code == 10) ? 1 : 0;
        }
        return;
    }
    if (block_id == 8 /* MODULE_BLOCK */) {
        if ((code == 7 /* GLOBALVAR */ || code == 8 /* FUNCTION */ || code == 9 /* ALIAS */) &&
            m->nvals < DXIL_MAX_VALS) {
            DxilVal *v = &m->vals[m->nvals++];
            memset(v, 0, sizeof(*v));
            v->kind = (code == 8) ? DV_FUNC : DV_INT;
            m->global_end = m->nvals;
        }
        return;
    }
    if (block_id == 14 /* VALUE_SYMTAB_BLOCK */) {
        if (code == 1 /* VST_CODE_ENTRY */ && nops >= 2) {
            int vid = (int)ops[0];
            if (vid >= 0 && vid < m->nvals) {
                int len = nops - 1;
                if (len > 63) len = 63;
                for (int i = 0; i < len; i++) m->vals[vid].name[i] = (char)ops[i + 1];
                m->vals[vid].name[len] = '\0';
            }
        }
        return;
    }
    if (block_id == 11 /* CONSTANTS_BLOCK */) {
        if (code == 1 /* CST_CODE_SETTYPE */ && nops >= 1) {
            int tid = (int)ops[0];
            m->cur_type_is_fp = (tid >= 0 && tid < m->ntypes) ? m->type_is_fp[tid] : 0;
            return;
        }
        if (m->nvals >= DXIL_MAX_VALS) return;
        if (code == 2 /* NULL */ || code == 3 /* UNDEF */) {
            DxilVal *v = &m->vals[m->nvals++];
            memset(v, 0, sizeof(*v));
            v->kind = m->cur_type_is_fp ? DV_FLOAT : DV_INT;
            v->is_const = 1;
        } else if (code == 4 /* INTEGER */ && nops >= 1) {
            DxilVal *v = &m->vals[m->nvals++];
            memset(v, 0, sizeof(*v));
            v->kind = DV_INT;
            v->is_const = 1;
            v->ival = decode_signed_vbr(ops[0]);
        } else if (code == 6 /* FLOAT */ && nops >= 1) {
            DxilVal *v = &m->vals[m->nvals++];
            memset(v, 0, sizeof(*v));
            v->kind = DV_FLOAT;
            v->is_const = 1;
            uint32_t bits = (uint32_t)ops[0];
            memcpy(&v->fval, &bits, 4);
        } else {
            /* Keep LLVM ValueList index aligned for aggregate/data/CE constants */
            DxilVal *v = &m->vals[m->nvals++];
            memset(v, 0, sizeof(*v));
            v->kind = m->cur_type_is_fp ? DV_FLOAT : DV_INT;
            v->is_const = 1;
        }
        return;
    }
    if (block_id != 12 /* FUNCTION_BLOCK */) return;
    if (code != 16 /* PHI */) dxil_flush_phis(m);

    if (code == 1 /* DECLAREBLOCKS */) {
        if (nops >= 1 && ops[0] > 1) m->has_cfg = 1;
        return;
    }

    if (code == 2 /* BINOP */ && nops >= 3 && m->nvals < DXIL_MAX_VALS) {
        int a_id = dxil_rel_id(m, ops[0]);
        int b_id = dxil_rel_id(m, ops[1]);
        uint32_t bop = (uint32_t)ops[2];
        int is_int_bop = (bop >= 7 && bop <= 12);
        int a_cb = (a_id >= 0 && a_id < m->nvals) ? m->vals[a_id].from_cb : 0;
        int b_cb = (b_id >= 0 && b_id < m->nvals) ? m->vals[b_id].from_cb : 0;
        int is_fp = !is_int_bop && (
                    (a_id >= 0 && a_id < m->nvals && m->vals[a_id].kind == DV_FLOAT) ||
                    (b_id >= 0 && b_id < m->nvals && m->vals[b_id].kind == DV_FLOAT));
        char ba[64], bb[64], wa[96], wb[96];
        const char *sa = dxil_val_expr(m, a_id, ba);
        const char *sb = dxil_val_expr(m, b_id, bb);
        if (!is_fp && bop != 7 && bop != 8 && bop != 9) {
            if (a_cb) { snprintf(wa, sizeof(wa), "as_type<uint>(%s)", sa); sa = wa; }
            if (b_cb) { snprintf(wb, sizeof(wb), "as_type<uint>(%s)", sb); sb = wb; }
        }
        const char *op_str = "+";
        switch (bop) {
            case 0: op_str = "+"; break;
            case 1: op_str = "-"; break;
            case 2: op_str = "*"; break;
            case 3: case 4: op_str = "/"; break;
            case 5: case 6: op_str = "%"; break;
            case 7: op_str = "<<"; break;
            case 8: case 9: op_str = ">>"; break;
            case 10: op_str = "&"; break;
            case 11: op_str = "|"; break;
            case 12: op_str = "^"; break;
            default: op_str = "+"; break;
        }
        int dst = m->nvals++;
        DxilVal *dv = &m->vals[dst];
        memset(dv, 0, sizeof(*dv));
        dv->kind = is_fp ? DV_FLOAT : DV_INT;
        snprintf(dv->expr, sizeof(dv->expr), "t_%d", dst);
        if (is_fp && (bop == 5 || bop == 6))
            dxil_emit_assign(m, "float", dst, "fmod(%s, %s)", sa, sb);
        else if (!is_fp && bop == 4) /* SDIV */
            dxil_emit_assign(m, "uint", dst, "uint(as_type<int>(%s) / (as_type<int>(%s) ? as_type<int>(%s) : 1))", sa, sb, sb);
        else if (!is_fp && bop == 6) /* SREM */
            dxil_emit_assign(m, "uint", dst, "uint(as_type<int>(%s) %% (as_type<int>(%s) ? as_type<int>(%s) : 1))", sa, sb, sb);
        else if (bop == 7 || bop == 8 || bop == 9) {
            char ub[128];
            snprintf(ub, sizeof(ub), b_cb ? "as_type<uint>(%s)" : "uint(%s)", sb);
            if (bop == 9) { /* ASHR */
                char ia[128];
                snprintf(ia, sizeof(ia), a_cb ? "as_type<int>(%s)" : "as_type<int>(uint(%s))", sa);
                dxil_emit_assign(m, "uint", dst, "uint(%s >> (%s & 31u))", ia, ub);
            } else {
                char ua[128];
                snprintf(ua, sizeof(ua), a_cb ? "as_type<uint>(%s)" : "uint(%s)", sa);
                dxil_emit_assign(m, "uint", dst, "(%s %s (%s & 31u))", ua, bop == 7 ? "<<" : ">>", ub);
            }
        } else
            dxil_emit_assign(m, is_fp ? "float" : "uint", dst, "(%s %s %s)", sa, op_str, sb);
    } else if ((code == 28 || code == 9) /* CMP2 / CMP */ && nops >= 3 && m->nvals < DXIL_MAX_VALS) {
        int a_id = dxil_rel_id(m, ops[0]);
        int b_id = dxil_rel_id(m, ops[1]);
        uint32_t pred = (uint32_t)ops[2];
        char ba[64], bb[64];
        const char *sa = dxil_val_expr(m, a_id, ba);
        const char *sb = dxil_val_expr(m, b_id, bb);
        int dst = m->nvals++;
        DxilVal *dv = &m->vals[dst];
        memset(dv, 0, sizeof(*dv));
        dv->kind = DV_BOOL;
        snprintf(dv->expr, sizeof(dv->expr), "t_%d", dst);
        const char *cmp = "==";
        int is_signed = 0;
        switch (pred) {
            case 0:  dxil_emit_assign(m, "bool", dst, "false"); return;
            case 7:  dxil_emit_assign(m, "bool", dst, "(!isnan(float(%s)) && !isnan(float(%s)))", sa, sb); return;
            case 8:  dxil_emit_assign(m, "bool", dst, "(isnan(float(%s)) || isnan(float(%s)))", sa, sb); return;
            case 15: dxil_emit_assign(m, "bool", dst, "true");  return;
            case 1: case 9:  case 32: cmp = "=="; break;
            case 2: case 10: case 34: cmp = ">";  break;
            case 3: case 11: case 35: cmp = ">="; break;
            case 4: case 12: case 36: cmp = "<";  break;
            case 5: case 13: case 37: cmp = "<="; break;
            case 6: case 14: case 33: cmp = "!="; break;
            case 38: cmp = ">";  is_signed = 1; break;
            case 39: cmp = ">="; is_signed = 1; break;
            case 40: cmp = "<";  is_signed = 1; break;
            case 41: cmp = "<="; is_signed = 1; break;
            default: cmp = "!="; break;
        }
        int a_cb = (a_id >= 0 && a_id < m->nvals) ? m->vals[a_id].from_cb : 0;
        int b_cb = (b_id >= 0 && b_id < m->nvals) ? m->vals[b_id].from_cb : 0;
        char wa[96], wb[96];
        if (is_signed) {
            if (a_cb) { snprintf(wa, sizeof(wa), "as_type<int>(%s)", sa); sa = wa; }
            else      { snprintf(wa, sizeof(wa), "int(%s)", sa); sa = wa; }
            if (b_cb) { snprintf(wb, sizeof(wb), "as_type<int>(%s)", sb); sb = wb; }
            else      { snprintf(wb, sizeof(wb), "int(%s)", sb); sb = wb; }
            dxil_emit_assign(m, "bool", dst, "(%s %s %s)", sa, cmp, sb);
        } else if (pred >= 32) {
            snprintf(wa, sizeof(wa), a_cb ? "as_type<uint>(%s)" : "uint(%s)", sa);
            snprintf(wb, sizeof(wb), b_cb ? "as_type<uint>(%s)" : "uint(%s)", sb);
            dxil_emit_assign(m, "bool", dst, "((%s) %s (%s))", wa, cmp, wb);
        } else {
            dxil_emit_assign(m, "bool", dst, "((%s) %s (%s))", sa, cmp, sb);
        }
    } else if (code == 16 /* PHI */ && nops >= 3 && m->nvals < DXIL_MAX_VALS) {
        m->has_cfg = 1;
        int tid = (int)ops[0];
        int is_fp = (tid >= 0 && tid < m->ntypes) ? m->type_is_fp[tid] : 0;
        const char *ty = is_fp ? "float" : "uint";
        const char *zero = is_fp ? "0.0f" : "0u";
        int cur = m->nvals;
        int dst = m->nvals++;
        DxilVal *dv = &m->vals[dst];
        memset(dv, 0, sizeof(*dv));
        dv->kind = is_fp ? DV_FLOAT : DV_INT;
        snprintf(dv->expr, sizeof(dv->expr), "t_%d", dst);
        dxil_ensure_decl(m, ty, dst);
        DxilSB *bsb = dxil_cur_sb(m);
        dsb_appendf(bsb, "    %s _phi_%d = t_%d;\n", ty, dst, dst);
        for (int i = 1; i + 1 < nops; i += 2) {
            int vid = cur - (int)decode_signed_vbr(ops[i]);
            uint32_t from_bb = (uint32_t)ops[i + 1];
            char bv[64];
            const char *sv = zero;
            if (vid >= 0 && vid < m->nvals) {
                sv = dxil_val_expr(m, vid, bv);
            } else if (vid >= m->nvals && vid < DXIL_MAX_VALS) {
                dxil_ensure_decl(m, ty, vid);
                snprintf(bv, sizeof(bv), "t_%d", vid);
                sv = bv;
            }
            dsb_appendf(bsb, "    %sif (_prev_bb == %uu) { _phi_%d = %s; }\n", (i == 1) ? "" : "else ", from_bb, dst, sv);
        }
        dsb_appendf(&m->phi_commits, "    t_%d = _phi_%d;\n", dst, dst);
        m->emitted_stmts++;
    } else if (code == 11 /* BR */ && nops >= 1) {
        m->has_cfg = 1;
        DxilSB *bsb = dxil_cur_sb(m);
        if (nops >= 3) {
            uint32_t t_bb = (uint32_t)ops[0];
            uint32_t f_bb = (uint32_t)ops[1];
            int c_id = dxil_rel_id(m, ops[2]);
            char bc[64];
            dsb_appendf(bsb, "    _prev_bb = %uu; _bb = (%s) ? %uu : %uu; break;\n",
                        (uint32_t)m->cur_bb, dxil_val_expr(m, c_id, bc), t_bb, f_bb);
        } else {
            uint32_t d_bb = (uint32_t)ops[0];
            dsb_appendf(bsb, "    _prev_bb = %uu; _bb = %uu; break;\n", (uint32_t)m->cur_bb, d_bb);
        }
        m->cur_bb++;
        m->emitted_stmts++;
    } else if (code == 10 /* RET */ || code == 15 /* UNREACHABLE */) {
        if (m->has_cfg) {
            dsb_appendf(dxil_cur_sb(m), "    _bb = 0xFFFFFFFFu; break;\n");
            m->cur_bb++;
            m->emitted_stmts++;
        }
    } else if (code == 3 /* CAST */ && nops >= 3 && m->nvals < DXIL_MAX_VALS) {
        int a_id = dxil_rel_id(m, ops[0]);
        int dst_tid = (int)ops[1];
        uint32_t cop = (uint32_t)ops[2];
        int src_fp = (a_id >= 0 && a_id < m->nvals) &&
                     (m->vals[a_id].kind == DV_FLOAT || m->vals[a_id].from_cb);
        char ba[64];
        const char *sa = dxil_val_expr(m, a_id, ba);
        int dst = m->nvals++;
        DxilVal *dv = &m->vals[dst];
        memset(dv, 0, sizeof(*dv));
        if (cop == 11 /* BITCAST */) {
            int dst_fp = (dst_tid >= 0 && dst_tid < m->ntypes) ? m->type_is_fp[dst_tid] : 0;
            dv->kind = dst_fp ? DV_FLOAT : DV_INT;
            snprintf(dv->expr, sizeof(dv->expr), "t_%d", dst);
            dxil_emit_assign(m, dst_fp ? "float" : "uint", dst,
                             dst_fp ? "as_type<float>(%s)" : "as_type<uint>(%s)", sa);
        } else if (cop == 5 /* UITOFP */) {
            dv->kind = DV_FLOAT;
            snprintf(dv->expr, sizeof(dv->expr), "t_%d", dst);
            dxil_emit_assign(m, "float", dst, src_fp ? "float(as_type<uint>(%s))" : "float(uint(%s))", sa);
        } else if (cop == 6 /* SITOFP */) {
            dv->kind = DV_FLOAT;
            snprintf(dv->expr, sizeof(dv->expr), "t_%d", dst);
            dxil_emit_assign(m, "float", dst, src_fp ? "float(as_type<int>(%s))" : "float(int(%s))", sa);
        } else if (cop == 7 || cop == 8 /* FPTRUNC / FPEXT */) {
            dv->kind = DV_FLOAT;
            snprintf(dv->expr, sizeof(dv->expr), "t_%d", dst);
            dxil_emit_assign(m, "float", dst, "float(%s)", sa);
        } else if (cop == 4 /* FPTOSI */) {
            dv->kind = DV_INT;
            snprintf(dv->expr, sizeof(dv->expr), "t_%d", dst);
            dxil_emit_assign(m, "uint", dst, "uint(int(%s))", sa);
        } else {
            dv->kind = DV_INT;
            snprintf(dv->expr, sizeof(dv->expr), "t_%d", dst);
            dxil_emit_assign(m, "uint", dst, "uint(%s)", sa);
        }
    } else if (code == 26 /* EXTRACTVAL */ && nops >= 2 && m->nvals < DXIL_MAX_VALS) {
        int agg_id = dxil_rel_id(m, ops[0]);
        uint32_t idx = (uint32_t)ops[1];
        char ba[64];
        const char *sa = dxil_val_expr(m, agg_id, ba);
        int dst = m->nvals++;
        DxilVal *dv = &m->vals[dst];
        memset(dv, 0, sizeof(*dv));
        dv->kind = DV_FLOAT;
        dv->from_cb = (agg_id >= 0 && agg_id < m->nvals) ? m->vals[agg_id].from_cb : 0;
        snprintf(dv->expr, sizeof(dv->expr), "(%s).%c", sa, ch4[idx & 3U]);
    } else if ((code == 5 || code == 29) /* SELECT / VSELECT */ && nops >= 3 && m->nvals < DXIL_MAX_VALS) {
        int a_id = dxil_rel_id(m, ops[0]);
        int b_id = dxil_rel_id(m, ops[1]);
        int c_id = dxil_rel_id(m, ops[2]);
        char ba[64], bb[64], bc[64];
        int dst = m->nvals++;
        DxilVal *dv = &m->vals[dst];
        memset(dv, 0, sizeof(*dv));
        dv->kind = (a_id >= 0 && a_id < m->nvals) ? m->vals[a_id].kind : DV_FLOAT;
        snprintf(dv->expr, sizeof(dv->expr), "t_%d", dst);
        dxil_emit_assign(m, dv->kind == DV_FLOAT ? "float" : "uint", dst,
                         "(%s) ? (%s) : (%s)",
                         dxil_val_expr(m, c_id, bc), dxil_val_expr(m, a_id, ba), dxil_val_expr(m, b_id, bb));
    } else if (code == 34 /* CALL */ && nops >= 3) {
        /* LLVM 3.7 CALL: [paramattr, ccinfo, (opt fnty), fnid, arg0, arg1, ...] */
        int arg_start = 3;
        if ((ops[1] & (1ULL << 15)) && nops >= 4) arg_start = 4; /* explicit function type bit */
        int fn_id = dxil_rel_id(m, ops[arg_start - 1]);
        const char *fname = (fn_id >= 0 && fn_id < m->nvals) ? m->vals[fn_id].name : "";
        int nargs = nops - arg_start;
        int dxop = -1;
        if (nargs >= 1) {
            int op_vid = dxil_rel_id(m, ops[arg_start]);
            if (op_vid >= 0 && op_vid < m->nvals && m->vals[op_vid].is_const) {
                dxop = (int)m->vals[op_vid].ival;
            }
        }
        /* Match DXIL intrinsic by opcode or name */
        if ((dxop == 4 || strncmp(fname, "dx.op.loadInput", 15) == 0) && nargs >= 4 && m->nvals < DXIL_MAX_VALS) {
            int id_vid = dxil_rel_id(m, ops[arg_start + 1]);
            int col_vid = dxil_rel_id(m, ops[arg_start + 3]);
            uint32_t row = (id_vid >= 0 && id_vid < m->nvals) ? (uint32_t)m->vals[id_vid].ival : 0;
            uint32_t col = (col_vid >= 0 && col_vid < m->nvals) ? (uint32_t)m->vals[col_vid].ival : 0;
            uint32_t reg = (row < (uint32_t)sig->num_inputs) ? sig->inputs[row].reg : row;
            int dst = m->nvals++;
            DxilVal *dv = &m->vals[dst];
            memset(dv, 0, sizeof(*dv));
            dv->kind = DV_FLOAT;
            snprintf(dv->expr, sizeof(dv->expr), "t_%d", dst);
            dxil_emit_assign(m, "float", dst, "in.v%u.%c", reg & 31U, ch4[col & 3U]);
        } else if ((dxop == 5 || strncmp(fname, "dx.op.storeOutput", 17) == 0) && nargs >= 5) {
            int id_vid = dxil_rel_id(m, ops[arg_start + 1]);
            int col_vid = dxil_rel_id(m, ops[arg_start + 3]);
            int val_vid = dxil_rel_id(m, ops[arg_start + 4]);
            uint32_t row = (id_vid >= 0 && id_vid < m->nvals) ? (uint32_t)m->vals[id_vid].ival : 0;
            uint32_t col = (col_vid >= 0 && col_vid < m->nvals) ? (uint32_t)m->vals[col_vid].ival : 0;
            uint32_t reg = (row < (uint32_t)sig->num_outputs) ? sig->outputs[row].reg : row;
            char bv[64];
            dsb_appendf(dxil_cur_sb(m), "    o%u.%c = %s;\n", reg & 31U, ch4[col & 3U], dxil_val_expr(m, val_vid, bv));
            m->emitted_stmts++;
        } else if ((dxop >= 6 && dxop <= 30) && nargs >= 2 && m->nvals < DXIL_MAX_VALS) {
            int a_vid = dxil_rel_id(m, ops[arg_start + 1]);
            char ba[64];
            const char *sa = dxil_val_expr(m, a_vid, ba);
            int dst = m->nvals++;
            DxilVal *dv = &m->vals[dst];
            memset(dv, 0, sizeof(*dv));
            snprintf(dv->expr, sizeof(dv->expr), "t_%d", dst);
            if (dxop >= 8 && dxop <= 11) {
                const char *fn = (dxop == 8) ? "isnan" : (dxop == 9 ? "isinf" : (dxop == 10 ? "isfinite" : "isnormal"));
                dv->kind = DV_BOOL;
                dxil_emit_assign(m, "bool", dst, "%s(float(%s))", fn, sa);
            } else if (dxop == 30 /* Bfrev */) {
                int a_fp = (a_vid >= 0 && a_vid < m->nvals) &&
                           (m->vals[a_vid].kind == DV_FLOAT || m->vals[a_vid].from_cb);
                dv->kind = DV_INT;
                dxil_emit_assign(m, "uint", dst, a_fp ? "reverse_bits(as_type<uint>(%s))" : "reverse_bits(uint(%s))", sa);
            } else {
                const char *fn = "abs";
                switch (dxop) {
                    case 6: fn = "abs"; break; case 7: fn = "saturate"; break;
                    case 12: fn = "cos"; break; case 13: fn = "sin"; break; case 14: fn = "tan"; break;
                    case 15: fn = "acos"; break; case 16: fn = "asin"; break; case 17: fn = "atan"; break;
                    case 18: fn = "cosh"; break; case 19: fn = "sinh"; break; case 20: fn = "tanh"; break;
                    case 21: fn = "exp2"; break; case 22: fn = "fract"; break; case 23: fn = "log2"; break;
                    case 24: fn = "sqrt"; break; case 25: fn = "rsqrt"; break;
                    case 26: fn = "rint"; break; case 27: fn = "floor"; break;
                    case 28: fn = "ceil"; break; case 29: fn = "trunc"; break;
                    default: fn = "float"; break;
                }
                dv->kind = DV_FLOAT;
                dxil_emit_assign(m, "float", dst, "%s(%s)", fn, sa);
            }
        } else if ((dxop == 35 || dxop == 36) && nargs >= 3 && m->nvals < DXIL_MAX_VALS) {
            int a_vid = dxil_rel_id(m, ops[arg_start + 1]), b_vid = dxil_rel_id(m, ops[arg_start + 2]);
            char ba[64], bb[64];
            int dst = m->nvals++;
            DxilVal *dv = &m->vals[dst];
            memset(dv, 0, sizeof(*dv));
            dv->kind = DV_FLOAT;
            snprintf(dv->expr, sizeof(dv->expr), "t_%d", dst);
            dxil_emit_assign(m, "float", dst, "%s(%s, %s)", dxop == 35 ? "max" : "min",
                             dxil_val_expr(m, a_vid, ba), dxil_val_expr(m, b_vid, bb));
        } else if ((dxop == 46 || dxop == 47) && nargs >= 4 && m->nvals < DXIL_MAX_VALS) {
            int a_vid = dxil_rel_id(m, ops[arg_start + 1]), b_vid = dxil_rel_id(m, ops[arg_start + 2]), c_vid = dxil_rel_id(m, ops[arg_start + 3]);
            char ba[64], bb[64], bc[64];
            int dst = m->nvals++;
            DxilVal *dv = &m->vals[dst];
            memset(dv, 0, sizeof(*dv));
            dv->kind = DV_FLOAT;
            snprintf(dv->expr, sizeof(dv->expr), "t_%d", dst);
            dxil_emit_assign(m, "float", dst, "fma(%s, %s, %s)",
                             dxil_val_expr(m, a_vid, ba), dxil_val_expr(m, b_vid, bb), dxil_val_expr(m, c_vid, bc));
        } else if ((dxop == 93 || dxop == 94 || dxop == 95 || dxop == 96) && m->nvals < DXIL_MAX_VALS) {
            uint32_t comp = 0;
            if (nargs >= 2) {
                int cv = dxil_rel_id(m, ops[arg_start + 1]);
                if (cv >= 0 && cv < m->nvals) comp = (uint32_t)m->vals[cv].ival;
            }
            int dst = m->nvals++;
            DxilVal *dv = &m->vals[dst];
            memset(dv, 0, sizeof(*dv));
            dv->kind = DV_INT;
            snprintf(dv->expr, sizeof(dv->expr), "t_%d", dst);
            if (dxop == 96) dxil_emit_assign(m, "uint", dst, "_gidx");
            else dxil_emit_assign(m, "uint", dst, "%s.%c",
                                  dxop == 93 ? "_tid" : (dxop == 94 ? "_gid" : "_gtid"), ch4[comp & 3U]);
        } else if (dxop == 80 /* barrier */) {
            dsb_appendf(dxil_cur_sb(m), "    threadgroup_barrier(mem_flags::mem_threadgroup);\n");
            m->emitted_stmts++;
        } else if ((dxop == 68 || dxop == 139) /* bufferLoad / rawBufferLoad */ && nargs >= 3 && m->nvals < DXIL_MAX_VALS) {
            int h_vid = dxil_rel_id(m, ops[arg_start + 1]);
            int idx_vid = dxil_rel_id(m, ops[arg_start + 2]);
            int is_srv = (h_vid >= 0 && h_vid < m->nvals && m->vals[h_vid].res_class == 0);
            uint32_t reg = (h_vid >= 0 && h_vid < m->nvals) ? m->vals[h_vid].res_reg : 0U;
            if (is_srv) { if (reg >= 32) reg = 0; m->srv_mask |= (1U << reg); }
            else        { if (reg >= 8)  reg = 0; m->uav_mask |= (1U << reg); }
            char bi[64];
            const char *pfx = is_srv ? "tb" : "u";
            const char *idx_expr = dxil_val_expr(m, idx_vid, bi);
            int dst = m->nvals++;
            DxilVal *dv = &m->vals[dst];
            memset(dv, 0, sizeof(*dv));
            dv->kind = DV_FLOAT4;
            dv->from_cb = 1;
            snprintf(dv->expr, sizeof(dv->expr), "t_%d", dst);
            if (dxop == 139)
                dxil_emit_assign(m, "float4", dst, "as_type<float4>(uint4(%s%u[(uint(%s) >> 2)], %s%u[(uint(%s) >> 2) + 1u], %s%u[(uint(%s) >> 2) + 2u], %s%u[(uint(%s) >> 2) + 3u]))",
                                 pfx, reg, idx_expr, pfx, reg, idx_expr, pfx, reg, idx_expr, pfx, reg, idx_expr);
            else
                dxil_emit_assign(m, "float4", dst, "as_type<float4>(uint4(%s%u[(%s)], %s%u[(%s) + 1u], %s%u[(%s) + 2u], %s%u[(%s) + 3u]))",
                                 pfx, reg, idx_expr, pfx, reg, idx_expr, pfx, reg, idx_expr, pfx, reg, idx_expr);
        } else if ((dxop == 69 || dxop == 140) /* bufferStore / rawBufferStore */ && nargs >= 5) {
            int h_vid = dxil_rel_id(m, ops[arg_start + 1]);
            int idx_vid = dxil_rel_id(m, ops[arg_start + 2]);
            uint32_t reg = (h_vid >= 0 && h_vid < m->nvals) ? m->vals[h_vid].res_reg : 0U;
            if (reg >= 8) reg = 0;
            m->uav_mask |= (1U << reg);
            char bi[64], bv[64];
            const char *idx_expr = dxil_val_expr(m, idx_vid, bi);
            uint32_t wmask = 1U;
            if (nargs >= 9) {
                int m_vid = dxil_rel_id(m, ops[arg_start + 8]);
                if (m_vid >= 0 && m_vid < m->nvals && m->vals[m_vid].is_const)
                    wmask = (uint32_t)m->vals[m_vid].ival & 0xFU;
                if (!wmask) wmask = 1U;
            }
            for (int lane = 0; lane < 4 && (arg_start + 4 + lane) < nops; lane++) {
                if (!(wmask & (1U << lane))) continue;
                int val_vid = dxil_rel_id(m, ops[arg_start + 4 + lane]);
                if (dxop == 140)
                    dsb_appendf(dxil_cur_sb(m), "    u%u[(uint(%s) >> 2) + %du] = as_type<uint>(%s);\n",
                                reg, idx_expr, lane, dxil_val_expr(m, val_vid, bv));
                else
                    dsb_appendf(dxil_cur_sb(m), "    u%u[(%s) + %du] = as_type<uint>(%s);\n",
                                reg, idx_expr, lane, dxil_val_expr(m, val_vid, bv));
            }
            m->emitted_stmts++;
        } else if (dxop == 59 /* cbufferLoadLegacy */ && nargs >= 3 && m->nvals < DXIL_MAX_VALS) {
            int h_vid = dxil_rel_id(m, ops[arg_start + 1]);
            int reg_vid = dxil_rel_id(m, ops[arg_start + 2]);
            uint32_t reg = (h_vid >= 0 && h_vid < m->nvals) ? m->vals[h_vid].res_reg : 0U;
            if (reg >= 14) reg = 0;
            char br[64];
            m->cb_mask |= (1U << reg);
            int dst = m->nvals++;
            DxilVal *dv = &m->vals[dst];
            memset(dv, 0, sizeof(*dv));
            dv->kind = DV_FLOAT4;
            dv->from_cb = 1;
            snprintf(dv->expr, sizeof(dv->expr), "t_%d", dst);
            dxil_emit_assign(m, "float4", dst, "cb%u[(%s)]", reg, dxil_val_expr(m, reg_vid, br));
        } else if ((dxop == 57 || strncmp(fname, "dx.op.createHandle", 18) == 0) && m->nvals < DXIL_MAX_VALS) {
            /* Handle token occupies a ValueList slot without emitting runtime code */
            DxilVal *dv = &m->vals[m->nvals++];
            memset(dv, 0, sizeof(*dv));
            dv->kind = DV_INT;
            dv->is_const = 1;
            dv->res_class = 2;
            if (nargs >= 2) {
                int cv = dxil_rel_id(m, ops[arg_start + 1]);
                if (cv >= 0 && cv < m->nvals && m->vals[cv].is_const) dv->res_class = (int)m->vals[cv].ival;
            }
            if (nargs >= 4) {
                int iv = dxil_rel_id(m, ops[arg_start + 3]);
                if (iv >= 0 && iv < m->nvals && m->vals[iv].is_const) dv->res_reg = (uint32_t)m->vals[iv].ival;
            } else if (nargs >= 3) {
                int rv = dxil_rel_id(m, ops[arg_start + 2]);
                if (rv >= 0 && rv < m->nvals && m->vals[rv].is_const) dv->res_reg = (uint32_t)m->vals[rv].ival;
            }
        } else if (!dxil_call_is_void(dxop, fname) && m->nvals < DXIL_MAX_VALS) {
            DxilVal *dv = &m->vals[m->nvals++];
            memset(dv, 0, sizeof(*dv));
            dv->kind = DV_FLOAT;
            dv->is_const = 1;
        }
    }
}

static void parse_llvm_bitstream(const uint8_t *bc, size_t bc_sz, DxilMod *mod, const DxbcTranslated *sig) {
    if (!bc || bc_sz < 8) return;
    if (bc[0] != 'B' || bc[1] != 'C' || bc[2] != 0xC0 || bc[3] != 0xDE) return;

    BitReader r = { bc, bc_sz * 8, 32 }; /* skip 4-byte BC magic */
    BlockFrame *stack = (BlockFrame *)calloc(16, sizeof(BlockFrame));
    AbbrevDef (*bi_abbrevs)[64] = (AbbrevDef (*)[64])calloc(32, sizeof(*bi_abbrevs));
    int bi_nabbrevs[32] = {0};
    uint32_t bi_target_bid = 0;
    if (!stack || !bi_abbrevs) { free(stack); free(bi_abbrevs); return; }
    int sp = 0;
    stack[0].abbrev_len = 2;

    uint64_t rec[128];
    while (!br_eof(&r) && sp >= 0) {
        BlockFrame *cur = &stack[sp];
        uint32_t abbrev_id = (uint32_t)br_read(&r, cur->abbrev_len);
        if (abbrev_id == 0 /* END_BLOCK */) {
            br_align32(&r);
            if (sp > 0) {
                if (stack[sp].block_id == 11 /* CONSTANTS_BLOCK */ && sp >= 1 && stack[sp - 1].block_id == 8) {
                    mod->global_end = mod->nvals;
                } else if (stack[sp].block_id == 12 /* FUNCTION_BLOCK */) {
                    dxil_flush_phis(mod);
                    mod->nvals = mod->global_end;
                    mod->cur_bb = 0;
                }
                sp--;
            } else break;
        } else if (abbrev_id == 1 /* ENTER_SUBBLOCK */) {
            uint32_t bid = (uint32_t)br_vbr(&r, 8);
            unsigned new_ab = (unsigned)br_vbr(&r, 4);
            br_align32(&r);
            uint32_t blen_words = (uint32_t)br_read(&r, 32);
            size_t end_bit = r.pos + (size_t)blen_words * 32;
            if (bid == 15 || bid == 16 || sp + 1 >= 16) {
                /* Skip METADATA / unsupported deep blocks cleanly */
                r.pos = (end_bit <= r.size_bits) ? end_bit : r.size_bits;
            } else {
                sp++;
                memset(&stack[sp], 0, sizeof(stack[sp]));
                stack[sp].block_id = bid;
                stack[sp].abbrev_len = new_ab ? new_ab : 2;
                if (bid > 0 && bid < 32 && bi_nabbrevs[bid] > 0) {
                    stack[sp].nabbrevs = bi_nabbrevs[bid];
                    memcpy(stack[sp].abbrevs, bi_abbrevs[bid], (size_t)bi_nabbrevs[bid] * sizeof(AbbrevDef));
                }
            }
        } else if (abbrev_id == 2 /* DEFINE_ABBREV */) {
            uint32_t nops = (uint32_t)br_vbr(&r, 5);
            AbbrevDef def;
            memset(&def, 0, sizeof(def));
            for (uint32_t i = 0; i < nops; i++) {
                uint64_t is_lit = br_read(&r, 1);
                AbbrevOp op = {0, 0};
                if (is_lit) {
                    op.enc = 0;
                    op.data = br_vbr(&r, 8);
                } else {
                    uint32_t enc = (uint32_t)br_read(&r, 3);
                    op.enc = (uint8_t)enc;
                    if (enc == 1 || enc == 2) op.data = br_vbr(&r, 5);
                }
                if (def.nops < 32) def.ops[def.nops++] = op;
            }
            if (cur->block_id == 0 /* BLOCKINFO */) {
                if (bi_target_bid < 32 && bi_nabbrevs[bi_target_bid] < 64)
                    bi_abbrevs[bi_target_bid][bi_nabbrevs[bi_target_bid]++] = def;
            } else if (cur->nabbrevs < 64) {
                cur->abbrevs[cur->nabbrevs++] = def;
            }
        } else if (abbrev_id == 3 /* UNABBREV_RECORD */) {
            uint32_t code = (uint32_t)br_vbr(&r, 6);
            uint32_t nops = (uint32_t)br_vbr(&r, 6);
            int n = 0;
            for (uint32_t i = 0; i < nops; i++) {
                uint64_t v = br_vbr(&r, 6);
                if (n < 128) rec[n++] = v;
            }
            if (cur->block_id == 0 /* BLOCKINFO */) {
                if (code == 1 /* SETBID */ && n >= 1) bi_target_bid = (uint32_t)rec[0];
            } else {
                dxil_handle_record(mod, cur->block_id, code, rec, n, sig);
            }
        } else {
            int idx = (int)abbrev_id - 4;
            if (idx < 0 || idx >= cur->nabbrevs) break;
            const AbbrevDef *def = &cur->abbrevs[idx];
            int n = 0;
            for (int i = 0; i < def->nops; i++) {
                const AbbrevOp *ao = &def->ops[i];
                if (ao->enc == 0) {
                    if (n < 128) rec[n++] = ao->data;
                } else if (ao->enc == 1) {
                    uint64_t v = br_read(&r, (unsigned)ao->data);
                    if (n < 128) rec[n++] = v;
                } else if (ao->enc == 2) {
                    uint64_t v = br_vbr(&r, (unsigned)ao->data);
                    if (n < 128) rec[n++] = v;
                } else if (ao->enc == 4) {
                    uint64_t v = (uint64_t)(unsigned char)decode_char6(br_read(&r, 6));
                    if (n < 128) rec[n++] = v;
                } else if (ao->enc == 3 && i + 1 < def->nops) {
                    uint32_t cnt = (uint32_t)br_vbr(&r, 6);
                    const AbbrevOp *el = &def->ops[++i];
                    for (uint32_t k = 0; k < cnt; k++) {
                        uint64_t v = 0;
                        if (el->enc == 1) v = br_read(&r, (unsigned)el->data);
                        else if (el->enc == 2) v = br_vbr(&r, (unsigned)el->data);
                        else if (el->enc == 4) v = (uint64_t)(unsigned char)decode_char6(br_read(&r, 6));
                        if (n < 128) rec[n++] = v;
                    }
                } else if (ao->enc == 5) {
                    uint32_t cnt = (uint32_t)br_vbr(&r, 6);
                    br_align32(&r);
                    r.pos += (size_t)cnt * 8;
                    br_align32(&r);
                }
            }
            if (n >= 1) dxil_handle_record(mod, cur->block_id, (uint32_t)rec[0], rec + 1, n - 1, sig);
        }
    }
    free(stack);
    free(bi_abbrevs);
}

static void dxil_emit_function_body(DxilSB *sb, const DxilMod *mod) {
    if (mod->decls.data) dsb_appendf(sb, "%s", mod->decls.data);
    if (!mod->has_cfg || mod->num_bbs <= 1) {
        if (mod->bb_body && mod->bb_cap > 0 && mod->bb_body[0].data) dsb_appendf(sb, "%s", mod->bb_body[0].data);
        return;
    }
    dsb_appendf(sb, "    uint _bb = 0u, _prev_bb = 0xFFFFFFFFu;\n");
    dsb_appendf(sb, "    for (uint _iter = 0u; _iter < 65536u && _bb != 0xFFFFFFFFu; _iter++) {\n");
    dsb_appendf(sb, "        switch (_bb) {\n");
    int nb = mod->num_bbs < mod->bb_cap ? mod->num_bbs : mod->bb_cap;
    for (int b = 0; b < nb; b++) {
        dsb_appendf(sb, "        case %uu: {\n", (uint32_t)b);
        if (mod->bb_body[b].data) dsb_appendf(sb, "%s", mod->bb_body[b].data);
        dsb_appendf(sb, "            _bb = 0xFFFFFFFFu; break;\n        }\n");
    }
    dsb_appendf(sb, "        default: _bb = 0xFFFFFFFFu; break;\n        }\n    }\n");
}

static void dxil_append_buf_args(DxilSB *sb, DxilMod *mod, DxbcTranslated *out, int is_vs) {
    uint8_t next_slot = is_vs ? 16 : 0;
    if (!is_vs) {
        for (uint32_t k = 0; k < 8 && next_slot <= 30; k++) {
            if (!(mod->uav_mask & (1U << k))) continue;
            dsb_appendf(sb, ", device uint *u%u [[buffer(%u)]]", k, next_slot);
            out->uav_buf_reg[out->uav_buf_n] = (uint8_t)k;
            out->uav_buf_slot[out->uav_buf_n++] = next_slot++;
        }
        for (uint32_t k = 0; k < 32 && next_slot <= 30 && out->srv_buf_n < 16; k++) {
            if (!(mod->srv_mask & (1U << k))) continue;
            dsb_appendf(sb, ", const device uint *tb%u [[buffer(%u)]]", k, next_slot);
            out->srv_buf_reg[out->srv_buf_n] = (uint8_t)k;
            out->srv_buf_slot[out->srv_buf_n++] = next_slot++;
        }
    }
    for (uint32_t k = 0; k < 14 && next_slot <= 30; k++) {
        if (!(mod->cb_mask & (1U << k))) continue;
        dsb_appendf(sb, ", constant float4 *cb%u [[buffer(%u)]]", k, next_slot);
        out->cb_buf_reg[out->cb_buf_n] = (uint8_t)k;
        out->cb_buf_slot[out->cb_buf_n++] = next_slot++;
    }
}

static void dxil_fmt_field(const char *pfx, uint32_t r, int elem_i, uint32_t *seen, char out[24]) {
    if (*seen & (1U << r)) snprintf(out, 24, "%s%u_%d", pfx, r, elem_i);
    else { *seen |= (1U << r); snprintf(out, 24, "%s%u", pfx, r); }
}

int dxil_to_msl(const uint8_t *dxil_chunk, size_t dxil_size, DxbcTranslated *out) {
    if (!dxil_chunk || dxil_size < 24) return -2;
    uint32_t prog_ver = d_rd32(dxil_chunk + 0);
    uint32_t stype = (prog_ver >> 16) & 0xFFFFU;
    out->is_pixel = (stype == 0) ? 1 : 0;
    out->is_compute = (stype == 5) ? 1 : 0;
    out->cs_threads[0] = 1; out->cs_threads[1] = 1; out->cs_threads[2] = 1;

    /* Locate LLVM 3.7 bitcode inside DxilProgramHeader */
    uint32_t bc_off = d_rd32(dxil_chunk + 16);
    uint32_t bc_sz  = d_rd32(dxil_chunk + 20);
    DxilMod *mod = (DxilMod *)calloc(1, sizeof(DxilMod));
    if (8ULL + bc_off + bc_sz <= dxil_size && bc_sz >= 8) {
        parse_llvm_bitstream(dxil_chunk + 8 + bc_off, bc_sz, mod, out);
    }

    DxilSB sb = {0};
    dsb_appendf(&sb, "#include <metal_stdlib>\nusing namespace metal;\n\n");

    if (out->is_compute) {
        dsb_appendf(&sb, "kernel void cs_main(uint3 _tid [[thread_position_in_grid]], "
                         "uint3 _gid [[threadgroup_position_in_grid]], "
                         "uint3 _gtid [[thread_position_in_threadgroup]], "
                         "uint _gidx [[thread_index_in_threadgroup]]");
        dxil_append_buf_args(&sb, mod, out, 0);
        dsb_appendf(&sb, ") {\n");
        if (mod->emitted_stmts > 0) dxil_emit_function_body(&sb, mod);
        dsb_appendf(&sb, "}\n");
    } else if (!out->is_pixel) {
        dsb_appendf(&sb, "struct VSIn {\n");
        uint32_t seen_in = 0, seen_out = 0;
        for (int i = 0; i < out->num_inputs; i++) {
            uint32_t r = out->inputs[i].reg & 31U;
            if (seen_in & (1U << r)) continue;
            seen_in |= (1U << r);
            dsb_appendf(&sb, "    float4 v%u [[attribute(%u)]];\n", r, r);
        }
        if (out->num_inputs == 0) dsb_appendf(&sb, "    float4 v0 [[attribute(0)]];\n");
        dsb_appendf(&sb, "};\nstruct VSOut {\n");
        int has_pos = 0;
        seen_out = 0;
        for (int i = 0; i < out->num_outputs; i++) {
            uint32_t r = out->outputs[i].reg & 31U;
            char fn[24];
            dxil_fmt_field("o", r, i, &seen_out, fn);
            if (out->outputs[i].sys_val == 1 || strcasecmp(out->outputs[i].semantic, "SV_POSITION") == 0) {
                dsb_appendf(&sb, "    float4 %s [[position]];\n", fn);
                has_pos = 1;
            } else {
                char sattr[48];
                dxil_fmt_sem_attr(&out->outputs[i], sattr, sizeof(sattr));
                dsb_appendf(&sb, "    float4 %s [[user(%s)]];\n", fn, sattr);
            }
        }
        if (!has_pos) dsb_appendf(&sb, "    float4 _pos [[position]];\n");
        dsb_appendf(&sb, "};\nvertex VSOut vs_main(VSIn in [[stage_in]]");
        dxil_append_buf_args(&sb, mod, out, 1);
        dsb_appendf(&sb, ") {\n");
        seen_out = 0;
        for (int i = 0; i < out->num_outputs; i++) {
            uint32_t r = out->outputs[i].reg & 31U;
            if (seen_out & (1U << r)) continue;
            seen_out |= (1U << r);
            dsb_appendf(&sb, "    float4 o%u = float4(0.0);\n", r);
        }
        if (mod->emitted_stmts > 0) {
            dxil_emit_function_body(&sb, mod);
        } else {
            for (int i = 0; i < out->num_outputs; i++) {
                uint32_t r = out->outputs[i].reg & 31U;
                uint32_t sr = (i < out->num_inputs) ? (out->inputs[i].reg & 31U) : 0;
                dsb_appendf(&sb, "    o%u = in.v%u;\n", r, sr);
            }
        }
        dsb_appendf(&sb, "    VSOut _out = {};\n");
        seen_out = 0;
        for (int i = 0; i < out->num_outputs; i++) {
            uint32_t r = out->outputs[i].reg & 31U;
            char fn[24];
            dxil_fmt_field("o", r, i, &seen_out, fn);
            dsb_appendf(&sb, "    _out.%s = o%u;\n", fn, r);
        }
        if (!has_pos) dsb_appendf(&sb, "    _out._pos = in.v0;\n");
        dsb_appendf(&sb, "    return _out;\n}\n");
    } else {
        dsb_appendf(&sb, "struct PSIn {\n");
        uint32_t seen_in = 0;
        for (int i = 0; i < out->num_inputs; i++) {
            uint32_t r = out->inputs[i].reg & 31U;
            char fn[24];
            dxil_fmt_field("v", r, i, &seen_in, fn);
            if (out->inputs[i].sys_val == 1 || strcasecmp(out->inputs[i].semantic, "SV_POSITION") == 0) {
                dsb_appendf(&sb, "    float4 %s [[position]];\n", fn);
            } else {
                char sattr[48];
                dxil_fmt_sem_attr(&out->inputs[i], sattr, sizeof(sattr));
                dsb_appendf(&sb, "    float4 %s [[user(%s)]];\n", fn, sattr);
            }
        }
        dsb_appendf(&sb, "};\nfragment float4 fs_main(PSIn in [[stage_in]]");
        dxil_append_buf_args(&sb, mod, out, 0);
        dsb_appendf(&sb, ") {\n    float4 o0 = float4(0.0);\n");
        if (mod->emitted_stmts > 0) {
            dxil_emit_function_body(&sb, mod);
            dsb_appendf(&sb, "    return o0;\n}\n");
        } else if (out->num_inputs >= 2) {
            dsb_appendf(&sb, "    return in.v%u;\n}\n", out->inputs[1].reg & 31U);
        } else if (out->num_inputs == 1) {
            dsb_appendf(&sb, "    return in.v%u;\n}\n", out->inputs[0].reg & 31U);
        } else {
            dsb_appendf(&sb, "    return float4(1.0);\n}\n");
        }
    }

    free(mod->decls.data);
    free(mod->phi_commits.data);
    for (int b = 0; b < mod->bb_cap; b++) free(mod->bb_body[b].data);
    free(mod->bb_body);
    free(mod);
    out->msl_source = sb.data;
    return 0;
}
