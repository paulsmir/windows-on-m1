# USB hardware experiments: BEFORE drafts (not preregistered)

These are drafts for `investigation/EXPERIMENTS.md`.  They become entries only when
the architect session gives the go (GPU within 5 % of macOS), the artefacts exist and
their SHA-256 values are filled in.  Experiment IDs are assigned at that time with the
ledger tools; `USB-U1` etc. are placeholders.  Stages refer to
`docs/drivers/usb/DESIGN.md` section 7.  Every run is accompanied by the guest
watchdog and a notifying recovery waiter (project rules).

Common fields

- Repository `public_windows`, branch `claude/driver-usb-0460ed` (design/tests), m1n1
  branch `usb/typec-dma-policy` (base `882985fb47bc86d527eb08aaa18a920e1a7c49c3`), Mu
  unchanged (`4ffc47444fce`) for U1–U3.
- Recovery artefact: the bench's current known-good m1n1 + Mu FD pair as recorded in
  the latest accepted bench manifest (read the manifest, not the gitlink), unchanged by
  these runs.  The m1n1 proxy port (port 1, left-back) is not touched by any stage.
- Evidence: `.local/experiments/<ID>/full.log`, `full-chainload.log`, guest
  `Get-PnpDevice -Class USB` snapshot before/after, `pnputil /enum-devices /connected`.

---

## USB-U1 — CD3217 observation, read-only (polling, first stage)

WHY THIS HYPOTHESIS:
1. Asahi `dwc3-apple.c` documents that only a full PHY + DWC3 reset makes a new Type-C
   partner visible; our stack never resets, and nobody reads the CD3217 after boot.
2. `hv_init()` restores the guest port's CD3217 interrupt masks (m1n1 `src/hv.c:190`)
   but nothing services them, so the CD3217 state and latched events after boot have
   never been observed; both the USB policy and the TBX alt-mode decoder depend on them.

- Hypothesis: an EL2 read-only 1 Hz poll of both CD3217s over i2c0 is side-effect free
  and reports for hpm1 (port "left-front") `STATUS.PLUG_PRESENT=1`, `DATA_STATUS.USB2=1`,
  data role DFP, with the shadow policy reaching `host-up`; hpm0 (proxy) reports the
  host Mac connection.
- Single variable: m1n1 = bench line `gpu/s2-broker-v3` `63c13618` + m1n1 branch
  `usb/u1-observe-bench` @ `2a5f4e88` (five USB commits, **without** the tps6598x fix,
  which gets its own step), built with the bench flags plus `USB_TYPEC_OBSERVE=1`.  No
  other flag, FD, package or guest change.  With the flag off the same tree adds only
  unused functions.  Shared files touched: `Makefile` (flag + 3 objects), `src/hv.c`
  (one include, one `#ifdef` call in `hv_tick`), `src/tps6598x.c/.h` (read helper),
  `tests/run_host_tests.sh`.
- Artefact: `.local/experiments/<ID>/m1n1.macho` SHA-256 `<fill>`; manifest = bench
  manifest with only the m1n1 hash changed.  Recovery: the bench's known-good m1n1 +
  FD from the latest accepted manifest.
- Operator action: none.  (Run B with a dock is dropped: the external-display session's
  read-only TBX-S0 at the proxy reads the same registers with a monitor and supplies the
  DP bits; agreed order: U1 run A first.)
- Expected checkpoint: boot, desktop, hub input and SSH identical to the previous bench
  run; log lines `usb-observe: port 0 via i2c`, `port 1 via i2c`, `guest mask 0x2`, then `usb-observe: port1 status=… data=… power=… int=… shadow=…` at start,
  `would: phy-on,…` once, then only on change; heartbeat every 60 s with
  `poll_us max` (expected well below 5 ms; recorded, not assumed); zero read errors.
- Failure criteria: any change in boot, input or SSH; I2C errors or timeouts;
  `poll_us max` above 10 ms (would steal the interruptible CPU); hpm1 not reporting
  the hub (contract wrong).
- Evidence: `full.log` lines `usb-observe:`, guest `Get-PnpDevice -Class USB`.

## USB-U1b — CD3217 observation without blocking (repeat of U1 after EXP2396)

WHY THIS HYPOTHESIS:
1. EXP2396 (U1 run A): the observation itself worked (both controllers, 0 errors,
   shadow plan as designed), but the blocking poll held `hv_tick` for 2.63–2.83 ms once
   per second; the CS gate missed by −3.43 % and the display missed-deadline counter
   rose by about one per poll (+53 in ~75 s, 0 in the control boots).
