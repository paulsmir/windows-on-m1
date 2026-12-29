/* The projected agx_state.c on real programs (tests/test_pass_store.py): a
 * shader created from a pass record must be the shader the passes give.
 * usage: pass_store_fixture <file>[,uavs,cbvs]...   (hex root view masks)
 *        pass_store_fixture --keys <file>
 *        pass_store_fixture --disk <store> <file>[,uavs,cbvs]...
 *           (tests/test_disk_cache.py: one process run; the runtime's cache is
 *           the file <store>)
 *        pass_store_fixture --differ <file>...   a wrong record must be seen
 *        pass_store_fixture --forge <file>...
 *           entries with a right checksum and a count, an index or an offset
 *           beyond its limit: each is a miss, the shader is the right one
 * PASS_STORE_FLAGS: gl (a context of the OpenGL library: no robustness),
 * bindful (APPLE_AGX_D3D12_CRAWL_BINDFUL), xfb (each vertex shader gets one
 * stream output).
 * One line per program: a digest of all that its creation and its variants
 * hold. TIME: microseconds of a creation with the passes and with the record. */
#include "gallium/drivers/asahi/agx_state.c"
#include "agx_win32_variant_cache.c"

#include <time.h>
#include "agx_dxil_to_nir.h"
#include "dxbc_translation_cache.h"
#include "dxbc_to_nir.h"

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s (%s)\n", __LINE__, #x, name); exit(1); } } while (0)
static const char *name = "";

struct agx_bo *AgxWin32AsahiShaderCode(struct agx_device *dev, size_t bytes, const char *label, unsigned *offset)
{
   (void)dev; (void)label;
   struct agx_bo *bo = calloc(1, sizeof(*bo));
   bo->_map = calloc(1, bytes);
   bo->size = bytes;
   *offset = 0;
   return bo;
}
void agx_bo_unreference(struct agx_device *dev, struct agx_bo *bo)
{
   (void)dev;
   if (bo) { free(bo->_map); free(bo); }
}
unsigned (*AgxWin32WaitBeginHook)(unsigned site);
void (*AgxWin32WaitEndHook)(unsigned token);
struct agx_device_key agx_gather_device_key(struct agx_device *dev)
{
   (void)dev; /* M1: one cluster, one die; the Windows build keeps soft faults out of the compiler's key */
   return (struct agx_device_key){.needs_g13x_coherency = U_TRISTATE_NO, .soft_fault = false};
}
static struct agx_screen screen;
static struct agx_context *ctx;
static AGX_WIN32_ASAHI_BACKEND backend;

static const char *flags = "";
static bool through_store; /* translate as the D3D12 owner does */
static nir_shader *load(const char *arg)
{
   if (!strcmp(arg, "empty-fs")) { /* D3D12's null pixel shader: a program of no bytes */
      nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, &agx_nir_options, "empty");
      return b.shader;
   }
   char path[1024];
   unsigned uavs = 0, cbvs = 0;
   const size_t n = strcspn(arg, ",");
   snprintf(path, sizeof(path), "%.*s", (int)n, arg);
   if (arg[n]) sscanf(arg + n, ",%x,%x", &uavs, &cbvs);
   FILE *f = fopen(path, "rb");
   CHECK(f);
   fseek(f, 0, SEEK_END);
   const size_t size = (size_t)ftell(f);
   rewind(f);
   uint32_t *bytes = calloc(1, size + 4);
   CHECK(fread(bytes, 1, size, f) == size);
   fclose(f);
   static const uint32_t limits[DXBC_BINDING_KIND_COUNT] = {14, 128 | DXBC_BINDING_HEAP_RANGES,
      8 | DXBC_BINDING_HEAP_RANGES, 16 | DXBC_BINDING_HEAP_RANGES};
   const void *shex = NULL;
   uint32_t shex_bytes = 0;
   nir_shader *nir = NULL;
   struct dxbc_binding_map map;
   const bool container = size >= 4 && !memcmp(bytes, "DXBC", 4) &&
      (dxbc_container_find_chunk(bytes, size, DXBC_FOURCC('S', 'H', 'E', 'X'), &shex, &shex_bytes) ||
       dxbc_container_find_chunk(bytes, size, DXBC_FOURCC('S', 'H', 'D', 'R'), &shex, &shex_bytes));
   struct dxbc_translation_input in = {.tokens = container ? shex : bytes, .bytes = container ? shex_bytes : size,
                                       .limits = limits, .options = &agx_nir_options};
   if (through_store) { /* the owner knows the stage; here the kind in the version word */
      const void *part = in.tokens;
      if (!container && !memcmp(bytes, "DXBC", 4))
         (void)dxbc_container_find_chunk(bytes, size, DXBC_FOURCC('D', 'X', 'I', 'L'), &part, &shex_bytes);
      const uint32_t kind = *(const uint32_t *)part >> 16;
      static const uint32_t stages[] = {MESA_SHADER_FRAGMENT, MESA_SHADER_VERTEX, MESA_SHADER_GEOMETRY,
                                        MESA_SHADER_TESS_CTRL, MESA_SHADER_TESS_EVAL, MESA_SHADER_COMPUTE};
      if (kind < ARRAY_SIZE(stages)) in.stage = stages[kind];
      nir = dxbc_translation_cache_get(&in, &map);
   }
   const bool translated = !nir;
   if (nir) {
   } else if (container) {
      struct dxbc_nir_error err;
      nir = dxbc_translate_tokens_bindings(shex, &agx_nir_options, limits, &map, &err);
   } else {
      struct agx_dxil_nir_result r;
      if (agx_dxil_to_nir(bytes, size, limits, &agx_nir_options, &r) == AGX_DXIL_NIR_OK) {
         nir = r.nir;
         map = r.bindings;
      }
   }
   if (through_store && translated && nir && nir->info.stage == in.stage) dxbc_translation_cache_put(&in, nir, &map);
   free(bytes);
   if (!nir) return NULL;
   dxbc_nir_mark_root_views(nir, cbvs, uavs, NULL);
   if (nir->info.stage == MESA_SHADER_FRAGMENT) dxbc_nir_lower_fragment_position(nir);
   if (nir->info.stage == MESA_SHADER_VERTEX && strstr(flags, "xfb")) {
      nir->xfb_info = rzalloc_size(nir, nir_xfb_info_size(1));
      nir->xfb_info->buffers_written = nir->xfb_info->streams_written = 1;
      nir->xfb_info->buffers[0].stride = 16;
      nir->xfb_info->buffers[0].varying_count = nir->xfb_info->output_count = 1;
      nir->xfb_info->outputs[0].location = VARYING_SLOT_POS;
      nir->xfb_info->outputs[0].component_mask = 0xf;
      nir->info.xfb_stride[0] = 4;
   }
   return nir;
}

