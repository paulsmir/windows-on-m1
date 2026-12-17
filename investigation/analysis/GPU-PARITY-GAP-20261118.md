# GPU parity: the gap to macOS as recorded (2026-11-18, offline)

Scope: GravityMark 1.89 D3D12 and the Counter-Strike 1.6 timedemo on the J313, Windows under m1n1 against
macOS 15.7.8 on the same machine. Recorded experiments only; no hardware run was made for this note.
Two tables below (sections 2 and 3) are new arithmetic on recorded evidence files; everything else is quoted.

## 1. Headline

| quantity | ours | macOS | ratio | source, date |
|---|---|---|---|---|
| GM HD windowed 100k `-temporal 0`, FULL score | 8330 / 8360 | 9946 | 83.8 / 84.1 % | EXP2380 (2026-11-12), last FULL run on record |
| same, accepted two-plane band | 8256..8424 (mean 8351) | 9946 | 83.0..84.7 % | EXP2366 / 2367 / 2368 (2026-11-12) |
| GM HD, whole-run frame time from `-times` | 19.24..19.64 ms | 16.53 ms | 84.2..85.9 % | section 2 |
| GM HD PERF window, fps by frames | 52.0..54.1 (last 53.51 / 52.97) | - | - | EXP2380..EXP2481; last EXP2481 (2026-11-15) |
| GM HD gate value, fps by presents | 46.84..47.47 | - | - | EXP2459..2481; baseline 47.007 |
| GM FHD FULL | 6066 | 7853 | 77.2 % | EXP2309 (2026-11-10) - STALE |
| CS 1.6 timedemo, warm runs | 52.51 / 52.76 | no reference | - | EXP2481 (2026-11-15); baseline 51.991 |
| CS 1.6, P cores unparked (diagnostic) | 56.71 / 56.76 | no reference | - | EXP2468 (2026-11-15) |

macOS reference: `.local/experiments/MACOS-20261105-metal-timing` (score 9946, `hd.csv` one command buffer
per frame, GPU "Apple M1 7C").

## 2. GravityMark HD, frame time by benchmark range (new arithmetic)

Method: `-times` files of the FULL arms against the cb-start intervals of the unsplit macOS capture `hd.csv`
(frames after cb 61, 9946 frames = the score), same benchmark clock, frames above 100 ms dropped (2-3 per run).
Check of the method: EXP2339 f0a gives 20.139 ms (RANKING-REFRESH: 20.136). The macOS column here is the
unsplit capture (16.533 whole run); RANKING-REFRESH used the split capture (16.462). The unsplit one is the run
that produced the score.

| run (score) | 10..70 s | 70..130 s | 130 s..end | whole |
|---|---|---|---|---|
| macOS | 16.245 | 16.588 | 17.042 | 16.533 |
| EXP2339 f0a (8047), one plane | 19.531 (+3.29) | 19.931 (+3.34) | 21.590 (+4.55) | 20.139 (+3.61) |
| EXP2366 f0a (8424) | 18.580 (+2.34) | 19.072 (+2.48) | 20.831 (+3.79) | 19.269 (+2.74) |
| EXP2366 f0b (8256) | 19.007 (+2.76) | 19.468 (+2.88) | 21.058 (+4.02) | 19.642 (+3.11) |
| EXP2367 f0a (8402) | 18.673 (+2.43) | 19.246 (+2.66) | 20.653 (+3.61) | 19.341 (+2.81) |
| EXP2367 f0b (8414) | 18.661 (+2.42) | 19.089 (+2.50) | 20.802 (+3.76) | 19.292 (+2.76) |
| EXP2368 f0a (8357) | 18.822 (+2.58) | 19.264 (+2.68) | 20.932 (+3.89) | 19.448 (+2.92) |
| EXP2368 f0b (8401) | 18.646 (+2.40) | 19.225 (+2.64) | 20.867 (+3.83) | 19.361 (+2.83) |
| EXP2380 f0a (8330) | 18.817 (+2.57) | 19.468 (+2.88) | 21.032 (+3.99) | 19.548 (+3.02) |
| EXP2380 f0b (8360) | 18.581 (+2.34) | 19.225 (+2.64) | 21.413 (+4.37) | 19.441 (+2.91) |

Reading:
- The whole-run gap on the accepted two-plane line is +2.7..+3.1 ms per frame (macOS frame x 1.16..1.19).
- The gap is not flat: +2.3..2.8 ms in the PERF window (10..70 s) and +3.6..4.4 ms after 130 s. A lever
  judged only in the PERF window misses the range where the gap is largest. RANKING-REFRESH attributes the
  late growth to R5 (planet pixel work: +0.43 / +0.66 / +1.09 ms by range).
- Parity target: 16.53 ms. "Within 5 %" (9449 points) needs 17.40 ms, i.e. 1.8..2.2 ms removed.

## 3. Frame budget on the two-plane line (new arithmetic, traced arm)

