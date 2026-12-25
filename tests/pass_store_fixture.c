/* The projected agx_state.c on real programs (tests/test_pass_store.py): a
 * shader created from a pass record must be the shader the passes give.
 * usage: pass_store_fixture <file>[,uavs,cbvs]...   (hex root view masks)
 *        pass_store_fixture --keys <file>
 *        pass_store_fixture --disk <store> <file>[,uavs,cbvs]...
 *           (tests/test_disk_cache.py: one process run; the runtime's cache is
 *           the file <store>)
 *        pass_store_fixture --differ <file>...   a wrong record must be seen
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
static int kept_get(void *user, const uint8_t hash[16], const void *key, size_t key_size, void *value, size_t *value_size)
{
   (void)user; (void)hash;
   for (unsigned i = 0; i < kept_entries; ++i) {
      if (kept_entry[i].key_size != key_size || memcmp(kept_entry[i].key, key, key_size)) continue;
      if (value) memcpy(value, kept_entry[i].value, kept_entry[i].value_size);
      *value_size = kept_entry[i].value_size;
      return 0;
   }
   return 1;
}
static int kept_store(void *user, const uint8_t hash[16], const void *key, size_t key_size, const void *value, size_t value_size)
{
   (void)user; (void)hash;
   CHECK(kept_entries < ARRAY_SIZE(kept_entry));
   kept_entry[kept_entries].key = malloc(key_size);
   memcpy(kept_entry[kept_entries].key, key, kept_entry[kept_entries].key_size = key_size);
   kept_entry[kept_entries].value = malloc(value_size);
   memcpy(kept_entry[kept_entries].value, value, kept_entry[kept_entries].value_size = value_size);
   ++kept_entries;
   return 0;
}
/* Every program created and compiled once inside its scope; then what the runtime's cache answered. */
static void disk_run(const char *path, int argc, char **argv)
{
   static const struct agx_win32_disk_runtime runtime = {kept_get, kept_store, NULL};
   FILE *f = fopen(path, "rb");
   size_t sizes[2];
   while (f && fread(sizes, sizeof(sizes), 1, f) == 1) {
      uint8_t *data = malloc(sizes[0] + sizes[1]);
      CHECK(fread(data, 1, sizes[0] + sizes[1], f) == sizes[0] + sizes[1]);
      kept_store(NULL, NULL, data, sizes[0], data + sizes[0], sizes[1]);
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
   agx_win32_disk_stats(s);
   printf("RUNTIME gets %u hits %u bad %u stores %u KB %u ms %.1f late %u differ %u\n", s[0], s[1], s[2], s[3], s[5] + s[6], us / 1e3, late, wrong);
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
