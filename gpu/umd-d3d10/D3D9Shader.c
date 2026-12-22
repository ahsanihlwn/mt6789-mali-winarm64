/* SPDX-License-Identifier: MIT */
/*
 * D3D9Shader.c --
 *    D3D9 Shader Model 1.x / 2.0 / 3.0 bytecode to Gallium TGSI translator
 *    for RennsProject Mali-G57 WDDM UMD.
 */

#include "D3D9Shader.h"

#include "pipe/p_shader_tokens.h"
#include "tgsi/tgsi_ureg.h"
#include "util/u_math.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- D3D9 shader bytecode constants ---- */

#define D3DSIO_NOP          0
#define D3DSIO_MOV          1
#define D3DSIO_ADD          2
#define D3DSIO_SUB          3
#define D3DSIO_MAD          4
#define D3DSIO_MUL          5
#define D3DSIO_RCP          6
#define D3DSIO_RSQ          7
#define D3DSIO_DP3          8
#define D3DSIO_DP4          9
#define D3DSIO_MIN          10
#define D3DSIO_MAX          11
#define D3DSIO_SLT          12
#define D3DSIO_SGE          13
#define D3DSIO_EXP          14
#define D3DSIO_LOG          15
#define D3DSIO_LIT          16
#define D3DSIO_DST          17
#define D3DSIO_LRP          18
#define D3DSIO_FRC          19
#define D3DSIO_M4x4         20
#define D3DSIO_M4x3         21
#define D3DSIO_M3x4         22
#define D3DSIO_M3x3         23
#define D3DSIO_M3x2         24
#define D3DSIO_CALL         25
#define D3DSIO_CALLNZ       26
#define D3DSIO_LOOP         27
#define D3DSIO_RET          28
#define D3DSIO_ENDLOOP      29
#define D3DSIO_LABEL        30
#define D3DSIO_DCL          31
#define D3DSIO_POW          32
#define D3DSIO_CRS          33
#define D3DSIO_SGN          34
#define D3DSIO_ABS          35
#define D3DSIO_NRM          36
#define D3DSIO_SINCOS       37
#define D3DSIO_REP          38
#define D3DSIO_ENDREP       39
#define D3DSIO_IF           40
#define D3DSIO_IFC          41
#define D3DSIO_ELSE         42
#define D3DSIO_ENDIF        43
#define D3DSIO_BREAK        44
#define D3DSIO_BREAKC       45
#define D3DSIO_MOVA         46
#define D3DSIO_DEFB         47
#define D3DSIO_DEFI         48
#define D3DSIO_TEXCOORD     64
#define D3DSIO_TEXKILL      65
#define D3DSIO_TEX          66
#define D3DSIO_TEXBEM       67
#define D3DSIO_TEXBEML      68
#define D3DSIO_TEXREG2AR    69
#define D3DSIO_TEXREG2GB    70
#define D3DSIO_TEXM3x2PAD   71
#define D3DSIO_TEXM3x2TEX   72
#define D3DSIO_TEXM3x3PAD   73
#define D3DSIO_TEXM3x3TEX   74
#define D3DSIO_TEXM3x3SPEC  76
#define D3DSIO_TEXM3x3VSPEC 77
#define D3DSIO_EXPP         78
#define D3DSIO_LOGP         79
#define D3DSIO_CND          80
#define D3DSIO_DEF          81
#define D3DSIO_TEXREG2RGB   82
#define D3DSIO_TEXDP3TEX    83
#define D3DSIO_TEXM3x2DEPTH 84
#define D3DSIO_TEXDP3       85
#define D3DSIO_TEXM3x3      86
#define D3DSIO_TEXDEPTH     87
#define D3DSIO_CMP          88
#define D3DSIO_BEM          89
#define D3DSIO_DP2ADD       90
#define D3DSIO_DSX          91
#define D3DSIO_DSY          92
#define D3DSIO_TEXLDD       93
#define D3DSIO_SETP         94
#define D3DSIO_TEXLDL       95
#define D3DSIO_BREAKP       96
#define D3DSIO_PHASE        0xFFFDu
#define D3DSIO_COMMENT      0xFFFEu
#define D3DSIO_END          0xFFFFu

/* Register types */
#define D3DSPR_TEMP         0
#define D3DSPR_INPUT        1
#define D3DSPR_CONST        2
#define D3DSPR_ADDR         3   /* VS: a0, PS: tN */
#define D3DSPR_TEXTURE      3
#define D3DSPR_RASTOUT      4   /* oPos(0), oFog(1), oPts(2) */
#define D3DSPR_ATTROUT      5   /* oD0, oD1 */
#define D3DSPR_TEXCRDOUT    6   /* SM1-2: oT0..7, SM3: o0..11 */
#define D3DSPR_OUTPUT       6
#define D3DSPR_CONSTINT     7
#define D3DSPR_COLOROUT     8
#define D3DSPR_DEPTHOUT     9
#define D3DSPR_SAMPLER      10
#define D3DSPR_CONST2       11
#define D3DSPR_CONST3       12
#define D3DSPR_CONST4       13
#define D3DSPR_CONSTBOOL    14
#define D3DSPR_LOOP         15
#define D3DSPR_TEMPFLOAT16  16
#define D3DSPR_MISCTYPE     17  /* vPos(0), vFace(1) */
#define D3DSPR_LABEL        18
#define D3DSPR_PREDICATE    19

/* Source modifiers */
#define D3DSPSM_NONE        0
#define D3DSPSM_NEG         1
#define D3DSPSM_BIAS        2
#define D3DSPSM_BIASNEG     3
#define D3DSPSM_SIGN        4
#define D3DSPSM_SIGNNEG     5
#define D3DSPSM_COMP        6
#define D3DSPSM_X2          7
#define D3DSPSM_X2NEG       8
#define D3DSPSM_DZ          9
#define D3DSPSM_DW          10
#define D3DSPSM_ABS         11
#define D3DSPSM_ABSNEG      12
#define D3DSPSM_NOT         13

/* Comparison ops in IFC / BREAKC / SETP */
#define D3DSPC_GT           1
#define D3DSPC_EQ           2
#define D3DSPC_GE           3
#define D3DSPC_LT           4
#define D3DSPC_NE           5
#define D3DSPC_LE           6

/* D3D9 DDECLUSAGE values */
#define D3D9_USAGE_POSITION     0
#define D3D9_USAGE_BLENDWEIGHT  1
#define D3D9_USAGE_BLENDINDICES 2
#define D3D9_USAGE_NORMAL       3
#define D3D9_USAGE_PSIZE        4
#define D3D9_USAGE_TEXCOORD     5
#define D3D9_USAGE_TANGENT      6
#define D3D9_USAGE_BINORMAL     7
#define D3D9_USAGE_TESSFACTOR   8
#define D3D9_USAGE_POSITIONT    9
#define D3D9_USAGE_COLOR        10
#define D3D9_USAGE_FOG          11
#define D3D9_USAGE_DEPTH        12
#define D3D9_USAGE_SAMPLE       13

#define D3D9_MAX_TEMPS          64
#define D3D9_MAX_REGS           32
#define D3D9_MAX_LOOP_NEST      8

unsigned
d3d9_semantic_to_generic(unsigned usage, unsigned index)
{
   switch (usage) {
   case D3D9_USAGE_TEXCOORD:     return 0u + (index & 15u);
   case D3D9_USAGE_COLOR:        return 16u + (index & 3u);
   case D3D9_USAGE_NORMAL:       return 20u + (index & 3u);
   case D3D9_USAGE_TANGENT:      return 24u + (index & 1u);
   case D3D9_USAGE_BINORMAL:     return 26u + (index & 1u);
   case D3D9_USAGE_FOG:          return 28u;
   case D3D9_USAGE_POSITION:     return 29u + (index & 1u);
   case D3D9_USAGE_POSITIONT:    return 29u + (index & 1u);
   default:                      return 30u;
   }
}

static inline unsigned
tok_reg_type(uint32_t tok)
{
   return ((tok & 0x70000000u) >> 28) | ((tok & 0x00001800u) >> 8);
}

static inline unsigned
tok_reg_num(uint32_t tok)
{
   return tok & 0x000007FFu;
}

static inline bool
tok_has_rel_addr(uint32_t tok)
{
   return (tok & 0x00002000u) != 0;
}

static inline unsigned
tok_const_idx(unsigned type, unsigned num)
{
   switch (type) {
   case D3DSPR_CONST:  return num;
   case D3DSPR_CONST2: return 2048u + num;
   case D3DSPR_CONST3: return 4096u + num;
   case D3DSPR_CONST4: return 6144u + num;
   default:            return num;
   }
}

struct d3d9_param {
   uint32_t token;
   bool has_rel;
   uint32_t rel_token;
   unsigned type;
   unsigned num;
};

struct d3d9_def_f {
   bool defined;
   float v[4];
};

struct d3d9_def_i {
   bool defined;
   int32_t v[4];
};

struct d3d9_def_b {
   bool defined;
   bool v;
};

struct d3d9_loop_frame {
   bool is_rep;
   unsigned bgn_lbl;
   struct ureg_dst counter;
   struct ureg_dst iter;
   struct ureg_src step;
};

struct d3d9_tx {
   struct ureg_program *ureg;
   struct d3d9_shader_info *info;
   bool is_ps;
   unsigned major;
   unsigned minor;

   struct ureg_dst r[D3D9_MAX_TEMPS];
   bool r_decl[D3D9_MAX_TEMPS];

   struct ureg_dst addr_a0;
   bool addr_a0_decl;
   struct ureg_dst pred_p0;
   bool pred_p0_decl;

   struct ureg_src v_in[D3D9_MAX_REGS];
   bool v_in_decl[D3D9_MAX_REGS];

   struct ureg_src t_in[16];     /* PS SM1/2 tN inputs */
   bool t_in_decl[16];
   struct ureg_dst t_tmp[16];    /* PS SM1.x tN temp registers */
   bool t_tmp_decl[16];

   struct ureg_src vpos_in;
   bool vpos_decl;
   struct ureg_src vface_in;
   bool vface_decl;

   struct ureg_dst o_pos;
   bool o_pos_decl;
   struct ureg_dst o_fog;
   bool o_fog_decl;
   struct ureg_dst o_pts;
   bool o_pts_decl;
   struct ureg_dst o_attr[4];
   bool o_attr_decl[4];
   struct ureg_dst o_out[D3D9_MAX_REGS];
   bool o_out_decl[D3D9_MAX_REGS];

   struct ureg_dst o_color[4];
   bool o_color_decl[4];
   struct ureg_dst r_color0;      /* Buffered oC0 for alpha test */
   bool r_color0_written;
   struct ureg_dst o_depth;
   bool o_depth_decl;

   struct ureg_src samplers[D3D9_MAX_SAMPLERS];
   bool sampler_decl[D3D9_MAX_SAMPLERS];
   uint8_t sampler_target[D3D9_MAX_SAMPLERS];

   struct d3d9_def_f def_f[D3D9_MAX_CONST_F];
   struct d3d9_def_i def_i[D3D9_MAX_CONST_I];
   struct d3d9_def_b def_b[D3D9_MAX_CONST_B];

   struct d3d9_loop_frame loops[D3D9_MAX_LOOP_NEST];
   unsigned loop_depth;

