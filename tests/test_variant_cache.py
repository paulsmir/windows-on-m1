"""EXP3199: process-lifetime, in-memory shader variant cache.

explorer.exe re-creates its shader objects on every virtual-desktop switch;
without a cache every variant of every new shader object was compiled from
NIR again (523 compiles in EXP3199, 27-45 per switch). The build projection
(build-native-asahi-state.py project_variant_cache) routes Asahi's
agx_disk_cache_store/retrieve to winsys/agx_win32_variant_cache.c.

Real C on the host:
- the store: hit after store, miss on any differing key byte, LRU eviction at
  the byte budget, oversized entries refused, counters and the receipt hook,
  two-thread smoke, and two processes that never see each other's entries;
- the projected agx_disk_cache.c (key builder, write_shader, read_shader,
  store, retrieve) against Mesa's real blob.c: a stored variant comes back
  byte-identical, and a key missing the fs key, or with one nir_blake3 byte,
  stage-key byte or device input changed, misses.
The projection runs exactly as the build does (prepare-only) against the
reference Mesa tree; those tests skip where that tree is absent.
"""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
WINSYS = ROOT / "drivers/apple-agx/mesa/winsys"
STORE_C = WINSYS / "agx_win32_variant_cache.c"
CLOSURE = ROOT / "drivers/apple-agx/mesa/scripts/build-asahi-runtime-closure.py"
STATE_SCRIPT = ROOT / "drivers/apple-agx/mesa/scripts/build-native-asahi-state.py"
LIFECYCLE = ROOT / "drivers/apple-agx/mesa/scripts/native-asahi-batch-lifecycle.py"
D3D10 = WINSYS / "agx_d3d10_windows.cpp"
D3D12 = WINSYS / "agx_d3d12_windows.cpp"
CC = os.environ.get("CC", "clang")

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_d3d10_shader_fields_init import local_tree, project  # noqa: E402


