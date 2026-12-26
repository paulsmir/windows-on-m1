#include "apple_agx_gdi_job.h"
#include "apple_agx_gdi_kernels.generated.h"

#define USC_IN_BLOCK 128u
#define MAX_COORDINATE 0x0fffffff /* GDI device coordinates have 28 bits */

typedef char gdi_layout_fits[
    (AppleAgxGdiKernelCount * APPLE_AGX_GDI_KERNEL_SLOT_BYTES <=
         APPLE_AGX_GDI_STREAM_OFFSET &&
     APPLE_AGX_GDI_JOB_MAX_LAUNCHES *
             (APPLE_AGX_CDM_LAUNCH_WORDS + APPLE_AGX_CDM_BARRIER_WORDS) * 4u +
         APPLE_AGX_CDM_TERMINATE_WORDS * 4u <=
         APPLE_AGX_GDI_BLOCKS_OFFSET - APPLE_AGX_GDI_STREAM_OFFSET &&
     APPLE_AGX_GDI_BLOCKS_OFFSET +
             APPLE_AGX_GDI_JOB_MAX_LAUNCHES * APPLE_AGX_GDI_BLOCK_BYTES <=
         APPLE_AGX_GDI_PREEMPT_OFFSET &&
     APPLE_AGX_GDI_PREEMPT_OFFSET + APPLE_AGX_GDI_PREEMPT_BYTES <=
         APPLE_AGX_GDI_ARENA_BYTES &&
     APPLE_AGX_GDI_ARG_HALFS * 2u <= USC_IN_BLOCK) ? 1 : -1];

static void put32(unsigned char *out, unsigned int value) {
  out[0] = (unsigned char)value; out[1] = (unsigned char)(value >> 8);
  out[2] = (unsigned char)(value >> 16); out[3] = (unsigned char)(value >> 24);
}

static void put_arg(unsigned char *args, unsigned int half, unsigned int value) {
  put32(args + 2u * half, value);
}

static void zero_bytes(void *memory, unsigned int bytes) {
  unsigned char *p = (unsigned char *)memory;
  while (bytes--) *p++ = 0u;
}

static int min_int(int a, int b) { return a < b ? a : b; }
static int max_int(int a, int b) { return a > b ? a : b; }

/* ---- One sub-rect of one operation -------------------------------------- */

typedef struct {
  unsigned int B, Q, R0, R, Den, Sign;
} AXIS;

/* The source index of destination offset d is floor((M * d + A) / D). With
 * d = x + (rect start), split into 32-bit terms: index(x) = first + x * Q +
 * (R0 + x * R) / D, where R0 < D <= 2^30, R <= M <= 2^15 and x <= 2^14, so
 * R0 + x * R stays below 2^31. */
static void axis_map(AXIS *axis, unsigned long long multiplier,
                     unsigned long long offset, unsigned long long divisor,
                     unsigned int start, int source_first, int source_end,
                     int mirrored) {
  const unsigned long long n = multiplier * start + offset;
  const unsigned int first = (unsigned int)(n / divisor);
  axis->Q = (unsigned int)(multiplier / divisor);
  axis->R = (unsigned int)(multiplier % divisor);
  axis->R0 = (unsigned int)(n % divisor);
  axis->Den = (unsigned int)divisor;
  axis->B = mirrored ? (unsigned int)(source_end - 1) - first
                     : (unsigned int)source_first + first;
  axis->Sign = mirrored ? 0xffffffffu : 1u;
}

static unsigned int extent(int first, int end) {
  return (unsigned int)(end - first);
}

static int surface_valid(const APPLE_AGX_GDI_SURFACE_VIEW *s) {
  return s->Va && (s->BytesPerPixel == 1u ||
                   (s->BytesPerPixel == 4u && !(s->Va & 3ULL) &&
                    !(s->Pitch & 3u))) &&
         s->Width && s->Height && s->Width <= APPLE_AGX_GDI_MAX_EXTENT * 4u &&
         s->Height <= APPLE_AGX_GDI_MAX_EXTENT &&
         s->Pitch >= s->Width * s->BytesPerPixel &&
         (unsigned long long)(s->Height - 1u) * s->Pitch +
                 (unsigned long long)s->Width * s->BytesPerPixel <= s->Bytes &&
         s->Bytes <= 0xffffffffULL;
}

static int rect_ordered(const APPLE_AGX_GDI_JOB_RECT *r) {
  return r->Left < r->Right && r->Top < r->Bottom &&
         r->Left >= -MAX_COORDINATE && r->Top >= -MAX_COORDINATE &&
         r->Right <= MAX_COORDINATE && r->Bottom <= MAX_COORDINATE;
}

static int rect_inside_surface(const APPLE_AGX_GDI_JOB_RECT *r,
                               const APPLE_AGX_GDI_SURFACE_VIEW *s) {
  return r->Left >= 0 && r->Top >= 0 && r->Left < r->Right &&
         r->Top < r->Bottom && (unsigned int)r->Right <= s->Width &&
         (unsigned int)r->Bottom <= s->Height;
}

/* The rows one launch of a reduction combines per pixel. */
static unsigned int combine_rows(const APPLE_AGX_GDI_JOB_OP *op) {
  const unsigned int sw = extent(op->SourceRect.Left, op->SourceRect.Right);
  const unsigned int dw =
      extent(op->DestinationRect.Left, op->DestinationRect.Right);
  const unsigned int columns = sw > dw ? (sw + dw - 1u) / dw : 1u;
  return APPLE_AGX_GDI_COMBINE_PIXELS / columns;
}

/* Launches of a rect, 0 when the operation cannot run on it. */
static unsigned int rect_launches(const APPLE_AGX_GDI_JOB_OP *op,
                                  const APPLE_AGX_GDI_JOB_RECT *r) {
  const APPLE_AGX_GDI_JOB_RECT *sr = &op->SourceRect, *dr = &op->DestinationRect;
  unsigned int i, sh, dh;
  if (!rect_inside_surface(r, &op->Destination) ||
      extent(r->Left, r->Right) > APPLE_AGX_GDI_MAX_EXTENT)
    return 0u;
  if (op->Mapping == APPLE_AGX_GDI_MAP_NONE) return 1u;
  if (op->Mapping == APPLE_AGX_GDI_MAP_OFFSET) {
    APPLE_AGX_GDI_JOB_RECT s;
    s.Left = r->Left - dr->Left + sr->Left;
    s.Right = r->Right - dr->Left + sr->Left;
    s.Top = r->Top - dr->Top + sr->Top;
    s.Bottom = r->Bottom - dr->Top + sr->Top;
    return rect_inside_surface(&s, &op->Source) ? 1u : 0u;
  }
  if (!rect_inside_surface(sr, &op->Source)) return 0u;
  for (i = 0u; i < 2u; ++i) {
    const int from = i ? r->Top - dr->Top : r->Left - dr->Left;
    const int to = i ? r->Bottom - dr->Top : r->Right - dr->Left;
    const int target = i ? dr->Bottom - dr->Top : dr->Right - dr->Left;
    if (from < 0 || to > target) return 0u;
  }
  if (op->Mapping == APPLE_AGX_GDI_MAP_NEAREST) return 1u;
  sh = extent(sr->Top, sr->Bottom);
  dh = extent(dr->Top, dr->Bottom);
  i = combine_rows(op);
  return sh > dh ? ((sh + dh - 1u) / dh + i - 1u) / i : 1u;
}

/* ---- Translation -------------------------------------------------------- */

/* Rop3 codes of the simple operations: bit (P << 2 | S << 1 | D). */
static const unsigned char bitblt_codes[] = {0u, 0xccu, 0x66u, 0x88u, 0xeeu};
static const unsigned char fill_codes[] = {0u, 0xf0u, 0x5au, 0xa5u, 0x55u,
                                           0xa0u, 0xfau};

static int rop_uses_source(unsigned int code) {
  return ((code >> 2) & 0x33u) != (code & 0x33u);
}
/* The pattern colour is known in a ColorFill only, the source in a BitBlt
 * only; the missing operand reads as 0. */
static void set_rop(APPLE_AGX_GDI_JOB_OP *op, unsigned int code,
                    unsigned int pattern, int has_source) {
  op->Parameters[0] = code;
  op->Parameters[1] = pattern;
  op->Mapping = APPLE_AGX_GDI_MAP_NONE;
  op->Kernel = AppleAgxGdiKernelIdFillRop;
  if (code == 0xf0u) {
    op->Kernel = AppleAgxGdiKernelIdFill;
  } else if (has_source && rop_uses_source(code)) {
    op->Mapping = APPLE_AGX_GDI_MAP_OFFSET;
    op->Kernel = code == 0xccu ? AppleAgxGdiKernelIdCopy
                               : AppleAgxGdiKernelIdRop;
  }
}

typedef struct {
  APPLE_AGX_GDI_SURFACE_LOOKUP Lookup;
  void *Opaque;
} SURFACES;

static unsigned int get_surface(const SURFACES *surfaces, unsigned int index,
                                int write, unsigned int pitch,
                                APPLE_AGX_GDI_SURFACE_VIEW *view) {
  zero_bytes(view, sizeof(*view));
  if (!surfaces->Lookup(surfaces->Opaque, index, write, view))
    return APPLE_AGX_GDI_REFUSED_SURFACE;
  if (view->CommandPitch) {
    if (pitch < view->Width * view->BytesPerPixel)
      return APPLE_AGX_GDI_REFUSED_SURFACE;
    view->Pitch = pitch;
  }
  return surface_valid(view) ? 0u : APPLE_AGX_GDI_REFUSED_SURFACE;
}

