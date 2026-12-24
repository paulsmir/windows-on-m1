/* The desktop decides how many devices live at once (one D3DKMTCreateDevice
 * each for DWM, Explorer, every browser and WebView2 GPU process, Steam ...).
 * OBS-GAMES 2026-12-24: DxgkDdiCreateDevice refused 66 creations with
 * STATUS_INVALID_PARAMETER at 64 live devices, so Portal 2 and Counter-Strike
 * could not start. And DxgkDdiCreateDevice / DxgkDdiDestroyDevice are Level
 * Zero DDIs: threads of different processes run them at the same time. */
#include "render_objects.h"

#include <assert.h>
#include <pthread.h>
#include <stdlib.h>

#define DESKTOP_DEVICES 500u
#define THREADS 8u
#define ROUNDS 20000u

static ADMISSION_OBJECT_ADAPTER Shared;

static void test_new_process_after_a_full_desktop(void) {
  ADMISSION_OBJECT_ADAPTER adapter;
  ADMISSION_OBJECT_DEVICE *devices = calloc(DESKTOP_DEVICES, sizeof(*devices));
  ADMISSION_OBJECT_DEVICE late;
  unsigned int i;
  assert(devices != NULL);
  AdmissionObjectsInitializeAdapter(&adapter);
  assert(AdmissionObjectsStartAdapter(&adapter));
  for (i = 0u; i < DESKTOP_DEVICES; ++i)
    assert(AdmissionObjectsCreateDevice(&adapter, (void *)1, 0u, &devices[i]));
  assert(AdmissionObjectsCreateDevice(&adapter, (void *)1, 0u, &late));
  assert(AdmissionObjectsDestroyDevice(&late));
  for (i = 0u; i < DESKTOP_DEVICES; ++i)
    assert(AdmissionObjectsDestroyDevice(&devices[i]));
  assert(adapter.DeviceCount == 0u);
  assert(AdmissionObjectsStopAdapter(&adapter));
  free(devices);
}

static void test_count_never_wraps(void) {
  ADMISSION_OBJECT_ADAPTER adapter;
  ADMISSION_OBJECT_DEVICE device;
  AdmissionObjectsInitializeAdapter(&adapter);
  assert(AdmissionObjectsStartAdapter(&adapter));
  adapter.DeviceCount = 0xffffffffu;
  assert(!AdmissionObjectsCreateDevice(&adapter, (void *)1, 0u, &device));
  assert(adapter.DeviceCount == 0xffffffffu);
}

static void *process_thread(void *argument) {
  ADMISSION_OBJECT_DEVICE device;
  unsigned int i;
  (void)argument;
  for (i = 0u; i < ROUNDS; ++i) {
    if (!AdmissionObjectsCreateDevice(&Shared, (void *)1, 0u, &device))
      return (void *)1;
    if (!AdmissionObjectsDestroyDevice(&device))
      return (void *)2;
  }
  return NULL;
}

static void test_concurrent_processes_leave_no_count_behind(void) {
  pthread_t threads[THREADS];
  unsigned int i;
  AdmissionObjectsInitializeAdapter(&Shared);
  assert(AdmissionObjectsStartAdapter(&Shared));
  for (i = 0u; i < THREADS; ++i)
    assert(pthread_create(&threads[i], NULL, process_thread, NULL) == 0);
  for (i = 0u; i < THREADS; ++i) {
    void *result = NULL;
    assert(pthread_join(threads[i], &result) == 0);
    assert(result == NULL);
  }
  assert(Shared.DeviceCount == 0u);
  assert(AdmissionObjectsStopAdapter(&Shared));
}

int main(int argc, char **argv) {
  (void)argv;
  if (argc > 1) {
    test_concurrent_processes_leave_no_count_behind();
    return 0;
  }
  test_new_process_after_a_full_desktop();
  test_count_never_wraps();
  return 0;
}
