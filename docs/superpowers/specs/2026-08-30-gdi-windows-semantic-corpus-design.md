# Portable RenderKm GDI Semantic Corpus Design

## Goal and boundary

Build a deterministic, freestanding C corpus for the six Microsoft RenderKm
GDI operations already parsed by the Apple AGX Windows path: BitBlt, ColorFill,
AlphaBlend, StretchBlt, TransparentBlt, and ClearTypeBlend.  The corpus starts
after WDK structure parsing and ends at a canonical, pointer-free semantic IR.
It does not lower that IR to AGX commands, wire a Windows callback, advertise a
capability, touch scheduler state, or perform hardware work.

This review-only branch remains based on `feature/j313-gpu-acceleration` commit
`0b13bcc465bce12705c37b12580ce275f899c1ff`.  It does not import the unrelated
dirty primary checkout and does not update `investigation/CHANGES.csv`.

## Sources and evidence boundary

The Windows-facing source of truth is the 10.0.26100.0 WDK `d3dkmddi.h`
contract and the official Microsoft documentation for:

- `DXGK_RENDERKM_COMMAND` and `DXGKDDI_RENDERKM`;
- `DXGK_GDIARG_BITBLT`, `DXGK_GDIARG_COLORFILL`,
  `DXGK_GDIARG_ALPHABLEND`, `DXGK_GDIARG_STRETCHBLT`,
  `DXGK_GDIARG_TRANSPARENTBLT`, and `DXGK_GDIARG_CLEARTYPEBLEND`;
- `DXGK_GDIROP_BITBLT`, `DXGK_GDIROP_COLORFILL`, and
  `DXGK_PRESENTATIONCAPS`.

The pinned ARM64 ABI facts already bound by compile-time assertions in the
existing parsed Windows path are: opcodes 1, 2, 3, 4, 6, and 7; fixed command
sizes 80, 48, 72, 72, 72, and 80 bytes; and `NumSubRects` offsets 48, 28, 48,
48, 52, and 56 bytes respectively.  These ABI facts are documented here but
are not reimplemented by the semantic layer.  The portable input is a
normalized command assembled only after the Windows parser has checked those
layouts, command bounds, pointer placement, and allocation-list indexing.

Microsoft defines the operation fields and capability exclusions, but does not
prove AGX execution.  Therefore the corpus may classify a variant as
well-formed yet unsupported, and a valid IR is still not an AGX support claim.

## Public contract

The public header defines:

1. Fixed-width normalized inputs containing only scalar values, rectangles,
   allocation identities, and a bounded caller-owned subrectangle array.
2. A fixed-size canonical IR with a tagged operation payload, copied inline
   subrectangles, exact read/write allocation-role masks, and exact required
   semantic primitive mask.
3. A stable result enum that distinguishes malformed input from truthful
   unsupported variants.
4. One validation/canonicalization function.  It constructs a local candidate,
   zeroes every unused field, validates the complete command, and copies the
   candidate to the caller only on success.
5. A byte serializer with explicit little-endian field order and a deterministic
   FNV-1a-64 digest over those bytes.  Neither raw C structure bytes nor padding
   participate in identity.

The result is immutable by contract: after successful construction consumers
receive the IR as a `const` input, and the library offers no mutator.  A caller
that changes storage has created a different object and therefore a different
serialization/digest.

## Exact validation rules

All six operations require a nonempty destination rectangle, at least one and
at most 64 nonempty destination subrectangles, and containment of every
subrectangle in the destination.  Rectangle coordinates are signed 32-bit
values and comparisons do not subtract, so width/height overflow is impossible.
Allocation identity zero is invalid.  Required source or auxiliary allocations
must be nonzero and distinct from the destination and from one another where
their roles differ.  Same-allocation and overlap variants are rejected as
unsupported because the minimum truthful capability profile excludes them.

- BitBlt accepts only SRCCOPY, SRCINVERT, SRCAND, and SRCOR.  ROP3 and invalid
  enum values are unsupported.  Source and destination extents must match;
  otherwise the already-parsed operation is malformed for BitBlt semantics.
- ColorFill accepts PATCOPY, PATINVERT, PDXN, DSTINVERT, PATAND, and PATOR.
  ROP3 and invalid enum values are unsupported.  Fields belonging to a source
  operation must be absent.
- AlphaBlend accepts `SourceConstantAlpha` in 0..255 and `SourceHasAlpha` as
  exactly 0 or 1.  Source and destination extents must match.  Same-allocation
  is unsupported.
- StretchBlt accepts only the baseline, non-mirrored, color-source variant.
  Mirror flags, monochrome modes, reserved bits, empty source/destination, and
  same-allocation are unsupported or malformed as classified by the result.
- TransparentBlt accepts only the documented baseline color-key operation.
  Unsupported alpha/reserved flag variants and same-allocation fail closed.
- ClearTypeBlend requires distinct temporary, gamma, alpha, and destination
  allocations and a nonzero alpha pitch.  The minimum profile requires the
  temporary surface; the `NoTempSurfaceForClearTypeBlend` variant is not
  represented as supported.

Fields irrelevant to an opcode must be zero.  This rejects ambiguous normalized
inputs instead of silently discarding data and guarantees one canonical IR for
one semantic command.

## Unsupported truth table

The corpus reports `UnsupportedOperation` for Escape or unknown opcodes,
`UnsupportedRop` for ROP3/unknown ROPs, `UnsupportedFlags` for mirror,
monochrome, alpha, or reserved variants outside the minimum profile, and
`UnsupportedAliasing` for same-allocation/overlap forms excluded by the profile.
Malformed sizes, rectangles, counts, missing roles, illegal scalar ranges,
irrelevant nonzero fields, and buffer-capacity errors receive distinct malformed
or capacity results.

No unsupported result is converted into a partial IR, zeroed success, or an AGX
work item.  Every failure leaves the caller's IR, serialized output, byte count,
and digest unchanged.

## Deterministic tests

Portable C tests compiled with C11, warnings-as-errors, ASan, and UBSan prove:

- one exact accepted fixture and canonical serialization for each operation;
- the accepted BitBlt and ColorFill enum sets and explicit ROP3 rejection;
- signed rectangle validity, subrectangle containment, count bounds, and
  non-overflowing comparisons;
- exact allocation access masks and alias rejection;
- per-operation flag/scalar/irrelevant-field validation;
- unused IR bytes are canonical zeros and equivalent inputs serialize equally;
- any semantic change changes serialization/digest;
- validation and serialization failures are output-atomic.

Tests do not claim AGX support, exercise hardware, or assert undocumented
backend behavior.

## Blockers and non-goals

The corpus intentionally leaves all six variants unsupported by the actual AGX
backend until a separately reviewed lowering proves the required shader/ROP,
sampling, blending, color-key, gamma, auxiliary-surface, coherency, submission,
and GPU-completion contracts.  `SupportKernelModeCommandBuffer` therefore
remains disabled.  Windows/WDK compilation is a separate gate; the portable
tests do not replace it.