/* Fill op from a command; returns 0 or the refusal. */
static unsigned int describe(const APPLE_AGX_GDI_CMD *cmd,
                             const SURFACES *surfaces,
                             APPLE_AGX_GDI_JOB_OP *op,
                             const APPLE_AGX_GDI_JOB_RECT **rects) {
  unsigned int why, code, mode;
  APPLE_AGX_GDI_SURFACE_VIEW table;
  zero_bytes(op, sizeof(*op));
  switch (cmd->OpCode) {
  case APPLE_AGX_GDI_OP_BITBLT: {
    const APPLE_AGX_GDI_CMD_BITBLT *c = &cmd->u.BitBlt;
    *rects = c->SubRects;
    op->SourceRect = c->Src;
    op->DestinationRect = c->Dst;
    if (c->Rop == 5u) code = c->Rop3 & 0xffu;
    else if (c->Rop >= 1u && c->Rop <= 4u) code = bitblt_codes[c->Rop];
    else return APPLE_AGX_GDI_REFUSED_ROP;
    set_rop(op, code, 0u, 1);
    if ((why = get_surface(surfaces, c->DstIndex, 1, c->DstPitch,
                           &op->Destination)) != 0u)
      return why;
    if (op->Mapping == APPLE_AGX_GDI_MAP_OFFSET &&
        (why = get_surface(surfaces, c->SrcIndex, 0, c->SrcPitch,
                           &op->Source)) != 0u)
      return why;
    if (op->Destination.BytesPerPixel == 1u) {
      /* The gamma table is filled by a copy into an A8 surface: bytes. */
      if (op->Kernel != AppleAgxGdiKernelIdCopy)
        return APPLE_AGX_GDI_REFUSED_FORMAT;
      op->Kernel = AppleAgxGdiKernelIdCopy8;
      op->Source.Width *= op->Source.BytesPerPixel;
      op->Source.BytesPerPixel = 1u;
      return 0u;
    }
    break;
  }
  case APPLE_AGX_GDI_OP_COLORFILL: {
    const APPLE_AGX_GDI_CMD_COLORFILL *c = &cmd->u.ColorFill;
    *rects = c->SubRects;
    op->DestinationRect = c->Dst;
    if (c->Rop == 7u) code = c->Rop3 & 0xffu;
    else if (c->Rop >= 1u && c->Rop <= 6u) code = fill_codes[c->Rop];
    else return APPLE_AGX_GDI_REFUSED_ROP;
    set_rop(op, code, c->Color, 0);
    if ((why = get_surface(surfaces, c->DstIndex, 1, 0u,
                           &op->Destination)) != 0u)
      return why;
    break;
  }
  case APPLE_AGX_GDI_OP_STRETCHBLT: {
    const APPLE_AGX_GDI_CMD_STRETCHBLT *c = &cmd->u.StretchBlt;
    *rects = c->SubRects;
    op->SourceRect = c->Src;
    op->DestinationRect = c->Dst;
    op->Mirror = (c->Flags >> 16) & 3u;
    if ((why = get_surface(surfaces, c->SrcIndex, 0, c->SrcPitch,
                           &op->Source)) != 0u ||
        (why = get_surface(surfaces, c->DstIndex, 1, 0u,
                           &op->Destination)) != 0u)
      return why;
    if (!rect_ordered(&c->Src) || !rect_ordered(&c->Dst))
      return APPLE_AGX_GDI_REFUSED_RECT;
    mode = c->Flags & 0xffffu; /* 1 BLACKONWHITE, 2 WHITEONBLACK */
    op->Kernel = AppleAgxGdiKernelIdStretch;
    op->Mapping = APPLE_AGX_GDI_MAP_NEAREST;
    op->Parameters[1] =
        (extent(c->Src.Left, c->Src.Right) > extent(c->Dst.Left, c->Dst.Right)
             ? 1u : 0u) |
        (extent(c->Src.Top, c->Src.Bottom) > extent(c->Dst.Top, c->Dst.Bottom)
             ? 2u : 0u);
    if ((mode == 1u || mode == 2u) && op->Parameters[1]) {
      op->Kernel = AppleAgxGdiKernelIdCombine;
      op->Mapping = APPLE_AGX_GDI_MAP_COMBINE;
      op->Parameters[0] = mode - 1u;
    }
    break;
  }
  case APPLE_AGX_GDI_OP_ALPHABLEND: {
    const APPLE_AGX_GDI_CMD_ALPHABLEND *c = &cmd->u.AlphaBlend;
    *rects = c->SubRects;
    op->SourceRect = c->Src;
    op->DestinationRect = c->Dst;
    op->Kernel = AppleAgxGdiKernelIdAlpha;
    op->Mapping = APPLE_AGX_GDI_MAP_NEAREST;
    op->Parameters[0] = c->SourceConstantAlpha;
    op->Parameters[1] = c->SourceHasAlpha ? 1u : 0u;
    if ((why = get_surface(surfaces, c->SrcIndex, 0, c->SrcPitch,
                           &op->Source)) != 0u ||
        (why = get_surface(surfaces, c->DstIndex, 1, 0u,
                           &op->Destination)) != 0u)
      return why;
    break;
  }
  case APPLE_AGX_GDI_OP_TRANSPARENTBLT: {
    const APPLE_AGX_GDI_CMD_TRANSPARENTBLT *c = &cmd->u.TransparentBlt;
    *rects = c->SubRects;
    op->SourceRect = c->Src;
    op->DestinationRect = c->Dst;
    op->Kernel = AppleAgxGdiKernelIdTransparent;
    op->Mapping = APPLE_AGX_GDI_MAP_NEAREST;
    op->Parameters[0] = c->Color;
    op->Parameters[1] = (c->Flags & 1u) ? 0xffffffffu : 0x00ffffffu;
    if ((why = get_surface(surfaces, c->SrcIndex, 0, c->SrcPitch,
                           &op->Source)) != 0u ||
        (why = get_surface(surfaces, c->DstIndex, 1, 0u,
                           &op->Destination)) != 0u)
      return why;
    break;
  }
  case APPLE_AGX_GDI_OP_CLEARTYPE: {
    const APPLE_AGX_GDI_CMD_CLEARTYPE *c = &cmd->u.ClearType;
    *rects = c->SubRects;
    op->DestinationRect = c->Dst;
    if (!rect_ordered(&c->Dst) || c->DstToAlphaOffsetX > MAX_COORDINATE ||
        c->DstToAlphaOffsetX < -MAX_COORDINATE ||
        c->DstToAlphaOffsetY > MAX_COORDINATE ||
        c->DstToAlphaOffsetY < -MAX_COORDINATE)
      return APPLE_AGX_GDI_REFUSED_RECT;
    op->SourceRect.Left = c->Dst.Left + c->DstToAlphaOffsetX;
    op->SourceRect.Top = c->Dst.Top + c->DstToAlphaOffsetY;
    op->SourceRect.Right = c->Dst.Right + c->DstToAlphaOffsetX;
    op->SourceRect.Bottom = c->Dst.Bottom + c->DstToAlphaOffsetY;
    op->Kernel = AppleAgxGdiKernelIdClearType;
    op->Mapping = APPLE_AGX_GDI_MAP_OFFSET;
    op->Parameters[2] = c->Color;
    op->Parameters[3] = c->Color2;
    if ((why = get_surface(surfaces, c->AlphaIndex, 0, c->AlphaPitch,
                           &op->Source)) != 0u ||
        (why = get_surface(surfaces, c->DstIndex, 1, 0u,
                           &op->Destination)) != 0u)
      return why;
    if (c->Gamma != 0xffffffffu) {
      if (c->Gamma > 15u ||
          (why = get_surface(surfaces, c->GammaIndex, 0, 0u, &table)) != 0u)
        return APPLE_AGX_GDI_REFUSED_SURFACE;
      if (table.BytesPerPixel != 1u || table.Width < APPLE_AGX_GDI_GAMMA_ROW_BYTES ||
          table.Height <= c->Gamma)
        return APPLE_AGX_GDI_REFUSED_FORMAT;
      op->Kernel = AppleAgxGdiKernelIdClearTypeGamma;
      op->Table = table.Va + (unsigned long long)c->Gamma * table.Pitch;
    }
    break;
  }
  default:
    return APPLE_AGX_GDI_REFUSED_OPCODE;
  }
  if (op->Destination.BytesPerPixel != 4u ||
      (op->Mapping != APPLE_AGX_GDI_MAP_NONE &&
       op->Source.BytesPerPixel != 4u))
    return APPLE_AGX_GDI_REFUSED_FORMAT;
  if (!rect_ordered(&op->DestinationRect) ||
      (op->Mapping != APPLE_AGX_GDI_MAP_NONE && !rect_ordered(&op->SourceRect)))
    return APPLE_AGX_GDI_REFUSED_RECT;
  return 0u;
}

static unsigned int sub_rect_count(const APPLE_AGX_GDI_CMD *cmd) {
  switch (cmd->OpCode) {
  case APPLE_AGX_GDI_OP_BITBLT: return cmd->u.BitBlt.NumSubRects;
  case APPLE_AGX_GDI_OP_COLORFILL: return cmd->u.ColorFill.NumSubRects;
  case APPLE_AGX_GDI_OP_ALPHABLEND: return cmd->u.AlphaBlend.NumSubRects;
  case APPLE_AGX_GDI_OP_STRETCHBLT: return cmd->u.StretchBlt.NumSubRects;
  case APPLE_AGX_GDI_OP_TRANSPARENTBLT: return cmd->u.TransparentBlt.NumSubRects;
  case APPLE_AGX_GDI_OP_CLEARTYPE: return cmd->u.ClearType.NumSubRects;
  default: return 0u;
  }
}

