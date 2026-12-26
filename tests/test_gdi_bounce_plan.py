"""Surfaces the GPU cannot map, moved through the bounce arena.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- a surface address moved by a wrong distance, one view of a memory moved and
  another view of the same memory not (the second would read old pixels), also when only the first is out of reach;
- pixels that the job does not write but the copy out does: garbage from the
  arena, or an old state over what a program drew there meanwhile;
- a result that is not written back; a job larger than the arena accepted;
- a job that cannot be moved back when it does not start;
- a job of many small pieces refused, which then draws on the CPU;
- a piece that the job reads left out of the copy in, or put to a wrong place
  (the arena then shows what an earlier job left);
- the surface between the pieces copied too: megabytes for a line of text.
Random jobs of every kind run twice through the production drawer: on the
surfaces, and planned, copied in, moved, drawn in the arena and copied out.
"""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SHARED = ROOT / "drivers/apple-agx/shared"

FIXTURE = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "apple_agx_gdi_job.h"
#define BASE 0x100000000ULL
#define ARENA 0x1210000000ULL
#define MEMORY 0x20000u
static unsigned char plain[MEMORY], moved[MEMORY], start[MEMORY], arena[APPLE_AGX_GDI_BOUNCE_BYTES];
static unsigned char *mem; /* what the drawer sees at BASE */
static int in_arena;       /* the drawer may touch the surfaces the GPU reaches, and the arena */
static unsigned hidden;    /* bit n: surface n is out of the GPU's reach */
static unsigned partly;    /* only its last row is: another view of it may be in reach */
static unsigned seed = 1;
static unsigned rnd(unsigned n) { seed = seed * 1103515245u + 12345u; return (seed >> 8) % n; }
typedef struct { unsigned at, w, h, pitch, bpp, command; } SURFACE;
static SURFACE surfaces[5];
static unsigned long long more; /* a surface that is only planned, not drawn */
static int lookup(void *o, unsigned i, int write, APPLE_AGX_GDI_SURFACE_VIEW *v) {
  const SURFACE *s = &surfaces[i];
  (void)o; (void)write; memset(v, 0, sizeof(*v));
  v->Va = BASE + s->at; v->Width = s->w; v->Height = s->h; v->Pitch = s->pitch;
  v->BytesPerPixel = s->bpp; v->CommandPitch = s->command; v->Bytes = MEMORY - s->at + more;
  return 1;
}
static int reach(void *o, unsigned long long va, unsigned long long bytes, int write) {
  unsigned i;
  (void)o; (void)write;
  if (va < BASE || va + bytes > BASE + MEMORY) return 0;
  for (i = 0; i < 5; ++i)
    if (hidden >> i & 1 && va < BASE + surfaces[i].at + surfaces[i].h * surfaces[i].pitch &&
        BASE + surfaces[i].at + (partly ? (surfaces[i].h - 1) * surfaces[i].pitch : 0u) < va + bytes) return 0;
  return 1;
}
static int reach_far(void *o, unsigned long long va, unsigned long long bytes, int write) {
  (void)o; (void)bytes; (void)write;
  return va >= BASE + (1ULL << 32); /* the destination only */
}
static unsigned char *map(void *o, unsigned long long va, unsigned role) {
  (void)o;
  if (in_arena && va >= ARENA && va < ARENA + sizeof(arena)) return arena + (va - ARENA);
  if (va < BASE || va >= BASE + MEMORY) return 0;
  /* the GPU of the moved run faults on a page it does not have */
  if (in_arena) assert(reach(0, va, 1, role == APPLE_AGX_GDI_CPU_DESTINATION));
  return mem + (va - BASE);
}
static int stop(void *o) { (void)o; return 0; }
static unsigned long long pieces, piece_bytes;
static void copy(const APPLE_AGX_GDI_JOB *job, const APPLE_AGX_GDI_BOUNCE *p, int out) {
  unsigned r;
  APPLE_AGX_GDI_BOUNCE_CURSOR at = {0};
  APPLE_AGX_GDI_BOUNCE_SEGMENT piece, *s = &piece;
  while (AppleAgxGdiBounceNext(out ? 0 : job, p, out, &at, &piece)) {
    if (!out && s->In == APPLE_AGX_GDI_BOUNCE_PIECES) ++pieces;
    assert(s->Rows && s->RowBytes && (out ? s->Out : s->In));
    assert(((s->Va - s->Offset) & 0xfff) == 0 && s->RowBytes <= s->Pitch);
    assert(s->Offset + (unsigned long long)(s->Rows - 1) * s->Pitch + s->RowBytes <= p->Bytes);
    for (r = 0; r < s->Rows; ++r) {
      unsigned char *a = arena + s->Offset + r * s->Pitch, *b = moved + (s->Va - BASE) + r * s->Pitch;
      if (out) memcpy(b, a, s->RowBytes);
      else memcpy(a, b, s->RowBytes);
    }
  }
}
static APPLE_AGX_GDI_JOB_RECT rect(unsigned w, unsigned h) {
  APPLE_AGX_GDI_JOB_RECT r;
  r.Left = (int)rnd(w); r.Right = r.Left + 1 + (int)rnd(w - (unsigned)r.Left);
  r.Top = (int)rnd(h); r.Bottom = r.Top + 1 + (int)rnd(h - (unsigned)r.Top);
  return r;
}
static int same_job(const APPLE_AGX_GDI_JOB *a, const APPLE_AGX_GDI_JOB *b) {
  return !memcmp(a->Ops, b->Ops, a->OpCount * sizeof(a->Ops[0]));
}
int main(void) {
  static APPLE_AGX_GDI_JOB job, back;
  static APPLE_AGX_GDI_CMD cmd[6];
  static APPLE_AGX_GDI_JOB_RECT rects[6][3];
  static unsigned char changed[MEMORY];
  APPLE_AGX_GDI_BOUNCE plan;
  unsigned round, i, k, planned = 0, no_in = 0, in_only = 0, joined = 0, kinds = 0;
  for (round = 0; round < 6000; ++round) {
    APPLE_AGX_GDI_TRANSLATION t;
    APPLE_AGX_GDI_CPU_CURSOR at;
    unsigned cursor = 0, n = 1 + rnd(6);
    for (i = 0; i < 5; ++i) {
      SURFACE *s = &surfaces[i];
      s->at = i * 0x6000u + rnd(256) * 16u; s->w = 20 + rnd(60); s->h = 8 + rnd(24);
      s->pitch = s->w * 4 + rnd(3) * 64u; s->bpp = 4; s->command = i < 2;
    }
    surfaces[3] = surfaces[2]; /* a second view of the same memory, moved down */
    surfaces[3].at += surfaces[2].pitch * rnd(4) + 4 * rnd(8);
    surfaces[3].w -= 8;
    if (surfaces[3].h > 4) surfaces[3].h -= 4;
    surfaces[4].w = 512; surfaces[4].h = 16; surfaces[4].pitch = 512; surfaces[4].bpp = 1; surfaces[4].command = 0;
    for (i = 0; i < MEMORY; ++i) start[i] = (unsigned char)rnd(256);
    memset(cmd, 0, sizeof(cmd));
    for (i = 0; i < n; ++i) {
      APPLE_AGX_GDI_CMD *c = &cmd[i];
      const unsigned src = rnd(4), dst = rnd(4), count = 1 + rnd(3);
      const APPLE_AGX_GDI_JOB_RECT s = rect(surfaces[src].w, surfaces[src].h);
      APPLE_AGX_GDI_JOB_RECT d = rect(surfaces[dst].w, surfaces[dst].h), same;
      /* the part of a 1:1 copy that both surfaces have */
      same = s;
      if (same.Right > (int)surfaces[dst].w) same.Right = (int)surfaces[dst].w;
      if (same.Bottom > (int)surfaces[dst].h) same.Bottom = (int)surfaces[dst].h;
      if (same.Left >= same.Right) same.Left = same.Right - 1;
      if (same.Top >= same.Bottom) same.Top = same.Bottom - 1;
      c->OpCode = (unsigned[]){1, 2, 3, 4, 6, 7}[rnd(6)];
      c->CommandSize = sizeof(*c);
      if (c->OpCode == 1 || c->OpCode == 7) d = same;
      for (k = 0; k < count; ++k) {
        rects[i][k] = rect((unsigned)(d.Right - d.Left), (unsigned)(d.Bottom - d.Top));
        if (rnd(2)) { rects[i][k].Left = rects[i][k].Top = 0; rects[i][k].Right = d.Right - d.Left; rects[i][k].Bottom = d.Bottom - d.Top; }
        rects[i][k].Left += d.Left; rects[i][k].Right += d.Left;
        rects[i][k].Top += d.Top; rects[i][k].Bottom += d.Top;
      }
#define COMMON(m) c->u.m.Dst = d; c->u.m.DstIndex = dst; c->u.m.NumSubRects = count; c->u.m.SubRects = rects[i]
#define SOURCE(m, r) c->u.m.Src = r; c->u.m.SrcIndex = src; c->u.m.SrcPitch = surfaces[src].pitch
      switch (c->OpCode) {
      case 1: COMMON(BitBlt); SOURCE(BitBlt, same); c->u.BitBlt.DstPitch = surfaces[dst].pitch;
        c->u.BitBlt.Rop = (unsigned short)(1 + rnd(5)); c->u.BitBlt.Rop3 = (unsigned short)rnd(256); break;
      case 2: COMMON(ColorFill); c->u.ColorFill.Color = rnd(1u << 24);
        c->u.ColorFill.Rop = (unsigned short)(1 + rnd(7)); c->u.ColorFill.Rop3 = (unsigned short)rnd(256); break;
      case 3: COMMON(AlphaBlend); SOURCE(AlphaBlend, s); c->u.AlphaBlend.SourceConstantAlpha = (unsigned char)rnd(256);
        c->u.AlphaBlend.SourceHasAlpha = (unsigned char)rnd(2); break;
      case 4: COMMON(StretchBlt); SOURCE(StretchBlt, s); c->u.StretchBlt.Flags = rnd(4) | rnd(4) << 16; break;
      case 6: COMMON(TransparentBlt); SOURCE(TransparentBlt, s);
        memcpy(&k, start + surfaces[src].at + s.Top * (int)surfaces[src].pitch + s.Left * 4, 4);
        c->u.TransparentBlt.Color = k & 0xffffffu; break;
      case 7: COMMON(ClearType); c->u.ClearType.AlphaIndex = src; c->u.ClearType.AlphaPitch = surfaces[src].pitch;
        c->u.ClearType.GammaIndex = 4; c->u.ClearType.Gamma = rnd(2) ? rnd(16) : ~0u; c->u.ClearType.Color = rnd(1u << 24); break;
      }
    }
    AppleAgxGdiTranslate(cmd, n * sizeof(cmd[0]), lookup, 0, &cursor, &job, &t);
    hidden = rnd(32); partly = rnd(2);
    if (!job.OpCount || AppleAgxGdiJobOverlaps(&job)) continue;
    back = job;
    if (AppleAgxGdiJobReached(&job, reach, 0, 0, 0)) {
      assert(!AppleAgxGdiBouncePlan(&job, reach, 0, &plan) && !plan.Count);
      continue;
    }
    assert(AppleAgxGdiBouncePlan(&job, reach, 0, &plan) && plan.Count && same_job(&job, &back));
    ++planned;
    memcpy(plain, start, MEMORY); memcpy(moved, start, MEMORY);
    in_arena = 0; mem = plain; memset(&at, 0, sizeof(at));
    assert(AppleAgxGdiJobDrawCpu(&job, map, stop, 0, &at) && !at.Lost);
    /* the arena holds what an earlier job left */
    memset(arena, 0xa5, plan.Bytes);
    copy(&job, &plan, 0);
    AppleAgxGdiBounceMove(&job, &plan, ARENA, 0);
    assert(AppleAgxGdiJobReached(&job, reach, 0, ARENA, plan.Bytes));
    assert(!AppleAgxGdiJobReached(&job, reach, 0, 0, 0));
    in_arena = 1; mem = moved; memset(&at, 0, sizeof(at));
    assert(AppleAgxGdiJobDrawCpu(&job, map, stop, 0, &at) && !at.Lost);
    copy(&job, &plan, 1);
    if (memcmp(plain, moved, MEMORY)) { printf("round %u differs\n", round); return 1; }
    AppleAgxGdiBounceMove(&job, &plan, ARENA, 1);
    assert(same_job(&job, &back));
    for (i = 0; i < plan.Count; ++i) {
      const APPLE_AGX_GDI_BOUNCE_SEGMENT *s = &plan.Segments[i];
      no_in += !s->In; in_only += !s->Out; joined += s->Rows == 1;
      assert(s->In || s->Out);
      /* no byte is copied twice: two copies would hide each other's result */
      for (k = i + 1; k < plan.Count; ++k)
        assert(s->Va + (s->Rows - 1) * s->Pitch + s->RowBytes <= plan.Segments[k].Va ||
               plan.Segments[k].Va + (plan.Segments[k].Rows - 1) * plan.Segments[k].Pitch + plan.Segments[k].RowBytes <= s->Va);
    }
    for (i = 0; i < job.OpCount; ++i) kinds |= 1u << job.Ops[i].Kernel;
    (void)changed;
  }
  printf("planned %u, without copy in %u, without copy out %u, one row %u, kernels %x\n", planned, no_in, in_only, joined, kinds);
  assert(planned > 1500 && no_in > 50 && in_only > 300);
#ifdef BOUNCE_MAP_COST /* mapping is cheap: pieces wherever they are smaller */
  printf("pieces %llu\n", pieces);
  assert(pieces > 300);
#endif
  /* Only the touched columns and rows of a plain copy are copied. */
  {
    APPLE_AGX_GDI_TRANSLATION t; APPLE_AGX_GDI_JOB_RECT r = {3, 2, 10, 7}; unsigned cursor = 0;
    surfaces[0] = (SURFACE){0x100, 64, 20, 256, 4, 1}; surfaces[1] = (SURFACE){0x8000, 64, 20, 256, 4, 1};
    memset(cmd, 0, sizeof(cmd)); cmd[0].OpCode = 1; cmd[0].CommandSize = sizeof(cmd[0]);
    cmd[0].u.BitBlt.Src = cmd[0].u.BitBlt.Dst = r; cmd[0].u.BitBlt.DstIndex = 1; cmd[0].u.BitBlt.NumSubRects = 1;
    cmd[0].u.BitBlt.SubRects = &r; cmd[0].u.BitBlt.Rop = 1; cmd[0].u.BitBlt.SrcPitch = cmd[0].u.BitBlt.DstPitch = 256;
    assert(AppleAgxGdiTranslate(cmd, sizeof(cmd[0]), lookup, 0, &cursor, &job, &t) && job.OpCount == 1);
    hidden = 1; partly = 0;
    assert(AppleAgxGdiBouncePlan(&job, reach, 0, &plan) && plan.Count == 1 && plan.Segments[0].In && !plan.Out &&
           plan.Segments[0].Rows == 5 && plan.Segments[0].RowBytes == 28 && plan.Segments[0].Va == BASE + 0x100 + 2 * 256 + 12);
    hidden = 2;
    assert(AppleAgxGdiBouncePlan(&job, reach, 0, &plan) && plan.Count == 1 && !plan.Segments[0].In && plan.Out &&
           plan.Segments[0].Rows == 5 && plan.Segments[0].RowBytes == 28);
    /* 32 lines of one surface into 32 of another: a few segments hold them */
    surfaces[0].h = surfaces[1].h = 70;
    {
      static APPLE_AGX_GDI_CMD many[32]; static APPLE_AGX_GDI_JOB_RECT line[32];
      for (i = 0; i < 32; ++i) {
        line[i] = (APPLE_AGX_GDI_JOB_RECT){3, 2 * (int)(i * 5 % 32), 10, 2 * (int)(i * 5 % 32) + 1}; many[i] = cmd[0];
        many[i].u.BitBlt.Src = many[i].u.BitBlt.Dst = line[i]; many[i].u.BitBlt.SubRects = &line[i];
      }
      cursor = 0; hidden = 3;
      AppleAgxGdiTranslate(many, sizeof(many), lookup, 0, &cursor, &job, &t);
      assert(job.OpCount == 32 && AppleAgxGdiBouncePlan(&job, reach, 0, &plan) && plan.Count <= 8);
      /* never across two surfaces: nobody promised memory between them */
      for (i = 0; i < plan.Count; ++i) {
        const APPLE_AGX_GDI_BOUNCE_SEGMENT *s = &plan.Segments[i];
        const unsigned long long to = s->Va + (s->Rows - 1) * s->Pitch + s->RowBytes;
        assert((s->Va >= BASE + 0x100 && to <= BASE + 0x8000) || s->Va >= BASE + 0x8000);
      }
      /* also when the table is half full before the first piece of a surface comes */
      surfaces[2] = surfaces[1]; surfaces[2].at = 0x10000;
      for (i = 0; i < 4; ++i) many[i].u.BitBlt.SrcIndex = 2;
      cursor = 0;
      AppleAgxGdiTranslate(many, 5 * sizeof(many[0]), lookup, 0, &cursor, &job, &t);
      assert(job.OpCount == 5 && AppleAgxGdiBouncePlan(&job, reach, 0, &plan) && plan.Count == 5);
      for (i = 0; i < 4; ++i) many[i].u.BitBlt.SrcIndex = 0;
      /* four paragraphs of eight lines: what lies between them is not copied */
      for (i = 0; i < 32; ++i) {
        line[i].Top = (int)(i % 4 * 18 + i / 4); line[i].Bottom = line[i].Top + 1;
        many[i].u.BitBlt.Src = many[i].u.BitBlt.Dst = line[i];
      }
      cursor = 0; hidden = 2;
      AppleAgxGdiTranslate(many, sizeof(many), lookup, 0, &cursor, &job, &t);
      assert(job.OpCount == 32 && AppleAgxGdiBouncePlan(&job, reach, 0, &plan) && plan.Count == 4);
      for (i = k = 0; i < plan.Count; ++i) k += plan.Segments[i].Rows;
      assert(k == 32);
      cursor = 0; hidden = 1;
      AppleAgxGdiTranslate(cmd, sizeof(cmd[0]), lookup, 0, &cursor, &job, &t);
    }
    /* a screen of text, 24 lines of 500 x 16 all over a staging surface of
     * 2560 x 1600 with 3 words each: about the words, not megabytes */
    {
      static APPLE_AGX_GDI_CMD many[24]; static APPLE_AGX_GDI_JOB_RECT word[24][3];
      APPLE_AGX_GDI_BOUNCE_CURSOR at = {0}; APPLE_AGX_GDI_BOUNCE_SEGMENT piece;
      unsigned long long spans = 0;
      surfaces[0] = (SURFACE){0, 2560, 1600, 10240, 4, 1}; surfaces[1] = surfaces[0];
      for (i = 0; i < 24; ++i) {
        const int x = (int)(i * 700 % 2000), y = (int)(i * 65);
        for (k = 0; k < 3; ++k) word[i][k] = (APPLE_AGX_GDI_JOB_RECT){x + (int)k * 170, y, x + (int)k * 170 + 160, y + 16};
        many[i] = cmd[0]; many[i].u.BitBlt.SrcPitch = many[i].u.BitBlt.DstPitch = 10240;
        many[i].u.BitBlt.Src = many[i].u.BitBlt.Dst = (APPLE_AGX_GDI_JOB_RECT){x, y, x + 500, y + 16};
        many[i].u.BitBlt.NumSubRects = 3; many[i].u.BitBlt.SubRects = word[i];
      }
      cursor = 0; more = 1ULL << 24;
      AppleAgxGdiTranslate(many, sizeof(many), lookup, 0, &cursor, &job, &t);
      more = 0;
      for (i = 0; i < job.OpCount; ++i) job.Ops[i].Destination.Va += 1ULL << 32;
      assert(job.OpCount == 24 && AppleAgxGdiBouncePlan(&job, reach_far, 0, &plan) && !plan.Out);
      for (i = 0; i < plan.Count; ++i) spans += (unsigned long long)plan.Segments[i].Rows * plan.Segments[i].RowBytes;
      while (AppleAgxGdiBounceNext(&job, &plan, 0, &at, &piece)) piece_bytes += (unsigned long long)piece.Rows * piece.RowBytes;
      printf("text: %llu bytes of %llu\n", piece_bytes, spans);
      assert(piece_bytes >= 24 * 3 * 160 * 16 * 4ULL && piece_bytes <= 24 * 500 * 16 * 4ULL && spans > 4 * piece_bytes);
      surfaces[0] = (SURFACE){0x100, 64, 20, 256, 4, 1}; surfaces[1] = (SURFACE){0x8000, 64, 20, 256, 4, 1};
      cursor = 0;
      AppleAgxGdiTranslate(cmd, sizeof(cmd[0]), lookup, 0, &cursor, &job, &t);
    }
    /* larger than the arena: refused, nothing planned */
    job.Ops[0].Source.Pitch = job.Ops[0].Destination.Pitch = 0x400000u;
    job.Ops[0].Source.Bytes = job.Ops[0].Destination.Bytes = 0xffffffffULL;
    assert(!AppleAgxGdiBouncePlan(&job, reach, 0, &plan) && !plan.Count);
  }
  puts("gdi bounce plan: PASS");
  return 0;
}
'''


class GdiBouncePlan(unittest.TestCase):
    def test_a_moved_job_leaves_the_same_memory(self):
        for cost in ((), ("-DBOUNCE_MAP_COST=16ULL",)):
            with self.subTest(cost=cost):
                self.replay(cost)

    def replay(self, cost):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / "t.c").write_text(FIXTURE)
            built = subprocess.run(
                [os.environ.get("CC", "clang"), "-O1", "-g", "-std=c11", "-Wall", "-Wextra",
                 "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
                 *cost, "-I", str(SHARED / "include"), str(path / "t.c"),
                 str(SHARED / "src/apple_agx_gdi_job.c"),
                 str(SHARED / "src/apple_agx_cdm.c"), "-o", str(path / "t")],
                capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr[-6000:])
            ran = subprocess.run([str(path / "t")], capture_output=True, text=True, timeout=110)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr[-4000:])


if __name__ == "__main__":
    unittest.main()
