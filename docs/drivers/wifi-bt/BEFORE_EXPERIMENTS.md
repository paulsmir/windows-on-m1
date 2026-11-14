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