/* The command's own bytes; the buffer may end right after its last member. */
static unsigned int command_bytes(unsigned int opcode) {
  const unsigned int head = 8u;
  switch (opcode) {
  case APPLE_AGX_GDI_OP_BITBLT:
    return head + sizeof(APPLE_AGX_GDI_CMD_BITBLT);
  case APPLE_AGX_GDI_OP_COLORFILL:
    return head + sizeof(APPLE_AGX_GDI_CMD_COLORFILL);
  case APPLE_AGX_GDI_OP_ALPHABLEND:
    return head + sizeof(APPLE_AGX_GDI_CMD_ALPHABLEND);
  case APPLE_AGX_GDI_OP_STRETCHBLT:
    return head + sizeof(APPLE_AGX_GDI_CMD_STRETCHBLT);
  case APPLE_AGX_GDI_OP_TRANSPARENTBLT:
    return head + sizeof(APPLE_AGX_GDI_CMD_TRANSPARENTBLT);
  case APPLE_AGX_GDI_OP_CLEARTYPE:
    return head + sizeof(APPLE_AGX_GDI_CMD_CLEARTYPE);
  default:
    return head;
  }
}

static void refuse(APPLE_AGX_GDI_TRANSLATION *result, unsigned int why,
                   unsigned int opcode) {
  ++result->Refused;
  result->RefusedReason = why;
  result->RefusedOpCode = opcode;
}

static int overlaps(const APPLE_AGX_GDI_JOB_OP *op) {
  return op->Mapping != APPLE_AGX_GDI_MAP_NONE &&
         op->Source.Va == op->Destination.Va &&
         op->SourceRect.Left < op->DestinationRect.Right &&
         op->DestinationRect.Left < op->SourceRect.Right &&
         op->SourceRect.Top < op->DestinationRect.Bottom &&
         op->DestinationRect.Top < op->SourceRect.Bottom;
}

int AppleAgxGdiTranslate(const void *Commands, unsigned int CommandBytes,
                         APPLE_AGX_GDI_SURFACE_LOOKUP Lookup, void *Opaque,
                         unsigned int *Cursor, APPLE_AGX_GDI_JOB *Job,
                         APPLE_AGX_GDI_TRANSLATION *Result) {
  const unsigned char *bytes = (const unsigned char *)Commands;
  unsigned int at = 0u, position = 0u;
  SURFACES surfaces;
  surfaces.Lookup = Lookup;
  surfaces.Opaque = Opaque;
  zero_bytes(Result, sizeof(*Result));
  Job->Magic = APPLE_AGX_GDI_JOB_MAGIC;
  Job->OpCount = Job->RectCount = Job->LaunchCount = 0u;
  while (at < CommandBytes) {
    const APPLE_AGX_GDI_CMD *cmd = (const APPLE_AGX_GDI_CMD *)(bytes + at);
    const APPLE_AGX_GDI_JOB_RECT *rects = 0;
    APPLE_AGX_GDI_JOB_OP *op;
    unsigned int count, i, why;
    if (CommandBytes - at < 8u || (cmd->CommandSize & 7u) ||
        cmd->CommandSize > CommandBytes - at ||
        cmd->CommandSize < command_bytes(cmd->OpCode)) {
      refuse(Result, APPLE_AGX_GDI_REFUSED_STREAM,
             CommandBytes - at < 8u ? 0u : cmd->OpCode);
      return 1;
    }
    at += cmd->CommandSize;
    if (cmd->OpCode == APPLE_AGX_GDI_OP_ESCAPE) continue;
    if (!cmd->OpCode || cmd->OpCode > APPLE_AGX_GDI_OP_CLEARTYPE) {
      if (*Cursor <= position)
        refuse(Result, APPLE_AGX_GDI_REFUSED_OPCODE, cmd->OpCode);
      continue;
    }
    count = sub_rect_count(cmd);
    if (count > 0xffffffffu - position) {
      refuse(Result, APPLE_AGX_GDI_REFUSED_STREAM, cmd->OpCode);
      return 1;
    }
    if (position + count <= *Cursor) { /* finished in an earlier pass */
      position += count;
      continue;
    }
    i = *Cursor > position ? *Cursor - position : 0u;
    if (Job->OpCount == APPLE_AGX_GDI_JOB_MAX_OPS ||
        Job->RectCount == APPLE_AGX_GDI_JOB_MAX_RECTS)
      return 0;
    op = &Job->Ops[Job->OpCount];
    why = describe(cmd, &surfaces, op, &rects);
    if (!why && !rects) why = APPLE_AGX_GDI_REFUSED_RECT;
    if (why) {
      refuse(Result, why, cmd->OpCode);
      position += count;
      *Cursor = position;
      continue;
    }
    if (!i && overlaps(op)) ++Result->Overlapped;
    op->FirstRect = Job->RectCount;
    for (; i < count; ++i) {
      APPLE_AGX_GDI_JOB_RECT r = rects[i];
      unsigned int launches;
      /* Windows promises rects inside the destination surface; never write
       * beyond it. */
      r.Left = max_int(r.Left, 0);
      r.Top = max_int(r.Top, 0);
      r.Right = min_int(r.Right, (int)op->Destination.Width);
      r.Bottom = min_int(r.Bottom, (int)op->Destination.Height);
      if (r.Left < r.Right && r.Top < r.Bottom) {
        launches = rect_launches(op, &r);
        if (!launches || launches > APPLE_AGX_GDI_JOB_MAX_LAUNCHES) {
          refuse(Result, APPLE_AGX_GDI_REFUSED_SOURCE, cmd->OpCode);
        } else if (Job->RectCount == APPLE_AGX_GDI_JOB_MAX_RECTS ||
                   launches > APPLE_AGX_GDI_JOB_MAX_LAUNCHES -
                                  Job->LaunchCount) {
          break;
        } else {
          Job->Rects[Job->RectCount++] = r;
          Job->LaunchCount += launches;
          ++op->RectCount;
        }
      }
      *Cursor = position + i + 1u;
    }
    if (op->RectCount) {
      ++Job->OpCount;
      Result->OpcodeMask |= 1u << cmd->OpCode;
    }
    if (i < count) return 0;
    ++Result->Commands;
    position += count;
  }
  return 1;
}

/* ---- The CDM stream ------------------------------------------------------ */

static int arena_valid(const APPLE_AGX_GDI_ARENA *a) {
  return a && a->Cpu && a->Va && !(a->Va & 0xffffULL) &&
         a->Bytes >= APPLE_AGX_GDI_ARENA_BYTES && a->Va >= a->UscBase &&
         a->Va - a->UscBase <= 0xffffffffULL - APPLE_AGX_GDI_ARENA_BYTES;
}

int AppleAgxGdiArenaInstall(const APPLE_AGX_GDI_ARENA *Arena) {
  unsigned int k, i;
  if (!arena_valid(Arena)) return 0;
  for (k = 0u; k < AppleAgxGdiKernelCount; ++k)
    if (AppleAgxGdiKernels[k]->BinaryBytes > APPLE_AGX_GDI_KERNEL_SLOT_BYTES)
      return 0;
  for (k = 0u; k < AppleAgxGdiKernelCount; ++k)
    for (i = 0u; i < AppleAgxGdiKernels[k]->BinaryBytes; ++i)
      Arena->Cpu[k * APPLE_AGX_GDI_KERNEL_SLOT_BYTES + i] =
          AppleAgxGdiKernels[k]->Binary[i];
  return 1;
}

static int job_valid(const APPLE_AGX_GDI_JOB *Job) {
  unsigned int o, i, launches = 0u, rects = 0u;
  if (!Job || Job->Magic != APPLE_AGX_GDI_JOB_MAGIC ||
      !Job->OpCount || Job->OpCount > APPLE_AGX_GDI_JOB_MAX_OPS ||
      Job->RectCount > APPLE_AGX_GDI_JOB_MAX_RECTS)
    return 0;
  for (o = 0u; o < Job->OpCount; ++o) {
    const APPLE_AGX_GDI_JOB_OP *op = &Job->Ops[o];
    const unsigned int bytes =
        op->Kernel == AppleAgxGdiKernelIdCopy8 ? 1u : 4u;
    if (op->Kernel >= AppleAgxGdiKernelCount || op->FirstRect != rects ||
        !op->RectCount || op->RectCount > Job->RectCount - rects ||
        op->Mapping > APPLE_AGX_GDI_MAP_COMBINE ||
        !rect_ordered(&op->DestinationRect) ||
        !surface_valid(&op->Destination) ||
        op->Destination.BytesPerPixel != bytes ||
        (op->Mapping != APPLE_AGX_GDI_MAP_NONE &&
         (!rect_ordered(&op->SourceRect) || !surface_valid(&op->Source) ||
          op->Source.BytesPerPixel != bytes)))
      return 0;
    for (i = 0u; i < op->RectCount; ++i) {
      const unsigned int n = rect_launches(op, &Job->Rects[rects + i]);
      if (!n || n > APPLE_AGX_GDI_JOB_MAX_LAUNCHES - launches) return 0;
      launches += n;
    }
    rects += op->RectCount;
  }
  return rects == Job->RectCount && launches == Job->LaunchCount;
}

int AppleAgxGdiJobValidate(const APPLE_AGX_GDI_ARENA *Arena,
                           const APPLE_AGX_GDI_JOB *Job) {
  return arena_valid(Arena) && job_valid(Job);
}