   bool cb_declared;
};

static void
ensure_cb0(struct d3d9_tx *tx)
{
   if (!tx->cb_declared) {
      ureg_DECL_constant2D(tx->ureg, 0, D3D9_CB_TOTAL_VEC4 - 1, 0);
      tx->cb_declared = true;
   }
}

static struct ureg_src
cb0_src(struct d3d9_tx *tx, unsigned idx)
{
   ensure_cb0(tx);
   if (idx >= D3D9_CB_TOTAL_VEC4)
      idx = D3D9_CB_TOTAL_VEC4 - 1;
   return ureg_src_dimension(ureg_src_register(TGSI_FILE_CONSTANT, idx), 0);
}

static struct ureg_dst
get_temp(struct d3d9_tx *tx, unsigned idx)
{
   if (idx >= D3D9_MAX_TEMPS)
      idx = D3D9_MAX_TEMPS - 1;
   if (!tx->r_decl[idx]) {
      tx->r[idx] = ureg_DECL_temporary(tx->ureg);
      tx->r_decl[idx] = true;
   }
   return tx->r[idx];
}

static struct ureg_dst
get_a0(struct d3d9_tx *tx)
{
   if (!tx->addr_a0_decl) {
      tx->addr_a0 = ureg_DECL_address(tx->ureg);
      tx->addr_a0_decl = true;
   }
   return tx->addr_a0;
}

static struct ureg_dst
get_p0(struct d3d9_tx *tx)
{
   if (!tx->pred_p0_decl) {
      tx->pred_p0 = ureg_DECL_temporary(tx->ureg);
      tx->pred_p0_decl = true;
   }
   return tx->pred_p0;
}

static struct ureg_src
get_sampler(struct d3d9_tx *tx, unsigned idx)
{
   if (idx >= D3D9_MAX_SAMPLERS)
      idx = 0;
   if (!tx->sampler_decl[idx]) {
      tx->samplers[idx] = ureg_DECL_sampler(tx->ureg, idx);
      tx->sampler_decl[idx] = true;
      tx->sampler_target[idx] = TGSI_TEXTURE_2D;
      tx->info->sampler_mask |= (1u << idx);
      tx->info->sampler_target[idx] = TGSI_TEXTURE_2D;
   }
   return tx->samplers[idx];
}

static struct ureg_src
get_vs_input(struct d3d9_tx *tx, unsigned idx, unsigned usage, unsigned usage_idx)
{
   if (idx >= D3D9_MAX_REGS)
      idx = 0;
   if (!tx->v_in_decl[idx]) {
      unsigned slot = tx->info->num_inputs;
      if (slot < D3D9_MAX_VS_INPUTS) {
         tx->info->vs_inputs[slot].usage = (uint8_t)usage;
         tx->info->vs_inputs[slot].usage_index = (uint8_t)usage_idx;
         tx->info->vs_inputs[slot].reg_index = (uint8_t)idx;
         tx->info->vs_inputs[slot].tgsi_slot = (uint8_t)slot;
         tx->info->num_inputs++;
      } else {
         slot = D3D9_MAX_VS_INPUTS - 1;
      }
      tx->v_in[idx] = ureg_DECL_vs_input(tx->ureg, slot);
      tx->v_in_decl[idx] = true;
   }
   return tx->v_in[idx];
}

static struct ureg_src
get_ps_input_v(struct d3d9_tx *tx, unsigned idx, unsigned usage, unsigned usage_idx)
{
   if (idx >= D3D9_MAX_REGS)
      idx = 0;
   if (!tx->v_in_decl[idx]) {
      unsigned gen = d3d9_semantic_to_generic(usage, usage_idx);
      tx->v_in[idx] = ureg_DECL_fs_input(tx->ureg, TGSI_SEMANTIC_GENERIC, gen,
                                         TGSI_INTERPOLATE_PERSPECTIVE);
      tx->v_in_decl[idx] = true;
   }
   return tx->v_in[idx];
}

static struct ureg_src
get_ps_input_t(struct d3d9_tx *tx, unsigned idx)
{
   if (idx >= 16)
      idx = 0;
   if (!tx->t_in_decl[idx]) {
      unsigned gen = d3d9_semantic_to_generic(D3D9_USAGE_TEXCOORD, idx);
      tx->t_in[idx] = ureg_DECL_fs_input(tx->ureg, TGSI_SEMANTIC_GENERIC, gen,
                                         TGSI_INTERPOLATE_PERSPECTIVE);
      tx->t_in_decl[idx] = true;
   }
   return tx->t_in[idx];
}

static struct ureg_dst
get_ps_color_out(struct d3d9_tx *tx, unsigned idx)
{
   if (idx >= 4)
      idx = 0;
   if (!tx->o_color_decl[idx]) {
      tx->o_color[idx] = ureg_DECL_output(tx->ureg, TGSI_SEMANTIC_COLOR, idx);
      tx->o_color_decl[idx] = true;
      if (idx == 0)
         tx->r_color0 = ureg_DECL_temporary(tx->ureg);
   }
   if (idx == 0) {
      tx->r_color0_written = true;
      return tx->r_color0;
   }
   return tx->o_color[idx];
}

static struct ureg_dst
get_vs_pos_out(struct d3d9_tx *tx)
{
   if (!tx->o_pos_decl) {
      tx->o_pos = ureg_DECL_output(tx->ureg, TGSI_SEMANTIC_POSITION, 0);
      tx->o_pos_decl = true;
   }
   return tx->o_pos;
}

static struct ureg_dst
get_dst_reg(struct d3d9_tx *tx, const struct d3d9_param *p)
{
   struct ureg_dst d = ureg_dst_undef();
   unsigned num = p->num;

   switch (p->type) {
   case D3DSPR_TEMP:
   case D3DSPR_TEMPFLOAT16:
      d = get_temp(tx, num);
      break;
   case D3DSPR_ADDR:
      if (!tx->is_ps) {
         d = get_a0(tx);
      } else {
         if (num < 16) {
            if (!tx->t_tmp_decl[num]) {
               tx->t_tmp[num] = ureg_DECL_temporary(tx->ureg);
               tx->t_tmp_decl[num] = true;
            }
            d = tx->t_tmp[num];
         }
      }
      break;
   case D3DSPR_PREDICATE:
      d = get_p0(tx);
      break;
   case D3DSPR_RASTOUT:
      if (num == 0) {
         d = get_vs_pos_out(tx);
      } else if (num == 1) {
         if (!tx->o_fog_decl) {
            tx->o_fog = ureg_DECL_output(tx->ureg, TGSI_SEMANTIC_GENERIC,
                                         d3d9_semantic_to_generic(D3D9_USAGE_FOG, 0));
            tx->o_fog_decl = true;
         }
         d = tx->o_fog;
      } else {
         if (!tx->o_pts_decl) {
            tx->o_pts = ureg_DECL_output(tx->ureg, TGSI_SEMANTIC_PSIZE, 0);
            tx->o_pts_decl = true;
         }
         d = tx->o_pts;
      }
      break;
   case D3DSPR_ATTROUT:
      if (num < 4) {
         if (!tx->o_attr_decl[num]) {
            tx->o_attr[num] = ureg_DECL_output(tx->ureg, TGSI_SEMANTIC_GENERIC,
                                               d3d9_semantic_to_generic(D3D9_USAGE_COLOR, num));
            tx->o_attr_decl[num] = true;
         }
         d = tx->o_attr[num];
      }
      break;
   case D3DSPR_OUTPUT: /* also D3DSPR_TEXCRDOUT */
      if (num < D3D9_MAX_REGS) {
         if (!tx->o_out_decl[num]) {
            if (tx->major < 3) {
               tx->o_out[num] = ureg_DECL_output(tx->ureg, TGSI_SEMANTIC_GENERIC,
                                                 d3d9_semantic_to_generic(D3D9_USAGE_TEXCOORD, num));
            } else {
               tx->o_out[num] = ureg_DECL_output(tx->ureg, TGSI_SEMANTIC_GENERIC, num);
            }
            tx->o_out_decl[num] = true;
         }
         d = tx->o_out[num];
      }
      break;
   case D3DSPR_COLOROUT:
      d = get_ps_color_out(tx, num);
      break;
   case D3DSPR_DEPTHOUT:
      if (!tx->o_depth_decl) {
         tx->o_depth = ureg_DECL_output_masked(tx->ureg, TGSI_SEMANTIC_POSITION, 0,
                                               TGSI_WRITEMASK_Z, 0, 1);
         tx->o_depth_decl = true;
         tx->info->has_depth_out = true;
      }
      d = tx->o_depth;
      break;
   default:
      d = get_temp(tx, D3D9_MAX_TEMPS - 1);
      break;
   }

   unsigned wmask = (p->token >> 16) & 0xFu;
   if (wmask == 0)
      wmask = TGSI_WRITEMASK_XYZW;
   if (p->type == D3DSPR_DEPTHOUT)
      wmask = TGSI_WRITEMASK_Z;

   d = ureg_writemask(d, wmask);
   if (p->token & (1u << 20)) /* D3DSPDM_SATURATE */
      d = ureg_saturate(d);
   return d;
}

static struct ureg_src
apply_src_mod(struct d3d9_tx *tx, struct ureg_src s, unsigned mod)
{
   struct ureg_dst tmp;
   switch (mod) {
   case D3DSPSM_NONE:
      return s;
   case D3DSPSM_NEG:
      return ureg_negate(s);
   case D3DSPSM_ABS:
      return ureg_abs(s);
   case D3DSPSM_ABSNEG:
      return ureg_negate(ureg_abs(s));
   case D3DSPSM_BIAS:
      tmp = ureg_DECL_temporary(tx->ureg);
      ureg_ADD(tx->ureg, tmp, s, ureg_imm1f(tx->ureg, -0.5f));
      return ureg_src(tmp);
   case D3DSPSM_BIASNEG:
      tmp = ureg_DECL_temporary(tx->ureg);
      ureg_ADD(tx->ureg, tmp, s, ureg_imm1f(tx->ureg, -0.5f));
      return ureg_negate(ureg_src(tmp));
   case D3DSPSM_SIGN:
      tmp = ureg_DECL_temporary(tx->ureg);
      ureg_MAD(tx->ureg, tmp, s, ureg_imm1f(tx->ureg, 2.0f), ureg_imm1f(tx->ureg, -1.0f));
      return ureg_src(tmp);
   case D3DSPSM_SIGNNEG:
      tmp = ureg_DECL_temporary(tx->ureg);
      ureg_MAD(tx->ureg, tmp, s, ureg_imm1f(tx->ureg, -2.0f), ureg_imm1f(tx->ureg, 1.0f));
      return ureg_src(tmp);
   case D3DSPSM_COMP:
   case D3DSPSM_NOT:
      tmp = ureg_DECL_temporary(tx->ureg);
      ureg_ADD(tx->ureg, tmp, ureg_imm1f(tx->ureg, 1.0f), ureg_negate(s));
      return ureg_src(tmp);
   case D3DSPSM_X2:
      tmp = ureg_DECL_temporary(tx->ureg);
      ureg_MUL(tx->ureg, tmp, s, ureg_imm1f(tx->ureg, 2.0f));
      return ureg_src(tmp);
   case D3DSPSM_X2NEG:
      tmp = ureg_DECL_temporary(tx->ureg);
      ureg_MUL(tx->ureg, tmp, s, ureg_imm1f(tx->ureg, -2.0f));
      return ureg_src(tmp);
   case D3DSPSM_DZ:
      tmp = ureg_DECL_temporary(tx->ureg);
      ureg_DIV(tx->ureg, tmp, s, ureg_scalar(s, TGSI_SWIZZLE_Z));
      return ureg_src(tmp);
   case D3DSPSM_DW:
      tmp = ureg_DECL_temporary(tx->ureg);
      ureg_DIV(tx->ureg, tmp, s, ureg_scalar(s, TGSI_SWIZZLE_W));
      return ureg_src(tmp);
   default:
      return s;
   }
}

