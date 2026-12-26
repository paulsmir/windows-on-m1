/* agx_win32_disk_cache.c over a runtime cache that lies, fails and is shared
 * by threads (tests/test_disk_cache.py). */
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "agx_win32_disk_cache.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d %s\n", __LINE__, #c); exit(1); } } while (0)
#define SLOTS 4096
static struct slot { uint8_t *key, *value; size_t key_size, value_size; } slots[SLOTS];
static unsigned count;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int any_key;    /* answer with the first entry whatever is asked */
static int grows;      /* the value is another size at the second call */
static int refuse;     /* no store is taken */
static int size_fails; /* the question for the size answers it with an error */
static int read_fails; /* the read itself fails */
static int calls;
static _Thread_local unsigned taken; /* stores by this thread */

static int fake_get(void *user, enum agx_win32_disk_kind kind, const uint8_t hash[16], const void *key, size_t key_size, void *value, size_t *value_size)
{
   int result = 1;
   CHECK(user == &lock && hash && kind >= 1 && kind <= AGX_WIN32_DISK_KINDS);
   pthread_mutex_lock(&lock);
   ++calls;
   for (unsigned i = 0; i < count; ++i) {
      if (!any_key && (slots[i].key_size != key_size || memcmp(slots[i].key, key, key_size))) continue;
      if (!value) {
         CHECK(*value_size == 0);
         *value_size = slots[i].value_size;
         result = size_fails;
      } else if (read_fails) {
         memcpy(value, slots[i].value, slots[i].value_size);
         *value_size = slots[i].value_size;
      } else if (*value_size >= slots[i].value_size) {
         memcpy(value, slots[i].value, slots[i].value_size);
         *value_size = slots[i].value_size - (grows ? 1 : 0);
         result = 0;
      }
      break;
   }
   pthread_mutex_unlock(&lock);
   return result;
}
static int fake_store(void *user, enum agx_win32_disk_kind kind, const uint8_t hash[16], const void *key, size_t key_size, const void *value, size_t value_size)
{
   CHECK(user == &lock && hash && kind >= 1 && kind <= AGX_WIN32_DISK_KINDS);
   ++taken;
   if (refuse) return 1;
   pthread_mutex_lock(&lock);
   CHECK(count < SLOTS);
   struct slot *s = &slots[count++];
   s->key = malloc(key_size); memcpy(s->key, key, s->key_size = key_size);
   s->value = malloc(value_size); memcpy(s->value, value, s->value_size = value_size);
   pthread_mutex_unlock(&lock);
   return 0;
}
static const struct agx_win32_disk_runtime runtime = {fake_get, fake_store, &lock, AGX_WIN32_DISK_ALL};
static const char key[] = "the key of a shader";
static uint8_t value[300];

static int hit(enum agx_win32_disk_kind kind, const void *k, size_t n)
{
   struct agx_win32_disk_scope scope;
   size_t size = 0;
   agx_win32_disk_scope_begin(&scope, &runtime);
   uint8_t *got = agx_win32_disk_get(kind, k, n, &size);
   agx_win32_disk_scope_end(&scope);
   const int same = got && size == sizeof(value) && !memcmp(got, value, size);
   CHECK(!got || same); /* never another value */
   free(got);
   return same;
}
static void put(enum agx_win32_disk_kind kind, const void *k, size_t n)
{
   struct agx_win32_disk_scope scope;
   agx_win32_disk_scope_begin(&scope, &runtime);
   const unsigned before = taken;
   agx_win32_disk_put(kind, k, n, value, sizeof(value));
   CHECK(taken == before); /* handed over at the end, not here */
   agx_win32_disk_scope_end(&scope);
}
static void *worker(void *arg)
{
   for (unsigned i = 0; i < 200; ++i) {
      const unsigned k[2] = {i, i % 2 ? (unsigned)(uintptr_t)arg : 0};
      if (!hit(AGX_WIN32_DISK_NATIVE, k, sizeof(k))) put(AGX_WIN32_DISK_NATIVE, k, sizeof(k));
      CHECK(hit(AGX_WIN32_DISK_NATIVE, k, sizeof(k)));
   }
   return NULL;
}

