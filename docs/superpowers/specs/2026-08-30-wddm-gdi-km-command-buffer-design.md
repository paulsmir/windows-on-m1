# Truthful WDDM GDI Kernel-Mode Command Buffer Design

## Goal

Implement and prove the deterministic parts of the mandatory render-only WDDM
GDI kernel-mode command-buffer contract without changing scheduler, preemption,
TDR, packaging, hardware state, or the primary checkout.  The driver continues
to return `SupportKernelModeCommandBuffer = FALSE` unless every Microsoft
capability invariant, including actual supported operation execution and
coherent aperture behavior, is proven.

## Sources inspected

- Microsoft WDDM driver and feature capability matrix.
- Microsoft `DXGK_RENDERKM_COMMAND`, `DXGK_PRESENTATIONCAPS`, and
  `DXGKDDI_RENDERKM` documentation.
- Pinned WDK 26100 `d3dkmddi.h` definitions for `DXGK_PRESENTATIONCAPS`,
  `DXGKARG_RENDER`, `DXGKARG_PATCH`, and `DXGKARG_SUBMITCOMMAND`.
- Current shared GDI, aperture, local-segment, physical-paging, DMA-shadow,
  submission, backend-runtime, render-job, and residency implementations.
- Current Windows `adapter.c`, `gdi_windows.c`, `paging_windows.c`,
  `segment_windows.c`, and read-only `scheduler_windows.c` integration.

## WINDOWS CONTRACT

A WDDM render-only driver must truthfully support the GDI hardware-acceleration
contract before setting `SupportKernelModeCommandBuffer`.  Microsoft documents
cache-coherent GPU aperture memory with acceptable CPU access cost as the
condition under which a driver should report this support.  The WDDM 3.0
`DXGK_PRESENTATIONCAPS.NoCacheCoherentApertureMemory` bit can truthfully report
the absence of that memory, but neither the pinned header nor Microsoft's member
documentation says that this negative report waives the RenderKm coherent-
aperture condition.  Therefore the combination
`SupportKernelModeCommandBuffer = 1` and
`NoCacheCoherentApertureMemory = 1` is ABI-representable but is not accepted by
this design as a proven, truthful GDI-acceleration profile.

The contract further requires truthful presentation limits, standard GDI
allocations, translation of every `DXGK_RENDERKM_COMMAND` operation that Windows
may issue under the exact advertised caps into DMA commands and patch locations,
relocation through `DxgkDdiPatch`, submission ownership through
`DxgkDdiSubmitCommand`, and fence completion only after GPU completion.

For the minimum truthful profile, `SupportAllBltRops`,
`SupportMirrorStretchBlt`, `SupportMonoStretchBltModes`, and
`NoTempSurfaceForClearTypeBlend` remain zero, while all applicable negative
same-bitmap and overlap flags are set.  Under that profile the implementation
must still support the six Microsoft-defined RenderKm operation classes:
`BITBLT`, `COLORFILL`, `ALPHABLEND`, `STRETCHBLT`, `TRANSPARENTBLT`, and
`CLEARTYPEBLEND`.  The minimum non-ROP3 raster set is all named non-invalid
`DXGK_GDIROP_BITBLT` values (`SRCCOPY`, `SRCINVERT`, `SRCAND`, `SRCOR`) and all
named non-invalid/non-ROP3 `DXGK_GDIROP_COLORFILL` values (`PATCOPY`,
`PATINVERT`, `PDXN`, `DSTINVERT`, `PATAND`, `PATOR`).  Arbitrary ROP3 is not
required while `SupportAllBltRops` is zero.  Mirror/monochrome stretch and the
same-allocation/overlap variants explicitly excluded by negative caps are also
not required.  `DXGK_GDIOP_ESCAPE` is not one of the six operations listed by
Microsoft's RenderKm command contract and is not part of this minimum profile.

An unsupported command or malformed allocation/patch must be rejected before it
can enter submission ownership.  Once `DxgkDdiSubmitCommand` accepts a command,
the driver must own all immutable data needed to finish or terminally retire that
exact fence; transient queue/runtime availability cannot invalidate the accepted
WDDM transaction.

## AGX CONTRACT

