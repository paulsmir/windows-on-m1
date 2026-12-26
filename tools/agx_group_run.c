/* Runs one workgroup of two compiled AGX compute kernels on the host and compares what they load from and write
 * to device memory. Input: the tables of
 * agx_group_run.py. See there for what is and is not modelled.
 * agx_group_run A.table B.table FIRST_SEED SEEDS STEPS [hits] */
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef SIMDGROUPS
#define SIMDGROUPS 4 /* of 32 lanes */
#endif
enum { LANES = 32, GROUPS = SIMDGROUPS, MAXI = 4096, SLOTS = 1 << 16, TRACE = 256 };
#define OPS(X) X(wait) X(stop) X(barrier) X(jnone) X(jany) X(pop) X(ificmp) X(iffcmp) X(whicmp) X(whfcmp) X(elsex) X(sload) \
   X(sstore) X(dload) X(dstore) X(atomic) X(sr) X(movi) X(iadd) X(isub) X(imadd) X(bfi) X(bfeil) X(mov) X(and) X(or) \
   X(andn) X(popcount) X(ffs) X(icmpsel) X(fcmpsel) X(fadd) X(fmul) X(fmadd) X(rcp) X(rsqrt) X(rsqrts) X(log2) X(ceil) X(ballot) X(shuffle) X(prefix) \
   X(xor) X(sample)
#define E(x) O_##x,
#define S(x) #x,
enum { OPS(E) O_COUNT };
static const char *const names[] = {OPS(S)};
enum { C_eq, C_lt, C_gt, C_gte, C_lte, C_ltn, C_gtn }; /* +8: negated; ltn, gtn: a NaN loses */

struct operand { char file; int half, n, sx, neg, abs; uint32_t imm; int last; }; /* file r, u, i (immediate), - (none) */
struct ins { int off, op, cc, width, count, lsl, target, n, free; struct operand o[6]; }; /* free: result not compared */
struct rule { uint32_t buffer, stride, first, last; char kind; };
struct kernel { struct ins i[MAXI]; struct rule rule[96]; int count, shared, rules; uint16_t u[512]; uint64_t hits[MAXI]; };
struct cell { uint64_t key; uint32_t value; };
struct write { uint32_t kind, buffer, word, value; };
struct run {
   struct kernel *k;
   uint64_t seed;
   uint8_t shared[65536], shared_ok[65536];
   struct cell *cells;
   struct write trace[GROUPS * LANES][TRACE];
   int writes[GROUPS * LANES];
   uint64_t loads; /* the device loads of every lane, in order */
   uint64_t path; /* every step of every lane: which instruction, and what it left in registers */
   char stop[200];
};
/* ok: 0 undefined, 1 there, 2 on its way until the next wait */
struct group { uint16_t r[256][LANES]; uint8_t ok[256][LANES]; int pc, done, g, free; uint64_t path[LANES], loads[LANES]; };

static uint64_t
mix(uint64_t x)
{
   x = (x ^ x >> 33) * 0xff51afd7ed558ccdull;
   x = (x ^ x >> 33) * 0xc4ceb9fe1a85ec53ull;
   return x ^ x >> 29;
}

static uint32_t
bits(float f)
{
   uint32_t b;
   memcpy(&b, &f, 4);
   if (isnan(f))
      return 0x7fc00000;
   return b & 0x7f800000 ? b : b & 0x80000000; /* denormals flushed */
}

/* What memory holds before the run, by the rules of the caller. A rule: buffer, stride, first and last word within the
 * stride, kind: f a float in -1..1, d the distance of a plane (mostly
 * so large that all is inside, in odd seeds about the size of a box; sometimes that all is outside), l a large float, i an integer that is mostly small, m any of f and i,
 * s an integer from 96 to 127,
 * o all ones, b all ones or zero, z zero. The share of m changes with the seed. No rule: zero. */