/* Source coordinates of a rect: axis 0 the columns, 1 the rows. */
static void job_axis(const APPLE_AGX_GDI_JOB_OP *op,
                     const APPLE_AGX_GDI_JOB_RECT *r, unsigned int i,
                     AXIS *axis) {
  const APPLE_AGX_GDI_JOB_RECT *sr = &op->SourceRect, *dr = &op->DestinationRect;
  const int s0 = i ? sr->Top : sr->Left, s1 = i ? sr->Bottom : sr->Right;
  const int d0 = i ? dr->Top : dr->Left, d1 = i ? dr->Bottom : dr->Right;
  const int from = i ? r->Top : r->Left;
  zero_bytes(axis, sizeof(*axis));
  if (op->Mapping == APPLE_AGX_GDI_MAP_OFFSET) {
    axis->B = (unsigned int)(from - d0 + s0);
  } else if (op->Mapping != APPLE_AGX_GDI_MAP_NONE) {
    const unsigned int source = extent(s0, s1), target = extent(d0, d1);
    const unsigned int start = (unsigned int)(from - d0);
    const int mirrored = (int)((op->Mirror >> i) & 1u);
    if (op->Mapping == APPLE_AGX_GDI_MAP_COMBINE &&
        ((op->Parameters[1] >> i) & 1u))
      axis_map(axis, source, 0u, target, start, s0, s1, mirrored);
    else
      axis_map(axis, 2ULL * source, source, 2ULL * target, start, s0, s1,
               mirrored);
  }
}

/* Arguments of launch number `part` of a rect. */
static void write_arguments(const APPLE_AGX_GDI_JOB_OP *op,
                            const APPLE_AGX_GDI_JOB_RECT *r, unsigned int part,
                            unsigned char *args) {
  unsigned int parameters[6], i;
  put_arg(args, APPLE_AGX_GDI_ARG_SRC, (unsigned int)op->Source.Va);
  put_arg(args, APPLE_AGX_GDI_ARG_SRC + 2u, (unsigned int)(op->Source.Va >> 32));
  put_arg(args, APPLE_AGX_GDI_ARG_DST, (unsigned int)op->Destination.Va);
  put_arg(args, APPLE_AGX_GDI_ARG_DST + 2u,
          (unsigned int)(op->Destination.Va >> 32));
  put_arg(args, APPLE_AGX_GDI_ARG_SRC_PITCH, op->Source.Pitch);
  put_arg(args, APPLE_AGX_GDI_ARG_DST_PITCH, op->Destination.Pitch);
  put_arg(args, APPLE_AGX_GDI_ARG_LEFT, (unsigned int)r->Left);
  put_arg(args, APPLE_AGX_GDI_ARG_TOP, (unsigned int)r->Top);
  put_arg(args, APPLE_AGX_GDI_ARG_WIDTH,
          op->Skip ? 0u : extent(r->Left, r->Right));
  put_arg(args, APPLE_AGX_GDI_ARG_HEIGHT,
          op->Skip ? 0u : extent(r->Top, r->Bottom));
  for (i = 0u; i < 2u; ++i) {
    const unsigned int at = i ? APPLE_AGX_GDI_ARG_ROW : APPLE_AGX_GDI_ARG_COLUMN;
    AXIS axis;
    job_axis(op, r, i, &axis);
    put_arg(args, at, axis.B);
    put_arg(args, at + 2u, axis.Q);
    put_arg(args, at + 4u, axis.R0);
    put_arg(args, at + 6u, axis.R);
    put_arg(args, at + 8u, axis.Den);
    put_arg(args, at + 10u, axis.Sign);
  }
  zero_bytes(parameters, sizeof(parameters));
  for (i = 0u; i < 4u; ++i) parameters[i] = op->Parameters[i];
  if (op->Mapping == APPLE_AGX_GDI_MAP_COMBINE) {
    parameters[3] = combine_rows(op);
    parameters[2] = part * parameters[3];
  }
  if (op->Table) {
    parameters[0] = (unsigned int)op->Table;
    parameters[1] = (unsigned int)(op->Table >> 32);
  }
  for (i = 0u; i < 6u; ++i)
    put_arg(args, APPLE_AGX_GDI_ARG_P0 + 2u * i, parameters[i]);
}

/* The argument block at u0, the kernel's constants, the program. */
static unsigned int usc_words(const APPLE_AGX_GDI_ARENA *a, unsigned int kernel,
                              unsigned long long args_va, unsigned char *out) {
  const APPLE_AGX_GDI_KERNEL *k = AppleAgxGdiKernels[kernel];
  const unsigned long long kernel_va =
      a->Va + kernel * APPLE_AGX_GDI_KERNEL_SLOT_BYTES;
  APPLE_AGX_USC_PROGRAM program;
  unsigned int used, n, range;
  used = AppleAgxUscUniform(out, USC_IN_BLOCK, 0u, APPLE_AGX_GDI_ARG_HALFS,
                            args_va);
  if (!used) return 0u;
  for (range = 0u; range * 64u < k->RodataHalfs; ++range) {
    const unsigned int halfs = k->RodataHalfs - range * 64u;
    n = AppleAgxUscUniform(out + used, USC_IN_BLOCK - used,
                           k->RodataBaseUniform + range * 64u,
                           halfs > 64u ? 64u : halfs,
                           kernel_va + k->RodataOffset + range * 128u);
    if (!n) return 0u;
    used += n;
  }
  program.CodeOffset = (unsigned int)(kernel_va + k->MainOffset - a->UscBase);
  program.PreambleOffset = k->PreambleGprs ?
      (unsigned int)(kernel_va + k->PreambleOffset - a->UscBase) : 0u;
  program.Gprs = k->Gprs;
  program.SharedBytes = 0u;
  n = AppleAgxUscProgram(out + used, USC_IN_BLOCK - used, &program);
  return n ? used + n : 0u;
}

int AppleAgxGdiJobBuild(const APPLE_AGX_GDI_ARENA *Arena,
                        const APPLE_AGX_GDI_JOB *Job,
                        APPLE_AGX_GDI_BUILT_JOB *Built) {
  unsigned int words[APPLE_AGX_CDM_LAUNCH_WORDS + APPLE_AGX_CDM_BARRIER_WORDS];
  unsigned int o, i, part, n, w, launch = 0u, at = APPLE_AGX_GDI_STREAM_OFFSET;
  if (!Built || !AppleAgxGdiJobValidate(Arena, Job)) return 0;
  for (o = 0u; o < Job->OpCount; ++o) {
    const APPLE_AGX_GDI_JOB_OP *op = &Job->Ops[o];
    const APPLE_AGX_GDI_KERNEL *k = AppleAgxGdiKernels[op->Kernel];
    for (i = 0u; i < op->RectCount; ++i) {
      const APPLE_AGX_GDI_JOB_RECT *r = &Job->Rects[op->FirstRect + i];
      const unsigned int parts = rect_launches(op, r);
      for (part = 0u; part < parts; ++part, ++launch) {
        const unsigned int block = APPLE_AGX_GDI_BLOCKS_OFFSET +
            launch * APPLE_AGX_GDI_BLOCK_BYTES;
        APPLE_AGX_CDM_DISPATCH dispatch;
        zero_bytes(Arena->Cpu + block, APPLE_AGX_GDI_BLOCK_BYTES);
        write_arguments(op, r, part, Arena->Cpu + block);
        if (!usc_words(Arena, op->Kernel, Arena->Va + block,
                       Arena->Cpu + block + USC_IN_BLOCK))
          return 0;
        dispatch.UniformHalfs = k->PushCount;
        dispatch.PreshaderGprs = k->PreambleGprs;
        dispatch.TextureStates = 8u; /* as Mesa's precompiled kernels */
        dispatch.SamplerStates = 1u;
        dispatch.PipelineOffset = (unsigned int)(Arena->Va + block +
            USC_IN_BLOCK - Arena->UscBase);
        dispatch.Global[0] = (extent(r->Left, r->Right) +
            APPLE_AGX_GDI_LOCAL_X - 1u) / APPLE_AGX_GDI_LOCAL_X *
            APPLE_AGX_GDI_LOCAL_X;
        dispatch.Global[1] = (extent(r->Top, r->Bottom) +
            APPLE_AGX_GDI_LOCAL_Y - 1u) / APPLE_AGX_GDI_LOCAL_Y *
            APPLE_AGX_GDI_LOCAL_Y;
        dispatch.Global[2] = 1u;
        dispatch.Local[0] = APPLE_AGX_GDI_LOCAL_X;
        dispatch.Local[1] = APPLE_AGX_GDI_LOCAL_Y;
        dispatch.Local[2] = 1u;
        n = AppleAgxCdmLaunch(words, APPLE_AGX_CDM_LAUNCH_WORDS, &dispatch);
        if (!n) return 0;
        n += AppleAgxCdmBarrier(words + n, APPLE_AGX_CDM_BARRIER_WORDS);
        for (w = 0u; w < n; ++w, at += 4u) put32(Arena->Cpu + at, words[w]);
      }
    }
  }
  /* The end excludes the terminator (agx_flush_compute). */
  Built->CdmStreamEnd = Arena->Va + at;
  n = AppleAgxCdmTerminate(words, APPLE_AGX_CDM_TERMINATE_WORDS);
  for (w = 0u; w < n; ++w, at += 4u) put32(Arena->Cpu + at, words[w]);
  Built->CdmStreamBase = Arena->Va + APPLE_AGX_GDI_STREAM_OFFSET;
  Built->PreemptionVa = Arena->Va + APPLE_AGX_GDI_PREEMPT_OFFSET;
  Built->PreemptionBytes = APPLE_AGX_GDI_PREEMPT_BYTES;
  Built->Launches = launch;
  return launch == Job->LaunchCount;
}

/* ---- The same job on the CPU --------------------------------------------- */

/* Work is counted in pixels; a page counts as this many, so that Stop is
 * asked often enough whatever the job is made of. */
