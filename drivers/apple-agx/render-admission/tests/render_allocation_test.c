#include "render_allocation.h"

#include <assert.h>
#include <string.h>

static void test_displayable_resource_metadata(void) {
  ADMISSION_PRESENT_RESOURCE_DATA data = {
      ADMISSION_PRESENT_RESOURCE_MAGIC, ADMISSION_PRESENT_RESOURCE_VERSION,
      sizeof(ADMISSION_PRESENT_RESOURCE_DATA),
      ADMISSION_PRESENT_RESOURCE_WRITTEN_PRIMARY, 0u, 0u, 0u};
  ADMISSION_PRESENT_RESOURCE_DATA opened;
  assert(AdmissionPresentResourceDataValid(&data));
  memcpy(&opened, &data, sizeof(opened));
  assert(AdmissionPresentResourceDataValid(&opened));
  opened.Flags = 0u; /* Ordinary shared BGRA is not a written primary. */
  assert(AdmissionPresentResourceDataValid(&opened));
  /* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? v4 may label an
   * auxiliary converted surface; legacy v3 must not acquire that meaning,
   * and unrecognized flag bits must still fail closed. */
  opened.Flags = ADMISSION_PRESENT_RESOURCE_CONVERTED;
  assert(AdmissionPresentResourceDataValid(&opened));
  opened.Version = 3u;
  assert(!AdmissionPresentResourceDataValid(&opened));
  opened.Flags = 0u;
  assert(AdmissionPresentResourceDataValid(&opened));
  /* D1: a pool placement is a v4 request and contradicts a scan-out
   * primary, whose place is segment 2. */
  opened = data;opened.Flags = ADMISSION_PRESENT_RESOURCE_POOL;
  assert(AdmissionPresentResourceDataValid(&opened));
  opened.Flags |= ADMISSION_PRESENT_RESOURCE_CONVERTED;
  assert(AdmissionPresentResourceDataValid(&opened));
  opened.Flags |= ADMISSION_PRESENT_RESOURCE_WRITTEN_PRIMARY;
  assert(!AdmissionPresentResourceDataValid(&opened));
  opened.Flags = ADMISSION_PRESENT_RESOURCE_POOL;opened.Version = 3u;
  assert(!AdmissionPresentResourceDataValid(&opened));
  /* EXP3310: only converted storage can hold encoded half-float values. */
  opened = data;opened.Flags = ADMISSION_PRESENT_RESOURCE_SRGB_ENCODED;
  assert(!AdmissionPresentResourceDataValid(&opened));
  opened.Flags |= ADMISSION_PRESENT_RESOURCE_CONVERTED;
  assert(AdmissionPresentResourceDataValid(&opened));
  opened.Version = 3u;
  assert(!AdmissionPresentResourceDataValid(&opened));
  opened = data;opened.Flags = 32u;
  assert(!AdmissionPresentResourceDataValid(&opened));
  opened = data;opened.Format = 65u; /* the creator's DXGI format: opaque */
  assert(AdmissionPresentResourceDataValid(&opened));
  opened = data;opened.Bytes--;
  assert(!AdmissionPresentResourceDataValid(&opened));
  opened = data;opened.Version++;
  assert(!AdmissionPresentResourceDataValid(&opened));
  assert(!AdmissionPresentResourceDataValid(0));
}

/* EXP954: dxgkrnl DXGDEVICE::SetDisplayMode compares the primary's
 * DxgkDdiDescribeAllocation RefreshRate with the current mode and returns
 * STATUS_GRAPHICS_PRESENT_DENIED on mismatch, so the KMD must report the
 * refresh rate the primary was created with (DXGI_DDI_PRIMARY_DESC). */
static void test_primary_refresh_rate_round_trip(void) {
  ADMISSION_PRESENT_RESOURCE_DATA data = {
      ADMISSION_PRESENT_RESOURCE_MAGIC, ADMISSION_PRESENT_RESOURCE_VERSION,
      sizeof(ADMISSION_PRESENT_RESOURCE_DATA),
      ADMISSION_PRESENT_RESOURCE_WRITTEN_PRIMARY, 0u,
      266630000u, 4443844u};
  unsigned int numerator = 7u, denominator = 7u;
  assert(AdmissionPresentResourceDataValid(&data));
  AdmissionPresentResourceRefreshRate(&data, &numerator, &denominator);
  assert(numerator == 266630000u && denominator == 4443844u);
  data.RefreshNumerator = 0u;
  data.RefreshDenominator = 0u; /* not a primary: no created-with rate */
  assert(AdmissionPresentResourceDataValid(&data));
  AdmissionPresentResourceRefreshRate(&data, &numerator, &denominator);
  assert(numerator == 0u && denominator == 1u);
  data.RefreshNumerator = 60u; /* a rate needs a non-zero denominator */
  assert(!AdmissionPresentResourceDataValid(&data));
  AdmissionPresentResourceRefreshRate(0, &numerator, &denominator);
  assert(numerator == 0u && denominator == 1u);
}