static struct agx_uncompiled_shader *create(const nir_shader *nir)
{
   nir_shader *copy = nir_shader_clone(NULL, nir);
   if (nir->info.stage == MESA_SHADER_COMPUTE) {
      struct pipe_compute_state state = {.ir_type = PIPE_SHADER_IR_NIR, .prog = copy};
      return agx_create_compute_state(&ctx->base, &state);
   }
   struct pipe_shader_state state = {.type = PIPE_SHADER_IR_NIR, .ir.nir = copy};
   return agx_create_shader_state(&ctx->base, &state);
}

static void add(struct mesa_blake3 *h, const void *data, size_t size) { _mesa_blake3_update(h, data, size); }
static void digest_part(struct mesa_blake3 *h, const struct agx_compiled_shader *c)
{
   if (!c) { add(h, "none", 4); return; }
   add(h, &c->b.info, sizeof(c->b.info));
   add(h, c->bo ? (uint8_t *)c->bo->_map + c->bo_offset : (uint8_t *)c->b.binary, c->b.info.binary_size);
   add(h, &c->uvs, sizeof(c->uvs));
   add(h, c->attrib_components_read, sizeof(c->attrib_components_read));
   add(h, &c->epilog_key, sizeof(c->epilog_key));
   add(h, c->push, sizeof(c->push[0]) * c->push_range_count);
   digest_part(h, c->gs_count);
   digest_part(h, c->pre_gs);
   digest_part(h, c->gs_copy);
}
/* what a shader and its variants are, the ones a draw asks for later included */
static void digest(struct agx_uncompiled_shader *so, uint8_t out[32])
{
   struct mesa_blake3 h;
   _mesa_blake3_init(&h);
   add(&h, so->nir_blake3, sizeof(so->nir_blake3));
   add(&h, &so->info, sizeof(so->info));
   add(&h, &so->type, sizeof(so->type));
   add(&h, so->xfb_strides, sizeof(so->xfb_strides));
   add(&h, &so->has_xfb_info, 1);
   add(&h, &so->uses_bindless_samplers, 1);
   add(&h, &so->tess, sizeof(so->tess));
   add(&h, so->early_serialized_nir.data, so->early_serialized_nir.size);
   for (unsigned i = 0; i < 3; ++i) {
      union asahi_shader_key key = {0};
      if (so->type == MESA_SHADER_VERTEX || so->type == MESA_SHADER_TESS_EVAL) key.vs.hw = i & 1;
      else if (so->type == MESA_SHADER_FRAGMENT) {
         key.fs.nr_samples = i == 2 ? 4 : 1;
         for (unsigned k = 0; i && k < 8; ++k) key.fs.rt_formats[k] = PIPE_FORMAT_R8G8B8A8_UNORM;
      } else if (i) break;
      struct hash_entry *kept = _mesa_hash_table_search(so->variants, &key);
      digest_part(&h, kept ? kept->data : agx_get_shader_variant(&screen, &ctx->base, so, &key));
   }
   _mesa_blake3_final(&h, out);
}
static void forget_variants(void) { while (oldest) evict_oldest(); }
static double now(void)
{
   struct timespec t;
   clock_gettime(CLOCK_MONOTONIC, &t);
   return (double)t.tv_sec * 1e6 + (double)t.tv_nsec / 1e3;
}

