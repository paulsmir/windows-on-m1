# K48 gate: next registered form for w8, error bounded against operand scale (GPU line, 2026-11-27, offline)

Written BEFORE any data from the K48W2F repeat. That repeat keeps the registered PASS_FLOAT (relative 1e-4 on every float word) unchanged (architect, 2026-11-27).
This note proposes the form that would follow it. It does not change the tool for K48W2F.

## Why w8 needs it
- w8 = (|c - p| - r) * s: the eye's distance to the item's bounding sphere surface, times a per-view scale. It is a difference of two nearly equal magnitudes.
- Its rounding error is therefore absolute: about one ULP of |c - p|.
  - EXP3015: |Δw8| ~ 7e-4 at w8 = 212, where ulp(4096) = 4.9e-4.
  - The relative error grows as w8 approaches 0, and the sign can flip at 0.
- The three code-form differences are listed in BEFORE-K48W2F and in K48W-TWO-BRANCH-PLAN item 5:
  - one sqrt of the product against a product of two sqrts;
  - `fmadd rsqrt(d2) * d2 - r`;
  - accumulation order.
  Each moves w8 by ULPs of the operands, not of w8.
- Relative-to-w8 is the wrong measure near the sphere surface. An item within ~10 units of it would exceed 1e-4 from rounding alone.

## What the tool can reconstruct without new capture (checked on the EXP3015 file)
Sources (our NIR of a8260e4297efffb3; Apple's m208 listing loads the same offset 221):
- **View index v:** the upper 16 bits of record word w2 (`extract_u16(record.z, 1)`).
- **Eye position c:** the view table, our b0 (Metal buffer(0), 228 words per view), words 228 v + 60..62 (vec4 57 v + 15).
- **Scale s:** b0 word 228 v + 221 (vec4 57 v + 55, component y).
- **Item translation t:** record words w15, w19, w23 (the matrix rows stored at w12-w23; translation is each row's .w).
- **The file already holds b0:** kind-1 region, slot 0, the first 64 KiB = 71 views. EXP3015 used views 2-6.

Check on EXP3015, over the items whose id occurs once on both sides:
- w8 / s / |c - t| = p1 0.972, p50 0.997, max 0.999. So |s| * |c - t| is the eye distance, and r is small against it.
- |Δw8| / max(|w8|, |s| * |c - t|) = p99 7.6e-7, max 3.15e-6.

## Proposed form (PASS_FLOAT v2; for registration after K48W2F, not before)
- **w8:** |Δw8| ≤ 1e-4 * M, with M = max(|w8_ours|, |w8_apple|, |s| * |c - t|), computed per item from its own record and b0.
  - Sign and class rules apply only when both values exceed 1e-4 * M. A sign flip of two values inside the bound is rounding at the sphere surface.
  - If v is outside the captured 71 views, the item falls back to relative 1e-4 and is reported (EXP3015: none).
- **w9** (derived from w8: two clamped fades, range [-2, 2]): |Δw9| ≤ 1e-4 * max(|w9|, 1). Its natural scale is the clamp range. The fade-range divisor is a per-mesh load that is not captured, so no tighter operand scale is available.
- **w12-w35:** the same cancellation class applies when a matrix entry is a sum of products (b12 path) and lands near 0.
  - Proposed: |Δ| ≤ 1e-4 * the norm of the entry's row (w12-15, w16-19, w20-23 rotation part; w24-35 per vec4), from the record.
  - In EXP3015 these words were bit-equal, so this is a pre-emptive form, not a response to data.
- **Integer words and item set:** exact, unchanged.
- **Unchanged from PASS_FLOAT:** the 1e-4 constant, the distribution line, and FAIL on anything outside.

## Reading the K48W2F repeat with the registered rule (decided in advance)
If it FAILs only on w8 (and w9, derived from it) at small |w8| against M, with integer words exact, the report reads: FAIL of the w8-cancellation class.
The form above is then registered for the next run. Any other FAIL is reported as found.
