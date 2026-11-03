# C1: CPU, hypervisor and disk contribution to the GravityMark gap

Offline base `1e257aebb0c6b493778f270ba58b66bbd208cf32`, branch
`codex/c1-cpu-disk`. The task's EXP2105–2117 observations supersede the older
GPU_CURRENT_STATE summary for this investigation. No hardware, guest, network,
package build or existing other-worktree mutation was performed. Handoff
`c1-cpu-disk/DESIGN.md`, `measurements.json`, `measure_saved.py` and REPORT.md
retain the plan, counts, verification, commits and integration checkpoint.

**The saved benchmark already requests the highest non-turbo P-core frequency,
and the KMD already defaults to a P-core worker. Neither is a new optimization.**
Guest trace-file I/O is a concrete remaining CPU/I/O cost. Completion and launch
latency remain opportunities, but the supplied trace does not measure total HV
time, physical disk traffic or the CPU running time needed to explain the gap.
The implemented candidate removes unconditional DCP success console work under
an opt-in build flag. It is a small, safe new mechanism, not a proved explanation
of the remaining ~1.65x gap.

## Evidence and measurement boundaries

`E` below is shared `.local/experiments/EXP2110-gm-shared-vec/evidence/EXP2110`;
`M` is m1n1 commit `075e39804b17e8f1fa653e9cac8804c7a619ff80`;
`L` is Asahi Linux reference commit `77cb8f24c2381a8abb7272d7bbdec548d6426a8a`;
`F` is Mu commit `361a2134b2f742f331f8d75ae5f60ad4f7f413f1`. Driver paths
below start at `drivers/apple-agx/`. m1n1 modifications are in a private linked
worktree at this root's `.local/m1n1-c1`, also branch `codex/c1-cpu-disk`.

Saved launch evidence, not a new live register/ADT capture:

- `E/full.log:11-15`: cpufreq initialization, P-state **7 -> 12 / 2988 MHz**,
  command register `0x40000107107 -> 0x4000010c10c`; expanded RAM base
  `0x818000000`, 64 MiB proxy heap. These are requested states, not a sustained
  frequency measurement. The task reports about 6.88 GB guest RAM.
- `E/full.log:30,157-167`: active console/proxy iodev **3 (USB0)**; UART 0 and
  all other iodevs disabled at guest entry. Debug mode is off at `:5`.
- `E/gm2110a-out.txt:6`: GravityMark build is **Windows ARM64**, not an x64
  application being inferred to incur emulation overhead.
- The saved hardware manifest names m1n1 SHA-256
  `452ab29fd81b10dc026605ea6f64830dd1963a1ec2de299dbd1eb3fe97a171fd`, matching
  `m1n1-075e3980-guestram/m1n1-build-info.json`. Some ledger hash footers still
  say `0d3a75b3`; use the actual manifest/build receipt for identity.

Inputs (SHA-256):

| File | SHA-256 |
|---|---|
| `E/gm2110a-umd.log` | `3d0c6c8d547419c1112f75d8685bd3f17f1842a826df9018645fa00030a4e68f` |
| `E/gm2110b-umd.log` | `915e1b35582f58601b9b2193b620a9775b941f0b14c8d66a7e19a4d44afff7a1` |
| `E/full.log` | `905b29a09db2191773fe51c99d9aa2301de9fd607a12bdf1bdc07bee78eca708` |

Run the existing `tools/agx_paging_wait_analyze.py` separately on each UMD log.
Its CPU/Execute aggregates do not require the single-flight GPU-span assumption.
Retain the first-30%-excluded windows: **4102 HD / 3376 FHD frames**, 4140/3380
complete Executes; QPC is 24 MHz. HD first retained Execute example is
`gm2110a-umd.log:650184`, serial 1876; FHD is `gm2110b-umd.log:516568`, serial 1491.
The handoff script counts raw records in those same PID/QPC windows without
pretending that their number measures kernel or disk operations.