static struct ureg_src
get_src_reg(struct d3d9_tx *tx, const struct d3d9_param *p)
{
   struct ureg_src s = ureg_imm1f(tx->ureg, 0.0f);
   unsigned num = p->num;

   switch (p->type) {
   case D3DSPR_TEMP:
   case D3DSPR_TEMPFLOAT16:
      s = ureg_src(get_temp(tx, num));
      break;
   case D3DSPR_INPUT:
      if (!tx->is_ps) {
         s = get_vs_input(tx, num, D3D9_USAGE_POSITION, num);
      } else {
         if (tx->major < 3)
            s = get_ps_input_v(tx, num, D3D9_USAGE_COLOR, num);
         else
            s = get_ps_input_v(tx, num, D3D9_USAGE_TEXCOORD, num);
      }
      break;
   case D3DSPR_TEXTURE: /* also D3DSPR_ADDR in VS */
      if (!tx->is_ps) {
         s = ureg_src(get_a0(tx));
      } else if (tx->major == 1 && num < 16 && tx->t_tmp_decl[num]) {
         s = ureg_src(tx->t_tmp[num]);
      } else {
         s = get_ps_input_t(tx, num);
      }
      break;
   case D3DSPR_CONST:
   case D3DSPR_CONST2:
   case D3DSPR_CONST3:
   case D3DSPR_CONST4: {
      unsigned cidx = tok_const_idx(p->type, num);
      if (p->has_rel) {
         tx->info->uses_rel_addr = true;
         tx->info->max_const_f = D3D9_MAX_CONST_F;
         struct ureg_src base = cb0_src(tx, cidx);
         unsigned rtype = tok_reg_type(p->rel_token);
         if (rtype == D3DSPR_LOOP && tx->loop_depth > 0) {
            struct ureg_dst a_tmp = ureg_DECL_address(tx->ureg);
            ureg_ARL(tx->ureg, a_tmp, ureg_src(tx->loops[tx->loop_depth - 1].iter));
            s = ureg_src_indirect(base, ureg_src(a_tmp));
         } else {
            unsigned rswz = (p->rel_token >> 16) & 3u;
            s = ureg_src_indirect(base, ureg_scalar(ureg_src(get_a0(tx)), rswz));
         }
      } else if (cidx < D3D9_MAX_CONST_F && tx->def_f[cidx].defined) {
         const float *v = tx->def_f[cidx].v;
         s = ureg_imm4f(tx->ureg, v[0], v[1], v[2], v[3]);
      } else {
         if (cidx + 1 > tx->info->max_const_f && cidx < D3D9_MAX_CONST_F)
            tx->info->max_const_f = cidx + 1;
         s = cb0_src(tx, cidx);
      }
      break;
   }
   case D3DSPR_CONSTINT:
      if (num < D3D9_MAX_CONST_I && tx->def_i[num].defined) {
         const int32_t *v = tx->def_i[num].v;
         s = ureg_imm4f(tx->ureg, (float)v[0], (float)v[1], (float)v[2], (float)v[3]);
      } else {
         s = cb0_src(tx, D3D9_CB_INT_BASE + (num & 15u));
      }
      break;
   case D3DSPR_CONSTBOOL:
      if (num < D3D9_MAX_CONST_B && tx->def_b[num].defined) {
         s = ureg_imm1f(tx->ureg, tx->def_b[num].v ? 1.0f : 0.0f);
      } else {
         s = cb0_src(tx, D3D9_CB_BOOL_BASE + (num & 15u));
      }
      break;
   case D3DSPR_LOOP:
      if (tx->loop_depth > 0)
         s = ureg_src(tx->loops[tx->loop_depth - 1].iter);
      break;
   case D3DSPR_SAMPLER:
      s = get_sampler(tx, num);
      return s; /* samplers do not take swizzle/modifiers */
   case D3DSPR_MISCTYPE:
      if (num == 0) {
         if (!tx->vpos_decl) {
            tx->vpos_in = ureg_DECL_fs_input(tx->ureg, TGSI_SEMANTIC_POSITION, 0,
                                             TGSI_INTERPOLATE_LINEAR);
            tx->vpos_decl = true;
         }
         s = tx->vpos_in;
      } else {
         if (!tx->vface_decl) {
            tx->vface_in = ureg_DECL_fs_input(tx->ureg, TGSI_SEMANTIC_FACE, 0,
                                              TGSI_INTERPOLATE_CONSTANT);
            tx->vface_decl = true;
         }
         s = tx->vface_in;
      }
      break;
   case D3DSPR_PREDICATE:
      s = ureg_src(get_p0(tx));
      break;
   default:
      s = ureg_imm1f(tx->ureg, 0.0f);
      break;
   }

   unsigned swz = (p->token >> 16) & 0xFFu;
   s = ureg_swizzle(s, swz & 3u, (swz >> 2) & 3u, (swz >> 4) & 3u, (swz >> 6) & 3u);

   unsigned mod = (p->token >> 24) & 0xFu;
   return apply_src_mod(tx, s, mod);
}

static bool
read_param(const uint32_t *words, unsigned count, unsigned *pos,
           unsigned major, struct d3d9_param *out)
{
   if (*pos >= count)
      return false;
   uint32_t tok = words[(*pos)++];
   out->token = tok;
   out->type = tok_reg_type(tok);
   out->num = tok_reg_num(tok);
   out->has_rel = tok_has_rel_addr(tok);
   out->rel_token = 0;
   if (out->has_rel && major >= 2 && *pos < count) {
      out->rel_token = words[(*pos)++];
   }
   return true;
}

static unsigned
sm1_operand_count(unsigned opcode, bool is_ps)
{
   switch (opcode) {
   case D3DSIO_NOP:
   case D3DSIO_PHASE:
   case D3DSIO_ELSE:
   case D3DSIO_ENDIF:
   case D3DSIO_ENDLOOP:
   case D3DSIO_ENDREP:
   case D3DSIO_RET:
   case D3DSIO_BREAK:
      return 0;
   case D3DSIO_TEXKILL:
   case D3DSIO_TEXCOORD:
   case D3DSIO_TEXDEPTH:
   case D3DSIO_IF:
   case D3DSIO_REP:
   case D3DSIO_LABEL:
   case D3DSIO_CALL:
      return 1;
   case D3DSIO_TEX:
      return is_ps ? 1 : 2;
   case D3DSIO_MOV:
   case D3DSIO_MOVA:
   case D3DSIO_RCP:
   case D3DSIO_RSQ:
   case D3DSIO_EXP:
   case D3DSIO_EXPP:
   case D3DSIO_LOG:
   case D3DSIO_LOGP:
   case D3DSIO_LIT:
   case D3DSIO_FRC:
   case D3DSIO_ABS:
   case D3DSIO_NRM:
   case D3DSIO_DSX:
   case D3DSIO_DSY:
   case D3DSIO_DCL:
   case D3DSIO_LOOP:
   case D3DSIO_CALLNZ:
   case D3DSIO_IFC:
   case D3DSIO_BREAKC:
   case D3DSIO_DEFB:
      return 2;
   case D3DSIO_ADD:
   case D3DSIO_SUB:
   case D3DSIO_MUL:
   case D3DSIO_DP3:
   case D3DSIO_DP4:
   case D3DSIO_MIN:
   case D3DSIO_MAX:
   case D3DSIO_SLT:
   case D3DSIO_SGE:
   case D3DSIO_DST:
   case D3DSIO_M4x4:
   case D3DSIO_M4x3:
   case D3DSIO_M3x4:
   case D3DSIO_M3x3:
   case D3DSIO_M3x2:
   case D3DSIO_POW:
   case D3DSIO_CRS:
      return 3;
   case D3DSIO_MAD:
   case D3DSIO_LRP:
   case D3DSIO_CND:
   case D3DSIO_CMP:
   case D3DSIO_DP2ADD:
   case D3DSIO_SINCOS:
      return 4;
   case D3DSIO_DEF:
   case D3DSIO_DEFI:
      return 5;
   default:
      return 0;
   }
}

static void
apply_dst_shift(struct d3d9_tx *tx, struct ureg_dst dst, uint32_t dst_tok)
{
   unsigned sh = (dst_tok >> 24) & 0xFu;
   if (sh == 0)
      return;
   float scale = 1.0f;
   switch (sh) {
   case 1:  scale = 2.0f; break;
   case 2:  scale = 4.0f; break;
   case 3:  scale = 8.0f; break;
   case 15: scale = 0.5f; break;
   case 14: scale = 0.25f; break;
   case 13: scale = 0.125f; break;
   default: return;
   }
   ureg_MUL(tx->ureg, dst, ureg_src(dst), ureg_imm1f(tx->ureg, scale));
}

static void
emit_compare(struct d3d9_tx *tx, unsigned cmp_op, struct ureg_dst out,
             struct ureg_src a, struct ureg_src b)
{
   switch (cmp_op) {
   case D3DSPC_GT: ureg_SGT(tx->ureg, out, a, b); break;
   case D3DSPC_EQ: ureg_SEQ(tx->ureg, out, a, b); break;
   case D3DSPC_GE: ureg_SGE(tx->ureg, out, a, b); break;
   case D3DSPC_LT: ureg_SLT(tx->ureg, out, a, b); break;
   case D3DSPC_NE: ureg_SNE(tx->ureg, out, a, b); break;
   case D3DSPC_LE: ureg_SLE(tx->ureg, out, a, b); break;
   default:        ureg_MOV(tx->ureg, out, ureg_imm1f(tx->ureg, 0.0f)); break;
   }
}

