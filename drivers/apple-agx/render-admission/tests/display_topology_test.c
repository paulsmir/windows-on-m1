#include <stdio.h>
#include "display_topology.h"

static unsigned int Failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); ++Failures; } } while (0)

/* C6 step 1: every display count 1..MAX starts with source i on target i;
 * every id at or beyond the count is unbound. */
static void TestIdentityBindingForEveryCount(void) {
  ADMISSION_DISPLAY_BINDING binding;
  unsigned int count, source;
  for (count = 1u; count <= ADMISSION_MAX_DISPLAYS; ++count) {
    AdmissionDisplayBindingIdentity(&binding, count);
    CHECK(binding.Count == count);
    for (source = 0u; source < ADMISSION_MAX_DISPLAYS + 2u; ++source)
      CHECK(AdmissionDisplayBindingTarget(&binding, source) ==
            (source < count ? source : ADMISSION_DISPLAY_UNBOUND));
  }
  /* The count is clamped, never zero and never beyond the arrays. */
  AdmissionDisplayBindingIdentity(&binding, 0u);
  CHECK(binding.Count == 1u);
  AdmissionDisplayBindingIdentity(&binding, ADMISSION_MAX_DISPLAYS + 5u);
  CHECK(binding.Count == ADMISSION_MAX_DISPLAYS);
  CHECK(AdmissionDisplayBindingTarget(0, 0u) == ADMISSION_DISPLAY_UNBOUND);
}

int main(void) {
  TestIdentityBindingForEveryCount();
  if (Failures != 0u)
    return 1;
  puts("display_topology_test: OK");
  return 0;
}
