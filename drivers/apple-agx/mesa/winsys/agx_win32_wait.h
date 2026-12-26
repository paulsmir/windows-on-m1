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
/* What each thread of the process is doing in our kernel calls and waits,
 * always on: a thread that stands is not alone, and the one that holds what it
 * waits for is here if it stands at one of our sites. It is NOT here if it
 * computes, or is in a kernel call without a site (some unlocks and
 * deallocations): the lock record's Holder names the thread that has the
 * owner's lock. An entry belongs to a thread only between its outermost Enter
 * and Leave, so a thread that ends leaves none. Sites are AgxWaitSite, or
 * AgxUmdKernelSite for calls without a wait site. Calls the runtime makes
 * itself are not here. Read without a lock: a snapshot. */
enum AgxUmdKernelSite {
  AgxUmdKernelDeallocate = 64, AgxUmdKernelUnlock, AgxUmdKernelSignal,
  AgxUmdKernelQueueWait, AgxUmdKernelQueueSignal, AgxUmdKernelHeapLock
};
#define AGX_UMD_KERNEL_THREADS 32u
#define AGX_UMD_KERNEL_DEPTH 6u
#define AGX_UMD_KERNEL_MAGIC 0x3144524854584741ull /* "AGXTHRD1" */
struct AgxUmdKernelThread { /* one cache line of 64 bytes */
  volatile long Thread; /* 0: free */
  volatile unsigned Depth;
  unsigned Site[AGX_UMD_KERNEL_DEPTH], Tick[AGX_UMD_KERNEL_DEPTH]; /* GetTickCount64 */
  unsigned Reserved[2];
};
struct AgxUmdKernelThreads {
  unsigned long long Magic, Reserved[7];
  struct AgxUmdKernelThread Entry[AGX_UMD_KERNEL_THREADS];
};
extern struct AgxUmdKernelThreads AgxUmdKernelThreads;
void AdmissionUmdKernelEnter(unsigned site);
void AdmissionUmdKernelLeave(void);
/* Thread, innermost site | outermost site << 16, ms since the innermost began. */
struct AgxUmdKernelOther { unsigned Thread, Site, Ms; };
/* The other threads, the longest standing first; returns how many there are. */
unsigned AdmissionUmdKernelOthers(struct AgxUmdKernelOther *out, unsigned limit);

/* A pfnLockCb or pfnLock2Cb, written BEFORE the call enters the kernel, always
 * on (EXP3331: one stood 76.5 s and nothing told for what). One copy is on the caller's
 * stack, so a dump of the stacks alone holds it. The other is in
 * AgxUmdLockRecords, where a call that has not returned is never overwritten.
 * Search a dump for "AGXLOCK1". A call of more than 1 s also writes
 * measure-lock-stall-wait and measure-lock-stall-end-wait. */
#define AGX_UMD_LOCK_MAGIC 0x314b434f4c584741ull
#define AGX_UMD_LOCK_RECORDS 16u
#define AGX_UMD_LOCK_OTHERS 8u
enum AgxUmdLockState { AgxUmdLockInKernel = 1, AgxUmdLockReturned };
enum AgxUmdLockBuffer { /* Buffer */
  AgxUmdLockResident = 1, AgxUmdLockMapped = 2, AgxUmdLockSystemDirect = 4,
  AgxUmdLockDirect = 8, AgxUmdLockGpuWritten = 16, AgxUmdLockSubmitted = 32,
  AgxUmdLockBorrowed = 64, AgxUmdLockComplete = 128 /* its creation is finished */
};
#define AGX_UMD_LOCK_WAY2 0x80000000u /* in LockFlags: pfnLock2Cb, which has no flags */
#define AGX_UMD_LOCK_INGRESS 0x40000000u /* with it: because a queue has deferred work */
struct AgxUmdLockRecord {
  unsigned long long Magic;
  volatile long State; /* AgxUmdLockState */
  unsigned Sequence, Thread, Site; /* AgxWaitLock, -Hash, -Transfer or AgxUmdKernelHeapLock */
  unsigned Allocation, LockFlags, ClassId, Buffer;
  unsigned long long Token, Bytes;
  unsigned long long LastUse; /* render fence of the buffer's last submission, 0: none */
  unsigned long long Submitted, Completed; /* render fences of the device */
  unsigned long long PagingPending, PagingDone; /* deferred maps */
  long long Start, Ticks; /* QPC */
  int Result, Entry;
  unsigned OtherCount;
  struct AgxUmdKernelOther Others[AGX_UMD_LOCK_OTHERS];
  unsigned Holder; /* thread that has the owner's lock, 0: none or unknown */
};
extern struct AgxUmdLockRecord AgxUmdLockRecords[AGX_UMD_LOCK_RECORDS];
void AdmissionUmdLockBegin(struct AgxUmdLockRecord *record, const void *device,
                           const void *slot, unsigned site, unsigned allocation, unsigned flags);
void AdmissionUmdLockEnd(struct AgxUmdLockRecord *record, const void *device, long result);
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
struct AgxUmdKernelScope { /* one kernel call without a wait site */
  explicit AgxUmdKernelScope(unsigned site) { AdmissionUmdKernelEnter(site); }
  ~AgxUmdKernelScope() { AdmissionUmdKernelLeave(); }
  AgxUmdKernelScope(const AgxUmdKernelScope &) = delete;
  AgxUmdKernelScope &operator=(const AgxUmdKernelScope &) = delete;
};
#endif
#endif