#define CPU_PAGE_WORK 512u
#define CPU_STOP_WORK 4096u

typedef struct {
  APPLE_AGX_GDI_CPU_MAP Map;
  APPLE_AGX_GDI_CPU_STOP Stop;
  void *Opaque;
  APPLE_AGX_GDI_CPU_CURSOR *Cursor;
  unsigned int Work;
  unsigned long long Page[APPLE_AGX_GDI_CPU_ROLES];
  unsigned char *Cpu[APPLE_AGX_GDI_CPU_ROLES];
} CPU_MEMORY;

static unsigned char *cpu_at(CPU_MEMORY *m, unsigned int role,
                             unsigned long long va) {
  const unsigned long long page =
      va & ~(unsigned long long)(APPLE_AGX_GDI_CPU_PAGE_BYTES - 1u);
  const unsigned int offset = (unsigned int)(va - page);
  if (m->Page[role] != page) {
    unsigned char *p = m->Map(m->Opaque, va, role);
    m->Work += CPU_PAGE_WORK;
    m->Page[role] = page;
    m->Cpu[role] = p ? p - offset : 0;
  }
  return m->Cpu[role] ? m->Cpu[role] + offset : 0;
}

static int cpu_stop(CPU_MEMORY *m) {
  if (m->Work < CPU_STOP_WORK) return 0;
  m->Work = 0u;
  return m->Stop(m->Opaque);
}

/* Pixels are aligned (surface_valid), so none crosses a page. */
static int cpu_load(CPU_MEMORY *m, unsigned int role, unsigned long long va,
                    unsigned int bytes, unsigned int *value) {
  const unsigned char *p = cpu_at(m, role, va);
  if (!p) return 0;
  *value = bytes == 1u ? *p : *(const unsigned int *)(const void *)p;
  return 1;
}

static int cpu_source(CPU_MEMORY *m, const APPLE_AGX_GDI_JOB_OP *op,
                      unsigned int x, unsigned int y, unsigned int *value) {
  const unsigned int bytes = op->Source.BytesPerPixel;
  return cpu_load(m, APPLE_AGX_GDI_CPU_SOURCE,
                  op->Source.Va + (unsigned long long)y * op->Source.Pitch +
                      (unsigned long long)x * bytes, bytes, value);
}

static unsigned int axis_index(const AXIS *axis, unsigned int n) {
  return n * axis->Q + (axis->R0 + n * axis->R) / axis->Den;
}

static unsigned int byte_of(unsigned int value, unsigned int i) {
  return (value >> (8u * i)) & 255u;
}
/* n / 255, rounded to nearest. */
static unsigned int over255(unsigned int n) { return (2u * n + 255u) / 510u; }

static unsigned int cpu_rop(unsigned int code, unsigned int p, unsigned int s,
                            unsigned int d) {
  unsigned int k, value = 0u;
  for (k = 0u; k < 8u; ++k)
    if ((code >> k) & 1u)
      value |= (k & 4u ? p : ~p) & (k & 2u ? s : ~s) & (k & 1u ? d : ~d);
  return value;
}

static unsigned int cpu_alpha(const unsigned int *p, unsigned int s,
                              unsigned int d) {
  unsigned int i, value = 0u;
  for (i = 0u; i < 4u; ++i) {
    const unsigned int q = byte_of(s, i) * p[0];
    const unsigned int e = p[1]
        ? over255(q) + over255((255u - over255(byte_of(s, 3u) * p[0])) *
                               byte_of(d, i))
        : over255(q + (255u - p[0]) * byte_of(d, i));
    value |= (e > 255u ? 255u : e) << (8u * i);
  }
  return value;
}

static int cpu_text(CPU_MEMORY *m, const APPLE_AGX_GDI_JOB_OP *op,
                    unsigned int s, unsigned int d, unsigned int *value) {
  unsigned int i;
  *value = d & 0xff000000u;
  for (i = 0u; i < 3u; ++i) {
    const unsigned int e = byte_of(d, i), f = byte_of(op->Parameters[2], i);
    const unsigned int k = op->Table ? byte_of(s, i)
                                     : byte_of(s, f >= e ? 2u : 1u);
    unsigned int from = e, out;
    if (k == 0u) {
      out = e;
    } else if (k == 255u) {
      out = byte_of(op->Parameters[3], i);
    } else {
      if (op->Table && !cpu_load(m, APPLE_AGX_GDI_CPU_TABLE, op->Table + e, 1u,
                                 &from))
        return 0;
      out = over255(from * (255u - k) + f * k);
      if (op->Table && !cpu_load(m, APPLE_AGX_GDI_CPU_TABLE,
                                 op->Table + 256u + out, 1u, &out))
        return 0;
    }
    *value |= out << (8u * i);
  }
  return 1;
}

enum { CPU_LOST = 0, CPU_DRAWN = 1, CPU_STOPPED = 2 };

/* One pixel may stand for a whole large source: it can stop in the middle. */
static int cpu_combine(CPU_MEMORY *m, const APPLE_AGX_GDI_JOB_OP *op,
                       const AXIS *axis, unsigned int x, unsigned int y,
                       unsigned int *value) {
  APPLE_AGX_GDI_CPU_CURSOR *at = m->Cursor;
  unsigned int first[2], end[2], n[2], i, c, r, s;
  n[0] = x;
  n[1] = y;
  for (i = 0u; i < 2u; ++i) {
    first[i] = axis_index(&axis[i], n[i]);
    end[i] = (op->Parameters[1] >> i) & 1u ? axis_index(&axis[i], n[i] + 1u)
                                           : first[i] + 1u;
  }
  r = first[1];
  c = first[0];
  *value = op->Parameters[0] ? 0u : 0xffffffffu;
  if (at->Combining) {
    r += at->Row;
    c += at->Column;
    *value = at->Value;
    at->Combining = 0u;
  }
  for (; r < end[1]; ++r, c = first[0])
    for (; c < end[0]; ++c) {
      if (cpu_stop(m)) {
        at->Combining = 1u;
        at->Row = r - first[1];
        at->Column = c - first[0];
        at->Value = *value;
        return CPU_STOPPED;
      }
      if (!cpu_source(m, op, axis[0].B + axis[0].Sign * c,
                      axis[1].B + axis[1].Sign * r, &s))
        return CPU_LOST;
      ++m->Work;
      *value = op->Parameters[0] ? *value | s : *value & s;
    }
  return CPU_DRAWN;
}

/* CPU_DRAWN also for a pixel a colour key leaves alone. */
static int cpu_pixel(CPU_MEMORY *m, const APPLE_AGX_GDI_JOB_OP *op,
                     const AXIS *axis, unsigned int x, unsigned int y,
                     unsigned char *out) {
  unsigned int s = 0u, value;
  if (op->Mapping == APPLE_AGX_GDI_MAP_OFFSET) {
    if (!cpu_source(m, op, axis[0].B + x, axis[1].B + y, &s)) return 0;
  } else if (op->Mapping == APPLE_AGX_GDI_MAP_NEAREST) {
    if (!cpu_source(m, op, axis[0].B + axis[0].Sign * axis_index(&axis[0], x),
                    axis[1].B + axis[1].Sign * axis_index(&axis[1], y), &s))
      return 0;
  }
  if (op->Destination.BytesPerPixel == 1u) { /* AppleAgxGdiKernelIdCopy8 */
    *out = (unsigned char)s;
    return 1;
  }
#define CPU_TARGET (*(unsigned int *)(void *)out)
  switch (op->Kernel) {
  case AppleAgxGdiKernelIdFill: value = op->Parameters[1]; break;
  case AppleAgxGdiKernelIdFillRop:
  case AppleAgxGdiKernelIdRop:
    value = cpu_rop(op->Parameters[0], op->Parameters[1], s, CPU_TARGET);
    break;
  case AppleAgxGdiKernelIdCombine:
  {
    const int combined = cpu_combine(m, op, axis, x, y, &value);
    if (combined != CPU_DRAWN) return combined;
    break;
  }
  case AppleAgxGdiKernelIdAlpha: value = cpu_alpha(op->Parameters, s, CPU_TARGET); break;
  case AppleAgxGdiKernelIdTransparent:
    if ((s & op->Parameters[1]) == op->Parameters[0]) return 1;
    value = s;
    break;
  case AppleAgxGdiKernelIdClearType:
  case AppleAgxGdiKernelIdClearTypeGamma:
    if (!cpu_text(m, op, s, CPU_TARGET, &value)) return 0;
    break;
  default: value = s; break; /* copy and stretch */
  }
  CPU_TARGET = value;
#undef CPU_TARGET
  return 1;
}

/* ---- Source and destination in one surface ---- */

static APPLE_AGX_GDI_JOB_RECT op_box(const APPLE_AGX_GDI_JOB *job,
                                     const APPLE_AGX_GDI_JOB_OP *op) {
  APPLE_AGX_GDI_JOB_RECT box = job->Rects[op->FirstRect];
  unsigned int i;
  for (i = 1u; i < op->RectCount; ++i) {
    const APPLE_AGX_GDI_JOB_RECT *r = &job->Rects[op->FirstRect + i];
    box.Left = min_int(box.Left, r->Left);
    box.Top = min_int(box.Top, r->Top);
    box.Right = max_int(box.Right, r->Right);
    box.Bottom = max_int(box.Bottom, r->Bottom);
  }
  return box;
}

