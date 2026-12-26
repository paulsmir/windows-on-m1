/* GDI hardware acceleration, end to end on the CPU.
 *
 * A command buffer in the layout of DXGK_RENDERKM_COMMAND goes through
 * AppleAgxGdiTranslate, AppleAgxGdiJobValidate and AppleAgxGdiJobBuild, pass
 * by pass as DxgkDdiRenderGdi does. The CDM stream the job wrote is walked,
 * each launch's USC words lead to its arguments and kernel, and the kernel
 * runs over the launched grid. All surfaces must then equal a reference that
 * applies the WDK text to the same commands directly.
 *
 * With APPLE_AGX_GDI_NIR the kernel that runs is the generator's own NIR
 * (agx_gdi_kernels.c), instruction by instruction. Without it (no Mesa
 * build) a C statement of the kernels stands in. */
#ifdef APPLE_AGX_GDI_NIR
#define AGX_GDI_KERNELS_NO_MAIN
#include "agx_gdi_kernels.c"
#include "nir_constant_expressions.h"
#define put32 cdm_put32 /* one translation unit */
#include "apple_agx_cdm.c"
#undef put32
#include "apple_agx_gdi_job.c"
#else
#include "apple_agx_gdi_job.h"
#include "apple_agx_gdi_kernels.generated.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#endif
#undef assert
#define assert(x) \
  do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); \
       exit(1); } } while (0)

#define USC 0x1100000000ULL
#define ARENA_ADDRESS 0x11fe000000ULL
typedef APPLE_AGX_GDI_JOB_RECT BOX;
typedef unsigned int U32;
typedef unsigned long long U64;

static unsigned char arena_bytes[APPLE_AGX_GDI_ARENA_BYTES];
static const APPLE_AGX_GDI_ARENA arena = {arena_bytes, ARENA_ADDRESS,
                                          sizeof(arena_bytes), USC};

/* ---- Surfaces ------------------------------------------------------------ */
#define SURFACES_MAX 8
typedef struct {
  APPLE_AGX_GDI_SURFACE_VIEW v;
  unsigned char *now, *want;
  U32 pitch; /* the pitch that counts, wherever it comes from */
  int read_only;
} SURF;
static SURF surf[SURFACES_MAX];
static U64 seed = 88172645463325252ULL;
static U32 rnd(void) {
  seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
  return (U32)(seed >> 16);
}
static int between(int a, int b) { return a + (int)(rnd() % (U32)(b - a + 1)); }

static void surface(int i, U32 w, U32 h, U32 bpp, int command_pitch) {
  SURF *s = &surf[i];
  U32 k;
  free(s->now); free(s->want);
  memset(s, 0, sizeof(*s));
  s->pitch = w * bpp + 4u * (rnd() % 9u);
  s->pitch = (s->pitch + 3u) & ~3u;
  s->v.Va = 0x20000000ULL + 0x10000000ULL * (U32)i + 64u * (rnd() % 5u);
  s->v.Bytes = (U64)s->pitch * h;
  s->v.Width = w; s->v.Height = h; s->v.BytesPerPixel = bpp;
  s->v.Pitch = command_pitch ? 4u : s->pitch; /* must be ignored then */
  s->v.CommandPitch = (U32)command_pitch;
  s->now = malloc(s->v.Bytes); s->want = malloc(s->v.Bytes);
  for (k = 0; k < s->v.Bytes; ++k) {
    U32 r = rnd() % 8u; /* many 0 and 255: the special cases */
    s->now[k] = (unsigned char)(r == 0u ? 0u : r == 1u ? 255u : rnd());
  }
  memcpy(s->want, s->now, s->v.Bytes);
}
static int lookup(void *o, unsigned int i, int write,
                  APPLE_AGX_GDI_SURFACE_VIEW *v) {
  (void)o;
  if (i >= SURFACES_MAX || !surf[i].now || (write && surf[i].read_only))
    return 0;
  *v = surf[i].v;
  return 1;
}
static unsigned char *memory(U64 va, U32 bytes, int write) {
  int i;
  for (i = 0; i < SURFACES_MAX; ++i)
    if (surf[i].now && va >= surf[i].v.Va &&
        va + bytes <= surf[i].v.Va + surf[i].v.Bytes) {
      assert(!(write && surf[i].read_only));
      return surf[i].now + (va - surf[i].v.Va);
    }
  fprintf(stderr, "access outside every surface: %llx\n", va);
  exit(1);
}
static U32 get32(const unsigned char *p) {
  return p[0] | ((U32)p[1] << 8) | ((U32)p[2] << 16) | ((U32)p[3] << 24);
}
static U32 load(U64 va, U32 bytes) {
  const unsigned char *p = memory(va, bytes, 0);
  assert(!(va & (bytes - 1u)));
  return bytes == 1u ? p[0] : get32(p);
}
static void store(U64 va, U32 bytes, U32 value) {
  unsigned char *p = memory(va, bytes, 1);
  U32 i;
  assert(!(va & (bytes - 1u)));
  for (i = 0; i < bytes; ++i) p[i] = (unsigned char)(value >> (8u * i));
}

/* ---- Kernels ------------------------------------------------------------- */
#ifdef APPLE_AGX_GDI_NIR
static nir_shader *shaders[KERNEL_COUNT];
static nir_const_value (*ssa)[4];
static unsigned ssa_capacity;
static const unsigned char *run_args;
static U32 run_x, run_y;
static U64 steps;

