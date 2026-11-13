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

/* C6 step 3: N-target topologies (N = 2..MAX), checked as the VidPN DDIs
 * check them. */
static void TestTopologiesForNTargets(unsigned int n) {
  ADMISSION_DISPLAY_BINDING c, b;
  unsigned int all = ADMISSION_DISPLAY_ALL_MASK(n), s, t, k;
  /* Extend: every source on its own target. */
  AdmissionDisplayTopologyBegin(&c, n, all);
  for (s = 0u; s < n; ++s)
    CHECK(AdmissionDisplayTopologyAdd(&c, s, s) == ADMISSION_TOPOLOGY_OK);
  CHECK(AdmissionDisplayTopologyPaths(&c) == n);
  /* Extend with any permutation (rotation) of the targets. */
  AdmissionDisplayTopologyBegin(&c, n, all);
  for (s = 0u; s < n; ++s)
    CHECK(AdmissionDisplayTopologyAdd(&c, s, (s + 1u) % n) == ADMISSION_TOPOLOGY_OK);
  CHECK(AdmissionDisplayTopologyPaths(&c) == n);
  /* Any single display only: one source (any) on one target (any), e.g.
   * "second screen only" is source 0 on target 1. */
  for (s = 0u; s < n; ++s)
    for (t = 0u; t < n; ++t) {
      AdmissionDisplayTopologyBegin(&c, n, all);
      CHECK(AdmissionDisplayTopologyAdd(&c, s, t) == ADMISSION_TOPOLOGY_OK);
      CHECK(AdmissionDisplayTopologyPaths(&c) == 1u);
      CHECK(c.SourceToTarget[s] == t);
      for (k = 0u; k < n; ++k)
        if (k != s)
          CHECK(c.SourceToTarget[k] == ADMISSION_DISPLAY_UNBOUND);
    }
  /* Clone refused: one source on two targets. */
  for (t = 1u; t < n; ++t) {
    AdmissionDisplayTopologyBegin(&c, n, all);
    CHECK(AdmissionDisplayTopologyAdd(&c, 0u, 0u) == ADMISSION_TOPOLOGY_OK);
    CHECK(AdmissionDisplayTopologyAdd(&c, 0u, t) == ADMISSION_TOPOLOGY_CLONE);
    CHECK(AdmissionDisplayTopologyPaths(&c) == 1u && c.SourceToTarget[0] == 0u);
  }
  /* Two sources on one target refused. */
  AdmissionDisplayTopologyBegin(&c, n, all);
  CHECK(AdmissionDisplayTopologyAdd(&c, 0u, n - 1u) == ADMISSION_TOPOLOGY_OK);
  CHECK(AdmissionDisplayTopologyAdd(&c, 1u, n - 1u) == ADMISSION_TOPOLOGY_TARGET_SHARED);
  /* More sources than connected targets: k connected, the k+1-th path
   * finds no connected target left. */
  for (k = 1u; k < n; ++k) {
    AdmissionDisplayTopologyBegin(&c, n, ADMISSION_DISPLAY_ALL_MASK(k));
    for (s = 0u; s < k; ++s)
      CHECK(AdmissionDisplayTopologyAdd(&c, s, s) == ADMISSION_TOPOLOGY_OK);
    CHECK(AdmissionDisplayTopologyAdd(&c, k, k) == ADMISSION_TOPOLOGY_TARGET_ABSENT);
    CHECK(AdmissionDisplayTopologyAdd(&c, k, 0u) == ADMISSION_TOPOLOGY_TARGET_SHARED);
    CHECK(AdmissionDisplayTopologyPaths(&c) == k);
  }
  /* Ids beyond the display count. */
  AdmissionDisplayTopologyBegin(&c, n, all);
  CHECK(AdmissionDisplayTopologyAdd(&c, n, 0u) == ADMISSION_TOPOLOGY_SOURCE_RANGE);
  CHECK(AdmissionDisplayTopologyAdd(&c, 0u, n) == ADMISSION_TOPOLOGY_TARGET_RANGE);
  CHECK(AdmissionDisplayTopologyPaths(&c) == 0u);
  /* Commit into the adapter binding: source 0 moves to the last target and
   * the source that drove it loses it. */
  AdmissionDisplayBindingIdentity(&b, n);
  CHECK(AdmissionDisplayBindingSet(&b, 0u, n - 1u) == 1u);
  CHECK(AdmissionDisplayBindingTarget(&b, 0u) == n - 1u);
  CHECK(AdmissionDisplayBindingTarget(&b, n - 1u) == ADMISSION_DISPLAY_UNBOUND);
  for (s = 1u; s + 1u < n; ++s)
    CHECK(AdmissionDisplayBindingTarget(&b, s) == s);
  CHECK(AdmissionDisplayBindingSet(&b, n, 0u) == 0u);
  CHECK(AdmissionDisplayBindingSet(&b, 0u, n) == 0u);
}

/* At N = 1 (the panel today) every second path is refused, as the
 * single-path code refused it. */
static void TestOneTarget(void) {
  ADMISSION_DISPLAY_BINDING c;
  AdmissionDisplayTopologyBegin(&c, 1u, ADMISSION_DISPLAY_ALL_MASK(1u));
  CHECK(AdmissionDisplayTopologyAdd(&c, 0u, 1u) == ADMISSION_TOPOLOGY_TARGET_RANGE);
  CHECK(AdmissionDisplayTopologyAdd(&c, 1u, 0u) == ADMISSION_TOPOLOGY_SOURCE_RANGE);
  CHECK(AdmissionDisplayTopologyAdd(&c, 0u, 0u) == ADMISSION_TOPOLOGY_OK);
  CHECK(AdmissionDisplayTopologyAdd(&c, 0u, 0u) == ADMISSION_TOPOLOGY_CLONE);
  CHECK(AdmissionDisplayTopologyAdd(&c, 1u, 1u) == ADMISSION_TOPOLOGY_SOURCE_RANGE);
}

int main(void) {
  unsigned int n;
  TestIdentityBindingForEveryCount();
  TestOneTarget();
  for (n = 2u; n <= ADMISSION_MAX_DISPLAYS; ++n)
    TestTopologiesForNTargets(n);
  if (Failures != 0u)
    return 1;
  puts("display_topology_test: OK");
  return 0;
}
