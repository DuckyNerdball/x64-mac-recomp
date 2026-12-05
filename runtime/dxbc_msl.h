#ifndef ELF64_RECOMP_DXBC_MSL_H
#define ELF64_RECOMP_DXBC_MSL_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    char     semantic[32];
    uint32_t semantic_index;
    uint32_t sys_val;
    uint32_t comp_type; /* 1=uint32, 2=sint32, 3=float32 */
    uint32_t reg;
    uint8_t  mask;
} DxbcSigElem;

typedef struct {
    int         is_pixel;   /* 0 = vertex shader, 1 = pixel shader */
    int         is_compute; /* 1 = compute shader (cs_5_0/5_1/6_x) */
    int         is_dxil;    /* 1 if container holds SM6 DXIL chunk (no SHDR/SHEX) */
    uint32_t    cs_threads[3]; /* threadgroup size (x, y, z) for compute shaders */
    DxbcSigElem inputs[16];
    int         num_inputs;
    DxbcSigElem outputs[16];
    int         num_outputs;
    char       *msl_source; /* heap-allocated MSL source string */
} DxbcTranslated;

/* Translate a DXBC container (SM4/SM5/SM5.1 VS/PS/CS or SM6 DXIL) into Apple Metal Shading Language.
 * Returns 0 on success (caller frees out->msl_source), non-zero on error. */
int dxbc_to_msl(const void *bytecode, size_t size, DxbcTranslated *out);

/* Translate a SM6 DXIL chunk (LLVM 3.7 bitcode) with parsed ISG1/OSG1 signatures into MSL. */
int dxil_to_msl(const uint8_t *dxil_chunk, size_t dxil_size, DxbcTranslated *out);

#endif /* ELF64_RECOMP_DXBC_MSL_H */