The existing AGX path consumes validated, pointer-free GDI DMA records whose GPU
addresses are patched to exact allocations.  Render templates and backend jobs
have explicit memory and fence identities.  The current DMA private-data shadow
persists a checked copy of each generated DMA interval, but it remains mutable
during relocation and has no explicit sealed/owned phase at the WDDM boundary.

The current physical topology exposes aperture and local segments, but the
Windows segment description does not yet prove cache coherency.  Existing
qualification admission narrows ordinary GDI to one controlled
`COLORFILL/PATCOPY` and therefore is not evidence that the six minimum operation
classes and their non-optional ROP/flag variants execute with Microsoft-defined
semantics.

## TRANSLATION

The implementation is divided into deterministic primitives that can be proven
offline:

1. A coherent-aperture contract object validates aperture, CPU visibility,
   cache coherency, page size, address range, and allocation eligibility as one
   invariant.  Merely setting a WDDM descriptor bit is insufficient.
2. GDI operation admission validates each supported operation's complete
   allocation access, rectangle, pitch, ROP/flags, subrectangle, and overflow
   semantics before encoding.  Unsupported semantic variants fail before
   submission.
3. The DMA shadow gains an explicit lifecycle: writable during RenderKm/Patch,
   sealed exactly once before accepted submission, immutable afterward, and
   readable by the owner until exact terminal retirement.
4. A GDI submission ownership object binds the sealed shadow, allocation
   identities, DMA interval, node/engine, and exact fence.  Reservation happens
   before acceptance; later worker/backend dispatch consumes the reservation and
   cannot reject it because of transient capacity or runtime phase.
5. Windows callbacks consume these primitives.  No scheduler/preemption/TDR
   behavior is changed.  If existing `scheduler_windows.c` cannot consume the
   ownership object without modification, that is an explicit integration
   blocker and capability remains false.
6. DMA completion remains owned by the existing completion transaction and is
   emitted only after the backend reports actual GPU completion.  No software
   success path may advance the submitted GDI fence.

### Canonical six-operation lowering receipt

The pointer-free GDI DMA stream is necessary but not sufficient evidence that
the backend can execute it.  Before any EXP208 arena or queue mutation, shared
code parses the complete stream and produces a canonical lowering receipt.  The
receipt binds the exact stream hash and byte count, command count, operation
mask, and required semantic primitive mask.  It is produced only when every
command satisfies the minimum advertised profile: one of the six Microsoft
operations, exact baseline ROP/flag restrictions, valid required GPU addresses,
well-ordered nonempty source/destination rectangles, and destination
subrectangles contained in the declared destination rectangle.

The semantic primitive mask distinguishes destination read/write, source read,
nearest-neighbor stretch sampling, Boolean BitBlt/ColorFill ROPs, source-alpha
blend, transparent color-key comparison, and ClearType gamma/alpha/temporary
surface processing.  This is a proof of what execution would require, not a
claim that EXP208 provides it.

EXP208 publishes an explicit supported semantic primitive mask.  The current
template has documented patch points only for sequence, event IDs, stamps,
queue pointers, and relocation addresses; it has no documented operation-
specific surface, rectangle, ROP, shader, blend, color-key, or gamma patch
primitive.  Its supported GDI semantic mask is therefore exactly zero.

The render provider must build the canonical receipt and require its complete
primitive mask to be covered by the EXP208 supported mask before materializing,
patching, hashing, staging, or queueing a job.  With the current zero mask all
six operations fail closed and leave provider state, EXP208 arena bytes,
coordinator sequence, queue state, and fence lifecycle unchanged.  No CPU
renderer or guessed template offset is permitted.

## Error and lifecycle rules

- Validation failure has no ownership side effect.
- Patch failure leaves the same unsealed transaction retryable only for the same
  identities and fence.
- Seal is irreversible; patching or appending afterward fails without mutation.
- Reservation is exact and bounded.  Capacity must be secured before the Windows
  callback returns success.
- Stop/reset cancellation is not reclassified as ordinary completion.
- Unsupported operations never reach the backend.
- Capability remains false if cache coherency, every operation/variant reachable
  under the exact advertised caps, scheduler integration, or real GPU completion
  cannot be proven offline.

## Deterministic tests