static void
emit_alpha_test_kill(struct ureg_program *ureg, struct ureg_src color0_src)
{
   /* Optional runtime D3DRS_ALPHATESTENABLE driven by cb0[D3D9_CB_AUX_BASE]:
    *   x = alpha_ref (0..1), y = alpha_func (1..8 D3DCMPFUNC), z = enable (0/1). */
   struct ureg_src at = ureg_src_dimension(
      ureg_src_register(TGSI_FILE_CONSTANT, D3D9_CB_AUX_BASE), 0);
   unsigned lbl_end = 0;
   ureg_IF(ureg, ureg_scalar(at, TGSI_SWIZZLE_Z), &lbl_end);
   {
      struct ureg_dst pass = ureg_DECL_temporary(ureg);
      struct ureg_dst cmp = ureg_DECL_temporary(ureg);
      struct ureg_src a = ureg_scalar(color0_src, TGSI_SWIZZLE_W);
      struct ureg_src ref = ureg_scalar(at, TGSI_SWIZZLE_X);
      struct ureg_src fn = ureg_scalar(at, TGSI_SWIZZLE_Y);

      /* Default pass = 1 (ALWAYS=8); override for 1..7 */
      ureg_MOV(ureg, pass, ureg_imm1f(ureg, 1.0f));

      /* 1: NEVER */
      unsigned l = 0;
      ureg_SEQ(ureg, cmp, fn, ureg_imm1f(ureg, 1.0f));
      ureg_IF(ureg, ureg_scalar(ureg_src(cmp), TGSI_SWIZZLE_X), &l);
      ureg_MOV(ureg, pass, ureg_imm1f(ureg, 0.0f));
      ureg_fixup_label(ureg, l, ureg_get_instruction_number(ureg));
      ureg_ENDIF(ureg);

      /* 2: LESS */
      l = 0;
      ureg_SEQ(ureg, cmp, fn, ureg_imm1f(ureg, 2.0f));
      ureg_IF(ureg, ureg_scalar(ureg_src(cmp), TGSI_SWIZZLE_X), &l);
      ureg_SLT(ureg, pass, a, ref);
      ureg_fixup_label(ureg, l, ureg_get_instruction_number(ureg));
      ureg_ENDIF(ureg);

      /* 3: EQUAL */
      l = 0;
      ureg_SEQ(ureg, cmp, fn, ureg_imm1f(ureg, 3.0f));
      ureg_IF(ureg, ureg_scalar(ureg_src(cmp), TGSI_SWIZZLE_X), &l);
      ureg_SEQ(ureg, pass, a, ref);
      ureg_fixup_label(ureg, l, ureg_get_instruction_number(ureg));
      ureg_ENDIF(ureg);

      /* 4: LESSEQUAL */
      l = 0;
      ureg_SEQ(ureg, cmp, fn, ureg_imm1f(ureg, 4.0f));
      ureg_IF(ureg, ureg_scalar(ureg_src(cmp), TGSI_SWIZZLE_X), &l);
      ureg_SLE(ureg, pass, a, ref);
      ureg_fixup_label(ureg, l, ureg_get_instruction_number(ureg));
      ureg_ENDIF(ureg);

      /* 5: GREATER */
      l = 0;
      ureg_SEQ(ureg, cmp, fn, ureg_imm1f(ureg, 5.0f));
      ureg_IF(ureg, ureg_scalar(ureg_src(cmp), TGSI_SWIZZLE_X), &l);
      ureg_SGT(ureg, pass, a, ref);
      ureg_fixup_label(ureg, l, ureg_get_instruction_number(ureg));
      ureg_ENDIF(ureg);

      /* 6: NOTEQUAL */
      l = 0;
      ureg_SEQ(ureg, cmp, fn, ureg_imm1f(ureg, 6.0f));
      ureg_IF(ureg, ureg_scalar(ureg_src(cmp), TGSI_SWIZZLE_X), &l);
      ureg_SNE(ureg, pass, a, ref);
      ureg_fixup_label(ureg, l, ureg_get_instruction_number(ureg));
      ureg_ENDIF(ureg);

      /* 7: GREATEREQUAL */
      l = 0;
      ureg_SEQ(ureg, cmp, fn, ureg_imm1f(ureg, 7.0f));
      ureg_IF(ureg, ureg_scalar(ureg_src(cmp), TGSI_SWIZZLE_X), &l);
      ureg_SGE(ureg, pass, a, ref);
      ureg_fixup_label(ureg, l, ureg_get_instruction_number(ureg));
      ureg_ENDIF(ureg);

      /* KILL_IF if pass < 0.5 */
      ureg_ADD(ureg, cmp, ureg_scalar(ureg_src(pass), TGSI_SWIZZLE_X),
               ureg_imm1f(ureg, -0.5f));
      ureg_KILL_IF(ureg, ureg_scalar(ureg_src(cmp), TGSI_SWIZZLE_X));
      ureg_release_temporary(ureg, cmp);
      ureg_release_temporary(ureg, pass);
   }
   ureg_fixup_label(ureg, lbl_end, ureg_get_instruction_number(ureg));
   ureg_ENDIF(ureg);
}

static void
emit_ps_epilogue(struct d3d9_tx *tx)
{
   if (tx->major == 1 && !tx->r_color0_written && tx->r_decl[0]) {
      struct ureg_dst c0 = get_ps_color_out(tx, 0);
      ureg_MOV(tx->ureg, c0, ureg_src(tx->r[0]));
   }
   if (!tx->o_color_decl[0])
      return;

   ensure_cb0(tx);
   emit_alpha_test_kill(tx->ureg, ureg_src(tx->r_color0));
   ureg_MOV(tx->ureg, tx->o_color[0], ureg_src(tx->r_color0));
}

bool
d3d9_translate_shader(const uint32_t *bytecode,
                      uint32_t byte_size,
                      struct d3d9_shader_info *out)
{
   if (!bytecode || byte_size < 8 || !out)
      return false;

   memset(out, 0, sizeof(*out));
   unsigned word_count = byte_size / 4u;
   uint32_t ver = bytecode[0];
   uint32_t kind = ver >> 16;
   if (kind != 0xFFFEu && kind != 0xFFFFu)
      return false;

   struct d3d9_tx *tx = (struct d3d9_tx *)calloc(1, sizeof(*tx));
   if (!tx)
      return false;

   tx->is_ps = (kind == 0xFFFFu);
   tx->major = (ver >> 8) & 0xFFu;
   tx->minor = ver & 0xFFu;
   tx->info = out;
   out->is_ps = tx->is_ps;
   out->major_ver = (uint8_t)tx->major;
   out->minor_ver = (uint8_t)tx->minor;

   tx->ureg = ureg_create(tx->is_ps ? MESA_SHADER_FRAGMENT : MESA_SHADER_VERTEX);
   if (!tx->ureg) {
      free(tx);
      return false;
   }

   unsigned if_stack[64];
   unsigned if_depth = 0;

