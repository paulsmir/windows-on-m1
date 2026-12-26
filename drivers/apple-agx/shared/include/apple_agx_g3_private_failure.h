#ifndef APPLE_AGX_G3_PRIVATE_FAILURE_H
#define APPLE_AGX_G3_PRIVATE_FAILURE_H

/* Versioned, immutable diagnostic only. No handles are dereferenced by readers.
 * Version 2 keeps the 232-byte layout; Reserved now carries the first PoisonSite
 * ((file << 16) | line). Version 1 left it zero and provides no poison location.
 * Version 3 (P2a, 248 bytes): OwnerLimitUnits is the process's limit L (246 or
 * raised); SceneUnits S of this request, ReserveUnits R, and the pool's
 * decision for the refused allocation (APPLE_AGX_G3_POOL_DECISION_*).
 * Version 4 (256 bytes): AskedUnits, the length of the refused allocation, 0
 * when no allocation was refused; FreeRuns, the free runs of the pool at the capture. */
typedef struct {
  unsigned Version, Bytes, Branch, Status;
  unsigned Pid, Operation, TablePredicate, MapPredicate;
  unsigned PreparePredicate, FailedRange, MapLeafOffset, Reserved;
  unsigned Width, Height, UtileWidth, UtileHeight, Layers, Samples;
  unsigned GlobalUnits, OwnerUnits, LargestFreeUnits, PoolUnits, OwnerLimitUnits;
  unsigned SceneCount, ContextSceneCount, QueuedScenes, ReleaseRequestedScenes,
      QuarantinedScenes;
  unsigned ManagerPresent, FreshManager, Poisoned, GraphUncertain, JobInFlight;
  unsigned RequiredBytes[9];
  unsigned long long ProcessId, ProcessHandle, ContextHandle, DeviceHandle,
      ManagerGeneration, PrivateVa, RootIpa, LeaseToken;
  unsigned SceneUnits, ReserveUnits, ReserveDecision, WantedLimitUnits;
  unsigned AskedUnits, FreeRuns;
} APPLE_AGX_G3_PRIVATE_FAILURE;

#endif
