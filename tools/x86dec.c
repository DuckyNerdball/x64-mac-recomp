/* Native Capstone x86/x86_64 binary decoder shared library for lift64.py.
 * Replaces subprocess objdump text parsing with direct in-process binary
 * decoding (including fast in-memory resync spans). */

#include <capstone/capstone.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    csh h32;
    csh h64;
} X86Dec;

X86Dec *x86dec_open(void) {
    X86Dec *d = (X86Dec *)calloc(1, sizeof(X86Dec));
    if (!d) return NULL;
    if (cs_open(CS_ARCH_X86, CS_MODE_32, &d->h32) != CS_ERR_OK) {
        free(d);
        return NULL;
    }
    if (cs_open(CS_ARCH_X86, CS_MODE_64, &d->h64) != CS_ERR_OK) {
        cs_close(&d->h32);
        free(d);
        return NULL;
    }
    cs_option(d->h32, CS_OPT_SYNTAX, CS_OPT_SYNTAX_INTEL);
    cs_option(d->h64, CS_OPT_SYNTAX, CS_OPT_SYNTAX_INTEL);
    cs_option(d->h32, CS_OPT_SKIPDATA, CS_OPT_ON);
    cs_option(d->h64, CS_OPT_SKIPDATA, CS_OPT_ON);
    return d;
}

void x86dec_close(X86Dec *d) {
    if (!d) return;
    cs_close(&d->h32);
    cs_close(&d->h64);
    free(d);
}

/* Decode [code, code+len) at virtual address vaddr.
 * Emits tab-separated records: "<hex_addr>\t<size>\t<mnemonic>\t<op_str>\n".
 * Skips invalid/skipdata (.byte) entries. Caller frees via x86dec_free(). */
char *x86dec_decode(X86Dec *d, int is_arch32, const uint8_t *code, size_t len,
                    uint64_t vaddr, size_t max_insns, size_t *out_len) {
    if (!d || !code || len == 0) {
        if (out_len) *out_len = 0;
        return NULL;
    }
    csh h = is_arch32 ? d->h32 : d->h64;
    cs_insn *insn = cs_malloc(h);
    if (!insn) {
        if (out_len) *out_len = 0;
        return NULL;
    }

    size_t cap = len * 8 + 4096;
    if (cap < 65536) cap = 65536;
    char *buf = (char *)malloc(cap);
    if (!buf) {
        cs_free(insn, 1);
        if (out_len) *out_len = 0;
        return NULL;
    }
    size_t used = 0;

    const uint8_t *ptr = code;
    size_t rem = len;
    uint64_t addr = vaddr;
    size_t count = 0;

    while (rem > 0 && cs_disasm_iter(h, &ptr, &rem, &addr, insn)) {
        if (insn->id == X86_INS_INVALID || insn->mnemonic[0] == '.') {
            if (max_insns && ++count >= max_insns) break;
            continue;
        }
        size_t mlen = strlen(insn->mnemonic);
        size_t olen = strlen(insn->op_str);
        size_t need = 32 + mlen + olen + 4;
        if (used + need > cap) {
            size_t ncap = cap * 2;
            while (ncap < used + need) ncap *= 2;
            char *nb = (char *)realloc(buf, ncap);
            if (!nb) {
                free(buf);
                cs_free(insn, 1);
                if (out_len) *out_len = 0;
                return NULL;
            }
            buf = nb;
            cap = ncap;
        }
        int n = snprintf(buf + used, cap - used, "%llx\t%u\t%s\t%s\n",
                         (unsigned long long)insn->address,
                         (unsigned)insn->size,
                         insn->mnemonic,
                         insn->op_str);
        if (n > 0) used += (size_t)n;
        if (max_insns && ++count >= max_insns) break;
    }

    cs_free(insn, 1);
    buf[used] = '\0';
    if (out_len) *out_len = used;
    return buf;
}

void x86dec_free(void *p) {
    free(p);
}
