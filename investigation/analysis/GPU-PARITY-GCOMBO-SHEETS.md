# G-COMBO-1 / G-COMBO-2: GPU on the Wi-Fi-profile pair (run sheets, offline, 2026-11-18)

Class D (measurement). One boot, two parts. Experiment ids are assigned by the bench owner at launch; one id per
part. Source basis: GPU-PARITY-GAP-20261118.md section 6.

## Common

Boot pair: m1n1 fab4356f (integration/all-flags-v2 a62d2ae4, bench flags + WIFI_PCIE_LINK,
APCIE_BAR_FAULT_FIXUP, IRQ_STAT, IRQ_PACE, APCIE_ECAM_FN_SET) + Mu MUCPCWIFI001 fd94b781. BEFORE states the image
sha256, the make line and the launcher environment next to the GPU pair's (BENCH-M1N1.json), and any difference
other than the Wi-Fi items is a second variable that stops the launch.

GPU package = the accepted package: pkg/next 04fe217c26f705efd8a0028cbf2a37556351af4e, build of EXP2481
(Version 30.0.2481.0), accepted by EXP2480 (QueryAdapterInfo B1) and EXP2481 (integration gate incl. perf gate
PASS). SHA-256 of the files in `.local/experiments/EXP2481-benchint` (first 12 digits equal the EXP2481 ledger
line):

| file | sha256 |
|---|---|
| AppleAgxRenderAdmission.sys | e20e622ffb395252cca1da1ace7f91e3db8fc6c4ae2e4d0ba03b565445cca402 |
| AppleAgxRenderAdmission.inf | 51c368df403cbac880327146e28cdf8c2bb7879a33a043334929249ed4e52ff8 |
| appleagxrenderadmission.cat | 5dce69bca33ef59b893f712a6549c944d8570fb43eb6118e2ecb5177d3dcbbfe |
| AppleAgxRenderAdmissionUmdArm64.dll | 84ddf5407971304b61c82d0880791ff3424b78cc4bfae0f7a1ab6e65f64f3081 |
| AppleAgxRenderAdmissionUmdX64.dll | bc9650d52ed7cef7e3358326726d76e5c75bd5e539b4c7e026f54a14e7b24d9b |
| AppleAgxRenderAdmissionUmd32.dll | 438112ce1d4c72a74481592c500eb7f58e07e9815dfd307e8f90655490422b70 |
| AppleAgxRenderAdmissionUmd.dll | 0fa2de2bcc1e508612db32be24373c55940ffb513ff7e7d750dae7c68b9aa511 |
| AppleAgxOpenGL32.dll | 9a5e037df9b22bf0cd30332bdddd4b5816fd518b49760e1f7848835040cecf48 |

Note: that directory's manifest.json was rewritten by a later look (EXP2484) and names another m1n1 hash; the
binaries are the EXP2481 ones by the ledger hashes. The bench owner re-verifies all eight before install.

Package handling (AGENTS.md as amended 2026-11-18, commit be0a56d6d on this branch): the package is installed
hash-verified for the experiment. It stays installed afterwards only if G-COMBO-1 passes; then the bench profile
record gains one line, so that "accepted" stays a fact:
`accepted_gpu_package: {source 04fe217c2, version 30.0.2481.0, sys e20e622f..., accepted_by [EXP2480, EXP2481],
valid_on_pairs [6a9c2435+d9fe3a34, fab4356f+fd94b781 by <this id>], installed_utc, verified_by_hash_utc}`.
If G-COMBO-1 fails or is invalid, the package is removed as before (exact devnode/package removal, staged
state checked) and the guest returns to the GPU-visible recovery state. Every later sheet keeps the two steps
explicit: candidate installed over the accepted package; rollback returns to the accepted package with hashes
verified. Wi-Fi driver, Bluetooth and keyboard packages are not touched.

