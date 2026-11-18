# Audio — preregistered run sheets (rev 18s: R1 step 0 mic state with a headset, step 7 random-data copy, step 8 tool v3 start_starvations; rev 18r: R1 steps 5 (one continuous stream), 6 (bench probe rate argument), 7 (CS benchmark + 2 GiB copy loop, no new executable); 0.1.12.12 commit map; rev 18q: R1 acceptance = tool verdict, staleFull diagnostic, live-receipt confounder, install by sys hash; rev 18p: R1 stutter acceptance = tool verdict pass AND staleFull 0 (architect 2026-11-18); rev 18o: R1 stale rule = staleFull, live receipts, 0.1.12.11; 0.1.12.10 = headphone reference EXP2748; rev 18n: AUDIO-H2-P 0.1.12.10 residue position tonight; AUDIO-R1 moves to 0.1.12.10 with stutter + cold-plug steps; rev 18m: 0.1.12.7 render/capture/jack proven EXP2743-2745; AUDIO-R1 unattended regression on 0.1.12.9; rev 18l: H2-S 0.1.12.8 two runs after EXP2742; rev 18k: H1s-3 PASS EXP2726 - attended H1+H2 on 0.1.12.5, headset only; rev 18j: H1s-2 PASS EXP2705; H1s-3 = 0.1.12.5 unattended, then attended H1+H2; rev 18i: H1s-2 on audplat-fnset 3ed910f0 accepted; rev 18h: H1s-2 = 0.1.12.4 with the I2C controller enable; rev 18g: H1d = 0.1.12.3 D0 receipts after H1s EXP2686 Code 10; rev 18f: H1s unattended start-only with 0.1.12.2; rev 18e: H1 = 0.1.12.1 behind the add-path gate; rev 18d, 2026-11-17; A0 rev 5 PASS EXP2655, M0 v2 PASS EXP2656 on the Wi-Fi profile's v2 base; A1 bb91412e FAILED EXP2668 at launch-contract checkpoint 2, A1 e0b245a2 NOT yet run)

Copy a sheet into `investigation/EXPERIMENTS.md` only when it is actually scheduled: next free EXP
id, `date -u`, the hashes below re-checked from the files. Each sheet changes exactly one variable
against the sheet before it. No sheet can energize the speakers: SDZ (AP GPIO 181) is driven low by
m1n1 from M0 on, and the driver has no speaker code.

**Base (rev 18): the Wi-Fi profile's bench pair**, EXP2648 and EXP2651:
- m1n1 **f22f2186** = integration/all-flags-v2 dd12d3d0, untagged, bench flags +
  APCIE_BAR_FAULT_FIXUP + IRQ_STAT + IRQ_PACE (`m1n1-integration/pace2`);
- Mu MUCPCWIFI001 **fd94b781**;
- guest with AppleBcmWlan 0.1.53.0 installed.

v2 fixed the Wi-Fi restart wedge (BAR fault) and the interrupt storm. The audio commits are carried
onto v2 unchanged: integration/all-flags-v2 acd87ec0. Every audio file there is byte-identical to
audio/int-gsiv963 db876da9. The audio builds are 0ee428cc, from the m1n1 line's `tonight` build
(acd87ec0 changes only a test).

Rev 17's base was INT-0a (dcf1b9b8 v1 flags-off + fd94b781); M0 PASSed on it (EXP2625).
**Bench results on the v2 base (architect, 2026-11-17):**
- **EXP2655 (A0 rev 5, 812894dad):** A0_MISMATCHES 0.
- **EXP2656 (M0 v2 f911bd8e):** the bench rebuilt 0ee428cc itself (u-bench = f22f2186, u-audsdz =
  f911bd8e, both bit for bit). Results:
  - the expected line, word 0x00076a02 -> 0x00076a02;
  - PnP 82, Wi-Fi gate OK;
  - 0 PACED / 0 STORM;
  - IRQSTAT v960 24463 at boot, then ~2.3k per window, v857 0.85-1.7k, v695 207; no v963/v964,
    as expected for M0;
  - clean restart.

Next: A1 -> H0 -> H1 -> H2 with Pavel, audio last in the evening order.
**Recovery for every sheet:** the Wi-Fi profile pair (f22f2186 + fd94b781). With AppleAudio
installed, first `pnputil /disable-device "ACPI\APPL0006\0"`, then
`pnputil /delete-driver <oemNN.inf> /uninstall`.
**Never boot MUAUD004 with AppleAudio installed on an m1n1 other than A1 e0b245a2 or 3ed910f0** (audplat-fnset: the same A1 commits on the reviewed ECAM function-set filter revision): the
driver's first I2C or DART access would hit unpowered MMIO.
**Operator card for the evening:** `OPERATOR-CARD.md`. **H1/H2 self-check against the built
driver:** `H1H2-SELFCHECK.md`.
Evening order on the bench: Wi-Fi connect -> Bluetooth mouse -> camera -> audio last.

**Bench gate in every audio boot (M0 v2, A1, H0, and every step in the H0 boot):**
- No `HV: IRQ PACED` line and no `HV: IRQ STORM` line. Either one fails the step, with recovery
  as the step says.
- Every `HV: IRQSTAT dt_ms=... other=... v<id>=<n> ...` line goes into the report. The line comes
  every 10 s, lists the 8 busiest vINTIDs, and counts per window.

Expected audio rows, from the driver as built (41038e54):

| vINTID (AIC) | Source | Expected count per 10 s window |
|---|---|---|
| v964 (630, I2C3) | codec I2C controller | **0 in every step.** AppleAudio creates no interrupt object for it: it polls I2C and writes the controller's interrupt mask to 0 at every D0 entry (i2c.c:27). The vINTID stays disabled in the guest. At most one stray count from boot state; any rate = defect. |
| v963 (626, ADMAC) | audio DMA, both directions on one line | **0 with no stream** (M0, A1, H0, H1, H3 standby, M1). DESC_DONE is enabled only for a running channel. |
| v963 | while a stream runs | one interrupt per completed ACX packet per running direction: rate = 48000 / frames per packet. The packet size is ACX's (`AaEvtAllocateRtPackets`, 2 packets), not fixed by the driver. Hypothesis: the shared-mode engine period of 10 ms gives ~100/s per direction, so **H2 ~1000 per full 10 s window** (a 10 s tone spans two windows: the two counts sum to ~1000), **M2 the same, M3 ~2000** (render + capture). The measured value is the H2 answer to the period. |

Storm recognition: a v963 rate above ~10x the expected value (> 2000/s), or any v964 count that
grows, is a storm-class defect even below the 20000/s STORM line. The likely cause is a level
cause the ISR does not acknowledge: AdAck clears only DESC_DONE|ERR on our two channels.
Record IRQSTAT, AdmacErrTx/Rx and ModelState, then follow the step's failure path.

Pacing: the audio routes stay **not paced** (pace = false). The legitimate worst case is 96 kHz
with 1 ms packets in both directions, ~2000/s. That is 5x below the pace trigger
(1000 per 100 ms), so pacing would never act on correct audio. It would only cap a storm and turn
it into deferred unmasks, which audio cannot use: samples would be lost silently. Opt in later,
as defence in depth, only after H2 has measured the real rate. That is a separate one-variable
m1n1 change (a pace = true row for 626/630), not tonight.

| # | Sheet | The one variable (vs the previous sheet) | Boots | Pavel at the machine |
|---|---|---|---|---|
| 1 | AUDIO-M0 v2 (**PASS, EXP2656**) | m1n1 f22f2186 -> M0 `u-audsdz` f911bd8e (+ APPLE_AUDIO_SDZ_GUARD) | 1 | no |
| 2 | AUDIO-A0 rev 5 (**PASS, EXP2655**: A0_MISMATCHES 0, receipt 1db48f31…) | none (read-only proxy script) | 0 (at `Running proxy`) | no |
| 3 | AUDIO-A1 | m1n1 M0 f911bd8e -> A1 `u-audplat` e0b245a2 (+ APPLE_AUDIO_PLATFORM; no audio stage-2 map; routes 626->963, 630->964; SoC watchdog around the plan; reset hook SDZ only) | 1 | yes: present for a hang (self-recovering; card) |
| 4 | AUDIO-H0 | Mu fd94b781 -> MUAUD004 d9be25cb (+ Device AUDI) | 1 | yes (present) |
| 5 | AUDIO-H1 | install AppleAudio 0.1.11.0 (41038e54), live, no stream | 0 | yes: plug, then unplug headphones |
| 6 | AUDIO-H2 | play one 10 s tone | 0 | yes: listening (hearing precondition) |
| 7 | AUDIO-H3 | one Modern Standby enter/exit with the tone stream closed | 0 | yes: wake the machine |
| 8 | AUDIO-M1 | swap plain headphones for a 4-pole headset | 0 | yes |
| 9 | AUDIO-M2 | record 10 s from "Headset Microphone" | 0 | yes: silent 5 s, then speak 5 s |
| 10 | AUDIO-M3 | record while the tone plays | 0 | yes: listening |

Artifacts (this worktree, `.local/handoff/night-20261117/`; every hash is from tool output):

