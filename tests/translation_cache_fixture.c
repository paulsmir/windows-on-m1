/* The translation store on real programs: what it returns must compile exactly
 * as a fresh translation, and any change of an input must miss.
 * usage: translation_cache_fixture <program part>... */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "agx_dxil_to_nir.h"
#include "dxbc_to_nir.h"
#include "dxbc_translation_cache.h"
#include "nir.h"
#include "nir_serialize.h"
#include "asahi/compiler/agx_compile.h"

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s (%s)\n", __LINE__, #x, name); exit(1); } } while (0)
static const char *name = "";
static uint32_t limits[DXBC_BINDING_KIND_COUNT] = {14, 128 | DXBC_BINDING_HEAP_RANGES, 8 | DXBC_BINDING_HEAP_RANGES,
                                                   16 | DXBC_BINDING_HEAP_RANGES};

static struct dxbc_translation_input load(const char *path)
{
   FILE *f = fopen(path, "rb");
   assert(f);
   fseek(f, 0, SEEK_END);
   const long size = ftell(f);
   rewind(f);
   uint32_t *data = malloc((size_t)size);
   assert(fread(data, 1, (size_t)size, f) == (size_t)size);
   fclose(f);
   name = path;
   return (struct dxbc_translation_input){.tokens = data, .bytes = (size_t)size, .limits = limits,
                                          .options = &agx_nir_options};
}

static nir_shader *translate(struct dxbc_translation_input *in, struct dxbc_binding_map *map)
{
   struct agx_dxil_nir_result r;
   CHECK(agx_dxil_to_nir(in->tokens, in->bytes, in->limits, in->options, &r) == AGX_DXIL_NIR_OK);
   in->stage = r.stage;
   *map = r.bindings;
   return r.nir;
}

/* what Asahi keys and compiles a shader by: the stripped NIR */
static struct blob image(nir_shader *nir)
{
   struct blob b;
   agx_preprocess_nir(nir);
   blob_init(&b);
   nir_serialize(&b, nir, true);
   ralloc_free(nir);
   return b;
}

static void miss(const struct dxbc_translation_input *in)
{
   struct dxbc_binding_map map;
   CHECK(!dxbc_translation_cache_get(in, &map));
}