static U64 scalar(nir_src *s, unsigned c) {
  return nir_const_value_as_uint(ssa[s->ssa->index][c], s->ssa->bit_size);
}
static void run_alu(nir_alu_instr *alu) {
  const nir_op_info *info = &nir_op_infos[alu->op];
  nir_const_value in[NIR_ALU_MAX_INPUTS][NIR_MAX_VEC_COMPONENTS];
  nir_const_value *source[NIR_ALU_MAX_INPUTS];
  unsigned bits = nir_alu_type_get_type_size(info->output_type)
                      ? 0 : alu->def.bit_size;
  uint16_t poison = 0;
  for (unsigned i = 0; i < info->num_inputs; ++i) {
    if (!nir_alu_type_get_type_size(info->input_types[i]))
      bits = alu->src[i].src.ssa->bit_size;
    for (unsigned c = 0; c < nir_ssa_alu_instr_src_components(alu, i); ++c)
      in[i][c] = ssa[alu->src[i].src.ssa->index][alu->src[i].swizzle[c]];
    source[i] = in[i];
  }
  assert(alu->def.num_components <= 4);
  nir_eval_const_opcode(alu->op, ssa[alu->def.index], &poison,
                        alu->def.num_components, bits ? bits : 32, source, 0);
  assert(!poison);
}
static void run_intrinsic(nir_intrinsic_instr *in) {
  nir_const_value *out = ssa[in->def.index];
  switch (in->intrinsic) {
  case nir_intrinsic_load_global_invocation_id:
    out[0] = nir_const_value_for_uint(run_x, 32);
    out[1] = nir_const_value_for_uint(run_y, 32);
    out[2] = nir_const_value_for_uint(0, 32);
    break;
  case nir_intrinsic_load_preamble: {
    const unsigned char *p = run_args + 2 * nir_intrinsic_base(in);
    assert(nir_intrinsic_base(in) + in->def.bit_size / 16 <= ARG_HALFS);
    out[0] = nir_const_value_for_uint(in->def.bit_size == 64 ?
        get32(p) | ((U64)get32(p + 4) << 32) : get32(p), in->def.bit_size);
    break;
  }
  case nir_intrinsic_load_global:
    out[0] = nir_const_value_for_uint(
        load(scalar(&in->src[0], 0), in->def.bit_size / 8), in->def.bit_size);
    break;
  case nir_intrinsic_store_global:
    store(scalar(&in->src[1], 0), in->src[0].ssa->bit_size / 8,
          (U32)scalar(&in->src[0], 0));
    break;
  default:
    fprintf(stderr, "intrinsic %s\n", nir_intrinsic_infos[in->intrinsic].name);
    exit(1);
  }
}
static nir_block *came_from;
static int run_list(struct exec_list *list); /* 1: break */
static int run_block(nir_block *block) {
  nir_const_value next[16][4];
  nir_def *targets[16];
  unsigned n = 0;
  nir_foreach_phi(phi, block) {
    assert(n < 16);
    targets[n] = &phi->def;
    nir_foreach_phi_src(src, phi)
      if (src->pred == came_from)
        memcpy(next[n], ssa[src->src.ssa->index], sizeof(next[n]));
    ++n;
  }
  for (unsigned i = 0; i < n; ++i)
    memcpy(ssa[targets[i]->index], next[i], sizeof(next[i]));
  came_from = block;
  nir_foreach_instr(instr, block) {
    ++steps;
    switch (instr->type) {
    case nir_instr_type_alu: run_alu(nir_instr_as_alu(instr)); break;
    case nir_instr_type_intrinsic:
      run_intrinsic(nir_instr_as_intrinsic(instr)); break;
    case nir_instr_type_load_const: {
      nir_load_const_instr *c = nir_instr_as_load_const(instr);
      memcpy(ssa[c->def.index], c->value,
             c->def.num_components * sizeof(c->value[0]));
      break;
    }
    case nir_instr_type_phi:
    case nir_instr_type_undef: break;
    case nir_instr_type_jump:
      assert(nir_instr_as_jump(instr)->type == nir_jump_break);
      return 1;
    default:
      fprintf(stderr, "instruction type %d\n", (int)instr->type);
      exit(1);
    }
  }
  return 0;
}
static int run_list(struct exec_list *list) {
  foreach_list_typed(nir_cf_node, node, node, list) {
    if (node->type == nir_cf_node_block) {
      if (run_block(nir_cf_node_as_block(node))) return 1;
    } else if (node->type == nir_cf_node_if) {
      nir_if *branch = nir_cf_node_as_if(node);
      if (run_list(scalar(&branch->condition, 0) ? &branch->then_list
                                                 : &branch->else_list))
        return 1;
    } else {
      assert(node->type == nir_cf_node_loop);
      while (!run_list(&nir_cf_node_as_loop(node)->body)) {}
    }
  }
  return 0;
}
static void run_kernel(U32 id, const unsigned char *a, U32 gx, U32 gy) {
  nir_function_impl *impl;
  if (!shaders[id]) {
    shaders[id] = build_nir((enum kernel)id);
    nir_opt_dce(shaders[id]); /* dereferences of lowered variables */
    nir_validate_shader(shaders[id], "generated");
    nir_metadata_require(nir_shader_get_entrypoint(shaders[id]),
                         nir_metadata_block_index);
    nir_index_ssa_defs(nir_shader_get_entrypoint(shaders[id]));
  }
  impl = nir_shader_get_entrypoint(shaders[id]);
  if (impl->ssa_alloc > ssa_capacity) {
    ssa_capacity = impl->ssa_alloc;
    ssa = realloc(ssa, ssa_capacity * sizeof(*ssa));
  }
  run_args = a;
  for (run_y = 0; run_y < gy; ++run_y)
    for (run_x = 0; run_x < gx; ++run_x) {
      came_from = NULL;
      run_list(&impl->body);
    }
}
#else
static U32 word(const unsigned char *a, U32 half) { return get32(a + 2u * half); }
static U64 address64(const unsigned char *a, U32 half) {
  return word(a, half) | ((U64)word(a, half + 2u) << 32);
}
static U32 index_of(const unsigned char *a, U32 axis, U32 n) {
  return n * word(a, axis + 2u) +
         (word(a, axis + 4u) + n * word(a, axis + 6u)) / word(a, axis + 8u);
}
static U32 at_index(const unsigned char *a, U32 axis, U32 i) {
  return word(a, axis) + word(a, axis + 10u) * i;
}
static U32 near255(U32 n) { return (2u * n + 255u) / 510u; }
static U32 byte_of(U32 v, U32 i) { return (v >> (8u * i)) & 255u; }
static void run_kernel(U32 id, const unsigned char *a, U32 gx, U32 gy) {
  const U32 C = APPLE_AGX_GDI_ARG_COLUMN, R = APPLE_AGX_GDI_ARG_ROW;
  const U32 p[4] = {word(a, APPLE_AGX_GDI_ARG_P0), word(a, APPLE_AGX_GDI_ARG_P1),
                    word(a, APPLE_AGX_GDI_ARG_P2), word(a, APPLE_AGX_GDI_ARG_P3)};
  const U32 bytes = id == AppleAgxGdiKernelIdCopy8 ? 1u : 4u;
  U32 x, y, i;
  for (y = 0; y < gy && y < word(a, APPLE_AGX_GDI_ARG_HEIGHT); ++y)
    for (x = 0; x < gx && x < word(a, APPLE_AGX_GDI_ARG_WIDTH); ++x) {
      const U64 d = address64(a, APPLE_AGX_GDI_ARG_DST) +
          (word(a, APPLE_AGX_GDI_ARG_TOP) + y) * word(a, APPLE_AGX_GDI_ARG_DST_PITCH) +
          (word(a, APPLE_AGX_GDI_ARG_LEFT) + x) * bytes;
      const U64 sbase = address64(a, APPLE_AGX_GDI_ARG_SRC);
      const U32 sp = word(a, APPLE_AGX_GDI_ARG_SRC_PITCH);
#define SRC(cx, cy) load(sbase + (cy) * sp + (cx) * bytes, bytes)
#define NEAR SRC(at_index(a, C, index_of(a, C, x)), at_index(a, R, index_of(a, R, y)))
#define SAME SRC(word(a, C) + x, word(a, R) + y)
      U32 v = 0u, s = 0u, o;
      switch (id) {
      case AppleAgxGdiKernelIdCopy: case AppleAgxGdiKernelIdCopy8:
        v = SAME; break;
      case AppleAgxGdiKernelIdRop: s = SAME; /* fall through */
      case AppleAgxGdiKernelIdFillRop:
        o = load(d, 4u);
        for (i = 0; i < 32u; ++i)
          v |= ((p[0] >> (((p[1] >> i & 1u) << 2) | ((s >> i & 1u) << 1) |
                          (o >> i & 1u))) & 1u) << i;
        break;
      case AppleAgxGdiKernelIdFill: v = p[1]; break;
      case AppleAgxGdiKernelIdStretch: v = NEAR; break;
      case AppleAgxGdiKernelIdCombine: {
        const U32 c0 = index_of(a, C, x), r0 = index_of(a, R, y) + p[2];
        const U32 c1 = p[1] & 1u ? index_of(a, C, x + 1u) : c0 + 1u;
        U32 r1 = p[1] & 2u ? index_of(a, R, y + 1u) : r0 - p[2] + 1u, c, r;
        if (r1 > r0 + p[3]) r1 = r0 + p[3];
        if (r0 >= r1) continue;
        v = p[2] ? load(d, 4u) : p[0] ? 0u : 0xffffffffu;
        for (r = r0; r < r1; ++r)
          for (c = c0; c < c1; ++c) {
            s = SRC(at_index(a, C, c), at_index(a, R, r));
            v = p[0] ? v | s : v & s;
          }
        break;
      }
      case AppleAgxGdiKernelIdAlpha:
        s = NEAR; o = load(d, 4u);
        for (i = 0; i < 4u; ++i) {
          U32 q = byte_of(s, i) * p[0], e;
          e = p[1] ? near255(q) +
                  near255((255u - near255(byte_of(s, 3u) * p[0])) * byte_of(o, i))
                   : near255(q + (255u - p[0]) * byte_of(o, i));
          v |= (e > 255u ? 255u : e) << (8u * i);
        }
        break;
      case AppleAgxGdiKernelIdTransparent:
        v = NEAR;
        if ((v & p[1]) == p[0]) continue;
        break;
      case AppleAgxGdiKernelIdClearType: case AppleAgxGdiKernelIdClearTypeGamma:
        s = SAME; o = load(d, 4u);
        v = o & 0xff000000u;
        for (i = 0; i < 3u; ++i) {
          const int gamma = id == AppleAgxGdiKernelIdClearTypeGamma;
          const U64 table = p[0] | ((U64)p[1] << 32);
          const U32 e = byte_of(o, i), f = byte_of(p[2], i);
          const U32 k = gamma ? byte_of(s, i) : byte_of(s, f >= e ? 2u : 1u);
          const U32 from = gamma ? load(table + e, 1u) : e;
          U32 q = near255(from * (255u - k) + f * k);
          if (gamma) q = load(table + 256u + q, 1u);
          v |= (k == 0u ? e : k == 255u ? byte_of(p[3], i) : q) << (8u * i);
        }
        break;
      default: assert(!"kernel");
      }
      store(d, bytes, v);
    }
}
#endif

