# Wi-Fi/Bluetooth — prepared BEFORE texts (not yet registered)

These are drafts.  Each becomes an `investigation/EXPERIMENTS.md` entry only when the
bench is released for new drivers (GPU within 5 % of macOS) and the fields marked
`<fill>` are known.  IDs are provisional; take the next free numbers at registration.

---

## WBT000 BEFORE — APCIE port 0 facts at `Running proxy` (read-mostly, no guest)

- UTC: `<fill: date -u>`
- WHY THIS HYPOTHESIS:
  1. `hv_init()` calls `pcie_shutdown()` (m1n1 `src/hv.c:181`), so no guest observation
     can show whether port 0 links up; only the proxy can.
  2. Asahi `t8103-jxxx.dtsi` gives `pwren-gpios = <&smc_gpio 13>` for port00 and m1n1
     `pcie_init()` never drives it — whether the rail is on at hand-off is unknown (U-2).
  3. No ADT capture in the repository contains `/arm-io/wlan`, `bluetooth`, `apcie`,
     `dart-apcie0` (U-1).
- Hypothesis: after iBoot, `pcie_init()` alone brings port 0 up and bus 1 shows
  `14e4:4425` (fn0) and `14e4:5f69` (fn1).
- Single variable: invoking `P_PCIE_INIT` (0xe00) once.  Everything else is reads.
- Repository/commits: `<fill: root, m1n1 gitlink + dirty diff hash, Mu commit>`
- Procedure (J313 at `Running proxy`, no guest; host Mac, repository root):

  ```bash
  python3 tools/wifi_bt/wbt000_apcie_probe.py --confirm-experiment WBT000 --machine j313 \
      --proxyclient <proxyclient of the m1n1 build running on the bench> \
      --output investigation/artifacts/WBT000/receipt.json --private-dir .local/wbt000
  ```

  The tool (offline-tested: `tests/test_wifi_bt_wbt000.py`) reads the ADT (raw copy
  only to `.local/wbt000/adt.bin`; the receipt carries names/lengths/hashes and only
  allowlisted non-personal values), reads `PORT_LINKSTS/STATUS/INTSTAT`, calls m1n1's
  `P_PCIE_INIT`, reads the root port, sets the root port's bus numbers to reach bus 1,
  reads fn0/fn1 ID/class/interrupt pin/capability list, restores the bus numbers and
  calls `P_PCIE_SHUTDOWN` (also after a fault).  All reads guarded.  Duration < 10 s.
- Operator: none if the bench is already at `Running proxy`; the scheduler must make
  sure no guest is running (proxy-only window).
- Shared power (reviewer finding 2026-11-13, S2 spec section D): the SSD's `apcie_st`
  domain hangs off `apcie`.  `P_PCIE_INIT` enables `/arm-io/apcie`; `P_PCIE_SHUTDOWN`
  makes no PMGR call (m1n1 source) but resets the controller PHY.  Harmless here
  only because nothing uses the SSD at the proxy; a **full proxy reboot is mandatory
  before any guest boot** after WBT000.  The tool also reads the ADT of
  `/arm-io/ans` (read-only) to record the gates the SSD shares.
- Expected: verdict `BOTH_FUNCTIONS`; fn0 `0x14e4:0x4425`, fn1 `0x14e4:0x5f69`; fn0
  interrupt pin 1 (INTA); fn1 has an MSI capability, interrupt pin unknown (U-11).
- Failure criterion: `LINK_DOWN` / `PCIE_INIT_FAILED` → WLAN rail off at hand-off; next
  step is WBT000b (SMC `pwren` per the ADT `function-*` reference found in this
  receipt), not a guest experiment.  `FAULT` → stop, read the receipt's fault address.
- Recovery: none needed (volatile state); power-cycle to `Running proxy` if the proxy
  stops answering.
- Evidence: `investigation/artifacts/WBT000/` (console log, register reads,
  ADT property-name/length/hash list).

---

## WBT001-pre BEFORE — is the emulated NVMe used in the ANS-DIRECT profile (guest, read-only)

- WHY THIS HYPOTHESIS:
  1. ANS-DIRECT binds `ACPI\APPL0003` (AppleAns), not PCI.
  2. The ANS-DIRECT DSDT still includes `PCI0` and MCFG at `0x690000000`, and m1n1
     still runs `HV_AUTONOMOUS_STAGE_PCI_NVME`.
- Hypothesis: in the current bench profile no driver is bound to the emulated
  `PCI\VEN_1B36&DEV_0010`, and the boot volume is on AppleAns.
- Procedure: over pinned SSH, `pnputil /enum-devices /connected /class
  SCSIAdapter`, `pnputil /enum-devices /deviceid "PCI\VEN_1B36&DEV_0010" /drivers`,
  `Get-Disk | Select Number,FriendlyName,BusType`.
- Variable: none (observation only).  Recovery: none.
- Decides D-2 option (a) versus (b).

---

## WBT002 BEFORE — chip identification from Windows (`AppleBcmProbe`)

- Preconditions: M1 achieved and recorded (both functions enumerate, BARs assigned).
- WHY THIS HYPOTHESIS:
  1. `<fill: M1 experiment id>` showed `PCI\VEN_14E4&DEV_4425` with a memory BAR.
  2. brcmfmac reads the chip ID through the BAR0 window at ChipCommon
     `0x18000000` (local `pcie.c`, `chip.c`); the BCM4378 value is unverified (U-4).