static uint32_t
invented(struct run *r, uint32_t buffer, uint32_t word)
{
   const uint64_t h = mix(r->seed * 0x9E3779B97F4A7C15ull + ((uint64_t)buffer << 32 | word)), q = mix(h);
   const double b = (h >> 16 & 0xffff) / 65536.0, p = (q & 0xffff) / 65536.0;
   const uint32_t c = h >> 32 & 0xffff, of = c / 16;
   char kind = 'z';
   for (int i = 0; i < r->k->rules; ++i) {
      const struct rule *u = &r->k->rule[i];
      if (u->buffer == buffer && word % u->stride >= u->first && word % u->stride <= u->last) {
         kind = u->kind;
         break;
      }
   }
   if (kind == 'm')
      kind = p < 0.2 + 0.3 * (r->seed % 3) ? 'f' : 'i';
   if (kind == 'd')
      return bits((float)(r->seed % 2 && p < 0.92 ? 0.3 + 2 * b : p < 0.92 ? 2 + 200 * b : p < 0.97 ? -2 - 200 * b : 4 * b - 2));
   if (kind == 'l')
      return bits((float)(1000 + 1000 * b));
   if (kind == 'f')
      return bits((float)(2 * b - 1));
   if (kind == 'z' || kind == 'o')
      return kind == 'z' ? 0 : ~0u;
   if (kind == 'b')
      return p < 0.7 ? ~0u : 0;
   if (kind == 's')
      return 96 + c % 32;
   return c % 16 < 5 ? 0 : c % 16 < 9 ? 4 : c % 16 < 10 ? 0xffffffff : c % 16 < 12 ? of % 7 : of << 12 | of;
}

static struct cell *
cell(struct run *r, uint32_t buffer, uint32_t word)
{
   const uint64_t key = ((uint64_t)buffer << 32 | word) + 1;
   uint32_t at = mix(key) % SLOTS;
   while (r->cells[at].key && r->cells[at].key != key)
      at = (at + 1) % SLOTS;
   if (!r->cells[at].key)
      r->cells[at] = (struct cell){key, invented(r, buffer, word)};
   return &r->cells[at];
}

static void
halt(struct run *r, const struct ins *i, const char *format, ...)
{
   va_list va;
   if (r->stop[0])
      return;
   int n = snprintf(r->stop, sizeof(r->stop), "%#x %s: ", i->off, names[i->op]);
   va_start(va, format);
   vsnprintf(r->stop + n, sizeof(r->stop) - n, format, va);
   va_end(va);
}

static uint32_t
raw(struct run *r, struct group *s, const struct operand *o, int lane, int *ok)
{
   if (o->file == 'i')
      return o->imm;
   if (o->file == 'u')
      return r->k->u[o->half] | (o->n == 2 ? (uint32_t)r->k->u[o->half + 1] << 16 : 0);
   *ok &= s->ok[o->half][lane] == 1 && (o->n == 1 || s->ok[o->half + 1][lane] == 1);
   return s->r[o->half][lane] | (o->n == 2 ? (uint32_t)s->r[o->half + 1][lane] << 16 : 0);
}

static int64_t
integer(struct run *r, struct group *s, const struct operand *o, int lane, int *ok)
{
   const uint32_t v = raw(r, s, o, lane, ok);
   return !o->sx ? v : o->n == 1 ? (int16_t)v : (int32_t)v;
}

static double
real(struct run *r, struct group *s, const struct operand *o, int lane, int *ok)
{
   const uint32_t v = raw(r, s, o, lane, ok);
   float f;
   if (o->n == 1) { /* a half */
      const uint16_t h = v;
      _Float16 half;
      memcpy(&half, &h, 2);
      f = half;
   } else {
      memcpy(&f, &v, 4);
   }
   if (o->abs)
      f = fabsf(f);
   return o->neg ? -f : f;
}

static void
put(struct group *s, const struct operand *o, int lane, uint64_t v, int ok)
{
   for (int k = 0; k < o->n; ++k) {
      s->r[o->half + k][lane] = v >> 16 * k;
      s->ok[o->half + k][lane] = ok;
      if (!s->free)
         s->path[lane] = mix(s->path[lane] + (uint16_t)(v >> 16 * k) + ((uint64_t)(o->half + k) << 20));
   }
}

static int
compare(int cc, double a, double b)
{
   const int c = cc & 7, v = c == C_eq ? a == b : c == C_lt ? a < b : c == C_gt ? a > b : c == C_gte ? a >= b
                             : c == C_lte ? a <= b : c == C_ltn ? a < b || isnan(b) : a > b || isnan(b);
   return cc & 8 ? !v : v;
}