/* ---- The CDM and USC walk ------------------------------------------------ */
static unsigned char *cpu_of(U64 va) {
  assert(va >= ARENA_ADDRESS && va < ARENA_ADDRESS + sizeof(arena_bytes));
  return arena_bytes + (va - ARENA_ADDRESS);
}
static U32 execute(const APPLE_AGX_GDI_BUILT_JOB *job) {
  const unsigned char *w = cpu_of(job->CdmStreamBase);
  U32 launches = 0, barriers = 0;
  for (;;) {
    const U32 head = get32(w), type = head >> 29;
    if (type == 2u) { assert(w == cpu_of(job->CdmStreamEnd)); break; }
    if (type == 3u) { assert(head == 0x600fffffu); ++barriers; w += 4; continue; }
    assert(type == 0u && barriers == launches);
    assert(get32(w + 20) == APPLE_AGX_GDI_LOCAL_X &&
           get32(w + 24) == APPLE_AGX_GDI_LOCAL_Y && get32(w + 28) == 1u);
    assert(!(get32(w + 8) % APPLE_AGX_GDI_LOCAL_X) &&
           !(get32(w + 12) % APPLE_AGX_GDI_LOCAL_Y) && get32(w + 16) == 1u);
    {
      const unsigned char *u = cpu_of(USC + get32(w + 4)), *args = NULL;
      U64 q, rodata = 0;
      U32 rodata_base = 0, code = 0, pre = 0, id;
      int done = 0;
      const APPLE_AGX_GDI_KERNEL *k;
      while (!done) switch (u[0]) {
      case 0x1d:
        memcpy(&q, u, 8);
        if (((q >> 8) & 255u) == 0u) {
          assert(((q >> 20) & 63u) == APPLE_AGX_GDI_ARG_HALFS);
          args = cpu_of((q >> 26) << 2);
        } else {
          rodata_base = (U32)(q >> 8) & 255u;
          rodata = (q >> 26) << 2;
        }
        u += 8; break;
      case 0x4d: case 0x8d: u += 4; break;
      case 0x0d: code = get32(u + 2); u += 6; break;
      case 0x38: pre = get32(u + 4); u += 8; done = 1; break;
      case 0x88: u += 2; done = 1; break;
      default: assert(!"USC word");
      }
      id = (U32)((USC + code - ARENA_ADDRESS) / APPLE_AGX_GDI_KERNEL_SLOT_BYTES);
      assert(id < AppleAgxGdiKernelCount && args);
      k = AppleAgxGdiKernels[id];
      q = ARENA_ADDRESS + id * APPLE_AGX_GDI_KERNEL_SLOT_BYTES;
      assert(USC + code == q + k->MainOffset);
      assert(!memcmp(cpu_of(q), k->Binary, k->BinaryBytes));
      assert(pre == (k->PreambleGprs ? (U32)(q + k->PreambleOffset - USC) : 0u));
      assert(!k->RodataHalfs || (rodata == q + k->RodataOffset &&
                                 rodata_base == k->RodataBaseUniform));
      run_kernel(id, args, get32(w + 8), get32(w + 12));
    }
    ++launches; w += 32;
  }
  assert(barriers == launches);
  return launches;
}

/* ---- The reference: the WDK text on whole surfaces ----------------------- */
static U32 wget(int i, int x, int y) {
  const SURF *s = &surf[i];
  assert(x >= 0 && y >= 0 && (U32)y < s->v.Height);
  if (s->v.BytesPerPixel == 1u) return s->want[(U32)y * s->pitch + (U32)x];
  assert((U32)x < s->v.Width);
  return get32(s->want + (U32)y * s->pitch + 4u * (U32)x);
}
static void wset(int i, int x, int y, U32 v) {
  SURF *s = &surf[i];
  U32 b;
  assert(x >= 0 && y >= 0 && (U32)x < s->v.Width && (U32)y < s->v.Height);
  for (b = 0; b < s->v.BytesPerPixel; ++b)
    s->want[(U32)y * s->pitch + (U32)x * s->v.BytesPerPixel + b] =
        (unsigned char)(v >> (8u * b));
}
static U32 rop_bits(U32 code, U32 P, U32 S, U32 D) {
  U32 v = 0;
  if (code & 0x01u) v |= ~P & ~S & ~D;
  if (code & 0x02u) v |= ~P & ~S & D;
  if (code & 0x04u) v |= ~P & S & ~D;
  if (code & 0x08u) v |= ~P & S & D;
  if (code & 0x10u) v |= P & ~S & ~D;
  if (code & 0x20u) v |= P & ~S & D;
  if (code & 0x40u) v |= P & S & ~D;
  if (code & 0x80u) v |= P & S & D;
  return v;
}
/* truncate((Xd - Dst.left + 0.5) * Ws / Wd + Src.left), exactly. */
static int stretched(int d, int d0, int d1, int s0, int s1, int mirror) {
  const long long i = (2LL * (d - d0) + 1) * (s1 - s0) / (2LL * (d1 - d0));
  return mirror ? s1 - 1 - (int)i : s0 + (int)i;
}
static U32 byte_at(U32 v, U32 i) { return (v >> (8u * i)) & 255u; }
static double unit(double v) { return (double)(long long)(v + 0.5); }
static U32 reference_alpha(U32 s, U32 d, U32 constant, int per_pixel) {
  const double c = constant / 255.0;
  double a = 1.0;
  U32 i, out = 0;
  if (per_pixel) a = unit(byte_at(s, 3) * c) / 255.0;
  for (i = 0; i < 4u; ++i) {
    double v = per_pixel
        ? unit(byte_at(s, i) * c) + unit((1.0 - a) * byte_at(d, i))
        : unit(byte_at(s, i) * c + byte_at(d, i) * (1.0 - c));
    out |= (U32)(v > 255.0 ? 255.0 : v) << (8u * i);
  }
  return out;
}
static U32 reference_text(const APPLE_AGX_GDI_CMD_CLEARTYPE *c, U32 A, U32 D) {
  U32 i, out = D & 0xff000000u;
  for (i = 0; i < 3u; ++i) {
    const U32 d = byte_at(D, i), f = byte_at(c->Color, i);
    U32 k, v;
    if (c->Gamma == 0xffffffffu) {
      k = f >= d ? byte_at(A, 2) : byte_at(A, 1);
      v = (U32)unit(d + ((double)f - d) * k / 255.0);
    } else {
      const double t = wget((int)c->GammaIndex, (int)d, (int)c->Gamma);
      k = byte_at(A, i);
      v = wget((int)c->GammaIndex, 256 + (int)unit(t + (f - t) * k / 255.0),
               (int)c->Gamma);
    }
    if (k == 0u) v = d;
    if (k == 255u) v = byte_at(c->Color2, i);
    out |= v << (8u * i);
  }
  return out;
}
static void reference(const APPLE_AGX_GDI_CMD *cmd) {
  const BOX *rects;
  U32 n, i;
  int x, y;
  switch (cmd->OpCode) {
  case 1: n = cmd->u.BitBlt.NumSubRects; rects = cmd->u.BitBlt.SubRects; break;
  case 2: n = cmd->u.ColorFill.NumSubRects; rects = cmd->u.ColorFill.SubRects; break;
  case 3: n = cmd->u.AlphaBlend.NumSubRects; rects = cmd->u.AlphaBlend.SubRects; break;
  case 4: n = cmd->u.StretchBlt.NumSubRects; rects = cmd->u.StretchBlt.SubRects; break;
  case 6: n = cmd->u.TransparentBlt.NumSubRects; rects = cmd->u.TransparentBlt.SubRects; break;
  case 7: n = cmd->u.ClearType.NumSubRects; rects = cmd->u.ClearType.SubRects; break;
  default: return;
  }
  for (i = 0; i < n; ++i)
    for (y = rects[i].Top; y < rects[i].Bottom; ++y)
      for (x = rects[i].Left; x < rects[i].Right; ++x) switch (cmd->OpCode) {
      case 1: {
        const APPLE_AGX_GDI_CMD_BITBLT *c = &cmd->u.BitBlt;
        const int sx = x - c->Dst.Left + c->Src.Left;
        const int sy = y - c->Dst.Top + c->Src.Top;
        const SURF *from = &surf[c->SrcIndex];
        /* An A8 destination takes the source's bytes. */
        const U32 S = surf[c->DstIndex].v.BytesPerPixel == 1u
            ? from->want[(U32)sy * from->pitch + (U32)sx]
            : wget((int)c->SrcIndex, sx, sy);
        const U32 D = wget((int)c->DstIndex, x, y);
        wset((int)c->DstIndex, x, y,
             c->Rop == 1 ? S : c->Rop == 2 ? D ^ S : c->Rop == 3 ? D & S :
             c->Rop == 4 ? D | S : rop_bits(c->Rop3, 0, S, D));
        break;
      }
      case 2: {
        const APPLE_AGX_GDI_CMD_COLORFILL *c = &cmd->u.ColorFill;
        const U32 D = wget((int)c->DstIndex, x, y), P = c->Color;
        wset((int)c->DstIndex, x, y,
             c->Rop == 1 ? P : c->Rop == 2 ? D ^ P : c->Rop == 3 ? ~(P ^ D) :
             c->Rop == 4 ? ~D : c->Rop == 5 ? D & P : c->Rop == 6 ? D | P :
             rop_bits(c->Rop3, P, 0, D));
        break;
      }
      case 3: {
        const APPLE_AGX_GDI_CMD_ALPHABLEND *c = &cmd->u.AlphaBlend;
        const U32 S = wget((int)c->SrcIndex,
            stretched(x, c->Dst.Left, c->Dst.Right, c->Src.Left, c->Src.Right, 0),
            stretched(y, c->Dst.Top, c->Dst.Bottom, c->Src.Top, c->Src.Bottom, 0));
        wset((int)c->DstIndex, x, y,
             reference_alpha(S, wget((int)c->DstIndex, x, y),
                             c->SourceConstantAlpha, c->SourceHasAlpha));
        break;
      }
      case 4: {
        const APPLE_AGX_GDI_CMD_STRETCHBLT *c = &cmd->u.StretchBlt;
        const int mx = (c->Flags >> 16) & 1, my = (c->Flags >> 17) & 1;
        const U32 mode = c->Flags & 0xffffu;
        const long long sw = c->Src.Right - c->Src.Left, sh = c->Src.Bottom - c->Src.Top;
        const long long dw = c->Dst.Right - c->Dst.Left, dh = c->Dst.Bottom - c->Dst.Top;
        U32 v;
        if ((mode == 1u || mode == 2u) && (sw > dw || sh > dh)) {
          /* Every source pixel of a shrinking axis belongs to one pixel. */
          const long long dx = x - c->Dst.Left, dy = y - c->Dst.Top;
          long long i0 = (2 * dx + 1) * sw / (2 * dw), i1 = i0 + 1;
          long long j0 = (2 * dy + 1) * sh / (2 * dh), j1 = j0 + 1, a, b;
          if (sw > dw) { i0 = dx * sw / dw; i1 = (dx + 1) * sw / dw; }
          if (sh > dh) { j0 = dy * sh / dh; j1 = (dy + 1) * sh / dh; }
          v = mode == 1u ? 0xffffffffu : 0u;
          for (b = j0; b < j1; ++b)
            for (a = i0; a < i1; ++a) {
              const U32 S = wget((int)c->SrcIndex,
                  (int)(mx ? c->Src.Right - 1 - a : c->Src.Left + a),
                  (int)(my ? c->Src.Bottom - 1 - b : c->Src.Top + b));
              v = mode == 1u ? v & S : v | S;
            }
        } else {
          v = wget((int)c->SrcIndex,
              stretched(x, c->Dst.Left, c->Dst.Right, c->Src.Left, c->Src.Right, mx),
              stretched(y, c->Dst.Top, c->Dst.Bottom, c->Src.Top, c->Src.Bottom, my));
        }
        wset((int)c->DstIndex, x, y, v);
        break;
      }
      case 6: {
        const APPLE_AGX_GDI_CMD_TRANSPARENTBLT *c = &cmd->u.TransparentBlt;
        const U32 S = wget((int)c->SrcIndex,
            stretched(x, c->Dst.Left, c->Dst.Right, c->Src.Left, c->Src.Right, 0),
            stretched(y, c->Dst.Top, c->Dst.Bottom, c->Src.Top, c->Src.Bottom, 0));
        if (((c->Flags & 1u) ? S : (S & 0x00ffffffu)) != c->Color)
          wset((int)c->DstIndex, x, y, S);
        break;
      }
      default: {
        const APPLE_AGX_GDI_CMD_CLEARTYPE *c = &cmd->u.ClearType;
        wset((int)c->DstIndex, x, y, reference_text(c,
            wget((int)c->AlphaIndex, x + c->DstToAlphaOffsetX,
                 y + c->DstToAlphaOffsetY), wget((int)c->DstIndex, x, y)));
      }
      }
}