STORE_TEST = r"""
#include "agx_win32_variant_cache.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

/* The projection's key layout: stage, nir_blake3[32], fs key[40], device. */
static size_t make_key(unsigned char *k, unsigned stage, unsigned char seed, int with_fs) {
   size_t n = 0;
   memcpy(k + n, &stage, 4); n += 4;
   for (int i = 0; i < 32; ++i) k[n++] = (unsigned char)(seed * 31 + i);
   if (with_fs) for (int i = 0; i < 40; ++i) k[n++] = (unsigned char)(i == 32 ? 4 : 0);
   for (int i = 0; i < 20; ++i) k[n++] = 0;
   return n;
}

static int hook_calls;
static uint32_t hook_words[AGX_WIN32_VCACHE_WORDS];
static void hook(const uint32_t *v, unsigned count) {
   CHECK(count == AGX_WIN32_VCACHE_WORDS);
   memcpy(hook_words, v, sizeof(hook_words));
   hook_calls++;
}

static int lookup(const unsigned char *k, size_t n, const unsigned char *want, size_t want_size) {
   size_t size = 0;
   void *blob = agx_win32_variant_cache_get(k, n, k + 4, &size, NULL);
   if (!blob) return 0;
   CHECK(size == want_size && !memcmp(blob, want, size));
   free(blob);
   return 1;
}

static void test_hit_and_planted_misses(void) {
   unsigned char k[128], k2[128], blob[300];
   struct agx_win32_variant_cache_stats s;
   for (int i = 0; i < 300; ++i) blob[i] = (unsigned char)(i * 7);
   agx_win32_variant_cache_reset_for_test(AGX_WIN32_VARIANT_CACHE_BUDGET);
   size_t n = make_key(k, 4 /* FRAGMENT */, 1, 1);
   CHECK(!lookup(k, n, blob, sizeof(blob)));          /* miss before store */
   CHECK(agx_win32_variant_cache_put(k, n, blob, sizeof(blob), NULL));
   CHECK(lookup(k, n, blob, sizeof(blob)));            /* identical key: hit */
   /* planted key-incomplete lookup: the fs key omitted */
   size_t short_n = make_key(k2, 4, 1, 0);
   CHECK(!lookup(k2, short_n, blob, sizeof(blob)));
   /* any single differing byte misses: nir_blake3, fs key, device, stage */
   for (size_t i = 0; i < n; ++i) {
      memcpy(k2, k, n);
      k2[i] ^= 0x01;
      CHECK(!lookup(k2, n, blob, sizeof(blob)));
   }
   agx_win32_variant_cache_stats(&s);
   CHECK(s.lookups == 3 + n && s.hits == 1 && s.misses == 2 + n);
   CHECK(s.stores == 1 && s.entries == 1 && s.bytes == n + sizeof(blob) && !s.evictions);
   /* last miss tag: the first 8 nir_blake3 bytes of the last lookup (k[n-1]^1) */
   CHECK(!memcmp(s.last_miss_tag, k + 4, 8));
   /* the same key again keeps the first entry */
   CHECK(agx_win32_variant_cache_put(k, n, blob, 10, NULL));
   CHECK(lookup(k, n, blob, sizeof(blob)));
   agx_win32_variant_cache_stats(&s);
   CHECK(s.stores == 1 && s.entries == 1);
}

static void test_lru_and_budget(void) {
   unsigned char a[128], b[128], c[128], d[128], blob[200] = {0};
   struct agx_win32_variant_cache_stats s;
   size_t n = make_key(a, 0, 10, 0);
   make_key(b, 0, 11, 0); make_key(c, 0, 12, 0); make_key(d, 0, 13, 0);
   const size_t entry = n + sizeof(blob);
   agx_win32_variant_cache_reset_for_test(3 * entry);  /* room for three */
   CHECK(agx_win32_variant_cache_put(a, n, blob, sizeof(blob), NULL));
   CHECK(agx_win32_variant_cache_put(b, n, blob, sizeof(blob), NULL));
   CHECK(agx_win32_variant_cache_put(c, n, blob, sizeof(blob), NULL));
   CHECK(lookup(a, n, blob, sizeof(blob)));            /* a is now newest */
   CHECK(agx_win32_variant_cache_put(d, n, blob, sizeof(blob), NULL));
   agx_win32_variant_cache_stats(&s);
   CHECK(s.evictions == 1 && s.entries == 3 && s.bytes == 3 * entry);
   CHECK(!lookup(b, n, blob, sizeof(blob)));           /* least recent went */
   CHECK(lookup(a, n, blob, sizeof(blob)) && lookup(c, n, blob, sizeof(blob)) &&
         lookup(d, n, blob, sizeof(blob)));
   /* larger than the whole budget: not stored, nothing evicted */
   static unsigned char big[4096];
   unsigned char e[128];
   make_key(e, 0, 14, 0);
   CHECK(!agx_win32_variant_cache_put(e, n, big, 3 * entry - n + 1, NULL));
   agx_win32_variant_cache_stats(&s);
   CHECK(s.entries == 3 && s.evictions == 1 && s.stores == 4);
   CHECK(!lookup(e, n, big, 0));
   /* exactly the budget: stored, evicting all three */
   CHECK(agx_win32_variant_cache_put(e, n, big, 3 * entry - n, NULL));
   agx_win32_variant_cache_stats(&s);
   CHECK(s.entries == 1 && s.evictions == 4 && s.bytes == 3 * entry);
}

static void test_hook(void) {
   unsigned char k[128], blob[8] = {1, 2, 3, 4, 5, 6, 7, 8};
   agx_win32_variant_cache_reset_for_test(AGX_WIN32_VARIANT_CACHE_BUDGET);
   AgxWin32VariantCacheHook = hook;
   hook_calls = 0;
   size_t n = make_key(k, 0, 20, 0);
   CHECK(agx_win32_variant_cache_put(k, n, blob, sizeof(blob), NULL));
   for (int i = 0; i < 63; ++i) CHECK(lookup(k, n, blob, sizeof(blob)));
   CHECK(hook_calls == 0);
   unsigned char miss[128];
   make_key(miss, 0, 21, 0);
   CHECK(!lookup(miss, n, blob, sizeof(blob)));        /* 64th lookup */
   CHECK(hook_calls == 1);
   CHECK(hook_words[AGX_WIN32_VCACHE_LOOKUPS] == 64 && hook_words[AGX_WIN32_VCACHE_HITS] == 63 &&
         hook_words[AGX_WIN32_VCACHE_MISSES] == 1 && hook_words[AGX_WIN32_VCACHE_STORES] == 1 &&
         hook_words[AGX_WIN32_VCACHE_EVICTIONS] == 0 && hook_words[AGX_WIN32_VCACHE_ENTRIES] == 1 &&
         hook_words[AGX_WIN32_VCACHE_BYTES] == n + sizeof(blob));
   const unsigned char *t = miss + 4;
   CHECK(hook_words[AGX_WIN32_VCACHE_MISS_TAG_LO] ==
         (t[0] | t[1] << 8 | t[2] << 16 | (uint32_t)t[3] << 24));
   CHECK(hook_words[AGX_WIN32_VCACHE_MISS_TAG_HI] ==
         (t[4] | t[5] << 8 | t[6] << 16 | (uint32_t)t[7] << 24));
   AgxWin32VariantCacheHook = NULL;
}

static void *worker(void *arg) {
   const unsigned id = (unsigned)(uintptr_t)arg;
   unsigned char k[128], blob[64];
   for (unsigned i = 0; i < 20000; ++i) {
      /* 200 keys shared by both threads, each blob derived from its key */
      size_t n = make_key(k, 0, (unsigned char)(i % 200), 0);
      for (int j = 0; j < 64; ++j) blob[j] = (unsigned char)(i % 200 + j);
      size_t size = 0;
      void *got = agx_win32_variant_cache_get(k, n, k + 4, &size, NULL);
      if (got) {
         CHECK(size == sizeof(blob) && !memcmp(got, blob, size));
         free(got);
      } else {
         CHECK(agx_win32_variant_cache_put(k, n, blob, sizeof(blob), NULL));
      }
      (void)id;
   }
   return NULL;
}

static void test_threads(void) {
   pthread_t t[2];
   struct agx_win32_variant_cache_stats s;
   /* budget for ~120 of the 200 keys: lookups, stores and evictions race */
   agx_win32_variant_cache_reset_for_test(120 * (56 + 64));
   for (uintptr_t i = 0; i < 2; ++i) CHECK(!pthread_create(&t[i], NULL, worker, (void *)i));
   for (int i = 0; i < 2; ++i) CHECK(!pthread_join(t[i], NULL));
   agx_win32_variant_cache_stats(&s);
   CHECK(s.lookups == 40000 && s.hits + s.misses == s.lookups);
   CHECK(s.entries == s.stores - s.evictions && s.bytes == s.entries * (56 + 64));
   CHECK(s.bytes <= 120 * (56 + 64) && s.evictions > 0 && s.hits > 0);
}

int main(int argc, char **argv) {
   unsigned char k[128], blob[16] = {9};
   size_t n = make_key(k, 4, 77, 1);
   if (argc > 1 && !strcmp(argv[1], "lookup")) {
      /* process B: a key process A stored is not here */
      size_t size;
      void *got = agx_win32_variant_cache_get(k, n, k + 4, &size, NULL);
      struct agx_win32_variant_cache_stats s;
      agx_win32_variant_cache_stats(&s);
      printf("B miss=%d entries=%llu\n", got == NULL, (unsigned long long)s.entries);
      return got == NULL && s.entries == 0 ? 0 : 3;
   }
   if (argc > 1 && !strcmp(argv[1], "store-then-exec")) {
      CHECK(agx_win32_variant_cache_put(k, n, blob, sizeof(blob), NULL));
      CHECK(lookup(k, n, blob, sizeof(blob)));          /* hit in process A */
      fflush(NULL);
      pid_t pid = fork();
      CHECK(pid >= 0);
      if (!pid) {
         execl(argv[0], argv[0], "lookup", (char *)NULL);
         _exit(4);
      }
      int status = 0;
      CHECK(waitpid(pid, &status, 0) == pid);
      CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
      CHECK(lookup(k, n, blob, sizeof(blob)));          /* still a hit in A */
      printf("A hit, B miss\n");
      return 0;
   }
   test_hit_and_planted_misses();
   test_lru_and_budget();
   test_hook();
   test_threads();
   printf("store OK\n");
   return 0;
}
"""


def function(text, name):
    """The definition of name, from its return-type line(s) to its brace."""
    m = re.search(r"\n" + re.escape(name) + r"\(", text)
    start = m.start() + 1
    while True:
        prev = text.rindex("\n", 0, start - 1) + 1
        line = text[prev:start - 1]
        if not line.strip() or line.rstrip().endswith(("*/", ";", "}")) or line.startswith((" *", "/*", "#")):
            break
        start = prev
    opening = text.index("{", m.end())
    depth, end = 1, opening + 1
    while depth:
        depth += {"{": 1, "}": -1}.get(text[end], 0)
        end += 1
    return text[start:end]


REPLAY_SHIM = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "util/blob.h"
#include "agx_win32_disk_cache.h"
#include "agx_win32_variant_cache.h"