- Hypothesis: with the window at `0x18000000`, BAR0+0 reads a word whose low 16 bits
  are `0x4378`.
- Single variable: installing `AppleBcmProbe` (package hashes `<fill>`).
- Expected receipt: `ProbeStatus=1`, `ChipId=0x4378` (17272), `ChipRev` = the value
  that maps to macOS `C-4378__s-B1`.
- Failure criterion: `ProbeStatus` 5 or 6, or a bugcheck/hang on PrepareHardware.
- Recovery: `pnputil /delete-driver oemNN.inf /uninstall /force`; on a hang, the
  ordinary ANS recovery profile.
- Evidence: receipt values, `setupapi.dev.log` excerpt, package hashes.

---

## WBT000b BEFORE — wireless module power rail via one SMC GPIO write (proxy-only)

- UTC: `<fill: date -u>`.  Follows WBT000 = EXP2398 `LINK_DOWN` (receipt sha256
  `9722b432…`, `investigation/artifacts/WBT000/receipt.json`): `pcie_init` and
  `pcie_shutdown` returned 0, `PORT_STATUS` went 0x2 → 0x1 (port running) but
  `PORT_LINKSTS` 0x20c → 0xa9000208 (bit 0 clear): the RC side came up, no endpoint
  trained.
- WHY THIS HYPOTHESIS:
  1. The live ADT (EXP2398) names the wireless module's regulator enable:
     `/amfm function-reg_on` = provider `/arm-io/smc/iop-smc-nub/smc-pmu`, op `pKW4`,
     key `0x67503064` = `gP0d`, base `0x800000`.  No other ADT function references
     `gP0d`.
  2. m1n1's `pcie_init()` never drives this rail.  Asahi pcie-apple drives `pwren`
     (`smc_gpio 13` = `gP0d`) before releasing PERST.  m1n1's own proxyclient
     `experiments/pcie_enable_devices.py` writes `gP0d = 0x800001` before PCIe use.
  3. Competing cause: PERST# pin AP GPIO 152 (ADT `pci-bridge0 function-perst`).
     m1n1 releases only the port register PERST, not this pin.  The read phase
     records the pin state, so a second `LINK_DOWN` can be attributed.
- Single variable: one SMC write, `gP0d` ← `0x00800001` (ADT base | 1, the m1n1
  convention in `dcp.c` and `pcie_enable_devices.py`).  Everything else repeats
  WBT000.
  - Asahi gpio-macsmc encodes the same "output high" as `0x01000001` (CMD_OUTPUT).
    We use Apple's ADT encoding; if the read phase shows nothing changed and the
    link stays down, the encoding is the next variable, not a guess.
- SMC writes performed: exactly one, `gP0d = 0x00800001`.  Before it, read-only:
  `get_key_info("gP0d")` must report a 4-byte key.  No other key is read or written.
  The SMC client is started and stopped as in m1n1's experiment
  (`stop()` = `SetAPPower(0x10)`, the AP-side mailbox state).
- Why this cannot affect charging, fans or the SSD:
  - `gP*` keys are PMU GPIO outputs (Asahi gpio-macsmc base key `gP`).  Every
    charging/battery/adapter key used by Asahi `macsmc-power.c` is in the `AC*`,
    `B*`, `CH*` or `P*` namespaces.  The tool refuses any key outside
    `^gP[0-9a-f]{2}$`.
  - `gP0d`'s only consumer in the live ADT is `/amfm` (the wireless module
    manager).  The tool re-checks this on the live ADT before writing and refuses on
    any mismatch (provider, op, key, base, or a second consumer).
  - J313 has no fan: its DT includes `hwmon-laptop.dtsi`, not `hwmon-fan*.dtsi`.
  - The SSD is powered by PMGR domains `ANS2`/`APCIE_ST`, not by an SMC GPIO.  The
    step touches no PMGR domain beyond what `pcie_init` already enabled in WBT000.
- Procedure (bench at `Running proxy`, no guest; from my worktree root):

  ```bash
  python3 tools/wifi_bt/wbt000b_wlan_power.py --confirm-experiment WBT000b-R --phase read \
      --machine j313 --proxyclient <bench m1n1 proxyclient> \
      --output investigation/artifacts/WBT000b/read.json --private-dir .local/wbt000b
  python3 tools/wifi_bt/wbt000b_wlan_power.py --confirm-experiment WBT000b-P --phase power \
      --machine j313 --proxyclient <bench m1n1 proxyclient> \
      --output investigation/artifacts/WBT000b/power.json --private-dir .local/wbt000b
  ```

  The read phase makes no SMC access (AP GPIO 152 register, `PORT_LINKSTS/STATUS`).
  The power phase gates on the ADT, writes once, waits 100 ms (Tpvperl), then runs
  the WBT000 sequence: `pcie_init`, config reads, bus-number restore,
  `pcie_shutdown`.  The rail is left on.