| Per steady frame, mean ms | HD | FHD |
|---|---:|---:|
| Present-to-Present wall | 27.662 | 34.565 |
| UMD replay elapsed | 18.943 | 27.057 |
| UMD final submit elapsed | 0.858 | 0.667 |
| Exclusive profiled scopes, including omitted buckets | 17.480 | 25.321 |
| Omitted exclusive scope total | 2.352 | 2.513 |
| Replay + submit minus profiled scopes, algebraic residual | 2.321 | 2.403 |

Neither replay nor the residual is measured on-CPU running time. Wait profiling
begins before the replay window, includes nonblocking preparation/escape scopes,
and retains only four named buckets. Thread scheduling, unprofiled work and
scope boundaries prevent treating the residual as pure CPU work. Q18/Q19's
older ~17 ms RenderFence wait is CPU blocking overlapping GPU work, not a
17 ms removable CPU cost. EXP2108's window increase gave only +1.7% HD/+0.2%
FHD (`EXPERIMENTS.md:67761`), consistent with much of that blocking overlapping GPU execution.

`tools/agx_gpu_frame_breakdown.py E/gm2110a-umd.log --jobs` reproduces the task's
HD median 8 jobs/frame, C0 **7.709 ms**, main 3D **4.912 ms**, and seven/eight
position launch estimates summing about **4.392 ms**. The decoder reports
0.905 ms/frame detection. **These last two quantities are not isolated HV or
interrupt latency.** Its documented span model assumes one flight, whereas
EXP2110 uses depth two; the last render even gets a zero span while reporting
nonzero prelude/TA phases. Deferred notification of a pair, foreign DWM work,
stale render starts and the local clock-offset estimate all affect attribution.
Do not sum these medians into an additive budget or use 0.905 ms as an IRQ-saving
bound. Raw valid firmware compute durations are stronger evidence than derived
launch/detection spans. K2 already warns against applying the serialized model
to overlapping jobs (`K2-gpu-execution-gap.md:54-62`).

## CPU frequency and scheduling ownership

`M/src/cpufreq.c:57-103` writes both desired fields and SET, waiting for BUSY.
`:106-110,167-205` initializes cluster features/APSC and then the default state.
`:284-287` gives T8103 E default 5, P default 7. APSC initialization is not a
Windows demand governor. `run_uefi.py:147-160` calls cpufreq_init and then applies
the existing `WOM1_PCPU_PSTATE` override; `tools/j313_cpufreq.py:17-53` restricts
it to 1..12. **Bare m1n1 initialization leaves P at 1956 MHz; this benchmark
launcher overrides it to 2988 MHz before guest entry.**

Asahi's cpufreq driver owns per-cluster runtime policy:
`L/drivers/cpufreq/apple-soc-cpufreq.c:150-186` reads actual DVFS_STATUS on
T8103 rather than the requested command; `:188-231` implements target/fast
switch; `:237-260,329-340` derives a shared cluster mask from performance domains
and supports switching from any CPU. Linux's governor/thermal policy has no
equivalent in this guest. `L/arch/arm64/boot/dts/apple/t8103.dtsi:65-169` supplies
E/P capacity values 714/1024 and shared OPP domains; `:218,295` gives E 2064/P 2988
MHz. P-states 13–15 (3096–3204 MHz) are explicitly turbo and unavailable until
CPU deep sleep (`:300-320`). Do not request them as a safe fixed state.

Mu's T810X `AcpiTables/MADT_Static.aslc:84-109` enables UIDs 0..7, E class 0 and
P class 1. `PPTT.aslc` supplies the two clusters; J313 `DSDT.asl:248-352` exposes
eight ACPI0007 devices and commented-out _LPI methods, with no _CPC/_PSS CPU
DVFS implementation. These source tables explain OS visibility; no new live
ACPI dump was obtained to prove the exact installed bytes. Local SDK26100
`km/wdm.h:22399,24623` defines EfficiencyClass and the topology-query interface;
`km/acpitabl.h:993` defines the GICC power-efficiency byte.