/* ---- Command buffers ----------------------------------------------------- */
static unsigned char stream[0x20000];
static U32 stream_bytes;
static BOX rect_store[4096];
static U32 rects_used, passes, total_launches;

static APPLE_AGX_GDI_CMD *add(U32 op) {
  /* Commands may be longer than the structure (CommandSize says so). */
  const U32 bytes = 80u + 8u * (rnd() % 3u);
  APPLE_AGX_GDI_CMD *c = (APPLE_AGX_GDI_CMD *)(stream + stream_bytes);
  assert(sizeof(APPLE_AGX_GDI_CMD) == 80 && stream_bytes + bytes <= sizeof(stream));
  memset(c, 0xa5, bytes);
  c->OpCode = op; c->CommandSize = bytes;
  stream_bytes += bytes;
  return c;
}
static void start(void) { stream_bytes = rects_used = 0; }

static void compare(const char *what) {
  int i;
  for (i = 0; i < SURFACES_MAX; ++i)
    if (surf[i].now && memcmp(surf[i].now, surf[i].want, surf[i].v.Bytes)) {
      U32 k = 0;
      while (surf[i].now[k] == surf[i].want[k]) ++k;
      fprintf(stderr, "%s: surface %d differs at x %u y %u byte %u: %02x, expected %02x\n",
              what, i, k % surf[i].pitch / surf[i].v.BytesPerPixel,
              k / surf[i].pitch, k % 4u, surf[i].now[k], surf[i].want[k]);
      exit(1);
    }
}

/* The CPU path draws the same job into copies of the surfaces. ASan sees any
 * byte beyond a surface; the page cache of the drawer sees one page at most. */
static unsigned char *drawn[SURFACES_MAX];
static U64 missing_page; /* out of reach of the CPU as well */
static unsigned char *cpu_map(void *o, U64 va, U32 role) {
  int i;
  assert(o == drawn && role < APPLE_AGX_GDI_CPU_ROLES);
  if (missing_page && (va & ~0xfffULL) == missing_page) return NULL;
  for (i = 0; i < SURFACES_MAX; ++i)
    if (surf[i].now && va >= surf[i].v.Va && va < surf[i].v.Va + surf[i].v.Bytes) {
      assert(role != APPLE_AGX_GDI_CPU_DESTINATION || !surf[i].read_only);
      return drawn[i] + (va - surf[i].v.Va);
    }
  assert(!"CPU access outside every surface");
  return NULL;
}
/* Stops the drawer at random, and always at the first question: the rest must
 * go on at the same pixel, with every page mapped again. */
static U32 stops;
static int cpu_stop_any(void *o) { (void)o; ++stops; return between(0, 2) != 0; }
static U64 draw_cpu(const APPLE_AGX_GDI_JOB *j) {
  APPLE_AGX_GDI_CPU_CURSOR at;
  U64 pixels = 0u;
  U32 i;
  memset(&at, 0, sizeof(at));
  while (!AppleAgxGdiJobDrawCpu(j, cpu_map, cpu_stop_any, drawn, &at))
    assert(AppleAgxGdiJobCpuRest(j, &at));
  for (i = 0; at.Lost != ~0ULL && i < j->RectCount; ++i)
    pixels += (U64)(j->Rects[i].Right - j->Rects[i].Left) *
              (U64)(j->Rects[i].Bottom - j->Rects[i].Top);
  assert(at.Done == pixels && !AppleAgxGdiJobCpuRest(j, &at));
  return at.Lost;
}

