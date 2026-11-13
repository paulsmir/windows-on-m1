# External display: hardware experiment drafts (BEFORE texts)

These are **drafts**, not ledger entries. None has run. Hardware testing of new
drivers starts only after the GPU result is within 5 % of macOS and the
architect session releases the bench; GPU work keeps priority on the bench.
When a run is scheduled, copy the draft into `investigation/EXPERIMENTS.md`
with a real ID and UTC time, fill every `<...>` field from `git` output and
`shasum -a 256` (never by hand), and add the AFTER entry when it ends.

Common fields for all drafts:

* Repository / branch: `public_windows` / `claude/driver-tb-extdisplay-3a73cc`
  (or its merge target), root commit `<git rev-parse HEAD>`, m1n1 gitlink
  `<git -C m1n1_windows rev-parse HEAD>`, Mu gitlink `<...>`, dirty-state
  `git diff | shasum -a 256`.
* Contract: `config/j313-tb-extdisplay.json`, ADT sha256
  `d1d057561a1add9b27471994541cf244b531540671bcbcaacbd31741eedfa733`.
  Re-run `tools/tb_extdisplay/extract_contract.py` on a fresh ADT dump first;
  any difference stops the run.
* Physical setup: one DisplayPort-alt-mode monitor or USB-C-to-DP cable
  (record make/model and whether it is a dock), connected to **port 1,
  left-front** only. Port 0 keeps the m1n1 proxy cable.
* Control planes: before asking the operator for anything, check Windows SSH
  (bounded timeout) and the proxy/vUART USB endpoints, per AGENTS.md.

---

## TBX-S0 - read-only HPM snapshot at the proxy

* Hypothesis: the J313 HPM on port 1 (I2C 0x3f) exposes the DP alternate-mode
  state (connection, orientation, pin assignment, HPD) in its status
  registers without any host command, at the source-verified addresses and
  bits of `config/j313-hpm-cd3217-candidates.json` (Asahi tipd, D1): STATUS
  bit 0/4, DATA_STATUS bits 8, 11:10, 14, 15, DP_SID_STATUS.

WHY THIS HYPOTHESIS:
1. The ADT gives the DP adapters (`atc1-dpphy`, `atc1-dpin*`) transport-type 5
   and lists 5 in `transports-supported` of both HPMs; with a native (not
   tunnelled) `atc1-dpphy`, the HPM firmware must negotiate DP alt mode.
2. m1n1 already reads/writes this controller over `/arm-io/i2c0` with the
   TI host-interface command mailbox (`CMD1` 0x08, `DATA1` 0x09, 9-byte
   `INT_EVENT1`), so the register file is the TI-family layout at least in
   part.
3. Asahi binds the same parts with the `apple,cd321x` variant of the TI
   `tipd` driver (fetched, 77cb8f2), which decodes DP state from DATA_STATUS
   and DP_SID_STATUS after a CD321x data-status interrupt (bit 10).

* Single variable: the physical state of port 1 (nothing / DP monitor
  plugged and powered / monitor unplugged again). No software variable.
* Build command: none (Python tool, no build).
* Launch command (J313 at `Running proxy`, no guest launched):
  `PYTHONPATH=m1n1_windows/proxyclient python3 tools/tb_extdisplay/stage0_hpm_readout.py --port 1 --label <state> -o .local/tbx/TBX-S0/port1-<state>.json`
  three times: `empty`, `monitor`, `empty-again`.
* Artifact: the tool itself, `sha256 <shasum tools/tb_extdisplay/stage0_hpm_readout.py>`.
* Expected checkpoint: all registers read without errors in all three
  states; at least one candidate DATA_STATUS/STATUS bit differs between
  `empty` and `monitor` and returns in `empty-again`; decode with
  `tools/tb_extdisplay/hpm_decode.py --show-hypothesis`.
* Failure criterion: any I2C error or short block (tool exit 2), or no
  difference between `empty` and `monitor` (then U6: the HPM needs host
  commands to enter DP mode - next step is source D1, not more hardware).
