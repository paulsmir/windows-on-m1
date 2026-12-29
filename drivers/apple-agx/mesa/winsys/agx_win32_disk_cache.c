/* Finished shaders across process runs (agx_win32_disk_cache.h).
 * SPDX-License-Identifier: MIT */
#include "agx_win32_disk_cache.h"
#include "util/mesa-blake3.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#define DISK_TLS __declspec(thread)
#define DISK_ADD(kind, word, n) ((void)InterlockedExchangeAdd(&words[(kind) - 1][word], (LONG)(n)))
static volatile LONG words[AGX_WIN32_DISK_KINDS][AGX_WIN32_DISK_WORDS];
#else
#include <stdatomic.h>
#define DISK_TLS _Thread_local
#define DISK_ADD(kind, word, n) ((void)atomic_fetch_add(&words[(kind) - 1][word], (int)(n)))
static atomic_int words[AGX_WIN32_DISK_KINDS][AGX_WIN32_DISK_WORDS];
#endif

struct agx_win32_disk_put {
   struct agx_win32_disk_put *next;
   enum agx_win32_disk_kind kind;
   uint8_t *key, *value; /* one allocation with this struct */
   size_t key_size, value_size;
};

/* In front of the caller's key. */
struct disk_key {
   uint32_t magic, version, kind, pointer;
   uint8_t identity[BLAKE3_KEY_LEN];
};
/* In front of the stored key and value; the sum covers all that follows it. */
struct disk_header {
   uint8_t sum[BLAKE3_KEY_LEN];
   uint32_t magic, version;
   uint64_t key_size, value_size;
};
#define DISK_MAGIC 0x43584741u /* AGXC */

static uint8_t identity[BLAKE3_KEY_LEN];
static int identified;
static DISK_TLS struct agx_win32_disk_scope *current;

void
agx_win32_disk_identity(const void *data, size_t size)
{
   if (!data || !size)
      return;
   _mesa_blake3_compute(data, size, identity);
   identified = 1;
}

void
agx_win32_disk_scope_begin(struct agx_win32_disk_scope *scope, const struct agx_win32_disk_runtime *runtime)
{
   scope->runtime = runtime && runtime->get && runtime->store && identified ? runtime : NULL;
   scope->puts = NULL;
   scope->outer = current;
   current = scope;
}

void
agx_win32_disk_scope_end(struct agx_win32_disk_scope *scope)
{
   current = scope->outer;
   while (scope->puts) {
      struct agx_win32_disk_put *put = scope->puts;
      uint8_t hash[BLAKE3_KEY_LEN];
      scope->puts = put->next;
      _mesa_blake3_compute(put->key, put->key_size, hash);
      if (scope->runtime->store(scope->runtime->user, put->kind, hash, put->key, put->key_size, put->value,
                                put->value_size) == 0) {
         DISK_ADD(put->kind, AGX_WIN32_DISK_STORES, 1);
         DISK_ADD(put->kind, AGX_WIN32_DISK_WRITTEN_BYTES, put->value_size);
      } else {
         DISK_ADD(put->kind, AGX_WIN32_DISK_REFUSED, 1);
      }
      free(put);
   }
}

static size_t
full_key(uint8_t *out, enum agx_win32_disk_kind kind, const void *key, size_t key_size)
{
   struct disk_key head = {.magic = DISK_MAGIC, .version = AGX_WIN32_DISK_VERSION, .kind = (uint32_t)kind,
                           .pointer = (uint32_t)sizeof(void *)};
   memcpy(head.identity, identity, sizeof(identity));
   memcpy(out, &head, sizeof(head));
   memcpy(out + sizeof(head), key, key_size);
   return sizeof(head) + key_size;
}

static void
checksum(const uint8_t *value, size_t size, uint8_t sum[BLAKE3_KEY_LEN])
{
   _mesa_blake3_compute(value + BLAKE3_KEY_LEN, size - BLAKE3_KEY_LEN, sum);
}

int
agx_win32_disk_active(enum agx_win32_disk_kind kind)
{
   return current && current->runtime && (current->runtime->kinds & AGX_WIN32_DISK_BIT(kind)) != 0;
}