int main(void)
{
   uint32_t s[AGX_WIN32_DISK_WORDS];
   for (unsigned i = 0; i < sizeof(value); ++i) value[i] = (uint8_t)(i * 7);
   put(AGX_WIN32_DISK_NATIVE, key, sizeof(key));
   CHECK(!count && !hit(AGX_WIN32_DISK_NATIVE, key, sizeof(key)) && !calls); /* no identity: off */
   agx_win32_disk_identity("build 1", 7);
   size_t size;
   agx_win32_disk_put(AGX_WIN32_DISK_NATIVE, key, sizeof(key), value, sizeof(value));
   CHECK(!agx_win32_disk_get(AGX_WIN32_DISK_NATIVE, key, sizeof(key), &size) && !calls); /* no scope: off */
   CHECK(!hit(AGX_WIN32_DISK_NATIVE, key, sizeof(key)) && calls == 1);
   put(AGX_WIN32_DISK_NATIVE, key, sizeof(key));
   CHECK(count == 1 && hit(AGX_WIN32_DISK_NATIVE, key, sizeof(key)));
   size_fails = 1; /* "buffer too small" beside the size */
   CHECK(hit(AGX_WIN32_DISK_NATIVE, key, sizeof(key)) && !hit(AGX_WIN32_DISK_PASSES, key, sizeof(key)));
   read_fails = 1; CHECK(!hit(AGX_WIN32_DISK_NATIVE, key, sizeof(key)));
   size_fails = 0; CHECK(!hit(AGX_WIN32_DISK_NATIVE, key, sizeof(key)));
   read_fails = 0;
   CHECK(!hit(AGX_WIN32_DISK_PASSES, key, sizeof(key)) && !hit(AGX_WIN32_DISK_NATIVE, key, sizeof(key) - 1));

   /* a scope without the runtime inside one with it: nothing goes out */
   struct agx_win32_disk_scope outer, inner;
   CHECK(!agx_win32_disk_active(AGX_WIN32_DISK_NATIVE));
   agx_win32_disk_scope_begin(&outer, &runtime);
   CHECK(agx_win32_disk_active(AGX_WIN32_DISK_NATIVE));
   agx_win32_disk_scope_begin(&inner, NULL);
   CHECK(!agx_win32_disk_active(AGX_WIN32_DISK_NATIVE));
   agx_win32_disk_put(AGX_WIN32_DISK_NATIVE, "x", 1, value, sizeof(value));
   CHECK(!agx_win32_disk_get(AGX_WIN32_DISK_NATIVE, key, sizeof(key), &size));
   agx_win32_disk_scope_end(&inner);
   void *got = agx_win32_disk_get(AGX_WIN32_DISK_NATIVE, key, sizeof(key), &size);
   CHECK(got);
   free(got);
   uint32_t before[AGX_WIN32_DISK_WORDS];
   agx_win32_disk_stats(AGX_WIN32_DISK_NATIVE, before);
   agx_win32_disk_reject(AGX_WIN32_DISK_NATIVE); /* its reader finds a count beyond a limit */
   agx_win32_disk_stats(AGX_WIN32_DISK_NATIVE, s);
   CHECK(s[AGX_WIN32_DISK_HITS] == before[AGX_WIN32_DISK_HITS] - 1 && s[AGX_WIN32_DISK_BAD] == before[AGX_WIN32_DISK_BAD] + 1);
   agx_win32_disk_scope_end(&outer);
   CHECK(count == 1);

   /* every byte damaged, every cut, a longer one, a value that changes size */
   struct slot *e = &slots[0];
   for (size_t i = 0; i < e->value_size; ++i) {
      e->value[i] ^= 0x10;
      CHECK(!hit(AGX_WIN32_DISK_NATIVE, key, sizeof(key)));
      e->value[i] ^= 0x10;
   }
   const size_t whole = e->value_size;
   for (e->value_size = 0; e->value_size < whole; ++e->value_size) CHECK(!hit(AGX_WIN32_DISK_NATIVE, key, sizeof(key)));
   CHECK(hit(AGX_WIN32_DISK_NATIVE, key, sizeof(key)));
   uint8_t *longer = calloc(1, whole + 9);
   memcpy(longer, e->value, whole);
   free(e->value);
   e->value = longer;
   e->value_size = whole + 9;
   CHECK(!hit(AGX_WIN32_DISK_NATIVE, key, sizeof(key)));
   e->value_size = whole;
   grows = 1; CHECK(!hit(AGX_WIN32_DISK_NATIVE, key, sizeof(key))); grows = 0;

   /* a runtime that answers with another key's entry */
   any_key = 1;
   CHECK(hit(AGX_WIN32_DISK_NATIVE, key, sizeof(key)));
   CHECK(!hit(AGX_WIN32_DISK_NATIVE, "another key of a sh", sizeof(key)) && !hit(AGX_WIN32_DISK_PASSES, key, sizeof(key)));
   agx_win32_disk_identity("build 2", 7); /* the entry of another build, GPU or switch */
   CHECK(!hit(AGX_WIN32_DISK_NATIVE, key, sizeof(key)));
   any_key = 0;
   CHECK(!hit(AGX_WIN32_DISK_NATIVE, key, sizeof(key)));

   refuse = 1;
   put(AGX_WIN32_DISK_NATIVE, key, sizeof(key));
   refuse = 0;
   agx_win32_disk_stats(AGX_WIN32_DISK_NATIVE, s);
   CHECK(s[AGX_WIN32_DISK_REFUSED] == 1 && s[AGX_WIN32_DISK_STORES] == 1 && s[AGX_WIN32_DISK_BAD] >= whole);

   /* a kind that is not chosen: not asked for, not stored, not counted; the others as before */
   for (unsigned kind = 1; kind <= AGX_WIN32_DISK_KINDS; ++kind) {
      const struct agx_win32_disk_runtime some = {fake_get, fake_store, &lock, AGX_WIN32_DISK_ALL & ~AGX_WIN32_DISK_BIT(kind)};
      for (unsigned k = 1; k <= AGX_WIN32_DISK_KINDS; ++k) {
         const char name[2] = {(char)kind, (char)k};
         uint32_t a[AGX_WIN32_DISK_WORDS], b[AGX_WIN32_DISK_WORDS];
         const int asked = calls;
         const unsigned stored = count;
         agx_win32_disk_stats(k, a);
         agx_win32_disk_scope_begin(&outer, &some);
         CHECK(agx_win32_disk_active(k) == (k != kind));
         CHECK(!agx_win32_disk_get(k, name, sizeof(name), &size));
         agx_win32_disk_put(k, name, sizeof(name), value, sizeof(value));
         agx_win32_disk_scope_end(&outer);
         agx_win32_disk_stats(k, b);
         CHECK((calls - asked == 1) == (k != kind) && (count - stored == 1) == (k != kind));
         CHECK(b[AGX_WIN32_DISK_GETS] - a[AGX_WIN32_DISK_GETS] == (k != kind) && b[AGX_WIN32_DISK_STORES] - a[AGX_WIN32_DISK_STORES] == (k != kind));
         CHECK(b[AGX_WIN32_DISK_WRITTEN_BYTES] - a[AGX_WIN32_DISK_WRITTEN_BYTES] == (k != kind ? slots[count - 1].value_size : 0));
         CHECK(hit(k, name, sizeof(name)) == (k != kind));
         agx_win32_disk_stats(k, a);
         CHECK(a[AGX_WIN32_DISK_READ_BYTES] - b[AGX_WIN32_DISK_READ_BYTES] == (k != kind ? slots[count - 1].value_size : 0));
      }
   }

   pthread_t t[4];
   for (uintptr_t i = 0; i < 4; ++i) CHECK(!pthread_create(&t[i], NULL, worker, (void *)(i + 1)));
   for (unsigned i = 0; i < 4; ++i) CHECK(!pthread_join(t[i], NULL));
   puts("DISK_CACHE_PASS");
   return 0;
}
