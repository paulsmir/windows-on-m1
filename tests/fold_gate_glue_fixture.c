/* M2 fold gate: the projected diagnostic glue of agx_state.c (native-asahi-batch-lifecycle.py project_fold_gate)
 * on the host. tests/test_agx_fold_gate.py writes the glue, cut from the real projection, to fold_gate_glue.inc and
 * compiles this file with APPLE_AGX_D3D12_SHADER_REPLACE_BUILD defined, the real agx_win32_address_fold.h and
 * agx_win32_shader_replace.h, and a recording stand-in for agx_win32_compile_address_fold_mode (no backend compile).
 * For each (override, environment) case it calls agx_win32_compile_address_fold - the name agx_compile_nir uses -
 * and prints
 *   "<case> enabled <0|1> receipt <none|mode result fnv bytes instrs>"
 * usage: fold_gate_glue_fixture */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nir.h"
#include "asahi/compiler/agx_compile.h"

#include "agx_win32_address_fold.h"
#include "agx_win32_shader_replace.h"

static int g_enabled = -1;
static uint8_t g_code[] = {1, 2, 3, 4, 5, 6, 7, 8};

static enum agx_win32_address_fold_result
stand_in_mode(nir_shader *nir, struct agx_shader_key *key, struct agx_shader_part *out, unsigned *rewrites,
              bool enabled)
{
   (void)nir;
   (void)key;
   g_enabled = enabled;
   memset(out, 0, sizeof(*out));
   out->binary = malloc(sizeof(g_code));
   memcpy(out->binary, g_code, sizeof(g_code));
   ((uint8_t *)out->binary)[0] = enabled ? 0xf1 : 0x0f; /* the "folded" binary differs */
   out->info.binary_size = sizeof(g_code);
   out->info.stats.instrs = enabled ? 789 : 801;
   if (rewrites)
      *rewrites = enabled ? 38 : 0;
   return enabled ? AGX_WIN32_ADDRESS_FOLD_KEPT : AGX_WIN32_ADDRESS_FOLD_NONE;
}
#define agx_win32_compile_address_fold_mode stand_in_mode

static int g_mode;
int
agx_win32_fold_gate_mode(void)
{
   return g_mode;
}

static char g_receipt[128];
void
agx_win32_fold_gate_receipt(uint32_t mode, uint32_t result, uint32_t fnv, uint32_t bytes, uint32_t instrs)
{
   snprintf(g_receipt, sizeof(g_receipt), "%u %u %08x %u %u", mode, result, fnv, bytes, instrs);
}

#include "fold_gate_glue.inc"

static void
run(const char *name, int mode, const char *env)
{
   if (env)
      setenv("APPLE_AGX_D3D_ADDRESS_FOLD", env, 1);
   else
      unsetenv("APPLE_AGX_D3D_ADDRESS_FOLD");
   g_mode = mode;
   g_enabled = -1;
   strcpy(g_receipt, "none");
   struct agx_shader_key key;
   struct agx_shader_part part;
   memset(&key, 0, sizeof(key));
   unsigned rewrites = 0;
   /* the call agx_compile_nir makes, routed by the glue's macro */
   const enum agx_win32_address_fold_result result =
      agx_win32_compile_address_fold(NULL, &key, &part, &rewrites);
   printf("%s enabled %d result %d rewrites %u receipt %s\n", name, g_enabled, (int)result, rewrites, g_receipt);
   free(part.binary);
}

int
main(void)
{
   run("env_default", 0, NULL);
   run("env_off", 0, "0");
   run("ours_off_env_default", 1, NULL);
   run("ours_off_env_on", 1, "1");
   run("shadow_on_env_default", 2, NULL);
   run("shadow_on_env_off", 2, "0");
   return 0;
}