static void keys(const char *arg)
{
   nir_shader *nir = load(arg);
   uint32_t a[AGX_WIN32_PASS_WORDS], b[AGX_WIN32_PASS_WORDS];
   CHECK(nir && nir->info.stage == MESA_SHADER_FRAGMENT);
   create(nir);
#define MISS(change, back) do { change; agx_win32_pass_store_stats(a); create(nir); agx_win32_pass_store_stats(b); back; \
      CHECK(b[AGX_WIN32_PASS_LOOKUPS] == a[AGX_WIN32_PASS_LOOKUPS] + 1 && b[AGX_WIN32_PASS_HITS] == a[AGX_WIN32_PASS_HITS]); } while (0)
   MISS(ctx->support_lod_bias = false, ctx->support_lod_bias = true);
   MISS(ctx->robust = false, ctx->robust = true);
   MISS(ctx->windows_d3d_robust = false, ctx->windows_d3d_robust = true);
   MISS(screen.dev.debug = AGX_DBG_NO16, screen.dev.debug = 0);
   MISS(screen.dev.params.features = 0, screen.dev.params.features = DRM_ASAHI_FEATURE_SOFT_FAULTS);
   MISS(backend.D3dCrawlBindful = 1, backend.D3dCrawlBindful = 0);
   MISS(nir->info.num_textures++, nir->info.num_textures--);
   agx_win32_pass_store_stats(a);
   create(nir);
   agx_win32_pass_store_stats(b);
   CHECK(b[AGX_WIN32_PASS_HITS] == a[AGX_WIN32_PASS_HITS] + 1);

   /* bounded, least recently used first: four keys of one set, a fifth */
   uint8_t key[32] = {7}, record[8] = {0};
   agx_win32_variant_cache_reset_for_test(AGX_WIN32_VARIANT_CACHE_BUDGET);
   for (unsigned i = 0; i < 5; ++i) {
      key[31] = 0; key[30] = 1;
      if (i == 4) CHECK(agx_win32_pass_store_get(key, record, sizeof(record)) && record[0] == 100);
      key[31] = (uint8_t)i;
      record[0] = (uint8_t)(100 + i);
      agx_win32_pass_store_put(key, record, sizeof(record));
   }
   for (unsigned i = 0; i < 5; ++i) {
      key[31] = (uint8_t)i;
      CHECK(agx_win32_pass_store_get(key, record, sizeof(record)) == (i != 1));
      CHECK(i == 1 || record[0] == 100 + i);
   }
   CHECK(!agx_win32_pass_store_get(key, record, sizeof(record) - 1)); /* another layout */
   for (unsigned i = 0; i < 3 * AGX_WIN32_PASS_RECORDS; ++i) {
      memcpy(key, &i, sizeof(i));
      agx_win32_pass_store_put(key, record, sizeof(record));
   }
   agx_win32_pass_store_stats(b);
   CHECK(b[AGX_WIN32_PASS_ENTRIES] == AGX_WIN32_PASS_RECORDS && b[AGX_WIN32_PASS_EVICTIONS]);
   printf("KEYS OK table %zu bytes\n", sizeof(pass_records));
}

static unsigned rows, last_rows;
static void count_row(const uint32_t *values, unsigned count)
{
   CHECK(count == AGX_WIN32_PASS_WORDS);
   ++rows;
   last_rows += values[AGX_WIN32_PASS_LAST];
}
/* One changed byte in each field of a record: found by the late run and, with
 * APPLE_AGX_D3D12_PASS_CACHE_CHECK=1, at the hit; the shader is right after. */
static void differ(const char *arg)
{
#define FIELD(f) {#f, offsetof(struct agx_win32_pass_record, f), sizeof(((struct agx_win32_pass_record *)0)->f)}
   static const struct { const char *name; size_t at, size; } fields[] = {FIELD(nir_blake3), FIELD(info),
      FIELD(xfb_strides), FIELD(type), FIELD(crawl_bindful), FIELD(has_xfb_info), FIELD(uses_bindless_samplers)};
   uint8_t d[2][32];
   uint32_t a[AGX_WIN32_PASS_WORDS], b[AGX_WIN32_PASS_WORDS];
   const bool check = agx_win32_pass_store_check();
   nir_shader *nir = load(arg);
   CHECK(nir && nir->info.stage != MESA_SHADER_GEOMETRY);
   agx_win32_variant_cache_reset_for_test(AGX_WIN32_VARIANT_CACHE_BUDGET);
   AgxWin32PassStoreHook = count_row;
   struct agx_uncompiled_shader *so = create(nir);
   digest(so, d[0]);
   struct pass_record *record = NULL;
   for (unsigned i = 0; i < AGX_WIN32_PASS_RECORDS / PASS_WAYS; ++i)
      for (unsigned k = 0; k < PASS_WAYS; ++k)
         if (pass_records[i][k].used) { CHECK(!record); record = &pass_records[i][k]; }
   CHECK(record && record->size == sizeof(struct agx_win32_pass_record));
   size_t covered = 0;
   for (unsigned f = 0; f < ARRAY_SIZE(fields); ++f) {
      covered += fields[f].size;
      for (size_t i = 0; i < fields[f].size; ++i) {
         if (!check && !strcmp(fields[f].name, "crawl_bindful")) continue; /* only a receipt's count: at the hit */
         name = fields[f].name;
         agx_win32_pass_store_stats(a);
         const unsigned before = rows;
         struct agx_uncompiled_shader *again;
         if (check) {
            record->data[fields[f].at + i] ^= 1;
            again = create(nir);
         } else {
            struct agx_win32_pass_record wrong;
            again = create(nir);
            agx_win32_pass_record_fill(&wrong, again, 0);
            ((uint8_t *)&wrong)[fields[f].at + i] ^= 1;
            agx_win32_pass_record_apply(again, &wrong);
            agx_win32_shader_passes_late(&screen.dev, again);
         }
         agx_win32_pass_store_stats(b);
         CHECK(b[AGX_WIN32_PASS_HITS] == a[AGX_WIN32_PASS_HITS] + 1);
         CHECK(b[AGX_WIN32_PASS_LATE] == a[AGX_WIN32_PASS_LATE] + 1);
         CHECK(b[AGX_WIN32_PASS_DIFFER] == a[AGX_WIN32_PASS_DIFFER] + 1);
         CHECK(b[AGX_WIN32_PASS_DIFFER] > 64 || rows > before); /* told at once */
         digest(again, d[1]);
         CHECK(!memcmp(d[0], d[1], 32));
         struct agx_uncompiled_shader *right = create(nir); /* the record is right (again) */
         if (!check) agx_win32_shader_passes_late(&screen.dev, right);
         agx_win32_pass_store_stats(a);
         CHECK(a[AGX_WIN32_PASS_LATE] == b[AGX_WIN32_PASS_LATE] + 1 && a[AGX_WIN32_PASS_DIFFER] == b[AGX_WIN32_PASS_DIFFER]);
      }
   }
   name = "record";
   CHECK(covered + 2 == sizeof(struct agx_win32_pass_record)); /* every field, and zero[2] */
   /* the last row: once, never for a lock a dead thread owns */
   const unsigned was = rows;
   CHECK(!last_rows);
   pthread_mutex_lock(&cache_lock);
   agx_win32_pass_store_last();
   pthread_mutex_unlock(&cache_lock);
   CHECK(rows == was);
   agx_win32_pass_store_last();
   CHECK(rows == was + 1 && last_rows == 1);
   last_rows = 0;
   agx_win32_variant_cache_reset_for_test(AGX_WIN32_VARIANT_CACHE_BUDGET);
   agx_win32_pass_store_last(); /* no shader was made */
   CHECK(rows == was + 1);
   printf("DIFFER OK %s %u\n", _mesa_shader_stage_to_abbrev(nir->info.stage), so->has_xfb_info);
}

