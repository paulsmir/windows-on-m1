# Compute gap: what each open candidate predicts for CACHE-1a (offline, 2026-11-19)

Purpose: when CACHE-1a (boot 1, cache on, accepted package) and the size sweep run, the readings below name an
owner on the day, without a second analysis pass. Background and earlier readings: shared notes
`gpu-compute-gap-owners.md` and `gpu-cache1-persistent-risk.md`; sheets GPU-PARITY-CACHE1-PREREG.md and
GPU-PARITY-SWEEP1-PREREG.md.

## The two open candidates and the regime each can own

Recorded shape (identical code, GPU at 1278 MHz on both systems, EXP2388..2393 against MACOS-20261113):
random-gather ratio ours / macOS 1.19 (1 MB), 1.43 (4 MB), 0.99..1.03 (16 MB), 1.32 (64 MB); our single-group
round trip 386 ns at 1 MB, 299 ns at 4 MB (Apple 294 -> 326 ns); a load that touches a new 16 KiB page each time
387 against 183 ns at 64 MB.

| candidate | mechanism | regime it can own | regime it cannot own |
|---|---|---|---|
| C1 - cache service of GPU reads | GPU read traffic is not retained in the system cache, or hits are not faster than misses for it (dataset assignment / policy, hit path) | working sets that fit the 8 MiB cache: 0.25..8 MB | 64 MB (beyond the cache either way) |
| C2 - page-walk cost | a UAT page-table read on a GPU TLB miss goes to DRAM (not cached), about one memory latency per new page | sets whose 16 KiB page count exceeds the GPU TLB reach: grows with size, worst for the new-page row | small sets: 0.25 MB = 16 pages, 1 MB = 64 pages, 4 MB = 256 pages - inside any plausible TLB reach |

The two are not exclusive: C1 can own the 1 and 4 MB excess while C2 owns the 64 MB excess.

## Predictions for the size sweep (our side; ns per load from the ROW lines)

| row | if C1 holds | if C1 is rejected (cache serves GPU reads) | if C2 holds | if C2 is rejected |
|---|---|---|---|---|
| G1u/G1du 0.25..8 MB, N32 latency | flat within 15 % of the 16 MB value, or small sizes slower than larger ones (today's 386 vs 299 ns) | clearly below the 16 MB value (at least 1.3x faster), rising toward it near 8 MB | no prediction | no prediction |
| G1u GM 8 -> 16 MB step | no knee (ratio below 1.15) | a knee of at least 1.3x | no prediction | no prediction |
| G1u/G1du 16 -> 64 MB | no prediction | no prediction | ns per load rises by more than the DRAM-throughput step alone: at least +150 ns per load at N32 | latency at 64 MB within 1.15x of 16 MB |
| G1cu_64M (new page per load) | no prediction | no prediction | about one extra memory latency per load over G1cu at 1 MB: at least +150 ns | within 1.2x of the 16 MB random-gather latency |
| S1_256 (arithmetic control) | equal to OPTWINS1 in EXP2345 within 2 % in all cases; otherwise the run is invalid | | | |

## Predictions for the memory-controller group counters (mccgroups, all four planes; MCCDSID plane 0)

Group meanings from the macOS stream table (kext read 2026-11-18): 0xd = GPU reads, 8 = DART page-table walks +
compressed metadata + GPU sparse-translation reads, 7 = GPU parameter-buffer writes, 1 = render targets,
0 = default (untagged). Quotas: 0xd 8 MiB, 8 1 MiB. Units of the usage field are not known; only ratios between
rows and to the quota are used.

| reading | group 0xd usage per row | group 8 usage per row |
|---|---|---|
| C1 "not retained" | stays far below the working set at 0.25..4 MB (no growth with the set) | - |
| C1 "retained, hits not faster" | grows with the set up to the quota, while the sweep latency shows no benefit | - |
| C1 rejected | grows with the set, saturates near the quota at 8 MB and above, and the sweep shows the knee | - |
| C2 "walks not cached" | - | flat and small in every row (the idle value), even at 64 MB and in the new-page row |
| C2 "walks cached, still slow" | - | rises in the 64 MB / new-page rows (page-table bytes for 64 MB are only 32 KiB, so a cached walk set is tiny) while the new-page row is still +150 ns: then the cost is in the walker, not in the memory path |
| C2 rejected | - | rises with the 64 MB rows and the new-page row is within 1.2x |

A reading that fits no row is recorded as UNEXPLAINED with the raw counter lines.

## What the vendor and Asahi sources say about GPU memory placement and caching (behaviour only)

- macOS GPU kext: a per-client dataset table is written into a firmware-visible structure
  (`updateDSIDConfiguration`) and dataset data is attached to every GPU command (`populateCommandHWDSIDData`);
  the GPU driver registers with the cache controller through the `function-mcc_dataset` property
  (register-prep note, 2026-11-13). Neither m1n1, Asahi nor our driver does either. On our stack the hardware
  still tags GPU traffic: groups 7, 8 and 0xd become active during GravityMark (EXP2719), so a default
  assignment exists; whether it equals macOS's is unknown.
- macOS user buffers can be mapped with the CACHED leaf attribute (kext map option, bit 41); our cached-leaf
  test changed nothing (EXP2392), so the leaf attribute is not the owner.
- macOS maps 16 KiB pages at L3 only, as we do: TLB reach is equal by construction. Where the page-table pages
  live and how the walker's reads are tagged is not visible from user space on either side; on our stack the
  tables are allocated by m1n1's broker from m1n1's heap.
- Asahi: the kernel does not program the cache controller; the upstream m1n1 enables the cache only in its
  Linux boot path. No Asahi code tags GPU traffic per command.

## What a confirmed owner would lead to

- C1 "not retained" or "retained, not faster": compare the dataset assignment the hardware uses for the GPU
  streams on our stack with macOS's table (read-only counters already show which groups move); then the
  add-only programming of the per-client dataset table as macOS does it - a design item, not a switch.
- C2 "walks not cached": where the walker's table reads are tagged (group 8 or default) and whether placing the
  page tables differently (memory attribute of the pages m1n1 allocates them from, or allocation from a region
  the walker's stream caches) changes the new-page row - one m1n1 diagnostic image, one variable.
- Neither: the probe's 1.19..1.43 ratios stay unowned at the memory-path level; the remaining candidate class
  is the GPU's own configuration that macOS gives the firmware (the parked CM-2..CM-4 contract corrections),
  and a macOS-side reference curve (the sweep card, not yet run) becomes the next need.

## Still missing on the macOS side

The macOS sweep session planned for 2026-11-18 did not take place (no `.local/experiments/MACOS-20261118-sweep/`).
Without it the C1 verdict rests on the shape of our own curve; the card `gpu-macos-session-card.md` stays valid.
