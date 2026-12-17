/* Test-only qsort for the offline compiler fixture (tests/dxil_agx_cost_fixture.c, linked by tools/agx_shader_cost.py):
 * a definition in the executable binds ahead of libSystem for the static Mesa archive members, so it decides the tie
 * order every qsort call in the compiler sees. It reproduces the platform dependence of an unstable sort with a comparator
 * that has ties (MSVC UCRT on Windows vs the host libc here) - tests/test_promote_constants_order.py.
 *   AGX_TEST_QSORT unset    -> the platform qsort (dlsym RTLD_NEXT): the fixture behaves as before
 *   AGX_TEST_QSORT=stable   -> stable merge sort: equal elements keep their input order
 *   AGX_TEST_QSORT=reverse  -> stable merge sort, then every run of equal elements reversed */
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>

typedef int (*agx_test_cmp)(const void *, const void *);

static void
agx_test_merge(char *a, char *t, size_t n, size_t w, agx_test_cmp cmp)
{
   if (n < 2)
      return;
   size_t h = n / 2;
   agx_test_merge(a, t, h, w, cmp);
   agx_test_merge(a + h * w, t, n - h, w, cmp);
   size_t i = 0, j = h, k = 0;
   while (i < h && j < n) {
      if (cmp(a + j * w, a + i * w) < 0)
         memcpy(t + (k++) * w, a + (j++) * w, w);
      else
         memcpy(t + (k++) * w, a + (i++) * w, w);
   }
   while (i < h)
      memcpy(t + (k++) * w, a + (i++) * w, w);
   while (j < n)
      memcpy(t + (k++) * w, a + (j++) * w, w);
   memcpy(a, t, n * w);
}

void
qsort(void *base, size_t n, size_t w, agx_test_cmp cmp)
{
   const char *mode = getenv("AGX_TEST_QSORT");
   if (!mode || (strcmp(mode, "stable") && strcmp(mode, "reverse"))) {
      static void (*platform)(void *, size_t, size_t, agx_test_cmp);
      if (!platform)
         platform = (void (*)(void *, size_t, size_t, agx_test_cmp))dlsym(RTLD_NEXT, "qsort");
      platform(base, n, w, cmp);
      return;
   }
   if (n < 2)
      return;
   char *a = base, *t = malloc(n * w), *x = malloc(w);
   agx_test_merge(a, t, n, w, cmp);
   if (!strcmp(mode, "reverse")) {
      for (size_t s = 0; s < n;) {
         size_t e = s + 1;
         while (e < n && cmp(a + s * w, a + e * w) == 0)
            e++;
         for (size_t lo = s, hi = e - 1; lo < hi; lo++, hi--) {
            memcpy(x, a + lo * w, w);
            memcpy(a + lo * w, a + hi * w, w);
            memcpy(a + hi * w, x, w);
         }
         s = e;
      }
   }
   free(t);
   free(x);
}