   unsigned pos = 1;
   while (pos < word_count) {
      uint32_t inst = bytecode[pos++];
      unsigned opcode = inst & 0xFFFFu;

      if (opcode == D3DSIO_END)
         break;

      if (opcode == D3DSIO_COMMENT) {
         unsigned clen = (inst >> 16) & 0x7FFFu;
         if (pos + clen > word_count)
            break;
         pos += clen;
         continue;
      }

      if (opcode == D3DSIO_PHASE || opcode == D3DSIO_NOP)
         continue;

      unsigned inst_words = (tx->major >= 2) ? ((inst >> 24) & 0xFu)
                                             : sm1_operand_count(opcode, tx->is_ps);
      unsigned next_pos = pos + inst_words;
      if (next_pos > word_count)
         next_pos = word_count;

      /* Handle DEF / DEFI / DEFB */
      if (opcode == D3DSIO_DEF) {
         if (pos + 5 <= word_count) {
            uint32_t dtok = bytecode[pos];
            unsigned cidx = tok_const_idx(tok_reg_type(dtok), tok_reg_num(dtok));
            if (cidx < D3D9_MAX_CONST_F) {
               tx->def_f[cidx].defined = true;
               memcpy(tx->def_f[cidx].v, &bytecode[pos + 1], 16);
            }
         }
         pos = next_pos;
         continue;
      }
      if (opcode == D3DSIO_DEFI) {
         if (pos + 5 <= word_count) {
            unsigned cidx = tok_reg_num(bytecode[pos]);
            if (cidx < D3D9_MAX_CONST_I) {
               tx->def_i[cidx].defined = true;
               memcpy(tx->def_i[cidx].v, &bytecode[pos + 1], 16);
            }
         }
         pos = next_pos;
         continue;
      }
      if (opcode == D3DSIO_DEFB) {
         if (pos + 2 <= word_count) {
            unsigned cidx = tok_reg_num(bytecode[pos]);
            if (cidx < D3D9_MAX_CONST_B) {
               tx->def_b[cidx].defined = true;
               tx->def_b[cidx].v = (bytecode[pos + 1] != 0);
            }
         }
         pos = next_pos;
         continue;
      }

      /* Handle DCL */
      if (opcode == D3DSIO_DCL) {
         if (pos + 2 <= word_count) {
            uint32_t dcl_tok = bytecode[pos];
            uint32_t reg_tok = bytecode[pos + 1];
            unsigned rtype = tok_reg_type(reg_tok);
            unsigned rnum = tok_reg_num(reg_tok);
            unsigned usage = dcl_tok & 0x1Fu;
            unsigned usage_idx = (dcl_tok >> 16) & 0xFu;

            if (rtype == D3DSPR_SAMPLER) {
               unsigned ttype = (dcl_tok >> 27) & 0xFu;
               uint8_t target = TGSI_TEXTURE_2D;
               if (ttype == 3)
                  target = TGSI_TEXTURE_CUBE;
               else if (ttype == 4)
                  target = TGSI_TEXTURE_3D;
               get_sampler(tx, rnum);
               if (rnum < D3D9_MAX_SAMPLERS) {
                  tx->sampler_target[rnum] = target;
                  out->sampler_target[rnum] = target;
               }
            } else if (!tx->is_ps && rtype == D3DSPR_INPUT) {
               get_vs_input(tx, rnum, usage, usage_idx);
            } else if (!tx->is_ps && rtype == D3DSPR_OUTPUT) {
               if (rnum < D3D9_MAX_REGS && !tx->o_out_decl[rnum]) {
                  if (usage == D3D9_USAGE_POSITION && usage_idx == 0) {
                     tx->o_out[rnum] = get_vs_pos_out(tx);
                  } else if (usage == D3D9_USAGE_PSIZE) {
                     tx->o_out[rnum] = ureg_DECL_output(tx->ureg, TGSI_SEMANTIC_PSIZE, 0);
                  } else {
                     unsigned gen = d3d9_semantic_to_generic(usage, usage_idx);
                     tx->o_out[rnum] = ureg_DECL_output(tx->ureg, TGSI_SEMANTIC_GENERIC, gen);
                  }
                  tx->o_out_decl[rnum] = true;
               }
            } else if (tx->is_ps && rtype == D3DSPR_INPUT) {
               if (tx->major < 3)
                  get_ps_input_v(tx, rnum, D3D9_USAGE_COLOR, rnum);
               else
                  get_ps_input_v(tx, rnum, usage, usage_idx);
            } else if (tx->is_ps && rtype == D3DSPR_TEXTURE) {
               get_ps_input_t(tx, rnum);
            } else if (tx->is_ps && rtype == D3DSPR_MISCTYPE) {
               struct d3d9_param mp = { reg_tok, false, 0, rtype, rnum };
               (void)get_src_reg(tx, &mp);
            }
         }
         pos = next_pos;
         continue;
      }

      /* Skip predicate token if instruction is predicated */
      bool predicated = (inst & 0x10000000u) != 0;

      /* Flow control opcodes without dst */
      if (opcode == D3DSIO_IF || opcode == D3DSIO_IFC) {
         unsigned lbl = 0;
         struct d3d9_param p0, p1;
         if (opcode == D3DSIO_IF) {
            if (read_param(bytecode, next_pos, &pos, tx->major, &p0)) {
               struct ureg_src s0 = get_src_reg(tx, &p0);
               ureg_IF(tx->ureg, ureg_scalar(s0, TGSI_SWIZZLE_X), &lbl);
            }
         } else {
            if (read_param(bytecode, next_pos, &pos, tx->major, &p0) &&
                read_param(bytecode, next_pos, &pos, tx->major, &p1)) {
               struct ureg_dst c = ureg_DECL_temporary(tx->ureg);
               emit_compare(tx, (inst >> 16) & 0xFFu, c,
                            get_src_reg(tx, &p0), get_src_reg(tx, &p1));
               ureg_IF(tx->ureg, ureg_scalar(ureg_src(c), TGSI_SWIZZLE_X), &lbl);
               ureg_release_temporary(tx->ureg, c);
            }
         }
         if (if_depth < 64)
            if_stack[if_depth++] = lbl;
         pos = next_pos;
         continue;
      }
      if (opcode == D3DSIO_ELSE) {
         if (if_depth > 0) {
            unsigned lbl = 0;
            ureg_ELSE(tx->ureg, &lbl);
            ureg_fixup_label(tx->ureg, if_stack[if_depth - 1],
                             ureg_get_instruction_number(tx->ureg));
            if_stack[if_depth - 1] = lbl;
         }
         pos = next_pos;
         continue;
      }
      if (opcode == D3DSIO_ENDIF) {
         if (if_depth > 0) {
            --if_depth;
            ureg_fixup_label(tx->ureg, if_stack[if_depth],
                             ureg_get_instruction_number(tx->ureg));
            ureg_ENDIF(tx->ureg);
         }
         pos = next_pos;
         continue;
      }
      if (opcode == D3DSIO_REP || opcode == D3DSIO_LOOP) {
         struct d3d9_param p0, p1;
         if (tx->loop_depth < D3D9_MAX_LOOP_NEST) {
            struct d3d9_loop_frame *lf = &tx->loops[tx->loop_depth++];
            lf->is_rep = (opcode == D3DSIO_REP);
            lf->counter = ureg_DECL_temporary(tx->ureg);
            lf->iter = ureg_DECL_temporary(tx->ureg);
            if (lf->is_rep) {
               if (read_param(bytecode, next_pos, &pos, tx->major, &p0)) {
                  struct ureg_src s0 = get_src_reg(tx, &p0);
                  ureg_MOV(tx->ureg, lf->counter, ureg_scalar(s0, TGSI_SWIZZLE_X));
               } else {
                  ureg_MOV(tx->ureg, lf->counter, ureg_imm1f(tx->ureg, 0.0f));
               }
               ureg_MOV(tx->ureg, lf->iter, ureg_imm1f(tx->ureg, 0.0f));
               lf->step = ureg_imm1f(tx->ureg, 1.0f);
            } else {
               /* LOOP aL, iN: iN.x = count, iN.y = start, iN.z = step */
               read_param(bytecode, next_pos, &pos, tx->major, &p0);
               if (read_param(bytecode, next_pos, &pos, tx->major, &p1)) {
                  struct ureg_src s1 = get_src_reg(tx, &p1);
                  ureg_MOV(tx->ureg, lf->counter, ureg_scalar(s1, TGSI_SWIZZLE_X));
                  ureg_MOV(tx->ureg, lf->iter, ureg_scalar(s1, TGSI_SWIZZLE_Y));
                  lf->step = ureg_scalar(s1, TGSI_SWIZZLE_Z);
               } else {
                  ureg_MOV(tx->ureg, lf->counter, ureg_imm1f(tx->ureg, 0.0f));
                  ureg_MOV(tx->ureg, lf->iter, ureg_imm1f(tx->ureg, 0.0f));
                  lf->step = ureg_imm1f(tx->ureg, 1.0f);
               }
            }
            lf->bgn_lbl = 0;
            ureg_BGNLOOP(tx->ureg, &lf->bgn_lbl);
            struct ureg_dst cond = ureg_DECL_temporary(tx->ureg);
            unsigned lb = 0;
            ureg_SLE(tx->ureg, cond, ureg_src(lf->counter), ureg_imm1f(tx->ureg, 0.0f));
            ureg_IF(tx->ureg, ureg_scalar(ureg_src(cond), TGSI_SWIZZLE_X), &lb);
            ureg_BRK(tx->ureg);
            ureg_fixup_label(tx->ureg, lb, ureg_get_instruction_number(tx->ureg));
            ureg_ENDIF(tx->ureg);
            ureg_release_temporary(tx->ureg, cond);
         }
         pos = next_pos;
         continue;
      }
      if (opcode == D3DSIO_ENDREP || opcode == D3DSIO_ENDLOOP) {
         if (tx->loop_depth > 0) {
            struct d3d9_loop_frame *lf = &tx->loops[--tx->loop_depth];
            ureg_ADD(tx->ureg, lf->counter, ureg_src(lf->counter), ureg_imm1f(tx->ureg, -1.0f));
            ureg_ADD(tx->ureg, lf->iter, ureg_src(lf->iter), lf->step);
            unsigned end_lbl = 0;
            ureg_ENDLOOP(tx->ureg, &end_lbl);
            ureg_fixup_label(tx->ureg, lf->bgn_lbl, ureg_get_instruction_number(tx->ureg) - 1);
            ureg_fixup_label(tx->ureg, end_lbl, lf->bgn_lbl);
            ureg_release_temporary(tx->ureg, lf->counter);
            ureg_release_temporary(tx->ureg, lf->iter);
         }
         pos = next_pos;
         continue;
      }
      if (opcode == D3DSIO_BREAK) {
         ureg_BRK(tx->ureg);
         pos = next_pos;
         continue;
      }
      if (opcode == D3DSIO_BREAKC) {
         struct d3d9_param p0, p1;
         if (read_param(bytecode, next_pos, &pos, tx->major, &p0) &&
             read_param(bytecode, next_pos, &pos, tx->major, &p1)) {
            struct ureg_dst c = ureg_DECL_temporary(tx->ureg);
            unsigned lb = 0;
            emit_compare(tx, (inst >> 16) & 0xFFu, c,
                         get_src_reg(tx, &p0), get_src_reg(tx, &p1));
            ureg_IF(tx->ureg, ureg_scalar(ureg_src(c), TGSI_SWIZZLE_X), &lb);
            ureg_BRK(tx->ureg);
            ureg_fixup_label(tx->ureg, lb, ureg_get_instruction_number(tx->ureg));
            ureg_ENDIF(tx->ureg);
            ureg_release_temporary(tx->ureg, c);
         }
         pos = next_pos;
         continue;
      }
      if (opcode == D3DSIO_TEXKILL) {
         struct d3d9_param p0;
         if (read_param(bytecode, next_pos, &pos, tx->major, &p0)) {
            struct ureg_src s0 = get_src_reg(tx, &p0);
            /* D3D9 texkill discards if any of x, y, z < 0 (NOT w!). */
            ureg_KILL_IF(tx->ureg, ureg_swizzle(s0, 0, 1, 2, 0));
         }
         pos = next_pos;
         continue;
      }
      if (opcode == D3DSIO_RET || opcode == D3DSIO_LABEL ||
          opcode == D3DSIO_CALL || opcode == D3DSIO_CALLNZ) {
         pos = next_pos;
         continue;
      }

      /* Read destination + up to 4 source operands */
      struct d3d9_param dst_p;
      if (!read_param(bytecode, next_pos, &pos, tx->major, &dst_p)) {
         pos = next_pos;
         continue;
      }
      if (predicated) {
         struct d3d9_param pred_p;
         read_param(bytecode, next_pos, &pos, tx->major, &pred_p);
      }

      struct d3d9_param src_p[4];
      unsigned nsrc = 0;
      while (pos < next_pos && nsrc < 4) {
         if (!read_param(bytecode, next_pos, &pos, tx->major, &src_p[nsrc]))
            break;
         nsrc++;
      }

      struct ureg_dst dst = get_dst_reg(tx, &dst_p);
      struct ureg_src s[4];
      for (unsigned i = 0; i < nsrc; ++i)
         s[i] = get_src_reg(tx, &src_p[i]);
      for (unsigned i = nsrc; i < 4; ++i)
         s[i] = ureg_imm1f(tx->ureg, 0.0f);

      switch (opcode) {
      case D3DSIO_MOV:
         if (!tx->is_ps && dst_p.type == D3DSPR_ADDR)
            ureg_ARL(tx->ureg, dst, s[0]);
         else
            ureg_MOV(tx->ureg, dst, s[0]);
         break;
      case D3DSIO_MOVA:
         ureg_ARR(tx->ureg, dst, s[0]);
         break;
      case D3DSIO_ADD:
         ureg_ADD(tx->ureg, dst, s[0], s[1]);
         break;
      case D3DSIO_SUB:
         ureg_ADD(tx->ureg, dst, s[0], ureg_negate(s[1]));
         break;
      case D3DSIO_MUL:
         ureg_MUL(tx->ureg, dst, s[0], s[1]);
         break;
      case D3DSIO_MAD:
         ureg_MAD(tx->ureg, dst, s[0], s[1], s[2]);
         break;
      case D3DSIO_RCP:
         ureg_RCP(tx->ureg, dst, ureg_scalar(s[0], TGSI_SWIZZLE_X));
         break;
      case D3DSIO_RSQ:
         ureg_RSQ(tx->ureg, dst, ureg_abs(ureg_scalar(s[0], TGSI_SWIZZLE_X)));
         break;
      case D3DSIO_DP3:
         ureg_DP3(tx->ureg, dst, s[0], s[1]);
         break;
      case D3DSIO_DP4:
         ureg_DP4(tx->ureg, dst, s[0], s[1]);
         break;
      case D3DSIO_MIN:
         ureg_MIN(tx->ureg, dst, s[0], s[1]);
         break;
      case D3DSIO_MAX:
         ureg_MAX(tx->ureg, dst, s[0], s[1]);
         break;
      case D3DSIO_SLT:
         ureg_SLT(tx->ureg, dst, s[0], s[1]);
         break;
      case D3DSIO_SGE:
         ureg_SGE(tx->ureg, dst, s[0], s[1]);
         break;
      case D3DSIO_EXP:
      case D3DSIO_EXPP:
         ureg_EX2(tx->ureg, dst, ureg_scalar(s[0], TGSI_SWIZZLE_X));
         break;
      case D3DSIO_LOG:
      case D3DSIO_LOGP:
         ureg_LG2(tx->ureg, dst, ureg_abs(ureg_scalar(s[0], TGSI_SWIZZLE_X)));
         break;
      case D3DSIO_POW:
         ureg_POW(tx->ureg, dst, ureg_abs(ureg_scalar(s[0], TGSI_SWIZZLE_X)),
                  ureg_scalar(s[1], TGSI_SWIZZLE_X));
         break;
      case D3DSIO_FRC:
         ureg_FRC(tx->ureg, dst, s[0]);
         break;
      case D3DSIO_ABS:
         ureg_MOV(tx->ureg, dst, ureg_abs(s[0]));
         break;
      case D3DSIO_LRP:
         ureg_LRP(tx->ureg, dst, s[0], s[1], s[2]);
         break;
      case D3DSIO_LIT: {
         struct ureg_dst t = ureg_DECL_temporary(tx->ureg);
         struct ureg_dst p = ureg_DECL_temporary(tx->ureg);
         ureg_MOV(tx->ureg, ureg_writemask(t, TGSI_WRITEMASK_XW), ureg_imm1f(tx->ureg, 1.0f));
         ureg_MAX(tx->ureg, ureg_writemask(t, TGSI_WRITEMASK_Y),
                  ureg_scalar(s[0], TGSI_SWIZZLE_X), ureg_imm1f(tx->ureg, 0.0f));
         ureg_MAX(tx->ureg, ureg_writemask(p, TGSI_WRITEMASK_X),
                  ureg_scalar(s[0], TGSI_SWIZZLE_Y), ureg_imm1f(tx->ureg, 0.0f));
         ureg_POW(tx->ureg, ureg_writemask(p, TGSI_WRITEMASK_Y),
                  ureg_scalar(ureg_src(p), TGSI_SWIZZLE_X), ureg_scalar(s[0], TGSI_SWIZZLE_W));
         ureg_CMP(tx->ureg, ureg_writemask(t, TGSI_WRITEMASK_Z),
                  ureg_negate(ureg_scalar(s[0], TGSI_SWIZZLE_X)),
                  ureg_scalar(ureg_src(p), TGSI_SWIZZLE_Y), ureg_imm1f(tx->ureg, 0.0f));
         ureg_MOV(tx->ureg, dst, ureg_src(t));
         ureg_release_temporary(tx->ureg, p);
         ureg_release_temporary(tx->ureg, t);
         break;
      }
      case D3DSIO_DST: {
         struct ureg_dst t = ureg_DECL_temporary(tx->ureg);
         ureg_MOV(tx->ureg, ureg_writemask(t, TGSI_WRITEMASK_X), ureg_imm1f(tx->ureg, 1.0f));
         ureg_MUL(tx->ureg, ureg_writemask(t, TGSI_WRITEMASK_Y),
                  ureg_scalar(s[0], TGSI_SWIZZLE_Y), ureg_scalar(s[1], TGSI_SWIZZLE_Y));
         ureg_MOV(tx->ureg, ureg_writemask(t, TGSI_WRITEMASK_Z), ureg_scalar(s[0], TGSI_SWIZZLE_Z));
         ureg_MOV(tx->ureg, ureg_writemask(t, TGSI_WRITEMASK_W), ureg_scalar(s[1], TGSI_SWIZZLE_W));
         ureg_MOV(tx->ureg, dst, ureg_src(t));
         ureg_release_temporary(tx->ureg, t);
         break;
      }
      case D3DSIO_CRS: {
         struct ureg_dst t = ureg_DECL_temporary(tx->ureg);
         ureg_MUL(tx->ureg, t, ureg_swizzle(s[0], 1, 2, 0, 3), ureg_swizzle(s[1], 2, 0, 1, 3));
         ureg_MAD(tx->ureg, dst, ureg_negate(ureg_swizzle(s[0], 2, 0, 1, 3)),
                  ureg_swizzle(s[1], 1, 2, 0, 3), ureg_src(t));
         ureg_release_temporary(tx->ureg, t);
         break;
      }
      case D3DSIO_NRM: {
         struct ureg_dst t = ureg_DECL_temporary(tx->ureg);
         ureg_DP3(tx->ureg, t, s[0], s[0]);
         ureg_RSQ(tx->ureg, t, ureg_scalar(ureg_src(t), TGSI_SWIZZLE_X));
         ureg_MUL(tx->ureg, dst, s[0], ureg_scalar(ureg_src(t), TGSI_SWIZZLE_X));
         ureg_release_temporary(tx->ureg, t);
         break;
      }
      case D3DSIO_SINCOS: {
         struct ureg_dst t = ureg_DECL_temporary(tx->ureg);
         ureg_COS(tx->ureg, ureg_writemask(t, TGSI_WRITEMASK_X),
                  ureg_scalar(s[0], TGSI_SWIZZLE_X));
         ureg_SIN(tx->ureg, ureg_writemask(t, TGSI_WRITEMASK_Y),
                  ureg_scalar(s[0], TGSI_SWIZZLE_X));
         ureg_MOV(tx->ureg, dst, ureg_src(t));
         ureg_release_temporary(tx->ureg, t);
         break;
      }
      case D3DSIO_CMP:
         /* D3D9 cmp: dst = (src0 >= 0) ? src1 : src2.
          * TGSI CMP: dst = (src0 < 0) ? src1 : src2 -> swap src1 & src2! */
         ureg_CMP(tx->ureg, dst, s[0], s[2], s[1]);
         break;
      case D3DSIO_CND: {
         /* D3D9 cnd: dst = (src0 > 0.5) ? src1 : src2 */
         struct ureg_dst t = ureg_DECL_temporary(tx->ureg);
         ureg_ADD(tx->ureg, t, ureg_imm1f(tx->ureg, 0.5f), ureg_negate(s[0]));
         ureg_CMP(tx->ureg, dst, ureg_src(t), s[1], s[2]);
         ureg_release_temporary(tx->ureg, t);
         break;
      }
      case D3DSIO_DP2ADD: {
         struct ureg_dst t = ureg_DECL_temporary(tx->ureg);
         ureg_DP2(tx->ureg, t, s[0], s[1]);
         ureg_ADD(tx->ureg, dst, ureg_scalar(ureg_src(t), TGSI_SWIZZLE_X),
                  ureg_scalar(s[2], TGSI_SWIZZLE_X));
         ureg_release_temporary(tx->ureg, t);
         break;
      }
      case D3DSIO_SGN:
         ureg_SSG(tx->ureg, dst, s[0]);
         break;
      case D3DSIO_DSX:
         ureg_DDX(tx->ureg, dst, s[0]);
         break;
      case D3DSIO_DSY:
         ureg_DDY(tx->ureg, dst, s[0]);
         break;
      case D3DSIO_SETP:
         emit_compare(tx, (inst >> 16) & 0xFFu, dst, s[0], s[1]);
         break;
      case D3DSIO_M4x4:
      case D3DSIO_M4x3:
      case D3DSIO_M3x4:
      case D3DSIO_M3x3:
      case D3DSIO_M3x2: {
         unsigned rows = (opcode == D3DSIO_M4x4 || opcode == D3DSIO_M3x4) ? 4 :
                         (opcode == D3DSIO_M4x3 || opcode == D3DSIO_M3x3) ? 3 : 2;
         bool dp4 = (opcode == D3DSIO_M4x4 || opcode == D3DSIO_M4x3);
         for (unsigned row = 0; row < rows; ++row) {
            struct d3d9_param mp = src_p[1];
            mp.num += row;
            struct ureg_src mrow = get_src_reg(tx, &mp);
            struct ureg_dst drow = ureg_writemask(dst, 1u << row);
            if (dp4)
               ureg_DP4(tx->ureg, drow, s[0], mrow);
            else
               ureg_DP3(tx->ureg, drow, s[0], mrow);
         }
         break;
      }
      case D3DSIO_TEXCOORD:
         if (tx->major == 1)
            ureg_MOV(tx->ureg, dst, get_ps_input_t(tx, dst_p.num));
         break;
      case D3DSIO_TEX: {
         if (tx->major == 1) {
            unsigned sidx = dst_p.num & 15u;
            struct ureg_src samp = get_sampler(tx, sidx);
            struct ureg_src coord = get_ps_input_t(tx, sidx);
            ureg_TEX(tx->ureg, dst, tx->sampler_target[sidx], coord, samp);
         } else {
            unsigned sidx = (nsrc >= 2) ? (src_p[1].num & 15u) : 0u;
            struct ureg_src samp = get_sampler(tx, sidx);
            uint8_t tgt = tx->sampler_target[sidx];
            unsigned spec = (inst >> 16) & 0xFFu;
            if (spec == 1) /* D3DSI_TEXLD_PROJECT */
               ureg_TXP(tx->ureg, dst, tgt, s[0], samp);
            else if (spec == 2) /* D3DSI_TEXLD_BIAS */
               ureg_TXB(tx->ureg, dst, tgt, s[0], samp);
            else
               ureg_TEX(tx->ureg, dst, tgt, s[0], samp);
         }
         break;
      }
      case D3DSIO_TEXLDL: {
         unsigned sidx = (nsrc >= 2) ? (src_p[1].num & 15u) : 0u;
         struct ureg_src samp = get_sampler(tx, sidx);
         ureg_TXL(tx->ureg, dst, tx->sampler_target[sidx], s[0], samp);
         break;
      }
      case D3DSIO_TEXLDD: {
         unsigned sidx = (nsrc >= 2) ? (src_p[1].num & 15u) : 0u;
         struct ureg_src samp = get_sampler(tx, sidx);
         ureg_TXD(tx->ureg, dst, tx->sampler_target[sidx], s[0], s[2], s[3], samp);
         break;
      }
      default:
         break;
      }

      if (tx->major == 1)
         apply_dst_shift(tx, dst, dst_p.token);

      pos = next_pos;
   }