/* One page of memory behind every address; none while `flat_gone`. */
static U32 flat[1024];
static int flat_gone;
static U32 flat_maps, flat_low, flat_high;
static U64 flat_last, flat_gone_page;
static unsigned char *flat_map(void *o, U64 va, U32 role) {
  static U32 target[1024];
  U32 i;
  (void)o;
  ++flat_maps;
  if (flat_gone) return NULL;
  if (role == APPLE_AGX_GDI_CPU_DESTINATION && flat_gone_page &&
      va / 4096u == flat_gone_page) return NULL;
  if (role == APPLE_AGX_GDI_CPU_DESTINATION)
    return (unsigned char *)target + (va & 0xfffu);
  /* The first and the last row of the source differ from all the others. */
  for (i = 0; i < 1024u; ++i)
    flat[i] = va < 0x40000000ULL + 0x1000u ? flat_low
              : va >= flat_last ? flat_high : 0xffffffffu;
  return (unsigned char *)flat + (va & 0xfffu);
}
static int flat_stop(void *o) { ++stops; return *(int *)o; }

/* What one stretch of drawing costs before Stop is asked again. */
static void bounded(void) {
  static APPLE_AGX_GDI_JOB j;
  APPLE_AGX_GDI_CPU_CURSOR at;
  APPLE_AGX_GDI_JOB_OP *op = &j.Ops[0];
  U32 calls = 0u;
  int stop = 0;
  memset(&j, 0, sizeof(j));
  memset(&at, 0, sizeof(at));
  j.Magic = APPLE_AGX_GDI_JOB_MAGIC;
  j.OpCount = j.RectCount = j.LaunchCount = 1u;
  op->RectCount = 1u;
  op->Kernel = AppleAgxGdiKernelIdFill;
  op->Destination.Va = 0x80000000ULL;
  op->Destination.Width = op->Destination.Height = 16384u;
  op->Destination.Pitch = 65536u;
  op->Destination.Bytes = 65536ULL * 16384u;
  op->Destination.BytesPerPixel = 4u;
  op->DestinationRect.Right = op->DestinationRect.Bottom = 16384;
  j.Rects[0] = op->DestinationRect;
  /* A large surface out of reach: one question to Map a page, and not one
   * step for each of its pixels. */
  flat_gone = 1;
  stops = 0u;
  assert(AppleAgxGdiJobDrawCpu(&j, flat_map, flat_stop, &stop, &at));
  assert(at.Lost == 16384ULL * 16384u && at.Done == at.Lost);
  assert(flat_maps == 16384u * 16u && stops <= flat_maps / 8u);
  flat_gone = 0;
  /* One pixel combined from 1024 x 512: it stops inside the pixel, goes on
   * there, and forgets nothing of the part before. */
  op->Kernel = AppleAgxGdiKernelIdCombine;
  op->Mapping = APPLE_AGX_GDI_MAP_COMBINE;
  op->Parameters[1] = 3u;
  op->Source = op->Destination;
  op->Source.Va = 0x40000000ULL;
  op->Source.Width = 1024u;
  op->Source.Height = 512u;
  op->Source.Pitch = 4096u;
  op->Source.Bytes = 4096ULL * 512u;
  op->SourceRect.Right = 1024;
  op->SourceRect.Bottom = 512;
  op->DestinationRect.Right = op->DestinationRect.Bottom = 1;
  j.Rects[0] = op->DestinationRect;
  j.LaunchCount = 512u / (APPLE_AGX_GDI_COMBINE_PIXELS / 1024u);
  if (!j.LaunchCount) j.LaunchCount = 1u;
  flat_low = 0xfffffffeu;
  flat_high = 0xfffffffdu;
  flat_last = 0x40000000ULL + 4096u * 511u;
  memset(&at, 0, sizeof(at));
  stops = 0u;
  stop = 1;
  while (!AppleAgxGdiJobDrawCpu(&j, flat_map, flat_stop, &stop, &at)) {
    ++calls;
    assert(!at.Done && AppleAgxGdiJobCpuRest(&j, &at) == 1u);
    assert(calls < 3000u);
  }
  if (calls != stops || calls < 1024u * 512u / 4096u)
    fprintf(stderr, "combine: %u calls, %u stops, lost %llx\n", calls, stops, at.Lost);
  assert(calls == stops && calls >= 1024u * 512u / 4096u);
  assert(at.Done == 1u && !at.Lost);
  assert(get32(flat_map(NULL, 0x80000000ULL, APPLE_AGX_GDI_CPU_DESTINATION)) ==
         0xfffffffcu);
  /* The page of a pixel goes out of reach while it is half combined: the
   * next pixel, in the next page, takes nothing over from it. Then the same
   * with source and destination in one surface. */
  op->SourceRect.Right = 2048;
  op->Source.Width = 2048u;
  op->Source.Pitch = 8192u;
  op->Source.Bytes = 8192ULL * 512u;
  op->DestinationRect.Right = 2;
  j.Rects[0] = op->DestinationRect;
  flat_high = 0xffffffffu; /* only the first source pixels are not all ones */
  for (calls = 0u; calls < 2u; ++calls) {
    op->Source.Va = 0x40000ffcULL;
    op->Destination.Va = calls ? op->Source.Va : 0x80000ffcULL;
    assert(AppleAgxGdiJobOverlaps(&j) == (int)calls);
    memset(&at, 0, sizeof(at));
    stop = 1;
    do assert(!AppleAgxGdiJobDrawCpu(&j, flat_map, flat_stop, &stop, &at));
    while (!at.Combining);
    assert(at.X == 0u && at.Value == 0xfffffffeu);
    stop = 0;
    flat_gone_page = op->Destination.Va / 4096u;
    assert(AppleAgxGdiJobDrawCpu(&j, flat_map, flat_stop, &stop, &at));
    flat_gone_page = 0u;
    assert(at.Lost == 1u && at.Done == 2u);
    assert(get32(flat_map(NULL, op->Destination.Va + 4u,
                          APPLE_AGX_GDI_CPU_DESTINATION)) == 0xffffffffu);
  }
}
static void drawn_begin(void) {
  int i;
  for (i = 0; i < SURFACES_MAX; ++i) {
    free(drawn[i]);
    drawn[i] = NULL;
    if (!surf[i].now) continue;
    drawn[i] = malloc(surf[i].v.Bytes);
    memcpy(drawn[i], surf[i].now, surf[i].v.Bytes);
  }
}
static void drawn_compare(const char *what) {
  int i;
  for (i = 0; i < SURFACES_MAX; ++i)
    if (surf[i].now && memcmp(drawn[i], surf[i].want, surf[i].v.Bytes)) {
      U32 k = 0;
      while (drawn[i][k] == surf[i].want[k]) ++k;
      fprintf(stderr, "%s on the CPU: surface %d differs at x %u y %u: %02x, expected %02x\n",
              what, i, k % surf[i].pitch / surf[i].v.BytesPerPixel,
              k / surf[i].pitch, drawn[i][k], surf[i].want[k]);
      exit(1);
    }
}

/* Translate and run the buffer as DxgkDdiRenderGdi and the worker would. */
static APPLE_AGX_GDI_TRANSLATION run(const char *what) {
  static APPLE_AGX_GDI_JOB job;
  APPLE_AGX_GDI_TRANSLATION t, sum;
  APPLE_AGX_GDI_BUILT_JOB built;
  U32 cursor = 0, before, at;
  int done;
  for (at = 0; at < stream_bytes;) {
    const APPLE_AGX_GDI_CMD *c = (const APPLE_AGX_GDI_CMD *)(stream + at);
    reference(c);
    at += c->CommandSize;
  }
  memset(&sum, 0, sizeof(sum));
  passes = total_launches = 0;
  drawn_begin();
  do {
    before = cursor;
    memset(&job, 0xcc, sizeof(job));
    done = AppleAgxGdiTranslate(stream, stream_bytes, lookup, NULL, &cursor,
                                &job, &t);
    ++passes;
    assert(done || cursor > before);
    if (job.OpCount) {
      assert(AppleAgxGdiJobValidate(&arena, &job));
      assert(AppleAgxGdiJobBuild(&arena, &job, &built));
      assert(execute(&built) == job.LaunchCount &&
             built.Launches == job.LaunchCount);
      total_launches += built.Launches;
      job.Ops[0].Skip = 1u; /* it is the GPU's word, the CPU draws anyway */
      assert(draw_cpu(&job) == 0u);
    }
    sum.Refused += t.Refused;
    if (t.Refused) sum.RefusedReason = t.RefusedReason;
    sum.Overlapped += t.Overlapped;
    sum.OpcodeMask |= t.OpcodeMask;
  } while (!done);
  compare(what);
  drawn_compare(what);
  return sum;
}