/* a runtime cache that outlives the process */
static struct { uint8_t *key, *value; size_t key_size, value_size; } kept_entry[8192];
static unsigned kept_entries;
static uint32_t chosen = AGX_WIN32_DISK_ALL;
static int kept_get(void *user, enum agx_win32_disk_kind kind, const uint8_t hash[16], const void *key, size_t key_size, void *value, size_t *value_size)
{
   uint32_t named;
   memcpy(&named, (const uint8_t *)key + 8, sizeof(named)); /* the kind in the key itself */
   CHECK(named == (uint32_t)kind && (chosen & AGX_WIN32_DISK_BIT(kind)));
   (void)user; (void)hash;
   for (unsigned i = 0; i < kept_entries; ++i) {
      if (kept_entry[i].key_size != key_size || memcmp(kept_entry[i].key, key, key_size)) continue;
      if (value) memcpy(value, kept_entry[i].value, kept_entry[i].value_size);
      *value_size = kept_entry[i].value_size;
      return 0;
   }
   return 1;
}
static int kept_store(void *user, enum agx_win32_disk_kind kind, const uint8_t hash[16], const void *key, size_t key_size, const void *value, size_t value_size)
{
   (void)user; (void)kind; (void)hash;
   CHECK(kept_entries < ARRAY_SIZE(kept_entry));
   kept_entry[kept_entries].key = malloc(key_size);
   memcpy(kept_entry[kept_entries].key, key, kept_entry[kept_entries].key_size = key_size);
   kept_entry[kept_entries].value = malloc(value_size);
   memcpy(kept_entry[kept_entries].value, value, kept_entry[kept_entries].value_size = value_size);
   ++kept_entries;
   return 0;
}
static int drop_store(void *user, enum agx_win32_disk_kind kind, const uint8_t hash[16], const void *key, size_t key_size, const void *value, size_t value_size)
{
   (void)user; (void)kind; (void)hash; (void)key; (void)key_size; (void)value; (void)value_size;
   return 0;
}
static void disk_sum(uint32_t sum[AGX_WIN32_DISK_WORDS])
{
   uint32_t s[AGX_WIN32_DISK_WORDS];
   memset(sum, 0, sizeof(s));
   for (unsigned kind = 1; kind <= AGX_WIN32_DISK_KINDS; ++kind) {
      agx_win32_disk_stats(kind, s);
      for (unsigned i = 0; i < AGX_WIN32_DISK_WORDS; ++i) sum[i] += s[i];
   }
}
/* Every program created and compiled once inside its scope; then what the runtime's cache answered. */
static void disk_run(const char *path, int argc, char **argv)
{
   if (getenv("FIXTURE_KINDS")) chosen = (uint32_t)atoi(getenv("FIXTURE_KINDS"));
   const struct agx_win32_disk_runtime runtime = {kept_get, kept_store, NULL, chosen};
   FILE *f = fopen(path, "rb");
   size_t sizes[2];
   while (f && fread(sizes, sizeof(sizes), 1, f) == 1) {
      uint8_t *data = malloc(sizes[0] + sizes[1]);
      CHECK(fread(data, 1, sizes[0] + sizes[1], f) == sizes[0] + sizes[1]);
      kept_store(NULL, AGX_WIN32_DISK_NATIVE, NULL, data, sizes[0], data + sizes[0], sizes[1]);
      free(data);
   }
   if (f) fclose(f);
   agx_win32_disk_identity("fixture", 7);
   through_store = true;
   double us = 0;
   uint32_t late = 0, wrong = 0;
   for (int i = 0; i < argc; ++i) {
      struct agx_win32_disk_scope scope;
      uint8_t d[32];
      name = argv[i];
      const double from = now();
      agx_win32_disk_scope_begin(&scope, &runtime);
      nir_shader *nir = load(argv[i]);
      struct agx_uncompiled_shader *so = nir ? create(nir) : NULL;
      us += now() - from;
      if (so) digest(so, d);
      agx_win32_disk_scope_end(&scope);
      if (!so) continue;
      printf("%s %s ", argv[i], _mesa_shader_stage_to_abbrev(nir->info.stage));
      for (unsigned k = 0; k < 32; ++k) printf("%02x", d[k]);
      printf(" DISK\n");
      uint32_t p[AGX_WIN32_PASS_WORDS];
      agx_win32_pass_store_stats(p);
      late += p[AGX_WIN32_PASS_LATE];
      wrong += p[AGX_WIN32_PASS_DIFFER];
      /* nothing kept in memory between programs: only the runtime's cache */
      agx_win32_variant_cache_reset_for_test(AGX_WIN32_VARIANT_CACHE_BUDGET);
      dxbc_translation_cache_reset_for_test(DXBC_TRANSLATION_CACHE_BUDGET);
   }
   uint32_t s[AGX_WIN32_DISK_WORDS];
   for (unsigned kind = 1; kind <= AGX_WIN32_DISK_KINDS; ++kind) {
      agx_win32_disk_stats(kind, s);
      printf("KIND %u gets %u hits %u bad %u stores %u read %u written %u\n", kind, s[0], s[1], s[2], s[3], s[5], s[6]);
   }
   disk_sum(s);
   printf("RUNTIME gets %u hits %u bad %u stores %u KB %u ms %.1f late %u differ %u\n", s[0], s[1], s[2], s[3], (s[5] + s[6]) / 1024, us / 1e3, late, wrong);
   f = fopen(path, "wb");
   CHECK(f);
   for (unsigned i = 0; i < kept_entries; ++i) {
      sizes[0] = kept_entry[i].key_size;
      sizes[1] = kept_entry[i].value_size;
      CHECK(fwrite(sizes, sizeof(sizes), 1, f) == 1 && fwrite(kept_entry[i].key, 1, sizes[0], f) == sizes[0] &&
            fwrite(kept_entry[i].value, 1, sizes[1], f) == sizes[1]);
   }
   CHECK(!fclose(f));
}