   /* Close any unclosed blocks gracefully so TGSI validation never crashes */
   while (if_depth > 0) {
      --if_depth;
      ureg_fixup_label(tx->ureg, if_stack[if_depth],
                       ureg_get_instruction_number(tx->ureg));
      ureg_ENDIF(tx->ureg);
   }
   while (tx->loop_depth > 0) {
      struct d3d9_loop_frame *lf = &tx->loops[--tx->loop_depth];
      unsigned end_lbl = 0;
      ureg_ENDLOOP(tx->ureg, &end_lbl);
      ureg_fixup_label(tx->ureg, lf->bgn_lbl, ureg_get_instruction_number(tx->ureg) - 1);
      ureg_fixup_label(tx->ureg, end_lbl, lf->bgn_lbl);
   }

   if (tx->is_ps)
      emit_ps_epilogue(tx);
   else if (!tx->o_pos_decl) {
      struct ureg_dst opos = get_vs_pos_out(tx);
      ureg_MOV(tx->ureg, opos, ureg_imm4f(tx->ureg, 0.0f, 0.0f, 0.0f, 1.0f));
   }

   ureg_END(tx->ureg);
   out->tokens = ureg_get_tokens(tx->ureg, &out->num_tokens);
   ureg_destroy(tx->ureg);
   free(tx);
   return out->tokens != NULL;
}

/* D3D9 FFP TextureOp and TextureArg constants (matching d3d9types.h) */
#define D3D9_TOP_DISABLE                   1
#define D3D9_TOP_SELECTARG1                2
#define D3D9_TOP_SELECTARG2                3
#define D3D9_TOP_MODULATE                  4
#define D3D9_TOP_MODULATE2X                5
#define D3D9_TOP_MODULATE4X                6
#define D3D9_TOP_ADD                       7
#define D3D9_TOP_ADDSIGNED                 8
#define D3D9_TOP_ADDSIGNED2X               9
#define D3D9_TOP_SUBTRACT                  10
#define D3D9_TOP_ADDSMOOTH                 11
#define D3D9_TOP_BLENDDIFFUSEALPHA         12
#define D3D9_TOP_BLENDTEXTUREALPHA         13
#define D3D9_TOP_BLENDFACTORALPHA          14
#define D3D9_TOP_BLENDTEXTUREALPHAPM       15
#define D3D9_TOP_BLENDCURRENTALPHA         16
#define D3D9_TOP_PREMODULATE               17
#define D3D9_TOP_MODULATEALPHA_ADDCOLOR    18
#define D3D9_TOP_MODULATECOLOR_ADDALPHA    19
#define D3D9_TOP_MODULATEINVALPHA_ADDCOLOR 20
#define D3D9_TOP_MODULATEINVCOLOR_ADDALPHA 21
#define D3D9_TOP_DOTPRODUCT3               24
#define D3D9_TOP_MULTIPLYADD               25
#define D3D9_TOP_LERP                      26