KMD `render-admission/src/backend_platform_windows.c:6576-6603` starts a priority 12
system thread and applies group affinity. `:6605-6673` selects it by default
unless Wom1JobThreadOff/AnyCore is set or setup fails; `src/render_job_timing.c:133-155`
selects the highest reported efficiency class. Thus adding worker affinity
would duplicate existing code. The comment at `backend_platform_windows.c:6568`
records the earlier 3.8x E/P difference in KMD CPU intervals; it is historical
evidence, not a measurement of this run. Current diagnostics-off logs do not
prove actual worker/core residency. The GravityMark render thread and DPCs are
OS-scheduled; UMD receipts have PID/TID, not CPU number. Their migration or
ready-time cost cannot be reconstructed from these logs.

A hypothetical 1956->2988 MHz increase reduces perfectly CPU-bound time by
34.54%, not GPU execution or wall-clock stalls. It is already applied here.
Even assuming supported 3204 MHz turbo were possible, its ratio over 2988 is only
1.072; it is neither a supported candidate nor evidence of missing 1.65x CPU
throughput. Measure delivered frequency/thermal behavior before blaming DVFS.

## Hypervisor, completions and console

Do not equate every AGX/ASC register access with a hypervisor exit.
`M/proxyclient/m1n1/hv/__init__.py:1773-1775` installs arm-io ranges as hardware
maps; `:347-348` dispatches TraceMode.OFF to map_hw. The aligned SGX aperture
starts at 0x204000000. KMD ASC accessors
`backend_platform_windows.c:2035-2098` issue register reads/writes in that mapped
aperture. Separate synthetic brokers **are** trapped:
`M/src/hv_agx_power_mmio.c:691,732` hooks the retained GPU shared region
0x9fffb8000 and broker 0x300000000. These are distinct from SGX, per
`M/src/hv_agx_g2.generated.h:10-17`. No per-frame MMIO exit counter exists in
the supplied benchmark evidence; an additional trace override would need to
be established rather than assumed.

`M/src/hv_exc.c:1810-1846` serializes the ordinary exception path with BHL,
updates vGIC/timers and checks NVMe IRQ delivery, then releases BHL **before**
one scanout-service step. WFI is handled with a real physical wait outside
BHL, and WFE remains native (`:1856-1885`, `src/hv.c:230`). PSCI/SMC remains
functional, with per-call console logging already removed (`hv_exc.c:1697-1700`).
`src/hv_tick_policy.c:4-45` requests 5000 Hz boot/runtime service and 100 Hz
secondary fallback on M1 without ECV. At 35.8/29 FPS, 5000+7*100 would correspond
to approximately 159/197 housekeeping opportunities per frame **if continuously
armed and delivered**. This is a source-rate scenario, not measured exit counts;
guest timers, maintenance, WFI and IPIs add other events. The source records an
earlier failure at 100 Hz primary service; lowering it is not a safe offline fix.

AGX completion is presently worker polling, not an IRQ-driven wait:
`backend_platform_windows.c:6192-6208,6380-6449` pumps provider events/progress,
then calls the poll plan. `:7404-7421` defaults to predicted sleep with a
high-resolution timer; `render_job_timing.c:417-465` sleeps before the predicted
end and spins near it, subject to learned wake lateness. Step size is 20 us
(`include/render_job_timing.h:225`); pending-successor preparation caps sleeps
at 250 us (`backend_platform_windows.c:6411-6414`). Past the spin window the
fallback is a 1 ms KeDelayExecutionThread. Asahi instead drains firmware event
channels from an RTKit message callback (`L/drivers/gpu/drm/asahi/gpu.rs:357-375`).

`render-admission/src/interrupt.c:144-179` handles scanout interrupt ingress and
Windows DPCs. `src/scheduler_windows.c:54-65,137` uses the Windows synchronized
NotifyInterrupt path after completion; a DMA notification is not proof that
hardware completion woke that worker. Official local WDK `dispmprt.h:1771-1782,2076`
defines the synchronization/notification interface. True IRQ-driven completion
needs owned mailbox routing, drain/ack/rearm ordering, no lost wake, fallback,
reset/teardown and shared ISR state proofs. It cannot safely be obtained by
replacing the polling delay with an event wait. Existing data cannot separate
firmware event delivery, pair-notifier delay, thread wake latency and software
retirement; request timestamped counters for those boundaries if pursuing it.