* Evidence: `.local/tbx/TBX-S0/*.json`, proxy console log.
* Recovery: nothing to recover - the tool cannot write (its bus wrapper
  raises on any non-read access, tested in `tests/test_tb_extdisplay.py`).
  If the proxy stops responding, power-cycle to `Running proxy`.

---

## TBX-S0b - macOS behaviour reference (operator boots macOS)

* Hypothesis: macOS on the same J313 drives the same monitor in DP alt mode
  through `AppleATCDPAltModePort` on `atc1` with a lane count and link rate
  that fix U3 and confirm the pin assignment seen in TBX-S0.

WHY THIS HYPOTHESIS:
1. The kernelcache contains `AppleATCDPAltModePort`, `AppleT8103ATCDPXBAR`
   and `AppleT8103TypeCPhy` with a DisplayPort interface.
2. The ADT routes `dispext0` to `atc0`/`atc1` through `display-crossbar0`.

* Single variable: none (observation only; same monitor and port as TBX-S0).
* Command (in macOS, read-only):
  `ioreg -lw0 -r -c AppleHPM > hpm.txt`,
  `ioreg -lw0 -r -c AppleATCDPAltModePort > dpalt.txt`,
  `ioreg -lw0 -r -c AppleDisplayCrossbar > xbar.txt`,
  `system_profiler SPDisplaysDataType > displays.txt`.
* Expected checkpoint: the monitor works; properties name the ATC port,
  lane count and link rate.
* Failure criterion: monitor dark under macOS (then the monitor/cable is
  unsuitable for all later stages; replace it).
* Evidence: `.local/tbx/TBX-S0b/*.txt` (check for serial numbers before
  committing anything derived from them).
* Recovery: reboot to the m1n1 proxy as usual (`osascript` restart, see
  operator notes); booting into macOS needs the operator.

---

## TBX-S1a - dcpext coprocessor services at the proxy (no monitor, no PHY)

* Hypothesis: on J313 the `dcpext` coprocessor boots from the proxy with the
  firmware iBoot loaded, and announces the iBoot, DPTX, DPTX-port and AV
  services on endpoints 0x20-0x2a, as m1n1's M2 `dcpext_iboot.py` expects.

WHY THIS HYPOTHESIS:
1. The J313 ADT has `/arm-io/dcpext` with an `iop-dcpext-nub` RTKit child,
   role DCPEXT and clock gates 0x191-0x193.
2. m1n1 proxyclient already drives the same coprocessor type through
   `DCPIBootClient` with endpoints 0x20/0x23/0x24/0x27/0x28/0x29/0x2a.

* Single variable: booting `dcpext` at the proxy (script
  `tools/tb_extdisplay/stage1a_dcpext_probe.py`, sha256 `<...>`). Nothing is
  plugged into the USB-C ports except the proxy cable.
* Launch: `PYTHONPATH=m1n1_windows/proxyclient python3 tools/tb_extdisplay/stage1a_dcpext_probe.py -o .local/tbx/TBX-S1a/services.json`
* Expected checkpoint: `booted: true`; endpoint 0x2a lists two
  `dcpdptx-port` services (port0/port1), 0x24 lists `dcpav`/`dcpdp`
  services, 0x23 lists the iBoot `disp0` service; `reset: DISPEXT_CPU0`.
  Resolves U7 (firmware present and running) and the service names U5 needs.
* Failure criterion: ASC boot timeout, exception, or no service on 0x2a; a
  `reset_error` means the PMGR device name differs (read it from the ADT and
  correct the script before any rerun).
* Evidence: `.local/tbx/TBX-S1a/services.json`, proxy console log.
* Recovery: the script stops the ASC and resets `DISPEXT_CPU0` in a
  `finally` block; if the proxy is wedged, power-cycle to `Running proxy`.
  The internal panel's `dcp` is not touched; no guest image or package is
  involved.

---

## TBX-S1 - m1n1-only external display at the proxy (no guest)