/* May the operation read a pixel it also writes? */
static int op_overlaps(const APPLE_AGX_GDI_JOB *job,
                       const APPLE_AGX_GDI_JOB_OP *op) {
  const APPLE_AGX_GDI_JOB_RECT *dr = &op->DestinationRect;
  APPLE_AGX_GDI_JOB_RECT d, s = op->SourceRect;
  if (op->Mapping == APPLE_AGX_GDI_MAP_NONE ||
      op->Source.Va != op->Destination.Va)
    return 0;
  d = op_box(job, op);
  if (op->Mapping == APPLE_AGX_GDI_MAP_OFFSET) {
    const int x = s.Left - dr->Left, y = s.Top - dr->Top;
    s.Left = d.Left + x;
    s.Right = d.Right + x;
    s.Top = d.Top + y;
    s.Bottom = d.Bottom + y;
  }
  return s.Left < d.Right && d.Left < s.Right && s.Top < d.Bottom &&
         d.Top < s.Bottom;
}

int AppleAgxGdiJobOverlaps(const APPLE_AGX_GDI_JOB *Job) {
  unsigned int o;
  if (!job_valid(Job)) return 0;
  for (o = 0u; o < Job->OpCount; ++o)
    if (op_overlaps(Job, &Job->Ops[o])) return 1;
  return 0;
}

/* GDI's result is that of a copy of the source made first. Without the copy
 * it takes an order in which every pixel is read before it is written. Along
 * one axis source(n) - n only falls when the picture grows (or keeps its
 * size) and only rises when it shrinks, so the pixels that read to their left
 * form one run at one end: they go from right to left, the others from left
 * to right, and the run whose sources lie in the other one goes first.
 * Rows in such an order, and the pixels of a row, make it right for the
 * plane: a row reads itself and rows not yet written. A mirrored axis has no
 * such order; Windows does not send one (NoSameBitmapOverlappedStretchBlt). */
typedef struct {
  unsigned int Size, Backward; /* pixels that go from right to left */
  int Shrinks;
} CPU_ORDER;

static void cpu_order(const APPLE_AGX_GDI_JOB_OP *op, const AXIS *axis,
                      const APPLE_AGX_GDI_JOB_RECT *box, unsigned int i,
                      CPU_ORDER *order) {
  const APPLE_AGX_GDI_JOB_RECT *sr = &op->SourceRect, *dr = &op->DestinationRect;
  const unsigned int origin = (unsigned int)(i ? box->Top : box->Left);
  const int combined = op->Mapping == APPLE_AGX_GDI_MAP_COMBINE &&
                       ((op->Parameters[1] >> i) & 1u);
  unsigned int n;
  order->Size = i ? extent(box->Top, box->Bottom) : extent(box->Left, box->Right);
  order->Backward = 0u;
  order->Shrinks = op->Mapping != APPLE_AGX_GDI_MAP_OFFSET &&
      (i ? extent(sr->Top, sr->Bottom) > extent(dr->Top, dr->Bottom)
         : extent(sr->Left, sr->Right) > extent(dr->Left, dr->Right));
  if (axis->Sign != 1u && op->Mapping != APPLE_AGX_GDI_MAP_OFFSET) return;
  for (n = 0u; n < order->Size; ++n) {
    /* The last source pixel n reads, relative to n itself. */
    const unsigned int last = op->Mapping == APPLE_AGX_GDI_MAP_OFFSET
        ? axis->B + n
        : axis->B + (combined ? axis_index(axis, n + 1u) - 1u
                              : axis_index(axis, n));
    const int to = (int)(last - (origin + n));
    if (to < 0) ++order->Backward;
  }
}

/* The k-th pixel to draw. */
static unsigned int cpu_ordered(const CPU_ORDER *order, unsigned int k) {
  const unsigned int forward = order->Size - order->Backward;
  if (order->Shrinks) /* the run at the start goes backward, and last */
    return k < forward ? order->Backward + k : order->Size - 1u - k;
  return k < order->Backward ? order->Size - 1u - k : k - order->Backward;
}

/* All rects of the operation together, pixel by pixel: a rect may read what
 * another one writes. 0: stopped. */
static int cpu_draw_overlapping(CPU_MEMORY *m, const APPLE_AGX_GDI_JOB *job,
                                const APPLE_AGX_GDI_JOB_OP *op) {
  const APPLE_AGX_GDI_JOB_RECT box = op_box(job, op);
  const APPLE_AGX_GDI_JOB_RECT *rects = &job->Rects[op->FirstRect];
  APPLE_AGX_GDI_CPU_CURSOR *at = m->Cursor;
  const unsigned int bytes = op->Destination.BytesPerPixel;
  CPU_ORDER order[2];
  AXIS axis[2];
  unsigned int i, hit = 0u;
  for (i = 0u; i < 2u; ++i) {
    job_axis(op, &box, i, &axis[i]);
    cpu_order(op, &axis[i], &box, i, &order[i]);
  }
  for (; at->Y < order[1].Size; ++at->Y, at->X = 0u)
    for (; at->X < order[0].Size; ++at->X) {
      const unsigned int x = cpu_ordered(&order[0], at->X);
      const unsigned int y = cpu_ordered(&order[1], at->Y);
      const int left = box.Left + (int)x, top = box.Top + (int)y;
      unsigned char *out;
      int drawn;
      if (cpu_stop(m)) return 0;
      ++m->Work;
      for (i = 0u; i < op->RectCount; ++i) {
        const APPLE_AGX_GDI_JOB_RECT *r = &rects[hit];
        if (left >= r->Left && left < r->Right && top >= r->Top &&
            top < r->Bottom)
          break;
        hit = hit + 1u < op->RectCount ? hit + 1u : 0u;
      }
      m->Work += i;
      if (i == op->RectCount) continue; /* between the rects */
      out = cpu_at(m, APPLE_AGX_GDI_CPU_DESTINATION, op->Destination.Va +
          (unsigned long long)(unsigned int)top * op->Destination.Pitch +
          (unsigned long long)(unsigned int)left * bytes);
      if (!out) at->Combining = 0u; /* left between two parts of a pixel */
      drawn = out ? cpu_pixel(m, op, axis, x, y, out) : CPU_LOST;
      if (drawn == CPU_STOPPED) return 0;
      if (drawn == CPU_LOST) ++at->Lost;
    }
  for (i = 0u; i < op->RectCount; ++i)
    at->Done += (unsigned long long)extent(rects[i].Left, rects[i].Right) *
                extent(rects[i].Top, rects[i].Bottom);
  at->X = at->Y = 0u;
  return 1;
}

int AppleAgxGdiJobDrawCpu(const APPLE_AGX_GDI_JOB *Job,
                          APPLE_AGX_GDI_CPU_MAP Map,
                          APPLE_AGX_GDI_CPU_STOP Stop, void *Opaque,
                          APPLE_AGX_GDI_CPU_CURSOR *At) {
  unsigned int i;
  CPU_MEMORY memory;
  if (!Map || !Stop || !job_valid(Job)) {
    At->Lost = ~0ULL;
    return 1;
  }
  zero_bytes(&memory, sizeof(memory));
  memory.Map = Map;
  memory.Stop = Stop;
  memory.Opaque = Opaque;
  memory.Cursor = At;
  for (i = 0u; i < APPLE_AGX_GDI_CPU_ROLES; ++i) memory.Page[i] = ~0ULL;
  for (; At->Op < Job->OpCount; ++At->Op, At->Rect = 0u) {
    const APPLE_AGX_GDI_JOB_OP *op = &Job->Ops[At->Op];
    if (op_overlaps(Job, op)) {
      if (!cpu_draw_overlapping(&memory, Job, op)) return 0;
      continue;
    }
    for (; At->Rect < op->RectCount; ++At->Rect, At->Y = 0u) {
      const APPLE_AGX_GDI_JOB_RECT *r = &Job->Rects[op->FirstRect + At->Rect];
      const unsigned int width = extent(r->Left, r->Right);
      const unsigned int height = extent(r->Top, r->Bottom);
      const unsigned int bytes = op->Destination.BytesPerPixel;
      AXIS axis[2];
      job_axis(op, r, 0u, &axis[0]);
      job_axis(op, r, 1u, &axis[1]);
      for (; At->Y < height; ++At->Y, At->X = 0u)
        while (At->X < width) {
          const unsigned long long va = op->Destination.Va +
              (unsigned long long)((unsigned int)r->Top + At->Y) *
                  op->Destination.Pitch +
              (unsigned long long)((unsigned int)r->Left + At->X) * bytes;
          unsigned char *out;
          unsigned int x = At->X, end = x + (APPLE_AGX_GDI_CPU_PAGE_BYTES -
              (unsigned int)(va & (APPLE_AGX_GDI_CPU_PAGE_BYTES - 1u))) / bytes;
          int drawn = CPU_DRAWN;
          if (end > width) end = width;
          if (cpu_stop(&memory)) return 0;
          out = cpu_at(&memory, APPLE_AGX_GDI_CPU_DESTINATION, va);
          if (!out) { /* nothing to do in this page */
            At->Combining = 0u; /* it left between two parts of a pixel */
            At->Lost += end - x;
            At->Done += end - x;
            At->X = end;
            continue;
          }
          while (x < end) {
            drawn = cpu_pixel(&memory, op, axis, x, At->Y, out);
            if (drawn == CPU_STOPPED) break;
            if (drawn == CPU_LOST) ++At->Lost;
            out += bytes;
            ++x;
            if (memory.Work >= CPU_STOP_WORK) break; /* asked above */
          }
          memory.Work += x - At->X;
          At->Done += x - At->X;
          At->X = x;
          if (drawn == CPU_STOPPED) return 0;
        }
    }
  }
  return 1;
}