2. The cost was the blocking `i2c_smbus_read()` busy wait (≈0.6 ms per register,
   4 registers × 2 ports).  The Apple/PASemi controller can run a transfer without the
   CPU: commands queue in the TX FIFO and the whole reply waits in the RX FIFO (Linux
   `i2c-pasemi-core.c` reads it only after transfer-ended; m1n1 `i2c.c` uses the same
   FIFO protocol).
3. EXP2400 read `SYSTEM_POWER_STATE` = 0x07 on both controllers at the proxy, where
   port 1 attached no partner; its guest-time value is unknown and decides how a
   proxy-only DP step must bring the port up.

- Hypothesis: with one bus action per `hv_tick` call (start a read, or poll the one in
  flight) the same observation costs at most a few tens of µs per call and leaves the
  CS gate and the display deadline counter at the control values.
- Single variable vs the current bench m1n1 (BENCH-M1N1.json 2026-11-15: `gpu/bench-int`
  `54c329a4`, macho `6a9c2435`): m1n1 branch `usb/u1b-benchint` @ `ce2861eb` =
  `54c329a4` + seven USB commits (state machine/DMA policy, guest policy, AP GPIO filter
  (not linked), observer, portability, non-blocking observer, 0x20 read); no atcphy
  import, no tps6598x fix.  Built image (night 2026-11-17):
  `.local/usb-builds/U1b-c98b334c/m1n1-benchint-u1b-c98b334c.macho` sha256
  `c98b334ce4018add51635bc0bffe6b6152746ae359554613400dd070586299bc`, flags = bench flags
  + `USB_TYPEC_OBSERVE=1`.  The same tree with the flag off rebuilds the bench macho
  `6a9c2435` bit for bit, so the image differs from the bench only by the observer.
  Shared files: `Makefile` (flag + 4 objects), `src/hv.c` (include; `hv_usb_observe_prepare()`
  in `hv_init()` after `usb_hpm_restore_irqs(0)`; `hv_usb_observe_tick()` in `hv_tick()`
  after `hv_ans_tick()`, both under `#ifdef`), `tests/run_host_tests.sh`.
- Worst case per `hv_tick` call (stated before the run): a start = 7 register accesses
  on the I2C block; a poll while busy = 1; the completing poll = 1 + 1 + len (≤ 11, for
  INT_EVENT1); plus the pure-CPU shadow policy on a port's last register.  Expected
  `call_us max` ≤ 50 µs (register access latency at EL2 not yet measured; ~1 µs each
  assumed).  Port discovery (ADT walk, bus power) now runs once in `hv_init()` before
  the guest.  Console lines are printed only on a change and once per 60 s heartbeat
  (outside the measured step, in the same tick).
- Expected checkpoint: boot, input, network, SSH as the control; `usb-observe:` lines as
  in EXP2396 plus `sps=` per port; heartbeat `call_us last/max`, `calls`,
  `xfer_errors=0`; CS gate and GM within −2 % of the baselines; display missed-deadline
  counter equal to the control boots (0).
- Failure: `call_us max` > 100 µs; any transfer error; any gate miss; a rise of the
  missed-deadline counter; loss of input or network.
- Recovery: the bench pair m1n1 `6a9c2435` + Mu MUCPC001 (BENCH-M1N1.json), nothing
  else changed.

## TBX-S0c (owned by USB) — one SSPS 0 to port 1's controller at the proxy

WHY THIS HYPOTHESIS:
1. EXP2400 at "Running proxy": both controllers read SYSTEM_POWER_STATE 0x20 = 0x07 (not
   S0); port 1 STATUS 0x10000000, DATA_STATUS 0, POWER_STATUS 0 with the dock plugged
   (no attach, no VBUS).  In the guest boot (EXP2396) the same port was attached as
   source/DFP with DP pin D and HPD 1.
2. m1n1 does send SSPS 0: `usb_init` → `usb_init_i2c` → `hpm_init` →
   `tps6598x_powerup()` (src/tps6598x.c) reads 0x20 and, when it is not 0, issues
   "SSPS" with data 0 and re-reads; on failure `hpm_init` returns NULL and
   `tps6598x_disable_irqs` is skipped.  EXP2400 also read INT_MASK1 = `070500000000c00800`
   on both controllers: had `disable_irqs` run, the masks would be zero, and the only
   path that restores them (`usb_hpm_restore_irqs`, on P_VECTOR and in `hv_init`)
   requires a successful `disable_irqs` first.  So the stage-1 m1n1 at the proxy did
   not reach S0 (powerup failed or was not reached) while the chainloaded HV stage of a
   guest boot evidently did (port attached).