static void
record(struct run *r, struct group *s, int lane, struct write w)
{
   const int l = s->g * LANES + lane;
   if (r->writes[l] < TRACE)
      r->trace[l][r->writes[l]] = w;
   ++r->writes[l];
}

/* behind i: the registers it read for the last time are gone, except where it wrote */
static void
forget(struct group *s, const struct ins *i, const int *run)
{
   const struct operand *to = &i->o[0];
   const int writes = to->file == 'r' && !(i->op >= O_pop && i->op <= O_elsex) && i->op != O_sstore && i->op != O_dstore;
   for (int k = 0; k < 6; ++k) {
      for (int h = 0; i->o[k].last && i->o[k].file == 'r' && h < i->o[k].n; ++h) {
         const int half = i->o[k].half + h;
         if (writes && half >= to->half && half < to->half + to->n * (i->count ? i->count : 1))
            continue;
         for (int l = 0; l < LANES; ++l)
            if (run[l])
               s->ok[half][l] = 0;
      }
   }
}

/* until the next barrier or the end */
static void
advance(struct run *r, struct group *s, uint32_t group_id)
{
   const struct ins *before = NULL;
   int run[LANES];
   for (int steps = 0; !r->stop[0]; ++steps) {
      const struct ins *i = &r->k->i[s->pc];
      const struct operand *o = i->o;
      int active = 0, order[LANES], jump = 0;
      if (before)
         forget(s, before, run);
      before = i;
      for (int l = 0; l < LANES; ++l) {
         run[l] = s->r[0][l] == 0;
         order[l] = active;
         if (run[l])
            s->path[l] = mix(s->path[l] + ((uint64_t)s->pc << 32));
         active += run[l];
      }
      r->k->hits[s->pc] += active;
      s->free = i->free;
      if (steps > 60000)
         halt(r, i, "too many steps");
      if (i->op >= O_pop && i->op <= O_elsex) {
         for (int l = 0; l < LANES; ++l) {
            int v = s->r[0][l], ok = 1, c = 1;
            if (i->op == O_ificmp || i->op == O_whicmp)
               c = compare(i->cc, integer(r, s, &o[0], l, &ok), integer(r, s, &o[1], l, &ok));
            else if (i->op == O_iffcmp || i->op == O_whfcmp)
               c = compare(i->cc, real(r, s, &o[0], l, &ok), real(r, s, &o[1], l, &ok));
            if (!ok && run[l])
               halt(r, i, "undefined condition, lane %d", l);
            if (i->op == O_pop)
               v = v > i->n ? v - i->n : 0;
            else if (i->op == O_ificmp || i->op == O_iffcmp)
               v = v ? v + i->n : !c;
            else if (i->op == O_elsex)
               v = v == 0 ? 1 : v == 1 ? 0 : v;
            else if (v < i->n)
               v = c ? 0 : i->n;
            s->r[0][l] = v;
            s->ok[0][l] = 1;
         }
         ++s->pc;
         continue;
      }
      if (i->op == O_prefix) { /* sum of the active lanes in front */
         uint32_t sum = 0;
         int ok = 1;
         for (int l = 0; l < LANES; ++l) {
            if (!run[l])
               continue;
            const uint32_t v = raw(r, s, &o[1], l, &ok);
            put(s, &o[0], l, sum, ok);
            sum += v;
         }
         ++s->pc;
         continue;
      }
      if (i->op == O_ballot || i->op == O_shuffle) {
         uint32_t mask = 0, from = 0, any = 0;
         for (int l = 0; l < LANES; ++l) {
            int ok = 1;
            if (!run[l])
               continue;
            if (i->op == O_ballot) {
               mask |= (uint32_t)compare(i->cc, integer(r, s, &o[1], l, &ok), integer(r, s, &o[2], l, &ok)) << l;
            } else {
               const uint32_t t = raw(r, s, &o[2], l, &ok);
               if (t >= LANES || (any && t != from))
                  halt(r, i, "lanes to read from differ or are none");
               from = t % LANES;
               any = 1;
            }
            if (!ok)
               halt(r, i, "undefined value, lane %d", l);
         }
         int ok = 1;
         if (i->op == O_shuffle)
            mask = raw(r, s, &o[1], from, &ok);
         for (int l = 0; l < LANES; ++l)
            if (run[l])
               put(s, &o[0], l, mask, ok);
         ++s->pc;
         continue;
      }
      switch (i->op) {
      case O_stop:
         s->done = 1;
         return;
      case O_barrier:
         ++s->pc;
         return;
      case O_wait:
         for (int h = 0; i->count && h < 256; ++h)
            for (int l = 0; l < LANES; ++l)
               s->ok[h][l] = s->ok[h][l] != 0;
         break;
      case O_jnone:
         jump = !active;
         break;
      case O_jany:
         jump = active;
         break;
      }
      for (int l = 0; l < LANES && i->op >= O_sload; ++l) {
         int ok = 1, sure = 1; /* sure: must be defined here */
         if (!run[l])
            continue;
         switch (i->op) {
         case O_sload:
         case O_sstore: { /* o[0] first register, o[1] base */
            const int64_t at = integer(r, s, &o[1], l, &sure) + i->lsl; /* lsl: the index in bytes */
            for (int c = 0; c < i->count; ++c) {
               const int64_t a = at + c * i->width;
               struct operand to = o[0];
               to.half += c * to.n;
               if (a < 0 || a + i->width > r->k->shared || a % i->width || 2 * to.n < i->width) {
                  halt(r, i, "groupshared address %lld", (long long)a);
                  break;
               }
               uint32_t v = 0;
               ok = 1;
               if (i->op == O_sload) {
                  for (int k = 0; k < i->width; ++k) {
                     v |= (uint32_t)r->shared[a + k] << 8 * k;
                     ok &= r->shared_ok[a + k];
                  }
                  put(s, &to, l, v, ok);
               } else {
                  v = raw(r, s, &to, l, &sure);
                  for (int k = 0; k < i->width; ++k) {
                     r->shared[a + k] = v >> 8 * k;
                     r->shared_ok[a + k] = 1;
                  }
               }
            }
            break;
         }
         case O_dload:
         case O_dstore: { /* o[0] first register, o[1] base pair, o[2] index */
            const uint32_t at = raw(r, s, &o[2], l, &sure) << i->lsl;
            for (int c = 0; c < i->count; ++c) {
               struct operand to = o[0];
               to.half += c * to.n;
               if (i->op == O_dload) {
                  s->loads[l] = mix(s->loads[l] + ((uint64_t)o[1].half << 32 | (at + c)));
                  put(s, &to, l, cell(r, o[1].half / 2, at + c)->value, 2);
               } else {
                  const uint32_t v = raw(r, s, &to, l, &sure);
                  cell(r, o[1].half / 2, at + c)->value = v;
                  record(r, s, l, (struct write){1, o[1].half / 2, at + c, v});
               }
            }
            break;
         }
         case O_sample: { /* o[0] result, one float; o[1] texture; o[2], o[3] coordinates; o[4] level: any function of these */
            const uint64_t at = mix(mix(mix(o[1].imm) + raw(r, s, &o[2], l, &sure)) + raw(r, s, &o[3], l, &sure)) + raw(r, s, &o[4], l, &sure);
            s->loads[l] = mix(s->loads[l] + at);
            put(s, &o[0], l, bits((float)((mix(at + r->seed) & 0xffff) / 65536.0)), 2);
            break;
         }
         case O_atomic: { /* o[0] result or none, o[1] base, o[2] index, o[3] value; cc 0 add, 1 or */
            const uint32_t at = raw(r, s, &o[2], l, &sure), v = raw(r, s, &o[3], l, &sure);
            struct cell *c = cell(r, o[1].half / 2, at);
            const uint32_t old = c->value;
            c->value = i->cc ? old | v : old + v;
            record(r, s, l, (struct write){2 + i->cc, o[1].half / 2, at, v});
            if (o[0].file == 'r')
               put(s, &o[0], l, old, 2);
            break;
         }
         case O_sr: {
            const int w = o[1].imm;
            put(s, &o[0], l, w == 0 ? group_id : w == 48 ? s->g * LANES + l : w == 80 ? group_id * GROUPS * LANES + s->g * LANES + l : w == 52 ? l : w == 58 ? order[l] : active, 1);
            break;
         }
         case O_icmpsel:
         case O_fcmpsel: {
            const int c = i->op == O_icmpsel
                             ? compare(i->cc, integer(r, s, &o[1], l, &ok), integer(r, s, &o[2], l, &ok))
                             : compare(i->cc, real(r, s, &o[1], l, &ok), real(r, s, &o[2], l, &ok));
            const uint32_t v = raw(r, s, &o[c ? 3 : 4], l, &ok);
            put(s, &o[0], l, v, ok);
            break;
         }
         case O_fadd: case O_fmul: case O_fmadd: case O_rcp: case O_rsqrt: case O_rsqrts: case O_log2:
         case O_ceil: {
            const double a = real(r, s, &o[1], l, &ok);
            const double b = i->op <= O_fmadd ? real(r, s, &o[2], l, &ok) : 0;
            const double c = i->op == O_fmadd ? real(r, s, &o[3], l, &ok) : 0;
            double v = i->op == O_fadd ? a + b : i->op == O_fmul ? a * b : i->op == O_fmadd ? a * b + c
                             : i->op == O_rcp ? 1 / a : i->op == O_log2 ? log2(a) : i->op == O_ceil ? ceil(a)
                             : i->op == O_rsqrts && a == 0 ? 0 : 1 / sqrt(a);
            if (i->n) /* saturate; a NaN becomes 0 */
               v = v > 0 ? v < 1 ? v : 1 : 0;
            const _Float16 half = v;
            uint16_t h;
            memcpy(&h, &half, 2);
            put(s, &o[0], l, o[0].n == 1 ? (isnan(v) ? 0x7e00 : h) : bits((float)v), ok);
            break;
         }
         default: {
            const int64_t a = o[1].file == '-' ? 0 : integer(r, s, &o[1], l, &ok);
            const int64_t b = o[2].file == '-' ? 0 : integer(r, s, &o[2], l, &ok);
            const int64_t c = o[3].file == '-' ? 0 : integer(r, s, &o[3], l, &ok);
            int64_t v = 0;
            switch (i->op) {
            case O_movi: case O_mov: v = a; break;
            case O_iadd: v = a + (b << i->lsl); break;
            case O_isub: v = a - (b << i->lsl); break;
            case O_imadd: v = a * b + (c << i->lsl); break;
            case O_bfi: v = (c & 127) > 31 ? 0 : b << (c & 127); break; /* a is 0 */
            case O_bfeil: v = (c & 127) > 31 ? 0 : b >> (c & 127) & (uint32_t)i->lsl; break; /* lsl: the mask */
            case O_and: v = a & b; break;
            case O_or: v = a | b; break;
            case O_xor: v = a ^ b; break;
            case O_andn: v = a & ~b; break;
            case O_popcount: v = __builtin_popcount((uint32_t)a); break;
            case O_ffs: v = (uint32_t)a ? 31 - __builtin_clz((uint32_t)a) : -1; break;
            default: halt(r, i, "not known");
            }
            put(s, &o[0], l, v, ok);
         }
         }
         if (!sure)
            halt(r, i, "undefined value, lane %d", l);
      }
      s->pc = jump ? i->target : s->pc + 1;
   }
}