#define D3D9_TA_SELECTMASK                 0x0Fu
#define D3D9_TA_DIFFUSE                    0u
#define D3D9_TA_CURRENT                    1u
#define D3D9_TA_TEXTURE                    2u
#define D3D9_TA_TFACTOR                    3u
#define D3D9_TA_SPECULAR                   4u
#define D3D9_TA_TEMP                       5u
#define D3D9_TA_CONSTANT                   6u
#define D3D9_TA_COMPLEMENT                 0x10u
#define D3D9_TA_ALPHAREPLICATE             0x20u

const struct tgsi_token *
d3d9_create_ffp_vs(const struct d3d9_ffp_vs_key *key,
                   struct d3d9_shader_info *out)
{
   if (!key || !out)
      return NULL;

   memset(out, 0, sizeof(*out));
   out->is_ps = false;
   out->major_ver = 3;

   struct ureg_program *ureg = ureg_create(MESA_SHADER_VERTEX);
   if (!ureg)
      return NULL;

   ureg_DECL_constant2D(ureg, 0, D3D9_CB_TOTAL_VEC4 - 1, 0);

   unsigned slot = 0;
   struct ureg_src in_pos = ureg_DECL_vs_input(ureg, slot);
   out->vs_inputs[slot].usage = key->rhw ? D3D9_USAGE_POSITIONT : D3D9_USAGE_POSITION;
   out->vs_inputs[slot].usage_index = 0;
   out->vs_inputs[slot].reg_index = 0;
   out->vs_inputs[slot].tgsi_slot = (uint8_t)slot;
   slot++;

   struct ureg_src in_col0 = ureg_imm4f(ureg, 1.0f, 1.0f, 1.0f, 1.0f);
   if (key->has_col0) {
      in_col0 = ureg_DECL_vs_input(ureg, slot);
      out->vs_inputs[slot].usage = D3D9_USAGE_COLOR;
      out->vs_inputs[slot].usage_index = 0;
      out->vs_inputs[slot].reg_index = 1;
      out->vs_inputs[slot].tgsi_slot = (uint8_t)slot;
      slot++;
   }

   struct ureg_src in_col1 = ureg_imm4f(ureg, 0.0f, 0.0f, 0.0f, 1.0f);
   if (key->has_col1) {
      in_col1 = ureg_DECL_vs_input(ureg, slot);
      out->vs_inputs[slot].usage = D3D9_USAGE_COLOR;
      out->vs_inputs[slot].usage_index = 1;
      out->vs_inputs[slot].reg_index = 2;
      out->vs_inputs[slot].tgsi_slot = (uint8_t)slot;
      slot++;
   }

   struct ureg_src in_tex[8];
   for (unsigned t = 0; t < 8; ++t) {
      if (key->tex_mask & (1u << t)) {
         in_tex[t] = ureg_DECL_vs_input(ureg, slot);
         out->vs_inputs[slot].usage = D3D9_USAGE_TEXCOORD;
         out->vs_inputs[slot].usage_index = (uint8_t)t;
         out->vs_inputs[slot].reg_index = (uint8_t)(3 + t);
         out->vs_inputs[slot].tgsi_slot = (uint8_t)slot;
         slot++;
      } else {
         in_tex[t] = ureg_imm4f(ureg, 0.0f, 0.0f, 0.0f, 1.0f);
      }
   }
   out->num_inputs = slot;

   struct ureg_dst out_pos = ureg_DECL_output(ureg, TGSI_SEMANTIC_POSITION, 0);
   struct ureg_dst out_col0 = ureg_DECL_output(ureg, TGSI_SEMANTIC_GENERIC,
                                               d3d9_semantic_to_generic(D3D9_USAGE_COLOR, 0));

   if (key->rhw) {
      /* Convert screen-space (x, y, z, rhw) -> NDC via cb0[292] = (2/W, -2/H, -1 - 2*X/W, 1 + 2*Y/H) */
      struct ureg_src vp = ureg_src_dimension(ureg_src_register(TGSI_FILE_CONSTANT, D3D9_CB_AUX_BASE + 4), 0);
      struct ureg_dst p = ureg_DECL_temporary(ureg);
      ureg_MAD(ureg, ureg_writemask(p, TGSI_WRITEMASK_X),
               ureg_scalar(in_pos, TGSI_SWIZZLE_X),
               ureg_scalar(vp, TGSI_SWIZZLE_X),
               ureg_scalar(vp, TGSI_SWIZZLE_Z));
      ureg_MAD(ureg, ureg_writemask(p, TGSI_WRITEMASK_Y),
               ureg_scalar(in_pos, TGSI_SWIZZLE_Y),
               ureg_scalar(vp, TGSI_SWIZZLE_Y),
               ureg_scalar(vp, TGSI_SWIZZLE_W));
      ureg_MOV(ureg, ureg_writemask(p, TGSI_WRITEMASK_Z), ureg_scalar(in_pos, TGSI_SWIZZLE_Z));
      ureg_MOV(ureg, ureg_writemask(p, TGSI_WRITEMASK_W), ureg_imm1f(ureg, 1.0f));
      ureg_MOV(ureg, out_pos, ureg_src(p));
      ureg_release_temporary(ureg, p);
   } else {
      /* Transform position by WVP matrix stored in cb0[288..291] (column vectors) */
      struct ureg_dst p = ureg_DECL_temporary(ureg);
      struct ureg_dst p4 = ureg_DECL_temporary(ureg);
      ureg_MOV(ureg, ureg_writemask(p4, TGSI_WRITEMASK_XYZ), in_pos);
      ureg_MOV(ureg, ureg_writemask(p4, TGSI_WRITEMASK_W), ureg_imm1f(ureg, 1.0f));
      for (unsigned row = 0; row < 4; ++row) {
         struct ureg_src m = ureg_src_dimension(
            ureg_src_register(TGSI_FILE_CONSTANT, D3D9_CB_AUX_BASE + row), 0);
         ureg_DP4(ureg, ureg_writemask(p, 1u << row), ureg_src(p4), m);
      }
      ureg_MOV(ureg, out_pos, ureg_src(p));
      ureg_release_temporary(ureg, p4);
      ureg_release_temporary(ureg, p);
   }

   ureg_MOV(ureg, out_col0, in_col0);
   if (key->has_col1) {
      struct ureg_dst out_col1 = ureg_DECL_output(ureg, TGSI_SEMANTIC_GENERIC,
                                                  d3d9_semantic_to_generic(D3D9_USAGE_COLOR, 1));
      ureg_MOV(ureg, out_col1, in_col1);
   }
   for (unsigned t = 0; t < 8; ++t) {
      if ((key->tex_mask & (1u << t)) || (t == 0 && key->tex_mask == 0)) {
         struct ureg_dst out_tex = ureg_DECL_output(ureg, TGSI_SEMANTIC_GENERIC,
                                                    d3d9_semantic_to_generic(D3D9_USAGE_TEXCOORD, t));
         ureg_MOV(ureg, out_tex, in_tex[t]);
      }
   }
   ureg_END(ureg);

   out->tokens = ureg_get_tokens(ureg, &out->num_tokens);
   ureg_destroy(ureg);
   return out->tokens;
}

static bool
ffp_op_uses_tex(uint8_t op, uint8_t a1, uint8_t a2, uint8_t a0)
{
   if (op == D3D9_TOP_DISABLE)
      return false;
   if (op == D3D9_TOP_BLENDTEXTUREALPHA || op == D3D9_TOP_BLENDTEXTUREALPHAPM)
      return true;
   if ((a1 & D3D9_TA_SELECTMASK) == D3D9_TA_TEXTURE)
      return true;
   if (op != D3D9_TOP_SELECTARG1 && (a2 & D3D9_TA_SELECTMASK) == D3D9_TA_TEXTURE)
      return true;
   if ((op == D3D9_TOP_MULTIPLYADD || op == D3D9_TOP_LERP) &&
       (a0 & D3D9_TA_SELECTMASK) == D3D9_TA_TEXTURE)
      return true;
   return false;
}

static void
ffp_load_arg(struct ureg_program *ureg,
             struct ureg_dst dst,
             uint8_t arg,
             struct ureg_src diffuse,
             struct ureg_src current,
             struct ureg_src tex,
             struct ureg_src tfactor,
             struct ureg_src specular,
             struct ureg_src temp_reg,
             struct ureg_src stage_const)
{
   struct ureg_src v;
   switch (arg & D3D9_TA_SELECTMASK) {
   case D3D9_TA_DIFFUSE:  v = diffuse; break;
   case D3D9_TA_CURRENT:  v = current; break;
   case D3D9_TA_TEXTURE:  v = tex; break;
   case D3D9_TA_TFACTOR:  v = tfactor; break;
   case D3D9_TA_SPECULAR: v = specular; break;
   case D3D9_TA_TEMP:     v = temp_reg; break;
   case D3D9_TA_CONSTANT: v = stage_const; break;
   default:               v = current; break;
   }
   if (arg & D3D9_TA_ALPHAREPLICATE)
      v = ureg_scalar(v, TGSI_SWIZZLE_W);
   if (arg & D3D9_TA_COMPLEMENT)
      ureg_ADD(ureg, dst, ureg_imm1f(ureg, 1.0f), ureg_negate(v));
   else
      ureg_MOV(ureg, dst, v);
}