/* agx_win32_disk_cache.c: struct disk_header, then struct disk_key and the caller's key, then the value */
enum { FORGE_SUM = 32, FORGE_HEAD = 56, FORGE_KIND = 8, FORGE_VALUE_SIZE = 48 };
static uint32_t forge_kind(unsigned i)
{
   uint32_t kind;
   memcpy(&kind, kept_entry[i].key + FORGE_KIND, sizeof(kind));
   return kind;
}
/* change n of a value: its name, "" where this value has no such field, NULL after the last.
 * The first changes of a kind are ones no limit forbids. */
#define FORGE(when, change) do { if (k++ == n) { if (!(when)) return ""; change; return #change; } } while (0)
static const char *forge_map(unsigned n, uint8_t *value, size_t *size)
{
   struct dxbc_binding_map *map = (struct dxbc_binding_map *)value;
   struct dxbc_binding *b = map->bindings;
   unsigned k = 0;
   if (n > 1 && !map->count) map->count = 1; /* a first binding of zeros is a CBV in slot 0 */
   FORGE(true, (void)map);
   FORGE(map->count, b[0].id ^= 1);
   FORGE(true, map->active = 2);
   FORGE(true, map->active = 0);
   FORGE(true, map->count = DXBC_BINDING_MAP_MAX + 1);
   FORGE(true, map->count = UINT32_MAX);
   FORGE(true, map->more = b);
   FORGE(true, map->count = DXBC_BINDING_MAP_MAX + DXBC_HEAP_RANGE_MAX); /* more than the value holds */
   FORGE(true, b[0].kind = DXBC_BINDING_KIND_COUNT);
   FORGE(true, b[0].flags = 8);
   FORGE(true, (b[0].kind = DXBC_BINDING_CBV, b[0].flags = 0, b[0].slot = 14));
   FORGE(true, (b[0].kind = DXBC_BINDING_SRV, b[0].flags = 1, b[0].slot = 128));
   FORGE(true, (b[0].kind = DXBC_BINDING_UAV, b[0].flags = 0, b[0].slot = 8));
   FORGE(true, (b[0].kind = DXBC_BINDING_SAMPLER, b[0].flags = 0, b[0].slot = 16));
   FORGE(true, (b[0].flags = DXBC_BINDING_HEAP, b[0].slot = DXBC_HEAP_RANGE_MAX));
   FORGE(true, (b[0].flags = DXBC_BINDING_HEAP | DXBC_BINDING_DIRECT, b[0].slot = UINT32_MAX));
   FORGE(true, *size += 4); /* the NIR ends before the value does */
   FORGE(true, *size = sizeof(*map));
   return NULL;
}
static const char *forge_record(unsigned n, uint8_t *value, size_t *size)
{
   struct agx_win32_pass_record *r = (struct agx_win32_pass_record *)value;
   struct agx_uncompiled_shader so;
   unsigned k = 0;
   CHECK(*size == sizeof(*r));
   memcpy(&so.info, r->info, sizeof(so.info));
#define INFO(change) FORGE(true, (change, memcpy(r->info, &so.info, sizeof(so.info))))
   FORGE(true, (void)r);
   INFO(so.info.inputs_flat_shaded ^= 1);
   FORGE(true, r->type = (r->type + 1) % MESA_SHADER_STAGES);
   FORGE(true, r->type = UINT32_MAX);
   FORGE(true, r->has_xfb_info = 2);
   FORGE(true, r->uses_bindless_samplers = 2);
   FORGE(true, r->zero[0] = 1);
   FORGE(true, r->zero[1] = 1);
   FORGE(true, (r->has_xfb_info = 0, r->xfb_strides[0] = 4));
   FORGE(true, (r->has_xfb_info = 1, r->xfb_strides[3] = 2049));
   INFO(so.info.cull_distance_size = 9);
   INFO(memset(&so.info.has_edgeflags, 2, 1));
   INFO(memset(&so.info.uses_fbfetch, 2, 1));
   INFO(memset(&so.info.windows_uses_draw_id, 2, 1));
   INFO(so.info.nr_bindful_textures = 129);
   INFO(so.info.nr_bindful_images = 65);
   FORGE(true, *size += 4);
   FORGE(true, *size -= 4);
   return NULL;
}
static const char *forge_native(unsigned n, uint8_t *value, size_t *size)
{
   struct agx_shader_info *i = (struct agx_shader_info *)value;
   const uint32_t code = i->binary_size;
   uint8_t *at = value + sizeof(*i) + code;
   struct agx_unlinked_uvs_layout uvs, none = {0};
   memcpy(&uvs, at, sizeof(uvs));
   const bool hw = memcmp(&uvs, &none, sizeof(uvs)) != 0, fs = i->stage == MESA_SHADER_FRAGMENT;
   size_t ranges = sizeof(*i) + code + sizeof(uvs) + sizeof(((struct agx_compiled_shader *)0)->attrib_components_read) +
                   sizeof(struct agx_fs_epilog_link_info);
   ranges = (ranges + 3) & ~(size_t)3;
   uint32_t *count = (uint32_t *)(value + ranges);
   struct agx_push_range *p = (struct agx_push_range *)(count + 1);
   CHECK(*size == ranges + 4 + *count * sizeof(*p));
   struct agx_varyings_fs *v = &i->varyings.fs;
   unsigned k = 0;
#define UVS(change) FORGE(hw, (change, memcpy(at, &uvs, sizeof(uvs))))
#define RAW(field) FORGE(true, memset(&i->field, 2, 1))
   FORGE(true, (void)i);
   FORGE(true, i->outputs ^= 1);
   FORGE(true, i->stage = MESA_SHADER_STAGES);
   FORGE(true, i->stage = fs ? MESA_SHADER_COMPUTE : MESA_SHADER_FRAGMENT);
   FORGE(true, i->binary_size = 0);
   FORGE(true, i->binary_size = UINT32_MAX);
   FORGE(true, i->binary_size -= 2);
   FORGE(true, i->main_offset = code + 1);
   FORGE(true, i->main_offset = UINT32_MAX);
   FORGE(true, i->main_size = code - i->main_offset + 1);
   FORGE(true, i->main_size = UINT32_MAX);
   RAW(has_preamble);
   FORGE(true, (i->has_preamble = true, i->preamble_offset = code));
   FORGE(true, i->rodata = ((struct agx_rodata){code, 0, 1}));
   FORGE(true, i->rodata = ((struct agx_rodata){UINT32_MAX, 0, 1}));
   FORGE(true, i->rodata = ((struct agx_rodata){0, 512, 1}));
   FORGE(true, i->push_count = 513);
   FORGE(true, i->nr_gprs = 257);
   FORGE(true, i->nr_preamble_gprs = 257);
   FORGE(true, i->scratch_size = 131073);
   FORGE(true, i->preamble_scratch_size = 131073);
   FORGE(true, i->local_size = 32769);
   FORGE(true, (i->local_size = 16, i->imageblock_stride = 8));
   FORGE(true, i->depth_layout = FRAG_DEPTH_LAYOUT_UNCHANGED + 1);
   RAW(reads_tib); RAW(early_fragment_tests); RAW(nonzero_viewport); RAW(writes_layer_viewport);
   RAW(writes_sample_mask); RAW(tag_write_disable); RAW(disable_tri_merging); RAW(uses_draw_id);
   RAW(uses_base_param); RAW(uses_txf); RAW(uses_sampler_heap);
   FORGE(fs, v->nr_bindings = AGX_MAX_CF_BINDINGS - 7);
   FORGE(fs, v->nr_bindings = UINT32_MAX);
   FORGE(fs, v->nr_cf = 249);
   FORGE(fs, memset(&v->reads_z, 2, 1));
   FORGE(fs, (v->nr_bindings = 1, v->nr_cf = 4, v->bindings[0].count = 1, v->bindings[0].slot = VARYING_SLOT_MAX));
   FORGE(fs, (v->nr_bindings = 1, v->nr_cf = 4, v->bindings[0].count = 1, v->bindings[0].cf_base = 4));
   UVS(uvs.components[VARYING_SLOT_VAR0] = 5);
   UVS(uvs.written ^= 1ull << VARYING_SLOT_VAR31);
   UVS(uvs.user_size++);
   UVS(uvs.size = uvs.group_offs[UVS_CLIP_DIST] + 9);
   UVS(uvs.size = 0);
   UVS(uvs.group_offs[UVS_POSITION] = 1);
   UVS(uvs.group_offs[UVS_VARYINGS] = 255);
   UVS(uvs.group_offs[UVS_PSIZ]++);
   UVS(uvs.group_offs[UVS_LAYER_VIEWPORT] += 2);
   UVS(uvs.group_offs[UVS_CLIP_DIST] += 2);
   FORGE(true, *count = AGX_MAX_PUSH_RANGES + 1);
   FORGE(true, *count += 1);
   FORGE(*count, p->table = AGX_NUM_SYSVAL_TABLES);
   FORGE(*count, p->uniform = 512);
   FORGE(*count, p->offset = sizeof(struct agx_stage_uniforms));
   FORGE(true, *size += 4);
   return NULL;
}
static void forge(int argc, char **argv)
{
   static const struct agx_win32_disk_runtime fill = {kept_get, kept_store, NULL, AGX_WIN32_DISK_ALL},
                                              use = {kept_get, drop_store, NULL, AGX_WIN32_DISK_ALL};
   unsigned forged = 0, accepted = 0, changed = 0;
   agx_win32_disk_identity("fixture", 7);
   through_store = true;
   for (int a = 0; a < argc; ++a) {
      uint8_t d[3][32];
      struct agx_win32_disk_scope scope;
      kept_entries = 0;
      name = argv[a];
      for (unsigned round = 0; round < 2; ++round) { /* made, then from the runtime's cache */
         agx_win32_variant_cache_reset_for_test(AGX_WIN32_VARIANT_CACHE_BUDGET);
         dxbc_translation_cache_reset_for_test(DXBC_TRANSLATION_CACHE_BUDGET);
         agx_win32_disk_scope_begin(&scope, &fill);
         nir_shader *nir = load(argv[a]);
         CHECK(nir);
         digest(create(nir), d[round]);
         agx_win32_disk_scope_end(&scope);
      }
      CHECK(!memcmp(d[0], d[1], 32) && kept_entries >= 3);
      for (unsigned e = 0; e < kept_entries; ++e) {
         const uint32_t kind = forge_kind(e);
         const char *(*change)(unsigned, uint8_t *, size_t *) =
            kind == AGX_WIN32_DISK_TRANSLATION ? forge_map : kind == AGX_WIN32_DISK_PASSES ? forge_record : forge_native;
         uint8_t *const right = kept_entry[e].value;
         const size_t right_size = kept_entry[e].value_size, head = FORGE_HEAD + kept_entry[e].key_size;
         const char *what;
         for (unsigned n = 0;; ++n) {
            uint32_t s[3][AGX_WIN32_DISK_WORDS];
            size_t size = right_size - head;
            uint8_t *body = calloc(1, size + 16), *wrong = malloc(right_size + 16); /* body: aligned for the structs */
            memcpy(body, right + head, size);
            what = change(n, body, &size);
            if (!what || !*what) { free(body); free(wrong); if (!what) break; continue; }
            memcpy(wrong, right, head);
            memcpy(wrong + head, body, size);
            const uint64_t value_size = size;
            memcpy(wrong + FORGE_VALUE_SIZE, &value_size, sizeof(value_size));
            _mesa_blake3_compute(wrong + FORGE_SUM, head + size - FORGE_SUM, wrong);
            kept_entry[e].value = wrong;
            kept_entry[e].value_size = head + size;
            name = what;
            agx_win32_variant_cache_reset_for_test(AGX_WIN32_VARIANT_CACHE_BUDGET);
            dxbc_translation_cache_reset_for_test(DXBC_TRANSLATION_CACHE_BUDGET);
            for (unsigned round = 0; round < 2; ++round) { /* the second from memory: nothing forged stays there */
               disk_sum(s[round]);
               agx_win32_disk_scope_begin(&scope, &use);
               digest(create(load(argv[a])), d[1 + round]);
               agx_win32_disk_scope_end(&scope);
            }
            disk_sum(s[2]);
            const uint32_t bad = s[1][AGX_WIN32_DISK_BAD] - s[0][AGX_WIN32_DISK_BAD];
            CHECK(bad == (n >= 2));
            CHECK(s[2][AGX_WIN32_DISK_GETS] == s[1][AGX_WIN32_DISK_GETS] && !memcmp(d[1], d[2], 32));
            if (n != 1) CHECK(!memcmp(d[0], d[1], 32));
            else changed += memcmp(d[0], d[1], 32) != 0; /* a forged entry within the limits is used: the test forges well */
            forged += n >= 2;
            accepted += n < 2;
            kept_entry[e].value = right;
            kept_entry[e].value_size = right_size;
            free(body);
            free(wrong);
         }
      }
   }
   CHECK(changed);
   printf("FORGE OK refused %u accepted %u\n", forged, accepted);
}

