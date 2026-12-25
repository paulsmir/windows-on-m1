/* tests/test_compile_threads.py: the shader cost fixture run by several
 * threads at once. Every line it prints for a shader, the code bytes
 * included, must be what one thread alone gets. */
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static _Thread_local FILE *thread_out;
static int
thread_printf(const char *format, ...)
{
   va_list args;
   va_start(args, format);
   const int n = vfprintf(thread_out, format, args);
   va_end(args);
   return n;
}
#define main cost_main
#define printf(...) thread_printf(__VA_ARGS__)
#include "dxil_agx_cost_fixture.c"
#undef main
#undef printf

static int shaders;
static char **paths; /* path, root views, path, root views ... */
static char **expected;
static int wrong;

static char *
one(int i)
{
   char *text = NULL;
   size_t size = 0;
   thread_out = open_memstream(&text, &size);
   char *args[] = {"cost", paths[2 * i], "--production", "--soft-fault-loads", "--hex-main", "--print-bindings", paths[2 * i + 1], NULL};
   const int code = cost_main(7, args);
   fprintf(thread_out, "EXIT %d\n", code);
   fclose(thread_out);
   return text;
}

static void *
run(void *context)
{
   const int first = (int)(intptr_t)context;
   for (int n = 0; n < shaders; ++n) {
      /* neighbours meet on the same shader and on different ones */
      const int i = (n + first / 2) % shaders;
      char *text = one(i);
      if (strcmp(text, expected[i])) {
         __atomic_add_fetch(&wrong, 1, __ATOMIC_RELAXED);
         fprintf(stderr, "DIFFERENT %s\n", paths[2 * i]);
      }
      free(text);
   }
   return NULL;
}

int
main(int argc, char **argv)
{
   /* threads first: the once-per-process parts start under the race too */
   const int cold = !strcmp(argv[1], "cold"), threads = atoi(argv[2]);
   shaders = (argc - 3) / 2;
   paths = argv + 3;
   expected = calloc((size_t)shaders, sizeof(*expected));
   pthread_t id[16];
   qsort(expected, 0, sizeof(*expected), NULL); /* the fixture's own qsort finds the platform's once */
   if (cold) {
      /* nothing to compare with yet: this pass is for the race detector */
      for (int i = 0; i < shaders; ++i)
         expected[i] = "";
      for (int t = 0; t < threads; ++t)
         pthread_create(&id[t], NULL, run, (void *)(intptr_t)t);
      for (int t = 0; t < threads; ++t)
         pthread_join(id[t], NULL);
      wrong = 0;
   }
   unsigned long long bytes = 0;
   for (int i = 0; i < shaders; ++i) {
      expected[i] = one(i);
      bytes += strlen(expected[i]);
   }
   for (int t = 0; t < threads; ++t)
      pthread_create(&id[t], NULL, run, (void *)(intptr_t)t);
   for (int t = 0; t < threads; ++t)
      pthread_join(id[t], NULL);
   fprintf(stdout, "THREADS %d shaders %d bytes %llu wrong %d\n", threads, shaders, bytes, wrong);
   return wrong != 0;
}