static void
ffp_emit_op(struct ureg_program *ureg,
            struct ureg_dst dst,
            unsigned mask,
            uint8_t op,
            struct ureg_src a1,
            struct ureg_src a2,
            struct ureg_src a0,
            struct ureg_src diffuse,
            struct ureg_src current,
            struct ureg_src tex,
            struct ureg_src tfactor)
{
   struct ureg_dst d = ureg_writemask(dst, mask);
   struct ureg_dst d_sat = ureg_saturate(d);
   struct ureg_dst t = ureg_DECL_temporary(ureg);
   switch (op) {
   case D3D9_TOP_SELECTARG1:
      ureg_MOV(ureg, d, a1);
      break;
   case D3D9_TOP_SELECTARG2:
      ureg_MOV(ureg, d, a2);
      break;
   case D3D9_TOP_MODULATE:
      ureg_MUL(ureg, d, a1, a2);
      break;
   case D3D9_TOP_MODULATE2X:
      ureg_MUL(ureg, t, a1, a2);
      ureg_MUL(ureg, d_sat, ureg_src(t), ureg_imm1f(ureg, 2.0f));
      break;
   case D3D9_TOP_MODULATE4X:
      ureg_MUL(ureg, t, a1, a2);
      ureg_MUL(ureg, d_sat, ureg_src(t), ureg_imm1f(ureg, 4.0f));
      break;
   case D3D9_TOP_ADD:
      ureg_ADD(ureg, d_sat, a1, a2);
      break;
   case D3D9_TOP_ADDSIGNED:
      ureg_ADD(ureg, t, a1, a2);
      ureg_ADD(ureg, d_sat, ureg_src(t), ureg_imm1f(ureg, -0.5f));
      break;
   case D3D9_TOP_ADDSIGNED2X:
      ureg_ADD(ureg, t, a1, a2);
      ureg_MAD(ureg, d_sat, ureg_src(t), ureg_imm1f(ureg, 2.0f), ureg_imm1f(ureg, -1.0f));
      break;
   case D3D9_TOP_SUBTRACT:
      ureg_ADD(ureg, d_sat, a1, ureg_negate(a2));
      break;
   case D3D9_TOP_ADDSMOOTH:
      /* a1 + a2 - a1*a2 */
      ureg_MUL(ureg, t, a1, a2);
      ureg_ADD(ureg, t, a1, ureg_negate(ureg_src(t)));
      ureg_ADD(ureg, d_sat, ureg_src(t), a2);
      break;
   case D3D9_TOP_BLENDDIFFUSEALPHA:
      ureg_LRP(ureg, d, ureg_scalar(diffuse, TGSI_SWIZZLE_W), a1, a2);
      break;
   case D3D9_TOP_BLENDTEXTUREALPHA:
      ureg_LRP(ureg, d, ureg_scalar(tex, TGSI_SWIZZLE_W), a1, a2);
      break;
   case D3D9_TOP_BLENDFACTORALPHA:
      ureg_LRP(ureg, d, ureg_scalar(tfactor, TGSI_SWIZZLE_W), a1, a2);
      break;
   case D3D9_TOP_BLENDTEXTUREALPHAPM:
      /* a1 + a2 * (1 - tex.a) */
      ureg_ADD(ureg, t, ureg_imm1f(ureg, 1.0f), ureg_negate(ureg_scalar(tex, TGSI_SWIZZLE_W)));
      ureg_MAD(ureg, d_sat, a2, ureg_src(t), a1);
      break;
   case D3D9_TOP_BLENDCURRENTALPHA:
      ureg_LRP(ureg, d, ureg_scalar(current, TGSI_SWIZZLE_W), a1, a2);
      break;
   case D3D9_TOP_MODULATEALPHA_ADDCOLOR:
      ureg_MAD(ureg, d_sat, ureg_scalar(a1, TGSI_SWIZZLE_W), a2, a1);
      break;
   case D3D9_TOP_MODULATECOLOR_ADDALPHA:
      ureg_MAD(ureg, d_sat, a1, a2, ureg_scalar(a1, TGSI_SWIZZLE_W));
      break;
   case D3D9_TOP_MODULATEINVALPHA_ADDCOLOR:
      ureg_ADD(ureg, t, ureg_imm1f(ureg, 1.0f), ureg_negate(ureg_scalar(a1, TGSI_SWIZZLE_W)));
      ureg_MAD(ureg, d_sat, ureg_src(t), a2, a1);
      break;
   case D3D9_TOP_MODULATEINVCOLOR_ADDALPHA:
      ureg_ADD(ureg, t, ureg_imm1f(ureg, 1.0f), ureg_negate(a1));
      ureg_MAD(ureg, d_sat, ureg_src(t), a2, ureg_scalar(a1, TGSI_SWIZZLE_W));
      break;
   case D3D9_TOP_DOTPRODUCT3: {
      struct ureg_dst p1 = ureg_DECL_temporary(ureg);
      struct ureg_dst p2 = ureg_DECL_temporary(ureg);
      ureg_MAD(ureg, p1, a1, ureg_imm1f(ureg, 2.0f), ureg_imm1f(ureg, -1.0f));
      ureg_MAD(ureg, p2, a2, ureg_imm1f(ureg, 2.0f), ureg_imm1f(ureg, -1.0f));
      ureg_DP3(ureg, d_sat, ureg_src(p1), ureg_src(p2));
      ureg_release_temporary(ureg, p2);
      ureg_release_temporary(ureg, p1);
      break;
   }
   case D3D9_TOP_MULTIPLYADD:
      ureg_MAD(ureg, d_sat, a1, a2, a0);
      break;
   case D3D9_TOP_LERP:
      ureg_LRP(ureg, d, a0, a1, a2);
      break;
   default:
      ureg_MOV(ureg, d, a1);
      break;
   }
   ureg_release_temporary(ureg, t);
}

const struct tgsi_token *
d3d9_create_ffp_ps(const struct d3d9_ffp_ps_key *key,
                   struct d3d9_shader_info *out)
{
   if (!key || !out)
      return NULL;

   memset(out, 0, sizeof(*out));
   out->is_ps = true;
   out->major_ver = 3;

   struct ureg_program *ureg = ureg_create(MESA_SHADER_FRAGMENT);
   if (!ureg)
      return NULL;

   ureg_DECL_constant2D(ureg, 0, D3D9_CB_TOTAL_VEC4 - 1, 0);

   struct ureg_src in_col0 = ureg_imm4f(ureg, 1.0f, 1.0f, 1.0f, 1.0f);
   if (key->has_col0) {
      in_col0 = ureg_DECL_fs_input(ureg, TGSI_SEMANTIC_GENERIC,
                                   d3d9_semantic_to_generic(D3D9_USAGE_COLOR, 0),
                                   TGSI_INTERPOLATE_PERSPECTIVE);
   }
   struct ureg_src in_col1 = ureg_imm4f(ureg, 0.0f, 0.0f, 0.0f, 1.0f);
   if (key->has_col1) {
      in_col1 = ureg_DECL_fs_input(ureg, TGSI_SEMANTIC_GENERIC,
                                   d3d9_semantic_to_generic(D3D9_USAGE_COLOR, 1),
                                   TGSI_INTERPOLATE_PERSPECTIVE);
   }

   struct ureg_src tfactor = ureg_src_dimension(
      ureg_src_register(TGSI_FILE_CONSTANT, D3D9_CB_AUX_BASE + 1), 0);

   struct ureg_dst cur = ureg_DECL_temporary(ureg);
   struct ureg_dst tmp_reg = ureg_DECL_temporary(ureg);
   ureg_MOV(ureg, cur, in_col0);
   ureg_MOV(ureg, tmp_reg, ureg_imm4f(ureg, 0.0f, 0.0f, 0.0f, 0.0f));

   struct ureg_src tc_in[8];
   bool tc_decl[8] = { false };

   for (unsigned s = 0; s < D3D9_FFP_PS_MAX_STAGES; ++s) {
      const struct d3d9_ffp_stage_key *st = &key->st[s];
      if (st->color_op == D3D9_TOP_DISABLE)
         break;

      bool need_tex = ffp_op_uses_tex(st->color_op, st->color_arg1, st->color_arg2, st->color_arg0) ||
                      ffp_op_uses_tex(st->alpha_op, st->alpha_arg1, st->alpha_arg2, st->alpha_arg0);

      struct ureg_dst tex_sample = ureg_DECL_temporary(ureg);
      if (need_tex && st->has_tex) {
         unsigned tc = st->texcoord_idx & 7u;
         if (!tc_decl[tc]) {
            tc_in[tc] = ureg_DECL_fs_input(ureg, TGSI_SEMANTIC_GENERIC,
                                           d3d9_semantic_to_generic(D3D9_USAGE_TEXCOORD, tc),
                                           TGSI_INTERPOLATE_PERSPECTIVE);
            tc_decl[tc] = true;
         }
         struct ureg_src samp = ureg_DECL_sampler(ureg, s);
         out->sampler_mask |= (1u << s);
         out->sampler_target[s] = TGSI_TEXTURE_2D;
         ureg_TEX(ureg, tex_sample, TGSI_TEXTURE_2D, tc_in[tc], samp);
      } else {
         ureg_MOV(ureg, tex_sample, ureg_imm4f(ureg, 1.0f, 1.0f, 1.0f, 1.0f));
      }

      struct ureg_src st_const = ureg_src_dimension(
         ureg_src_register(TGSI_FILE_CONSTANT, D3D9_CB_AUX_BASE + 2 + s), 0);

      struct ureg_dst a1 = ureg_DECL_temporary(ureg);
      struct ureg_dst a2 = ureg_DECL_temporary(ureg);
      struct ureg_dst a0 = ureg_DECL_temporary(ureg);
      struct ureg_dst res_val = ureg_DECL_temporary(ureg);
      ureg_MOV(ureg, res_val, ureg_src(cur));

      /* Color channel (RGB) */
      ffp_load_arg(ureg, a1, st->color_arg1, in_col0, ureg_src(cur), ureg_src(tex_sample),
                   tfactor, in_col1, ureg_src(tmp_reg), st_const);
      ffp_load_arg(ureg, a2, st->color_arg2, in_col0, ureg_src(cur), ureg_src(tex_sample),
                   tfactor, in_col1, ureg_src(tmp_reg), st_const);
      if (st->color_op == D3D9_TOP_MULTIPLYADD || st->color_op == D3D9_TOP_LERP) {
         ffp_load_arg(ureg, a0, st->color_arg0, in_col0, ureg_src(cur), ureg_src(tex_sample),
                      tfactor, in_col1, ureg_src(tmp_reg), st_const);
      }
      ffp_emit_op(ureg, res_val, TGSI_WRITEMASK_XYZ, st->color_op,
                  ureg_src(a1), ureg_src(a2), ureg_src(a0),
                  in_col0, ureg_src(cur), ureg_src(tex_sample), tfactor);

      /* Alpha channel (W) */
      if (st->alpha_op != D3D9_TOP_DISABLE) {
         ffp_load_arg(ureg, a1, st->alpha_arg1, in_col0, ureg_src(cur), ureg_src(tex_sample),
                      tfactor, in_col1, ureg_src(tmp_reg), st_const);
         ffp_load_arg(ureg, a2, st->alpha_arg2, in_col0, ureg_src(cur), ureg_src(tex_sample),
                      tfactor, in_col1, ureg_src(tmp_reg), st_const);
         if (st->alpha_op == D3D9_TOP_MULTIPLYADD || st->alpha_op == D3D9_TOP_LERP) {
            ffp_load_arg(ureg, a0, st->alpha_arg0, in_col0, ureg_src(cur), ureg_src(tex_sample),
                         tfactor, in_col1, ureg_src(tmp_reg), st_const);
         }
         ffp_emit_op(ureg, res_val, TGSI_WRITEMASK_W, st->alpha_op,
                     ureg_src(a1), ureg_src(a2), ureg_src(a0),
                     in_col0, ureg_src(cur), ureg_src(tex_sample), tfactor);
      }

      if (st->result_arg == 1)
         ureg_MOV(ureg, tmp_reg, ureg_src(res_val));
      else
         ureg_MOV(ureg, cur, ureg_src(res_val));

      ureg_release_temporary(ureg, res_val);
      ureg_release_temporary(ureg, a0);
      ureg_release_temporary(ureg, a2);
      ureg_release_temporary(ureg, a1);
      ureg_release_temporary(ureg, tex_sample);
   }

   emit_alpha_test_kill(ureg, ureg_src(cur));

   struct ureg_dst out_col = ureg_DECL_output(ureg, TGSI_SEMANTIC_COLOR, 0);
   ureg_MOV(ureg, out_col, ureg_src(cur));

   ureg_release_temporary(ureg, tmp_reg);
   ureg_release_temporary(ureg, cur);
   ureg_END(ureg);
   out->tokens = ureg_get_tokens(ureg, &out->num_tokens);
   ureg_destroy(ureg);
   return out->tokens;
}