The full EXP2110 boot log contains **11,550 A408 success lines and 11,532 exact
D589 success lines**, 1,212,962 source bytes excluding host `TTY> ` prefixes.
First/last: `E/full.log:210,25583` and `:211,25584`. There are zero stale-D589
lines in that log. Counts span boot, desktop and both benchmarks; their unequal
totals do not establish missing latches, and cannot be divided into exact
per-application frame costs without timestamps.

These calls are on the m1n1 presentation path (`M/src/dcp.c:208,669` before the
patch). `src/utils.c:74-84` formats then invokes console_write synchronously.
`src/iodev.c:188-199,214-295` takes the console lock, attempts queue/write and
copies a ring buffer. USB uses a try-lock/space-limited queue (`:117-151` and
`src/usb.c:180-219`); it is not a guaranteed wire-draining write. UART's polled
byte writer (`src/uart.c:42-50,85-91`) exists but is disabled in this launch.
The scanout step holds service/broker locks, not the global BHL
(`src/hv_agx_power_mmio.c:756-776`; `hv_exc.c:1833-1837`). Consequently, neither
"115200-baud seconds of stalls" nor "every print stops all vCPUs" is supported.
Formatting/copy/locking still consumes CPU and delays that service call.

## Disk, memory and diagnostic I/O

There is positive evidence of **guest file I/O**: the UMD logs are 279,992,928
and 223,820,895 bytes. In selected steady windows the main PID emits 349.514/346.747
records per frame, 46,933/46,005 bytes per frame (about 1.70/1.33 MB/s at the
measured mean periods). Selected source-line ranges are 649848..2083552 HD and
516232..1686848 FHD. These are copied log bytes, not measured device bytes.

The current shared launcher `.local/scratchpad-tools-backup/gm-run.ps1:11-13`
sets APPLE_AGX_UMD_TRACE_FILE and **APPLE_AGX_UMD_TRACE_SYNC=1**. The saved
`EXP2110.../probe2110.sh:14-17,23-27` copied/called that launcher. There is no
immutable copy/hash of gm-run.ps1 or runtime trace-sync receipt in the saved
launch JSON, so historical sync=1 is a strong source-supported hypothesis,
not authenticated configuration. Record the script hash/environment next run.

`render-admission/umd/src/umd_runtime_device.c:39-55,132-177,201-215` caches an
append handle, normally buffers 64 KiB/250 ms, but sync=1 flushes every line via
WriteFile. That call traverses the OS/filesystem even if Windows caches the
write; it is not FlushFileBuffers and does not imply one physical NVMe operation
per line. The measured ~350 records/frame makes **using the existing buffered
trace mode** a higher-volume, inexpensive A/B discriminator than this new DCP
flag. The wrapper must be changed by the integration owner so it does not
overwrite sync=0; setting a parent environment variable alone will not work.
No duplicate UMD override or unrelated launcher edit is introduced here.

NVMe is a synchronous ANS bridge: `M/src/hv_nvme.c:90-110` forwards requests,
and `src/nvme.c:240-270` polls the actual CQ for a submitted command.
The BAR hook's special path avoids BHL (`hv_exc.c:1887-1900`, `hv_nvme.c:243-247`).
**`polls=1927254` is not 1.9 million disk commands.** The saved EXP2100 reset
receipt (`EXP2100-gm-depth2/evidence/EXP2100/full.log:3332`) separately reports
86,512 commands/86,511 completions, while `hv_nvme.c:144-145` increments
irq_owner_polls during delivery checks; `:188-198` prints these cumulative
boot counters. It has no before/after benchmark interval or opcode/byte split.
EXP2110 has no NVMe-reset receipt and ordinary SQ/CQE logs are verbosity-gated
(`hv_nvme.c:301-316`). Silence cannot prove disk idleness.