void
agx_win32_disk_reject(enum agx_win32_disk_kind kind)
{
   DISK_ADD(kind, AGX_WIN32_DISK_HITS, -1);
   DISK_ADD(kind, AGX_WIN32_DISK_BAD, 1);
}

void *
agx_win32_disk_get(enum agx_win32_disk_kind kind, const void *key, size_t key_size, size_t *value_size)
{
   const struct agx_win32_disk_runtime *runtime = agx_win32_disk_active(kind) ? current->runtime : NULL;
   uint8_t hash[BLAKE3_KEY_LEN], sum[BLAKE3_KEY_LEN];
   struct disk_header head;
   uint8_t *result = NULL;
   size_t size = 0;
   if (!runtime || !key || !key_size || key_size > AGX_WIN32_DISK_VALUE_MAX || !value_size)
      return NULL;
   uint8_t *full = malloc(sizeof(struct disk_key) + key_size), *value = NULL;
   if (!full)
      return NULL;
   const size_t full_size = full_key(full, kind, key, key_size);
   _mesa_blake3_compute(full, full_size, hash);
   DISK_ADD(kind, AGX_WIN32_DISK_GETS, 1);
   /* The contract does not say whether asking for the size succeeds: a size is
    * the answer, whatever the result. The read below must succeed. */
   (void)runtime->get(runtime->user, kind, hash, full, full_size, NULL, &size);
   if (!size)
      goto out; /* not there */
   if (size <= 3u * AGX_WIN32_DISK_VALUE_MAX)
      value = malloc(size);
   size_t got = size;
   if (!value || runtime->get(runtime->user, kind, hash, full, full_size, value, &got) != 0)
      goto out; /* gone meanwhile */
   if (got == size && size > sizeof(head) + full_size) {
      memcpy(&head, value, sizeof(head));
      checksum(value, size, sum);
      if (head.magic == DISK_MAGIC && head.version == AGX_WIN32_DISK_VERSION && head.key_size == full_size &&
          head.value_size == size - sizeof(head) - full_size && !memcmp(sum, head.sum, sizeof(sum)) &&
          !memcmp(value + sizeof(head), full, full_size) && (result = malloc((size_t)head.value_size)) != NULL) {
         *value_size = (size_t)head.value_size;
         memcpy(result, value + sizeof(head) + full_size, *value_size);
         DISK_ADD(kind, AGX_WIN32_DISK_HITS, 1);
         DISK_ADD(kind, AGX_WIN32_DISK_READ_BYTES, size);
      }
   }
   if (!result)
      DISK_ADD(kind, AGX_WIN32_DISK_BAD, 1);
out:
   free(value);
   free(full);
   return result;
}

void
agx_win32_disk_put(enum agx_win32_disk_kind kind, const void *key, size_t key_size, const void *value,
                   size_t value_size)
{
   if (!agx_win32_disk_active(kind) || !key || !key_size || !value || !value_size ||
       key_size > AGX_WIN32_DISK_VALUE_MAX || value_size > AGX_WIN32_DISK_VALUE_MAX)
      return;
   const size_t full_size = sizeof(struct disk_key) + key_size;
   struct disk_header head = {.magic = DISK_MAGIC, .version = AGX_WIN32_DISK_VERSION, .key_size = full_size,
                              .value_size = value_size};
   struct agx_win32_disk_put *put = malloc(sizeof(*put) + full_size + sizeof(head) + full_size + value_size);
   if (!put)
      return;
   put->kind = kind;
   put->key = (uint8_t *)(put + 1);
   put->key_size = full_key(put->key, kind, key, key_size);
   put->value = put->key + full_size;
   put->value_size = sizeof(head) + full_size + value_size;
   memcpy(put->value, &head, sizeof(head));
   memcpy(put->value + sizeof(head), put->key, full_size);
   memcpy(put->value + sizeof(head) + full_size, value, value_size);
   checksum(put->value, put->value_size, put->value);
   put->next = current->puts;
   current->puts = put;
}

void
agx_win32_disk_stats(enum agx_win32_disk_kind kind, uint32_t values[AGX_WIN32_DISK_WORDS])
{
   for (unsigned i = 0; i < AGX_WIN32_DISK_WORDS; ++i)
      values[i] = (uint32_t)words[kind - 1][i];
}