#define BLAKE3_KEY_LEN 32
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define CALLOC_STRUCT(T) (struct T *)calloc(1, sizeof(struct T))
#define FREE(p) free(p)
#define AGX_BO_EXEC 1
#define AGX_BO_LOW_VA 2
typedef enum { MESA_SHADER_VERTEX, MESA_SHADER_TESS_CTRL, MESA_SHADER_TESS_EVAL,
               MESA_SHADER_GEOMETRY, MESA_SHADER_FRAGMENT, MESA_SHADER_COMPUTE } mesa_shader_stage;
enum u_tristate { U_TRISTATE_UNSET, U_TRISTATE_NO, U_TRISTATE_YES };
struct agx_device_key { enum u_tristate needs_g13x_coherency; bool soft_fault; };
struct agx_device { uint32_t debug; uint32_t features; };
struct agx_screen { struct agx_device dev; };
struct disk_cache;
struct agx_bo { unsigned char *map; size_t size; };
struct agx_shader_info { uint32_t binary_size; uint32_t stats[7]; uint64_t outputs; };
struct agx_shader_part { struct agx_shader_info info; void *binary; };
struct agx_push_range { uint16_t uniform, offset; uint8_t table, length; };
struct agx_unlinked_uvs_layout { uint8_t sizes[12]; };
struct agx_fs_epilog_link_info { uint8_t rt_spill_base, words[3]; };
struct poly_gs_info { uint32_t words[6]; };
struct agx_uncompiled_shader { mesa_shader_stage type; uint8_t nir_blake3[BLAKE3_KEY_LEN]; };
struct agx_compiled_shader {
   struct agx_shader_part b;
   const struct agx_uncompiled_shader *so;
   struct agx_bo *bo;
   unsigned bo_offset;
   unsigned push_range_count;
   struct agx_push_range push[512];
   struct agx_unlinked_uvs_layout uvs;
   uint32_t attrib_components_read[4];
   struct agx_fs_epilog_link_info epilog_key;
   struct agx_compiled_shader *gs_count, *pre_gs, *gs_copy;
   struct poly_gs_info gs;
   mesa_shader_stage stage;
};
struct asahi_vs_shader_key { bool hw; };
struct asahi_fs_shader_key { uint32_t rt_formats[8]; uint8_t nr_samples; bool padding[7]; };
union asahi_shader_key { struct asahi_vs_shader_key vs; struct asahi_fs_shader_key fs; };

static uint64_t compiler_debug;
static int bo_fail, bo_live;
static uint64_t agx_get_compiler_debug(void) { return compiler_debug; }
static struct agx_device_key agx_gather_device_key(struct agx_device *dev) {
   return (struct agx_device_key){ dev->features & 2 ? U_TRISTATE_YES : U_TRISTATE_NO, false };
}
static bool agx_win32_soft_faults(struct agx_device *dev) { return dev->features & 1; }
static struct agx_bo *agx_bo_create(struct agx_device *dev, size_t size, int a, int f, const char *l) {
   (void)dev; (void)a; (void)f; (void)l;
   if (bo_fail) return NULL;
   struct agx_bo *bo = calloc(1, sizeof(*bo));
   bo->map = calloc(1, size); bo->size = size; bo_live++;
   return bo;
}
static void *agx_bo_map(struct agx_bo *bo) { return bo->map; }
/* a program lies at an offset of a shared buffer (agx_win32_shader_code.h) */
static struct agx_bo *AgxWin32AsahiShaderCode(struct agx_device *dev, size_t size, const char *l, unsigned *offset) {
   *offset = 384;
   return agx_bo_create(dev, size + 384, 0, 0, l);
}
static void agx_bo_unreference(struct agx_device *dev, struct agx_bo *bo) {
   (void)dev; if (bo) { free(bo->map); free(bo); bo_live--; }
}

/* a disk with one entry (the real unit: tests/test_disk_cache.py) */
static struct { unsigned char key[256], data[4096]; size_t key_size, size; int gets, puts, rejects; } disk;
void agx_win32_disk_put(enum agx_win32_disk_kind kind, const void *key, size_t key_size, const void *data, size_t size) {
   assert(kind == AGX_WIN32_DISK_NATIVE && key_size <= sizeof(disk.key) && size <= sizeof(disk.data));
   memcpy(disk.key, key, disk.key_size = key_size); memcpy(disk.data, data, disk.size = size); disk.puts++;
}
void *agx_win32_disk_get(enum agx_win32_disk_kind kind, const void *key, size_t key_size, size_t *size) {
   assert(kind == AGX_WIN32_DISK_NATIVE); disk.gets++;
   if (disk.key_size != key_size || memcmp(disk.key, key, key_size)) return NULL;
   void *copy = malloc(disk.size); memcpy(copy, disk.data, *size = disk.size); return copy;
}

void agx_win32_disk_reject(enum agx_win32_disk_kind kind) { assert(kind == AGX_WIN32_DISK_NATIVE); disk.rejects++; }
/* the limits themselves: tests/test_disk_cache.py, on the real structs */
static bool disk_shader_wrong;
static bool agx_win32_disk_shader_valid(const struct agx_compiled_shader *shader) { return shader && !disk_shader_wrong; }

#include "projected.inc"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

/* what agx_compile_variant would have produced */
static struct agx_compiled_shader *compile(struct agx_screen *screen,
      const struct agx_uncompiled_shader *so, unsigned char seed) {
   struct agx_compiled_shader *c = CALLOC_STRUCT(agx_compiled_shader);
   c->stage = so->type; c->so = so;
   c->b.info.binary_size = 96; c->b.info.stats[2] = seed; c->b.info.outputs = 0xabcdull << seed;
   c->b.binary = malloc(96);
   for (int i = 0; i < 96; ++i) ((unsigned char *)c->b.binary)[i] = (unsigned char)(seed + i);
   c->bo = agx_bo_create(&screen->dev, 96, 0, 0, "Executable");
   memcpy(c->bo->map, c->b.binary, 96);
   c->push_range_count = 3;
   for (int i = 0; i < 3; ++i) c->push[i] = (struct agx_push_range){ (uint16_t)(i * 4), (uint16_t)(seed + i), 1, 2 };
   c->uvs.sizes[3] = seed; c->attrib_components_read[1] = 0x55u * seed; c->epilog_key.rt_spill_base = 5;
   return c;
}