Stop conditions (both parts): any bugcheck, TDR or reset receipt; suite below 119/0; an `IRQ STORM` or
`IRQ PACED` line (the Wi-Fi gate's own failure rule); `HV: APCIE BAR fault` counter moving during a GPU run;
function-set line not "mask 0x03 learned" (then no PnP action at all and the part is not started); quiet-guest
gate not reached in 15 minutes; Wi-Fi profile missing on the current interface GUID (part 2 waits for Pavel, the
key is never touched). Steam launch for CS: as in every gate (ask-before rule of the bench applies).

Recovery: evidence first (umd logs, receipts, full.log slice, Wi-Fi counters), then the Wi-Fi profile's own
recovery pair (f22f2186 + fd94b781) as the bench uses it today; package left or removed by the rule above.

Bench time: boot + install + suite 15 min, part 1 22 min, part 2 25 min, recovery 10 = about 75 minutes.

## Amendments applied at the bench (2026-11-18, architect) and after EXP2719

- The declared variable is the launch contract of the standing profile as a whole, including `--host-request`
  and `WOM1_HV_SERROR_INJECT=1`, not only the two image hashes.
- Radio state of part 1 is "Wi-Fi associated and idle, Bluetooth persistent tier 3 scanning LE" (not
  "not associated").
- Precondition: the device-key switch diff against the accepted run (EXP2481) is empty before the driver starts
  (EXP2717 failed closed at start stage 1 because the four switches were absent - a staging defect).
- The package stays experiment-local until G-COMBO-1 reads EQUAL AND a recovery drill has passed; the
  bench-profile record line is written only then.
- Order inside the gate matters (EXP2719): GravityMark after the Counter-Strike gate lost the device twice on a
  Windows low-memory refusal of the driver's pool (note `gpu-exp2719-device-removed.md` in the shared folder).
  The part-1 order is therefore: settled-boot memory census -> GM d -> HD PERF r2/r3 -> CS gate -> HD PERF once
  after CS, with the seven-point census and `Wom1M2PoolDemand` after every GM run; the gate value is taken from
  the runs BEFORE CS, and the run after CS is reported separately. A GM run that ends with ReserveFailures
  above 0 is INVALID for the gate and is a memory finding, not a performance number.
- EXP2719 so far: start OK (stage 12), CS EQUAL (+1.04 %), GravityMark not measured.

## G-COMBO-1: the perf gate on the Wi-Fi-profile pair, radios present and idle

Hypothesis: with Wi-Fi and Bluetooth devices started but idle (not associated, no scan requested, no Bluetooth
link), the GPU numbers on the Wi-Fi-profile pair equal the GPU pair's within the gate tolerance.
Single variable against perf-baseline.json: the boot pair.

WHY THIS HYPOTHESIS:
1. The m1n1 diff between the pairs leaves GPU brokering, scanout, performance-state handling, the DRAM rule, the
   system cache and stage-2 RAM mappings byte-identical; what is added on shared paths is a counter increment per
   interrupt, a flag check per level EOI and one console line per 10 s (section 6).
2. Mu differs by an MCFG entry and one PCI SSDT; the AGX admission SSDT and _CPC are identical.
3. The same class of change (an added idle device: keyboard backlight, EXP2454/2459) showed no GPU cost on a
   repeat boot.

Steps: verify validity lines of the boot (CPPC capacity scale 418..1439, system cache enabled, guest-surface
register line, function set mask 0x03 learned) -> install the accepted package, hashes verified -> suite ->
standard `post-exp-gate.sh` (GM HD PERF w/r2/r3, CS warm + r2 + r3 against perf-baseline.json) -> GM FULL pair
f0a/f0b with `-times` -> Wi-Fi/Bluetooth device state and IRQSTAT lines before and after.

Expected, with the reason:
- GM gate value (worst fps by presents of r2/r3) 46.8..47.5 against 47.007; fps by frames 52.0..54.1;
  CS warm r2/r3 51.1..52.8 against 51.991; FULL 8256..8424. These are the ranges of EXP2380..EXP2481 on the GPU
  pair; source gives no reason for a shift.
- IRQSTAT: vINTID 695 count 0 or near 0 while idle.

Finding rule: a gate value more than 2 % below baseline, or FULL below 8173 (the stop line of the two-plane
band), is a FINDING (not a failed experiment): the pair costs GPU performance. First reads then, from the same
evidence: frame-time autocorrelation at 10 s (IRQSTAT print), Wom1GpuPerf P6 share and temperature, CPPC lines
(P/E states against EXP2481's), IRQSTAT top lines. No second boot before those are read.
A value more than 2 % above baseline is also recorded as a finding (the baseline would then be pair-dependent).

Verdict words: EQUAL (all inside the ranges) / FINDING (as above) / INVALID (a validity line missing, cold runs
only, guest not quiet).

## G-COMBO-2: the same gate with the radios working (same boot, after part 1)

Hypothesis: Wi-Fi associated and carrying 50 echo requests per second, with a scan every 2 minutes and the
Bluetooth mouse link if it is up, costs less than 2 % in the GPU gate; and a full GPU load does not disturb the
Wi-Fi counters.
Single variable against part 1 of the same boot: radio activity.

WHY THIS HYPOTHESIS:
1. The radio's host cost is interrupt and DPC work for about 100 packets per second plus a scan burst; the CS
   benchmark is one CPU-bound thread on a machine with seven other cores, GravityMark is GPU-bound and
   insensitive to CPU placement (EXP2459/2460).
2. The Wi-Fi INTx is the only paced route; GPU interrupt lines are not paced, and the pacing check costs a lookup.
3. The opposite direction is the less certain one: a scan takes the radio off channel while the GPU load keeps
   CPUs and the hypervisor busy; the peer-authorization fix (0.1.63.0, EXP2700/2701) is recent. This part is as
   much a Wi-Fi regression check as a GPU one.

Steps: connect on the saved profile (wlanctl; unattended connect is allowed, the key is never touched) -> start
the bound ping load at 50/s and the 2-minute scan key -> Bluetooth mouse link state recorded (used if up, not
paired by the script) -> wait one scan cycle -> `post-exp-gate.sh` again with arm tags of its own (GM PERF
w/r2/r3, CS warm + r2 + r3) -> one GM FULL arm -> stop load, read Wi-Fi counters.

Reads on the Wi-Fi side for the whole part and separately for the GM and CS windows: echo loss and latency
(median, p99, longest gap), stall episodes, AUTHO count, scan verdict per scan, IRQSTAT v695 rate, STORM/PACED
lines (must be none), BAR fault counter.

Expected, with the reason:
- GPU: GM and CS within 1 % of part 1 (below the per-boot spread); v695 at a few hundred interrupts per second.
- Wi-Fi: echo loss and the latency tail the same as in the soak without GPU load, except during scans
  (off-channel dwell), where the soak's own figure is the reference; no stall episode, AUTHO unchanged.

Finding rule: GPU gate value more than 2 % below part 1 = FINDING "radio activity costs frames" (then the
per-window IRQSTAT rate and the CS core's DPC time are the first reads). Wi-Fi: any stall episode, a failed scan
verdict, an AUTHO change, or echo loss above the soak's reference inside a GM/CS window = FINDING "GPU load
disturbs Wi-Fi"; the part continues to its end unless a stop condition fires.

Verdict words per direction: NO EFFECT / FINDING / INVALID (not associated for the whole window, load not
running, part 1 invalid).

## Order with DRAMFAST-1

Independent. DRAMFAST-1 runs on the GPU pair (its reference numbers are that pair's); G-COMBO runs on the
Wi-Fi-profile pair. If G-COMBO-1 reads EQUAL first, later GPU experiments including DRAMFAST-1 may run on the
Wi-Fi-profile pair with the accepted package already installed; until then they stay on the GPU pair.
