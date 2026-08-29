# AGX Production Runtime Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Add a platform-neutral, test-driven AGX runtime that owns persistent firmware lifetime and one joined TA+3D hardware submission without owning Windows fence policy.

**Architecture:** A shared runtime state machine consumes an immutable submission and injected firmware, memory, EXP208 image, queue, and completion interfaces. Existing firmware lifecycle code performs ordered start/rollback; current primary-tree EXP208 materializer, relocation, work-queue, and render-job primitives plug into narrow hooks during integration without being copied into this branch.

**Tech Stack:** Freestanding C11-compatible shared code, host C tests, Python unittest compile wrapper.

**Spec:** Approved in-thread design from `/root` on 2026-08-29.

## Global Constraints

- No hardware, driver installation, Air, Mu, m1n1, or primary-worktree mutations.
- `APPLE_AGX_BACKEND_SUBMISSION` is immutable and contains context identity, DMA/private-data interval, and exact fence.
- The Windows queue alone creates and advances fences; the backend only echoes the supplied fence to `Complete`.
- Start and Stop are passive-level operations; Submit is bounded, allocation-free, and wait-free.
- Production runtime is platform-neutral and all external state changes use injected callbacks.

---

### Task 1: Public Runtime Contract and Validation

**Files:**
- Create: `drivers/apple-agx/shared/include/apple_agx_backend_runtime.h`
- Create: `drivers/apple-agx/shared/tests/apple_agx_backend_runtime_test.c`
- Create: `tests/test_apple_agx_backend_runtime.py`

**Interfaces:**
- Produces: `AppleAgxBackendRuntimeInitialize`, immutable `APPLE_AGX_BACKEND_SUBMISSION`, runtime result/phase/completion enums, and IO callback contracts.

- [ ] Write compile-time and runtime tests for header independence, invalid IO, invalid intervals, zero fence, and context mismatch.
- [ ] Run the focused suite and confirm it fails because the runtime API is absent.
- [ ] Add the minimal public types and validation declarations.
- [ ] Run the focused suite and confirm the contract tests pass.

### Task 2: Start and Reverse-Order Rollback

**Files:**
- Create: `drivers/apple-agx/shared/src/apple_agx_backend_runtime.c`
- Modify: `drivers/apple-agx/shared/tests/apple_agx_backend_runtime_test.c`

**Interfaces:**
- Consumes: `APPLE_AGX_FIRMWARE_IO`, memory `Map/Unmap/Flush`, EXP208 `Materialize`, render-context `Publish/Unpublish`, and queue `Create/Destroy` callbacks.
- Produces: `AppleAgxBackendRuntimeStart` with exact phase transitions and rollback.

- [ ] Add failing tests for successful order and failure at every stage.
- [ ] Implement map → materialize → firmware start → render-context publish → queue create.
- [ ] Implement reverse rollback without reporting completion.
- [ ] Run focused and existing firmware tests.

### Task 3: Bounded Joined Submission

**Files:**
- Modify: `drivers/apple-agx/shared/src/apple_agx_backend_runtime.c`
- Modify: `drivers/apple-agx/shared/tests/apple_agx_backend_runtime_test.c`

**Interfaces:**
- Consumes: submission `Resolve`, EXP208 `Relocate`, memory `FlushForDevice`, and queue `PublishJoined` callbacks.
- Produces: `AppleAgxBackendRuntimeSubmit`, storing only the exact supplied fence while one slot is pending.

- [ ] Add failing tests for exact interval propagation, relocation before flush, 3D-before-TA publication, busy rejection, and callback failure recovery.
- [ ] Implement allocation-free Submit using preallocated runtime storage.
- [ ] Run focused tests.

### Task 4: Completion, Fault, Stop, and Recovery

**Files:**
- Modify: `drivers/apple-agx/shared/src/apple_agx_backend_runtime.c`
- Modify: `drivers/apple-agx/shared/tests/apple_agx_backend_runtime_test.c`

**Interfaces:**
- Produces: `AppleAgxBackendRuntimeObserve`, `AppleAgxBackendRuntimeStop`, and exactly-once `Complete(fence,status)` behavior.

- [ ] Add failing tests for independent TA/3D observations, exact joined completion, duplicate suppression, fault completion, pending-stop cancellation, and teardown order.
- [ ] Implement observation join, fault transition, cancellation, queue destruction, context unpublication, firmware rollback, and memory unmap.
- [ ] Run focused and existing shared lifecycle suites.

### Task 5: Verification and Commit

**Files:**
- Modify only if required by verification: runtime files and their tests.

- [ ] Compile with warnings-as-errors and run the runtime suite.
- [ ] Run firmware, initdata-memory, and UAT-publication regression suites.
- [ ] Inspect diff and confirm no Windows RenderKm/Submit policy, Mu, m1n1, Air, or investigation files changed.
- [ ] Commit the isolated branch with the verified runtime implementation.