/* A map with bindings behind its own ones: the entry holds them and not this
 * process's address of them, and one that is out of its limits there is a miss. */
static void wide(const char *path)
{
   static const struct agx_win32_disk_runtime runtime = {kept_get, kept_store, NULL, AGX_WIN32_DISK_ALL};
   static const uint32_t limits[DXBC_BINDING_KIND_COUNT] = {14, 128 | DXBC_BINDING_HEAP_RANGES,
      8 | DXBC_BINDING_HEAP_RANGES, 16 | DXBC_BINDING_HEAP_RANGES};
   enum { COUNT = DXBC_BINDING_MAP_MAX + 70 };
   struct dxbc_binding all[COUNT];
   nir_shader *nir = load(path);
   CHECK(nir);
   agx_win32_disk_identity("fixture", 7);
   for (uint32_t round = 0; round < 3; ++round) {
      const uint32_t tokens[] = {round, 1, 2, 3};
      const struct dxbc_translation_input in = {.tokens = tokens, .bytes = sizeof(tokens), .stage = nir->info.stage,
                                                .limits = limits, .options = &agx_nir_options};
      struct dxbc_binding_map map, got, none = {0};
      for (uint32_t i = 0; i < COUNT; ++i)
         all[i] = (struct dxbc_binding){DXBC_BINDING_SRV, i, round, i, i, DXBC_BINDING_HEAP};
      if (round) all[COUNT - 1].slot = round == 1 ? DXBC_HEAP_RANGE_MAX : UINT32_MAX;
      CHECK(dxbc_binding_map_fill(&map, all, COUNT) && map.more);
      struct agx_win32_disk_scope scope;
      kept_entries = 0;
      dxbc_translation_cache_reset_for_test(DXBC_TRANSLATION_CACHE_BUDGET);
      agx_win32_disk_scope_begin(&scope, &runtime);
      dxbc_translation_cache_put(&in, nir, &map);
      agx_win32_disk_scope_end(&scope);
      CHECK(kept_entries == 1);
      const uint8_t *value = kept_entry[0].value;
      for (size_t i = 0; i + sizeof(map.more) <= kept_entry[0].value_size; ++i)
         CHECK(memcmp(value + i, &map.more, sizeof(map.more)));
      dxbc_translation_cache_reset_for_test(DXBC_TRANSLATION_CACHE_BUDGET);
      uint32_t before[AGX_WIN32_DISK_WORDS], after[AGX_WIN32_DISK_WORDS];
      agx_win32_disk_stats(AGX_WIN32_DISK_TRANSLATION, before);
      got = none;
      agx_win32_disk_scope_begin(&scope, &runtime);
      nir_shader *back = dxbc_translation_cache_get(&in, &got);
      agx_win32_disk_scope_end(&scope);
      agx_win32_disk_stats(AGX_WIN32_DISK_TRANSLATION, after);
      CHECK(!back == (round > 0));
      CHECK(after[AGX_WIN32_DISK_BAD] - before[AGX_WIN32_DISK_BAD] == (round > 0));
      if (round) continue;
      CHECK(got.count == COUNT && got.more == map.more);
      for (uint32_t i = 0; i < COUNT; ++i) CHECK(!memcmp(dxbc_binding_at(&got, i), &all[i], sizeof(all[i])));
   }
   printf("WIDE OK\n");
}