static void test_surface_and_64k_contract(void) {
  ADMISSION_ALLOCATION_DESCRIPTION description;
  unsigned long long aligned = 0;

  assert(AdmissionAllocationDescribe(2560u, 1600u, 4u, 3u, 21u, 0u,
                                     &description));
  assert(description.Pitch == 10240u);
  assert(description.Size == 0xfa0000ULL);
  assert(AdmissionAllocationDescriptionValid(&description));
  assert(AdmissionAllocationAlign64K(description.Size, &aligned));
  assert(aligned == 0xfa0000ULL);
  assert(AdmissionAllocationPitchAlignedSize(description.Size, 0u) == 0ULL);
  assert(AdmissionAllocationPitchAlignedSize(0x10001ULL, 1u) == 0x20000ULL);
  /* Shared allocations may use a larger aligned pitch and padded backing. */
  description.Pitch += 16u;
  description.Size = (unsigned long long)description.Pitch * description.Height + 128u;
  assert(AdmissionAllocationDescriptionValid(&description));
  description.Size = (unsigned long long)description.Pitch * description.Height - 1u;
  assert(!AdmissionAllocationDescriptionValid(&description));
  description.Size++;
  assert(AdmissionAllocationDescriptionValid(&description));
  description.Pitch++;
  assert(!AdmissionAllocationDescriptionValid(&description));
  assert(!AdmissionAllocationDescribe(0xffffffffu, 0xffffffffu, 4u, 3u,
                                      21u, 0u, &description));
}

static void test_handle_lifetime_blocks_open_destroy(void) {
  ADMISSION_ALLOCATION_DESCRIPTION description;
  ADMISSION_ALLOCATION_OBJECT allocation;

  assert(AdmissionAllocationDescribe(64u, 64u, 4u, 1u, 2u, 1u,
                                     &description));
  assert(AdmissionAllocationCreate(&description, &allocation));
  assert(AdmissionAllocationOpen(&allocation));
  assert(!AdmissionAllocationDestroy(&allocation));
  assert(AdmissionAllocationClose(&allocation));
  assert(!AdmissionAllocationClose(&allocation));
  assert(AdmissionAllocationDestroy(&allocation));
  assert(!AdmissionAllocationDestroy(&allocation));
}

static void test_invalid_create_does_not_mutate(void) {
  ADMISSION_ALLOCATION_DESCRIPTION description;
  ADMISSION_ALLOCATION_OBJECT allocation;
  ADMISSION_ALLOCATION_OBJECT before;

  assert(AdmissionAllocationDescribe(64u, 64u, 4u, 1u, 2u, 0u,
                                     &description));
  description.Reserved = 1u;
  memset(&allocation, 0x5a, sizeof(allocation));
  before = allocation;
  assert(!AdmissionAllocationCreate(&description, &allocation));
  assert(memcmp(&allocation, &before, sizeof(allocation)) == 0);
}

static void test_allocation_contains_bounded_render_view(void) {
  ADMISSION_ALLOCATION_DESCRIPTION description;

  /* EXP709: the standard runtime's native batch targets its full 2560x1600
     swap-chain allocation.  A valid native view is bounded by the allocation
     description; it is not restricted to the old 16x16 host fixture. */
  assert(AdmissionAllocationDescribe(2560u, 1600u, 4u, 3u, 21u, 0u,
                                     &description));
  assert(AdmissionAllocationContainsView(
      &description, 2560u, 1600u, 10240u, 0xfa0000u));
  assert(!AdmissionAllocationContainsView(
      &description, 2561u, 1600u, 10240u, 0xfa0000u));
  assert(!AdmissionAllocationContainsView(
      &description, 2560u, 1600u, 10256u, 0xfa0000u));

  assert(AdmissionAllocationDescribe(16u, 256u, 4u, 3u, 21u, 0u,
                                     &description));
  assert(description.Pitch == 64u && description.Size == 0x4000u);
  assert(AdmissionAllocationContainsView(
      &description, 16u, 16u, 64u, 0x4000u));
  assert(!AdmissionAllocationContainsView(
      &description, 17u, 16u, 64u, 0x4000u));
  assert(!AdmissionAllocationContainsView(
      &description, 16u, 257u, 64u, 0x4000u));
  assert(!AdmissionAllocationContainsView(
      &description, 16u, 16u, 80u, 0x4000u));
  assert(!AdmissionAllocationContainsView(
      &description, 16u, 16u, 64u, 1023u));
}

int main(void) {
  test_primary_refresh_rate_round_trip();
  test_displayable_resource_metadata();
  test_surface_and_64k_contract();
  test_handle_lifetime_blocks_open_destroy();
  test_invalid_create_does_not_mutate();
  test_allocation_contains_bounded_render_view();
  return 0;
}