Source: `gm2366t-umd.log` (EXP2366, traced PERF arm, `Wom1JobDiagnostics=1`, 3135 frames = 60.0 s, 3 hitches),
tool `ranking-refresh/nb.py --skip 10 --window 60`. Apple column: per-encoder increments of the split capture
for 10..70 s (RANKING-REFRESH `out-compare.txt`). `inc` = busy + gap before the job, the only row that is
comparable under the PF1 fold.

| job | busy | gap before | inc | Apple i_X | inc - Apple | of which firmware work (compute only) |
|---|---|---|---|---|---|---|
| C0 | 6.253 | 0.148 | 6.401 | 5.691 | +0.710 | +0.562 |
| R1 | 0.750 (3D) | 1.541 (incl. TA) | 2.291 | 2.109 | +0.182 | |
| C2 | 2.600 | 0.094 | 2.694 | 2.258 | +0.436 | +0.342 |
| R3 | 0.939 (3D) | 1.200 (incl. TA) | 2.139 | 1.869 | +0.270 | |
| C4 | 2.119 | 0.077 | 2.196 | 1.832 | +0.364 | +0.287 |
| R5 | 1.573 (3D) | 0.369 (incl. TA) | 1.942 | 1.503 | +0.439 | |
| C6 | 0.783 | 0.126 | 0.909 | 0.681 | +0.228 | +0.102 |
| R7 | 0.277 (3D) | 0.293 (incl. TA) | 0.570 | 0.330 | +0.240 | |
| sum | | | 19.142 | 16.273 | +2.869 | +1.293 |

Apple's increments exceed Apple's frame by 0.272 ms in this range (the last render of frame N runs beside the
first compute of N+1), so the wall gap of this arm is +3.14 ms (19.143 against 16.001).

Split of that +3.14 ms that the receipts support:

| part | ms | share | basis |
|---|---|---|---|
| compute firmware work above Apple's | 1.29 | 41 % | exact firmware start/end; ratio 1.12 on 10.46 ms |
| render rows (TA + 3D + their launch) above Apple's | 1.13 | 36 % | inc - Apple at R1, R3, R5, R7; TA and 3D cannot be split against Apple |
| gaps before compute jobs | 0.45 | 14 % | C0 0.148, C2 0.094, C4 0.077, C6 0.126 (completion not yet seen 0.14, launch 0.11, floor 0.10, UMD not submitted 0.10) |
| Apple's cross-frame overlap | 0.27 | 9 % | Apple i_next -0.272 |
| another process's GPU job (DWM) | 0.00 | 0 % | class e = 0.000 (EXP2339: 1.01) |

Completion-detect latency (KMD sees completion after the firmware end stamp), per position: C0 0.114, R1 0.070,
C2 0.151, R3 0.277, C4 0.219, R5 0.287, C6 0.149, R7 0.071 = 1.34 ms per frame in total, of which 0.39 ms is on
the critical path (class d); the rest is hidden by the depth-two window.

Limits of this table:
- The traced arm is slower than the untraced runs of the same boot (19.14 against 18.58..19.01 in section 2).
- The PERF window is aligned to the benchmark clock by the harness, not by a scene fit; Apple's C2 and C4 change
  1.7..1.8x over the run, so single rows carry about +-0.1 ms. The sum and the compute total are robust
  (compute ratio 1.12 here; 1.13..1.14 against Apple GPU spans in the whole-run fit, state entry
  2026-11-11T13:52Z).
- A second traced arm (EXP2380 t) covers only 2101 frames (40 s) and is not comparable row by row; its class e
  is also 0.000 and its gap structure is the same.
- "Non-busy" as printed by nb.py (3.85 ms) is not valid under the fold (it counts TA as idle).

## 4. Counter-Strike 1.6

- Warm runs 52.0..52.8 fps on every accepted package since the two-plane merge; EXP2481: 52.510 / 52.755.
- All of these ran with the P cluster parked by Windows (E cluster at 2044..2064 MHz, P at ~660 MHz, DRAM in its
  slow configuration). With the P cores unparked for one diagnostic run: 56.706 / 56.762 (+9.6 %, EXP2468;
  the figure includes the DRAM fast mode that follows the P-cluster frequency).
- There is no macOS number for this benchmark anywhere in the record. "Parity with macOS" is undefined for CS
  until a reference is chosen (see the unknowns list in GPU-PARITY-LEVERS-20261118.md).

## 5. What is stale or missing

| item | last measured | state |
|---|---|---|
| FULL score on the bench standard (m1n1 6a9c2435 + Mu MUCPC001 + pkg/next 04fe217c2) | never | EXP2481 ran PERF and the gate only; the last FULL is EXP2380, 6 days and one m1n1/Mu pair ago |
| FHD FULL | EXP2309, 2026-11-10 | before the PF1 fold (+3.2 %) and two planes (+4 %); not comparable to today |
| scene-aligned per-job partition on two planes | never | section 3 is clock-aligned, traced, 10..70 s only |
| macOS capture | 2026-11-05 | one capture, macOS 15.7.8; P-cluster frequency and DRAM configuration during it were not recorded |
| CPU cluster state during our GM runs | EXP2459 / 2460 | P cluster mean 612..1057 MHz, DRAM fast in 0..8 of 300 samples |
| CS macOS reference | never | none |