/* A destination rect around some sub-rects inside surface d; it may hang
 * over the surface when `over`. */
static U32 make_rects(int d, BOX *dst, const BOX **out, U32 want, int over) {
  const int w = (int)surf[d].v.Width, h = (int)surf[d].v.Height;
  BOX *r = rect_store + rects_used;
  U32 i;
  dst->Left = between(over ? -20 : 0, w - 2);
  dst->Top = between(over ? -20 : 0, h - 2);
  dst->Right = between(dst->Left + 1, over ? w + 20 : w);
  dst->Bottom = between(dst->Top + 1, over ? h + 20 : h);
  if (dst->Right <= 0) dst->Right = 1;
  if (dst->Bottom <= 0) dst->Bottom = 1;
  assert(rects_used + want <= 4096u);
  for (i = 0; i < want; ++i) {
    const int l = dst->Left < 0 ? 0 : dst->Left, t = dst->Top < 0 ? 0 : dst->Top;
    const int rr = dst->Right > w ? w : dst->Right, b = dst->Bottom > h ? h : dst->Bottom;
    r[i].Left = between(l, rr - 1); r[i].Right = between(r[i].Left + 1, rr);
    r[i].Top = between(t, b - 1); r[i].Bottom = between(r[i].Top + 1, b);
  }
  *out = r;
  rects_used += want;
  return want;
}
static void source_box(int s, BOX *r) {
  r->Left = between(0, (int)surf[s].v.Width - 1);
  r->Right = between(r->Left + 1, (int)surf[s].v.Width);
  r->Top = between(0, (int)surf[s].v.Height - 1);
  r->Bottom = between(r->Top + 1, (int)surf[s].v.Height);
}
static U32 colour(int s) { /* often a colour that occurs */
  return rnd() % 2u ? rnd() * 3u
                    : wget(s, between(0, (int)surf[s].v.Width - 1),
                           between(0, (int)surf[s].v.Height - 1));
}

static void add_bitblt(int s, int d, U32 rop, U32 rop3, U32 rects) {
  APPLE_AGX_GDI_CMD_BITBLT *c = &add(1)->u.BitBlt;
  c->NumSubRects = make_rects(d, &c->Dst, &c->SubRects, rects, 0);
  c->Src.Left = between(0, (int)surf[s].v.Width - (c->Dst.Right - c->Dst.Left));
  c->Src.Top = between(0, (int)surf[s].v.Height - (c->Dst.Bottom - c->Dst.Top));
  c->Src.Right = c->Src.Left + c->Dst.Right - c->Dst.Left;
  c->Src.Bottom = c->Src.Top + c->Dst.Bottom - c->Dst.Top;
  c->SrcIndex = (U32)s; c->DstIndex = (U32)d;
  c->Rop = (unsigned short)rop; c->Rop3 = (unsigned short)rop3;
  c->SrcPitch = surf[s].pitch; c->DstPitch = surf[d].pitch;
}
static void add_fill(int d, U32 rop, U32 rop3, U32 rects) {
  APPLE_AGX_GDI_CMD_COLORFILL *c = &add(2)->u.ColorFill;
  c->NumSubRects = make_rects(d, &c->Dst, &c->SubRects, rects, 1);
  c->DstIndex = (U32)d; c->Color = rnd() * 7u;
  c->Rop = (unsigned short)rop; c->Rop3 = (unsigned short)rop3;
}
static void add_stretch(int s, int d, U32 flags, U32 rects) {
  APPLE_AGX_GDI_CMD_STRETCHBLT *c = &add(4)->u.StretchBlt;
  c->NumSubRects = make_rects(d, &c->Dst, &c->SubRects, rects, 1);
  source_box(s, &c->Src);
  c->SrcIndex = (U32)s; c->DstIndex = (U32)d;
  c->Flags = flags; c->SrcPitch = surf[s].pitch;
}
static void add_alpha(int s, int d, U32 constant, int has, U32 rects) {
  APPLE_AGX_GDI_CMD_ALPHABLEND *c = &add(3)->u.AlphaBlend;
  c->NumSubRects = make_rects(d, &c->Dst, &c->SubRects, rects, 1);
  source_box(s, &c->Src);
  c->SrcIndex = (U32)s; c->DstIndex = (U32)d; c->SrcPitch = surf[s].pitch;
  c->SourceConstantAlpha = (unsigned char)constant;
  c->SourceHasAlpha = (unsigned char)has;
}
static void add_transparent(int s, int d, U32 honor, U32 rects) {
  APPLE_AGX_GDI_CMD_TRANSPARENTBLT *c = &add(6)->u.TransparentBlt;
  c->NumSubRects = make_rects(d, &c->Dst, &c->SubRects, rects, 1);
  source_box(s, &c->Src);
  c->SrcIndex = (U32)s; c->DstIndex = (U32)d; c->SrcPitch = surf[s].pitch;
  /* Half the time the colour of the first pixel drawn: it must stay out,
   * without HonorAlpha whatever its alpha is. */
  c->Color = rnd() % 2u ? colour(s) : wget(s,
      stretched(c->SubRects[0].Left, c->Dst.Left, c->Dst.Right, c->Src.Left, c->Src.Right, 0),
      stretched(c->SubRects[0].Top, c->Dst.Top, c->Dst.Bottom, c->Src.Top, c->Src.Bottom, 0));
  if (!honor) c->Color &= 0x00ffffffu;
  c->Flags = honor;
}
static void add_text(int a, int g, int d, U32 gamma, U32 rects) {
  APPLE_AGX_GDI_CMD_CLEARTYPE *c = &add(7)->u.ClearType;
  int w, h;
  c->NumSubRects = make_rects(d, &c->Dst, &c->SubRects, rects, 0);
  w = c->Dst.Right - c->Dst.Left; h = c->Dst.Bottom - c->Dst.Top;
  c->DstToAlphaOffsetX = between(0, (int)surf[a].v.Width - w) - c->Dst.Left;
  c->DstToAlphaOffsetY = between(0, (int)surf[a].v.Height - h) - c->Dst.Top;
  c->TmpIndex = 99u; c->GammaIndex = (U32)g; c->AlphaIndex = (U32)a;
  c->DstIndex = (U32)d; c->Gamma = gamma; c->AlphaPitch = surf[a].pitch;
  c->Color = rnd() * 5u; c->Color2 = rnd() * 5u;
}

/* Source and destination in one surface, in every direction and size, the
 * destination cut into pieces in any order: the result is that of a source
 * copied first (surface 1 is that copy, for the reference only). */
