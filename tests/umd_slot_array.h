/* The buffer slots of a host test's device: N plain slots in the place of ADMISSION_UMD_SLOT_TABLE
 * (umd_slot_table.h, which test_umd_slot_table.py runs). Tests set Active, Token and CopyHeld by hand, so
 * lookups scan and the held list names every slot: the code under test skips slots without CopyHeld. */
#ifndef UMD_SLOT_ARRAY_H
#define UMD_SLOT_ARRAY_H
struct ADMISSION_UMD_SLOT_ITEM {
  unsigned Index;
  operator unsigned() const { return Index; }
  void operator=(unsigned) {}
};
struct ADMISSION_UMD_SLOT_ITEMS {
  ADMISSION_UMD_SLOT_ITEM operator[](unsigned i) const { return {i}; }
};
struct ADMISSION_UMD_SLOT_LIST { ADMISSION_UMD_SLOT_ITEMS Items; unsigned Count; };
template <class S, unsigned N> struct ADMISSION_UMD_SLOT_ARRAY {
  S Slot[N];
  unsigned Live; /* not counted here */
  ADMISSION_UMD_SLOT_LIST Held, RingPending;
  S &operator[](unsigned i) { return Slot[i]; }
  const S &operator[](unsigned i) const { return Slot[i]; }
  S *begin() { return Slot; }
  S *end() { return Slot + N; }
  enum { Slots = N };
};
template <class T> static auto AdmissionUmdSlotFind(T *table, unsigned long long token)
    -> decltype(&(*table)[0u]) {
  for (unsigned i = 0; i < T::Slots; ++i)
    if ((*table)[i].Active && (*table)[i].Token == token) return &(*table)[i];
  return nullptr;
}
template <class T, class S> static unsigned AdmissionUmdSlotIndexOf(T *table, const S *slot) {
  return (unsigned)(slot - &(*table)[0u]);
}
template <class T> static auto AdmissionUmdSlotPeek(T *table) -> decltype(&(*table)[0u]) {
  for (unsigned i = 0; i < T::Slots; ++i)
    if (!(*table)[i].Active) return &(*table)[i];
  return nullptr;
}
template <class T, class S> static void AdmissionUmdSlotTake(T *, S *slot, unsigned long long token) {
  *slot = S();
  slot->Token = token;
  slot->Active = 1;
}
template <class T, class S> static void AdmissionUmdSlotRelease(T *, S *slot) { *slot = S(); }
template <class T, class S, class B> static void AdmissionUmdSlotSetNative(T *, S *slot, B bo) { slot->NativeBo = bo; }
static inline bool AdmissionUmdSlotListReserve(ADMISSION_UMD_SLOT_LIST *, unsigned) { return true; }
/* where a test does not take the real function */
template <class D> static auto find_slot(D *device, unsigned long long token)
    -> decltype(&device->ScreenBuffers[0u]) {
  return AdmissionUmdSlotFind(&device->ScreenBuffers, token);
}
template <class D, class S> static void AdmissionUmdScreenTakeSlot(D *device, S *slot, unsigned long long token) {
  AdmissionUmdSlotTake(&device->ScreenBuffers, slot, token);
}
template <class D> static void AdmissionUmdScreenSlotReceipt(D *) {}
template <class T> static void AdmissionUmdSlotTableFree(T *) {}
#define HELD_COUNT(device) ((unsigned)(sizeof((device)->ScreenBuffers.Slot) / sizeof((device)->ScreenBuffers.Slot[0])))
#define HELD_SLOT(device, i) (&(device)->ScreenBuffers[i])
#endif