3. The Asahi cd321x driver also switches the controller to S0 at probe
   (`cd321x_switch_power_state`, SSPS) before using the port.

- Hypothesis: a single SSPS 0 issued minutes after boot (H2: the controller was not
  ready when the stage-1 m1n1 tried right after iBoot) moves port 1's controller to S0;
  it then attaches the dock as in EXP2396.
- Single variable: one command, "SSPS" with data 0x00, to port 1's controller only
  (contract: /arm-io/i2c0 base 0x235010000, address 0x3f).  No guest, no image change.
- Tool: `tools/usb/pc_ssps_s0c.py` sha256 `4ea74a5a6b720c8017ddfd911b3453574bfcd136abb00f2e9c32df8ccec0543e` (root branch
  `claude/driver-usb-0460ed`), contract `tests/fixtures/j313-usb-contract.json` sha256
  `7076eb35fd5f0b3e7db20be24ac22affd5857a83f2d0120ad422a2f1a2ed7073`; tests `tests/test_usb_pc_ssps.py` (8 tests: exact bytes, poll mirrors
  m1n1 `tps6598x_cmd.h` constants, rejected/timeout bounded, only two writes possible,
  debug-host port refused).  The C path itself is not callable from the proxy; the tool
  is a byte-exact mirror of `tps6598x_command` with the corrected `!CMD`
  (`0x444d4321`) and the 1000 ms bound of m1n1 `6547395d`, and of `i2c_smbus_read/
  write` (no controller clock change, unlike proxyclient `m1n1/hw/i2c.py`).
- Exact bus traffic (address 0x3f):
  - reads (SMBus block, length byte first): 0x08 (4), 0x09 (4), 0x16 (9), 0x1a (4),
    0x20 (1), 0x3f (2), 0x5f (4), 0x48 (25);
  - guard: refuse if STATUS bit 0 = 1 and bit 6 = 0 (partner present, we are UFP = the
    debug-host link); port 0 at the proxy reads 0x100cb60d and is refused;
  - only if 0x20 ≠ 0 and CMD1 = 0: write 0x09 ← `01 00`; write 0x08 ← `04 53 53 50 53`;
    poll 0x08 every ~1 ms: `00000000` done, `444d4321` ("!CMD") rejected, otherwise busy
    until 1000 ms → timeout; after done read 0x09 byte 0 (task result);
  - then 0x20/0x1a/0x3f/0x5f every 100 ms for 3 s, then the full snapshot again.
  No retry, no other command (no SWDF/SWSr), no INT_CLEAR, no mask write.
- What SSPS 0 does to a port that is already sourcing: nothing is sent if 0x20 already
  reads 0 (same as `tps6598x_powerup`).
- Order in the proxy slot: run the tool first (dry run without `--execute`, then with
  it).  The TBX-S0 readout via proxyclient `m1n1/hw/i2c.py` leaves the I2C controller
  disabled (EXP2400 note), so it may only run after this tool; this tool's own
  snapshots already contain every TBX-S0 register plus 0x48.
- Launch: `PYTHONPATH=<m1n1_windows/proxyclient> <proxyenv python>
  tools/usb/pc_ssps_s0c.py --port 1 -o .local/usb/S0c/port1-dry.json`, then the same
  with `--execute -o .local/usb/S0c/port1-ssps.json`.  Operator: leave the dock (with
  the monitor) plugged into the left-front port; report whether the dock light comes on.
- Expected: command verdict `done`, task result 0; 0x20 → 00; STATUS plug present,
  source/DFP; POWER_STATUS non-zero; DATA_STATUS DP bit 8, pin bits, HPD as in EXP2396;
  0x48 non-zero (dock VID/PID); dock light on.
- Failure / discriminating outcomes: `invalid` (command rejected) or a non-zero task
  result → H2 rejected, next separate runs SWSr then SWDF (each its own BEFORE);
  `done` but 0x20 stays 0x07 → the state is refused by the controller (record); `done`,
  S0, but no attach → S0 is not the missing condition.
- Recovery: power cycle to the proxy (the controller's power state resets with the
  SoC); no guest image or package involved.  Then the normal proxy reboot before any
  guest boot.

## USB-U2 — strict DART window, pointer validation in log mode