static void overlapping(void) {
  static APPLE_AGX_GDI_JOB job;
  APPLE_AGX_GDI_TRANSLATION t;
  U32 k, i, n, cursor, over = 0u, plain = 0u;
  for (k = 0; k < 2400u; ++k) {
    const U32 w = 1u + rnd() % 90u, h = 2u + rnd() % 60u;
    APPLE_AGX_GDI_CMD *c = (APPLE_AGX_GDI_CMD *)stream;
    BOX *r, dst;
    int x[5], y[5], a, b;
    surface(0, w + 2u, h, 4, 0);
    surface(1, w + 2u, h, 4, 0);
    for (i = 0; i < h; ++i)
      memcpy(surf[1].want + i * surf[1].pitch, surf[0].want + i * surf[0].pitch,
             4u * (w + 2u));
    start();
    switch (k % 4u) {
    case 0: add_bitblt(1, 0, 5u, rnd() & 255u, 1u); dst = c->u.BitBlt.Dst; break;
    case 1: add_stretch(1, 0, rnd() & 3u, 1u); dst = c->u.StretchBlt.Dst; break;
    case 2: add_alpha(1, 0, rnd() & 255u, (int)(rnd() & 1u), 1u);
      dst = c->u.AlphaBlend.Dst; break;
    default: add_transparent(1, 0, rnd() & 1u, 1u); dst = c->u.TransparentBlt.Dst;
    }
    if (dst.Left < 0) dst.Left = 0;
    if (dst.Top < 0) dst.Top = 0;
    if (dst.Right > (int)w + 2) dst.Right = (int)w + 2;
    if (dst.Bottom > (int)h) dst.Bottom = (int)h;
    x[0] = dst.Left; x[4] = dst.Right; y[0] = dst.Top; y[4] = dst.Bottom;
    for (a = 1; a < 4; ++a) {
      x[a] = between(x[a - 1], dst.Right);
      y[a] = between(y[a - 1], dst.Bottom);
    }
    r = rect_store + 16;
    for (n = 0, a = 0; a < 4; ++a)
      for (b = 0; b < 4; ++b)
        if (x[a] < x[a + 1] && y[b] < y[b + 1] && rnd() % 6u) {
          const U32 to = rnd() % (n + 1u);
          r[n] = r[to];
          r[to].Left = x[a]; r[to].Right = x[a + 1];
          r[to].Top = y[b]; r[to].Bottom = y[b + 1];
          ++n;
        }
    if (!n) continue;
#define OVER(member) do { \
    c->u.member.SubRects = r; c->u.member.NumSubRects = n; \
    reference(c); \
    c->u.member.SrcIndex = 0u; c->u.member.SrcPitch = surf[0].pitch; } while (0)
    switch (k % 4u) {
    case 0: OVER(BitBlt); break;
    case 1: OVER(StretchBlt); break;
    case 2: OVER(AlphaBlend); break;
    default: OVER(TransparentBlt);
    }
    memcpy(surf[1].now, surf[1].want, surf[1].v.Bytes);
    cursor = 0u;
    assert(AppleAgxGdiTranslate(stream, stream_bytes, lookup, NULL, &cursor, &job, &t));
    assert(!t.Refused && job.OpCount == 1u);
    if (AppleAgxGdiJobOverlaps(&job)) { ++over; assert(t.Overlapped); }
    else ++plain;
    drawn_begin();
    assert(!draw_cpu(&job));
    drawn_compare("overlapping");
  }
  assert(over > 500u && plain > 50u);
}