static int by_value(const void *a, const void *b) { return *(double *)a < *(double *)b ? -1 : *(double *)a > *(double *)b; }

int main(int argc, char **argv)
{
   glsl_type_singleton_init_or_ref();
   ctx = calloc(1, sizeof(*ctx));
   ctx->base.screen = &screen.pscreen;
   ctx->support_lod_bias = ctx->robust = ctx->windows_d3d_robust = true;
   screen.dev.params.features = DRM_ASAHI_FEATURE_SOFT_FAULTS;
   screen.dev.windows_private = &backend;
   if (getenv("PASS_STORE_FLAGS")) flags = getenv("PASS_STORE_FLAGS");
   if (strstr(flags, "gl")) ctx->robust = ctx->windows_d3d_robust = false;
   if (strstr(flags, "bindful")) backend.D3dCrawlBindful = 1;
   if (argc > 2 && !strcmp(argv[1], "--differ")) {
      for (int i = 2; i < argc; ++i) differ(argv[i]);
      return 0;
   }
   if (argc == 3 && !strcmp(argv[1], "--keys")) {
      name = argv[2];
      keys(argv[2]);
      return 0;
   }
   if (argc > 2 && !strcmp(argv[1], "--forge")) {
      forge(argc - 2, argv + 2);
      return 0;
   }
   if (argc == 3 && !strcmp(argv[1], "--wide")) {
      name = argv[2];
      wide(argv[2]);
      return 0;
   }
   if (argc > 3 && !strcmp(argv[1], "--disk")) {
      disk_run(argv[2], argc - 3, argv + 3);
      return 0;
   }
   const bool on = agx_win32_pass_store_enabled(), check = agx_win32_pass_store_check();
   size_t kept = 0, dropped = 0;
   unsigned programs = 0;
   for (int i = 1; i < argc; ++i) {
      name = argv[i];
      nir_shader *nir = load(argv[i]);
      if (!nir) { printf("%s REFUSED\n", argv[i]); continue; }
      const bool gs = nir->info.stage == MESA_SHADER_GEOMETRY;
      uint8_t d[3][32];
      uint32_t s[AGX_WIN32_PASS_WORDS], t[AGX_WIN32_PASS_WORDS];
      double us[2][5];
      agx_win32_variant_cache_reset_for_test(AGX_WIN32_VARIANT_CACHE_BUDGET);
      struct agx_uncompiled_shader *so = create(nir);
      CHECK(so && so->serialized_nir.data);
      digest(so, d[0]);
      /* again: with the store, no pass and no compile */
      struct agx_uncompiled_shader *again = create(nir);
      CHECK(again && (again->serialized_nir.data == NULL) == (on && !gs));
      agx_win32_pass_store_stats(s);
      CHECK(s[AGX_WIN32_PASS_HITS] == (on && !gs) && s[AGX_WIN32_PASS_LATE] == (on && !gs && check) && !s[AGX_WIN32_PASS_DIFFER]);
      digest(again, d[1]);
      /* the code is gone, the record is not: the passes run late */
      forget_variants();
      struct agx_uncompiled_shader *late = create(nir);
      CHECK(late);
      digest(late, d[2]); /* a domain shader compiles its first variant here */
      agx_win32_pass_store_stats(t);
      CHECK(late->serialized_nir.data && t[AGX_WIN32_PASS_LATE] == (on && !gs ? 1 + 2 * check : 0) && !t[AGX_WIN32_PASS_DIFFER]);
      CHECK(!memcmp(d[0], d[1], 32) && !memcmp(d[0], d[2], 32));
      kept += so->early_serialized_nir.size;
      dropped += so->serialized_nir.size;
      for (unsigned k = 0; k < 5; ++k) { /* the code is stored: what a repeated creation costs */
         double from;
         memset(pass_records, 0, sizeof(pass_records));
         from = now();
         create(nir);
         us[0][k] = now() - from;
         from = now();
         create(nir);
         us[1][k] = now() - from;
      }
      qsort(us[0], 5, sizeof(double), by_value);
      qsort(us[1], 5, sizeof(double), by_value);
      printf("%s %s ", argv[i], _mesa_shader_stage_to_abbrev(nir->info.stage));
      for (unsigned k = 0; k < 32; ++k) printf("%02x", d[0][k]);
      printf(" TIME %.0f %.0f\n", us[0][2], us[1][2]);
      ralloc_free(nir);
      ++programs;
   }
   printf("PROGRAMS %u input NIR %zu result NIR %zu\n", programs, kept, dropped);
   return 0;
}
