# CACHE-1a (EXP2806) read offline: which memory-path candidate owns the gather excess (2026-11-20)

Bench verdict: SWEEP INCONCLUSIVE, no promotion - the kit's per-row GPU-state gate (p6_pct, kmd_state6) read -1/na in
every row. Cause (kit defect, mine): on the accepted package 30.0.2481.0 the Wom1GpuPerf receipt is exported only with
Wom1JobDiagnostics (backend_platform_windows.c ~1768-1828 at 04fe217c2), which the accepted configuration keeps absent;
the probe's p6_pct reads the same receipt. The reading below therefore rests on an INFERRED GPU state.

## GPU state inferred by reproduction

At the four reference sizes the full-width G1u rows reproduce EXP2393's P6-verified OPTWING1 values within the
prereg's 3 %: 1 MB 5.318 vs 5.32 ms, 4 MB 17.388 vs 17.40, 16 MB 28.842 vs 29.41 (-1.9 %), 64 MB 82.898 vs 82.92;
ascending and descending passes agree to 0.1 % (8 MB 19.5363 / 19.5375). A lower GPU clock would move every row. This
is an inference, not the prereg's state-6 >= 90 % rule.

## Curve (median ms per dispatch; GM = full width, N32 = one group)

| size | G1u GM | G1du GM | G1u N32 | G1du N32 | 0xd usage GM | 0xd usage N32 | group 8 usage |
|---|---|---|---|---|---|---|---|
| 256K | 4.39 | 4.33 | 0.0465 | 0.1008 | 669..795 | 678 | ~300 |
| 512K | 4.45 | 4.40 | 0.0481 | 0.1078 | ~1310 | 1066 | ~300 |
| 1M | 5.32 | 5.38 | 0.0491 | 0.1100 | ~2200 | 1869 | ~300 |
| 2M | 13.33 | 13.32 | 0.0499 | 0.1112 | ~4140 | 2632 | ~300 |
| 4M | 17.39 | 17.28 | 0.0511 | 0.1111 | 6766..8162 | 3232 | ~300 |
| 8M | 19.54 | 19.34 | 0.0523 | 0.1126 | 11072..11952 | 3774 | ~305 |
| 16M | 28.84 | 28.50 | 0.0539 | 0.1162 | ~11100..11700 | 3848 | ~320..340 |
| 64M | 82.90 | 80.66 | 0.0854 | 0.1702 | ~11230..12046 | 4180 | ~360..379 |

G1cu_64M (coalesced, a new 16 KiB page per load, same loop count): GM 5.55 ms, N32 0.0531 ms, group 8 ~362.
S1_256 (arithmetic control): GM 29.53 ms, N32 0.2169 ms. Usage = low 20 bits of the mccgroups usage field, mean of
the four planes (unit unknown; ratios only); group 0xd quota field 0x10040 on every row.

## Reading against the preregistered tables (GPU-PARITY-OWNER-PREDICTIONS.md)

- C1, cache service of GPU reads: REJECTED for throughput. Group 0xd usage grows with the working set and saturates
  from 8 MB (the quota region); the full-width curve has its SLC knee at 8 -> 16 MB (1.48x >= 1.3x). For single-group
  latency the curve is nearly flat to 16 MB (0.86..1.03 of the 16 MB value): hits barely shorten a dependent load.
  A second, earlier knee at 1 -> 2 MB (2.5x, full width) is the GPU's own cache, not the system cache.
- C2, page-walk cost: REJECTED by its rule. The new-page row (0.0531 ms N32) is within 1.2x of the 16 MB random
  gather (0.0539); group 8 (walks) rises only ~20 % at 64 MB.
- So neither candidate owns the excess over macOS (1.19 at 1 MB, 1.43 at 4 MB, ~1.0 at 16 MB, 1.32 at 64 MB). Open:
  (a) the 64 MB excess sits where reads go to DRAM - DRAM configuration is untested on gather rows (DRAMGATHER);
  (b) the 1..4 MB excess sits in the GPU-cache / early-SLC region - only a macOS curve of the same rows can say
  whether macOS's knees sit elsewhere (macOS sweep card, kit MACOS-next-sweep, hashes OK).

## Next two performance experiments

1. macOS reference sweep: the Metal twin of the same 42 rows on macOS (kit .local/experiments/MACOS-next-sweep,
   one macOS boot by the operator; powermetrics optional with the operator's password). Decides where the 1..4 MB
   and 64 MB excess lives by row-for-row comparison of knees and levels.
2. DRAMGATHER: the 64 MB gather rows with DRAM held fast / slow / follow through m1n1 DRAM_POLICY_OP on the GPU pair
   (image 11c819d6, flag-off = 6a9c2435 bit for bit), sheet .local/next-gpu-queue-20261121/DRAMGATHER. Expected
   >= 10 % at 64 MB if DRAM configuration owns part of the 1.32x; controls 16 MB and S1 within 2 %.
Prerequisite for every future perf kit: a GPU-state reading on the accepted package (a receipt-only KMD change that
exports Wom1GpuPerf without job diagnostics, or a host-side reading) - otherwise state is only inferred.