int main(void) {
  APPLE_AGX_GDI_TRANSLATION t;
  U32 i, k;
#ifdef APPLE_AGX_GDI_NIR
  glsl_type_singleton_init_or_ref();
  assert((int)KERNEL_COUNT == (int)AppleAgxGdiKernelCount);
#endif
  assert(AppleAgxGdiArenaInstall(&arena));
  surface(0, 97, 61, 4, 0);
  surface(1, 120, 70, 4, 0);
  surface(2, 120, 70, 4, 1);  /* CPU-visible: the command names the pitch */
  surface(3, 512, 16, 1, 0);  /* gamma table */
  surface(4, 512, 16, 1, 1);
  surface(5, 128, 16, 4, 1);

  /* BitBlt: the four named operations, then all 256 codes (BitBlt carries no
   * pattern colour, so a pattern reads as 0). */
  start();
  for (i = 0; i < 24u; ++i) add_bitblt(1 + (int)(i & 1u), 0, 1u + i % 4u, 0xffffu, 1u + i % 3u);
  t = run("BitBlt"); assert(!t.Refused && !t.Overlapped);
  start();
  for (i = 0; i < 256u; ++i) add_bitblt(1, 0, 5u, i, 1u);
  t = run("BitBlt Rop3"); assert(!t.Refused && passes == 8u);
  start(); /* into a CPU-visible surface, copies only by the WDK text */
  for (i = 0; i < 8u; ++i) add_bitblt(1, 2, 1u, 0u, 2u);
  /* the gamma table: from an A8 staging surface, and from a 32-bit one */
  { APPLE_AGX_GDI_CMD_BITBLT *c; static const BOX whole = {0, 0, 512, 16};
    for (i = 0; i < 2u; ++i) {
      c = &add(1)->u.BitBlt;
      c->Src = c->Dst = whole; c->SubRects = &whole; c->NumSubRects = 1u;
      c->SrcIndex = 4u + i; c->DstIndex = 3u; c->Rop = 1u;
      c->SrcPitch = surf[4 + i].pitch; c->DstPitch = 0u;
      if (i) { t = run("BitBlt A8 from 32 bit"); start(); }
      else { t = run("BitBlt A8"); start(); }
      assert(!t.Refused);
    } }
  /* The same surface, apart. */
  { APPLE_AGX_GDI_CMD_BITBLT *c = &add(1)->u.BitBlt;
    static const BOX from = {0, 0, 40, 30}, to = {50, 31, 90, 61};
    c->Src = from; c->Dst = to; c->SubRects = &to; c->NumSubRects = 1u;
    c->SrcIndex = c->DstIndex = 0u; c->Rop = 1u; c->SrcPitch = c->DstPitch = 0u;
    t = run("BitBlt same surface"); assert(!t.Refused && !t.Overlapped); }

  /* ColorFill */
  start();
  for (i = 0; i < 24u; ++i) add_fill(0, 1u + i % 6u, 0xffffu, 1u + i % 3u);
  t = run("ColorFill"); assert(!t.Refused);
  start();
  for (i = 0; i < 256u; ++i) add_fill(0, 7u, i, 1u);
  t = run("ColorFill Rop3"); assert(!t.Refused);

  /* StretchBlt: modes 0, COLORONCOLOR, both monochrome ones, mirrored. */
  for (k = 0; k < 6u; ++k) {
    start();
    for (i = 0; i < 16u; ++i)
      add_stretch(1 + (int)(k & 1u), 0, (i & 3u) | ((i >> 2) << 16), 2u);
    t = run("StretchBlt"); assert(!t.Refused);
  }
  { /* far larger than any surface: the mapping must stay exact */
    APPLE_AGX_GDI_CMD_STRETCHBLT *c;
    static const BOX huge = {-200000000, -70001, 200000000, 90001};
    static const BOX part = {3, 5, 90, 50}, source = {1, 2, 118, 69};
    static const BOX tiny = {10, 10, 11, 11}, all = {0, 0, 120, 70};
    start();
    c = &add(4)->u.StretchBlt; c->Src = source; c->Dst = huge; c->Flags = 3u;
    c->SubRects = &part; c->NumSubRects = 1u; c->SrcIndex = 1u; c->DstIndex = 0u;
    c = &add(4)->u.StretchBlt; c->Src = all; c->Dst = tiny; c->Flags = 1u;
    c->SubRects = &tiny; c->NumSubRects = 1u; c->SrcIndex = 1u; c->DstIndex = 0u;
    c = &add(4)->u.StretchBlt; c->Src = all; c->Dst = tiny; c->Flags = 0x30002u;
    c->SubRects = &tiny; c->NumSubRects = 1u; c->SrcIndex = 1u; c->DstIndex = 0u;
    t = run("StretchBlt extremes"); assert(!t.Refused);
    /* 120 x 70 pixels into one, split so that no launch runs long */
    assert(total_launches == (APPLE_AGX_GDI_COMBINE_PIXELS == 1024u ? 19u : 3u));
  }

  /* AlphaBlend */
  for (k = 0; k < 4u; ++k) {
    static const U32 constants[] = {255u, 0u, 128u, 1u, 254u, 77u};
    start();
    for (i = 0; i < 12u; ++i) add_alpha(1 + (int)(k & 1u), 0, constants[i % 6u], i / 6u, 2u);
    t = run("AlphaBlend"); assert(!t.Refused);
  }
  /* Every source byte over every destination byte (surface 6 holds x in all
   * channels but one, surface 7 holds y): the rounding is exact. */
  surface(6, 256, 256, 4, 0);
  for (k = 0; k < 12u; ++k) {
    static const U32 constants[] = {255u, 254u, 200u, 128u, 3u, 1u};
    static const BOX square = {0, 0, 256, 256};
    APPLE_AGX_GDI_CMD_ALPHABLEND *c;
    surface(7, 256, 256, 4, 0);
    for (i = 0; i < 65536u; ++i) {
      const U32 x = i % 256u, y = i / 256u;
      U32 n;
      for (n = 0; n < 4u; ++n) {
        surf[6].want[y * surf[6].pitch + 4u * x + n] =
            surf[6].now[y * surf[6].pitch + 4u * x + n] =
            (unsigned char)(n == 1u ? 0u : x);
        surf[7].want[y * surf[7].pitch + 4u * x + n] =
            surf[7].now[y * surf[7].pitch + 4u * x + n] = (unsigned char)y;
      }
    }
    start();
    c = &add(3)->u.AlphaBlend;
    c->Src = c->Dst = square; c->SubRects = &square; c->NumSubRects = 1u;
    c->SrcIndex = 6u; c->DstIndex = 7u; c->SrcPitch = 0u;
    c->SourceConstantAlpha = (unsigned char)constants[k % 6u];
    c->SourceHasAlpha = (unsigned char)(k / 6u);
    t = run("AlphaBlend, all bytes"); assert(!t.Refused);
  }

  /* TransparentBlt */
  for (k = 0; k < 4u; ++k) {
    start();
    for (i = 0; i < 12u; ++i) add_transparent(1 + (int)(k & 1u), 0, i & 1u, 2u);
    t = run("TransparentBlt"); assert(!t.Refused);
  }
  /* ClearTypeBlend, every gamma row and none */
  for (k = 0; k < 2u; ++k) {
    start();
    for (i = 0; i < 17u; ++i) add_text(1 + (int)k, 3, 0, i == 16u ? 0xffffffffu : i, 1u);
    for (i = 0; i < 8u; ++i) add_text(1 + (int)k, 3, 0, i & 1u ? 0xffffffffu : i, 1u);
    t = run("ClearTypeBlend"); assert(!t.Refused);
  }

  /* All together, in order: a later command sees what an earlier one wrote. */
  for (k = 0; k < 6u; ++k) {
    start();
    for (i = 0; i < 40u; ++i) switch (rnd() % 7u) {
      case 0: add_bitblt(1, 0, 5u, rnd() & 255u, 1u + rnd() % 4u); break;
      case 1: add_fill(0, 7u, rnd() & 255u, 1u); break;
      case 2: add_stretch(1, 0, rnd() & 0x30003u, 1u); break;
      case 3: add_alpha(1, 0, rnd() & 255u, (int)(rnd() & 1u), 1u); break;
      case 4: add_transparent(1, 0, rnd() & 1u, 1u); break;
      case 5: add_text(1, 3, 0, rnd() % 16u, 1u); break;
      default: add(5); /* DXGK_GDIOP_ESCAPE: the driver ignores it */
    }
    t = run("mixed"); assert(!t.Refused);
  }

  /* One long sub-rect list goes over several DMA buffers. */
  start();
  add_fill(0, 2u, 0u, 1000u);
  add_fill(0, 1u, 0u, 1u);
  t = run("long list"); assert(!t.Refused && passes == 8u);

  /* What contradicts the WDK is skipped, counted, and never fails. */
  start();
  add_fill(0, 1u, 0u, 1u);
  { APPLE_AGX_GDI_CMD *c = (APPLE_AGX_GDI_CMD *)stream;
    static BOX outside = {-5, -5, 5000, 5000}, away = {500, 0, 600, 5};
    static const U32 want[] = {APPLE_AGX_GDI_REFUSED_ROP, APPLE_AGX_GDI_REFUSED_ROP,
        APPLE_AGX_GDI_REFUSED_SURFACE, APPLE_AGX_GDI_REFUSED_FORMAT,
        APPLE_AGX_GDI_REFUSED_OPCODE, APPLE_AGX_GDI_REFUSED_STREAM,
        APPLE_AGX_GDI_REFUSED_STREAM, APPLE_AGX_GDI_REFUSED_RECT};
    static APPLE_AGX_GDI_JOB job;
    for (i = 0; i < 8u; ++i) {
      APPLE_AGX_GDI_CMD saved = *c;
      U32 cursor = 0;
      if (i == 0u) c->u.ColorFill.Rop = 0u;
      if (i == 1u) c->u.ColorFill.Rop = 8u;
      if (i == 2u) c->u.ColorFill.DstIndex = 77u;
      if (i == 3u) c->u.ColorFill.DstIndex = 3u;
      if (i == 4u) c->OpCode = 9u;
      if (i == 5u) c->CommandSize = 0u;
      if (i == 6u) c->CommandSize = 4096u;
      if (i == 7u) c->u.ColorFill.SubRects = NULL;
      assert(AppleAgxGdiTranslate(stream, stream_bytes, lookup, NULL, &cursor, &job, &t));
      assert(!job.OpCount && t.Refused == 1u && t.RefusedReason == want[i]);
      *c = saved;
    }
    /* A gamma row the table does not have: the kernel would read past it. */
    { const U32 rows = surf[3].v.Height;
      start(); add_text(1, 3, 0, 4u, 1u);
      surf[3].v.Height = 5u; k = 0;
      assert(AppleAgxGdiTranslate(stream, stream_bytes, lookup, NULL, &k, &job, &t));
      assert(job.OpCount == 1u && !t.Refused);
      surf[3].v.Height = 4u; k = 0;
      assert(AppleAgxGdiTranslate(stream, stream_bytes, lookup, NULL, &k, &job, &t));
      assert(!job.OpCount && t.Refused == 1u &&
             t.RefusedReason == APPLE_AGX_GDI_REFUSED_FORMAT);
      surf[3].v.Height = rows;
      start(); add_fill(0, 1u, 0u, 1u); }
    /* A rect beyond the surface is cut, one outside it draws nothing. */
    c->u.ColorFill.SubRects = &outside;
    k = 0;
    assert(AppleAgxGdiTranslate(stream, stream_bytes, lookup, NULL, &k, &job, &t));
    assert(job.RectCount == 1u && job.Rects[0].Left == 0 && job.Rects[0].Right == 97 &&
           job.Rects[0].Bottom == 61 && !t.Refused);
    /* The builder trusts nothing it is handed. */
    { APPLE_AGX_GDI_BUILT_JOB built;
      job.Rects[0].Right = 98; assert(!AppleAgxGdiJobBuild(&arena, &job, &built));
      job.Rects[0].Right = 97; job.LaunchCount = 2u;
      assert(!AppleAgxGdiJobBuild(&arena, &job, &built)); }
    /* A job whose surfaces went away still runs, and touches nothing. */
    k = 0;
    assert(AppleAgxGdiTranslate(stream, stream_bytes, lookup, NULL, &k, &job, &t));
    job.Ops[0].Skip = 1u;
    { APPLE_AGX_GDI_BUILT_JOB built; const U64 va = surf[0].v.Va;
      assert(AppleAgxGdiJobBuild(&arena, &job, &built));
      surf[0].v.Va = 0x7000000000ULL;
      assert(execute(&built) == 1u);
      surf[0].v.Va = va; }
    compare("skipped");
    /* The CPU leaves out exactly the pixels of a page it cannot reach. */
    { const SURF *s = &surf[0]; U64 lost = 0; U32 n, x, y, before;
      k = 0;
      assert(AppleAgxGdiTranslate(stream, stream_bytes, lookup, NULL, &k, &job, &t));
      drawn_begin();
      missing_page = (s->v.Va + 0x2000ULL) & ~0xfffULL;
      lost = draw_cpu(&job);
      for (n = y = 0; y < s->v.Height; ++y)
        for (x = 0; x < s->v.Width; ++x) {
          const U32 at = y * s->pitch + 4u * x;
          before = get32(s->now + at);
          if (((s->v.Va + at) & ~0xfffULL) == missing_page) {
            ++n; assert(get32(drawn[0] + at) == before);
          } else assert(get32(drawn[0] + at) == c->u.ColorFill.Color);
        }
      assert(n && lost == n);
      missing_page = 0;
      job.LaunchCount = 7u; /* and trusts no more than the builder */
      assert(draw_cpu(&job) == ~0ULL);
      { APPLE_AGX_GDI_CPU_CURSOR at;
        memset(&at, 0, sizeof(at));
        job.LaunchCount = 1u;
        assert(AppleAgxGdiJobDrawCpu(&job, NULL, cpu_stop_any, drawn, &at) &&
               at.Lost == ~0ULL); } }
    c->u.ColorFill.SubRects = &away;
    k = 0;
    assert(AppleAgxGdiTranslate(stream, stream_bytes, lookup, NULL, &k, &job, &t));
    assert(!job.OpCount && !t.Refused);
  }
  bounded();
  overlapping();
  puts("gdi job: PASS");
  return 0;
}