int main(int argc, char **argv)
{
   struct dxbc_translation_stats s;
   struct dxbc_binding_map map, back;
   glsl_type_singleton_init_or_ref();
   dxbc_translation_cache_reset_for_test(DXBC_TRANSLATION_CACHE_BUDGET);
   for (int i = 1; i < argc; ++i) {
      struct dxbc_translation_input in = load(argv[i]);
      nir_shader *fresh = translate(&in, &map);
      miss(&in);
      dxbc_translation_cache_put(&in, fresh, &map);
      nir_shader *kept = dxbc_translation_cache_get(&in, &back);
      CHECK(kept && !memcmp(&map, &back, sizeof(map)));
      if (fresh->info.stage != MESA_SHADER_TESS_CTRL && fresh->info.stage != MESA_SHADER_TESS_EVAL &&
          fresh->info.stage != MESA_SHADER_GEOMETRY) {
         struct blob a = image(fresh), b = image(kept);
         CHECK(a.size == b.size && !memcmp(a.data, b.data, a.size));
      }
   }
   dxbc_translation_cache_stats(&s);
   CHECK(s.hits == (uint32_t)argc - 1 && s.entries == (uint32_t)argc - 1 && s.bytes <= DXBC_TRANSLATION_CACHE_BUDGET);

   /* every input is part of the key */
   struct dxbc_translation_input in = load(argv[1]), other;
   dxbc_translation_cache_reset_for_test(DXBC_TRANSLATION_CACHE_BUDGET);
   nir_shader *nir = translate(&in, &map);
   dxbc_translation_cache_put(&in, nir, &map);
   uint32_t *changed = malloc(in.bytes);
   memcpy(changed, in.tokens, in.bytes);
   changed[in.bytes / 4 - 1] ^= 1;
   other = in; other.tokens = changed; miss(&other);
   other = in; other.bytes -= 4; miss(&other);
   other = in; other.stage ^= 1; miss(&other);
   dxbc_translation_cache_put(&other, nir, &map); /* its own entry, and never a shader of another stage */
   dxbc_translation_cache_stats(&s);
   CHECK(s.entries == 2);
   miss(&other);
   other = in; other.passthrough_registers = 1; miss(&other);
   other = in; other.passthrough_positions = 1; miss(&other);
   struct dxbc_nir_xfb xfb = {.num_outputs = 1}, xfb2 = {.num_outputs = 1, .stride = {4}};
   other = in; other.xfb = &xfb; miss(&other);
   dxbc_translation_cache_put(&other, nir, &map);
   other.xfb = &xfb2; miss(&other);
   for (unsigned k = 0; k < DXBC_BINDING_KIND_COUNT; ++k) {
      uint32_t changed_limits[DXBC_BINDING_KIND_COUNT];
      memcpy(changed_limits, limits, sizeof(limits));
      changed_limits[k] ^= 1;
      other = in; other.limits = changed_limits; miss(&other);
   }
   nir_shader_compiler_options options = agx_nir_options;
   other = in; other.options = &options; miss(&other);
   dxbc_translation_cache_put(&other, nir, &map);
   options.lower_fdiv = !options.lower_fdiv;
   miss(&other);
   for (const char *names = getenv("FIXTURE_SWITCHES"); names && *names;) {
      char one[64];
      const size_t n = strcspn(names, " ");
      snprintf(one, sizeof(one), "%.*s", (int)n, names);
      setenv(one, "1", 1);
      miss(&in);
      dxbc_translation_cache_put(&in, nir, &map);
      setenv(one, "0", 1);
      miss(&in);
      setenv(one, "", 1); /* set but empty is not unset */
      miss(&in);
      unsetenv(one);
      names += n + (names[n] == ' ');
   }
   nir_shader *again = dxbc_translation_cache_get(&in, &back);
   CHECK(again);
   ralloc_free(again);

   /* damage: a miss, the entry leaves, the next translation is kept again */
   for (int how = 0; how < 2; ++how) {
      dxbc_translation_cache_reset_for_test(DXBC_TRANSLATION_CACHE_BUDGET);
      dxbc_translation_cache_put(&in, nir, &map);
      dxbc_translation_cache_damage_for_test(how);
      miss(&in);
      dxbc_translation_cache_stats(&s);
      CHECK(s.dropped == 1 && s.entries == 0 && s.bytes == 0);
      dxbc_translation_cache_put(&in, nir, &map);
      again = dxbc_translation_cache_get(&in, &back);
      CHECK(again);
      ralloc_free(again);
   }

   /* the budget holds and the least recently used entry goes first */
   dxbc_translation_cache_stats(&s);
   const uint32_t one = s.bytes;
   dxbc_translation_cache_reset_for_test(one * 3);
   for (uint32_t i = 0; i < 4; ++i) {
      other = in; other.passthrough_registers = i;
      dxbc_translation_cache_put(&other, nir, &map);
      again = dxbc_translation_cache_get(&in, &back); /* keeps entry 0 recent */
      CHECK(again);
      ralloc_free(again);
   }
   dxbc_translation_cache_stats(&s);
   CHECK(s.entries == 3 && s.bytes == one * 3 && s.evictions == 1);
   other = in; other.passthrough_registers = 1; miss(&other);
   other.passthrough_registers = 3;
   CHECK(dxbc_translation_cache_get(&other, &back));
   dxbc_translation_cache_reset_for_test(one - 1);
   dxbc_translation_cache_put(&in, nir, &map);
   dxbc_translation_cache_stats(&s);
   CHECK(s.entries == 0 && s.bytes == 0);
   puts("TRANSLATION CACHE OK");
   return 0;
}