Asset streaming, pagefile reads/writes, hard faults, RAM working sets and
storage latency are unmeasured. Expanded RAM and a full GPU pool previously
removed major memory pressure, but GPU paging is not equivalent to OS pagefile
I/O. EXP2117 records only 344 added paging waits over roughly 6400 HD frames
(~0.05/frame; `EXPERIMENTS.md:67950-67956`), making those waits a poor explanation
of every launch gap. Its retained 0.04–0.67 ms waits are a sampled ring, not the
mean of all 344. WER 0/no-reset results exclude observed failures, not all WER
background I/O. Screenshots/times files and periodic evidence collection also
exist; no supplied storage ETW proves their per-frame effect.

Per-job KMD registry overhead was already addressed: q17/EXP2106 recovered
6.8% HD/5.3% FHD by removing diagnostic export load (`EXPERIMENTS.md:67719`).
`backend_platform_windows.c:939-961` now returns before registry work when
diagnostics/receipts/drills are off; timing exports otherwise have a two-second
throttle and no flush. Do not count the historical ~240 exports/s as current
benchmark traffic. Other occasional receipts remain possible.

## Ranked candidates and honest ms/frame estimates

There is no measured per-candidate causal attribution sufficient for a precise
ms ranking. The useful ranking is measurement priority with the exposure or
explicit sensitivity model shown; rows overlap and must not be summed.

| Priority | Candidate | Defensible ms/frame statement | Decision |
|---|---|---|---|
| 1 | Synchronous UMD diagnostic writes | ~350 calls/frame **if** sync=1; saving = 349.5 times the incremental per-write cost. Hypothetical 1/5 us costs mean 0.350/1.748 ms HD, not measured predictions. Physical disk time remains unknown. | Owner A/B existing buffered mode first; authenticate sync setting. |
| 2 | Completion wake/notification and launch path | Decoder reports 0.905 ms detection and 4.392 ms launches HD, contaminated by depth-two/foreign work. No supported isolated IRQ or HV saving. | Measure boundary timestamps before designing IRQ completion; keep existing safety gates. |
| 3 | Successful DCP console output | Two formatting/console operations per owner swap, ~105 source bytes per captured pair. No measured latency; gain may be zero. | Implemented opt-in quiet success flag: lowest-risk new code change after existing frequency/affinity options. |
| 4 | Delivered CPU frequency or wrong-core residency | Boot request already 2988 MHz; worker already targets P. New saving from repeating those setup changes is 0. Sustained throttle, UMD/DPC core placement unknown. | Read actual state and measure per-core work/CSwitch, not another fixed-state patch. |
| 5 | NVMe/pagefile/asset traffic independent of diagnostics | No attributable ms/frame. Cumulative IRQ polls cannot estimate I/O time; known paging waits are sparse. | Collect byte/op/hard-fault deltas, then act only if correlated with stalls. |

No result establishes a 10–14 ms/frame CPU/disk explanation for the Metal gap.
No quiet-console speedup is claimed. The proven largest isolated fixed GPU
region remains asteroid compute; C1 does not displace that K2 conclusion.

## Implemented contract, test and owner checkpoint

Build m1n1 from 075e3980 with **IOMFB_QUIET_SUCCESS=1**, alongside the existing
`AGX_LOCAL_RESERVE_V2=1 IOMFB_FULL_OWNER=1`. Missing/0/other values keep the
previous console output; exact 1 without full-owner is rejected by Makefile.
Only two owner success printf calls are compiled out. Observer diagnostics,
stale/error messages, state transitions, request bytes, ACK transport, pending
swap exclusion, DART/DMA, interrupts and recovery are unchanged. No capability,
Windows binary or root submodule pointer changes. External Asahi code was used
only as evidence, not copied.

The regression compiles actual owner functions with real present/latch parsers.
RED reproduced the unwanted console call with quiet enabled; GREEN verifies
pending-swap rejection, exact/stale/malformed callbacks, callback during A408,
deferred callback, pump failure, failed RPC/ACK, and identical control/quiet RPC
bytes and resulting state. Hardware endpoints are doubles; the test is not a
wire-level ACK or display timing proof. The actual Makefile is evaluated for
absent/0/1/invalid settings and full-owner gating. Both complete dcp.c AArch64
objects compile. REPORT.md records host-suite limitations and baseline results.

