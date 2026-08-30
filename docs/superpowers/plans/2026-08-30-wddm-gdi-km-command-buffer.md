# WDDM GDI Kernel-Mode Command Buffer Implementation Plan

> **For Codex:** Execute this plan task-by-task with strict RED/GREEN evidence. Do not edit `scheduler_windows.c`, packaging, preemption/TDR, hardware, or the primary checkout.

**Goal:** Implement the deterministic, offline-provable portion of a truthful WDDM GDI RenderKm ownership contract while leaving `SupportKernelModeCommandBuffer` false until coherent aperture, complete operation semantics, accepted-submit dispatch, and real GPU completion are proven.

**Architecture:** Add explicit portable contracts at the existing shared boundaries: a coherent aperture eligibility receipt, a minimum advertised GDI operation/ROP profile, and an irreversible sealed state for the DMA private-data shadow. Wire only the safe RenderKm/Patch sealing boundary in `gdi_windows.c`; do not alter scheduler behavior. Treat any remaining need to change scheduler dispatch or implement AGX semantics for all six operation classes as a capability blocker, not as permission to expand scope.

**Tech Stack:** C11 portable shared code, Python `unittest` launchers, Clang ASan/UBSan, pinned WDK 26100 ABI, Windows C KMD source.

---

### Task 1: Prove the minimum caps/operation profile

**Files:**
- Modify: `drivers/apple-agx/shared/include/apple_agx_gdi.h`
- Modify: `drivers/apple-agx/shared/src/apple_agx_gdi.c`
- Modify: `drivers/apple-agx/shared/tests/apple_agx_gdi_test.c`

1. Add failing tests for the six mandatory operation classes, baseline BitBlt/ColorFill ROP sets, explicit exclusion of Escape/ROP3, and rejection when coherent aperture is absent.
2. Run `python3 -m unittest tests.test_apple_agx_gdi -v` and record RED.
3. Implement a pointer-free minimum-profile validator without changing encoding semantics.
4. Run the same test and record GREEN.

### Task 2: Prove coherent aperture eligibility

**Files:**
- Modify: `drivers/apple-agx/shared/include/apple_agx_aperture.h`
- Modify: `drivers/apple-agx/shared/src/apple_agx_aperture.c`
- Modify: `drivers/apple-agx/shared/tests/apple_agx_aperture_test.c`

1. Add failing atomic tests that require aperture, CPU-visible, cache-coherent, 64-KiB aligned, in-range mapping and reject each missing property.
2. Run `python3 -m unittest tests.test_apple_agx_aperture -v` and record RED.
3. Implement the eligibility receipt validator with overflow-safe range checks.
4. Run the same test and record GREEN.

### Task 3: Seal the private DMA shadow irreversibly

**Files:**
- Modify: `drivers/apple-agx/shared/include/apple_agx_dma_shadow.h`
- Modify: `drivers/apple-agx/shared/src/apple_agx_dma_shadow.c`
- Modify: `drivers/apple-agx/shared/tests/apple_agx_dma_shadow_test.c`
- Modify: `drivers/apple-agx/windows/src/gdi_windows.c`

1. Add failing tests proving seal is one-way, bytes remain unchanged, append/patch fail after seal, reopen preserves sealed state, and copied submission bytes remain readable.
2. Run `python3 -m unittest tests.test_apple_agx_dma_shadow -v` and record RED.
3. Implement a persisted writable/sealed state and seal at the successful end of the exact Patch transaction. Keep multipass RenderKm writable; reject attempts to patch a sealed transaction.
4. Run the portable test and static Windows source discriminator; record GREEN.

### Task 4: Verify scope and capability verdict

**Files:**
- Verify only: `drivers/apple-agx/windows/src/adapter.c`
- Verify only: `drivers/apple-agx/windows/src/scheduler_windows.c`
- Modify: design/plan docs only if evidence changes the verdict.

1. Run the selected 22-suite portable baseline plus the new focused tests under ASan/UBSan.
2. Verify `SupportKernelModeCommandBuffer` remains zero.
3. Verify no diff in `scheduler_windows.c`, package files, preemption/TDR, or the primary checkout/index.
4. Record exact blockers: hardware cache coherency, six-operation AGX semantics, and retryable accepted-submit backend dispatch if still unresolved.
5. Commit only the isolated worktree changes and report worktree, snapshot commit, implementation commit, changed files, RED/GREEN evidence, and FALSE capability verdict.