unsigned long long AppleAgxGdiJobCpuRest(const APPLE_AGX_GDI_JOB *Job,
                                         const APPLE_AGX_GDI_CPU_CURSOR *At) {
  unsigned long long pixels = 0ULL;
  unsigned int i;
  if (At->Lost == ~0ULL || !job_valid(Job)) return 0ULL;
  for (i = 0u; i < Job->RectCount; ++i)
    pixels += (unsigned long long)extent(Job->Rects[i].Left, Job->Rects[i].Right) *
              extent(Job->Rects[i].Top, Job->Rects[i].Bottom);
  return pixels > At->Done ? pixels - At->Done : 0ULL;
}

/* ---- The bounce arena ---------------------------------------------------- */

enum { TOUCH_SOURCE, TOUCH_DESTINATION, TOUCH_TABLE, TOUCH_ROLES };
typedef struct {
  unsigned long long Va, SurfaceBytes;       /* of the surface */
  unsigned long long Low, High;              /* the touched bytes */
  unsigned int Pitch, RowBytes, Rows;
  int Write, Read, Whole;                    /* Whole: writes all of it */
} TOUCH;

/* What operation o does to one of its surfaces; 0: nothing. */
static int touch(const APPLE_AGX_GDI_JOB *job, unsigned int o,
                 unsigned int role, TOUCH *t) {
  const APPLE_AGX_GDI_JOB_OP *op = &job->Ops[o];
  const APPLE_AGX_GDI_SURFACE_VIEW *s =
      role == TOUCH_SOURCE ? &op->Source : &op->Destination;
  APPLE_AGX_GDI_JOB_RECT r;
  zero_bytes(t, sizeof(*t));
  if (op->Skip) return 0;
  if (role == TOUCH_TABLE) {
    t->Va = t->Low = op->Table;
    t->SurfaceBytes = t->Pitch = t->RowBytes = APPLE_AGX_GDI_GAMMA_ROW_BYTES;
    t->High = t->Low + t->RowBytes;
    t->Rows = 1u;
    t->Read = 1;
    return op->Table != 0ULL;
  }
  if (role == TOUCH_SOURCE && op->Mapping == APPLE_AGX_GDI_MAP_NONE) return 0;
  r = op_box(job, op);
  if (role == TOUCH_DESTINATION) {
    t->Write = 1;
    switch (op->Kernel) {
    case AppleAgxGdiKernelIdFill: case AppleAgxGdiKernelIdCopy:
    case AppleAgxGdiKernelIdCopy8: case AppleAgxGdiKernelIdStretch:
    case AppleAgxGdiKernelIdCombine:
      t->Whole = op->RectCount == 1u;
      break;
    default: /* mixes with the old pixels, or leaves some */
      t->Read = 1;
      break;
    }
  } else {
    t->Read = 1;
    if (op->Mapping == APPLE_AGX_GDI_MAP_OFFSET) {
      const int x = op->SourceRect.Left - op->DestinationRect.Left;
      const int y = op->SourceRect.Top - op->DestinationRect.Top;
      r.Left += x; r.Right += x; r.Top += y; r.Bottom += y;
    } else {
      r = op->SourceRect;
    }
  }
  t->Va = s->Va;
  t->SurfaceBytes = (unsigned long long)(s->Height - 1u) * s->Pitch +
                    (unsigned long long)s->Width * s->BytesPerPixel;
  t->Pitch = s->Pitch;
  t->Rows = extent(r.Top, r.Bottom);
  t->RowBytes = extent(r.Left, r.Right) * s->BytesPerPixel;
  t->Low = s->Va + (unsigned long long)(unsigned int)r.Top * s->Pitch +
           (unsigned long long)(unsigned int)r.Left * s->BytesPerPixel;
  t->High = t->Low + (unsigned long long)(t->Rows - 1u) * t->Pitch + t->RowBytes;
  return 1;
}

static unsigned long long segment_end(const APPLE_AGX_GDI_BOUNCE_SEGMENT *s) {
  return s->Va + (unsigned long long)(s->Rows - 1u) * s->Pitch + s->RowBytes;
}

/* Make segment s hold segment b too. With one pitch the rows stay rows, else
 * (or when rows would run into each other) it becomes a single long row. */
static int segment_join(APPLE_AGX_GDI_BOUNCE_SEGMENT *s,
                        const APPLE_AGX_GDI_BOUNCE_SEGMENT *b) {
  const APPLE_AGX_GDI_BOUNCE_SEGMENT *const both[2] = {s, b};
  const unsigned int pitch = s->Pitch;
  const unsigned long long low = s->Va < b->Va ? s->Va : b->Va;
  const unsigned long long end =
      segment_end(s) > segment_end(b) ? segment_end(s) : segment_end(b);
  unsigned int i, left = 0u, right = 0u, bottom = 0u;
  if (end - low > APPLE_AGX_GDI_BOUNCE_BYTES) return 0;
  if (pitch == b->Pitch) {
    /* A block whose row seems to wrap starts left of the first one's column. */
    for (i = 0u; i < 2u; ++i) {
      const unsigned int column = (unsigned int)((both[i]->Va - low) % pitch);
      if (column + both[i]->RowBytes > pitch && pitch - column > left)
        left = pitch - column;
    }
    for (i = 0u; i < 2u; ++i) {
      const unsigned long long from = both[i]->Va - (low - left);
      const unsigned int r = (unsigned int)(from % pitch) + both[i]->RowBytes;
      const unsigned int l = (unsigned int)(from / pitch) + both[i]->Rows;
      if (r > right) right = r;
      if (l > bottom) bottom = l;
    }
    if (right <= pitch) {
      s->Va = low - left;
      s->RowBytes = right;
      s->Rows = bottom;
      return 1;
    }
  }
  s->Va = low;
  s->Pitch = s->RowBytes = (unsigned int)(end - low);
  s->Rows = 1u;
  return 1;
}

static int segment_add(APPLE_AGX_GDI_BOUNCE *plan, const TOUCH *t) {
  APPLE_AGX_GDI_BOUNCE_SEGMENT s;
  unsigned int k;
  int joined = 0;
  zero_bytes(&s, sizeof(s));
  s.Va = t->Low;
  s.Pitch = t->Pitch;
  s.RowBytes = t->RowBytes;
  s.Rows = t->Rows;
  if (t->High - t->Low > APPLE_AGX_GDI_BOUNCE_BYTES) return 0;
again:
  /* Take in every segment it touches; that may make it touch others. */
  for (k = 0u; k < plan->Count;) {
    const APPLE_AGX_GDI_BOUNCE_SEGMENT *b = &plan->Segments[k];
    if (s.Va >= segment_end(b) || b->Va >= segment_end(&s)) {
      ++k;
      continue;
    }
    if (!segment_join(&s, b)) return 0;
    plan->Segments[k] = plan->Segments[--plan->Count];
    k = 0u;
  }
  /* A job of many small pieces (lines of text): from the middle of the table
   * on, a piece goes with the nearest one inside the same surface, whose bytes
   * between them are there to be copied. The rest is for other surfaces. */
  if (!joined && plan->Count >= APPLE_AGX_GDI_BOUNCE_MAX_SEGMENTS / 2u) {
    unsigned long long best = ~0ULL;
    unsigned int near = plan->Count;
    for (k = 0u; k < plan->Count; ++k) {
      const APPLE_AGX_GDI_BOUNCE_SEGMENT *b = &plan->Segments[k];
      const unsigned long long gap = b->Va >= s.Va
          ? b->Va - segment_end(&s) : s.Va - segment_end(b);
      if (b->Va < t->Va || segment_end(b) > t->Va + t->SurfaceBytes ||
          gap >= best)
        continue;
      best = gap;
      near = k;
    }
    if (near != plan->Count) {
      if (!segment_join(&s, &plan->Segments[near])) return 0;
      plan->Segments[near] = plan->Segments[--plan->Count];
      joined = 1;
      goto again;
    }
  }
  if (plan->Count == APPLE_AGX_GDI_BOUNCE_MAX_SEGMENTS) return 0;
  plan->Segments[plan->Count++] = s;
  return 1;
}

static APPLE_AGX_GDI_BOUNCE_SEGMENT *segment_of(APPLE_AGX_GDI_BOUNCE *plan,
                                                const TOUCH *t) {
  unsigned int i;
  for (i = 0u; i < plan->Count; ++i)
    if (t->Low < segment_end(&plan->Segments[i]) &&
        plan->Segments[i].Va < t->High)
      return &plan->Segments[i];
  return 0;
}

/* Every byte of the touch is one that the segment copies. */
static int segment_holds(const APPLE_AGX_GDI_BOUNCE_SEGMENT *s, const TOUCH *t) {
  const unsigned long long from = t->Low - s->Va;
  if (t->Low < s->Va || t->High > segment_end(s)) return 0;
  return s->Rows == 1u || (t->Rows == 1u || t->Pitch == s->Pitch
      ? from % s->Pitch + t->RowBytes <= s->RowBytes : 0);
}

/* What a copy costs, in bytes: those it moves, and the mapping of the surface
 * pages (256 KiB at a time), taken as 16 KiB. */
#ifndef BOUNCE_MAP_COST
#define BOUNCE_MAP_COST 0x4000ULL
#endif
static unsigned long long copy_cost(const APPLE_AGX_GDI_BOUNCE_SEGMENT *s) {
  return (unsigned long long)s->Rows * s->RowBytes +
         BOUNCE_MAP_COST * (1ULL + (segment_end(s) - s->Va) / 0x40000ULL);
}