WHY THIS HYPOTHESIS:
1. Repeated unconditional owner success calls are directly observed and are
   on a synchronous format/console path before service return.
2. Frequency increase and P-worker placement already exist; EXP2117 reduces
   the case for recurrent paging stalls. Removing pure success text needs no
   new hardware protocol or unproved interrupt route.
3. Tests establish state/request equivalence and preserved negative diagnostics;
   only hardware can establish a nonzero performance effect.

Integration owner: pin source/profile/package/Mu/m1n1/recovery hashes; control
and quiet builds use the same base and toolchain. Keep P12, expanded RAM,
driver defaults, prelude gate, application and trace settings fixed. First
normal boot/display plus a bounded present probe: same pixels and existing
frame/latch receipt progress, only the two success messages absent. Then
0/1/0 GravityMark HD/FHD 100k temporal 0 against same-build controls, reference
~5980/4830. Require normal exit, no resets/removal/corruption and repeatable
>=1% improvement beyond the two controls' variation before claiming a gain.
Otherwise keep the flag off; zero gain rejects its performance hypothesis.
Do not change q22 firmware, trace buffering and quiet console in the same arm.
Retain the immutable 075e3980 known-good artifact, collect evidence/dump first,
then the owner's normal exact-package GPU-visible cleanup. Nothing is run here.

For CPU discrimination, QPC/CNTVCT both reflect a 24 MHz architectural clock;
their ratio is not GHz. Read T8103 DVFS_STATUS and PLL state under load or use
an authenticated PMU cycle counter plus a pinned dependent integer chain.
m1n1 redirects PMCCNTR to Apple PMC0 (`hv_exc.c:1249`) and disables PMU counting
inside ordinary EL2 entry (`:1821-1824`), so a naive cycle/QPC ratio also mixes
descheduling/HV time. Pin per-core, validate counter permissions/semantics,
report throughput separately, and capture CSwitch/ReadyThread CPU residency.
A macOS comparison must use identical dependency work/code and distinguish
compiler/ABI differences. For disk, collect bounded before/after opcode/byte
counters and hard-fault/working-set data; do not enable a per-I/O serial trace.

## WHAT IS STILL UNKNOWN

Delivered CPU/GPU clocks and thermals, actual render/KMD/DPC core residency,
EL2 exit counts and duration by class, wake-to-run latency, true per-job
completion/IRQ times under paired notification, exact historical trace-sync
setting, file-write latency/physical writeback, asset/pagefile traffic, memory
pressure, and on-device quiet-mode behavior/performance. Native Windows build
validation is outside this m1n1-only change. No new hardware verdict is asserted.

## Offline verification result

The m1n1 implementation commit is `098459b5` on its separate
`codex/c1-cpu-disk` branch. New regression: 2 tests RED->GREEN; affected root
modules: 22 passed. The complete m1n1 host runner passed 81 entries with two
documented Apple clang 21 warning suppressions for unchanged legacy fixtures
(address-only identity tokens and non-string fixed-width magic). Both complete
DCP control/quiet AArch64 translation units compile; no image/package was built.

Root baseline, with the private q22 fixture checkout at `7cce5a0e` supplied
through Q22_M1N1_SOURCE:

```
ran 859 tests in 343 modules; 6 failing, 6 known, 0 NEW, 0 FIXED
BASELINE_OK
```

The unchanged known failures remain failures; root-submodule-dependent legacy
broker tests can skip because m1n1_windows is uninitialized. q22's actual broker
tests execute through the explicit reference checkout. REPORT.md names failures,
skips, environment repairs, exact commands and artifact hashes. Independent
review found no blocking issue; its deferred minor is that the Python test
uses HOST_CC while the shell host runner uses CC. Hardware correctness and
performance remain outside the offline verdict.