static void same(const struct agx_compiled_shader *a, const struct agx_compiled_shader *b) {
   CHECK(!memcmp(&a->b.info, &b->b.info, sizeof(a->b.info)));
   CHECK(!memcmp(a->b.binary, b->b.binary, a->b.info.binary_size));
   CHECK(b->bo && !memcmp((char *)b->bo->map + b->bo_offset, a->b.binary, a->b.info.binary_size));
   CHECK(a->push_range_count == b->push_range_count &&
         !memcmp(a->push, b->push, sizeof(a->push[0]) * a->push_range_count));
   CHECK(!memcmp(&a->uvs, &b->uvs, sizeof(a->uvs)) &&
         !memcmp(a->attrib_components_read, b->attrib_components_read, sizeof(a->attrib_components_read)) &&
         !memcmp(&a->epilog_key, &b->epilog_key, sizeof(a->epilog_key)));
   CHECK(a->stage == b->stage && a->so == b->so);
}

/* The D3D12 owner's side: the thread's current D3D shader and its rows. */
static uint64_t current_shader;
static unsigned compile_rows, hit_rows;
static uint32_t compile_code_hash, hit_row[AGX_WIN32_VHIT_WORDS];
static uint64_t shader_hook(unsigned stage) { CHECK(stage == MESA_SHADER_COMPUTE); return current_shader; }
static void hit_hook(const uint32_t *v, unsigned count) {
   CHECK(count == AGX_WIN32_VHIT_WORDS);
   memcpy(hit_row, v, sizeof(hit_row)); hit_rows++;
}
/* agx_get_shader_variant's order: retrieve, else compile (one row) + store */
static struct agx_compiled_shader *variant(struct agx_screen *screen,
      const struct agx_uncompiled_shader *so, uint64_t d3d, unsigned char seed) {
   union asahi_shader_key key; memset(&key, 0, sizeof(key));
   current_shader = d3d;
   struct agx_compiled_shader *c = agx_disk_cache_retrieve(screen, so, &key);
   if (c) return c;
   c = compile(screen, so, seed);
   compile_rows++;
   compile_code_hash = agx_win32_variant_code_hash(c->b.binary, c->b.info.binary_size);
   agx_disk_cache_store(screen, so, &key, c);
   return c;
}

/* EXP3205: 00b67a08ed9901f4 and ca9c46b7944a504d are different DXIL with
 * equal NIR. The second one compiles nothing and must say whose code it got. */
static void test_equal_nir_receipts(void) {
   struct agx_screen screen = {{ .debug = 0x40, .features = 1 }};
   const uint64_t a = 0xca9c46b7944a504dull, b = 0x00b67a08ed9901f4ull;
   struct agx_uncompiled_shader so[4] = {{ MESA_SHADER_COMPUTE, {0} }};
   for (int i = 0; i < BLAKE3_KEY_LEN; ++i) so[0].nir_blake3[i] = (uint8_t)(0xc6 + i);
   so[1] = so[0]; so[2] = so[0]; so[3] = so[0]; so[2].nir_blake3[0] ^= 1; so[3].nir_blake3[1] ^= 1;
   agx_win32_variant_cache_reset_for_test(AGX_WIN32_VARIANT_CACHE_BUDGET);
   AgxWin32VariantCacheShaderHook = shader_hook; AgxWin32VariantCacheHitHook = hit_hook;
   struct agx_compiled_shader *ca = variant(&screen, &so[0], a, 5);
   CHECK(compile_rows == 1 && hit_rows == 0);
   const uint32_t compiled_hash = compile_code_hash;
   struct agx_compiled_shader *cb = variant(&screen, &so[1], b, 6);
   CHECK(compile_rows == 1 && hit_rows == 1);           /* one compile, one hit */
   CHECK(hit_row[AGX_WIN32_VHIT_SHADER_HI] == 0x00b67a08u && hit_row[AGX_WIN32_VHIT_SHADER_LO] == 0xed9901f4u);
   CHECK(hit_row[AGX_WIN32_VHIT_SOURCE_HI] == 0xca9c46b7u && hit_row[AGX_WIN32_VHIT_SOURCE_LO] == 0x944a504du);
   CHECK(hit_row[AGX_WIN32_VHIT_STAGE] == MESA_SHADER_COMPUTE);
   CHECK(hit_row[AGX_WIN32_VHIT_NIR_LO] == 0xc9c8c7c6u && hit_row[AGX_WIN32_VHIT_NIR_HI] == 0xcdcccbcau);
   CHECK(hit_row[AGX_WIN32_VHIT_CODE_SIZE] == ca->b.info.binary_size);
   CHECK(hit_row[AGX_WIN32_VHIT_CODE_HASH] == compiled_hash &&
         hit_row[AGX_WIN32_VHIT_SOURCE_CODE_HASH] == compiled_hash);
   CHECK(!memcmp((char *)cb->bo->map + cb->bo_offset, ca->b.binary, ca->b.info.binary_size));
   /* the entry keeps its first source: asking again as b, then as a */
   agx_win32_free_read_shader(&screen.dev, variant(&screen, &so[1], b, 6));
   agx_win32_free_read_shader(&screen.dev, variant(&screen, &so[0], a, 6));
   CHECK(hit_rows == 3 && compile_rows == 1 && hit_row[AGX_WIN32_VHIT_SHADER_LO] == 0x944a504du &&
         hit_row[AGX_WIN32_VHIT_SOURCE_LO] == 0x944a504du);
   /* different NIR: a compile row, no hit row */
   variant(&screen, &so[2], b, 7);
   CHECK(compile_rows == 2 && hit_rows == 3 && compile_code_hash != compiled_hash);
   /* receipts off: hits still work, nothing is reported or recorded */
   AgxWin32VariantCacheShaderHook = NULL; AgxWin32VariantCacheHitHook = NULL;
   variant(&screen, &so[3], a, 8);
   agx_win32_free_read_shader(&screen.dev, variant(&screen, &so[3], b, 8));
   CHECK(compile_rows == 3 && hit_rows == 3);
   /* switched on later: the source of that older entry is unknown, not wrong */
   AgxWin32VariantCacheShaderHook = shader_hook; AgxWin32VariantCacheHitHook = hit_hook;
   agx_win32_free_read_shader(&screen.dev, variant(&screen, &so[3], b, 8));
   CHECK(hit_rows == 4 && !hit_row[AGX_WIN32_VHIT_SOURCE_HI] && !hit_row[AGX_WIN32_VHIT_SOURCE_LO] &&
         !hit_row[AGX_WIN32_VHIT_SOURCE_CODE_HASH] && hit_row[AGX_WIN32_VHIT_CODE_HASH]);
   AgxWin32VariantCacheShaderHook = NULL; AgxWin32VariantCacheHitHook = NULL;
   printf("equal NIR: one compile row, one hit row\n");
}