Prerequisites: TBX-S0 done; the `atc.c` DP sequence ported into m1n1 after
the D7 licence review; architect accepted D2; a proxyclient script or m1n1
build that implements the steps below, reviewed offline.

* Hypothesis: with `DISPEXT_CPU0` powered, `dcpext` started, `atc1-dpxbar`
  routed to DFP port 0, the ATC1 PHY in DP mode per the TBX-S0 pin
  assignment, and the DPTX remote-port word `0x8010`, the DCPEXT firmware
  trains the link and lights the monitor in a fixed mode.

WHY THIS HYPOTHESIS:
1. `dcpext` has an RTKit nub in the J313 ADT and is the only UFP of
   `display-crossbar0`; `atc1-dpphy` is its native DFP on port 1.
2. Asahi and m1n1 C agree on the DPTX remote-port encoding (core 0, atc 1,
   die 0, bit 15) and on the AP-call set the firmware uses during training;
   `axd_dptx` implements that model and is tested offline.
3. m1n1 contains code that drives M2 HDMI through `dcpext` + `dptx_port_ep.c`; only the
   PHY backend differs (ATC instead of lpdptx).

* Single variable: the external-display bring-up sequence (new m1n1 code or
  proxyclient script `<path>`, sha256 `<...>`); everything else is the
  current proxy state.
* Build command: `<make -C m1n1_windows ...>` or none for a proxyclient script.
* Launch command: `<PYTHONPATH=m1n1_windows/proxyclient python3 <script> --port 1 --mode fixed>`.
* Expected checkpoint (in order, each logged): RTKit hello from `dcpext`
  (U7); VALIDATE_CONNECTION echoes `0x8010` (U5); AP calls observed:
  activate, max lane count, link rate, drive settings, set active lane
  count > 0; DCP reports hot plug with a mode list; solid colour visible on
  the monitor.
* Failure criterion: no RTKit hello within 5 s; VALIDATE_CONNECTION mismatch;
  no AP calls within 2 s of SET_HPD; link result failure; any m1n1 exception.
* Evidence: `.local/tbx/TBX-S1/` proxy log, AP-call trace, photo of the
  monitor.
* Recovery: `dcp` stop (endpoint shutdown), PMGR reset `DISPEXT_CPU0`,
  ATC1 PHY back to USB mode (`usb_phy_bringup(1)` equivalent), then
  power-cycle to `Running proxy` if the proxy is wedged. No guest image, no
  package and no ESP change are involved, so no known-good artifact is at
  risk.

---

## TBX-S2 - Windows cold plug, fixed mode, second target

Prerequisites: TBX-S1 confirmed; architect-approved KMD changes 3.4 (1)-(4)
and broker extension 3.5 built as a hash-verified package and m1n1 image; the
preregistered GPU recovery profile available.

* Hypothesis: with the monitor connected before boot, the KMD reports two
  sources/children, the broker brings the external link up, and Windows
  shows a second display in the fixed mode while the internal panel and its
  present path are unchanged.

WHY THIS HYPOTHESIS:
1. TBX-S1 proves the hardware path independent of Windows.
2. `DxgkCbIndicateChildStatus` / `DxgkDdiQueryChildRelations` with
   `TypeVideoOutput` + `HpdAwarenessInterruptible` is the documented WDDM
   path already used by the KMD for the panel.

* Single variable: the external-display-capable package + m1n1 pair
  (`<package sha256>`, `<m1n1 sha256>`); monitor connected before boot.
* Build / install commands: per BUILD.md and the GPU package workflow.
* Expected checkpoint: Settings > Display lists two displays; the external
  one shows the desktop in the fixed mode; GravityMark/DWM on the internal
  panel unchanged within the perf gate.
* Failure criterion: bugcheck, TDR, DWM restart, internal panel regression,
  or no second display within 60 s of desktop.
* Evidence: receipts, ETL, dumps per the GPU experiment workflow.
* Recovery: GPU-development recovery profile (ordinary Code28), remove the
  exact experiment devnode/package; m1n1 back to the last-good image.