/* Rect r of a 1:1 operation, in its source. */
static void source_rect(const APPLE_AGX_GDI_JOB *job,
                        const APPLE_AGX_GDI_JOB_OP *op, unsigned int r,
                        APPLE_AGX_GDI_BOUNCE_SEGMENT *s) {
  const APPLE_AGX_GDI_JOB_RECT *d = &job->Rects[op->FirstRect + r];
  const int x = d->Left + op->SourceRect.Left - op->DestinationRect.Left;
  const int y = d->Top + op->SourceRect.Top - op->DestinationRect.Top;
  s->Va = op->Source.Va + (unsigned long long)(unsigned int)y * op->Source.Pitch +
          (unsigned long long)(unsigned int)x * op->Source.BytesPerPixel;
  s->Pitch = op->Source.Pitch;
  s->RowBytes = extent(d->Left, d->Right) * op->Source.BytesPerPixel;
  s->Rows = extent(d->Top, d->Bottom);
}

int AppleAgxGdiBounceNext(const APPLE_AGX_GDI_JOB *Job,
                          const APPLE_AGX_GDI_BOUNCE *Plan, int Out,
                          APPLE_AGX_GDI_BOUNCE_CURSOR *At,
                          APPLE_AGX_GDI_BOUNCE_SEGMENT *Piece) {
  while (At->Step < Plan->Count) {
    const APPLE_AGX_GDI_BOUNCE_SEGMENT *s = &Plan->Segments[At->Step++];
    if (Out ? !s->Out : s->In != APPLE_AGX_GDI_BOUNCE_WHOLE) continue;
    *Piece = *s;
    return 1;
  }
  if (Out) return 0;
  for (;; ++At->Step, At->Rect = At->Rects = 0u) {
    const unsigned int o = (At->Step - Plan->Count) / TOUCH_ROLES;
    const unsigned int role = (At->Step - Plan->Count) % TOUCH_ROLES;
    const APPLE_AGX_GDI_JOB_OP *op;
    unsigned int i;
    if (o >= Job->OpCount) return 0;
    op = &Job->Ops[o];
    zero_bytes(Piece, sizeof(*Piece));
    if (!At->Rects) { /* the box around the rects, or each rect */
      TOUCH t;
      if (!touch(Job, o, role, &t) || !t.Read) continue;
      Piece->Va = t.Low;
      Piece->Pitch = t.Pitch;
      Piece->RowBytes = t.RowBytes;
      Piece->Rows = t.Rows;
      At->Rects = 1u;
      if (role == TOUCH_SOURCE && op->Mapping == APPLE_AGX_GDI_MAP_OFFSET &&
          op->RectCount > 1u) {
        const unsigned long long box = copy_cost(Piece);
        unsigned long long rects = 0ULL;
        APPLE_AGX_GDI_BOUNCE_SEGMENT r;
        zero_bytes(&r, sizeof(r));
        for (i = 0u; i < op->RectCount && rects < box; ++i) {
          source_rect(Job, op, i, &r);
          rects += copy_cost(&r);
        }
        if (rects < box) At->Rects = op->RectCount;
      }
    }
    if (At->Rect == At->Rects) continue;
    if (At->Rects > 1u) source_rect(Job, op, At->Rect, Piece);
    ++At->Rect;
    for (i = 0u; i < Plan->Count; ++i) {
      const APPLE_AGX_GDI_BOUNCE_SEGMENT *s = &Plan->Segments[i];
      if (s->In != APPLE_AGX_GDI_BOUNCE_PIECES || Piece->Va < s->Va ||
          Piece->Va >= segment_end(s))
        continue;
      Piece->Offset = s->Offset + (unsigned int)(Piece->Va - s->Va);
      Piece->In = APPLE_AGX_GDI_BOUNCE_PIECES;
      return 1;
    }
    /* The GPU reaches it, or its segment is copied whole; so for all rects of
     * this operation: one segment holds the box around them. */
  }
}

/* Piece by piece, unless the whole segment costs no more. */
static void choose_pieces(const APPLE_AGX_GDI_JOB *job,
                          APPLE_AGX_GDI_BOUNCE *plan) {
  unsigned long long cost[APPLE_AGX_GDI_BOUNCE_MAX_SEGMENTS];
  APPLE_AGX_GDI_BOUNCE_CURSOR at;
  APPLE_AGX_GDI_BOUNCE_SEGMENT piece;
  unsigned int i, any = 0u;
  zero_bytes(cost, sizeof(cost));
  zero_bytes(&at, sizeof(at));
  for (i = 0u; i < plan->Count; ++i)
    if (!plan->Segments[i].Out) {
      plan->Segments[i].In = APPLE_AGX_GDI_BOUNCE_PIECES;
      any = 1u;
    }
  if (!any) return;
  at.Step = plan->Count; /* only the pieces */
  while (AppleAgxGdiBounceNext(job, plan, 0, &at, &piece))
    for (i = 0u; i < plan->Count; ++i)
      if (piece.Va >= plan->Segments[i].Va &&
          piece.Va < segment_end(&plan->Segments[i]))
        cost[i] += copy_cost(&piece);
  for (i = 0u; i < plan->Count; ++i)
    if (!plan->Segments[i].Out && cost[i] >= copy_cost(&plan->Segments[i]))
      plan->Segments[i].In = APPLE_AGX_GDI_BOUNCE_WHOLE;
}

int AppleAgxGdiBouncePlan(const APPLE_AGX_GDI_JOB *Job,
                          APPLE_AGX_GDI_REACH Reach, void *Opaque,
                          APPLE_AGX_GDI_BOUNCE *Plan) {
  unsigned int o, role, i;
  unsigned long long at = 0ULL;
  int grown = 1;
  TOUCH t;
  if (!Plan) return 0;
  zero_bytes(Plan, sizeof(*Plan));
  if (!Reach || !job_valid(Job)) return 0;
  for (o = 0u; o < Job->OpCount; ++o)
    for (role = 0u; role < TOUCH_ROLES; ++role)
      if (touch(Job, o, role, &t) &&
          !Reach(Opaque, t.Va, t.SurfaceBytes, t.Write) &&
          !segment_add(Plan, &t))
        goto refuse;
  if (!Plan->Count) return 0;
  /* What overlaps a segment lives there too: one copy of every byte. Each
   * round but the last makes a segment larger, up to the arena's size. */
  while (grown) {
    grown = 0;
    for (o = 0u; o < Job->OpCount; ++o)
      for (role = 0u; role < TOUCH_ROLES; ++role) {
        const APPLE_AGX_GDI_BOUNCE_SEGMENT *s;
        if (!touch(Job, o, role, &t) || !(s = segment_of(Plan, &t)) ||
            segment_holds(s, &t))
          continue;
        if (!segment_add(Plan, &t)) goto refuse;
        grown = 1;
      }
  }
  for (o = 0u; o < Job->OpCount; ++o)
    for (role = 0u; role < TOUCH_ROLES; ++role) {
      APPLE_AGX_GDI_BOUNCE_SEGMENT *s;
      if (!touch(Job, o, role, &t) || !(s = segment_of(Plan, &t))) continue;
      if (t.Read) s->In = 1u;
      if (t.Write) s->Out = Plan->Out = 1u;
    }
  for (i = 0u; i < Plan->Count; ++i) {
    APPLE_AGX_GDI_BOUNCE_SEGMENT *s = &Plan->Segments[i];
    int whole = 0;
    at += (s->Va - at) & 0xfffULL;
    s->Offset = (unsigned int)at;
    at += segment_end(s) - s->Va;
    if (at > APPLE_AGX_GDI_BOUNCE_BYTES) goto refuse;
    /* Pixels between the written ones go back as they came. */
    for (o = 0u; o < Job->OpCount && !whole; ++o)
      whole = touch(Job, o, TOUCH_DESTINATION, &t) && t.Whole &&
              t.Low == s->Va && t.RowBytes == s->RowBytes && t.Rows == s->Rows &&
              (t.Rows == 1u || t.Pitch == s->Pitch);
    if (!whole) s->In = 1u;
  }
  Plan->Bytes = (unsigned int)at;
  choose_pieces(Job, Plan);
  return 1;
refuse:
  zero_bytes(Plan, sizeof(*Plan));
  return 0;
}

void AppleAgxGdiBounceMove(APPLE_AGX_GDI_JOB *Job,
                           const APPLE_AGX_GDI_BOUNCE *Plan,
                           unsigned long long ArenaVa, int Back) {
  unsigned int o, role, i;
  TOUCH t;
  for (o = 0u; o < Job->OpCount; ++o)
    for (role = 0u; role < TOUCH_ROLES; ++role) {
      APPLE_AGX_GDI_JOB_OP *op = &Job->Ops[o];
      unsigned long long *va = role == TOUCH_SOURCE ? &op->Source.Va :
          role == TOUCH_DESTINATION ? &op->Destination.Va : &op->Table;
      if (!touch(Job, o, role, &t)) continue;
      for (i = 0u; i < Plan->Count; ++i) {
        const APPLE_AGX_GDI_BOUNCE_SEGMENT *s = &Plan->Segments[i];
        const unsigned long long arena = ArenaVa + s->Offset;
        const unsigned long long from = Back ? arena : s->Va;
        if (t.Low < from || t.High > from + (segment_end(s) - s->Va)) continue;
        *va += (Back ? s->Va : arena) - from;
        break;
      }
    }
}

int AppleAgxGdiJobReached(const APPLE_AGX_GDI_JOB *Job,
                          APPLE_AGX_GDI_REACH Reach, void *Opaque,
                          unsigned long long Va, unsigned long long Bytes) {
  unsigned int o, role;
  TOUCH t;
  if (!Reach || !job_valid(Job)) return 0;
  for (o = 0u; o < Job->OpCount; ++o)
    for (role = 0u; role < TOUCH_ROLES; ++role)
      if (touch(Job, o, role, &t) &&
          !(t.Low >= Va && t.High <= Va + Bytes) &&
          !Reach(Opaque, t.Va, t.SurfaceBytes, t.Write))
        return 0;
  return 1;
}