Each invariant uses strict RED then GREEN portable C tests under ASan/UBSan:

- coherent aperture rejects a non-aperture, non-CPU-visible, non-coherent,
  misaligned, or out-of-range mapping;
- operation admission rejects unsupported ROP/flag/geometry combinations before
  producing DMA bytes;
- canonical lowering derives the exact semantic primitive requirements for all
  six operations, binds them to the full stream, and rejects Escape/ROP3;
- EXP208 advertises a zero GDI semantic mask and provider rejection is atomic:
  arena bytes, staged-job state, coordinator sequence, and queues are unchanged;
- sealed DMA shadow rejects append and patch without changing persisted bytes;
- ownership reservation binds exact allocation/DMA/fence identity and survives
  transient dispatch failure without losing or changing the transaction;
- only a matching terminal GPU-completion receipt releases the exact owner;
- cancellation/teardown never produces an ordinary completion receipt.

Static source-string tests are not acceptance evidence.  Windows ABI compilation
remains a separate build gate when the pinned WDK environment is available.

## WHAT IS STILL UNKNOWN

- Whether the Apple AGX hardware/platform mapping used for a Windows aperture is
  truly CPU/GPU cache coherent with acceptable CPU access cost.  Setting
  `NoCacheCoherentApertureMemory` would truthfully disclose absence but does not
  prove that advertising GDI hardware acceleration is contract-valid.
- Whether the six Microsoft RenderKm operations and every variant not excluded
  by the exact minimum caps profile can be represented by the current AGX
  templates/runtime; current production evidence covers only controlled
  `COLORFILL/PATCOPY`.
- Whether accepted-submit reservation can be integrated without editing the
  explicitly out-of-scope scheduler submission callback.

Any one unresolved item prevents setting the capability to true.

## Isolated snapshot inputs

The worktree starts at root commit
`0b13bcc465bce12705c37b12580ce275f899c1ff`.  The following current primary-tree
files were copied verbatim before implementation; no primary file or index entry
was changed:

- `drivers/apple-agx/shared/include/`: `apple_agx_aperture.h`,
  `apple_agx_backend_memory_bridge.h`, `apple_agx_backend_runtime.h`,
  `apple_agx_dma_shadow.h`, `apple_agx_gdi.h`, `apple_agx_local_segment.h`,
  `apple_agx_memory.h`, `apple_agx_physical_paging.h`,
  `apple_agx_physical_topology.h`, `apple_agx_relocation.h`,
  `apple_agx_render_job.h`, `apple_agx_render_provider.h`,
  `apple_agx_render_shared_memory.h`, `apple_agx_render_template.h`,
  `apple_agx_residency.h`, `apple_agx_software_aperture.h`,
  `apple_agx_submission.h`, `apple_agx_submission_coordinator.h`, and
  `apple_agx_work_queue.h`.
- Matching implementations under `drivers/apple-agx/shared/src/`, including
  `apple_agx_render_template.generated.c`.
- Direct render-runtime dependencies copied after the baseline dependency check:
  `apple_agx_exp208_{adapter,dynamic}`, `apple_agx_exp208_relocation.h`,
  `apple_agx_g13_{codec,queue_provider,queue_runtime}`,
  `apple_agx_gfx_handoff`, `apple_agx_uat`, `apple_agx_uat_memory`,
  `apple_agx_uat_publication`, `apple_agx_uat_table`, `apple_agx_firmware`, and
  `apple_agx_rtkit` headers/implementations where present, plus the directly
  included `apple_agx_event_allocator.h` coordinator type contract.
- `apple_agx_initdata_memory.h`, whose current graph embeds the render shared
  memory owner consumed by the coordinator.
- Matching portable tests under `drivers/apple-agx/shared/tests/`.
- Windows files `include/apple_agx_driver.h`,
  `include/apple_agx_one_shot_abi.h`, and `src/{adapter,backend_windows,
  device_context_windows,gdi_windows,memory_windows,paging_windows,
  scheduler_windows,segment_windows}.c`.
- The current `drivers/apple-agx/windows/AppleAgx.vcxproj`, needed to reproduce
  source registration but not package/INF state.
- Matching Python portable-test launchers under `tests/`.
