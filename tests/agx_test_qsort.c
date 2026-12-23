/* Test-only qsort for the offline compiler fixture (tests/dxil_agx_cost_fixture.c, linked by tools/agx_shader_cost.py):
 * a definition in the executable binds ahead of libSystem for the static Mesa archive members, so it decides the tie
 * order every qsort call in the compiler sees. It reproduces the platform dependence of an unstable sort with a comparator
 * that has ties (MSVC UCRT on Windows vs the host libc here) - tests/test_promote_constants_order.py.
 *   AGX_TEST_QSORT unset    -> the platform qsort (dlsym RTLD_NEXT): the fixture behaves as before
 *   AGX_TEST_QSORT=stable   -> stable merge sort: equal elements keep their input order
 *   AGX_TEST_QSORT=ucrt     -> the Windows C runtime's order (the guest's compile)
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

static void
agx_test_swap(char *x, char *y, size_t w)
{
   for (size_t i = 0; x != y && i < w; ++i) {
      char c = x[i];
      x[i] = y[i];
      y[i] = c;
   }
}

/* the tie order of the Windows C runtime: selection sort up to 8 elements, median of three above */
static void
agx_test_ucrt(char *a, long lo, long hi, size_t w, agx_test_cmp cmp)
{
#define AT(i) (a + (size_t)(i) * w)
   while (lo < hi) {
      const long n = hi - lo + 1;
      if (n <= 8) {
         for (; hi > lo; --hi) {
            long m = lo;
            for (long p = lo + 1; p <= hi; ++p)
               if (cmp(AT(p), AT(m)) > 0)
                  m = p;
            agx_test_swap(AT(m), AT(hi), w);
         }
         return;
      }
      long mid = lo + n / 2, l = lo, h = hi;
      if (cmp(AT(lo), AT(mid)) > 0)
         agx_test_swap(AT(lo), AT(mid), w);
      if (cmp(AT(lo), AT(hi)) > 0)
         agx_test_swap(AT(lo), AT(hi), w);
      if (cmp(AT(mid), AT(hi)) > 0)
         agx_test_swap(AT(mid), AT(hi), w);
      for (;;) {
         if (mid > l)
            do
               l++;
            while (l < mid && cmp(AT(l), AT(mid)) <= 0);
         if (mid <= l)
            do
               l++;
            while (l <= hi && cmp(AT(l), AT(mid)) <= 0);
         do
            h--;
         while (h > mid && cmp(AT(h), AT(mid)) > 0);
         if (h < l)
            break;
         agx_test_swap(AT(l), AT(h), w);
         if (mid == h)
            mid = l;
      }
      h++;
      if (mid < h)
         do
            h--;
         while (h > mid && cmp(AT(h), AT(mid)) == 0);
      if (mid >= h)
         do
            h--;
         while (h > lo && cmp(AT(h), AT(mid)) == 0);
      agx_test_ucrt(a, lo, h, w, cmp);
      lo = l;
   }
#undef AT
}

void
qsort(void *base, size_t n, size_t w, agx_test_cmp cmp)
{
   const char *mode = getenv("AGX_TEST_QSORT");
   if (mode && !strcmp(mode, "ucrt")) {
      agx_test_ucrt(base, 0, (long)n - 1, w, cmp);
      return;
   }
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