WHY THIS HYPOTHESIS:
1. Bench trace EXP2366: every xHCI DMA pointer at route-enable is below 0x40000000
   (`DCBAAP 0x3ffd9000`, `ERSTBA 0x3ffde000`, `ERDP 0x3ffdd000`) and AC64 is masked.
2. The present view maps 3 GiB more guest RAM (`pages=524160 runs=4`) that an AC64=0
   guest cannot name (`tests/hv_usb_dma_policy_test.c`).

- Hypothesis: a DART view restricted to the LOW alias (IPA 0x100000 + 0x3ff00000)
  carries all xHCI DMA of a normal desktop session.
- Single variable: `hv_prepare_j313_xhci_darts()` maps the strict plan instead of
  the legacy view; DMA-pointer writes are validated and logged, not refused.
- Expected checkpoint: `pages=130944 runs=2` (2 × 65472), zero
  `xhci-dma: pointer outside window`, zero DART error flags, input + SSH + a 1 GiB
  `scp` over USB Ethernet complete; 30 minutes idle desktop.
- Failure: any DART fault, any out-of-window pointer (then the legacy alias is
  load-bearing and the hypothesis is rejected), loss of USB.

## USB-U3 — EL2 ownership of USB control registers

WHY THIS HYPOTHESIS:
1. `hv/__init__.py:1772` and `hv_autonomous_runtime.c:182` pass every `/arm-io` range
   to the guest; the only USB hook is xHCI page 0 (`hv_vgic.c:221`).
2. Neither Windows nor Mu needs the DART, DWC3-global, ATC PHY, pipehandler or
   `i2c0` pages after m1n1 owns them (Mu's DART writes are already overridden by m1n1
   before DMA; Windows binds only the xHCI window).

- Hypothesis: RAZ/WI hooks over `tools/usb/usb_contract.py deny --port 1` plus
  `CONFIG.LOCK` on both `dart-usb1` instances leave Mu and Windows USB unchanged.
- Single variable: install the deny hooks + DART lock (U2 code retained).
- Expected checkpoint: boot, input, SSH as in U2; the hook log shows Mu's
  `AppleDartIoMmuDxe` writes to `0x502f00000/0x502f80000` being ignored (proves the
  hook) and no Windows access; a guest read of `0x502f00100` returns 0.
- Failure: Mu or Windows USB breaks (identifies a page the guest legitimately
  needs: shrink the list and record it), any EL2 exception.

---

## USB-X1 — guest xHCI liveness / root-port observer (control-channel diagnosis, 2026-11-19)

Revised after the m1n1 line's review (`review-usb-xhci-observe-030b70fa.md`: GO with C1-C3).

Purpose:
- The bench's only control channel to the guest is the USB network adapter on the guest's
  xHCI (usb-drd1). A loose cable has twice looked like a dead guest from the host.
- This image adds, all read-only, with a budget of 0 maps / 0 routes:
  - the guest xHCI driver's event consumption (IMAN/ERDP writes, counted in the existing
    `hv_vgic.c` xHCI page hook);
  - each root port's PORTSC every 500 ms;
  - a port line on each change and a 10 s heartbeat.

WHY THIS HYPOTHESIS:
1. In the cable incidents the guest was unreachable but alive after the cable was re-seated.
2. The guest acknowledges xHCI interrupts (v857 keeps arriving at its floor). So the
   event-consumption counter is a guest-side signal that does not need the network.
3. All the registers are in the 16 KiB page m1n1 already traps on T8103. The m1n1 line
   reproduced both hashes and confirmed the reads are side-effect free.

Single variable:
- m1n1 `68993d14` (standing-v2) → `7c42907b` (`usb/xhci-observe-v2` `030b70fa`, standing
  flags + `USB_XHCI_OBSERVE=1`).
- **Same** Mu, launcher, proxy client, tables, packages and knobs.
- The flag-off build of the same commit is `68993d14` bit for bit.

Expected:
- `usb-xhci: observer on, <n> root ports …` once the vGIC is up, and one port line per
  port at the first sample, then only on changes.
- Every 10 s `usb-xhci: heartbeat erdp=+E iman=+I quiet=Q run=1`.
- **Record the idle baseline (C1):** with the adapter's link up and the bench idle,
  `tools/usb/xhci_obs_read.py full.log` prints
  `baseline erdp/window (device connected, controller running): min/median/max`.
  Copy that line into the ACTUAL.
  - Expected E > 0 in most windows: the v857 floor of about 65-70 per 10 s implies that many
    acknowledged interrupts. A window with E = 0 is not a failure; the baseline decides
    what is normal.
