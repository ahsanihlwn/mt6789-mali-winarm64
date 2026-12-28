#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "ShaderParse.h"
#include "tgsi/tgsi_parse.h"
#include "tgsi/tgsi_dump.h"
#include "nir/tgsi_to_nir.h"
#include "compiler/nir/nir.h"
#include "compiler/glsl_types.h"

static const uint32_t *find_shex_chunk(const uint8_t *dxbc, size_t len, size_t *out_bytes)
{
    if (len < 32 || memcmp(dxbc, "DXBC", 4) != 0)
        return NULL;
    uint32_t chunk_count = 0;
    memcpy(&chunk_count, dxbc + 28, 4);
    for (uint32_t i = 0; i < chunk_count; ++i) {
        size_t off_pos = 32u + i * 4u;
        if (off_pos + 4u > len) return NULL;
        uint32_t coff = 0;
        memcpy(&coff, dxbc + off_pos, 4);
        if (coff + 8u > len) continue;
        if (memcmp(dxbc + coff, "SHEX", 4) == 0 || memcmp(dxbc + coff, "SHDR", 4) == 0) {
            uint32_t csize = 0;
            memcpy(&csize, dxbc + coff + 4, 4);
            if (coff + 8u + csize <= len) {
                *out_bytes = csize;
                return (const uint32_t *)(dxbc + coff + 8u);
            }
        }
    }
    return NULL;
}

static int test_one_dxbc(const char *path)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        fprintf(stderr, "[FAIL] Cannot open %s\n", path);
        return 1;
    }
    fseek(fp, 0, SEEK_END);
    long fsz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)fsz);
    if (!buf || fread(buf, 1, (size_t)fsz, fp) != (size_t)fsz) {
        fclose(fp);
        free(buf);
        fprintf(stderr, "[FAIL] Read failed %s\n", path);
        return 1;
    }
    fclose(fp);

    size_t shex_bytes = 0;
    const uint32_t *shex = find_shex_chunk(buf, (size_t)fsz, &shex_bytes);
    if (!shex) {
        free(buf);
        fprintf(stderr, "[FAIL] No SHEX/SHDR chunk in %s\n", path);
        return 1;
    }

    /* 1. Verify input DXBC actually contains D3D10_SB_OPCODE_SWITCH! */
    struct Shader_parser sp;
    struct Shader_opcode op;
    Shader_parse_init(&sp, shex);
    int dxbc_switches = 0, dxbc_cases = 0, dxbc_defaults = 0, dxbc_conts = 0;
    while (Shader_parse_opcode(&sp, &op)) {
        if (op.type == D3D10_SB_OPCODE_SWITCH) dxbc_switches++;
        else if (op.type == D3D10_SB_OPCODE_CASE) dxbc_cases++;
        else if (op.type == D3D10_SB_OPCODE_DEFAULT) dxbc_defaults++;
        else if (op.type == D3D10_SB_OPCODE_CONTINUE || op.type == D3D10_SB_OPCODE_CONTINUEC) dxbc_conts++;
        Shader_opcode_free(&op);
    }
    if (dxbc_switches == 0) {
        free(buf);
        fprintf(stderr, "[FAIL] %s did not contain D3D10_SB_OPCODE_SWITCH!\n", path);
        return 1;
    }

    /* 2. Translate DXBC -> TGSI with our patched ShaderTGSI.c */
    printf("  [STEP2] %s DXBC(sw=%d case=%d def=%d cont=%d)\n",
           path, dxbc_switches, dxbc_cases, dxbc_defaults, dxbc_conts);
    fflush(stdout);
    const struct tgsi_token *tokens = Shader_tgsi_translate(shex, NULL);
    if (!tokens) {
        free(buf);
        fprintf(stderr, "[FAIL] Shader_tgsi_translate returned NULL for %s\n", path);
        return 1;
    }

    /* 3. Walk TGSI tokens and verify ZERO TGSI_OPCODE_SWITCH/CASE/DEFAULT/ENDSWITCH */
    struct tgsi_parse_context tparse;
    tgsi_parse_init(&tparse, tokens);
    int tgsi_insns = 0, tgsi_bgnloop = 0, tgsi_endloop = 0, tgsi_uif = 0, tgsi_endif = 0;
    while (!tgsi_parse_end_of_tokens(&tparse)) {
        tgsi_parse_token(&tparse);
        if (tparse.FullToken.Token.Type == TGSI_TOKEN_TYPE_INSTRUCTION) {
            unsigned opc = tparse.FullToken.FullInstruction.Instruction.Opcode;
            tgsi_insns++;
            if (opc == TGSI_OPCODE_SWITCH || opc == TGSI_OPCODE_CASE ||
                opc == TGSI_OPCODE_DEFAULT || opc == TGSI_OPCODE_ENDSWITCH) {
                fprintf(stderr, "[FAIL] %s emitted forbidden TGSI opcode %u!\n", path, opc);
                tgsi_parse_free(&tparse);
                free(buf);
                return 1;
            }
            if (opc == TGSI_OPCODE_BGNLOOP) tgsi_bgnloop++;
            else if (opc == TGSI_OPCODE_ENDLOOP) tgsi_endloop++;
            else if (opc == TGSI_OPCODE_UIF || opc == TGSI_OPCODE_IF) tgsi_uif++;
            else if (opc == TGSI_OPCODE_ENDIF) tgsi_endif++;
        }
    }
    tgsi_parse_free(&tparse);

    if (tgsi_bgnloop != tgsi_endloop || tgsi_uif != tgsi_endif) {
        fprintf(stderr, "[FAIL] %s unbalanced CF: BGNLOOP=%d ENDLOOP=%d UIF=%d ENDIF=%d\n",
                path, tgsi_bgnloop, tgsi_endloop, tgsi_uif, tgsi_endif);
        free(buf);
        return 1;
    }

    printf("  [STEP4] %s TGSI OK (insns=%d loops=%d ifs=%d), running tgsi_to_nir...\n",
           path, tgsi_insns, tgsi_bgnloop, tgsi_uif);
    fflush(stdout);

    /* 4. Run Mesa's real tgsi_to_nir_noscreen (exact path that aborted Angry Birds 2!) */
    static const nir_shader_compiler_options opts = { 0 };
    nir_shader *nir = tgsi_to_nir_noscreen(tokens, &opts);
    if (!nir) {
        fprintf(stderr, "[FAIL] tgsi_to_nir_noscreen returned NULL for %s\n", path);
        free(buf);
        return 1;
    }

    /* 5. Formally validate NIR CFG, loop/if balance, and SSA! */
    nir_validate_shader(nir, "after tgsi_to_nir switch lowering");
    ralloc_free(nir);
    free(buf);

    printf("[PASS] %s | DXBC(sw=%d case=%d def=%d cont=%d) -> TGSI(insns=%d loops=%d ifs=%d) -> tgsi_to_nir + nir_validate OK!\n",
           path, dxbc_switches, dxbc_cases, dxbc_defaults, dxbc_conts, tgsi_insns, tgsi_bgnloop, tgsi_uif);
    fflush(stdout);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s <dxbc1> [dxbc2...]\n", argv[0]);
        return 2;
    }
    glsl_type_singleton_init_or_ref();
    int fails = 0;
    for (int i = 1; i < argc; ++i) {
        fails += test_one_dxbc(argv[i]);
    }
    glsl_type_singleton_decref();
    if (fails == 0) {
        printf("ALL_DXBC_SWITCH_TO_NIR_TESTS_PASSED=%d/%d\n", argc - 1, argc - 1);
    }
    return fails ? 1 : 0;
}