- Expected: power phase verdict `BOTH_FUNCTIONS` (fn0 `14e4:4425`, fn1 `14e4:5f69`)
  if the read phase shows PERST# not asserted.  If PERST# is asserted (pin output
  low), `LINK_DOWN` is still the expected result, and WBT000c (PERST# pin release)
  becomes the single next variable.
- Failure criterion: `GATE_REFUSED` (no write happened: stop, compare ADT and row),
  `FAULT`, SMC error, or proxy loss.
- Recovery: the mandatory full proxy reboot after the step resets the PMU GPIO state
  via iBoot.  If the proxy is lost, power-cycle to `Running proxy`.  Same shared-power
  note as WBT000: no guest boot before the reboot.
- Evidence: `investigation/artifacts/WBT000b/{read,power}.json`; raw ADT only in
  `.local/wbt000b/`.
- Operator: none if the bench is at `Running proxy`.

---

## WBT000b ACTUAL summary (recorded by the architect, EXP2409/EXP2410, ledger ca69cd27)

- EXP2409 read: PERST# AP GPIO 152 = 0x76a02 (output, level 0 → asserted),
  `PORT_LINKSTS` 0x20c.
- EXP2410 power: gate passed, then proxy loss and SoC reset (new m1n1 base).  No
  receipt, no per-step output, TTY not captured.

## WBT000b2 BEFORE — split the power step, one state-changing action per invocation

Candidate single actions that can reset the SoC, ranked by source evidence:

1. **SMC IOP quiesce by `SMCClient.stop()`** (v1 called it after the write).  It sends
   `SetAPPower(0x10)` and then `SetIOPPower(0x10)` (proxyclient `fw/asc/mgmt.py`).
   - Linux macsmc quiesces the SMC only in its shutdown action
     (`apple_smc_rtkit_shutdown`).
   - An SMC firmware crash reboots the machine: Asahi `drivers/mfd/macsmc.c`,
     "SMC crashed! Your system will reboot in a few seconds".  That matches the
     ~20 s return with a fresh m1n1.
   - m1n1 never touches the SMC on J313: `smc_init` is called only from the
     `dcp.c` HDMI path, i.e. Mac mini/Studio.  So there is no precedent for quiescing
     this machine's SMC.
   - v2 never calls `stop()`.
2. **SMC ASC re-handshake from the proxy** (`SMCClient.start()`).  It sets
   `CPU_CONTROL.RUN=1` and sends `SetIOPPower(0x220)`, which triggers a new RTKit HELLO.
   - It matches what Linux macsmc does at probe (`apple_rtkit_wake` + start EP), but
     here it runs on an SMC session that iBoot left live, with no J313 precedent in
     m1n1.
   - Isolated by mode `smc-attach`.
3. **The write `gP0d ← 0x00800001`.**
   - Apple's ADT base (0x800000) and m1n1's encoding agree.  Asahi gpio-macsmc uses
     `0x01000001` for "output high".
   - A wrong encoding would more likely be rejected by the SMC than crash it.
   - Isolated by mode `smc-write`.
4. **Rail on while PERST# is asserted.**  This is the standard PCIe power-up order
   (Asahi pcie-apple: pwren with PERST# asserted, then release).
5. **`pcie_init` with the rail on.**  Identical to WBT000 (which returned) apart
   from the powered endpoint.  The link cannot train while PERST# is asserted, and
   the probe reads bus 1 only when the link is up.  Isolated by mode `pcie`.

The SSD shares APCIE/IMX: modes `pcie` and anything after `pcie_init` require the full
proxy reboot before any guest boot (unchanged rule).

Procedure (one proxy slot, from my worktree root, bench m1n1 proxyclient as `<pc>`;
start the m1n1 TTY logger on the bench's usbmodem…43 endpoint first, e.g. to
`.local/wbt000b2/tty.log`, and keep it for the whole slot).  Run each command only if
the previous one returned and the proxy answers; stop at the first reset and keep the
partial receipt (it names the running step):

```bash
python3 tools/wifi_bt/wbt000b_wlan_power.py --confirm-experiment WBT000b2-R --mode read       --machine j313 --proxyclient <pc> --output investigation/artifacts/WBT000b2/1-read.json   --private-dir .local/wbt000b2
python3 tools/wifi_bt/wbt000b_wlan_power.py --confirm-experiment WBT000b2-A --mode smc-attach --machine j313 --proxyclient <pc> --output investigation/artifacts/WBT000b2/2-attach.json --private-dir .local/wbt000b2
python3 tools/wifi_bt/wbt000b_wlan_power.py --confirm-experiment WBT000b2-W --mode smc-write  --machine j313 --proxyclient <pc> --output investigation/artifacts/WBT000b2/3-write.json  --private-dir .local/wbt000b2
python3 tools/wifi_bt/wbt000b_wlan_power.py --confirm-experiment WBT000b2-P --mode pcie       --machine j313 --proxyclient <pc> --output investigation/artifacts/WBT000b2/4-pcie.json   --private-dir .local/wbt000b2
```

- Single variable per invocation:
  - `smc-attach`: the SMC session (attach), no write.
  - `smc-write`: re-attach plus the one write.  Each invocation is a new proxyclient
    process, so it handshakes again.
  - `pcie`: `pcie_init` with the rail on.
- Expected:
  - read: as EXP2409.
  - attach: `SMC_ATTACH_DONE`, key length 4.
  - write: `SMC_WRITE_DONE`; post_state PERST# still asserted, LINKSTS unchanged.
  - pcie: `LINK_DOWN`, because PERST# is still asserted.  This is the expected
    result here; releasing PERST# is WBT000c.
- Failure: a reset during step X → X is the cause (partial receipt + TTY), stop the slot.
- Recovery: full proxy reboot after the slot (and after any reset); no guest boot
  before it.  If the proxy does not return, power-cycle to `Running proxy`.
- Operator: none if the bench is at `Running proxy`.

---

## WBT000b2 ACTUAL summary (architect, EXP2414, ledger 56c81b4a)

Run order: read → smc-write → pcie (no separate smc-attach).

- read: PERST# asserted (0x76a02), `PORT_LINKSTS` 0x20c.
- smc-write: every step done.  `gP0d` = 0x800001.  post_state: PERST# still asserted
  and **`PORT_LINKSTS` 0x20c → 0x204 (bit 3 cleared)**, the first observable effect of
  the rail.
- pcie: `LINK_DOWN`.  pre-state LINKSTS 0x204; after init 0xa9000200 (WBT000:
  0xa9000208).  init/shutdown rc 0.
- EXP2410 reset attributed by elimination to `SMCClient.stop()`.
- The TTY log (`.local/wbt000b2/tty.log`) holds no m1n1 output.  The logger lost the
  device at 03:04:32 and reopened it at 03:04:40; it needs fixing before it can serve
  as evidence.

## WBT000c BEFORE — PERST# pin release and link training (proxy-only)

- WHY THIS HYPOTHESIS:
  1. EXP2414: with the rail on (LINKSTS bit 3 cleared) and `pcie_init` done, the link
     stays down while PERST# (AP GPIO 152) is held low.
  2. m1n1 `pcie_init` releases only the port PERST register (`src/pcie.c:592`).  It
     never drives the pin and never starts LTSSM: there is no `PORT_LTSSMCTL` write in
     `pcie.c`.
  3. Asahi pcie-apple does both: pin release at `pcie-apple.c:629`, LTSSM start at
     `:734`.
- Order and timings, from the sources:

  | Source (Asahi pcie-apple.c) | Step | Done by (mode) |
  |---|---|---|
  | :604 | APPCLK on | m1n1 `pcie.c:565` (pcie-up) |
  | :607 | assert PERST# | already asserted at hand-off (EXP2409/2414) |
  | :612 | pwren on | `gP0d` write (smc-write) |
  | :614 | refclk | m1n1 PHY / port bring-up (pcie-up) |
  | :623 | ≥100 ms Tpvperl | seconds pass between smc-write and perst-release |
  | :628 | `PORT_PERST_OFF` | m1n1 `pcie.c:592` (pcie-up) |
  | :629 | pin release | perst-release |
  | :634 | 100 ms | perst-release (`settle_100ms`) |
  | :734 | `PORT_LTSSMCTL = START` | link |
  | :36 | wait link up ≤ 500 ms | link (poll every 10 ms) |

  Refclk runs before PERST# is released, which satisfies Tperst-clk.
  - One difference: Asahi deasserts the port register and the pin together.  Here the
    register is released inside `pcie_init` (pcie-up) and the pin one invocation
    later.  Between the two the device is held only by its pin, which is legal
    (PERST# held = in reset).
- Invocations (each one state-changing action; a new proxyclient process per line;
  the slot starts from a rebooted proxy, so the rail write is repeated in the same
  boot first):
  1. `read`: no write.
  2. `smc-write`: one SMC write, `gP0d = 0x800001`.  The SMC is attached and never
     stopped.
  3. `pcie-up`: m1n1 `pcie_init` only.  No shutdown.
  4. `perst-release`: one AP GPIO write.  Register `0x23c100260` ← old | 1 (DATA bit
     only; mode and pull bits unchanged), then 100 ms.
  5. `link`: one port write, `0x681000080` ← 1 (LTSSM start).  Then the tool polls
     LINKSTS bit 0 for up to 500 ms.  If the link is up: root-port bus numbers ← 1,
     fn0/fn1 config reads (ID, class, interrupt pin, capabilities), bus numbers
     restored.  No `pcie_shutdown`, so no controller-PHY reset.
- Attribution across invocations: every receipt starts with a read-only pre_state.
  - Fields: `rail_on_hint` = LINKSTS bit 3 clear (EXP2414 correlation, labelled a
    hypothesis), `pcie_init_done` = PORT_STATUS bit 0, PERST# level, CLKREQ pin
    (GPIO 150) mode/periph/level, link bit.
  - Each mode refuses to act (`REFUSED_STATE`, no write) unless the state left by the
    previous invocations is the expected one:
    - pcie-up: not yet initialised;
    - perst-release: rail on, init done, pin asserted;
    - link: init done, pin released.
  - Steps are fsync'd before and after, as in v2.
- Expected: link mode `BOTH_FUNCTIONS`: LINKSTS bit 0 = 1 within 500 ms, fn0
  `14e4:4425`, fn1 `14e4:5f69` (the IDs come from the C chip table).  fn0 interrupt
  pin and fn1 MSI capability are recorded (U-11).
- Failure: `LINK_DOWN` after 500 ms with the pin released.  The next single variable
  is then the CLKREQ# pin mux, if pre_state shows GPIO 150 not in periph 1 (Asahi
  `pcie_pins` pinmux 150/151/32 → function 1).  Also failures: `FAULT`, a reset during
  a step (the receipt names it), `REFUSED_STATE` (nothing written; read the pre_state).
- SSD shared domains (APCIE, IMX) at each step:
  - read, smc-write, perst-release, link: no PMGR call.  link touches only port-0
    registers and config space.
  - pcie-up: `pmgr_adt_power_enable("/arm-io/apcie")` (enables APCIE, APCIE_GP,
    PCIE_REF; enable only, no disable on t8103).  It also re-applies controller
    tunables and the PHY bring-up on a controller the SSD hangs off.  That is
    harmless only at the proxy, where the SSD is idle.
  - No step calls `pcie_shutdown`.
  - The full proxy reboot before any guest boot stays mandatory.
- No SMC stop anywhere.
- Recovery: full proxy reboot after the slot or after any reset.  If the proxy does
  not return, power-cycle to `Running proxy`.
- TTY: fix the usbmodem…43 logger (EXP2414 captured nothing) and start it before
  invocation 1.

---

## Tool v4 note (offline, 2026-11-14; not used by the scheduled WBT000c run)

- `gate()` now derives the APCIE bases from the live ADT instead of trusting the
  machine row.
  - Source: `/arm-io/apcie` `reg[]` translated through `/arm-io` ranges, with the m1n1
    `pcie.c` layout (shared regs by compatible: `apcie,t8103` → 6; then per-port
    blocks, first entry = port config; `pcie.c:157,329,337`).
  - It refuses (`GATE_REFUSED`, nothing written) if the row's `ecam_base`, `rc_base`
    or `port_base` differs.
  - On the EXP2398 ADT: ECAM 0x690000000, RC 0x680000000, port 0 0x681000000 (21 regs,
    3 ports, 5 per port).
  - The row is now only a cross-check, as the PERST# GPIO address already was.
- Evidence capture: at the proxy the m1n1 console arrives as `TTY>` lines in the
  proxyclient's stdout, not on the secondary usbmodem…43 endpoint.  Tee the tool's
  stdout into the evidence dir; it already prints the flushed STEP lines.

---

## WBT000c ACTUAL summary (architect, EXP2417, ledger e2641903; v3 from a81f5eb6)

- The four preparatory steps behaved as expected:
  - pcie-up rc 0, PORT_STATUS 0x2 → 0x1, LINKSTS 0x204 → 0xa9000200;
  - PERST# 0x76a02 → 0x76a03 (level 1).
- link: LTSSM start written, LINKSTS stayed 0xa9000200, `LINK_DOWN` after 510 ms, no
  reset.
- **New fact from the receipts:** the CLKREQ# pin (GPIO 150, periph 1) read level 1
  before the rail write and level 0 right after it (smc-write post_state), and stayed
  0.  The powered module asserts CLKREQ#, i.e. it requests the reference clock.  This
  confirms the rail independently of the LINKSTS bit-3 correlation.
- m1n1 console (`TTY>` lines, 3-pcieup.stdout.log): "Initializing t8103 PCIe
  controller", "5 reg entries per port", "Initializing port 0", "max speed = 2",
  "Initialized controller 0".

## Analysis: what Asahi does that m1n1 + our three writes do not (ranked)

1. **Per-port reference clock is never enabled on t8103 (strongest).**
   - Asahi `apple_pcie_setup_refclk` (`pcie-apple.c:508-541`) runs for every port
     before PERST# release (`:614`), on the port PHY at
     `rc + CORE_PHY_DEFAULT_BASE(port)` (`:52`, `:686-690`; ADT port reg +2 =
     0x680084000).  Sequence: `PHY_LANE_CTL |= CFGACC` (:515), `REFCLK0REQ` → ACK
     (:517-519), `REFCLK1REQ` → ACK (:526-527), clear CFGACC (:534),
     `PHY_LANE_CFG |= REFCLKEN` (bits 9|10, :536), `PORT_REFCLK |= EN` (0x810, :539;
     `t8103_hw.port_refclk` set, :166).
   - m1n1 does the per-port PHY clock request and the `0x200|0x400` (= REFCLKEN)
     writes only inside `if (type == APCIE_T602X)` (`src/pcie.c:566-588`), and writes
     `PORT_REFCLK` on no SoC.  On t8103 it requests clocks only on the controller PHY
     (0x680080000, `pcie.c:381-397`).
   - Consistent with the evidence: the module holds CLKREQ# low asking for a clock;
     without REFCLKEN/PORT_REFCLK the port drives none, and LTSSM cannot train.
2. **`/amfm function-pcie_port_control`** (live ADT: provider `/arm-io/apcie`, op
   `PrtC`, arg 0x3f).  macOS's wireless manager has a port-control hook that neither
   m1n1 nor Asahi uses.  Its meaning is unknown; it is the next candidate only if (1)
   is rejected.
3. **Clock-gate disable bits.**  Asahi clears `PORT_REFCLK_CGDIS` and
   `PORT_APPCLK_CGDIS` after link setup (`:698-703`).  That enables clock gating (a
   power feature), so it is not a training precondition.  It is dumped now, not
   written.
4. **PERST# register/pin split.**  Asahi releases both together after refclk
   (`:628-629`).  We release the register in pcie-up and the pin later.  Legal: the
   pin holds reset until released.  Low.
5. **LTSSM preconditions.**  Same `PORT_LTSSMCTL = START` write (`:734`).  Asahi
   additionally sets up port IRQs and RID2SID first (`:705-722`); neither is a
   link-training input.  Low.
6. **Rail key semantics / extra rails.**
   - `gP0d` is confirmed by CLKREQ# falling after the write.
   - The live ADT has no other wireless SMC or PMU GPIO: `/amfm` has only `reg_on`
     and `pcie_port_control`; `/arm-io/wlan` has only `function-sac`;
     `/arm-io/bluetooth` has `bootstrap_lock` and `int_timestamp`.
   - hci_bcm4377 uses no extra enable.
7. **Timing.**  Rail → PERST# release took seconds (≥ the 100 ms Tpvperl of
   `:623`); PERST# release → LTSSM took seconds (≥ the 100 ms of `:634`).  Not a
   candidate.

## WBT000d BEFORE — per-port reference clock (tool v5)

- WHY THIS HYPOTHESIS: (1) above.  The module requests a clock (CLKREQ# = 0 since the
  rail write, EXP2417), and m1n1 never enables the t8103 port refclk
  (`pcie.c:566-588` is T602X-only), while Asahi does (`pcie-apple.c:508-541`).
- Read-only discriminator, built into every pre/post_state from v5:
  - registers: port PHY `PHY_LANE_CFG` / `PHY_LANE_CTL` (0x680084000/4),
    `PORT_REFCLK` (0x681000810), `PORT_APPCLK` (0x681000800), `PORT_LTSSMCTL`,
    `PORT_LINKCMDSTS`, controller PHY control (0x680080000);
  - decoded: refclk REQ/ACK/REFCLKEN/port EN/CGDIS.
  - After pcie-up, `refclk_on = false` confirms the gap without any write.
  - The refclk mode refuses (writes nothing) if the dump shows refclk already on:
    that would reject the hypothesis.
  - All addresses come from the live ADT (`/arm-io/apcie` reg[], port block +0/+2,
    shared reg 2), cross-checked against the row.
- Single variable: mode `refclk`, the Asahi sequence above on port 0 only.
  - Writes in order: PHY_LANE_CTL CFGACC set; REFCLK0REQ (wait ACK ≤ 50 ms);
    REFCLK1REQ (wait ACK ≤ 50 ms); CFGACC clear; REFCLKEN; PORT_REFCLK EN.
  - Each write is read-modify-write and recorded old → new.
  - It stops with `REFCLK_ACK_TIMEOUT` and no further write if an ACK is missing.
- Sequence (rebooted proxy; one new proxyclient process per line; tee stdout,
  which carries the `TTY>` console, into the evidence dir):
  read → smc-write → pcie-up → **refclk** → perst-release → link.
- Expected:
  - pcie-up post_state shows `refclk_on = false`;
  - refclk → `REFCLK_ON` with both ACKs;
  - link → `BOTH_FUNCTIONS`: LINKSTS bit 0 within 500 ms, fn0 `14e4:4425`, fn1
    `14e4:5f69`, interrupt pin and MSI capabilities recorded.
- Failure:
  - `REFCLK_ACK_TIMEOUT` → the port PHY does not grant the clock; next look at
    controller PHY/refclk state (`CORE_RC_PHYIF_STAT` refclk bit, :43-44), read-only.
  - `REFCLK_ON` but `LINK_DOWN` → candidate (2), `pcie_port_control`, analysed
    offline before any write.
  - `REFUSED_STATE` → hypothesis rejected or out of order; nothing written.
- SSD shared domains:
  - refclk writes only port-0 registers: the per-port PHY 0x680084000 =
    `rc + 0x84000 + 0x4000*port` and port 0x681000810.  No controller PHY, no PMGR.
  - Other steps are as in WBT000c (only pcie-up enables `/arm-io/apcie` gates); no
    `pcie_shutdown`.
  - Full proxy reboot before any guest boot.
- No SMC stop.  Recovery: full proxy reboot; power-cycle to `Running proxy` if the
  proxy does not return.

---

## WBT000d ACTUAL summary (architect, EXP2426, ledger b4086ddc) — verified with the decoder

- pcie-up post_state: `refclk_on` false (LANE_CFG 0x0, PORT_REFCLK 0x100).
- refclk: CFGACC 0x35 → 0x8035; REFCLK0REQ → LANE_CFG 0x5 (ACK0); REFCLK1REQ → 0xf
  (ACK1), both ACKs at once; CFGACC cleared; REFCLKEN → 0x60f; PORT_REFCLK
  0x100 → 0x101.
- PERST# 0x76a02 → 0x76a03.
- link: LTSSM start, LINKSTS 0x99000001 at the first poll.
- fn0 `14e4:4425` class 0x028000 pin 1 (INTA); fn1 `14e4:5f69` class 0x028000 pin 2
  (INTB).  Both have caps PM 0x48, MSI 0x58, vendor 0x68, PCIe 0xac.
- No reset.  Verdict: CONFIRMED (refclk hypothesis).  U-11 closed: fn1 has an INTx
  pin.

## G1 BEFORE — m1n1 `WIFI_PCIE_LINK` build trains the link from P_PCIE_INIT alone (proxy-only)

- WHY THIS HYPOTHESIS: EXP2426 trained the link with exactly the sequence that
  `pcie_wlan.c` now performs inside `pcie_init`.  Only the actor changes (m1n1 instead
  of the proxy tool), plus the 100 ms delays of Asahi `pcie-apple.c:623,634`.
- Image: `.local/experiments/m1n1-wifi-link-590fa63b/m1n1-rst2abc-wifi-link.macho`,
  sha256 `590fa63b844c57451e0cad79334826366d4e1e6b3d4a83ab5e01afefa6a56eea`.
  - m1n1 `b7c1f1e0` (branch `wifi/port-refclk` on `ecc084da`); bench flags +
    `WIFI_PCIE_LINK=1`.
  - Build info: `m1n1-build-info.json` next to the image.
  - The default build of the same tree is byte-identical to the bench image
    `a6916e26`.
- Single variable: chainload this image at the proxy (as the TBX images were
  chainloaded, with the bench LLD wrapper), then the unchanged WBT000 probe.  Its
  `P_PCIE_INIT` now runs the rail, refclk, PERST# and LTSSM steps:

  ```bash
  python3 tools/wifi_bt/wbt000_apcie_probe.py --confirm-experiment WBT-G1 --machine j313 \
      --proxyclient <bench m1n1 proxyclient> --output <ev>/g1-probe.json --private-dir <ev>/private
  ```

  `wbt000_apcie_probe.py` sha256 `e6ae41a8…` (unchanged).  Tee stdout: the m1n1 console
  arrives as `TTY>` lines.
- Expected:
  - TTY: `pcie-wlan: rail on (SMC key 0x67503064 = 0x800001)`, then
    `pcie: Initializing port 0`, then `pcie-wlan: port 0 link up (LINKSTS 0x99000001)`
    or similar;
  - probe verdict `BOTH_FUNCTIONS` with fn0 4425 and fn1 5f69.
  - The probe's final `P_PCIE_SHUTDOWN` takes the port down again; that is fine at
    the proxy.
- Failure:
  - `pcie-wlan: … rail not touched` → ADT mismatch; nothing written to the SMC.
  - Refclk ACK timeout, or link not up → compare with EXP2426's per-step receipts.
  - A reset → TTY lines name the step.
- SSD: as WBT000c/d.  `pcie_init` (enable only), and port-0/PHY/GPIO/SMC writes; no
  controller PHY beyond what `pcie_init` always did.  Full proxy reboot before any
  guest boot.  The SMC session stays open until that reboot.
- Recovery: proxy reboot back to the bench image `a6916e26`; power-cycle if the proxy
  does not return.

---

## G1 / G1b ACTUAL summary (architect, EXP2430 / EXP2431)

- G1: the bench rebuild reproduced `590fa63b` (flag) and `a6916e26` (default).
  - TTY: `pcie-wlan: rail on (SMC key 0x67503064 = 0x800001)`, then
    `pcie-wlan: port 0 link up (LINKSTS 0xdb000001)`.
  - Probe verdict `BOTH_FUNCTIONS`; no reset.
- G1b: the link re-trained on a second `pcie_init`; COMMAND 0x0 on both functions.
  - wlan BAR0 mem64 non-prefetchable 0x10000, BAR2 0x800000.
  - bt BAR0 0x8000, BAR2 0x400000.
  - Bases 0; restore verified.

## G2-pre (U-14) BEFORE — pcie_init vs the SSD, proxy-only, read-only

- WHY: G2 runs `P_PCIE_INIT` before `hv_init`, and `map_pci()` then brings ANS up for
  the UEFI boot disk.  Whether the controller-level part of `pcie_init` (shared APCIE
  block) disturbs ANS must be known before a guest uses the disk.
- Image: `.local/experiments/m1n1-wifi-g2-2a67ed6c/m1n1-rst2abc-wifi-g2.macho`, sha256
  `2a67ed6c632972ce8ff7df97ed3885b587ccebbf4dd530a78a22bec45cbef865`, chainloaded at
  the proxy (the G1 image 590fa63b would do equally).
- Command:

  ```bash
  python3 tools/wifi_bt/wbt_ans_order.py --confirm-experiment WBT-G2PRE \
      --proxyclient <proxyclient of m1n1 ad86ba5c> --output <ev>/g2pre.json
  ```

  sha256 of `wbt_ans_order.py` is in the hand-off message.
- What it does:
  - reads LBAs 0, 1, 2, 34, 2048 of namespace 1 via m1n1 `nvme_read`: reference
    (no PCIe);
  - then `pcie_init` → `nvme_init` → read (the G2 order);
  - then a link re-train while ANS is up → read;
  - hashes must be equal; `pcie_shutdown` at the end.
  - No disk write, no flush, no MMIO write by the tool.
- Expected `SSD_UNAFFECTED`.  Failure: `SSD_DATA_DIFFERS` / `SSD_READ_FAILED` (G2 not
  allowed); a reset.
- Recovery: proxy reboot.

## G2 BEFORE — Windows enumerates the wireless functions (guest boot, wireless profile)

- WHY:
  - G1/G1b proved the link and the BARs at the proxy.
  - G2-pre proves the SSD unaffected (precondition).
  - The m1n1 + Mu wireless profile exposes the real APCIE as PCI segment 1 without
    changing segment 0.
- Single variable: the wireless launch profile, as one pair.
  - m1n1 `2a67ed6c` (WIFI_PCIE_LINK, segment-1 filter; proxyclient of ad86ba5c).
  - Mu `.local/experiments/MUWIFI001-7a51120e/J313_EFI-muwifi001.fd`, sha256
    `90b80bce918e4c969380cddea3038f6975b228d7bf64bb7f7227cae55d44c2ff`.
  - Launcher env `WOM1_WIFI_PCIE=1`, everything else as the normal ANS-DIRECT GPU
    profile.
  - Each half has its own offline proof:
    - m1n1: policy host test; default `a6916e26`; flag diff limited to
      pcie/hv/proxy + 3 new objects.
    - Mu: generator tests + iasl; default `ce17dea8`; DSDT and AGX SSDT unchanged.
- Expected:
  - launcher log: `HV: wireless profile: pcie_init rc=0`,
    `pcie-wlan: port 0 link up`, `HV: APCIE ECAM filter guest 0xbfe00000 -> phys
    0x690000000 …`, `HV: APCIE segment 1: …`;
  - unchanged emulator lines and UEFI boot from the emulated NVMe;
  - Windows `pnputil /enum-devices /connected` lists `PCI\VEN_14E4&DEV_4425` and
    `PCI\VEN_14E4&DEV_5F69`, both Code 28, with memory resources inside
    0xc0000000–0xc0ffffff, plus the root port (`PCI\VEN_106B&DEV_100C`) under PCI1;
  - SSD throughput, GPU, USB Ethernet/SSH unchanged.
  - Receipt: `p.hv_apcie_ecam_stats()` (or the first-drop TTY line) shows drops and
    clamps.  The expected drops are the bridge's DWC/vendor space.  `bme_masks` = 0
    for Code 28 devices.
- Interrupts and DMA are not involved:
  - no `_PRT`; the DART is unprogrammed;
  - a function cannot master before Command.BME, which resets to 0, and the filter
    masks it anyway;
  - pci.sys does not start a driverless (Code 28) devnode.
- Failure: bugcheck/hang; the emulator no longer boots; devices missing or outside the
  window; any change in SSD/GPU/USB/SSH; unexpected filter drops on bus 1.
- Rollback: bench m1n1 `a6916e26` + Mu `ce17dea8` (ANS recovery profile).

---

## G2-pre ACTUAL summary (architect, EXP2434, ledger c7478c54)

- Phase 1 (reference reads): fine.  BOOT_STATUS 0xde71ce55, CSTS 0x1.
- Phase 2 (G2 order: `pcie_init`, link 0xdb000001, then `nvme_init` and reads):
  hashes and ANS status identical.  **The G2 order is safe.**
- Phase 3 (`nvme_init`, then `pcie_shutdown` while ANS is up): `live_pcie_shutdown`
  never returned and the SoC reset.
- Cause from source (`pcie.c:742-774`): with no PMGR call, the only controller-level
  writes are `clear32(phy_base + APCIE_PHY_CTRL, CLK1REQ/CLK0REQ)` (:763-764).  They
  drop the APCIE controller PHY clocks, a block the SSD (APCIE_ST below APCIE)
  depends on.
  - `:762` clears RESET, which is a no-op (the same write `pcie_init` uses to release
    reset).
  - The per-port PERST/APPCLK writes (:757-758) also ran in WBT000/G1/G1b without a
    reset.  They include writes at physical 0x814/0x800 for ports without a bridge
    (`port_base` 0): a latent defect, but not the discriminator.
- Fixes:
  - `wbt_ans_order.py` v2 drops phase 3;
  - m1n1 `pcie/shutdown-ans-guard` 97714ab5 (image `ee6b4a9e`) refuses
    `pcie_shutdown` while storage is active and skips absent ports.  It is a
    separate change, not part of G2.

## BEFORE template rule (all Wi-Fi/BT steps, from EXP2434)

Every BEFORE lists, as its own line with its own verdict:

```
RISK shared-domain teardown: <none | step X tears down APCIE/IMX power, PHY or clocks>
     SSD state at that step: <ANS not initialised | ANS initialised -> step forbidden>
```

- A step that resets, gates or powers down a shared APCIE/IMX power domain, the
  controller PHY or its clocks (`pcie_shutdown`, PMGR disable/reset, PHY clock
  requests) while ANS is initialised is forbidden.  This holds at the proxy too.
- "Read-only" in a title applies only if every step in it is read-only; a tool that
  calls `pcie_init`/`pcie_shutdown` is a state-changing tool and its BEFORE says so.

## G2b BEFORE — PCI1._PRT for the root port (guest boot, wireless profile)

Cause (decoded from EXP2435 `reg-g2-vectors.txt`): the root port's
FilteredConfigVector asks for MSI (preferred, vector 0xFFFFFFFE) or a shared line
interrupt (alternative).  The guest has no MSI and PCI1 had no `_PRT` for device 0,
so the line could not be routed -> Problem 12.  No I/O or bus-number descriptor
exists; the memory window (0xd00000, align 0x800000) fits the 16 MiB window.

- Single variable: Mu image.  MUWIFI003 = Mu `wifi/pci1-g2b` 674f18cf (on 7a51120e):
  `PCI1._PRT { 0x0000FFFF, INTA, 0, 695 }`.  FD
  `.local/experiments/MUWIFI003-674f18cf/J313_EFI-muwifi003.fd`, sha256
  899004cc896f995b0ce00bf237f1d596a4a34b167d894f6f2e5c2c8bab5dcb8c.  Default
  gpu-direct FD still ce17dea8.
- m1n1: G2 image 2a67ed6c (ad86ba5c) with `WOM1_WIFI_PCIE=1`, or the print-only
  diagnostic 28495e57 (`wifi/g2-diag` 5d928b7e): lines "HV: APCIE ECAM stats …" and
  "HV: APCIE port LINKSTS … (accesses N)" at first access and at powers of two >= 64.
  Default m1n1 build still a6916e26.  vSPI 695 is not routed (no `WOM1_WIFI_PCIE_INTX`).
- Expected: root port started; `PCI\VEN_14E4&DEV_4425` and `DEV_5F69` listed (Code 28)
  with memory in 0xc0000000–0xc0cfffff.
- Failure: Problem 12 persists (collect the new vectors) or another problem code.
- Rollback: Mu MUWIFI001 or ce17dea8; m1n1 a6916e26.

```
RISK shared-domain teardown: none (pcie_init before hv_init; no pcie_shutdown, no PMGR disable)
     SSD state at that step: ANS not initialised at pcie_init; brought up later by map_pci
```
