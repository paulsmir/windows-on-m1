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
- Procedure (proxyclient, J313 at `Running proxy`):
  1. dump the ADT subtrees `/arm-io/apcie`, `/arm-io/apcie/pci-bridge0`,
     `/arm-io/dart-apcie0`, `/arm-io/wlan`, `/arm-io/bluetooth` and `/chosen` keys
     `mac-address-*` **into `.local/` only** (MACs and calibration are personal data,
     never committed; the evidence file records property names, lengths and hashes);
  2. `p.pcie_init()`; record the m1n1 console lines (`pcie: ... port 0 ...`);
  3. read `PORT_LINKSTS` (`port0 + 0x208`) and ECAM dwords at bus 1 dev 0 fn 0/1
     offset 0 (`0x690000000 + (1<<20) + (fn<<12)`), the class/revision dword (0x08),
     the interrupt line/pin dword (0x3c; pin = byte 0x3d) and the capability list
     from 0x34 (look for MSI id 0x05) — settles U-6/U-11 (does BT need MSI);
  4. `p.pcie_shutdown()`.
- Expected: LINKSTS bit 0 = 1; fn0 dword `0x442514e4`, fn1 dword `0x5f6914e4`.
- Failure criterion: link timeout in `pcie_init` or all-ones config reads → rail off,
  next step is the SMC `pwren` experiment (WBT000b), not a guest experiment.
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
