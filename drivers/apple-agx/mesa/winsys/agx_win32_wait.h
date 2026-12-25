/* MIT: bounded CPU wait attribution. IDs are a versioned trace ABI. */
#ifndef AGX_WIN32_WAIT_H
#define AGX_WIN32_WAIT_H

enum AgxWaitSite {
  AgxWaitCpuFence=1, AgxWaitPagingFence, AgxWaitRenderFence,
  AgxWaitMakeResident, AgxWaitAllocate, AgxWaitLock, AgxWaitEscape,
  AgxWaitCopyEscape, AgxWaitSubmit, AgxWaitInflightSlot, AgxWaitBatchPoll,
  AgxWaitBatchSlot, AgxWaitSyncWriter, AgxWaitSyncReaders, AgxWaitFlush,
  AgxWaitStagingBlit, AgxWaitTransferMap, AgxWaitQueryCreate,
  AgxWaitQueryCommand, AgxWaitQueryIncrement, AgxWaitContextRetire,
  AgxWaitOwnerLock, AgxWaitEvent, AgxWaitQueryWriters, AgxWaitBoCreate,
  AgxWaitCountMap, AgxWaitSceneEscape, AgxWaitPoolMapEscape,
  AgxWaitNativeReadyEscape, AgxWaitCompletionEscape, AgxWaitTimestampEscape,
  AgxWaitFrameArmEscape, AgxWaitAllocateCanonical, AgxWaitLockHash,
  AgxWaitLockTransfer, AgxWaitEvict, AgxWaitMapGpuVa, AgxWaitReserveGpuVa,
  AgxWaitFreeGpuVa,
  AgxWaitSiteCount
};
enum AgxWaitPhase {
  AgxWaitPhaseOther, AgxWaitPhaseQueryBegin, AgxWaitPhaseQueryEnd,
  AgxWaitPhaseQueryResolve, AgxWaitPhaseDraw, AgxWaitPhaseDispatch,
  AgxWaitPhaseSubmit, AgxWaitPhaseCount
};
#ifdef __cplusplus
extern "C" {
#endif
/* Defined in the native BO adapter, also linked by GL. No hook means no clock.
 * The D3D12 owner installs the thread-local UMD collector once at creation. */
extern unsigned (*AgxWin32WaitBeginHook)(unsigned site);
extern void (*AgxWin32WaitEndHook)(unsigned token);
unsigned AdmissionUmdWaitBegin(unsigned site);
void AdmissionUmdWaitEnd(unsigned token);
int AdmissionUmdWaitExecuteBegin(void);
unsigned AdmissionUmdWaitSerial(void);
/* EXP2210: per-class wait us since the previous submission; returns flags. */
unsigned AdmissionUmdWaitSubmitDelta(unsigned *serial, unsigned out_us[6]);
void AdmissionUmdWaitExecuteEnd(long status);
void AdmissionUmdWaitSetPhase(unsigned phase);
/* One wait of a buffer, when it took 1 ms or more: measure-slow-buffer-wait
 * {kind, site, class, KiB, us, token, label as four little-endian ASCII words}.
 * Begin is 0 without a trace, and End then does nothing. */
enum AgxSlowWaitKind { AgxSlowWaitLock = 1, AgxSlowWaitPaging };
long long AdmissionUmdSlowWaitBegin(void);
void AdmissionUmdSlowWaitEnd(void *device, unsigned kind, unsigned site,
                             unsigned long long token, long long start);
/* 1 before and 0 after a wait in the kernel for a buffer nobody else knows
 * yet: leaves the owner's lock if the calling thread fills spares. Returns
 * whether it is that thread; -1 only asks. */
int AdmissionUmdWaitOutside(void *device, int leave);
#ifdef __cplusplus
}
#endif
static inline unsigned AgxWin32WaitBegin(unsigned site) {
  return AgxWin32WaitBeginHook ? AgxWin32WaitBeginHook(site) : 0;
}
static inline void AgxWin32WaitEnd(unsigned token) {
  if (token && AgxWin32WaitEndHook) AgxWin32WaitEndHook(token);
}
#ifdef __cplusplus
struct AgxUmdWaitScope {
  unsigned Token;
  explicit AgxUmdWaitScope(unsigned site) : Token(AdmissionUmdWaitBegin(site)) {}
  ~AgxUmdWaitScope() { AdmissionUmdWaitEnd(Token); }
  AgxUmdWaitScope(const AgxUmdWaitScope &) = delete;
  AgxUmdWaitScope &operator=(const AgxUmdWaitScope &) = delete;
};
#endif
#endif