static struct run *
go(struct kernel *k, uint64_t seed)
{
   struct run *r = calloc(1, sizeof(*r));
   struct group *s = calloc(GROUPS, sizeof(*s));
   r->k = k;
   r->seed = seed;
   r->cells = calloc(SLOTS, sizeof(*r->cells));
   for (int g = 0; g < GROUPS; ++g)
      s[g].g = g;
   while (!r->stop[0] && !s[0].done) {
      for (int g = 0; g < GROUPS; ++g) {
         advance(r, &s[g], seed % 5);
         if (!r->stop[0] && (s[g].pc != s[0].pc || s[g].done != s[0].done))
            snprintf(r->stop, sizeof(r->stop), "simdgroups at different barriers");
      }
   }
   for (int l = 0; l < GROUPS * LANES; ++l) {
      r->path = mix(r->path + s[l / LANES].path[l % LANES]);
      r->loads = mix(r->loads + s[l / LANES].loads[l % LANES]);
   }
   free(s);
   return r;
}

static int
word(const char *const *list, int n, const char *w)
{
   for (int i = 0; i < n; ++i)
      if (!strcmp(list[i], w))
         return i;
   fprintf(stderr, "unknown %s\n", w);
   exit(2);
}

static struct kernel *
read_table(const char *path)
{
   static const char *const ccs[] = {"eq", "lt", "gt", "gte", "lte", "ltn", "gtn", "-", "neq", "nlt", "ngt", "ngte", "nlte"};
   struct kernel *k = calloc(1, sizeof(*k));
   FILE *f = fopen(path, "r");
   char op[32], cc[32];
   if (!f || fscanf(f, "shared %d rules %d", &k->shared, &k->rules) != 2 || k->shared > 65536 || k->rules > 96)
      exit(2);
   for (int i = 0; i < k->rules; ++i)
      if (fscanf(f, "%u %u %u %u %c", &k->rule[i].buffer, &k->rule[i].stride, &k->rule[i].first, &k->rule[i].last,
                 &k->rule[i].kind) != 5)
         exit(2);
   for (int h = 0; h < 512; ++h)
      if (fscanf(f, "%hu", &k->u[h]) != 1)
         exit(2);
   while (k->count < MAXI) {
      struct ins *i = &k->i[k->count];
      if (fscanf(f, "%d %31s %31s %d %d %d %d %d %d", &i->off, op, cc, &i->width, &i->count, &i->lsl, &i->target, &i->n, &i->free) != 9)
         break;
      i->op = word(names, O_COUNT, op);
      i->cc = i->op == O_atomic ? !strcmp(cc, "or") : !strcmp(cc, "-") ? 0 : word(ccs, 13, cc);
      for (int o = 0; o < 6; ++o)
         if (fscanf(f, " %c %d %d %d %d %d %u %d", &i->o[o].file, &i->o[o].half, &i->o[o].n, &i->o[o].sx, &i->o[o].neg,
                    &i->o[o].abs, &i->o[o].imm, &i->o[o].last) != 8)
            exit(2);
      ++k->count;
   }
   fclose(f);
   return k;
}

