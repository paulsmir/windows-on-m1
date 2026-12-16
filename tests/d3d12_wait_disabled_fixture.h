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
/* T8 E4 Submit event (umd.c): keyword off in host replays */
__attribute__((weak)) unsigned long long AdmissionUmdEtwSubmitBegin(void) { return 0; }
__attribute__((weak)) void AdmissionUmdEtwSubmit(unsigned long long begin, const void *device,
    unsigned int sequence, unsigned int touch, long status, unsigned int command_bytes,
    const void *private_data, unsigned int private_bytes) {
  (void)begin; (void)device; (void)sequence; (void)touch; (void)status;
  (void)command_bytes; (void)private_data; (void)private_bytes;
}
#ifdef __cplusplus
}
#endif
#endif
