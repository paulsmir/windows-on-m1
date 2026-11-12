# J313 audio — prepared BEFORE texts (not yet run)

These are drafts for `investigation/EXPERIMENTS.md`. Copy one only when the
run is actually scheduled: assign the next free EXP id, take the UTC time with
`date -u`, and fill every `<…>` from the real build (hashes from tool output,
never typed by hand). Hardware audio work is gated on the GPU result (within
5 % of macOS, announced by the architect session). All checkpoints are defined
in `DESIGN.md` section 6; the speakers cannot be energized by any of them.

Common to all: repository `public_windows`, branch `claude/driver-audio-63dee2`
(or its merge), root commit `<git rev-parse HEAD>`, m1n1 `<commit>`, Mu
`<commit>`, dirty-state diff hash `<git diff | shasum -a 256>`; recovery
artifact = the current working GPU profile (m1n1 + Mu from the manifest named
in `slc-enabled-m1n1` memory) with its SHA-256 from the manifest.

---

## EXP<next> AUDIO-A0 — read-only audio ADT/PMGR inventory

- UTC: `<date -u>`
- WHY THIS HYPOTHESIS: (1) every audio address/IRQ in `config/j313-audio.json`
  comes from the Asahi DT, not from this machine's ADT; (2) the repository has
  no live capture of `/arm-io/mca-switch`, `admac-sio`, `nco`, `i2c3`,
  `dart-sio`; (3) m1n1 sets MCA muxes only in `kboot_boot`, so the mux state
  on our path is unknown.
- Hypothesis: the live ADT matches the contract (bases, sizes, IRQs, NCO
  reference 900 MHz) and the audio power domains are off at proxy time.
- Single variable: none (read-only proxy session; no writes).
- Command: proxyclient script reading the listed ADT nodes, `/arm-io`
  `clock-frequencies`, the PMGR PS registers of `ps_audio_p`, `ps_mca0..5`,
  `ps_sio_adma`, `ps_sio_cpu`, `ps_i2c1`, `ps_i2c3`, and the `mca-switch`
  reg[2] mux words; output JSON to `.local/experiments/EXP<n>-audio-a0/`.
- Expected: exact equality with the contract; mux words recorded.
- Failure criterion: any mismatch → update the contract, no hardware writes.
- Recovery: none needed (read-only); machine stays at `Running proxy`.

## EXP<next> AUDIO-M0 — m1n1 holds speaker SDZ low at launch

- WHY THIS HYPOTHESIS: (1) both amps share SDZ = AP GPIO 181 (t8103-j313.dts);
  (2) the protection design requires a guard below Windows (DESIGN.md 4.2);
  (3) AppleInput already proves AP GPIO MMIO is reachable on the HV path.
- Hypothesis: driving pin 181 output-low at launch does not change any other
  guest behaviour.
- Single variable: m1n1 commit `<M3>` (adds the SDZ write; nothing else).
- Build: standard m1n1 build of the working GPU profile with only M3 added;
  artifact `<path>` SHA-256 `<hash>`, manifest `<profile>`.
- Expected: m1n1 log line with pin 181 value (data bit 0, output mode);
  Windows boots, SSH up, GPU perf gate unchanged (post-exp-gate.sh PASS).
- Failure: any boot/perf regression → recovery m1n1.
- Evidence: full.log, gate report, `.local/experiments/EXP<n>-audio-m0/`.

## EXP<next> AUDIO-A1 — m1n1 audio platform init (power, muxes, codec reset)

- WHY THIS HYPOTHESIS: (1) A0 recorded the domain and mux state; (2) MCA/NCO
  registers are inaccessible while `ps_audio_p` is off (Asahi powers it before
  any access); (3) CS42L83 needs nub GPIO 11 high before I2C works.
- Single variable: m1n1 commit `<M1+M2+M4>`.
- Expected: proxy reads after launch: mux words 5+min(i,4); NCO CTRL readable;
  I2C3 transaction to 0x48 returns DEVID 0x42 0xA8 0x3x.
- Failure: bus error/hang → recovery m1n1; record which domain failed.

## EXP<next> AUDIO-H0 — ACPI device only

- WHY THIS HYPOTHESIS: (1) the generated `AUDI` device compiles with iasl and
  matches the contract (tests); (2) its memory ranges do not overlap
  AppleInput's GPIO/SPI ranges; (3) no driver binds `APPL0006` yet.
- Single variable: Mu with `J313AppleAudio.asl.inc` included.
- Expected: `ACPI\APPL0006\0` present with Code 28; device set otherwise
  identical to the previous boot (diff of `pnputil /enum-devices`).
- Failure: resource conflict or boot change → previous Mu.

## EXP<next> AUDIO-H1 — AppleAudio installed, DMA broker closed

- WHY THIS HYPOTHESIS: (1) H0 passed; (2) the driver fails closed on any
  resource mismatch and cannot start DMA without the broker; (3) codec probe
  only reads DEVID and writes the init/mute plan.
- Single variable: driver package `<sha256 sys/inf/cat>`.
- Expected: device started, endpoint "Headphones" listed; opening a stream
  fails with STATUS_NOT_SUPPORTED; no bugcheck, no DART fault (IRQ 635 count 0).
- Failure: Code 10 → collect setupapi.dev.log + WPP; bugcheck → dump first;
  recovery `pnputil /disable-device "ACPI\APPL0006\0"` and delete the package.

## EXP<next> AUDIO-H2 — first sound on headphones

- WHY THIS HYPOTHESIS: (1) H1 passed; (2) m1n1 broker + routes `<M5+M6>`
  validated by host tests; (3) plans match the Asahi sequence (host tests).
- Single variable: m1n1 `<M5+M6>`; driver rebuilt only with
  `AA_DMA_BROKER_DEFINED` wired to that ABI `<sha256>`.
- Expected: 10 s 1 kHz tone at −20 dBFS audible on wired headphones at
  Windows volume 20 %; ADMAC interrupts ≈ 100/s; speakers silent (SDZ low).
- Failure: silence → read back MCA/NCO/ADMAC registers via SSH diag;
  noise → check slot width/pad; recovery as H1 + previous m1n1.