int main(void) {
   struct agx_screen screen = {{ .debug = 0x40, .features = 0 }};
   struct agx_uncompiled_shader fs = { MESA_SHADER_FRAGMENT, {0} }, vs = { MESA_SHADER_VERTEX, {0} };
   for (int i = 0; i < BLAKE3_KEY_LEN; ++i) fs.nir_blake3[i] = (uint8_t)i, vs.nir_blake3[i] = (uint8_t)(100 + i);
   union asahi_shader_key fkey, vkey;
   memset(&fkey, 0, sizeof(fkey)); memset(&vkey, 0, sizeof(vkey));
   fkey.fs.rt_formats[0] = 77; fkey.fs.nr_samples = 4;
   vkey.vs.hw = true;
   struct agx_win32_variant_cache_stats s;

   /* miss, compile, store, then a byte-identical variant comes back */
   CHECK(!agx_disk_cache_retrieve(&screen, &fs, &fkey));
   struct agx_compiled_shader *compiled = compile(&screen, &fs, 3);
   agx_disk_cache_store(&screen, &fs, &fkey, compiled);
   struct agx_compiled_shader *hit = agx_disk_cache_retrieve(&screen, &fs, &fkey);
   CHECK(hit); same(compiled, hit);
   agx_win32_free_read_shader(&screen.dev, hit);

   /* planted key-incomplete cases: each changes one input and must miss */
   union asahi_shader_key other = fkey;
   other.fs.nr_samples = 1;                     /* fs key byte */
   CHECK(!agx_disk_cache_retrieve(&screen, &fs, &other));
   other = fkey; other.fs.rt_formats[7] = 1;    /* last rt format */
   CHECK(!agx_disk_cache_retrieve(&screen, &fs, &other));
   struct agx_uncompiled_shader fs2 = fs;
   fs2.nir_blake3[31] ^= 1;                     /* one nir_blake3 byte */
   CHECK(!agx_disk_cache_retrieve(&screen, &fs2, &fkey));
   struct agx_uncompiled_shader as_vs = fs;     /* same NIR hash, VS stage key only */
   as_vs.type = MESA_SHADER_VERTEX;
   CHECK(!agx_disk_cache_retrieve(&screen, &as_vs, &fkey));
   struct agx_uncompiled_shader as_cs = fs;     /* no stage key at all */
   as_cs.type = MESA_SHADER_TESS_CTRL;
   CHECK(!agx_disk_cache_retrieve(&screen, &as_cs, &fkey));
   struct agx_screen other_dev = screen;
   other_dev.dev.debug ^= 1;                    /* dev->debug */
   CHECK(!agx_disk_cache_retrieve(&other_dev, &fs, &fkey));
   other_dev = screen; other_dev.dev.features = 1; /* Windows soft faults */
   CHECK(!agx_disk_cache_retrieve(&other_dev, &fs, &fkey));
   other_dev = screen; other_dev.dev.features = 2; /* device key */
   CHECK(!agx_disk_cache_retrieve(&other_dev, &fs, &fkey));

   /* VS: hw is the only key byte; padding of the union beyond it is ignored */
   struct agx_compiled_shader *vcomp = compile(&screen, &vs, 9);
   agx_disk_cache_store(&screen, &vs, &vkey, vcomp);
   union asahi_shader_key vkey_noise = vkey;
   memset((char *)&vkey_noise + sizeof(vkey_noise.vs), 0x5a, sizeof(vkey_noise) - sizeof(vkey_noise.vs));
   hit = agx_disk_cache_retrieve(&screen, &vs, &vkey_noise);
   CHECK(hit); same(vcomp, hit); agx_win32_free_read_shader(&screen.dev, hit);
   union asahi_shader_key vkey_sw = vkey; vkey_sw.vs.hw = false;
   CHECK(!agx_disk_cache_retrieve(&screen, &vs, &vkey_sw));

   /* GEOMETRY is never stored or found */
   struct agx_uncompiled_shader gs = fs; gs.type = MESA_SHADER_GEOMETRY;
   agx_win32_variant_cache_stats(&s);
   const uint64_t stores = s.stores, lookups = s.lookups;
   agx_disk_cache_store(&screen, &gs, &fkey, compiled);
   CHECK(!agx_disk_cache_retrieve(&screen, &gs, &fkey));
   /* compiler debug flags bypass the store, as Asahi's disk cache does */
   compiler_debug = 1;
   CHECK(!agx_disk_cache_retrieve(&screen, &fs, &fkey));
   compiler_debug = 0;
   agx_win32_variant_cache_stats(&s);
   CHECK(s.stores == stores && s.lookups == lookups);

   /* executable BO failure on the hit path: no binary, nothing leaked */
   const int live = bo_live;
   bo_fail = 1;
   CHECK(!agx_disk_cache_retrieve(&screen, &fs, &fkey));
   bo_fail = 0;
   CHECK(bo_live == live);

   agx_win32_variant_cache_stats(&s);
   CHECK(s.stores == 2 && s.entries == 2 && s.hits == 3);
   test_equal_nir_receipts();
   printf("replay OK hits=%llu misses=%llu\n", (unsigned long long)s.hits,
          (unsigned long long)s.misses);

   /* the next process: memory is empty, the disk has the variant; from then on memory answers */
   agx_disk_cache_store(&screen, &fs, &fkey, compiled);
   agx_win32_variant_cache_reset_for_test(AGX_WIN32_VARIANT_CACHE_BUDGET);
   const int gets = disk.gets, puts = disk.puts;
   hit = agx_disk_cache_retrieve(&screen, &fs, &fkey);
   CHECK(hit && disk.gets == gets + 1); same(compiled, hit); agx_win32_free_read_shader(&screen.dev, hit);
   hit = agx_disk_cache_retrieve(&screen, &fs, &fkey);
   CHECK(hit && disk.gets == gets + 1 && disk.puts == puts); same(compiled, hit); agx_win32_free_read_shader(&screen.dev, hit);
   disk_shader_wrong = true; /* what memory holds is this process' own work: not asked again */
   hit = agx_disk_cache_retrieve(&screen, &fs, &fkey);
   CHECK(hit && !disk.rejects); agx_win32_free_read_shader(&screen.dev, hit);
   /* an entry beyond a limit is a miss, frees all it made and does not stay in memory */
   agx_win32_variant_cache_reset_for_test(AGX_WIN32_VARIANT_CACHE_BUDGET);
   const int held = bo_live;
   CHECK(!agx_disk_cache_retrieve(&screen, &fs, &fkey) && !agx_disk_cache_retrieve(&screen, &fs, &fkey));
   agx_win32_variant_cache_stats(&s);
   CHECK(disk.rejects == 2 && !s.entries && bo_live == held);
   disk_shader_wrong = false;
   disk.size = 5; /* a cut entry whose key is right: no shader, no crash */
   agx_win32_variant_cache_reset_for_test(AGX_WIN32_VARIANT_CACHE_BUDGET);
   CHECK(!agx_disk_cache_retrieve(&screen, &fs, &fkey));
   agx_win32_variant_cache_stats(&s);
   CHECK(disk.rejects == 3 && !s.entries);
   return 0;
}
"""


def compile_and_run(tmp, name, sources, includes=(), args=(), defines=()):
    binary = Path(tmp) / name
    subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                    "-Wno-unused-parameter", "-pthread",
                    *("-I" + str(p) for p in includes), *defines,
                    *map(str, sources), "-o", str(binary)], check=True)
    return subprocess.run([str(binary), *args], check=True, capture_output=True,
                          text=True, timeout=60).stdout


class VariantCacheStore(unittest.TestCase):
    def test_store_hits_misses_lru_bound_counters_threads(self):
        with tempfile.TemporaryDirectory(prefix="vcache-store-") as tmp:
            (Path(tmp) / "store_test.c").write_text(STORE_TEST)
            out = compile_and_run(tmp, "store_test", [Path(tmp) / "store_test.c", STORE_C],
                                  includes=[WINSYS])
            self.assertIn("store OK", out)

    def test_two_processes_never_share_entries(self):
        with tempfile.TemporaryDirectory(prefix="vcache-proc-") as tmp:
            (Path(tmp) / "store_test.c").write_text(STORE_TEST)
            out = compile_and_run(tmp, "store_test", [Path(tmp) / "store_test.c", STORE_C],
                                  includes=[WINSYS], args=["store-then-exec"],
                                  )
            self.assertIn("B miss=1 entries=0", out)
            self.assertIn("A hit, B miss", out)

    def test_store_is_process_memory_only(self):
        text = STORE_C.read_text()
        for forbidden in ("fopen", "CreateFile", "MapViewOfFile", "CreateFileMapping",
                          "shm_open", "mmap", "disk_cache"):
            self.assertNotIn(forbidden, text)
        self.assertIn("SRWLOCK", text)

    def test_runtime_closure_links_the_store(self):
        text = CLOSURE.read_text()
        bridges = re.search(r"\nBRIDGES = \((.*?)\)\nGPUVA_BRIDGES", text, re.S).group(1)
        self.assertIn("'agx_win32_variant_cache.c'", bridges)
        gpuva = re.search(r"GPUVA_BRIDGES = tuple\(name for name in BRIDGES if name not in \((.*?)\)\)",
                          text, re.S).group(1)
        self.assertNotIn("agx_win32_variant_cache.c", gpuva)

    def test_hit_receipt_has_the_compile_receipts_switch(self):
        """Installed only where shader statistics are; D3D10 has neither."""
        text = D3D12.read_text()
        for hook, owner in (("ShaderHook", "owner_variant_shader"), ("HitHook", "owner_variant_hit")):
            self.assertIn(f"AgxWin32VariantCache{hook} = AdmissionUmdMeasureEnabled() ? {owner} : NULL;", text)
            self.assertNotIn("AgxWin32VariantCache" + hook, D3D10.read_text())
        self.assertRegex(text, r"static void install_shader_stats\([^)]*\) \{\n[^\n]*!AdmissionUmdMeasureEnabled\(\)\) return;")
        self.assertEqual(text.count('AdmissionUmdDiagnostic("measure-d3d12-cache-hit"'), 1)
        words = re.search(r"enum agx_win32_variant_hit_word \{(.*?)\};", (WINSYS / "agx_win32_variant_cache.h").read_text(), re.S)
        names = re.findall(r"AGX_WIN32_VHIT_\w+", re.sub(r"/\*.*?\*/", "", words.group(1), flags=re.S))
        self.assertEqual((names[-1], len(names) - 1), ("AGX_WIN32_VHIT_WORDS", 10))
        self.assertRegex(text, r"static void owner_variant_hit\([^)]*\) \{\n  UINT words\[10\]")

    def test_owners_report_measure_variant_cache(self):
        for path, install in ((D3D10, "AgxWin32VariantCacheHook=AgxD3d10VariantCacheReceipt;"),
                              (D3D12, "AgxWin32VariantCacheHook = AdmissionUmdMeasureEnabled() ? "
                                      "owner_variant_cache : NULL;")):
            text = path.read_text()
            self.assertIn(install, text)
            self.assertEqual(text.count('AdmissionUmdDiagnostic("measure-variant-cache"'), 1)
            self.assertIn("count!=9u" if path == D3D10 else "count != 9u", text)


class VariantCacheProjection(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls._tmp = tempfile.TemporaryDirectory(prefix="vcache-projection-")
        cls.out = project(Path(cls._tmp.name) / "out")

    @classmethod
    def tearDownClass(cls):
        cls._tmp.cleanup()

    def setUp(self):
        if self.out is None:
            self.skipTest("reference Mesa tree not available")

    def read(self, relative):
        return (self.out / relative).read_text()

    def test_projection_routes_store_and_retrieve(self):
        cache = self.read("src/gallium/drivers/asahi/agx_disk_cache.c")
        header = self.read("src/gallium/drivers/asahi/agx_disk_cache.h")
        state = self.read("src/gallium/drivers/asahi/agx_state.c")
        self.assertIn('#include "agx_win32_variant_cache.h"', cache)
        self.assertIn("agx_win32_variant_cache_put(data, size, blob.data, blob.size, &origin)",
                      function(cache, "agx_disk_cache_store"))
        self.assertIn("agx_win32_variant_cache_get(data, size, uncompiled->nir_blake3",
                      function(cache, "agx_disk_cache_retrieve"))
        self.assertNotIn("ENABLE_SHADER_CACHE", function(cache, "agx_disk_cache_store"))
        self.assertNotIn("ENABLE_SHADER_CACHE", function(cache, "agx_disk_cache_retrieve"))
        self.assertIn("void agx_disk_cache_store(struct agx_screen *screen,", header)
        variant = function(state, "agx_get_shader_variant")
        self.assertIn("agx_disk_cache_retrieve(screen, so, key)", variant)
        self.assertIn("agx_disk_cache_store(screen, so, key, compiled);", variant)
        self.assertLess(variant.index("if (!compiled)"), variant.index("agx_disk_cache_store"))

    def test_no_filesystem_cache(self):
        pipe = self.read("src/gallium/drivers/asahi/agx_pipe.c")
        self.assertNotIn("agx_disk_cache_init(agx_screen);", pipe)
        self.assertIn("original.replace('   agx_disk_cache_init(agx_screen);','')", LIFECYCLE.read_text())
        cache = self.read("src/gallium/drivers/asahi/agx_disk_cache.c")
        for name in ("agx_disk_cache_store", "agx_disk_cache_retrieve"):
            body = function(cache, name)
            self.assertNotIn("disk_cache_put", body)
            self.assertNotIn("disk_cache_get", body)

    def test_projected_cache_replays_on_host(self):
        mesa = local_tree("reference", "mesa")
        cache = self.read("src/gallium/drivers/asahi/agx_disk_cache.c")
        start = cache.index("#define AGX_WIN32_VARIANT_KEY_MAX")
        end = cache.index("static void\nwrite_shader(")
        pieces = [cache[start:end]]
        for name in ("write_shader", "read_shader", "agx_disk_cache_store", "agx_disk_cache_retrieve"):
            pieces.append(function(cache, name))
        with tempfile.TemporaryDirectory(prefix="vcache-replay-") as tmp:
            (Path(tmp) / "projected.inc").write_text("\n\n".join(pieces) + "\n")
            (Path(tmp) / "replay.c").write_text(REPLAY_SHIM)
            # Mesa's own blob.c, built as Mesa builds it (no -Werror)
            blob = Path(tmp) / "blob.o"
            subprocess.run([CC, "-std=c11", "-c", "-I" + str(mesa / "src"), "-I" + str(mesa / "include"),
                            "-I" + str(mesa / "src/util"), str(mesa / "src/util/blob.c"),
                            "-o", str(blob)], check=True)
            out = compile_and_run(tmp, "replay",
                                  [Path(tmp) / "replay.c", STORE_C, blob],
                                  includes=[Path(tmp), WINSYS, mesa / "src", mesa / "include",
                                            mesa / "src/util"])
            self.assertIn("replay OK", out)
            self.assertIn("equal NIR: one compile row, one hit row", out)


# Compile-time sources: everything agx_compile_variant can build a program
# from. A definition is keyed by its name; an identifier naming another
# definition is an edge (NIR passes are passed by name, not called).
COMPILE_SOURCES = ("src/asahi/compiler/*.c", "src/asahi/compiler/*.h",
                   "src/asahi/lib/*.c", "src/asahi/lib/*.h",
                   "src/asahi/libagx/*.cl", "src/asahi/libagx/*.h",
                   "src/poly/*.h", "src/poly/nir/*.c", "src/poly/nir/*.h",
                   "src/poly/cl/*.cl", "src/poly/cl/*.h",
                   "src/gallium/drivers/asahi/*.c", "src/gallium/drivers/asahi/*.h")
SINK_MACRO = re.compile(r"\b(AGX_ZERO_PAGE_ADDRESS|AGX_SCRATCH_PAGE_ADDRESS|agx_win32_(zero|scratch)_page_va)\b")
SINK_INTRINSIC = re.compile(r"\b(nir_load_ro_sink_address_poly|nir_ro_to_rw_poly)\b")
KEYWORDS = {"if", "for", "while", "switch", "return", "sizeof", "do", "else"}


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    return re.sub(r"//[^\n]*", " ", text)


def definitions(text):
    """{name: body} of the function definitions of one comment-free C/CL file."""
    out = {}
    for m in re.finditer(r"^(?:[A-Za-z_][^;{}#\n]*?[\s*])?([A-Za-z_]\w*)\(", text, re.M):
        name, pos, depth = m.group(1), m.end(), 1
        if name in KEYWORDS:
            continue
        while depth and pos < len(text):
            depth += {"(": 1, ")": -1}.get(text[pos], 0)
            pos += 1
        opening = re.match(r"\s*\{", text[pos:])
        if not opening:
            continue
        start = pos = pos + opening.end()
        depth = 1
        while depth and pos < len(text):
            depth += {"{": 1, "}": -1}.get(text[pos], 0)
            pos += 1
        out[name] = out.get(name, "") + text[start:pos - 1]
    # KERNEL(n) entry points and macro-generated names stay out: they are
    # driver programs, never a pass or library call of a variant compile.
    return out


def reachable(graph, roots):
    seen, todo, parent = set(), list(roots), {}
    while todo:
        name = todo.pop()
        if name in seen:
            continue
        seen.add(name)
        for callee in set(re.findall(r"\b[A-Za-z_]\w*\b", graph.get(name, ""))):
            if callee in graph and callee not in seen:
                parent.setdefault(callee, name)
                todo.append(callee)
    return seen, parent


def path_to(name, parent):
    steps = [name]
    while steps[-1] in parent and len(steps) < 40:
        steps.append(parent[steps[-1]])
    return " <- ".join(steps)


def sink_leaks(graph, cl_functions):
    """Ways a cached variant could carry a device's zero/scratch page address.

    The addresses are per device (EXP1069) and are immediates in the binary;
    the cache outlives the device and its key does not name them, so a hit in
    a second device would read the first device's memory without an error.
    """
    leaks = []
    variant = graph["agx_compile_variant"]
    gs = re.search(r"\} else if \(nir->info\.stage == MESA_SHADER_GEOMETRY\) \{(.*?)"
                   r"\} else if \(nir->info\.stage == MESA_SHADER_FRAGMENT\)", variant, re.S)
    if not gs:
        return ["agx_compile_variant: the GEOMETRY branch moved"]
    # GEOMETRY (and the count/copy/pre-GS programs only it creates) is never
    # stored: its lowering is the one branch allowed to emit a sink address.
    cached = dict(graph)
    cached["agx_compile_variant"] = variant.replace(gs.group(1), "")
    seen, parent = reachable(cached, ("agx_compile_variant", "agx_shader_initialize"))
    for name in sorted(seen):
        body = cached[name]
        if SINK_INTRINSIC.search(body):
            leaks.append("sink intrinsic in a cached variant: " + path_to(name, parent))
        # lower_sink_address is the lowering of the intrinsics above: without
        # one in the program it emits nothing. CL sees Mesa's constants.
        if SINK_MACRO.search(body) and name != "lower_sink_address" and name not in cl_functions:
            leaks.append("sink address in a cached variant: " + path_to(name, parent))
    # Only a variant may be stored: no kernel, meta or auxiliary program.
    for callee, allowed in (("agx_disk_cache_store", {"agx_get_shader_variant"}),
                            ("agx_win32_variant_cache_put", {"agx_disk_cache_store", "agx_disk_cache_retrieve"})):
        callers = {n for n, b in graph.items() if re.search(r"\b" + callee + r"\b", b)}
        if callers != allowed:
            leaks.append(f"{callee} is reached from {sorted(callers)}, expected {sorted(allowed)}")
    # retrieve puts one thing only: what the disk gave for the same key. And the
    # disk has native code from agx_disk_cache_store alone, so it has no more
    # than the memory store was allowed to keep.
    retrieve = graph.get("agx_disk_cache_retrieve", "")
    if not (retrieve.count("agx_win32_variant_cache_put") == 1 and
            re.search(r"const bool disk = !buffer;\s*if \(disk\)\s*"
                      r"buffer = agx_win32_disk_get\(AGX_WIN32_DISK_NATIVE, data, size, &blob_size\);", retrieve) and
            re.search(r"if \(disk && binary\)\s*agx_win32_variant_cache_put\(data, size, buffer, blob_size, &origin\);",
                      retrieve)):
        leaks.append("agx_disk_cache_retrieve stores something else than the disk's entry")
    native = {n for n, b in graph.items() if re.search(r"agx_win32_disk_put\(\s*AGX_WIN32_DISK_NATIVE", b)}
    if native != {"agx_disk_cache_store"}:
        leaks.append(f"native code goes to the disk from {sorted(native)}")
    # agx_win32_variant_key gives GEOMETRY no key, and no key means no put.
    key = graph.get("agx_win32_variant_key", "")
    if not re.search(r"type == MESA_SHADER_GEOMETRY\)\s*return 0;", key):
        leaks.append("agx_win32_variant_key does not refuse GEOMETRY")
    if not re.search(r"size = agx_win32_variant_key\([^;]*;\s*if \(!size\)\s*return;.*"
                     r"agx_win32_variant_cache_put\(data, size,", graph.get("agx_disk_cache_store", ""), re.S):
        leaks.append("agx_disk_cache_store puts without a key")
    return leaks


class VariantCacheDeviceAddresses(unittest.TestCase):
    """No program carrying a per-device zero/scratch page address is stored."""

    @classmethod
    def setUpClass(cls):
        cls._tmp = tempfile.TemporaryDirectory(prefix="vcache-sink-")
        cls.out = project(Path(cls._tmp.name) / "out")
        cls.graph, cls.cl = {}, set()
        if cls.out is None:
            return
        mesa = local_tree("reference", "mesa")
        files = {}
        for base in (mesa, cls.out):               # the projection wins
            for pattern in COMPILE_SOURCES:
                files.update((p.relative_to(base), p) for p in base.glob(pattern))
        for relative, path in files.items():
            found = definitions(strip_comments(path.read_text(errors="replace")))
            for name, body in found.items():
                cls.graph[name] = cls.graph.get(name, "") + body
            if "libagx" in relative.parts or relative.parts[1:2] == ("poly",) and "nir" not in relative.parts:
                cls.cl.update(found)

    @classmethod
    def tearDownClass(cls):
        cls._tmp.cleanup()

    def setUp(self):
        if self.out is None:
            self.skipTest("reference Mesa tree not available")

    def planted(self, name, old, new):
        graph = dict(self.graph)
        self.assertIn(old, graph[name])
        graph[name] = graph[name].replace(old, new, 1)
        return sink_leaks(graph, self.cl)

    def test_no_sink_address_reaches_the_store(self):
        self.assertEqual(sink_leaks(self.graph, self.cl), [])

    def test_the_scan_sees_the_code_it_judges(self):
        """An empty or broken graph must not pass as 'no leak'."""
        self.assertTrue(SINK_INTRINSIC.search(self.graph["poly_index_buffer"]))
        self.assertTrue(SINK_MACRO.search(self.graph["lower_sink_address"]))
        seen, _ = reachable(self.graph, ("agx_compile_variant", "agx_shader_initialize"))
        for name in ("agx_compile_nir", "agx_compile_shader_nir", "lower_sink_address",
                     "poly_nir_lower_gs", "poly_nir_lower_vs_before_gs", "poly_nir_lower_tcs",
                     "poly_nir_lower_tes", "poly_load_index", "libagx_txs",
                     "agx_nir_lower_fs_output_to_epilog"):
            self.assertIn(name, seen)

    def test_offline_kernels_see_the_constant_page(self):
        """CL library code is generated without _WIN32: a constant, not a VA."""
        abi = (self.out / "src/asahi/lib/agx_abi.h").read_text()
        self.assertRegex(abi, r"#else\n#define AGX_ZERO_PAGE_ADDRESS \(\(\(uint64_t\)1\) << 32\)\n#endif")

    def test_planted_leaks_are_found(self):
        address, intrinsic = "sink address in a cached variant", "sink intrinsic in a cached variant"
        cases = (
            # the software-VS index load starts using the sink
            ("poly_load_index", "id = 0;", "id = 0; index_buffer = poly_index_buffer(index_buffer, 0, 0, 4);",
             intrinsic + ": poly_index_buffer"),
            # a pass of an ordinary variant emits the address itself
            ("agx_nir_lower_sample_mask", "", "nir_imm_int64(b, AGX_SCRATCH_PAGE_ADDRESS);",
             address + ": agx_nir_lower_sample_mask"),
            # tessellation control gains a read-write sink
            ("poly_nir_lower_tcs", "", "nir_ro_to_rw_poly(b, x);", intrinsic + ": poly_nir_lower_tcs"),
            # the geometry lowering moves into the vertex branch
            ("agx_compile_variant", "NIR_PASS(_, nir, poly_nir_lower_vs_before_gs);",
             "NIR_PASS(_, nir, poly_nir_lower_gs, &gs_count, &gs_copy, &pre_gs, &gs_info);",
             intrinsic + ": poly_pre_gs"),
            # a driver kernel or meta shader is stored
            ("agx_build_meta_shader_internal", "", "agx_disk_cache_store(screen, so, key, shader);",
             "agx_disk_cache_store is reached from"),
            ("agx_compile_nir", "", "agx_win32_variant_cache_put(data, size, blob, n);",
             "agx_win32_variant_cache_put is reached from"),
            # geometry becomes cacheable
            ("agx_win32_variant_key", "MESA_SHADER_GEOMETRY", "MESA_SHADER_TASK",
             "agx_win32_variant_key does not refuse GEOMETRY"),
            ("agx_disk_cache_store", "if (!size)", "if (0)", "agx_disk_cache_store puts without a key"),
            # what is not the disk's entry gets into the store, and the other way round
            ("agx_disk_cache_retrieve", "buffer = agx_win32_disk_get(", "buffer = compile_again(",
             "agx_disk_cache_retrieve stores something else"),
            ("agx_compile_nir", "", "agx_win32_disk_put(AGX_WIN32_DISK_NATIVE, data, size, blob, n);",
             "native code goes to the disk from"),
        )
        clean = sink_leaks(self.graph, self.cl)
        for name, old, new, expected in cases:
            with self.subTest(function=name):
                found = [leak for leak in self.planted(name, old, new) if leak not in clean]
                self.assertTrue(any(leak.startswith(expected) for leak in found), found)


if __name__ == "__main__":
    unittest.main()
