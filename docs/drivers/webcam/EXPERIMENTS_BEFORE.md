# Camera — BEFORE texts of the first hardware experiments (not yet run)

Drafts only. IDs are assigned (`t2d-next`/ledger numbering) when a run is
scheduled after the GPU gate opens. Copy each block into
`investigation/EXPERIMENTS.md` as the BEFORE entry, fill the bracketed fields
(UTC stamp via `date -u`, commits, dirty-diff hashes, artifact SHA-256), and
append the AFTER entry with expected vs actual.

Common to all: bench = J313 under m1n1 HV, Windows guest with the current
working GPU/ANS profile (read the manifest, not the gitlink). Before asking the
operator for anything, check Windows SSH and the proxy/vUART endpoints
(AGENTS.md). Recovery artifacts: current Mu image and m1n1 as recorded in
`investigation/GPU_CURRENT_STATE.md`; no AppleIsp package installed.

---

## CAM-E0 — live ADT contract of the ISP (measurement only)

- WHAT: dump `/arm-io/isp`, `/arm-io/dart-isp` (all properties incl.
  `reg`, `interrupts`, `segment-ranges`, `filter-data-instance-0`,
  `clock-gates`, `power-gates`, compatible `dart,t8020`) and `/chosen`
  firmware version from the live ADT at `Running proxy`, read-only; read PMGR
  `0x23b700350` and `0x23b700400` (read only). If `ps_isp_sys` is already on,
  also read the DAPF slots at dart-isp reg[5] to see whether iBoot left them
  programmed (U6).
- WHY THIS HYPOTHESIS: (1) every address in `config/j313-isp.json` comes from
  the Asahi t8103 DT and m1n1 traces, not from this machine; (2) the
  firmware segments are placed per boot by iBoot and must be measured;
  (3) `tests/fixtures` holds no ISP node.
- Hypothesis: ISP reg[0] `0x22a000000`, AIC 246; DART regs
  `0x22c0e8000/0f4000/0fc000`, AIC 251; two segment ranges outside guest RAM
  (`< 0x818000000`); firmware `V13_5`; `ps_rmx` actual = 0xf (display on),
  `ps_isp_sys` actual = 0 (ISP off).
- Single variable: none (no write, no Windows change).
- Expected checkpoint: values equal the config or a corrected config is
  committed before CAM-E1. Failure criterion: any segment inside guest RAM,
  or no `segment-ranges` (firmware not loaded by iBoot) → stop the camera
  line; ask the user.
- Evidence: `.local/experiments/<ID>/isp-adt.json`, PMGR words.
- Recovery: none needed.

## CAM-E1 — ACPI device and boot values (stage 0, no MMIO)

- WHAT: Mu image that includes `J313AppleIsp.asl.inc` and patches the seven
  sentinel fields of the `ICFG` buffer from the ADT; AppleIsp package built
  with `-Stage 0`.
- WHY THIS HYPOTHESIS: (1) the ASL compiles with iasl and the sentinel patch
  is proven offline (`tests/test_apple_isp_contract.py`); (2) stage 0 only
  parses resources and evaluates ACPI integers; (3) CAM-E0 provided the
  measured values to compare with.
- Hypothesis: `ACPI\APPL0004` enumerates; AppleIsp starts (problem code 0);
  the driver log/ETW shows the decoded `ICFG` equal to CAM-E0, the SoC table
  found and every SoC register covered by a `_CRS` window; no ISP MMIO is
  mapped (`AISP_STAGE=0`).
- Single variable: the Mu image (the stage-0 package cannot touch hardware).
- Artifacts: Mu `[path, SHA-256]`, AppleIsp stage0 `.sys/.inf/.cat`
  `[SHA-256]` from `build-offline.ps1 -Stage 0`; recovery Mu `[path, SHA]`.
- Failure criteria: Code 10 with `STATUS_DEVICE_CONFIGURATION_ERROR`
  (unpatched sentinel or resource mismatch) → Mu patch defect; boot change in
  any other device → revert Mu immediately.
- Evidence: `pnputil /enum-devices /instanceid "ACPI\APPL0004\0" /properties`,
  setupapi.dev.log excerpt, driver trace.
- Recovery: previous Mu image; `pnputil /remove-device` + `/delete-driver`.

