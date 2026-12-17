# m1n1 57541fa9: standing and deep-WFI images differ by build flags only (rebuild proof, 2026-12-03)

Architect order 2026-12-03. Built offline, with no hardware, NVRAM or image install.
- Bench state: during both builds the only launcher was EXP3061-std, a cold standing boot with no experiment variable,
  so no measured step was running. The runner script recorded the running launchers before each build.
- Build host load: `nice -n 19`, `make -j4`.

## Inputs

- Source: m1n1 commit 57541fa9930776f68beefdf5470b7ac2a25faf73, in a clean detached worktree
  (`git status --short` empty). Working-copy mode, as in `.local/experiments/m1n1-idle/build.sh`, with
  `M1N1_VERSION_TAG=unknown`.
- Build script: `.local/experiments/m1n1-integration/build-m1n1.sh` (sha256 db2da377…), with only `-j8` changed to
  `-j4`, giving `.local/experiments/m1n1-57541fa9-verify/build-m1n1-j4.sh` (sha256 e3e1a017…). Runs under bash with
  `LLDDIR=/tmp/agx-lld-dir/`; the build log shows "INFO: LLD path" once.
- Standing flag set (the m1n1-idle `socps-off` line that produced 9bddd9aa):
  `AGX_LOCAL_RESERVE_V2=1 IOMFB_FULL_OWNER=1 AGX_BROKER_LOCK_SPLIT=1 AGX_SCANOUT_TWO_LAYERS=1 CPPC_CAPACITY_SCALE=1
  WIFI_PCIE_LINK=1 APCIE_BAR_FAULT_FIXUP=1 IRQ_STAT=1 IRQ_PACE=1 APCIE_ECAM_FN_SET=1 HV_SOC_PERFSTATE=1`.
- Commands: `.local/experiments/m1n1-57541fa9-verify/run.sh` (standing set) and `run2.sh` (idle sets). Output in
  `result.txt` and `result2.txt`, images in `artifact/`.

## Result (sha256 from shasum output)

| Build from 57541fa9 | Flags added to the standing set | sha256 | Reference image |
|---|---|---|---|
| std | none | 9bddd9aa24d384e2034a1cda60b18d971cad99b6338ddbcf57aeade743e61691 | standing m1n1-standing-socps-9bddd9aa.macho: equal |
| m1 | HV_IDLE_STATS=1 | f34b8efd164814ad16549e5c8501f60a89892bb6dde146cb688d926b21d0a737 | m1n1-idle-m1 (EXP3060 arm A): equal |
| l1 | HV_IDLE_STATS=1 HV_DEEP_WFI=1 HV_DEEP_WFI_SELFCHECK=1 | aba559e72d980b898d6915f3f99b9af61676024ffe7c6f528c08120ced6abacb | m1n1-idle-l1 (EXP3060 arm B): equal |

All three images rebuild byte for byte from one clean commit. Therefore:
- f34b8efd = standing + HV_IDLE_STATS;
- aba559e7 = standing + HV_IDLE_STATS + HV_DEEP_WFI + HV_DEEP_WFI_SELFCHECK.

The other three commits between 8e3f2749 and 57541fa9 (b5ebde4f HV_PMGR_PS_UNUSED/LEVER_PS_AUTO_ALL, 49b3cb07
HV_PSU_MASK cfg word, 90f2878f HV_AGX_REAL_OFF) are inert with the standing flags, since their output is the standing
image byte for byte.

## L1=0 / L1=1

- L1 is a knob of the bench runner (`l1run.sh`), not an image property. With L1=1 the runner adds:
  - the `HV: DEEPWFI` gate (l1stops.py gate);
  - the per-checkpoint l1stops checks (sc counters, the GSIV 887 IRQ progress, the TDR 4101 count);
  - the l1crit idle summary.
- With L1=0 those checks are skipped. The image and its deep-WFI behaviour are unchanged; deep WFI comes only from
  HV_DEEP_WFI in the image.
- Read from `.local/scratchpad-tools-backup/l1run.sh` lines 79 and 131-147. The EXP3060 copy `l1run-3060.sh`
  (dc359c42) was not located, so the knob semantics are R for that backup and I for the exact EXP3060 runner.

## Not verified

- The object-level diff was not needed, because the images are equal.
- The `.bin` images were not compared, only `.macho`. The bench runs the `.macho`.
- Promoting aba559e7 to standing would also carry HV_IDLE_STATS and HV_DEEP_WFI_SELFCHECK, the diagnostic flags.
  The l1prod build (HV_DEEP_WFI=1 only, 23e826a5…, m1n1-idle matrix) was never run on hardware. Choosing between them
  is a separate ruling.

## Addendum 2026-12-03: production-only candidate (Architect ruling: HV_DEEP_WFI=1 alone; diagnostics stay out)

- Rebuilt from the same clean worktree (57541fa9, dirty = 0), `run3.sh`, output in `result3.txt`. Only EXP3061-std was
  running (no measured step); built with -j4 and nice 19.
- Standing set + HV_DEEP_WFI=1 → 23e826a5c8bb6005abcfa3680268bce1c64cba5426cc4f8494ccc910e437bd40. This equals the
  existing `.local/experiments/m1n1-idle/artifact/m1n1-idle-l1prod.macho` (shasum of both files). Copy:
  `.local/experiments/m1n1-57541fa9-verify/artifact/m1n1-57541fa9-l1prod.macho`.
- Boot line, still present, R from `src/hv_idle.c` at 57541fa9 (idle_init):
  `HV: DEEPWFI v1 armed policy=xnu bound_us=.. exit_us=.. mode=3/2 eligible=P(cl1) cpus=.. cpu0=excluded(HV tick ..)
  retention=1 selfcheck=0`. It prints `DISABLED(no arch retention)` instead of `armed` when the core lacks
  architectural retention. The bench can gate on "HV: DEEPWFI v1 armed" and `selfcheck=0`.
- Periodic lines: with HV_DEEP_WFI the 10 s EXITS print still calls hv_idle_report (hv_exc.c:2002). It emits
  `HV: IDLE cpu=N cl=X deep=.. deep_us=.. skip=noret:..,elig:..,tick:..,dl:..` per CPU. Without IDLE_STATS there are
  no idle_us/bins/wake-source fields; without SELFCHECK there is no `sc=` field.
- What SELFCHECK detected, and what remains without it:
  - SELFCHECK snapshots about 100 retained system registers, the SP and a checksum of the SIMD save area around each
    deep WFI, and counts any change (sc=sys/mem/simd). It detects state loss across the power-losing WFI.
  - Compiled out, nothing detects such a loss; a loss would surface as a guest or HV fault.
  - Kept unconditionally, so the design protections stay:
    - the retention gate: `supports_arch_retention()`, otherwise DISABLED and no deep WFI;
    - explicit SIMD/FPCR/FPSR save and restore, plus x18-x30 around the WFI (`_deep_wfi_helper`);
    - deep WFI only on clusters the per-SoC table marks deep (P cluster), the HV tick CPU excluded, and the
      deadline/bound policy.
  - Evidence for dropping the detector: EXP3060 arm B full.log has 5120 `HV: IDLE` rows, all `sc=sys:0,mem:0,simd:0`
    (`grep -a -o 'sc=sys:...' | sort | uniq -c`), with deep WFI active over the 30-min soak.
  - Caveat (I): that is one boot on one machine. A rare loss would only be caught by its crash signature.