| Role | File | SHA-256 | Provenance |
|---|---|---|---|
| **m1n1 M0 v2 (tonight)** | `drv-audio-m1n1-v2-0ee428cc/m1n1-int-0ee428cc-untagged-u-audsdz.macho` | f911bd8e25b3a76f956b71fdd5df955bd0202e5c99931b0b504a06b4805ad6a4 | integration/all-flags-v2 0ee428cc, untagged as f22f2186: f22f2186's exact flags + APPLE_AUDIO_SDZ_GUARD=1. The same procedure reproduces f22f2186 (u-bench) and 55bc0f71 (u-off) bit for bit. Object diff vs u-bench: + hv_apple_audio.o, hv.o and hv_psci.o differ (the hooks) |
| **m1n1 A1 v2 (tonight, after EXP2668)** | `drv-audio-m1n1-v2nomap-17603938/m1n1-int-17603938-untagged-u-audplat.macho` | e0b245a2e110bec46f9bde539b31f2a97f98f62b2a0d416a358d6330627ffb28 | branch audio/a1-v2-nomap 17603938 = integration/all-flags-v2 acd87ec0 + 398b8001 (launch-contract stage-2 budget test, RED on bb91412e's source) + 17603938 (the plan installs no stage-2 map; plan 16 -> 10 actions). Same build run reproduces f22f2186 and M0 f911bd8e bit for bit; object diff vs bb91412e: only hv_apple_audio.o (no hv_map_hw reference). verify-audio-on-v2.sh VERIFY_AUDIO_V2 PASS. BUILD-INFO.txt beside it |
| m1n1 A1 v2 bb91412e (FAILED EXP2668: its six audio stage-2 maps overflowed the 64-slot launch-contract record at checkpoint 2) | `drv-audio-m1n1-v2-0ee428cc/m1n1-int-0ee428cc-untagged-u-audplat.macho` | bb91412eb0601ed4b65f27d7c534d5283252255f4ec55a131231f3ea12d1eee1 | the same + APPLE_AUDIO_PLATFORM=1. Object diff vs u-bench: also hv_irq_routes.o and hv_apcie_ecam.o, both from the route-table capacity +2 (HV_IRQ_ROUTE_OWNER_AUDIO, printed in the ecam INTx log line). Audio routes are not paced: the only hv_irq_route_set_pace caller is the PCIe INTx registration. Checks: `verify-audio-on-v2.sh` VERIFY_AUDIO_V2 PASS. Reset hook 0x34 bytes = one read-modify-write of pin 181's word (+0x2d4, &~0x6f, &#124;0x2), no call, in both builds; watchdog armed/disarmed strings in A1 only; every f22f2186 symbol present, only audio symbols added. Host: the three audio tests PASS on acd87ec0; full suite 118/122 (the other four: three host-clang -Werror compile errors in files dd12d3d0..acd87ec0 does not touch, and the IRQ_PACE contract test, which PASSes in the git tree but fails in an export because it uses git grep) |
| m1n1 M0 (v1, ran EXP2625) | `drv-audio-m1n1-power-fe840915/m1n1-audio-fe840915-audiosdz.macho` | 8db52c0896d391438dc58893991f21ee9f0b98f3ee9c841b7b7dcf37179faa46 | branch audio/int-gsiv963 fe840915 = integration 628318e7 + GSIV move (f3c052b3, 28b6ab09) + ADT pin proof (aec2c700) + independent-review fixes (bbf7506b test, fe840915): the plan drives SDZ 181 only if the live ADT's `/arm-io/i2c1/audio-tas5770L-spkr-l` `function-reset` names GPIO 181 on the controller with /arm-io/gpio's phandle (else no action, failure 5); the write clears PERIPH [6:5] with MODE/DATA and the log prints the pin word before and after; integration build procedure + bench flags (AGX_LOCAL_RESERVE_V2 IOMFB_FULL_OWNER AGX_BROKER_LOCK_SPLIT AGX_SCANOUT_TWO_LAYERS CPPC_CAPACITY_SCALE WIFI_PCIE_LINK = 1) + APPLE_AUDIO_SDZ_GUARD=1 |
| m1n1 A1 (v1, not run; source of the v2 audio files) | `drv-audio-m1n1-sdzhook-db876da9/m1n1-audio-db876da9-audioplat.macho` | 35e654ff0504069d7983711a456ddd52cb74ce098c2dbe77b2e9e2c8332174ad | audio/int-gsiv963 db876da9 = 6c19e6be (SoC watchdog armed 10 s before the executed plan, disabled after it; no /arm-io/wdt -> SDZ only, failure 9) + 54f179ce (RED contract test) + db876da9: the PSCI reset/off hook writes only the SDZ pin word (no audio DART access; it runs under RST-1's 3 s arm). Plus all of fe840915's A1 facts. The db876da9 audiosdz (62baf618) equals M0 8db52c08 except the two version-tag copies (14 bytes); 8db52c08 stays the M0 that ran |
| m1n1 flags-off proof | `.../m1n1-audio-fe840915-off-untagged.macho` | 55bc0f7123cb20ab5ac4838d362224259ad5a88f2fe5f8d1caabc69102506e82 | = integration flags-off untagged, bit for bit (dcf1b9b8 is the same source, tagged) |
| Mu H0 | `drv-audio-mu-muaud004/J313_EFI-muaud004.fd` | d9be25cbbaa811ad6af00f3794a7053980de58c3e1d08aaef8914782e17f4e3f | APFS clone of MUCPCWIFI-verify (the tree that rebuilds fd94b781) + the audio include/define; integration docker command with KBD + WIFI_PCIE flags. DSDT vs MUCPCWIFI001: + Device (AUDI) only (3 disassembly header lines); Wi-Fi PCI1 and AGX SSDTs byte-identical; DSDT aml eef14438 |
| AppleAudio | `drv-audio-pkg-41038e54/` | sys 87952cf45afc6fb0482b5892dc8aea08c7e41667341eeeac0ca8adc875352410, inf d9ef3d82caa7143f9cb544bf66b0b8d72d0759b5913afe636f49dad6beea489d, cat 7a545d026b9fb1b4cdcc98c40cd30ff4e81d6b5f12c84ba529da824c4b08d5c9; tar 259e253af8517884af9b1abd4e26944ba03091c36cd199ed060276968da7201a | 0.1.11.0, commit 41038e54: device model + GSIV 963/964 machine table + H3 receipts; /W4 /WX 0 warnings; Inf2Cat 10_NI_ARM64 0/0; signed 35F48BAE |

**NOT to be staged:**
- Integration v1 audio builds on the current bench (the Wi-Fi profile is v2): A1 35e654ff and M0
  62baf618 (db876da9), and M0 8db52c08 (fe840915; it stays the M0 that PASSed EXP2625 on INT-0a).
- The tagged v2 builds (t-audsdz 547d1ba0, t-audplat ae23d7d9) pass the same checks. They are not
  the staging pair: the bench m1n1 f22f2186 is untagged, so only the untagged pair differs from it
  by the audio flags alone.
- m1n1 6c19e6be A1 5af53daf: superseded by db876da9 (its reset hook still turned the audio DART
  stream off).
- m1n1 fe840915 A1 c46cdc0f: superseded by 6c19e6be (no reset path for a stall in the plan).
- m1n1 audio/int-gsiv963 aec2c700 builds (M0 f6906d70, A1 9b705c0a): superseded by fe840915
  (independent review: A1 accesses after a failed power action, SDZ dropped on an A1 refusal,
  PERIPH bits kept, DART stream and AIC numbers not proven at run time).
- m1n1 audio/int-gsiv963 28b6ab09 builds (M0 9603622a, A1 7acbf57f): superseded by aec2c700 (pins
  were constants without the ADT proof).
- MUAUD001, MUAUD002 and MUAUD003. MUAUD003 is correct but based on MUCPC001, so it is not one
  variable against INT-0a.
- m1n1 audio/platform-init M0 bb538bf3, A1 0f58acd4 and the 3075a163 builds (GSIV 889; hooks in
  always-linked code).
- integration audioplat cedae6c0 (889 routes).
- AppleAudio 0.1.10.0 and earlier.

Each superseded directory carries a NOT-TO-STAGE.txt.

Interrupt numbers everywhere: audio uses GSIV/vINTID **963** (ADMAC, AIC 626) and **964** (codec
I2C3, AIC 630), both level. AGX keeps **887** (mailbox) and **889** (scanout) unchanged.

---

## AUDIO-A0 rev 5 — read-only proof of every constant M0/A1 write
- WHY THIS HYPOTHESIS:
  - (1) M0/A1 write without looking: the SDZ pin, the codec reset pin, six MMIO ranges, the mux
    block, two AIC routes and four nodes' power gates;
  - (2) rev 1 only recorded the GPIO controllers, passed nodes without an interrupts list, and
    imported m1n1.setup (a PMU NVMEM write); rev 2 compared the DART only against the dart-sio
    phandle (the live ADMAC names the mapper, 145) and its collect() would have raised
    KeyError on `dt["/"]` and compared `/device-tree/...` paths; **EXP2620 ran rev 2 and it died
    there** (tool error, no verdict); rev 3 also misread the live 8-byte I2C `reg` (adt.py
    decodes `<addr, 0x9c4>` as one Int64ul), found by the rev 4 dry run through the real adt.py
    and confirmed on the bench by **EXP2622 (rev 3: A0_MISMATCHES 4, all four from the I2C
    address)**; rev 5 decodes the reg by its cell layout (16 bytes = 4 cells; bus #size-cells 3
    -> one address cell; cells [addr, 0x9c4, 0, 0]) and records raw reg and cells per child;
  - (3) the offline J313 ADT dump (EXP2417) already shows `function-reset` = GPIO 181 on the left
    amp (none on the right) and nub GPIO 11 on the codec. A0 confirms this on the machine that
    will run M0.
- Hypothesis: the live ADT matches every compared constant; `A0_MISMATCHES 0`.
- Variable: none. Exact command, machine at `Running proxy`, from the worktree root
  (`.claude/worktrees/driver-audio-63dee2`), with the bench proxy environment (it has `construct`;
  system python3 does not). The proxyclient is the integration 628318e7 tree, the same source as the
  bench m1n1 dcf1b9b8; the --out directory is created; no m1n1.setup, census-style connection:

  ```
  M1N1DEVICE=/dev/cu.usbmodem<SERIAL>41 /Volumes/pwdev/public_windows/proxyenv/bin/python3 tools/audio_a0_inventory.py --proxyclient .local/m1n1-wt-audio-platform/proxyclient --machine j313 --out .local/experiments/EXP<n>-audio-a0/a0.json
  ```
- Dry run before handing it back (done, 2026-11-17): the same command with
  `--offline-adt <recorded ADT blob>` goes through the real proxyclient adt.py and
  proxyutils.LazyADT with no machine access: EXP2417 `adt-WBT000c-E.bin` -> `A0_MISMATCHES 0`,
  `A0_DONE`; EXP2426 `adt-WBT000d-L.bin` -> `A0_MISMATCHES 0`, `A0_DONE`.
- Compared, each a mismatch when missing:
  - target-type J313;
  - the six MMIO ranges;
  - mca-switch reg[2] (the mux block);
  - AIC 626 in admac-sio and AIC 630 in i2c3 interrupts;
  - clock gates of mca-switch, admac-sio, dart-sio, i2c3, all resolved to PMGR devices;
  - NCO reference;
  - SDZ: the union of AP-GPIO function pins over both amp nodes = {181}, on /arm-io/gpio, inside
    its range;
  - codec reset: the codec node's nub-GPIO pins = {11};
  - DART stream: admac-sio `iommu-parent` names exactly one mapper child of dart-sio, its reg is
    [2], and no other node names that mapper (J313 dump: mapper-admac 145 reg [2]; sio -> 143,
    aes -> 144);
  - audio-DART users only ADMAC/SIO.

  The receipt records every amp/codec function property, interrupt and gate PS value.
- Expected: `A0_MISMATCHES 0`, `A0_RECEIPT <path> sha256 <h>`, `A0_DONE`.
- Failure: any mismatch -> no M0. Fix the contract, regenerate, rebuild m1n1/Mu, and re-run A0.
- Host tests: tests/test_audio_a0_inventory.py (17): the EXP2622 receipt reproduces its four
  mismatches; the live-shaped tree (reg exactly as adt.py hands it over) fails on rev 3
  (07b5456de) and passes on rev 5; the --offline-adt run of the tool's entry point over the
  recorded EXP2417 blob through the real adt.py checks the decoded cells. A fixture with every property missing or
  wrong fails; the rules pass on the values extracted from the live J313 ADT; collect() runs on an
  adt.py-shaped tree behind a LazyADT with a proxy that can only read (rev 2's collect() fails
  there with KeyError ''); no audio tool imports m1n1.setup.

## AUDIO-M0 — m1n1 holds the speaker SDZ line low
- WHY: (1) both amps share SDZ = AP GPIO 181 (DT); (2) the protection design needs a guard below
  Windows (DESIGN.md 4.2); (3) M0 is inert otherwise: one plan action. Host test; the macho equals
  the integration audiosdz build except for the version tag.
- Precondition (v2 re-run): A0 rev 4 PASS EXP2624 (the constants M0 writes) and M0 PASS EXP2625 on
  v1. A0 rev 5 changes only the tool's I2C reg decode; it runs before A1.
- Variable: m1n1 f22f2186 -> f911bd8e (APPLE_AUDIO_SDZ_GUARD=1). Mu fd94b781; AppleBcmWlan
  0.1.53.0 stays installed; no audio package. (v1: dcf1b9b8 -> 8db52c08, EXP2625 PASS, word
  0x00076a02 -> 0x00076a02.)
- Expected:
  - full.log `HV: audio platform flags=1 actions=1 failed_mask=0x0 skipped_mask=0x0 refused=0 SDZ(pin 181) word 0x<before>->0x<after>`
    with after = (before & ~0x6f) | 0x2: output mode, data 0, PERIPH [6:5] = 0 (GPIO function),
    the other bits as before. The word is the register read back, not the pad; a different
    after-word (e.g. LOCK bit 21 set and the write ignored) is a failure;
  - Windows, SSH, input, GPU, and the Wi-Fi profile gate as in EXP2648 (FIXUP/IRQ_STAT/pace
    lines in normal operation as there; PACED/STORM = gate fail);
  - IRQSTAT rows as in EXP2648 (M0 adds no route); v963/v964 do not exist in M0;
  - post-exp-gate PASS.
- Refusal (safe, no pin written): `HV: audio platform disabled (flags=1 failure=5 sdz_fn=<valid>:<phandle>/<pin> ...)`
  means the live ADT's left-amp function-reset is missing or names another controller or pin. Record it; no M0 retry until A0
  explains it.
- Failure: the line is missing or different, the boot changes, or perf drops > 2 % -> recovery (Wi-Fi profile pair).

## AUDIO-A1 — m1n1 audio platform init
- WHY: (1) A0 confirmed the nodes; (2) the audio blocks need their power domains before any access;
  (3) the MCA muxes are set only on the Linux kboot path today.
- Variable: m1n1 M0 f911bd8e -> A1 e0b245a2 (+ APPLE_AUDIO_PLATFORM=1, which also compiles the watchdog guard; both untagged). Mu fd94b781; no audio package. Precondition: M0 v2 PASS; A0 rev 5 at the proxy stop before the A1 launch, read by the architect. Pavel present (`OPERATOR-CARD.md`).
- Expected, in this order in full.log:
  - `HV: audio platform watchdog armed 10s (ticks=240000000) ctl=0x<c> count=<a>-><b>` (ctl and
    count are evidence only: CTL is expected to read 0x4 and the count to grow by about 240 per
    10 us, but no source on hand documents the readback);
  - `CLK: MCA clock registers @ 0x23b0400d4 (0x18)`, `CLK: Initialized 6 MCA clock muxes`;
  - `WDT registers @ 0x...`, `WDT disabled` (wdt_disable), then
    `HV: audio platform watchdog disarmed ctl=0x<c>` (expected 0x0);
  - `HV: audio platform flags=3 actions=10 failed_mask=0x0 skipped_mask=0x0 refused=0 SDZ(pin 181) word 0x00076a02->0x00076a02`
    (EXP2625's word; otherwise judge by the M0 word rule). Plan index = failed_mask / skipped_mask bit, with the power action it
  depends on:

  | bit | action | needs power bit |
  |---|---|---|
  | 0 | SDZ low | - (AP GPIO, always on) |
  | 1-4 | power mca-switch, admac-sio, dart-sio, i2c3 | - |
  | 5 | MCA muxes (mca-switch reg[2]) | 1 |
  | 6 | audio DART stream 2 off | 3 |
  | 7 | codec reset release (nub GPIO, always on) | - |
  | 8 | route 626->963 | 2 |
  | 9 | route 630->964 | 4 |

  - `LAUNCH_CONTRACT checkpoint=2 sequence=3 captured` and `checkpoint=3 sequence=4 captured`;
    contract.bin checkpoint 2: 61 mappings (as M0 EXP2656) and 15 IRQ routes (M0's 13 + 626->963,
    630->964). The audio blocks reach the guest through the launcher's /arm-io passthrough
    (`PT[200000000:235200000]` and `PT[235204000:23b7001c0] -> HW:HW`), not through an audio map.

  Boot otherwise as in M0; the AGX scanout (889) is unaffected. Audio routes 626/630 are level
  with pace = false (IRQ_PACE is a per-route opt-in, PCIe INTx only). Bench gate: no PACED or
  STORM line; v963 and v964 absent from IRQSTAT or 0 (no guest driver yet).
- Failure (every case: record the line, no H0):
  - `HV: audio platform refused (failure=N ...) -> SDZ only`, then `flags=3 actions=1 ... refused=N`:
    an A1 fact differs from the live ADT (2 nub-gpio block, 3 MMIO range, 6 codec reset pin,
    7 DART stream, 8 AIC line). SDZ is still held low; nothing else was written;
  - a power bit 1-4 set: that domain did not come up. Its dependents carry both a failed_mask and
    a skipped_mask bit and were not touched (no access to an unpowered block) -> recovery, record
    which domain;
  - bit 6 without skipped bit 6: the audio DART was locked at entry or the TLB invalidate timed
    out. m1n1 leaves a locked DART exactly as found and the plan continues; that is the correct
    behaviour (locking is the boot firmware's decision, the later actions do not use the DART,
    and AppleAudio's dart.c refuses the device on CONFIG.LOCK). The series stops before H0: no
    DMA model for a locked DART;
  - bit 14/15 = route registration refused (capacity or vINTID) -> recovery, record;
  - any other bit -> recovery, record (A1 continues after an action failure; it is a diagnostic
    step, and only the plan validation stops everything);
  - `refused=9` (`no /arm-io/wdt`): no watchdog to bound the plan, SDZ only -> FAIL, record;
  - the armed line, then silence: a stall inside the plan. The SoC watchdog resets the machine
    10 s after the armed line (the same SoC watchdog reset m1n1's reboot() uses: start.S
    `bl wdt_reboot; b .`, no CPU needed after the arm). The bench sees full.log end without the
    disarmed line, the launcher's serial read fail as the USB device disappears (about 10 s after
    the armed line), and stage-1 m1n1 answer at `Running proxy` again (EXP2423-2425: a SoC
    watchdog reset returns to the proxy in 17-20 s from the reset command, about 10 s from the
    reset itself, with no operator and with the host reader stopped). Expected proxy answer
    about 20 s after the armed line. Then: FAIL, record the last printed line (it names the
    action that stalled only indirectly: the plan prints nothing per action), AT_PROXY recovery to
    M0 f911bd8e or the Wi-Fi profile pair; no A1 retry until the stalled block is identified;
  - no proxy within 60 s after the USB loss: the SoC reset itself did not complete (as in EXP2420
    before RST-1) -> Pavel: power button held until off (~10 s), then one short press (card);
    the bench recovers at the proxy.
- Reset/off (the boot's ordered restart, a guest bugcheck reset, SYSTEM_OFF): the audio hook
  writes only the SDZ pin word, under RST-1's 3 s SoC watchdog arm (hv_exc.c hv_handle_smc arms it
  for 0x84000008/09 before dispatching; the only guest entry to the hook). No audio DART access.
  The m1n1 PSCI log lines are unchanged.

## AUDIO-H0 — ACPI device only
- WHY: (1) MUAUD004 differs from MUCPCWIFI001 only by Device AUDI (iasl diff), so Wi-Fi, AGX and
  SMC nodes are unchanged; (2) the AUDI interrupts are the registry GSIVs 963/964 (contract test
  against the registry); (3) no driver binds APPL0006 yet.
- Variable: Mu fd94b781 -> d9be25cb. m1n1 A1 e0b245a2; no audio package.
- Expected:
  - `ACPI\APPL0006\0` present with Code 28;
  - its resources list IRQs 963 and 964, level;
  - AGX0 resources still list 889;
  - PnP snapshot = A1's + exactly this one devnode (diff method of EXP2613);
  - bench gate: no PACED or STORM line; v963 and v964 0 (Code 28, nothing connects them);
  - Wi-Fi profile gate as in EXP2648.
- Failure: a resource conflict, any other PnP change or a boot change -> recovery (Wi-Fi profile
  pair).

## AUDIO-H2-P — browser stutter fix, residue position, 0.1.12.10 (rev 18n, 2026-11-18, attended, headset only)
- Analysis: `STUTTER_ANALYSIS_0.1.12.7.md` (4fc6cea12). Package **0.1.12.10** `drv-audio-pkg-b399395f`
  (audio/h2-stream b399395f0; claude/driver-audio-63dee2 807e643c1): sys
  c12e22a216c8b0c51d57f28e2d26af304061b6f5ef911493703c982010404680, inf
  8f5b054be3c1c22c249a8c8c237ab23da6b849d6b10d449b0183ac241a7a5fda, cat
  f346b68bb1f35c4212e22d4dd786a81d41c422de5d67d5a0163a53e86dafcd05; decoder 8a5ded5d...; signer 35F48BAE, FileVersion 0.1.12.10.
- **One behaviour change:** EvtAcxStreamGetPresentationPosition (render and capture) reports the ADMAC residue
  position (Linux admac_cyclic_read_residue: ring/residue/ring/residue race rule, undrained reports), QPC at the
  read, instead of whole DMA chunks (26.67 ms) with a DPC-time QPC. ATOMIC CONTRACT: none. Rides along with no
  default effect: completion QPC from the ISR (also used by the event-driven packet notification), PosRcptTx/Rx,
  the Rx codec snapshot, ForceJackPlugged (default 0).
- **Assumption that differs from Linux:** 2 descriptors in flight (Linux up to 4). The range check is
  [completed x chunk, (completed + 2) x chunk]; a failing assumption shows as PosRcpt `rejRange` > 0 / `disabled` 1
  with the residue/ring samples, and the stream then plays exactly as 0.1.12.7 (chunk-step fallback).
- WHY THIS HYPOTHESIS: (1) EXP2743-2745 + tonight's browser run: steady v963 37.5/s, admacErrors 0, CPU 10 %, yet
  intermittent stutter heard; (2) MS ACX timer-driven text: the position must update more than once per pass, more
  granular = fewer glitches - ours moves in 1280-frame steps, 5 of 8 engine wakes see no progress; (3) the SoundPlayer
  tone (deep MME buffer) played clean, a low-latency browser client did not.
- Run (bench, Pavel listens): install 0.1.12.10 (same steps as 0.1.12.7, headset plugged); optional baseline first if
  `wasapi-glitch.exe` exists: on 0.1.12.7 `wasapi-glitch.exe --mode chrome --seconds 60` (nobody wears the headset), then
  the same on 0.1.12.10. Then the same YouTube video, 2 x 2 min, Pavel's verdict per minute.
- Expected (pass): PosRcptTx paths mostly `res`, rejRange/rejBack 0, disabled 0; zeroAdvance ~0 while playing,
  maxStepFrames about one engine period (~480, not 1280); samples show the residue counting down within a chunk;
  perSec 37-38; staleChunks 0; Pavel: no stutter in either window; the tool (if run): discontinuities 0.
- Fail and what it means: `disabled` 1 or rejRange > 0 -> residue semantics/ring assumption wrong (samples say how),
  sound as 0.1.12.7; paths `res` with zeroAdvance ~0 but stutter still heard -> the position was not the cause:
  next suspects (b) stale fetch (staleChunks) and (d) the browser pipeline (tool on a second client).
- Stop at once: bugcheck, hang, any HV DART/SError/PACED/STORM line, v963 > 2000/s. Recovery: 0.1.12.7
  `drv-audio-pkg-26e83fcc` (proven EXP2743).

## AUDIO-R1 — unattended stream regression with a forced jack (rev 18n; package 0.1.12.10 `drv-audio-pkg-b399395f`)
- Scope: everything here needs nobody at the machine. What is proven once and what is not: `STATUS_0.1.12.7.md`.
- Boot 3ed910f0 + MUAUD004; gate (one run per boot); install 0.1.12.10; then
  `reg add "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\APPL0006\0\Device Parameters" /v ForceJackPlugged /t REG_DWORD /d 1 /f` and restart the
  device (`pnputil /restart-device "ACPI\APPL0006\0"`, or Disable-/Enable-PnpDevice) - the switch is read at PrepareHardware.
- **Hearing:** the jack stays EMPTY for R1 (the forced state sends real audio to whatever is plugged). If a headset is
  left plugged, it lies on the desk and nobody wears it. Speakers: SDZ held, no speaker path.
- Receipts before/after every step: `d0-receipt-decode.ps1` (StreamRcptTx/Rx, PosRcptTx/Rx, JackRcpt), ModelEvents,
  IRQSTAT v963/v964. Every stream step also passes: PosRcpt rejRange 0, rejBack 0, disabled 0. **Package provenance (rev 18r):** 0.1.12.11 = audio/h2-stream 9aaeb9166, source tar `audio-9aaeb916.tar`
  (sha256 6866a0c6605c9c96..., = `git archive 9aaeb9166 drivers/audio Directory.Build.props`) in its hand-off folder.
  0.1.12.12 = 9aaeb9166 + 8f7783f2f (= reviewed 56b4768c1, role definitions) + 016be5cfa (= cb8b79706, _CRS
  tolerance) + 70f8db52a (= e9260a101, sdz_guard role; conflict resolution: tests and the A0 test skip synthetic
  roles) + a5bcd24f3 (new: INF/RC version 0.1.12.12 only), branch audio/b2pre-tolerant.
  **Stale rule (rev 18o,
  after EXP2748):** `staleFull` (0.1.12.11 PosRcpt v2: all 16 probes equal to the previous lap, non-zero, not one
  constant) is DIAGNOSTIC in steps 3, 5 and 8 (never fails a step alone; see step 8); it is blind on silence (an
  exactly-zero probe never counts) and on the 1 kHz `audio_tone.ps1` tone whenever the tone's start phase in the
  endpoint stream is a multiple of 8 frames: zeros fall every 24 frames, chunk starts (1280 frames) and the probe step
  (80 frames) are both = 8 mod 24, so then 5-6 of the 16 probes land on exact zeros in every chunk; at any other phase
  no probe hits an exact zero (the engine's placement phase is unverified); the v1 `stale chunks/probes` count is informational only - under the residue
  position it measures the engine's rewrite boundary inside a chunk (EXP2748: 3578 of 37985 chunks, ~2 probes each,
  nothing heard, tool 0 events). Live receipts: 0.1.12.11 publishes StreamRcpt/PosRcpt every second while a stream
  runs (`livePublishes`), so long steps (5) are read during the run. **Declared confounder (review F5):** these are
  SYSTEM-hive writes every second during playback that 0.1.12.10 does not make; if the tool fails on 0.1.12.11, the next
  run is the same step on 0.1.12.10 (reference + fallback), not a driver change. In a later version (not 0.1.12.12) the
  live publication goes behind a registry switch, default off, with its own sheet line. Install by sys SHA-256 only
  (`drivers/audio/windows/PACKAGES.json`). Package for R1: 0.1.12.11 `drv-audio-pkg-9aaeb916`
  (sys 79366f2f2a2873731270c6914d3c90637f197debc85ba85bf2b17e1d6425015a); reference for headphones: 0.1.12.10 (EXP2748).
- Steps and acceptance (each its own pass/fail):
  | # | Step | Pass |
  |---|---|---|
  | 0 | start | D0STEP 499; JackRcpt forcedPlugged 1; Headphones DeviceState 0x1; Microphone 0x8 with the jack EMPTY (0x1 when a headset is plugged: the mic jack is never forced, real detection) |
  | 1 | WASAPI exclusive event, 48 kHz / 32 / 24, 10 ms, zeros, 2 s | ALLOC 2 / 3840 / chunk 3840; every step 0; v963 ~100-112/s; admacErrors 0 |
  | 2 | WASAPI exclusive timer, same format, zeros, 2 s | ALLOC 1 / 4096 / 2048, mdlBytes 4096, flags 0x3; every step 0; v963 ~187/s |
  | 3 | shared engine, `audio_tone.ps1` 10 s | ALLOC 1 / 20480 / 10240; PREPARE/RUN 0; v963 ~37.5/s; AUDIO_H2_PLAYED ~10 |
  | 4 | step 2 repeated 20 x back to back | CREATE and CLEANUP +20 each; no step status != 0; admacErrors 0 |
  | 5 | shared engine 30 min: **one continuous shared-mode stream** (architect 2026-11-19; a loop of short restarts is informative only, not this step), e.g. one 30-min WAV / one client stream, read live through the 1 s receipts | v963 = 37.5/s x 1800 s within 1 %; one RUN, no PAUSE/restart in StreamRcpt; admacErrors 0; no HV line; device OK |
  | 6 | exclusive timer at 44.1 kHz / 32 / 24 (odd frame count: whole buffer twice); the bench's own WASAPI probe with its new rate argument - none of the audio line's tools does exclusive mode at a chosen rate (`audio_tone.ps1` is fixed 48 kHz shared, `wasapi-glitch` uses the shared mix format) | ALLOC 1, chunk = packet size; every step 0; v963 = 44100 / frames-per-chunk per s |
  | 7 | step 1 and 3 under load, **no new executable** (architect 2026-11-19): the Counter-Strike benchmark run (CPU/GPU) and a copy loop of a 1 GiB file of RANDOM data on the guest disk (storage; a file made by `fsutil file createnew` has zero valid data length and is no load - EXP2756: 2392 "2 GiB" copies in 70 s), both running during the 60 s glitch-tool window | as 1 and 3; tool verdict pass; admacErrors 0 |
  | 8 | stutter: `wasapi-glitch-v2.exe --mode chrome --seconds 60 --device Headphones`, then `--mode deep` (v2 a8f3de58; first guest run also reports loopback_devpos_jitter / backsteps) | **tool v3 (`wasapi-glitch-v3.exe` 7ddcccd1..., rev 18s):** a padding-0 at the FIRST wake after Start is `start_starvations` (the tool queues a full buffer before Start as IAudioClient::Start asks; the engine taking the whole pre-roll into its first pass is not a client starvation - EXP2754/EXP2756 t = 0.0 ms) and is not in the verdict; `starvations` counts later wakes only. **acceptance = the tool verdict (rev 18q, architect 2026-11-18, replaces the "both" rule):** tool "pass" (both modes) with PosRcptTx `staleFull` 0 = PASS; tool "pass" with `staleFull` > 0 = INCONCLUSIVE until explained (staleFull also fires on an engine stall of 27-53 ms that played correctly - review F4); tool "fail" = FAIL whatever the counter says. Diagnostics: zeroAdvance <= 1 % of running queries, maxStepFrames <= 960, chunkWhileRunning 0 |
- **R1-J cold plug (attended, needs Pavel once, outside R1 proper):** headset in the jack BEFORE the device starts
  (plug, then `pnputil /restart-device "ACPI\APPL0006\0"` with ForceJackPlugged 0): pass = Headphones and Microphone
  DeviceState 0x1 within 2 s of D0STEP 499, JackRcpt changes 1, atPlug 0x0c (a value held at 0x04/0x08 = start path
  reads before the tip sense settles: fix = settle wait / re-read, not a decode change). Never tested so far (every
  earlier run plugged after the start; EXP2747 started with an empty jack, raw 0x08 = TS_UNPLUG only = transition).
- Capture is NOT covered by the forced jack (the mic jack is never forced): capture regression needs the headset
  plugged (it may stay plugged on the desk); then R1-C = WASAPI shared capture 10 s: ALLOC 1 / 20480, every step 0,
  Rx codec snapshot (ADC_CTL 0x00, ADC_VOLUME 0x00 expected = Linux defaults, HS_BIAS on), admacErrors 0.
- Stop at once: bugcheck, hang, any HV DART/SError/PACED/STORM line, v963 > 2000/s, or v963 counting with no stream.
- After: ForceJackPlugged 0 (a reinstall also resets it), remove the package (H1s section 4). Rule: MUAUD004 +
  AppleAudio only on e0b245a2 or 3ed910f0.
- The attended session after R1 is a listening check only (plug, unplug, tone, click question).

## AUDIO-H2-S — stream start with the headset held plugged, 0.1.12.8 (rev 18l, 2026-11-18)
- **Outcome (EXP2743):** run 1 (0.1.12.7 behaviour) passed; run 2 was not needed. DiagRtCached was removed (2c7b9b2fc).
- Boot 3ed910f0 + MUAUD004, headset plugged on the desk (nobody wears it), Windows volume 50 %. Package **0.1.12.8**
  `drv-audio-pkg-30af9a1f` (audio/h2-stream 30af9a1ff = 0.1.12.7 26e83fcc4 + DiagRtCached): sys
  5330e0ab87c3c728ff89efaff4a5c66c86906b76b3016ad9dffca611ebaf1361, inf 3e58cc48ab316fa296f7bb203abe23fbc0d63a57fa6f61769728748d9257f2f7,
  cat 48373820d88a735f7cc0335f38c193b93dbba7bea0dbcb32cccdea66b6b0335c; decoder 34f4ccb5....
- Background: EXP2742 (0.1.12.6) - 2-packet exclusive event stream runs the whole hardware path (v963 223 / 2 s);
  every 1-packet stream (WASAPI exclusive timer-driven and the shared engine) stops after a successful ALLOC with
  0x800705AA before PREPARE. Hypothesis 1: the MDL length differed from the request (fixed by default in 0.1.12.7+).
  Hypothesis 2: non-cached memory (tested by the switch).
- **DiagRtCached** (device hardware key, REG_DWORD, written 0 at every install, read at each allocation): 1 = the
  1-packet buffer is allocated cached. **Diagnostic only, NOT a shipping configuration** (AUDI _CCA 0, no cache
  maintenance for the ADMAC): output may be wrong (noise / stale data); no hearing check with it set.
- **Run 1 (switch 0)**: A (exclusive event, 10 ms) - as EXP2742, mdlBytes 16384/16384, flags 0x1. B (exclusive timer) -
  ALLOC PacketCount 1 size 4096 chunk 2048, mdlBytes 4096/0, flags 0x3; hypothesis 1 true: Initialize 0, PREPARE/RUN/
  MCA_ARM/ADMAC_START/MCA_RUN/RAMP 0, v963 ~187/s. Tone (shared) - ALLOC 1 / 20480 / 10240, mdlBytes 20480/0, flags
  0x3; PREPARE/RUN 0, v963 ~37.5/s, AUDIO_H2_PLAYED ~10 s; Pavel listens only once RUN and v963 are seen (off the ear
  first, 50 %; codec at RUN: path up, unmuted, mixer -20 dB, PLL locked - EXP2742).
- **Run 2 (only if B and the tone still stop before PREPARE)**: `reg add "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\APPL0006\0\Device Parameters"
  /v DiagRtCached /t REG_DWORD /d 1 /f`; B and tone again: flags 0x6; hypothesis 2 true: Initialize 0, PREPARE/RUN 0,
  v963 at the rates above (audio content not judged). Then DiagRtCached 0.
- Neither: receipts + the audio service event log of that minute; no further change tonight.
- Next attended step (any outcome that runs): unplug as its own timed step with reads at +2/+5/+10 s (JackRcpt),
  then the listening check.

## AUDIO-H1s-3 — 0.1.12.5 start only, unattended (rev 18j)
- Boot, steps and removal exactly as H1s-2 (audplat-fnset 3ed910f0 + MUAUD004; gate first, one gate run per boot;
  Enable-PnpDevice only if disabled; install; wait 30 s; decoder; removal). Package **0.1.12.5**
  `drv-audio-pkg-51490df7` (audio/h1-i2c-err 51490df7 = 0.1.12.4 + I2C error handling as Linux + QPC wait timing):
  sys 18e5a75b8b23d0e8e88ce33df6e33bb567cf53cfa9bc0a892edc16fef3b5eee8, inf c0b2aeb868e844e5024bff6c1e344e469c4ae2960854a37c6e4e685be6117d17,
  cat 5653b01c2783e581194085ee699f16fadc1bf7ccf97cecb2643b4d5a9f07f8fa (FileVersion 0.1.12.5, signer 35F48BAE);
  addpath-gate.ps1 b0126eb3..., d0-receipt-decode.ps1 94c91f5a... (labels the trace field smsta_clear) in that directory.
- What changed against H1s-2 and what it shows: before every transfer the clear step (pasemi_smb_clear) - on the idle
  state seen in EXP2705 (SMSTA 0x00010106: MTE set, no reset bits) it must NOT reset; TOM is an error; waits are timed
  by the performance counter.
- **EXP2705 notes:** (1) transfers 1 (READ DEVID AB, the first read after the page write) and 10 (READ ASP_FRM_CFG
  0x1208 in the init plan) read 5196 / 3284 us while all others read 0: the 0.1.12.4 wait came from KeQueryInterruptTime,
  which advances only at clock interrupts, so a wait reads 0 or a whole tick step - not the transfer time. The
  transfers themselves were complete (XEN, status 0). 0.1.12.5 measures with QPC. (2) The capture endpoint is named
  "Microphone", not "Headset Microphone": the endpoint name follows the bridge pin's node type (KSNODETYPE_MICROPHONE
  -> "Microphone"; KSNODETYPE_HEADPHONES -> "Headphones", which is why render matched), while the INF interface
  FriendlyName names the device interface (HYP from both observations; MMDevices shows both). The sheets now expect
  "Microphone"; the INF is unchanged.
- **Expected** (as H1s-2): ADDSTEP 301 / 0; D0STEP 499 / 0; DEVID 0x0042a83a; CTL 0x0000090f, REV 6; 12 transfers to
  0x48, status 0, XEN set, every **smsta_clear 0x00010106-like with no reset** (MTE set, none of bits 6/19/21-25),
  **wait_us 100-1000** each (page write 2 bytes ~0.3 ms, register read ~0.4 ms at 100 kHz); reads 0x42/0xa8/0x3a then
  the init-plan values (EXP2705: 0xff, 0x00, 0x10); device started; ModelEvents [0] 1 [2] 1 [3] 1, no stream event;
  dart_on 0; endpoints Render "Headphones" 0x8, Capture "Microphone" 0x8; v963/v964 none; no HV line; no Wi-Fi trap.
- **Failure split:** a transfer with a reset (smsta_clear shows a reset bit or MTE clear) on an idle bus -> record;
  status 0xC0000185 (STUCK) -> XIP/JAM did not clear; 0xC0000186 with TOM -> the newly enforced error; otherwise as
  H1s-2. Any failure -> attended session stays on 0.1.12.4 (EXP2705) instead.

## AUDIO-H1+H2 — attended: plug window, then the first tone (rev 18j)
Package: **0.1.12.5** `drv-audio-pkg-51490df7`, sys 18e5a75b8b23d0e8e88ce33df6e33bb567cf53cfa9bc0a892edc16fef3b5eee8,
inf c0b2aeb868e844e5024bff6c1e344e469c4ae2960854a37c6e4e685be6117d17, cat 5653b01c2783e581194085ee699f16fadc1bf7ccf97cecb2643b4d5a9f07f8fa:
the package that passed H1s-3 (EXP2726: D0STEP 499, DEVID 0x0042a83a, 12 transfers clean, smsta_clear 0x00010106 without
reset, QPC waits 261-270 us writes / 356-358 us reads, endpoints present and unplugged). Boot m1n1 audplat-fnset
3ed910f0 + Mu MUAUD004. **Audio device: Pavel has only a 4-pole headset** - it is used for the plug window and for the
tone (the CTIA/OMTP type read in the plug window is an observation). Operator card: `OPERATOR-CARD.md`, section
"Session H1 + H2 (0.1.12.5)". Pavel's time: ~10 min of presence after the bench has the guest up (plug window ~1 min,
pause >= 2 min, tone window ~2 min, plus announcements); the boot itself needs nobody.
Boot as H1s-2/H1s-3; gate; install; the start checks of H1s-3 must pass before any operator action.

**HEARING-SAFETY PRECONDITION (from the code of both packages; abort if any check fails):**
- the mixer is at mute (0x3f = -63 dB) whenever no render stream runs: init writes it (AaHeadphoneMixerMute in
  AaHeadphoneProbe), render Pause returns to it first (headphone.c, "No other code writes the mixer");
- it leaves mute only in render Run, after ADMAC data reaches the codec, by a ramp from mute in 3 dB steps every
  2 ms (HwStart: `MixerRamp(Ctx, CS42L83_MIXER_MUTE_DB, HpTargetDb(Ctx), 3u, 2000u)`);
- the target is `AaHpTargetDb(VolumeDbX100 = -2000, hp_max_db = -20)` = min(user, ceiling) = **-20 dB** (driver.c
  sets -2000; apple_audio_machine.c AaHpTargetDb clamps to the machine ceiling -20 from config/j313-audio.json;
  nothing raises it - there is no ACX volume element);
- the tone tool writes 1 kHz at -20 dBFS (tools/audio/audio_tone.ps1 `0.1 * 32767`): -40 dBFS at the DAC before the
  Windows endpoint volume, which is set to 50 % beforehand;
- the speakers cannot sound: SDZ (AP GPIO 181) held low by m1n1, no speaker circuit in the driver;
- the operator holds the headset a few cm OFF the ear for the first second of the tone and does not wear it before
  the bench announces the tone (Windows sounds go to the active "Headphones" endpoint once plugged).

**Operator card (timing protocol):** the bench reads the clock with `date`, announces each T at least 2 minutes ahead
in local (Mac) time, sends the one-minute notice at T-60 s, and executes its own reads at the stated offsets. If the
bench slips, it announces a new T. Pavel's actions, in order:
| # | Time | Pavel does | Bench reads at |
|---|---|---|---|
| 1 | T1 | plug the 4-pole headset into the jack (do not wear it) | T1+2 s, T1+5 s, T1+10 s |
| 2 | T1+15 s | unplug it | T1+17 s, T1+20 s |
| 3 | T2 (>= T1+2 min) | plug the headset again and keep it in your hand, a few cm off the ear | T2+5 s |
| 4 | T2+60 s | listen: the tone starts at T2+60 s for ~10 s (hold off-ear for the first second) | IRQSTAT around the tone |
| 5 | T2+75 s | say: audible yes/no, level moderate yes/no, click at start/stop yes/no | - |
| 6 | T2+90 s | unplug | T2+92 s |

**Expected, plug window (M1 readings are observation only):**
- T1+2 s: Render "Headphones" DeviceState 0x1 (ACTIVE) - jack polarity correct (500 ms poll + debounce);
  0x8 at T1+5 s -> inverted tip sense: stop the session, record TSRS_PLUG_STATUS via D0 receipts;
- Device Parameters HsDetResult 0, HsMic 1, HsDetStatus & 3 = 0 (CTIA) or 1 (OMTP); Capture "Microphone" 0x1 if HsMic
  1 (observation: HsDetResult 0xC00000B5 or type 2/3 on a known headset -> M1 follow-up, not a stop);
- after the unplug: both 0x8, HsMic 0; no v963/v964, no stream event, dart_on 0 throughout.
**Expected, tone (H2):** before T2+60 s "Headphones" is ACTIVE and the default render device; `audio_tone.ps1`
(arm-task wrapper, interactive session) prints `AUDIO_H2_PLAYED ~10`; tone audible, moderate, no click; v963 about
100/s only while the tone plays (record the count and window), 0 before and after; v964 0; no PACED/STORM; ModelEvents
CREATE/PREPARE/RUN/PAUSE/RELEASE/CLEANUP each +1 for render; after it dart_on as the model leaves it (tables kept),
mixer_muted 1; `CleanupDeferred` 0 or 1 (IRQL answer); speakers silent.
**Failure classes:** as AUDIO-H2 (silence + PLAYED -> AdmacErrTx/RestoreFailTx; DART fault or SError -> recovery;
PLAY_FAILED -> stream status). A loud tone or any sound from the speakers: stop the tone (close the app), disable the
device, remove the package, record - no retry tonight.
**Removal and rule:** as H1s section 4; MUAUD004 + AppleAudio only on e0b245a2 or 3ed910f0.

## AUDIO-H1s-2 — start with the I2C controller enabled, unattended (rev 18h)
- Boot: m1n1 **audplat-fnset 3ed910f0** (= the A1 commits on the reviewed ECAM function-set filter revision; per the m1n1
  line it differs from e0b245a2 only in the two ECAM objects, and its flag-off sibling reproduces e0b245a2) + Mu MUAUD004,
  so the device start should no longer trap the Wi-Fi firmware (EXP2689); still record the Wi-Fi trap flags. Package **0.1.12.4** `drv-audio-pkg-9d879e5b` (audio/h1-pkg
  9d879e5b = 0.1.12.3 + CTL_EN for I2C REV >= 6 only): sys cf98caf844484ac69ada0b2fa1b48244a04fb087d8a408499c09e6078833c074,
  inf d670e863a0803c7b6be3da869c480d73e6b21009fcedff7044a05bc43e4ba708, cat 8a7168bd321a50a526c35add6b3c5817337b253cca63087239409b7c3b5d9e06
  (FileVersion 0.1.12.4, signer 35F48BAE); addpath-gate.ps1 b0126eb3..., d0-receipt-decode.ps1 211bb8a5... in the same directory.
- Why: EXP2691 I2C3 REV 6, CTL read back 0x10f after our 0x70f, first transfer no XEN after 104 ms. Linux
  i2c-pasemi-core.c pasemi_reset sets CTL_EN (BIT(11)) when REG_REV >= 6; 0.1.12.3 never did. Bits 10/9 (CTL_MRR/
  CTL_MTR, m1n1 i2c.c CLEAR_RX/CLEAR_TX) are self-clearing FIFO resets, so 0x10f = UJM + divider 15 held: the block
  was powered, clocked and writable; only EN was missing.
- Steps: (0) gate (one run per boot) -> GATE_PASS; (1) if `ACPI\APPL0006\0` is disabled: `Enable-PnpDevice -InstanceId
  'ACPI\APPL0006\0' -Confirm:$false` (pnputil /enable-device is not supported on the guest); (2) `pnputil /add-driver
  AppleAudio.inf /install`; (3) wait 30 s; `d0-receipt-decode.ps1`, device evidence, MMDevices, IRQSTAT, HV log, Wi-Fi
  trap flags (EXP2689: the audio start triggers a PCI re-probe that traps the Wi-Fi firmware until the HV fix; record,
  not an audio verdict); (4) remove as H1s section 4.
- **Expected:**
  - ADDSTEP 301 / 0; **D0STEP 499 / D0STATUS 0**; **DEVID 0x0042A83x** (AB 0x42, CD 0xA8, E 0x3x: Cs42l83DeviceId =
    AB<<12 | CD<<4 | E>>4 = CS42L83_CHIP_ID 0x42A83, x = revision); I2cRegsInit CTL reads 0x0000090f (EN + UJM + 15,
    the strobes self-clear; HYP from the 0x10f read-back), REV 6.
  - I2cTrace: transfer 0 WRITE 0x48 b0 0x00 len 2 (page 0x10), then READ 0x48 reg 0x01/0x02/0x03 len 1, each with
    smsta_after bit 27 (XEN) set and none of bits 21-25 / 6, wait well under 1 ms (3-4 bytes at 100 kHz ~0.3-0.4 ms),
    rx bit 8 clear (0x42, 0xa8, 0x3x). Then the init/mute/jack transfers (12 recorded).
  - Device started; ModelEvents PREPARE_HW 1, D0_ENTRY 1, POST_IRQ 1, no stream event; dart_on 0.
  - Endpoints Render "Headphones" and Capture "Microphone" (corrected in rev 18j, EXP2705) present, MMDevices DeviceState **0x8 UNPLUGGED** both.
  - IRQSTAT v963 0, v964 0 (v964 is not connected: polled I2C); no PACED/STORM, no DART/SError/HV line; no sound.
- **Failure split:**
  - 410 / 0xC00000B5 no XEN again: EN not effective (record CTL/REV) - stop the series, m1n1 read-only print next;
  - 410-412 / 0xC0000186 with MTN: NACK at 0x48 (codec reset/supply); with MTA/MTO/JAM: pins not in the I2C
    function (AP GPIO 72/73) - platform layer, not the driver;
  - 413 / 0xC0000182: DEVID read but not CS42L83 (record DEVID);
  - 420 / 421 / 422 / 423 with a status: that plan's write failed (init, mute, jack init, jack read) - record the
    transfer that failed;
  - D0STEP 499 but no endpoint: W17 refuted; any endpoint ACTIVE with nothing plugged: inverted tip sense ->
    disable + remove at once.
  - Stop at once (bugcheck, hang, HV line, v963/v964 > 0): as H1s.
- **First codec writes on hardware (no-DMA / no-analog argument for what now executes):**
  - Writes, all to address 0x48 only (machine table; each transfer's address is in I2cTrace): page selects; PWR_CTL1
    read-modify-write mask 0xfd -> 0xfc (global power on, every block powered down: ADC, mic, ASP in/out, HP, DAC);
    ASP_CLK_CFG and ASP_FRM_CFG format fields (no SCLK/LRCK runs: MCA is never configured without a stream); HP_CTL
    mute A+B; MIXER_CHA/CHB_VOL = 0x3f (mute); jack init (MISC_DET_CTL detect mode 0, MIC_DET_CTL1, HS_CLAMP_DISABLE,
    TSENSE_CTL TS_INV, TIPSENSE_CTL with ts_inv 1). Then the 500 ms jack poll: one read of TSRS_PLUG_STATUS. On a
    (real or misread) plug: headset detection = HSBIAS 2.7 V on the mic ring, HSDET auto, poll <= 500 ms, bias off
    when no mic.
  - DMA: none - DART, ADMAC and MCA are touched only by stream actions (section H1s 2); unchanged by 0.1.12.4.
  - Worst case of a wrong codec write: a read-modify-write lands a bit in the wrong codec register, e.g. powers the
    HP driver or DAC up. With no ASP clock and no data the DAC has nothing to play; the HP output could at most step
    its DC level (a click) on an empty jack: not audible with nothing plugged. HSBIAS on an empty mic ring: harmless.
    The codec keeps a wrong state until the next init (every D0Entry rewrites these registers) or a reset.
  - Speakers: their amplifiers are TAS5770 at 0x34 (I2C3) and 0x31 (I2C1), held in hardware shutdown by SDZ (AP GPIO
    181 low, m1n1, M0 EXP2656); the driver never addresses them (one constant codec address) and the speaker link
    (MCA ports 0/1) is never configured. A misaddressed write would reach a part held in shutdown.
  - Statement: nothing can be audible in this run. The one realistic wrong outcome is a codec register state that the
    next H1 run (with the operator) must re-read: the sheet for H1 starts with the D0 receipts.

## AUDIO-H1d — D0Entry diagnosis, unattended (rev 18g)
- Same boot and steps as H1s (e0b245a2 + MUAUD004; gate first, **one gate run per boot**), package **0.1.12.3**
  `drv-audio-pkg-4cdb0f47` (audio/h1-pkg 4cdb0f47 = 0.1.12.2 + D0 receipts only): sys
  2f1bce76cef70322852c733b23302acc2712f90db0573fb717274468edab53a0, inf d3ff46074b0397a8b403974ddc3f00262e81915900365454d742818c5a0024b7,
  cat 9ec5b46c347105c8ce3419e6150fd6d2c0e1320be775356fe8632ad612b9f5e8; gate script b0126eb3..., decoder
  `d0-receipt-decode.ps1` 211bb8a5... (both in the package directory). Run the decoder before removal.
- New hardware accesses vs 0.1.12.2: reads only - I2C3 CTL, SMSTA, IMASK, REV (0x28), XFSTA (0x0c) after AaI2cInit
  and one SMSTA read per transfer (Linux pasemi reads REV at probe too). No write added.
- EXP2686 decoded: ModelEvents PREPARE_HW 1, D0_ENTRY 1, POST_IRQ 0; ModelState res 1, res_wanted 1, hw_ok 1, power 1,
  **probed 1**, dart_tables 0, dart_on 0, mixer_muted 1, in_restore 1. D0_ENTRY is counted only after AaI2cInit
  returned success (device.c AaEvtD0Entry) and probed=1 means the PROBE action ran (apple_audio_dev_model.c
  AaModelDone): **the failure is inside AaHeadphoneProbe**. 0xC000009E is KMDF's: the initial-start power-up
  failure path sets STATUS_DEVICE_POWER_FAILURE (Windows-Driver-Frameworks pnpstatemachine.cpp
  PnpEventHardwareAvailablePowerPolicyFailed); the driver's own status is lost. AppleAudio never returns 0xC000009E.
- Expected readings per candidate. The first transfer is the page-select WRITE to 0x48 [0x00, 0x10], then READ 0x01.
  | Candidate | I2cRegsInit | first transfer | D0Step / D0Status |
  |---|---|---|---|
  | I2C3 block unpowered or unclocked | CTL != 0x0000070f (0 or all ones) | no XEN, wait ~100000 us | 410 / 0xC00000B5 |
  | controller disabled: REV >= 6 needs CTL_EN (Linux pasemi_reset sets it for rev >= 6; ours never) | CTL 0x70f, REV >= 6 | no XEN, ~100000 us | 410 / 0xC00000B5 |
  | SDA/SCL not in the I2C function (AP GPIO 72/73 periph 1 in Linux; nobody sets it here) | CTL 0x70f | MTA/MTO/JAM, or no XEN | 410 / 0xC0000186 or 0xC00000B5 |
  | no ACK at 0x48 (codec held in reset, unpowered, wrong address) | CTL 0x70f | XEN + MTN (bit 21), wait well under 100 ms | 410 / 0xC0000186 |
  | ACK but wrong DEVID | clean | clean; DevId not AB=0x42 CD=0xA8 E=0x3x | 413 / 0xC0000182 |
  | our transfer logic (RX empty after XEN) | clean | XEN, no error, rx bit 8 set | 410-412 / 0xC0000186 |
  | a later step | clean | clean, DevId 0x42a83x | 420-423 / that plan's status |
  | start succeeds | clean | clean | 499 / 0, device started |
- The single splitting observation: SMSTA at the end of the first transfer (XEN? and which error bit) together with
  its wait time; I2cRegsInit CTL/REV then separates "unpowered" from "disabled (CTL_EN)".
- Stop conditions, removal and the MUAUD004 rule: as H1s.

## AUDIO-H1s — start only, unattended (rev 18f)
- Boot m1n1 A1 **e0b245a2** + Mu MUAUD004 (H0 profile). Package **0.1.12.2** `drv-audio-pkg-0427dbd8` (audio/h1-pkg
  0427dbd8 = 0.1.12.1 f3ef251d + the INF Interfaces section only): sys a55e3e7def4a66071cc9b627ef4d2af07954492a28ecda101f128ef4a3db5f21,
  inf 4f80294171c4c6e6956f3f9e8b14c2553977716c17befe82043b2db98de3e8df, cat 58cc70dbe0e8b170fb7ce155467ca36344b81e6b1e8c89829c029d8d64bab252
  (signer 35F48BAE, FileVersion 0.1.12.2, infverif /w VALID). Gate script addpath-gate.ps1 8ac64d8a... (c6efa070e).
- Order: (0) `addpath-gate.ps1` on 0.1.12.2 with the real devnode disabled -> GATE_PASS, else stop;
  (1) `pnputil /add-driver AppleAudio.inf /install` (the install starts the device; `pnputil /enable-device` is
  "not supported on this OS product" on the guest, EXP2686; a disabled devnode: `Enable-PnpDevice -InstanceId
  'ACPI\APPL0006\0' -Confirm:$false`); (2) wait 30 s, read;
  (3) `pnputil /disable-device "ACPI\APPL0006\0"`, `pnputil /delete-driver <oemNN> /uninstall /force`; (4) back to the armed pair.
- **Why 0.1.12.2 (W17):** AcxCircuitInitAssignName (MS Learn): "The CircuitName string must match the INF string that
  identifies the audio interface"; the only ACX sample INF (AudioCodec.inf) has an Interfaces section. Without it
  (0.1.12.1) the device could start with no endpoint. 0.1.12.2 adds AUDIO/RENDER/REALTIME "Headphones" and
  AUDIO/CAPTURE/REALTIME "HeadsetMicrophone" (reference string = circuit name, test-pinned). Nothing else changed.

### 1. Hardware accesses from PrepareHardware to "started" (in order)
| # | Access | Block | Derived from | Ran on hardware before |
|---|---|---|---|---|
| 1 | ACPI evaluate AMID (IOCTL_ACPI_EVAL_METHOD on our devnode) | none (ACPI) | Mu ASL (MUAUD004) | no (H0 saw the devnode only) |
| 2 | `_CRS` ranges compared with the machine table, MmMapIoSpaceEx of each range (mapping, no access) | - | generated contract (A0 rev 5) | ranges proven by A0 EXP2667, H0 |
| 3 | AcxDeviceAddCircuit x2 (steps 300/301) | software | ACX sample | no |
| 4 | D0Entry AaI2cInit: I2C3 IMASK=0, CTL=divider(i2c ref, 100 kHz), SMSTA=0xffffffff | I2C3 0x23501c000 | Linux i2c-pasemi via DESIGN.md 2 | **no** (A1 only powered i2c3, EXP2672) |
| 5 | PROBE: 3 codec reads of the DEVID registers; mismatch -> D0Entry fails | CS42L83 on I2C3 | CS42L42/83 datasheet, cs42l42.c (DESIGN.md 2) | **no** |
| 6 | plan_init: modify PWR_CTL1 (global power on, every block powered down), ASP_CLK_CFG, ASP_FRM_CFG, HP_CTL mute A+B | codec | same | **no** |
| 7 | mixer mute: MIXER_CHA_VOL = MIXER_CHB_VOL = 0x3f (-63 dB / mute) | codec | same | **no** |
| 8 | jack init: MISC_DET_CTL, MIC_DET_CTL1, HS_CLAMP_DISABLE, TSENSE_CTL, TIPSENSE_CTL (ts_inv = 1, config/j313-audio.json) | codec | same | **no** |
| 9 | read TSRS_PLUG_STATUS; plugged -> headset type detection (HSBIAS 2.7 V on the mic ring, HSDET auto, poll <= 500 ms, bias off) | codec | same | **no** |
| 10 | KMDF connects the ADMAC interrupt (AIC 626 -> v963); I2C (630/v964) is not connected (polled) | GIC only | m1n1 A1 route | route yes (EXP2672), connect no |
| 11 | jack poll timer every 500 ms: one TSRS_PLUG_STATUS read (step 9 on a change) | codec | same | **no** |
No PMGR, clock, MCA, ADMAC or DART access on this path (PMGR/muxes/DART stream off/codec reset release are m1n1 A1, EXP2672 PASS).

### 2. No DMA and no analog output without a stream (source)
- DART_ENABLE only when a direction has allocated RT packets (apple_audio_dev_model.c bring-up block: `need_dart` from
  `pk_alloc`, set only by AA_ME_ALLOC = ACX EvtAcxStreamAllocateRtPackets of a created stream); MAP needs dart_on;
  FSM_START needs `pk_mapped && dart_on` and the FSM's START, which only ACX Run produces.
- MCA and ADMAC are written only by LinkAcquire/CaptureHwUp (FSM_PREPARE), HwStart (FSM_START), HwStop/LinkRelease/
  LinkDown (stop/unprepare) in headphone.c; all are model actions of a created stream. The ISR reads/acks ADMAC
  INTSTATUS of the two channels only (admac.c AdAck); no channel is enabled before HwStart.
- Analog: init powers every codec block down and mutes HP A+B; the mixer is at 0x3f and leaves mute only in render Run
  (headphone.c MixerRamp, DESIGN.md 2.3a), capped at hp_max_db -20 dB.
- Windows with nobody at the machine: an endpoint whose jack reports unplugged has DEVICE_STATE_UNPLUGGED and is not
  opened by the audio engine. **If tip sense is inverted** (reads plugged with nothing plugged): "Headphones" becomes
  active and may become the default device; a system sound can then open a render stream: DART on + map, MCA
  cluster TX config + clocks, codec playback config, ADMAC TX start, mixer ramp to <= -20 dB. The signal goes to the
  empty 3.5 mm jack only. The speaker amplifiers are on the separate speaker link (MCA ports 0/1, never configured:
  no speaker circuit) and held in hardware shutdown by m1n1's SDZ (pin 181 low, M0 EXP2656). Headset detection would
  put 2.7 V HSBIAS on the empty mic ring.
- **Worst case:** a short system sound rendered into the empty headphone jack, DMA running (v963 > 0, DART active).
  Nothing audible. That outcome is a FAIL of this sheet (inverted sense), not a hazard.

### 3. Expected
- `Services\AppleAudio\Parameters` **AddStep 301, AddStatus 0**; `ACPI\APPL0006\0` started (no problem code).
- Started implies the CS42L83 DEVID matched (PROBE fails D0Entry otherwise).
- Device Parameters: ModelEvents PREPARE_HW 1, D0_ENTRY 1, POST_IRQ 1, all stream events 0; ModelState byte 6 (dart_on) 0;
  CleanupDeferred 0; no HsDetStatus value (nothing plugged).
- Endpoints (`HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\MMDevices\Audio\Render|Capture\*`, FriendlyName +
  DeviceState): "Headphones" and "Headset Microphone" present, **DeviceState 0x8 (UNPLUGGED)** both.
- IRQSTAT v963 0, v964 0; no PACED/STORM; no DART, SError or other HV line; Wi-Fi/BT receipts unchanged.

### Failure split
- AddStep < 999: creation step N failed (receipt names it) -> record, remove, no retry.
- AddStep 999, not 300: PrepareHardware before the circuits - AMID (STATUS_NOT_SUPPORTED / ACPI error), `_CRS`
  mismatch (0xC0000182 STATUS_DEVICE_CONFIGURATION_ERROR), map failure (0xC000009A).
- AddStep 300/301 with a status: AcxDeviceAddCircuit.
- AddStep 301/0 and Code 10: D0Entry - I2C timeout (0xC00000B5) / protocol error, DEVID mismatch (0xC0000182).
- Started, no endpoint: W17 refuted (record the interface keys).
- Any endpoint DeviceState 0x1 (ACTIVE) with nothing plugged: inverted tip sense -> disable + remove at once.
- **Stop at once:** bugcheck (m1n1 BUGCHECK print) or hang (pinned SSH lost) -> AT_PROXY recovery to the armed pair;
  any HV DART/SError/PACED/STORM line or v963/v964 > 0 -> disable-device, delete-driver, then the armed pair.

### 4. Before leaving the audio boot
- `pnputil /disable-device "ACPI\APPL0006\0"`; `pnputil /delete-driver <oemNN> /uninstall /force`;
  `pnputil /enum-drivers` shows no appleaudio.inf. The gate's software devnode is removed by the script.
- **Rule (restated): never boot MUAUD004 with AppleAudio installed on an m1n1 other than A1 e0b245a2 or 3ed910f0.** Without
  A1's power domains the first I2C access in D0Entry reaches unpowered MMIO.

## AUDIO-H1 — AppleAudio 0.1.12.1 installed, no stream, jack detection
- History: 0.1.11.0 EXP2674 Code 31 0xC000000D in EvtDeviceAdd; 0.1.11.1 EXP2677 / 0.1.12.0 EXP2678
  AddStep 105 (AcxPinCreate with no attributes) 0xC000000D. 0.1.12.1 creates the pins with attributes.
- **Pre-bench gate (mandatory, software only):** `drivers/audio/windows/scripts/addpath-gate.ps1
  -PackageDir <0.1.12.1 dir> -Devgen <arm64 devgen.exe>` in any guest boot with the real
  `ACPI\APPL0006\0` disabled -> `GATE_PASS` (AddStep 999). Not PASS -> no H1.
- WHY: (1) H0 passed; (2) the driver fails closed on any `_CRS`/AMID deviation, a locked DART or a
  buffer outside identity RAM; (3) start only reads the codec DEVID and writes the init/mute plan; no
  DMA happens before a stream runs.
- Variable: `pnputil /add-driver AppleAudio.inf /install` (package `drv-audio-pkg-f3ef251d`: branch
  audio/h1-pkg f3ef251d = 0.1.11.0 41038e54 + receipts + ACX-sample circuits + pin attributes; sys
  a1b9c53417466d647e9b337e19787fba5429bde606198e1ae635db0eb5537899, inf 219c85f7..., cat 0997f87a...),
  then, only if the devnode is disabled, **`Enable-PnpDevice -InstanceId 'ACPI\APPL0006\0' -Confirm:$false`** (pnputil
  /enable-device is not supported on the guest, EXP2686; a device disabled by an earlier rollback stays
  disabled across reboots, EXP2677).
- Expected receipt first: `Services\AppleAudio\Parameters` **AddStep 301, AddStatus 0** (EvtDeviceAdd writes
  999, then PrepareHardware writes 300 and 301). A failure names its step (10-21 driver, 101-113 render,
  201-213 capture, 300/301 AcxDeviceAddCircuit) and its NTSTATUS.
- Expected: `ACPI\APPL0006\0` started (no problem code), endpoint "Headphones" listed (Get-PnpDevice
  -Class AudioEndpoint); m1n1 log silent (no DART/SError lines). Jack: nothing plugged -> endpoint
  "unplugged"; operator plugs wired headphones -> "active" within ~1 s (500 ms poll); unplug ->
  "unplugged" (Get-PnpDevice -Class AudioEndpoint status before/after). A second endpoint
  "Headset Microphone" exists and stays "unplugged" with plain 3-pole headphones.
  IRQSTAT across the install and the jack plug/unplug: v963 0, v964 0 (no stream, I2C polled); no
  PACED or STORM line.
  Receipt `Device Parameters`: ModelEvents counts PREPARE_HW 1, D0_ENTRY 1, POST_IRQ 1 (the
  first answer to "PostInterruptsEnabled is called on D0 entry"), ModelState byte 6 (dart_on) 0
  (no packets yet).
- Operator (Pavel at the machine): plug wired headphones when asked, then unplug (two sentences).
  The headphones stay on the desk: from H1 on, a Windows sound on the "Headphones" endpoint
  can reach -20 dBFS at the DAC, 20 dB above the H2 tone (`H1H2-SELFCHECK.md` section 2).
  Bench option before H1: set the interactive user's sound scheme to "No Sounds".
- Failure (jack): state never changes -> TSRS_PLUG_STATUS / ts-inv wrong; record, and run H2 only
  with headphones plugged and the endpoint "active".
- Failure: Code 10 -> setupapi.dev.log + problem status (codec DEVID mismatch / I2C timeout / AMID);
  bugcheck -> dump first, then recovery.

## AUDIO-H2 — first sound on wired headphones
**HEARING-SAFETY PRECONDITION (check before the run, abort if any fails):**
- installed package = 0.1.11.0, sys 87952cf4 (mixer ceiling -20 dB, ramp from mute; AUDIT_0.1.x.md §2);
- Windows endpoint volume set to 50 % beforehand;
- the operator holds the headphones a few cm OFF the ear for the first second, and has not worn them
  before the bench announces the tone (Windows sounds, `H1H2-SELFCHECK.md` section 2);
- the speakers cannot sound (A1 log showed the SDZ word with bits [6:0] = 0x02, no speaker code in the driver).

The expected level is tone -20 dBFS + mixer -20 dB = -40 dBFS at the DAC, before the Windows volume.
- WHY: (1) H1 passed (device + endpoint up); (2) DART stream 2 encodings and enable plan match m1n1
  dart.c (host oracle); (3) MCA/NCO/ADMAC/CS42L83 plans match the Asahi sequences (host tests).
- Variable: run `tools/audio/audio_tone.ps1` in the interactive user session (arm-task wrapper);
  wired headphones plugged in by the operator BEFORE the run, Windows endpoint volume 50 %,
  headphones held a few cm off the ear for the first second. Level by construction
  (AUDIT_0.1.x.md section 2): mixer at mute until data flows, then a 3 dB / 2 ms ramp to the
  machine ceiling -20 dB; tone -20 dBFS -> -40 dBFS at the DAC before the Windows volume.
- Expected: `AUDIO_H2_PLAYED ~10`, tone audible (moderate, not loud) in the headphones, no click at
  start/stop; device still Started; speakers silent (SDZ low, no speaker path).
  IRQSTAT: v963 about 1000 in total over the windows covering the tone (100/s at a 10 ms packet;
  record the exact count and the window lengths, which give the real packet period); 0 before
  and after the tone; v964 0; no PACED or STORM line. v963 > 2000/s, or counting after the tone
  ended -> storm-class failure, recovery.
- Failure classes: silence + PLAYED -> read `AdmacErrTx` under Device Parameters (non-zero = ADMAC
  channel error: DART/ring fault, stream stopped muted) and `RestoreFailTx` (a failed restore), then
  dump MCA/NCO/ADMAC registers (debug follow-up); DART fault or
  SError in the m1n1 log -> DART not ownable (locked or other stream state) -> recovery, record;
  PLAY_FAILED -> stream creation status from the ACX trace.
- After the tone, the app closes the stream: ModelEvents CLEANUP +1; `CleanupDeferred` 0 or 1
  answers "at which IRQL does ACX delete a stream" (0 = PASSIVE, the direct path).
- Operator (Pavel at the machine): plug wired headphones, hold them off-ear for the first second,
  then report: audible yes/no, level moderate yes/no, click at start/stop yes/no.

## AUDIO-H3 — one Modern Standby cycle with AppleAudio loaded
- WHY:
  - (1) H2 passed: the render path works;
  - (2) the restore path (D0Exit keeps tables/state, D0Entry re-prepares, START only after
    PostInterruptsEnabled) is host-tested only;
  - (3) the guest's only sleep state is S0 Low Power Idle (powercfg /a in the ledger, keyboard item 6).

  Whether Modern Standby sends AppleAudio to Dx at all is **unknown**: the device has no S0-idle
  settings.
- Variable: one standby enter/exit, same boot, no stream open (H2's stream closed).
  `rundll32.exe powrprof.dll,SetSuspendState 0,1,0` from the interactive session, or the
  power button. After ~60 s Pavel wakes the machine with a key press.
- IRQSTAT through standby and resume: v963 0 with no stream, then H2's rate during the rerun tone;
  v964 0; no PACED or STORM.
- Read before and after (Device Parameters of `ACPI\APPL0006\0`):
  - `ModelEvents`: ULONG[16] by event index — 2 D0_ENTRY, 3 POST_IRQ, 4 PRE_IRQ, 5 D0_EXIT,
    13 CLEANUP;
  - `ModelState` (45 bytes): 3 power, 6 dart_on, 7 mixer_muted; render at 9.., capture at 27..;
    per direction +0 acx, +2 hw, +3 faulted, +6 prep_failed, +13 pk_mapped, +15 dmarun;
  - `RestoreFailTx/Rx`, `AdmacErrTx/Rx`, `CleanupDeferred`.
- Then rerun the H2 tone (precondition as in H2): audible again.
- Pass:
  - Windows resumes; the device is Started; the tone is audible after resume;
  - RestoreFail* and AdmacErr* unchanged (0);
  - ModelState after resume: power = 2 (D0), mixer_muted = 1 with no stream.
- What it settles (from the "not verified offline" list):
  1. **Does Modern Standby power the device down?** D0_EXIT and D0_ENTRY each +1 = yes; both
     unchanged = no. With "no", the Dx/restore path stays unverified on hardware, and the next step
     is a sheet with S0-idle settings, not a code change here.
  2. **PostInterruptsEnabled on every D0 entry:** POST_IRQ +1 for each D0_ENTRY +1; PRE_IRQ +1 for
     each D0_EXIT +1.
  3. **IRQL of stream deletion:** `CleanupDeferred` after H2 and after this run (0 = PASSIVE).
  4. **Headset bias across Dx:** not settled here (no headset, no capture prepared). It is settled
     only by repeating this cycle during M2 with capture prepared (follow-up sheet M2b).
- Failure:
  - no resume / bugcheck -> dump first, then recovery (Wi-Fi profile pair);
  - RestoreFail* > 0 -> record ModelState (prep_failed, which direction);
  - tone silent after resume with AdmacErrTx > 0 -> the DART/DMA restore failed, record ModelState
    bytes 6, 9+13, 9+15.
- Operator (Pavel at the machine): wake the machine after ~60 s; then listen to the H2 tone, with
  the same precondition.

## AUDIO-M1 — headset type detection (4-pole headset)
- WHY: (1) H1/H2 passed: tip sense, codec I2C, link and render DMA work; (2) the detection sequence
  is cs42l42_init/process_hs_type_detect with the field layout of the local cirrus header, host-tested;
  (3) the only new inputs are the HSBIAS 2.7 V ramp and the polled sticky HSDET_AUTO_DONE.
- Variable: operator unplugs the plain headphones and plugs a 4-pole CTIA headset (e.g. wired
  phone earbuds with a mic), same boot, 0.1.11.0 installed.
- Expected: within ~2 s endpoint "Headset Microphone" -> active, "Headphones" stays active;
  `Device Parameters` of `ACPI\APPL0006\0`: HsDetResult 0, HsMic 1, HsDetStatus & 3 = 0 (CTIA) or 1
  (OMTP). Re-plug plain headphones -> mic endpoint unplugged, HsMic 0, HsDetStatus & 3 = 2.
- Failure split: HsDetResult 0xC00000B5 (STATUS_IO_TIMEOUT) -> H-J2a rejected (the sticky bit does
  not latch while masked): next build unmasks HSDET_AUTO_DONE in CODEC_INT_MASK and polls the same
  sticky, nothing else; HsDetResult 0 with type 2/3 on a known headset -> manual fallback needed
  (U-J2b); device problem code or bugcheck -> dump first, then recovery. Headphone playback must
  keep working in every case (fail closed to "no mic").
- Note: hsbias_ramp_ms 250 / hsdet_timeout_ms 500 are NOT FROM SOURCE conservative bounds
  (config/j313-audio.json `hsbias_timing_source`); a longer ramp only delays detection.
- Operator action: swap headphones for a headset once, then back; say which headset (brand/type).

## AUDIO-M2 — headset microphone capture
- WHY: (1) M1 passed (mic detected, bias on); (2) MCA RX conf/port values match m1n1 audio_capture.py
  (RX port 4 for port 2) and the RX path differs from render only by the SERDES block, RX SRAM and
  the odd ADMAC channel 3 (host tests); (3) capture packets live in IOVA slots 2..3, never shared
  with render.
- Variable: run `tools/audio/audio_record.ps1` (arm-task wrapper, interactive session) with
  "Headset Microphone" as the default capture endpoint; the operator is silent for the first 5 s and
  speaks into the headset mic for the last 5 s (counts aloud).
- Expected: `AUDIO_M_DONE`, samples = 960000 (10 s x 48 kHz x 2), SECOND_HALF rms_dbfs at least
  10 dB above FIRST_HALF and below -1 dBFS peak; device still Started; m1n1 log silent.
  IRQSTAT: v963 at H2's measured rate for 10 s (capture alone); v964 0; no PACED or STORM.
- Failure classes: RECORD_FAILED (MCI open/record) -> stream creation status (ACX trace);
  all-zero samples (rms -200) -> RX SERDES/ADMAC RX not moving data -> dump MCA RX status + ADMAC
  ch3 registers; both halves equal noise -> ADC/ASP TX slot mapping; DART fault in m1n1 log ->
  capture slots mapping -> recovery, record.
- Operator action: stay silent 5 s, then count aloud for 5 s (prompted by the script start time).

## AUDIO-M3 — full duplex on the shared link
- WHY: (1) M2 passed; (2) the link is refcounted: the second user only joins at the same rate,
  render joining unmutes the HP output, the last user tears the link down (host-checked source
  rules); (3) both ADMAC channels share one IRQ line, the ISR acknowledges both.
- Variable: `tools/audio/audio_record.ps1 -PlayTone` (the H2 tone WAV plays on "Headphones" while
  recording from "Headset Microphone"), headset on the desk (not on the ears), Windows volume 50 %.
- IRQSTAT: v963 at twice H2's rate while both run (one shared line, two channels); v964 0; no
  PACED or STORM.
- Expected: tone audible for ~10 s, `AUDIO_M_DONE`, both halves non-silent (rms > -70 dBFS:
  acoustic/electrical crosstalk of the tone), device Started; after the run both endpoints idle
  and a second H2 tone still plays (link torn down and rebuilt cleanly).
- Failure classes: tone glitches only during capture -> shared-IRQ drain or link refcount;
  STATUS_DEVICE_BUSY in the ACX trace -> rate mismatch between endpoints (set both to 48 kHz);
  second H2 silent -> link teardown order -> recovery, record.
- Operator action: report whether the tone was continuous.