## CAM-E2 — firmware boots and answers (stage 1, polling)

- WHAT: AppleIsp `-Stage 1` in the CAM-E1 guest: StartDevice checks `PSTA`,
  powers the ISP domains, programs the DART, maps the iBoot segments, runs
  the three-stage handshake, parses the channel table and shuts down.
- WHY THIS HYPOTHESIS: (1) the handshake is the m1n1 sequence that streams on
  t8103 (proxyclient `isp_base.py`), reproduced byte-for-byte in the host
  test with a firmware simulator; (2) CAM-E0/E1 confirmed addresses and
  segments; (3) no interrupt is needed (polling, like m1n1).
- Hypothesis: revision `0xb0090`; coprocessor reaches WFI after reset;
  GPIO7 = `0x8042006` after the run with GPIO0 = 7; GPIO7 = `0x8042006` after
  the boot-args kick; channel table inside the IPC region with
  TERMINAL/IO/DEBUG/BUF_H2T/BUF_T2H/SHAREDMALLOC/IO_T2H; GPIO3 cleared;
  command processor starts (5 commands acknowledged); CONFIG_GET reports one
  channel; CH_INFO_GET reports sensor `0x248` (serial: read yes/no and length only); the
  SUSPEND handshake answers on GPIO0; shutdown leaves `ps_isp_set*` = 0;
  **camera LED stays off the whole time** (no CH_START is ever sent).
- Single variable: the AppleIsp package (stage 0 → stage 1).
- Failure criteria: `AISP_E_TIMEOUT` in a handshake stage or a command
  timeout (U3 heap top on 13.5, U6 DAPF → next run CAM-E2a), DART fault (U6),
  guest hang/SError (power/parent domain), **LED on** (U7: privacy finding,
  stop line).
- Evidence: driver receipt (phase, stage-1 report, table, error), ETW,
  photo of the LED by the operator only if the guest stays reachable.
- Recovery: package removal from the same guest; on hang guest watchdog +
  normal recovery; no Mu/m1n1 change in this run.

## CAM-E2a — DAPF on the Windows path (only if CAM-E2 fails at the DART)

- WHAT: m1n1 calls `dapf_init("/arm-io/dart-isp", 5)` on the Windows launch
  path (as `kboot_boot` does for Linux); same AppleIsp stage-1 package.
- WHY THIS HYPOTHESIS: (1) the Asahi driver never programs the DAPF and works
  only because m1n1 does it before Linux; (2) the HV path has no `dapf`
  reference; (3) CAM-E2 failed with DART faults or a silent firmware.
- Single variable: m1n1 artifact. Recovery: known-good m1n1.

## CAM-E3 — ISP interrupt route (m1n1)

- WHAT: m1n1 registers routes AIC 246 → vINTID 246 and AIC 251 → vINTID 251
  (level) for the Windows launch; AppleIsp stage 1 with the ISR connected
  counting ISP interrupts during the handshake.
- WHY THIS HYPOTHESIS: (1) `hv_vgic.c` unmasks an AIC line only for a
  registered route; (2) CAM-E2 showed the firmware answers (doorbell replies
  exist to interrupt on).
- Hypothesis: ISR count > 0 during boot, DART line silent, no other route
  changes.
- Single variable: m1n1 artifact.
- Recovery: known-good m1n1 from `GPU_CURRENT_STATE.md`.

## CAM-E4 — one format streams (stage 2)

- WHAT: AppleIsp `-Stage 2`; a capture client (Windows Camera app or a
  minimal Media Foundation capture tool) opens the camera for 60 s.
- WHY THIS HYPOTHESIS: (1) CAM-E2/E3 proved boot and interrupts; (2) the
  stream sequence and buffer layout are the m1n1 ones validated by its live
  frame viewer; (3) KS descriptors were checked against SDK 26100 headers.
- Hypothesis: NV12 1280×720, ≥ 25 fps over 60 s, LED on iff streaming,
  LED off and ISP domains off after close; a second open in the same session
  boots the firmware again and streams (U5).
- Single variable: package stage 1 → 2.
- Failure criteria: frames with the LED off (privacy stop), no frames
  (buffer exchange, U12), bugcheck.
- Recovery: package removal.
