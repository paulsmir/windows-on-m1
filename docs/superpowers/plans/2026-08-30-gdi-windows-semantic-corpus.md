# Portable RenderKm GDI Semantic Corpus Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Build a portable, deterministic validator and canonical byte IR for the six already-parsed Microsoft RenderKm GDI operations.

**Architecture:** A WDK-independent normalized command enters one shared C function. The function validates all fields and variants before writing, then emits an explicit little-endian, pointer-free byte IR and receipt atomically; it never lowers to AGX or changes driver capability state.

**Tech Stack:** Freestanding C11, repository `APPLE_AGX_*` fixed-width types, Python `unittest` build launcher, Clang ASan/UBSan.

**Spec:** `docs/superpowers/specs/2026-08-30-gdi-windows-semantic-corpus-design.md`

## Global Constraints

- Work only in `/Users/pavel/public_windows/.worktrees/gdi-windows-semantic-corpus` on `feature/gdi-windows-semantic-corpus`.
- Remain offline; do not modify the primary checkout, hardware, packages, Air, GPU state, Mu, or m1n1.
- Do not wire Windows callbacks, advertise `SupportKernelModeCommandBuffer`, or implement AGX lowering.
- Treat all output arguments as transactional: every failure preserves bytes, receipt, and written count.
- Do not update `investigation/CHANGES.csv` for this review-only unmerged branch.

---

### Task 1: Six-operation normalized contract and canonical IR

**Files:**
- Create: `drivers/apple-agx/shared/include/apple_agx_gdi_semantics.h`
- Create: `drivers/apple-agx/shared/src/apple_agx_gdi_semantics.c`
- Create: `drivers/apple-agx/shared/tests/apple_agx_gdi_semantics_test.c`
- Create: `tests/test_apple_agx_gdi_semantics.py`

**Interfaces:**
- Consumes: `APPLE_AGX_GDI_NORMALIZED_COMMAND`, whose opcode values match WDK 26100 RenderKm values 1, 2, 3, 4, 6, and 7 and whose subrectangles remain caller-owned during the call.
- Produces: `AppleAgxGdiCanonicalize(const APPLE_AGX_GDI_NORMALIZED_COMMAND *, unsigned char *, APPLE_AGX_U32, APPLE_AGX_U32 *, APPLE_AGX_GDI_CANONICAL_RECEIPT *)` and stable `APPLE_AGX_GDI_RESULT` classifications.

- [ ] **Step 1: Write the failing public-behavior tests**

  Add literal fixtures for all six operations. Assert exact result, byte count,
  access mask, semantic primitive mask, and hand-derived leading serialized
  fields. Add tables for all named baseline BitBlt/ColorFill ROPs and explicit
  ROP3 rejection. Add output sentinels around every rejected call.

- [ ] **Step 2: Run the focused suite and verify RED**

  Run `python3 -m unittest tests.test_apple_agx_gdi_semantics -v`.
  Expected: compilation failure because the header/source/API do not exist.

- [ ] **Step 3: Implement the minimum public types and validator**

  Define signed rectangles, allocation identities, exact opcode/ROP/stretch
  constants, result enum, access/primitive masks, normalized input, and receipt.
  Validate common rectangles/subrectangles and each operation's exact roles,
  scalar ranges, baseline variants, irrelevant-zero fields, and alias exclusions.
  Return before touching outputs on any failure.

- [ ] **Step 4: Implement explicit canonical serialization**

  Emit a versioned little-endian header in a documented field order followed by
  inline subrectangles. Derive size with checked arithmetic. Compute FNV-1a-64
  from emitted bytes only. Commit byte count and receipt only after serialization
  cannot fail.

- [ ] **Step 5: Run the focused suite and verify GREEN**

  Run `python3 -m unittest tests.test_apple_agx_gdi_semantics -v`.
  Expected: one portable compile/run test passes with ASan/UBSan and no warnings.

- [ ] **Step 6: Add boundary tests one invariant at a time**

  Add cases for signed empty/inverted rectangles, subrectangle containment,
  arithmetic capacity, missing allocations, per-role aliasing, invalid alpha
  scalars, unsupported stretch/transparent variants, nonzero irrelevant fields,
  deterministic equality, semantic-change digest inequality, and serialization
  failure atomicity. For each new branch, first run the selected test against the
  preceding implementation and observe the intended assertion failure, then add
  only the validation needed to pass it.

- [ ] **Step 7: Refactor with the focused suite green**

  Keep validation tables and serializers small, preserve the public result values
  and byte order, and rerun the focused test after cleanup.

- [ ] **Step 8: Commit the implementation**

  Commit the four source/test files with message
  `feat: add portable GDI semantic corpus`.

### Task 2: Verification and review handoff

**Files:**
- Modify only if verification exposes a real defect: the four Task 1 files.
- Do not modify: Windows callback sources, capability declarations, project/package files, or `investigation/CHANGES.csv`.

**Interfaces:**
- Consumes: Task 1 portable API and tests.
- Produces: fresh focused/full test evidence, clean diff evidence, and the final review commit hash.

- [ ] **Step 1: Run focused sanitizer verification**

  Run `python3 -m unittest tests.test_apple_agx_gdi_semantics -v` and require
  exit 0.

- [ ] **Step 2: Run the complete deterministic Python suite**

  Run `python3 -m unittest discover -s tests -p 'test_*.py'` and report exact
  counts. Existing unrelated baseline failures, if any, remain blockers rather
  than being hidden.

- [ ] **Step 3: Verify scope and capability state**

  Run `git diff --check`, inspect `git status --short`, and inspect the complete
  branch diff from `0b13bcc465bce12705c37b12580ce275f899c1ff`. Confirm no
  Windows callback/capability, package, hardware, Mu/m1n1, Air, GPU state, or
  change-ledger path changed.

- [ ] **Step 4: Commit any verification fix and report**

  If a real defect required correction, repeat RED/GREEN and commit it separately.
  Return `WINDOWS_GDI_RESULT`, files, exact contracts, tests, blockers, and final
  commit hash without merging.