- The reader's verdict on the idle log is `guest-alive`. `guest-xhci-quiet` is recorded,
  not failed, because it is the state C1 requires the reader never to call a hang without
  hypervisor evidence.

Pass (C2) requires all of these:
- the lines above appear;
- **no new** `SError`, `BUGCHECK code=` (non-zero) or `HV: IRQ STORM` line compared with the
  standing-v2 runs;
- the launch-contract budget line unchanged at **61 maps / 13 routes** (checkpoint 2);
- the usual gates as for the standing profile (perf within noise: the hook adds two
  compares per trapped access, and the tick about 4-10 MMIO reads per 500 ms).

Stop:
- any exception attributed to the tick's reads;
- `HV: IRQ STORM` on v857;
- a perf-gate drop above 2 %.
- Recovery: relaunch the standing-v2 pair (`68993d14`), as usual.

How the reader decides (C1):
- `guest-hung` only when 2 or more heartbeat windows had no ERDP write **and** the
  hypervisor's own 10 s lines in that quiet span agree: an `HV: EXITS` window with no
  guest-initiated exit (every counter but irq/fiq is 0), or two `HV: IRQSTAT` windows
  without v857 delivery.
- A quiet event ring with the hypervisor still seeing the guest run is `guest-xhci-quiet`,
  which is explicitly not a hang (cable out, idle adapter).

Later, not part of X1:
- **Calibration, attended, its own BEFORE:** Pavel unplugs the adapter's network cable for
  60 s. Record the ERDP rate with the link down against the X1 baseline; the reader must
  never say `guest-hung` during the gap.
- **C3:** before any USB-line package or the P3-U5 executor/URS takes power control of
  usb-drd1 (pmgr PS state, or a `_PS3`), the observer's tick read must sit behind a power
  check or a fault-guarded read (`GUARD_SKIP|GUARD_SILENT`, as the speaker guard's SERDES
  read does). This is recorded as a precondition of USB-P3 below.

Evidence:
- `full.log` (usb-xhci, `HV: EXITS`, `HV: IRQSTAT` lines);
- `xhci_obs_read.py --json` output;
- the budget line of checkpoint 2.

After X1 passes (m1n1 line's plan):
- `USB_XHCI_OBSERVE=1` joins the standing flag set (pin `7c42907b`) and the speaker chain.

---

## Run order after U1b (2026-11-17, one variable each)

Every stage below is built on the image the previous stage accepted (not on
`usb/typec-dma-policy`, the old base named in the U2/U3 sheets above: those sheets are
rebased onto the U1b image when staged; their hypotheses and checkpoints are unchanged).
Each image is proven equal to its parent except for its flag/objects by the same
flag-off bit-identity check used for U1b.

| # | Stage | Single variable vs the previous accepted image | Stageable now? |
|---|---|---|---|
| 1 | U1b | non-blocking observer (`USB_TYPEC_OBSERVE=1`) | yes (image `c98b334c`) |
| 2 | U2 | strict DART window, log mode | needs a rebase of the DMA-policy hook onto the U1b tree + build |
| 3 | U3 | RAZ/WI deny hooks + DART lock + AP GPIO filter | after U2; deny list from `usb_contract.py deny --port 1` |
| 4 | USB-P3 | EL2 executor brings port 2 up at boot instead of `usb_phy_bringup` | no: needs the `hv_usb_port` integration (mailbox trap page, vSPI, executor over `hv_mmio_seq`) and the atcphy recording adapter |
| 5 | USB-U4 | Mu FD `URS1` + `AppleTypeCPort.sys` (inseparable pair) | no: needs 4, signing, the Mu FD build (INF host-child sections done in 0.1.2.0, InfVerif VALID) |
| 6 | USB-U5 | none (operator replug test) | after 5; needs the operator and the dock |
| 7 | USB-U5b | `DRIVER_PRESENT = 1` (guest takes the policy) | no: the driver's guest-managed mode (PHY requests, plan answers) is not written; after 6 |
| 8 | P6 (TBX + USB) | runtime DP alt mode | after 7 and TBX's alt-mode policy |

## USB-P3 — EL2 Type-C executor brings the guest port up at boot

Precondition (m1n1 review C3, 2026-11-19): if `USB_XHCI_OBSERVE` is in the image, its
tick read of usb-drd1 must be power-checked or fault-guarded before this stage can power
the controller down or reset it.

WHY THIS HYPOTHESIS:
1. The one-shot `usb_phy_bringup` (m1n1 `usb.c`) brings port 2 up once and never again
   (USB-D2): no later attach can work without an EL2 owner of the bring-up.
2. `hv_usb_port` + `hv_usb_dwc3_seq` + `hv_mmio_seq` reproduce the same order (PHY on,
   USB2 host mode, DWC3 reset deassert, core init, xHCI map) and the end-to-end host test
   (`drivers/apple-typec/tests/hotplug_e2e_test.c`) shows the guest window is mapped only
   after the last hardware step.
3. The bench's static `XHC1` (Mu) only needs the window and AIC 857 to be live at
   `ExitBootServices`; whether EL2 or `usb_phy_bringup` made it live is invisible to it.

- Hypothesis: replacing the one-shot bring-up by the executor's boot plan (reason 4 for an
  attached hub, `hv_usb_port_adopt_boot`) leaves Mu and Windows USB identical.