int
main(int argc, char **argv)
{
   if (argc < 6)
      return 2;
   struct kernel *a = read_table(argv[1]), *b = read_table(argv[2]);
   const unsigned first = atoi(argv[3]), seeds = atoi(argv[4]);
   unsigned stops = 0, wrong = 0, writing = 0, full = 0;
   uint64_t writes = 0;
   for (unsigned seed = first; seed < first + seeds; ++seed) {
      struct run *x = go(a, seed), *y = go(b, seed);
      int same = !x->stop[0] && !y->stop[0], any = 0;
      const int steps = atoi(argv[5]); /* the same path, not only the same writes */
      if (!same) {
         if (!stops++)
            printf("STOP seed %u A [%s] B [%s]\n", seed, x->stop, y->stop);
      } else {
         for (int l = 0; l < GROUPS * LANES; ++l) {
            const int n = x->writes[l];
            full += n > TRACE;
            same &= n == y->writes[l] && !memcmp(x->trace[l], y->trace[l], (n < TRACE ? n : TRACE) * sizeof(struct write));
            writes += n;
            any |= n > 0;
         }
         /* and all device memory either of them touched */
         for (int c = 0; c < SLOTS; ++c)
            for (int side = 0; side < 2; ++side) {
               const uint64_t key = (side ? y : x)->cells[c].key;
               if (key && cell(x, (key - 1) >> 32, key - 1)->value != cell(y, (key - 1) >> 32, key - 1)->value)
                  same = 0;
            }
         same &= x->loads == y->loads;
         if (steps)
            same &= x->path == y->path;
         writing += any;
         if (!same && !wrong++)
            printf("DIFFER seed %u\n", seed);
      }
      free(x->cells);
      free(y->cells);
      free(x);
      free(y);
   }
   printf("RUN seeds %u stops %u wrong %u writing %u writes %llu trace-full %u\n", seeds, stops, wrong, writing,
          (unsigned long long)writes, full);
   for (int i = 0; argc > 6 && i < b->count; ++i)
      printf("HIT %x %llu\n", b->i[i].off, (unsigned long long)b->hits[i]);
   return 0;
}
