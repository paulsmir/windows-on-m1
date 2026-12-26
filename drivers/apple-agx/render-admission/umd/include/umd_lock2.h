#ifndef UMD_LOCK2_H
#define UMD_LOCK2_H

/* APPLE_AGX_D3D12_LOCK2: how MapBuffer locks a canonical pool buffer.
 *   0            pfnLockCb: the kernel first waits for all GPU work of the
 *                device, also when the buffer never saw the GPU;
 *   1            pfnLock2Cb for a buffer that is proven idle. The touch and
 *                the pool proof of the map stay, and the touch waits for the
 *                work of our own context;
 *   2 (default)  as 1, and the touch and the proof are left to the first
 *                submission, which proves every buffer it holds anyway. A
 *                game's presenting thread spent 8 s of a replay in the
 *                waits of 0, and none in these (EXP3368). Once the pool was
 *                short, both are back at the map, as in 1 (PoolPressure).
 * Only a D3D12 device reads it (AgxD3d12OwnerCreate), so also D3D9On12 and
 * D3D11On12. A native D3D10 or D3D11 device, dwm's too, stays at 0; the OpenGL
 * driver has its own lock.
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
/* The mode for the one character of the switch; 0: not set, or not one character. */
static inline unsigned AdmissionUmdLock2Mode(char Switch) {
  return Switch == '0'   ? ADMISSION_UMD_LOCK2_OFF
         : Switch == '1' ? ADMISSION_UMD_LOCK2_LOCK
                         : ADMISSION_UMD_LOCK2_DEFER;
}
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

/* Which way, 2 with a wait for the fence of LastUse first.
 *
 * Ingress: a D3D12 queue of this device holds work behind a wait, and a Present
 * of the runtime stands behind a fence that only our worker signals. pfnLockCb
 * waits for that Present too, and the worker needs the owner's lock, which the
 * thread in pfnLockCb has, or is that thread itself: neither ever ends. So
 * every buffer is locked with pfnLock2Cb there. What it must wait for is its
 * own fence, on our own context, which no wait of the runtime can hold.
 * Private memory is never locked; a lost device and a lock that could not be
 * undone keep the old way. So does a buffer whose pfnLock2Cb Windows refuses:
 * another device may hold it the old way (receipt reject-lock2). */
#define ADMISSION_UMD_LOCK2_WAY_OLD 0
#define ADMISSION_UMD_LOCK2_WAY_NOW 1
#define ADMISSION_UMD_LOCK2_WAY_WAIT 2
static inline int AdmissionUmdLock2Way(const ADMISSION_UMD_LOCK2_BUFFER *b,
                                       int Enabled, int Ingress) {
  if (!Ingress)
    return Enabled && AdmissionUmdLock2Allowed(b) ? ADMISSION_UMD_LOCK2_WAY_NOW
                                                 : ADMISSION_UMD_LOCK2_WAY_OLD;
  if (b->PrivateStaging || b->NativeStaging || b->FailedCpuLock || b->Terminal)
    return ADMISSION_UMD_LOCK2_WAY_OLD;
  return !b->LastUse || (b->Completed != ~0ull && b->Completed >= b->LastUse)
             ? ADMISSION_UMD_LOCK2_WAY_NOW : ADMISSION_UMD_LOCK2_WAY_WAIT;
}

#endif
