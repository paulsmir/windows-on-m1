/* Weak definitions allow multi-TU host replays to use this forced include.
 * Existing semantic replays do not opt into diagnostic collection. */
#ifndef D3D12_WAIT_DISABLED_FIXTURE_H
#define D3D12_WAIT_DISABLED_FIXTURE_H
#include "../drivers/apple-agx/mesa/winsys/agx_win32_wait.h"
#ifdef __cplusplus
extern "C" {
#endif
__attribute__((weak)) unsigned (*AgxWin32WaitBeginHook)(unsigned);
__attribute__((weak)) void (*AgxWin32WaitEndHook)(unsigned);
__attribute__((weak)) unsigned AdmissionUmdWaitBegin(unsigned site) { (void)site; return 0; }
__attribute__((weak)) void AdmissionUmdWaitEnd(unsigned token) { (void)token; }
__attribute__((weak)) void AdmissionUmdWaitSetPhase(unsigned phase) { (void)phase; }
__attribute__((weak)) long long AdmissionUmdSlowWaitBegin(void) { return 0; }
__attribute__((weak)) void AdmissionUmdSlowWaitEnd(void *d, unsigned k, unsigned s, unsigned long long t, long long q) { (void)d; (void)k; (void)s; (void)t; (void)q; }
__attribute__((weak)) void AdmissionUmdKernelEnter(unsigned site) { (void)site; }
__attribute__((weak)) void AdmissionUmdKernelLeave(void) {}
__attribute__((weak)) unsigned AdmissionUmdKernelOthers(struct AgxUmdKernelOther *o, unsigned n) { (void)o; (void)n; return 0; }
__attribute__((weak)) void AdmissionUmdLockBegin(struct AgxUmdLockRecord *r, const void *d, const void *b, unsigned s, unsigned a, unsigned f) { (void)r; (void)d; (void)b; (void)s; (void)a; (void)f; }
__attribute__((weak)) void AdmissionUmdLockEnd(struct AgxUmdLockRecord *r, const void *d, long h) { (void)r; (void)d; (void)h; }
__attribute__((weak)) int AdmissionUmdWaitOutside(void *d, int leave) { (void)d; (void)leave; return 0; }
#ifdef __cplusplus
}
#endif
/* DEFER-MAP off: replays that extract one driver function see no pending map.
 * tests/test_umd_defer_map_wait.py runs the real settle function. */
#if defined(__cplusplus) && !defined(D3D12_PAGING_SETTLE_REAL)
enum { ADMISSION_UMD_SETTLE_SUBMIT = 1, ADMISSION_UMD_SETTLE_TOUCH, ADMISSION_UMD_SETTLE_COPY,
  ADMISSION_UMD_SETTLE_CPU_MAP, ADMISSION_UMD_SETTLE_TRIM, ADMISSION_UMD_SETTLE_FREE_VA,
  ADMISSION_UMD_SETTLE_DESTROY, ADMISSION_UMD_SETTLE_RESTORE };
template <class Device> static inline int AdmissionUmdGpuvaSettlePaging(Device *, unsigned) { return 1; }
template <class Device> static inline int settle_paging(Device *, unsigned, unsigned long long) { return 1; }
#endif
/* tests/test_umd_cpu_pool_rehome.py runs the real one. */
#ifdef __cplusplus
template <class Device> static inline void pool_pressure(Device *) {}
#endif
#endif
