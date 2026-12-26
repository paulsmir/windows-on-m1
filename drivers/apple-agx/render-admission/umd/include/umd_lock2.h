#ifndef UMD_LOCK2_H
#define UMD_LOCK2_H

/* APPLE_AGX_D3D12_LOCK2: how MapBuffer locks a canonical pool buffer.
 *   0 (default)  pfnLockCb: the kernel first waits for all GPU work of the
 *                device, also when the buffer never saw the GPU;
 *   1            pfnLock2Cb for a buffer that is proven idle. The touch and
 *                the pool proof of the map stay, and the touch waits for the
 *                work of our own context;
 *   2            as 1, and the touch and the proof are left to the first
 *                submission, which proves every buffer it holds anyway.
 *
 * Contract (WDDM 2.0, D3DDDICB_LOCK2): no flags, no renaming, and NO wait for
 * the GPU: the driver synchronizes. So the buffer must have had no submission,
 * or the render fence of its last one must have passed; a submission in the
 * making excludes a map before this is asked. Not proven: pfnLockCb. An error:
 * pfnLockCb. The allocation need not be resident, and neither call pins its
 * place: VidMm keeps the address and the contents when it evicts. A buffer
 * locked one way is unlocked the same way (Lock2Held), and never locked both
 * ways at once.
 *
 * Plain C, no CRT, C and /TP C++. */

#define ADMISSION_UMD_LOCK2_OFF 0u
#define ADMISSION_UMD_LOCK2_LOCK 1u
#define ADMISSION_UMD_LOCK2_DEFER 2u
/* After so many refusals in a row the device keeps to pfnLockCb. */
#define ADMISSION_UMD_LOCK2_REFUSALS 4

typedef struct _ADMISSION_UMD_LOCK2_BUFFER {
  int SystemDirect; /* the only kind whose locked allocation is the canonical one */
  int Borrowed, Shareable, Direct, PrivateStaging, NativeStaging, FailedCpuLock;
  int Terminal;
  unsigned long long LastUse;   /* render fence of the last submission, 0: none */
  unsigned long long Completed; /* render fence the GPU has reached */
} ADMISSION_UMD_LOCK2_BUFFER;

/* Shared memory has users whose fences are not ours. All ones is what a
 * monitored fence reads after the device was removed: it proves nothing. */
static inline int AdmissionUmdLock2Allowed(const ADMISSION_UMD_LOCK2_BUFFER *b) {
  if (!b->SystemDirect || b->Borrowed || b->Shareable || b->Direct ||
      b->PrivateStaging || b->NativeStaging || b->FailedCpuLock || b->Terminal)
    return 0;
  return !b->LastUse || (b->Completed != ~0ull && b->Completed >= b->LastUse);
}

#endif