## 6. Combined profile: what can make GPU performance differ on the Wi-Fi-profile pair (from source)

Pairs: GPU pair = m1n1 gpu/bench-int 54c329a4 (image 6a9c2435) + Mu MUCPC001 d9fe3a34 (every baseline number
above). Wi-Fi-profile pair = m1n1 integration/all-flags-v2 a62d2ae4 built with the bench flags plus
WIFI_PCIE_LINK, APCIE_BAR_FAULT_FIXUP, IRQ_STAT, IRQ_PACE, APCIE_ECAM_FN_SET (image fab4356f) + Mu MUCPCWIFI001
fd94b781. Source read: `git diff 54c329a4 a62d2ae4` in the m1n1 integration worktree; Mu from the MUINT001
build record. No GPU number has ever been taken on the Wi-Fi-profile pair.

Identical (verified by an empty diff):
- a62d2ae4 contains every commit of 54c329a4 (0 commits missing).
- GPU broker, scanout / IOMFB, DCP, `hv_cppc.c` (performance-state handling, DRAM configuration rule),
  `mcc.c` (system cache enable, DRAM configuration), `hv_vm.c` (stage-2 table code), `main.c`, the watchdog and
  the virtual UART: no source difference.
- Mu: MUCPCWIFI001 = MUCPC001 + `J313_WIFI_PCIE` (an MCFG entry and one SSDT with PCI1/RP00/RES1); the AGX
  admission SSDT is byte-identical (MUINT001 build record); the _CPC tables are those of MUCPC001.

Different, and active in the Wi-Fi-profile image:

| difference | where | on which path | expected GPU effect |
|---|---|---|---|
| IRQ_STAT: one counter increment per forwarded hardware interrupt | `hv_exc.c` (hv_exc_irq), `hv_irq_stat_hv.c` | every interrupt of every device, AGX lines included | nanoseconds per interrupt; none measurable |
| IRQ_STAT report: one extra `HV: IRQSTAT` line (plus STORM lines) with the 10-s exit census, printed on CPU 0 | `hv_irq_stat_hv.c` | periodic, every 10 s | one more console line per 10 s; a frame-time hitch with a 10-s period would be its signature (the census itself already prints on the GPU pair) |
| IRQ_PACE: a check at every level-interrupt EOI and at injection; a tick call in `hv_tick` | `hv_vgic.c`, `hv_exc.c`, `hv.c` | every level EOI (AGX mailbox line is level when listed); pacing itself only on the PCIe INTx route (the only opt-in) | a lookup per EOI; none measurable unless a PACED line appears |
| PCIe wireless port kept up, ECAM filter for segment 1, identity DART window, guest SError policy | `hv.c` (no pcie_shutdown), `hv_apcie_ecam.c`, `hv_apcie_dma.c`, `hv_serror_policy.c` | PCI configuration accesses trap to EL2; SError path; BAR accesses are passed through (BAR_FAULT_FIXUP acts only on an abort) | none on GPU paths; one more stage-2 hole over MMIO (not over RAM) and one more interrupt route (budgets 61/64 and 15/16 per the launch contract note) |
| Port, PHY and Wi-Fi/Bluetooth chip powered | `pcie.c`, `pcie_wlan.c` | always | more package power; thermal headroom for the GPU slightly lower (not measured) |
| Windows side: PCI root, AppleBcmWlan, Bluetooth stack loaded; INTx 695 | guest | DPC/ISR load on the cores the game uses, only with traffic | idle: none expected; with traffic: the object of G-COMBO-2 |
| MDCR pre-entry value | `hv_guest_cpu_state.c` | standalone launch only; the assisted launcher writes the same value | none on the bench (assisted) |

Not verified from source by me:
- The build record of image fab4356f was not found on the Mac under `.local/experiments`; the flag list above is
  the architect's. The bench owner states the image hash and make line in BEFORE.
- The launcher environment of the Wi-Fi profile (guest RAM profile, WOM1_CPPC, Wi-Fi proxy opt-ins such as the
  DMA window and INTx). A different guest RAM profile or CPPC setting would be a second variable; BEFORE must
  list both environments side by side.
- That the Wi-Fi image still prints the GPU-pair validity lines (CPPC capacity scale 418..1439, one guest-surface
  register line, system cache enabled).

Conclusion from source: nothing in the diff touches stage-2 RAM mappings, the performance-state path, the system
cache or GPU brokering; the expected GPU difference between the pairs is zero within the gate tolerance, with
two places to look if it is not: the 10-s print and package temperature.