- Single variable: the executor at boot (flag `USB_TYPEC_EXECUTOR=1`); no mailbox page,
  no vSPI, no guest-visible change; static `XHC1` kept; observer as in U1b.
- Expected: boot log shows one boot plan `phy-on .. xhci-map` with step times, every step
  under the runtime budget (9b); `hv_usb_port_xhci_mapped` = 1 before the Mu `XHC1`
  start; input + SSH + CS/GM gates as the U1b control.
- Failure: any step timeout or FAULT state; Mu or Windows USB missing; gate miss.
- Recovery: the U1b image (or the bench pair); Mu unchanged.

## USB-U4 — URS1 + AppleTypeCPort (EL2-managed)

WHY THIS HYPOTHESIS:
1. The UrsCx model in `hotplug_e2e_test.c` creates the host child exactly once at boot
   adoption and maps the EL2 `PORT_STATE` to `PortTypeDfp`/`Detach` without races.
2. `AppleTypeCPort.sys` builds clean (builder 2026-11-17, `.sys` sha256 `955a2cd0…`).
3. Microsoft's model puts the xHCI lifetime in URS (Learn pages read 2026-11-17, DESIGN 9e).

- Hypothesis: a URS parent with a driver-reported DFP gives the same usbxhci stack as the
  static `XHC1`, with input and SSH unchanged.
- Single variable: the inseparable pair Mu FD (`XHC1` → generated `URS1`, mailbox `_CRS`
  IPA `0x300020000` + K·0x100, GSIV 961) + the signed `AppleTypeCPort` package; m1n1 =
  accepted P3 image + mailbox page + vSPI (built as one image with P3's flag on).
- Expected: `ACPI\APPL0007\1` started by AppleTypeCPort, `URS\APPL0007&HOST` started by
  usbxhci, `GUEST_ROLE` = 1 in the EL2 log, hub input + SSH alive, gates as P3.
- Failure: Code 10/28/31 on either devnode; `GUEST_ROLE` never 1; input or SSH lost.
- Recovery: the known-good Mu FD + P3 m1n1; PnP removal of the package (`pnputil /delete-driver
  <oem> /uninstall`) from the recovery guest.

## USB-U5 — hot-plug cycles (no new code)

WHY THIS HYPOTHESIS:
1. The end-to-end test passes unplug → release → teardown → debounce → bring-up →
   re-attach, latched plug events and flipped replugs.
2. U4 shows the URS pair at boot.

- Hypothesis: 20 cycles hub ↔ USB stick on port 2 enumerate every time without reboot.
- Single variable: none (operator replug); observation through the m1n1 log on the proxy port.
- Expected: per cycle one release (`GUEST_ROLE` 1→0) before XHCI_UNMAP, zero forced
  teardowns, the stick and then the hub enumerate, SSH back within 60 s.
- Failure: a forced teardown (guest did not release within 2000 ms), a FAULT, a cycle
  without enumeration.
- Recovery: reboot through the proxy into the U4 pair or the known-good pair.

## USB-U5b — guest-managed policy

- WHY THIS HYPOTHESIS: U5 passes with EL2 policy; the guest-request path is host-tested
  (`hv_usb_port_test`, refusal codes 0–8).
- Single variable: AppleTypeCPort writes `DRIVER_PRESENT = 1` (registry switch, default 0).
- Expected: U5 repeated with identical results; EL2 log shows guest requests, zero refusals.
- Failure: any refusal, any difference from U5.
- Recovery: switch to 0 (EL2 policy) without reinstalling.
