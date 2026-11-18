# SWEEP-1: preregistration - gather size sweep, the route that removes nothing (offline, 2026-11-18)

Class D. A new probe step only (no driver, firmware, m1n1 or guest-setting change); accepted package and the
four switches as in CACHE-1a. It rides in CACHE-1a's boot if the probe exists in time, otherwise in the next
GPU boot. Id from the bench. Background: `gpu-compute-gap-owners.md`, GPU-PARITY-CACHE1-PREREG.md.

## Hypothesis

If the 8 MiB system cache serves the GPU's read traffic, the time per gather load as a function of the working
set shows a knee near the reads group's quota (8 MiB); if it does not serve it, the curve has no such knee and
small sets cost about what large ones cost in latency.

## WHY THIS HYPOTHESIS

1. Our four recorded points do not look like a served cache: single-group round trip 386 ns at 1 MB and 299 ns
   at 4 MB (lower at the larger set), against Apple's 294 -> 326 ns; full-width ratios to macOS 1.19 (1 MB),
   1.43 (4 MB), 0.99..1.03 (16 MB), 1.32 (64 MB) on identical code (EXP2388..2393, MACOS-20261113).
2. The reads group's quota is 8 MiB on both systems and GPU reads do allocate in the cache on our stack
   (EXP2258: usage about 5.7 MB during GravityMark); so the cache is populated - what is unknown is whether
   hits are fast and whether a small working set stays resident.
3. Four points cannot show a knee; seven sizes between 0.25 and 16 MB can, and the same rows under macOS give
   the reference curve whenever a session exists.

## WINDOWS CONTRACT / AGX CONTRACT

Nothing exercised beyond an ordinary D3D12 compute workload. The cache controller is only READ
(`mccplanes`, `mccgroups`, the MCCDSID receipt).

## TRANSLATION

Probe step OPTWINSWEEP (new; existing steps unchanged): G1u (random gather) and G1du (dependent gather) at
0.25, 0.5, 1, 2, 4, 8, 16 MB, the existing 64 MB row and the new-page-per-load row, S1 as the arithmetic
control; both shapes (full-width and single-group). Each row held for 25 s and bracketed by its own begin/end
stamps; rows run one at a time by the row selector. Per row: the probe's per-dispatch median / minimum / p90,
`mccgroups` once in the middle of the row (all four planes), the MCCDSID lines of the row's window, Wom1GpuPerf
before and after (state 6 for at least 90 % of the row, EXP2265). `mccplanes` before the first and after the
last row (16 ways on every plane = cache on). Order: sizes ascending, then descending once (0.25 ... 16 ... 0.25)
for the full-width G1u shape, to expose warm-up or residue effects.
The Metal twin carries the identical rows for a macOS session, if one is ever taken; none is planned.

Derived quantity per row: nanoseconds per load = dispatch time / loads per dispatch (full-width), and the
round trip per dependent load (single-group). The curve is that quantity against the working-set size.

Probe as built (2026-11-18): branch gpu/optwin-sweep 6e111bd5e = exp/optwin 520237720 (the EXP2393 probe
`eoptwin6`) + one commit. Binary `.local/experiments/OPTWIN-SWEEP/agx_d3d12_probe_eoptwinsweep1_arm64.exe`
sha256 2438a7670d87adbd0aa3be23ef92966e29baba2f8a685ad3c6d488a096a55954 (x64 a8ad659f..., x86 90d1bde5...;
SHA256SUMS and BUILD-INFO.txt beside it). Not run on hardware.
- Command: `agx_d3d12_probe_eoptwinsweep1_arm64.exe only OPTWINSWEEP hold=25 rows=<name[:SHAPE],...>`; without
  `rows` it runs every row, without `hold` it makes one OPTWING1-sized pass.
- Rows: G1u and G1du at 256K, 512K, 1M, 2M, 4M, 8M, 16M, 64M; G1cu_64M (the new-page row); S1_256 (arithmetic
  control); shapes N32 (single group, latency) and GM (full width). Kernels, binding and oracle are those of
  OPTWING1; the 1 / 4 / 16 / 64 MB regions hold exactly OPTWING1's bytes.
- Per row it prints, after the usual OPTWIN lines:
  `AGX_D3D12_OPTWINSWEEP_ROW name= shape= kernel= region_kib= begin_utc= begin_qpc= end_utc= end_qpc= qpc_hz=
  reps= got= median_ms= min_ms= p90_ms= p6_pct=` - the begin/end stamps assign the host's MCCDSID and `mccgroups`
  lines to the row, and p6_pct is the row's own GPU state-6 share.
- The Metal twin (`tools/macos/optwin_metal.m`, `optwin_metal SWEEP hold= rows=`) carries the same row names
  and line; it compiles and a short run passes its oracles on this Mac. Under Metal the "u" kernels read a
  device pointer, as they already do for OPTWING1.

## Expected shapes

| reading | curve (ns per load against size) | usage of the reads group (0xd) per row |
|---|---|---|
| (S) served: cache hits are fast for GPU reads | low and nearly flat from 0.25 MB up to about 4..8 MB, a clear rise between 8 and 16 MB (at least 1.3x), then the 64 MB level; the single-group round trip at 0.25..4 MB clearly below the 16 MB one | grows with the working set and stops near the quota at 8 MB and above |
| (N) not served: residency without benefit, or no residency | no knee: 0.25..8 MB within 15 % of the 16 MB value in latency, or small sizes slower than larger ones (as 1 MB against 4 MB today) | (N1) grows with the set but the time does not fall: hits are not faster than misses; (N2) stays far below the working set: the traffic is not retained |
| (P) partial: served only up to a size well below the quota | a knee, but at 0.5..2 MB instead of 8 MB | saturates early, at a value below the quota |
| UNEXPLAINED | anything else (several knees, non-monotonic in both passes, ascending and descending passes disagree by more than 10 %) | recorded raw |

Reference points to check the step against the old one before reading the curve: at 1, 4, 16 and 64 MB the new
rows must reproduce OPTWING1's values of EXP2393 within 3 % (5.32 / 17.40 / 29.41 / 82.92 ms per full-width
G1u dispatch); otherwise the step is not measuring the same thing and nothing is read.

What each reading means for the gap: (S) rejects candidate 1 (cache service) - the small-size excess over
macOS is then not in the cache and the macOS reference curve becomes the next need; (N1) or (N2) confirms it
and says which half (hit path, or retention/assignment); (P) points at the dataset assignment (the traffic
shares a small group).

## WHAT IS STILL UNKNOWN

- The unit of the usage counter (EXP2258 suggested 512 B; the stream table suggests quota units of 128 KiB);
  only ratios between rows and to the quota are used.
- Whether a 25-s hold changes the GPU's power state behaviour for very short rows (0.25 MB dispatches are short):
  covered by the per-row state check.
- The macOS curve. Without it (S)/(N) is judged by shape alone, which is why the expected shapes are stated as
  ratios inside our own curve.

## Verdict rules, stop, recovery

Rows valid only at state 6 >= 90 %, oracle clean, no missing records, `mccplanes` = 16 ways before and after.
Stop and recovery as an ordinary GPU experiment; nothing is installed or written beyond the probe binary
(hash-verified from `.local/experiments/OPTWIN-SWEEP/`).
