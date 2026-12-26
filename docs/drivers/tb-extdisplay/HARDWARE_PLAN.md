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

### Reading the TBX-S0 result: what kind of dock is it (2026-11-13)

The operator's first monitor path is a USB-C dock with an HDMI output
(model unknown). The `monitor` snapshot of port 1 decides what it is
(bits from `config/j313-hpm-cd3217-candidates.json`, decoded by
`hpm_decode.py`; STATUS bit 0 = plug present in every case below):

| DATA_STATUS (0x5f) | Dock type | Consequence |
|---|---|---|
| bit 8 DP = 1, pin (bits 11:10 with bit 5) = **D**, bit 5 USB3 = 1 | DP alt mode, 2 DP lanes + USB 3 hub (the common hub-dock design) | our path; display limited to 2 lanes (see DESIGN 2.7) |
| bit 8 DP = 1, pin = **C** (or E), bit 5 = 0 | DP alt mode, 4 DP lanes, hub on USB 2 only | our path; full bandwidth, USB 2 devices only |
| bit 8 = 0, bit 4 USB2 and/or bit 5 USB3 = 1, bits 16/23 = 0 | no alternate mode: DisplayLink-type (USB graphics) dock, or HDMI not powered | no display work from us; needs the vendor's USB display driver for Windows on Arm (not this project); the hub still works through the USB session |
| bit 16 Thunderbolt = 1 or bit 23 USB4 = 1, bit 8 = 0 | Thunderbolt / USB4 dock | not usable for display (DESIGN 3.7); USB only if the dock falls back |
| bit 8 = 1 but bit 15 HPD = 0 with the monitor on | DP alt mode, converter not reporting a sink yet | repeat with the monitor powered; see DESIGN 2.7 (HPD of a converter) |

Record the dock model, its USB-C label, and whether its HDMI side is HDMI
1.4 or 2.0 (box or spec sheet).

---

### TBX-S0 results (2026-11-13, run by the implementer; ACTUAL in EXPERIMENTS.md on gpu/memory-latency)

* **EXP2400 (proxy): INCONCLUSIVE for DP.** All port-1 snapshots identical
  with and without the dock: STATUS 0x10000000 (no plug), DATA_STATUS 0,
  POWER_STATUS 0, INT_EVENT1 bit 0 pending; POWER_STATE (0x20) = 0x07 on both
  ports (S0 would be 0); port 0 read live values (read path works). The dock
  stayed unpowered: at the proxy, port 1 does not attach a partner.
* **EXP2396 (USB session's observer, guest run, same dock):** port 1
  STATUS 0x108282ff, DATA_STATUS 0x00008573, POWER_STATUS 0x000d, INT 0x400.
  Decoded (`hpm_decode.py`, all fields verified-source): plug present,
  connected with Ra, **flipped**, source + DFP, PP_5V0 switch OUT (the J313
  powers the dock), DP connection, **pin assignment D** (bits 11:10 = 1 with
  USB3 = 1), **HPD high**, no IRQ_HPD, USB2 + USB3, no Thunderbolt/USB4;
  interrupt cause = data-status update. **The dock is a DP-alt-mode dock,
  2 DP lanes + USB 3**; DESIGN 2.7 (no 4K60 on pin D) applies. Kept as a
  regression case in `TestHpmObservedDock`.

### TBX-S0c - bring port 1 up at the proxy (owner: USB session)

**Superseded tool note (2026-11-13):** the USB session runs this step with
its own tool `tools/usb/pc_ssps_s0c.py` (its branch, commit e1caf59f; BEFORE
in `docs/drivers/usb/BEFORE-DRAFTS.md`), because m1n1 proxyclient's
`hw/i2c.py` leaves the I2C controller disabled (CTL ENABLE=0) and changes its
clock divider, while that tool drives the bus as m1n1's C `i2c.c` does. Its
snapshots include every register of the TBX-S0 map, RX_IDENTITY_SOP 0x48
included. `tools/tb_extdisplay/stage0c_hpm_s0.py` is withdrawn (not to be
run). For the same reason, further HPM reads at the proxy use the USB
session's tool rather than `stage0_hpm_readout.py`.

Ordering rule for TBX tools: a readout through proxyclient `hw/i2c.py`
leaves the I2C controller disabled, so it runs only after any tool that uses
the m1n1-style I2C path in the same proxy session.

Correction to evidence item 1 (USB session, relayed by the architect): m1n1
does send `SSPS 0` in `usb_init` (`tps6598x_powerup`), and EXP2400's non-zero
INT_MASK1 on both controllers shows that this power-up did not complete in
the stage-1 proxy (m1n1 masks the interrupts right after it). The hypothesis
below is unchanged.

Proxy-only display steps (TBX-S1, TBX-S1p) need port 1 attached and the
dock powered, as the guest-era boot has it.

* Hypothesis: at "Running proxy" the port controllers are not in system
  power state S0, so the free port neither sources VBUS nor attaches; one
  `SSPS` (data 0) to the port-1 controller makes it attach the dock.

WHY THIS HYPOTHESIS:
1. EXP2400 reads POWER_STATE 0x07 on both controllers, while S0 is 0 (tipd
   `TPS_SYSTEM_POWER_STATE_S0`); m1n1's `usb_init` sends `SSPS 0`, so the
   state changed after that (or the command failed: the "!CMD" defect).
2. In the guest-run boot (EXP2396) port 1 sources 5 V (PP_5V0 OUT) and
   attaches; neither m1n1's guest path nor `hv_usb_typec` sends a role
   command (only the IRQ-mask restore in `hv_init`).
3. m1n1's own `proxyclient/experiments/i2c.py` sends `SSPS 0` to both
   controllers and then `SWDF`/`SWSr` (swap to DFP / to source) - the same
   need at the proxy.

* Single variable: one `SSPS 0` to the port-1 controller (I2C 0x3f), sent
  only if 0x20 reads non-zero, by `tools/tb_extdisplay/stage0c_hpm_s0.py`
  (bounded CMD1 poll, "!CMD" = 0x444d4321; its bus wrapper refuses any other
  write). Dock and monitor attached to port 1, proxy cable on port 0.
* Launch: `PYTHONPATH=m1n1_windows/proxyclient python3 tools/tb_extdisplay/stage0c_hpm_s0.py --port 1 -o .local/tbx/TBX-S0c/port1.json`
  (snapshot before, 0x20, SSPS 0 if needed, 1 s, 0x20, snapshot after with
  RX_IDENTITY_SOP 0x48 = dock VID/PID; exit 2 if the command fails).
* Expected: POWER_STATE 0; STATUS plug present, PP_5V0 OUT; DATA_STATUS as
  EXP2396 (DP, pin D, HPD); the dock's light on.
* Failure criterion: no change -> next run (separate variable): `SWSr`
  then `SWDF` on 0x3f, as m1n1's experiment does.
* Recovery: power-cycle to `Running proxy` (the controller resets with the
  machine); no guest involved.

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

### TBX-S0c result (EXP2408, 2026-11-14) - checked against `hpm_decode`

Writes exactly DATA1 <- 01 00 and CMD1 <- 04 'SSPS'; SSPS done in 4.1 ms.
POWER_STATE 0x07 -> 0x00 at once; plug at ~350 ms (STATUS 0x108240ef), PD
contract at ~820 ms (0x108280ef, POWER_STATUS 0x0d), DP configured at
~1160 ms (DATA_STATUS 0x571), HPD at ~2430 ms (0x8571). Final decode
(`hpm_decode.py`): plug present, conn state 7, **not flipped** (EXP2396 was
flipped: the cable was turned between the runs), source + DFP, USB2 + USB3,
DP connected, **pin D**, HPD high, no TBT/USB4. RX_IDENTITY_SOP: partner USB
VID 0x0B05, PID 0x2003 (the dock; vendor name from the USB-IF list not
checked locally). **CONFIRMED: SSPS 0 is the missing condition at the proxy.**

---

## TBX-S1b - ATC PHY of port 1 into DP alternate mode (proxy, no guest)

* Hypothesis: with port 1 attached in DP alt mode pin D (TBX-S0c), the
  ported Asahi PHY sequence (`atcphy_set_mode(USB3_DP, flipped)`) puts the
  ATC1 PHY into USB3+DP, as the atc.c tables say, without disturbing the
  proxy on port 0 or the port controller's attachment.

WHY THIS HYPOTHESIS:
1. EXP2408 shows DP configured with pin D and HPD high at the proxy once
   SSPS 0 is sent; DP lanes need the PHY in USB3_DP mode next.
2. The PHY code is Asahi's atc.c sequence (BSD-2-Clause import, host-tested
   in `atcphy_test`), driven from ADT regions checked against the live ADT.
3. The m1n1 op shuts down port 1's USB iodev and holds DWC3 in reset first,
   so the dwc3-apple rule (no mode change under a running DWC3) holds.

* Single variable: the ATC1 PHY mode change (one m1n1 request).
* Image: m1n1 branch `tbx/s1b-atcphy-proxy` b2595a19 (on the USB session's
  `usb/port-dev` 35e9e2a7), macho
  `driver-tb-extdisplay-3a73cc/.local/tbx/TBX-S1b/m1n1-tbx-s1b-b2595a19.macho`,
  sha256 d679e63cf206184400586c918a64d5ba3586df80b744c896035f3160fb828b9a
  (built on the Mac with clang + /tmp/agx-lld-dir lld; `librust.a` reused
  from `.local/build-worktrees/exp242-m1n1`, sha256 08a72764…bf29b, because
  `cargo` is not installed; rust/ unchanged since fb28c696 in both trees).
* Image correction (2026-11-14, before any run): b2595a19 is wider than the
  bench. It carries the whole USB line (hv.c, observer, hv_usb_typec, the
  tps6598x fix in the default usb_init path, the kboot_atc refactor) and
  lacks the RQ-2 commits. The narrow replacement is m1n1 `tbx/bench-atc` =
  bench 4215928f + a29b77bc (atcphy import) + d4b62694 (API names) +
  85a73e90 (op 0x1400/0x1401), built with the bench flags
  (`AGX_LOCAL_RESERVE_V2=1 IOMFB_FULL_OWNER=1 AGX_BROKER_LOCK_SPLIT=1
  AGX_SCANOUT_TWO_LAYERS=1`); reference macho sha256 09383276…943274
  (local build, reused librust.a; the executor rebuilds). Architect
  decision 2026-11-14: S1b (EXP2415) runs alone on the executor-built
  85a73e90 image (sha 39f8f023…); TBX-S1c is a separate slot on its own
  image, which repeats S1b as its precondition.
* Tool: `tools/tb_extdisplay/stage1b_atcphy_dp.py`, sha256
  ce46537fe0d862d173ac92e6c452d6cb833d82efd0d56a1f9c9cb7a147622e8f.
* Order in one proxy session (operator: dock + monitor on port 1 / left-front):
  1. chainload the image: `PYTHONPATH=<tbx m1n1>/proxyclient python3 <tbx m1n1>/proxyclient/tools/chainload.py .local/tbx/TBX-S1b/m1n1-tbx-s1b-b2595a19.macho`;
  2. TBX-S0c again with the USB session's tool (the chainloaded m1n1 runs its
     own usb_init) -> port 1 attached, snapshot JSON;
  3. `PYTHONPATH=<tbx m1n1>/proxyclient python3 tools/tb_extdisplay/stage1b_atcphy_dp.py --port 1 --s0c-json <S0c JSON from step 2> -o .local/tbx/TBX-S1b/port1.json`;
  4. read the port controller once more with the USB session's tool
     (attachment, DP, HPD unchanged).
* Allowed writes: step 3 issues one proxy request, 0x1400 (ATC instance 1,
  mode 3 = USB3_DP for pin D or 6 = DP for C/E, flipped from the S0c
  STATUS bit 4). Inside m1n1 that request writes only: USB iodev 1 shutdown
  (usb-drd1 DWC3), the pipehandler AON/override/mux registers of usb-drd1,
  the USB2 PHY and the ATC1 core / axi2af / lpdptx regions as atc.c does for
  the mode (tunables from the ADT, eFuse trims). The script itself only
  reads (`p.read32` of crossbar 0x4c, lane mode 0x48, power 0x20000).
  Refused: the proxy's own port (returns -1001).
* Expected checkpoint (exit 0, verdict PASS): request returns 0; crossbar
  protocol 0x10 (not flipped; 0x11 flipped), DP_BOTH_PMA clear, lane mode
  0x489 (lane 0 USB3, lane 1 DP; 0x252 flipped), PHY_RESET_N set; proxy on
  port 0 alive; step 4 still shows plug present, DP, pin D, HPD high.
* Failure criterion: any non-zero return (-1000 instance, -1001 proxy port,
  -1002 ADT binding, negative errno from atcphy), a register mismatch,
  proxy loss, or the dock detaching.
* Evidence: `.local/tbx/TBX-S1b/port1.json`, m1n1 console (TTY) log with
  the "TBX: atc-phy1 mode ..." line, the step-2/step-4 snapshots.
* Recovery: full proxy reboot (`p.reboot()`), then the usual AT_PROXY
  recovery before any guest boot. Port 1 USB stays down until then.
* Open for this step: U13 (tunable/eFuse order) - a mismatch would show as
  lane quality at TBX-S1c, not here.

## TBX-S1c - DPTX connect on dcpext through the ATC PHY (proxy, no guest)

Design and the panel-path proof: `S1C_DPTX_BACKEND.md`.

* Hypothesis: after TBX-S1b (ATC1 PHY in USB3+DP, pin D) in the same boot,
  the `dcpext` firmware accepts a DPTX CONNECT to remote port `0x8010`
  (m1n1 C encoding: core 0, DFP = ATC 1, die 0, connected bit 15), echoes
  the word back with `unk 0x100`, accepts REQUEST_DISPLAY and SET_HPD 1,
  and our ATC DPTX backend answers its PHY AP calls (max lanes 2).

WHY THIS HYPOTHESIS:
1. TBX-S1a (EXP2397 rerun) booted `dcpext` at the proxy and saw
   `dcpdptx-port-epic0/1` on endpoint 0x2a and `disp0-service` on 0x23: the
   services this step talks to are running.
2. m1n1's C DPTX code (`dptx_port_ep.c`) is the path m1n1 uses for the
   same firmware family on M2 machines (HDMI through `dcpext` and a
   standalone PHY); only the PHY behind it changes here. The proxyclient
   experiment uses another remote-port encoding (U5); the firmware's echo
   check in `dptxport_connect` tells the two apart.
3. Asahi's atc.c DP phy_ops define the PHY side completely for this mode:
   lanes fixed by the alt mode (2 for USB3+DP), link rate via
   `atcphy_dp_configure`; that is what the ATC backend implements
   (host test `dptx_phy_test`).

* Single variable: one m1n1 request, P_TBX_DCPEXT_CONNECT (0x1402). Slot
  after the EXP2415 (S1b) verdict; in the S1c session, S1b is repeated
  first as a precondition (same tool, same expected registers), not as a
  second variable.
* Image: m1n1 `tbx/bench-atc` 5327f103 = 85a73e90 + a2bb4c7b (backends,
  op 0x1402) + 5327f103 (RTKit deadline, raw CONNECT reply), bench flags
  as S1b. The executor rebuilds and checks `git diff 85a73e90..5327f103`
  (expected files: `src/dcp/dptx_phy*.{c,h}`, `src/dcp/dptx_port_ep.{c,h}`,
  `src/atcphy_adt.{c,h}`, `src/tbx_atc_proxy.c`, `src/tbx_dcpext.{c,h}`,
  `src/display_ext.{c,h}`, `src/rtkit.{c,h}` (one added function),
  `src/proxy.{c,h}`, `Makefile`, `tests/dptx_phy_test.c`,
  `tests/dptx_phy_host_shim.h`, `tests/run_host_tests.sh`). Panel objects
  `dcp.o`/`display.o` disassemble identically to 85a73e90; `rtkit.o`
  differs only by `rtkit_set_deadline`. Local reference macho
  `driver-tb-extdisplay-3a73cc/.local/tbx/TBX-S1c/m1n1-tbx-s1c-5327f103.macho`,
  sha256 3390709afce58bf0c6dbeda5b86d7b5005608e7a4d3a655131f5ffac947eaac4
  (reused librust.a; the executor records its own hash).
* Tool: `tools/tb_extdisplay/stage1c_dcpext_connect.py`, sha256
  9f557cfe452933b806a09de1bfac1118554136d7ce91945f814ac2349e42c26e.
* Panel guard (read-only, in the tool around the request): the regions
  the external display node shares with the panel's `disp0` are taken
  from the live ADT (J313: 0x23b3d0000 size 0x4000, 0x23b738000 size
  0x1000, 0x23bc3c000 size 0x1000). Each is read twice before 0x1402,
  100 ms apart; words that differ between those two reads are volatile
  (counted, ignored). Each is read once more after the request. The reads
  are 32-bit, through m1n1 `memcpy32` (exception-guarded) into a RAM
  buffer. They are on blocks the live panel is already using; a register
  with read side effects in them is a stated, accepted risk: every slot
  ends with a full proxy reboot and the recovery-boot panel check.
* Outcome "guard damaged it": if the proxy or the m1n1 picture is lost
  after the "before" reads and before 0x1402 was sent (the tool prints
  "guard before-reads done" first), the slot ends there with that outcome.
  Next time, the guard is narrowed to the words that are neither 0 nor
  0xffffffff in a dump taken beforehand.
* Order in one proxy session (dock + monitor on port 1 / left-front):
  1. chainload the S1c image;
  2. TBX-S0c with the USB session's tool -> port 1 attached;
  3. precondition: TBX-S1b `stage1b_atcphy_dp.py --port 1 --s0c-json <step 2> -o .local/tbx/TBX-S1c/s1b-precondition.json`;
  4. only if step 3 is PASS: `PYTHONPATH=<tbx m1n1>/proxyclient python3 tools/tb_extdisplay/stage1c_dcpext_connect.py --port 1 --s1b-json .local/tbx/TBX-S1c/s1b-precondition.json --pump-ms 3000 -o .local/tbx/TBX-S1c/port1.json`;
  5. port controller read once more with the USB session's tool.
* Precondition criterion: step 2 must show plug, DP and pin D, and step 3
  must return PASS with the same registers as EXP2415 (crossbar 0x10/0x11,
  lane mode 0x489/0x252, PHY_RESET_N). Otherwise do not run 0x1402: record
  "precondition not met", reboot, stop the slot. The tool refuses itself
  when the S1b JSON is not PASS or names another ATC instance.
* Allowed writes: the complete list, with the proof that none touches
  `disp0`, its DARTs or SIDs, PCIe, ANS or SMC, is in
  `S1C_DPTX_BACKEND.md` section 3.7. In short:
  * PMGR targets ACTIVE for `RMX` (shared with the panel, already ACTIVE),
    `DISPEXT_FE`, `DISPEXT_CPU0`, `ATC1_USB_AON`, `ATC1_COMMON`;
  * `dart-dcpext` (0x27130c000, SID 0) and `dart-dispext0` (0x271304000,
    SID 0), plus page tables in their own `pt-region`;
  * `dcpext` ASC/mailbox (0x271c00000);
  * on the ATC1 PHY, only through SET_LINK_RATE.
  
  No crossbar register is written (U16).
* Expected result, accepted outcomes (exit 0, verdict PASS when stage
  DONE, no deadline, `max_lanes` 2, DFP field 1, CONNECT reply target ==
  sent 0x8010, REQUEST_DISPLAY and SET_HPD 0):
  - `CONNECT_NO_AUX`: no link-rate call, no modes. This is expected
    without the crossbar route (U16): the firmware takes the connection,
    but the sink's AUX is not reachable through an unrouted `atc1-dpxbar`.
  - `CONNECT_AP_CALLS`: activate / lane count / link-rate calls arrive.
  - `CONNECT_AUX_MODES`: iBoot HPD with modes.

  The reply's `unk` and m1n1's `connect_ret` are recorded. m1n1 C requires
  `unk` 0x100; Asahi sends 0 and accepts any value, so this is not a
  criterion.
* Failure criterion:
  - request return < 0, with `stage` naming the first failing step;
  - `deadline_hit` (RTKit deadline: 5 s boot budget + pump + 2 s);
  - CONNECT not echoed (U5: next, the proxyclient word);
  - **stop**: any non-volatile word of a shared region changed across the
    request (`panel_guard.changed_count` > 0; verdict FAIL, the first 32
    addresses listed). Do not continue the slot; reboot;
  - proxy loss, a panel change, or the dock detaching.
* Evidence: `.local/tbx/TBX-S1c/port1.json` (decoded result v2, outcome),
  `s1b-precondition.json`, m1n1 console ("TBX: dcpext ..." line with
  sent/resp/unk), `panel_guard` in the JSON (regions, volatile words,
  changed words), the step-5 snapshot.
* Recovery: `p.reboot()` is a watchdog SoC reset (m1n1 `reboot` ->
  `wdt_reboot`), which resets `dcpext`, its DARTs and the PMGR domains;
  then the usual AT_PROXY recovery. On an error mid-op nothing is torn
  down on purpose (the firmware may still DMA into its buffers); the op
  refuses a second call (-1100).
* Panel check after the slot, whatever the outcome: the ordinary recovery
  boot (AT_PROXY recovery into the normal Windows profile) must show the
  built-in panel as usual. Record it in the ACTUAL. A panel defect there
  is attributed to this slot until shown otherwise.
* Next, by outcome:
  - `CONNECT_NO_AUX` or `CONNECT_AP_CALLS`: TBX-S1c2 (crossbar route,
    below; our own code from the facts in S1C_DPTX_BACKEND 3.7, no text
    taken from the Asahi driver).
  - `CONNECT_AUX_MODES` without a route: S1c2 is not needed; go to TBX-S1
    (mode set and a swap).
  - No echo: the U5 alternative encoding.

## TBX-S1c2 - display-crossbar route for ATC1, then the S1c measurement (proxy, no guest)

Runs only after the TBX-S1c verdict, and only if S1c did not reach
`CONNECT_AUX_MODES` without a route. S1c result (EXP2418): CONNECT echoed
(`unk` 0), REQUEST_DISPLAY -110, one ACTIVATE, no lane-count or link-rate
call, no HPD or modes. Analysis in S1C_DPTX_BACKEND 3.9.

* Hypothesis: routing UFP state 0 (`dispext0`, from `dcpext`'s
  `dp-switch-ufp-endpoint`/`-port`) to the native DP PHY input of
  `atc1-dpxbar` (`atc1-dpphy` `dp-switch-dfp-port` 0) lets the `dcpext`
  firmware reach the sink. S1c's connect would then progress beyond its
  S1c outcome, to AP calls and iBoot HPD with modes.

WHY THIS HYPOTHESIS:
1. EXP2418: the firmware accepted CONNECT (echo 0x8010) and issued
   ACTIVATE, then nothing: no SET_ACTIVE_LANE_COUNT or SET_LINK_RATE, which
   follow the sink's DPCD read over AUX, and no HPD or modes after 3 s. The
   pipe, the firmware and the PHY respond; the link to the sink does not.
   The -110 is explained separately, by m1n1 parking AP calls during the
   500 ms command wait (S1C_DPTX_BACKEND 3.9, item 1).
2. The J313 ADT places a per-ATC crossbar between `dispext0` and
   `atc1-dpphy` (`dpxbar-parent`, `dp-switch-parent` links). Asahi's DCP
   driver selects that mux before CONNECT (`mux_control_select` at probe),
   and m1n1 had no crossbar code.
3. The register sequence is documented (S1C_DPTX_BACKEND 3.7) and
   host-tested as our own plan (`tbx_dpxbar_plan_test`).

* Single variable (against the S1c slot): the crossbar route, one m1n1
  request P_TBX_DPXBAR_ROUTE (0x1403). The S1c op that follows is the
  measurement, unchanged.
* Image: m1n1 `tbx/bench-atc` 709b939f = 5327f103 + 5a11d6c2 (route op)
  + 709b939f (v3 timing stamps in the S1c result: diagnostic only, no
  behaviour change). The executor rebuilds with the bench flags and checks
  `git diff 5327f103..709b939f`. Expected files:
  `src/tbx_dpxbar{,_plan}.{c,h}`, `src/tbx_dcpext.{c,h}`,
  `src/dcp/dptx_phy.{c,h}`, `src/proxy.{c,h}`, `Makefile`,
  `tests/tbx_dpxbar_plan_test.c`, `tests/dptx_phy_test.c`,
  `tests/dptx_phy_host_shim.h`, `tests/run_host_tests.sh`. Panel objects
  `dcp.o`, `display.o` and `rtkit.o` disassemble identically to 5327f103.
  Local reference macho
  `driver-tb-extdisplay-3a73cc/.local/tbx/TBX-S1c/m1n1-tbx-s1c2-709b939f.macho`,
  sha256 252799f0e8de8d0631c156ee62babfe49a37c94c21539af0303006fbf57b6ead
  (clean checkout of 709b939f, BUILD_TAG "709b939f", reused librust.a).
  Correction: the earlier reference hashes in this file and in
  S1C_DPTX_BACKEND (09383276, 69e23bb5, 3390709a, ed5be870, d839ed5a)
  came from builds made before the commit. Their BUILD_TAG was the parent
  commit plus "-dirty", which shifts .rodata, so they differ from a clean
  build of the named commit. The code is the same; the executor's rebuild
  is authoritative. `tbx/bench-atc` HEAD c8797f2f adds a test only; the
  image stays 709b939f.
* Tools:
  - `tools/tb_extdisplay/stage1c2_dpxbar_route.py`, sha256
    724d1a6a433b8019e7c4fe7f99a3114b948f42a5fde3f79aee80f6eb011c0a82;
  - `tools/tb_extdisplay/stage1c_dcpext_connect.py`, sha256
    c100f5a4703edd870682b046e8ca250f860308bb5df57f2fc921bdb1cbdcb8ea
    (result v3; host timeout raised above the op deadline; writes
    `<output>.pending.json` before sending).
  - On a host-side failure after sending, both print the command and exit
    3. Never resend; run the same command with `--recover` (read-only:
    result block, and for S1c the guard's after-reads).
* Order in one proxy session (dock + monitor on port 1):
  1. chainload the S1c2 image;
  2. TBX-S0c (USB session's tool);
  3. S1b precondition -> `.local/tbx/TBX-S1c2/s1b-precondition.json`, criterion as in S1c;
  4. only if step 3 is PASS: `stage1c2_dpxbar_route.py --port 1 --s1b-json .local/tbx/TBX-S1c2/s1b-precondition.json -o .local/tbx/TBX-S1c2/route.json`;
  5. only if step 4 is PASS: `stage1c_dcpext_connect.py --port 1 --s1b-json .local/tbx/TBX-S1c2/s1b-precondition.json --pump-ms 3000 -o .local/tbx/TBX-S1c2/connect.json` (panel guard included); after an exit 3, the same command with `--recover`;
  6. port controller read with the USB session's tool.
* Allowed writes (step 4):
  - PMGR targets of `usb-drd1`'s power set: `ATC1_USB_AON`,
    `ATC1_COMMON`, `ATC1_USB`. They are already ACTIVE since m1n1's
    `usb_init`; Asahi's crossbar node sits in `ps_atc1_usb`.
  - Read-modify-writes of `atc1-dpxbar` (0x50304c000) at offsets 0x000,
    0x004, 0x008, 0x020, 0x028, 0x02c, 0x040, 0x048, 0x04c, 0x050, 0x060,
    0x070 and 0xc00 (19 steps).
  - Reads of 0x000..0x070 and 0xc00 before and after, and of 0x800..0x848
    after.
  - Nothing else: no ATC0 crossbar, no PHY, no DCP. Step 5 is the S1c
    write list.
* Time bounds: no polling. One 10 µs delay; the PMGR polls are 10 ms
  each. Step 5 has the S1c deadline.
* Expected checkpoint: step 4 PASS, meaning stage DONE, base 0x50304c000,
  DFP 0, state 0, and every control bit of the plan present afterwards
  (selector fields 0/0, DFP/UFP enables, FIFO and output enables, clocks,
  N clocks ungated, tunable 0). Step 5 then shows link training that
  EXP2418 lacked: at least one SET_ACTIVE_LANE_COUNT or SET_LINK_RATE
  (`rate_calls` > 0, `t_rate_us` set), ideally `CONNECT_AUX_MODES`. Recorded
  either way: the v3 timing, i.e. whether `t_activate_us` falls inside
  [`t_connect_us`, `t_request_done_us`] (AP call parked during the
  REQUEST_DISPLAY wait) or after it. REQUEST_DISPLAY -110 alone is not a
  failure.
* Failure criterion:
  - Step 4 stops: `CHECK` means the DFP was already enabled (a route
    exists; record and stop); `CONFIG`/`POWER` means an ADT or PMGR
    failure.
  - A control bit is missing after the plan.
  - Proxy loss, or the panel guard stops in step 5.
  - Step 5 still shows only ACTIVATE (no lane-count or link-rate call, no
    modes), as in EXP2418: the route is not the missing piece and the
    verdict rejects this hypothesis. The next single variable is then
    answering parked AP calls inside the AFK command wait (S1C_DPTX_BACKEND
    3.9, item 1), an m1n1 change with the panel proof.
* Evidence: `route.json` (control registers before/after, status mirrors),
  `connect.json`, `s1b-precondition.json`, m1n1 console ("TBX: dpxbar
  ..." and "TBX: dcpext ..." lines).
* Recovery: `p.reboot()` (watchdog SoC reset; it also resets the
  crossbar). Then the ordinary recovery boot with the panel check, as in
  S1c.

## TBX-S1c3 - answer AP calls inside the AFK command wait (proxy, no guest)

Next proxy slot after EXP2427 (S1c2: route PASS, connect picture
unchanged, so the route is ruled out as the cause).

* Hypothesis: when m1n1 answers the firmware's AP calls while
  CONNECT/REQUEST_DISPLAY/SET_HPD wait for their replies, REQUEST_DISPLAY
  completes and the firmware goes on to configure the link.

WHY THIS HYPOTHESIS:
1. EXP2427 timing: CONNECT at 141.65 ms, REQUEST_DISPLAY timed out at
   641.84 ms (m1n1 `afk.c:744`, 500 ms), ACTIVATE answered at 642.10 ms,
   0.26 ms after m1n1 stopped waiting. The call had been parked in the
   deferred slot during the wait (`afk.c:671-674`).
2. EXP2418 and EXP2427 show the same picture with and without the
   crossbar route (route PASS, guard clean), so the route is not the
   missing piece.
3. Asahi answers received calls independently of an outstanding command
   (`afk.c` work queue, `afk_recv_handle_std_service`, `afk_send_command`
   waiting at 951) and ignores the REQUEST_DISPLAY return (`dcp.c:383`).

* Single variable (against the EXP2427 session): op 0x1402 with flags
  bit 0 (`--serve-ap-calls`), on the external pipe's DPTX port endpoint
  only. The route (0x1403) and everything else as in S1c2.
* Image: m1n1 `tbx/afk-apcall` e849f8d2 = c8797f2f (709b939f + a test) +
  9f5876e8 (AFK opt-in) + e849f8d2 (AP-call log, diagnostic only).
  * The executor rebuilds with the bench flags and checks
    `git diff 709b939f..e849f8d2`. Expected files: `src/afk.{c,h}`,
    `src/afk_wait_policy.{c,h}`, `src/dcp/dptx_port_ep.{c,h}`,
    `src/tbx_dcpext.{c,h}`, `src/proxy.c`, `Makefile`,
    `3rdparty_licenses/NOTICE.asahi-afk`, `tests/afk_wait_policy_test.c`,
    `tests/tbx_dpxbar_plan_test.c`, `tests/run_host_tests.sh`.
  * If the executor already rebuilt 9f5876e8: e849f8d2 adds only the call
    log (dptx_port_ep, tbx_dcpext). Without it, the expected order below
    can be checked only through the counters.
  * Local reference macho (clean build, BUILD_TAG "e849f8d2", reused
    librust.a):
    `driver-tb-extdisplay-3a73cc/.local/tbx/TBX-S1c3/m1n1-tbx-s1c3-e849f8d2.macho`,
    sha256 69934d4ab68d2164b1bdcd3b55192c003153bf00a97feecc524d13adbaff7331.
  * Panel proof: `dcp.o`, `display.o`, `rtkit.o`, `dcp_iboot.o`,
    `dpav_ep.o` and `system_ep.o` disassemble identically to 709b939f.
    `afk.o` differs only in the guarded branch, two accessors and
    `__LINE__` constants, and is identical between 9f5876e8 and e849f8d2.
    The flag-off policy equals the old rule (exhaustive
    `afk_wait_policy_test`).
* Tool: `tools/tb_extdisplay/stage1c_dcpext_connect.py`, sha256
  08120dea2d659e0a00f92f700b60834838320b9bfaeb7922f00d18ef36922ecb.
  * Result v5: flags, `calls_served_in_wait`, `call_count` and the first
    24 AP calls with time stamps (10 µs).
  * Outcomes: `CONNECT_NO_AUX` / `CONNECT_ACTIVATE_ONLY` /
    `CONNECT_LINK_CONFIG` / `CONNECT_AUX_MODES`.
  * With `--serve-ap-calls` an `s1c3` block judges the expectations below.
  * Without the flag it sends the old 5-argument request; v3/v4 blocks
    still decode.
* Order: as S1c2, steps 1-4 (S0c, S1b precondition, route PASS). Step 5:
  `stage1c_dcpext_connect.py --port 1 --s1b-json .local/tbx/TBX-S1c3/s1b-precondition.json --pump-ms 3000 --serve-ap-calls -o .local/tbx/TBX-S1c3/connect.json`
  (after an exit 3, the same command with `--recover`). Then the port
  controller read, then the recovery boot with the panel check.
* Allowed writes: as S1c2. The AP-call answers (NOTIFY_ACK on the
  dptx-port endpoint) are sent during command waits instead of after them.
  The ATC PHY is touched only by SET_LINK_RATE.
* Expected result, in order. Each point is labelled by where it comes
  from.
  1. **REQUEST_DISPLAY returns 0** before m1n1's 500 ms AFK window ends
     (`t_request_done_us` - `t_connect_us` < 500 ms), with
     `calls_served_in_wait` >= 1. ACTIVATE is answered inside the wait
     (`t_activate_us` < `t_request_done_us`).
     *Source: EXP2427 timing plus `afk.c` above. How long the firmware
     needs after the answer is unmeasured.*
  2. **Link configuration within 2 s** after REQUEST_DISPLAY returns. The
     completion point is the first SET_ACTIVE_LANE_COUNT with lanes > 0
     (here 2, pin D).
     *Source: Asahi completes `linkcfg_completion` there (`dptxep.c:334`)
     and waits up to `DPTX_CONNECT_TIMEOUT` = 2 s after REQUEST_DISPLAY
     (`dcp.c:358`, `:387`).*
  3. **The calls around it.**
     * *Source-backed membership:* WILL_CHANGE_LINK_CONFIG resets the
       pending lane/rate/voltage settings (`dptxep.c:355-364`);
       SET_LINK_RATE (1620/2700/5400/8100) and SET_ACTIVE_LANE_COUNT
       follow; DID_CHANGE_LINK_CONFIG closes the change (`dptxep.c:367-373`).
       GET_MAX_LINK_RATE and GET_MAX_LANE_COUNT (answer 2) are the
       queries; GET/SET_DRIVE_SETTINGS occur on USB-C DP alt mode with 2
       lanes (`dptxep.c:192-195` comment: "seeing 2 for USB-C dp alt mode").
     * *Hypothesis (order between them, no primary trace):* ACTIVATE →
       GET_MAX_LINK_RATE / GET_MAX_LANE_COUNT / GET_SUPPORTS_* →
       WILL_CHANGE_LINK_CONFIG → SET_LINK_RATE → SET_ACTIVE_LANE_COUNT →
       GET/SET_DRIVE_SETTINGS (training) → DID_CHANGE_LINK_CONFIG.
       The call log records the real order.
     * *Not an AP call:* there is no set_power. Display power is the
       host's iBoot SET_POWER, not used in this step. HPD is the host's
       SET_HPD; our op sends it right after REQUEST_DISPLAY, whereas
       Asahi sends it after link configuration (`dcp.c:399`). That is a
       known difference and kept as is (single variable).
  4. **iBoot HPD with modes** after the 3 s pump: desired, not required
     for CONFIRMED.
* Verdict (`s1c3.verdict` in the JSON):
  - `CONFIRMED`: REQUEST_DISPLAY 0 and link configuration within 2 s.
    Recorded as "(modes)" or "(no modes yet)".
  - `REJECTED: no AP call arrived inside the wait`: REQUEST_DISPLAY still
    -110 with `calls_served_in_wait` 0. The parked-call hypothesis is wrong
    for this firmware state.
  - `REJECTED: REQUEST_DISPLAY completes but no link configuration within
    2 s`: the next candidates are the SET_HPD timing (Asahi order) and the
    IOMFB endpoint (S1C_DPTX_BACKEND 3.9, items 3 and 4).
  - `INCONCLUSIVE`: calls served but REQUEST_DISPLAY still failed. Record
    the call log and return to the analysis.
  - Also a stop: proxy loss, a guard stop, or a stage error.
* Evidence: `route.json`; `connect.json` (v5: flags,
  `calls_served_in_wait`, call log, timing, the `s1c3` block); the
  console; the port-controller snapshot.
* RISK shared-domain teardown: none. No TBX op powers off or gates any
  PMGR domain or clock. The domains it touches are only ever set to
  ACTIVE: `RMX` is shared with the panel and is already ACTIVE; the ATC1
  domains are shared with `usb-drd1` and are already ACTIVE since m1n1's
  `usb_init`. Recovery is the watchdog SoC reset, not a teardown.
* SSD state on this step: the proxy session runs no guest. The ANS/PCIe
  power closures (`ANS2`, `IMX`, `APCIE`, `APCIE_ST`, `APCIE_GP`,
  `PCIE_REF`) are disjoint from every domain these ops enable
  (`PmgrClosureTests`, ADT closure). The SSD is neither initialised nor
  shut down by this step; whatever state m1n1 left it in stays unchanged.
* If INCONCLUSIVE, read in this order:
  1. `result.calls` (order and times) against `t_connect_us` and
     `t_request_done_us`. Was something answered inside the wait, and
     what? Did a second call arrive while one was being answered?
  2. `request_ret` (-110 still means no reply within 500 ms, even after
     ACTIVATE was answered).
  3. `connect_resp_unk` and `deadline_hit`.
  4. The console "TBX: dcpext" line and any "EPIC"/"rtkit" lines (a
     firmware crash or a dropped deferred message).
  5. The port controller (HPD still high, pin D).

  Then return to the analysis; do not change two things at once.
* Recovery: as S1c2 (`p.reboot()`, then the recovery boot with the panel
  check).

## TBX-S1c4 - SET_HPD in Asahi's order (contingent on S1c3 "no link configuration")

Runs only if S1c3 says `REJECTED: REQUEST_DISPLAY completes but no link
configuration within 2 s`.

* Hypothesis: the firmware starts link configuration only when HPD is
  raised after REQUEST_DISPLAY has been answered and nothing else is
  pending, which is the order Asahi uses. Our op raises HPD immediately.

WHY THIS HYPOTHESIS: to be filled from S1c3. Basis: Asahi raises HPD only
after waiting up to 2 s for the link configuration, and only for a
DisplayPort connector (`dcp.c:383-399`). m1n1's M2 path never raises it.
This is the next difference after the AFK wait (S1C_DPTX_BACKEND 3.9,
item 3).

* Single variable (against S1c3): op 0x1402 flags bit 1
  (`--hpd-after-linkcfg`). Bit 0 (`--serve-ap-calls`) stays set.
* Image: m1n1 `tbx/afk-apcall` 5d2c5b64 = e849f8d2 + the bit-1 code and
  the frame op 0x1404 (unused here).
  * The executor rebuilds and checks `git diff e849f8d2..5d2c5b64`:
    `src/tbx_dcpext.{c,h}` and `src/proxy.{c,h}`.
  * All other objects (panel, `afk`, `dptx_port_ep`) disassemble
    identically to e849f8d2.
  * Local reference macho (clean): `.local/tbx/TBX-S1e/m1n1-tbx-next-5d2c5b64.macho`,
    sha256 da23d1a830ac4e69356a14c1dfb1661af017755e3802cdff5d85c5eb4e82c7aa.
* Tool: `stage1c_dcpext_connect.py`, sha256
  dcd40122208f54408c28c2360fb4be69f000d70a3cdfd46ca40deb5a6d08dbbf. It
  has the bit-1 option and a host timeout 2 s longer. Without the new
  option it sends the same request as the S1c3 version.
* Order: as S1c3. Step 5 adds `--hpd-after-linkcfg` and writes
  `-o .local/tbx/TBX-S1c4/connect.json`.
* Expected: link configuration (SET_ACTIVE_LANE_COUNT > 0) arrives before
  SET_HPD (`t_hpd_done_us` comes after its time in `result.calls`), or HPD
  is raised after the 2 s wait and link configuration follows it. Then
  iBoot HPD with modes.
* Rejection: no SET_ACTIVE_LANE_COUNT either before HPD or within the
  3 s pump after it. Next candidate: the IOMFB endpoint (3.9 item 4).
* Allowed writes, time bounds, recovery: as S1c3. The 2 s wait lies
  inside the RTKit deadline (5 s boot budget + pump + 2 s).
* RISK shared-domain teardown: none. No TBX op powers off or gates any
  PMGR domain or clock. The domains it touches are only ever set to
  ACTIVE: `RMX` is shared with the panel and is already ACTIVE; the ATC1
  domains are shared with `usb-drd1` and are already ACTIVE since m1n1's
  `usb_init`. Recovery is the watchdog SoC reset, not a teardown.
* SSD state on this step: the proxy session runs no guest. The ANS/PCIe
  power closures (`ANS2`, `IMX`, `APCIE`, `APCIE_ST`, `APCIE_GP`,
  `PCIE_REF`) are disjoint from every domain these ops enable
  (`PmgrClosureTests`, ADT closure). The SSD is neither initialised nor
  shut down by this step; whatever state m1n1 left it in stays unchanged.

## TBX-S1e - mode and one test frame through the pipe's iBoot service (contingent on CONFIRMED)

Runs right after S1c3 (or S1c4) reports CONFIRMED with modes, in the same
proxy session (op 0x1404 needs the connected pipe of that boot).

* Hypothesis: the configured link carries a picture. The firmware accepts
  SET_POWER and SET_MODE for a reported timing, and a solid-colour frame
  submitted with SET_SURFACE appears on the external monitor.

WHY THIS HYPOTHESIS: to be filled from the CONFIRMED run (modes reported
by iBoot). This is m1n1's own working M2 display sequence (`display.c`
external path: get HPD/modes, set power, 100 ms, set mode, set surface,
150 ms) applied to the external pipe. The IOMFB endpoint is not needed on
this path.

* Single variable: op 0x1404 after a CONFIRMED connect.
* Image: m1n1 5d2c5b64 (as S1c4). If S1c3 already ran on e849f8d2 in this
  session, S1e needs the reboot into 5d2c5b64 and the S1c3 sequence
  repeated first. The 0x1402 behaviour is identical with flags 0/1.
* Tool: `tools/tb_extdisplay/stage1e_frame.py`, sha256
  66d2b7591d5131c08016d3dc19ad4877e2ccdd7acdc2724d9609dd0a8f6d5028:
  `--max-width 1920 --colour 0x00ff8000 -o .local/tbx/TBX-S1e/frame.json`
  (host timeout 30 s, pending file plus `--recover`).
* What it records: HPD, mode counts and the first 8 timings, the chosen
  timing and colour mode, the results of SET_POWER, SET_MODE and
  SET_SURFACE, and the framebuffer PA, IOVA and size. The operator records
  what the monitor shows.
* Allowed writes: iBoot commands to `dcpext`; a framebuffer from the top
  of RAM (`top_of_memory_alloc`, as `display.c` does at the proxy); its
  mapping at one IOVA in `dart-dcpext` and `dart-dispext0`. Nothing of the
  panel.
* Time bounds: HPD poll at most 2 s (40 × 50 ms), each iBoot command
  500 ms (AFK), plus 100 ms and 150 ms delays.
* Expected: stage DONE; SET_MODE and SET_SURFACE return 0; the monitor
  shows the solid colour at the chosen mode. Pin D gives 2 lanes, so the
  pick is capped at 1920 width (1080p60 fits two HBR2 lanes).
* Failure: a stage error (the stage named), or DONE with a black or
  absent picture (record what the monitor shows; then check the
  converter/dock path, U14).
* Recovery: `p.reboot()` and the recovery boot with the panel check.
* Next after a picture: the broker instance pages and the guest path
  (S1p / S2), and the move of `tbx/*` onto the new bench base
  `gpu/rst2-reset-path` ecc084da with the panel objects compared again.
* RISK shared-domain teardown: none. No TBX op powers off or gates any
  PMGR domain or clock. The domains it touches are only ever set to
  ACTIVE: `RMX` is shared with the panel and is already ACTIVE; the ATC1
  domains are shared with `usb-drd1` and are already ACTIVE since m1n1's
  `usb_init`. Recovery is the watchdog SoC reset, not a teardown.
* SSD state on this step: the proxy session runs no guest. The ANS/PCIe
  power closures (`ANS2`, `IMX`, `APCIE`, `APCIE_ST`, `APCIE_GP`,
  `PCIE_REF`) are disjoint from every domain these ops enable
  (`PmgrClosureTests`, ADT closure). The SSD is neither initialised nor
  shut down by this step; whatever state m1n1 left it in stays unchanged.

## TBX-S1e2 - SET_MODE waits like Asahi and answers DPTX AP calls (proxy, no guest)

* Result of S1e (EXP2443):
  * the connect repeated EXP2442;
  * iBoot listed 45 timings and chose 1920×1200@60, 32 bpp;
  * SET_POWER returned 0;
  * SET_MODE returned -110 after m1n1's 500 ms AFK wait, so no frame was
    shown;
  * "EPIC: rtkit_recv failed!" was printed;
  * the guard was clean.

  Analysis in S1C_DPTX_BACKEND 3.13.
* Hypothesis: the `dcpext` firmware completes SET_MODE when m1n1 (a) waits
  as long as Asahi does for a modeset and (b) answers the DPTX port's AP
  calls during that wait. The firmware retrains the link during a modeset
  and waits for those answers. Then the solid frame is shown.

WHY THIS HYPOTHESIS:
1. Asahi waits 8.5 s for a modeset because "the DCP firmware has an
   internal timeout of ~8 seconds for modesets" (`iomfb_template.c:1250-1256`).
   m1n1's iBoot SET_MODE uses the generic 500 ms AFK wait
   (`dcp_iboot.c:180-190`, `:248-258`; `afk.c:744`), and m1n1's own M2
   path retries SET_MODE once after 500 ms (`display.c:1294-1300`).
2. While a command waits on the iBoot endpoint, m1n1 dispatches no message
   of another endpoint. `afk_epic_command_transport_step` consumes the
   other endpoint's doorbell and leaves its ring unread; the opt-in of
   S1c3 acts only inside a wait on the DPTX endpoint itself. Asahi
   receives on every endpoint concurrently. EXP2442 showed that this
   firmware waits for AP-call answers (REQUEST_DISPLAY).
3. Not bandwidth: 1920×1200@60 (CVT-RB about 154 MHz) needs about 3.7
   Gbit/s at 24 bpp on the wire (4.6 at 30), well under 8.64 (2 × HBR2).
   Not HPD order: the link trained with early HPD in EXP2442.

* Single variable: the SET_MODE wait semantics, i.e. Asahi's 8.5 s plus
  answering DPTX AP calls in the wait (`dcp_ib_set_mode_serving`,
  `afk_epic_service_pending`). Bundled hygiene fix: the frame op runs
  under its own RTKit deadline instead of the one 0x1402 armed, which had
  expired and made `afk_epic_work` fail ("rtkit_recv failed"). It changes
  no firmware interaction.
* Image: m1n1 `tbx/afk-apcall` c5233f1d = 5d2c5b64 + 71756d9d (CONNECT
  echo rule) + c5233f1d.
  * `git diff 5d2c5b64..c5233f1d`: `src/afk.{c,h}`, `src/dcp_iboot.{c,h}`,
    `src/dcp/dptx_port_ep.{c,h}`, `src/tbx_dcpext.{c,h}`, `src/proxy.c`.
  * Panel objects `dcp`, `display` and `rtkit` are identical to 5d2c5b64;
    `afk.o` and `dcp_iboot.o` only gain the appended functions
    (`afk_epic_service_pending`, `dcp_ib_set_mode_serving`).
  * Local reference macho (clean, BUILD_TAG "c5233f1d", reused librust.a):
    `.local/tbx/TBX-S1e/m1n1-tbx-s1e2-c5233f1d.macho`, sha256
    46713232d700e49fde276c1f916ee1d1cce21cd8c49909bd8732f50797a8a6bb.
* Tools:
  - `stage1c_dcpext_connect.py`: sha256 dcd40122…, unchanged since
    e4135ba5.
  - `stage1e_frame.py`: sha256
    72710480b2a26a7244c1cf4ddfcaa139a1cc8a17a4dc25682c0eae90f0e6db8b. It
    has the panel guard built in, takes `--mode-timeout-ms` (default 8500,
    0 = old 500 ms), decodes result v2 (the AP-call window during the
    frame op), and keeps the pending file and `--recover`.
* Order in one proxy session:
  1. chainload c5233f1d;
  2. S0c;
  3. S1b precondition;
  4. route (0x1403);
  5. `stage1c_dcpext_connect.py --port 1 --s1b-json <s1b> --pump-ms 3000 --serve-ap-calls -o .local/tbx/TBX-S1e2/connect.json`;
     it must again give CONNECT_AUX_MODES;
  6. `stage1e_frame.py --max-width 1920 --colour 0x00ff8000 --mode-timeout-ms 8500 -o .local/tbx/TBX-S1e2/frame.json`;
  7. the operator records the monitor; the frame stays up for the user;
  8. `p.reboot()`, then the recovery boot with the panel check.
* Expected lines:
  - Console: `TBX: frame set_mode <N> us (limit 8500 ms) served <K> dptx calls <a>..<b> deadline 0`,
    with N < 8 500 000 and K >= 1.
  - Console: `TBX: frame stage 8 error 0 ... mode 0 surface 0`.
  - JSON: `observed.set_mode_outcome` OK; `observed.link_retrain_calls`
    lists the calls answered during SET_MODE (expected
    WILL_CHANGE_LINK_CONFIG, SET_ACTIVE_LANE_COUNT/SET_LINK_RATE,
    DID_CHANGE_LINK_CONFIG, as in EXP2442); `panel_guard` changed 0.
  - Monitor: solid colour (BGRA 0x00ff8000) at 1920×1200@60, if the
    dock/monitor accept it.
* Verdict:
  - CONFIRMED: SET_MODE 0 within 8.5 s, and SET_SURFACE 0. The picture is
    recorded separately.
  - REJECTED (wait not the cause): SET_MODE -110 after 8.5 s with
    `calls_served_mode` 0, i.e. the firmware never called. Next
    candidate: the IOMFB endpoint (Asahi's modeset path) instead of
    iBoot.
  - INCONCLUSIVE: calls were served but SET_MODE still timed out. Read the
    last entry of `result.calls` (which call was the last answered), then
    the console.
  - SET_MODE 0 but no picture: the format or surface is suspect (BGRA,
    stride); record the monitor OSD.
  - Stop: proxy loss, a guard stop, a stage error before SET_MODE.
* Time bounds: HPD poll 2 s; SET_MODE at most 8.5 s; the other commands
  500 ms each; the frame op's RTKit deadline is 4 s + 8.5 s; the host
  timeout is 4 + 8.5 + 20 s.
* Allowed writes: as S1e. Additionally, during SET_MODE: AP-call answers
  on the DPTX port endpoint, and only SET_LINK_RATE touches the ATC1 PHY.
* RISK shared-domain teardown: none. No op powers off or gates a PMGR
  domain or clock (`RMX` and the ATC1 domains are only ever set ACTIVE).
  Recovery is the watchdog SoC reset.
* SSD state on this step: no guest. The ANS/PCIe closures are disjoint
  from every domain touched (`PmgrClosureTests`); the SSD is neither
  initialised nor shut down here.

## TBX-S1e2 result and the "mode 0, no picture" branch

**EXP2444, S1e2 CONFIRMED by the protocol.**
* Stage DONE: SET_POWER 0, SET_MODE 0 after 498.76 ms, SET_SURFACE 0; no
  deadline hit; guard clean; `connect_ret` 0 (echo rule fixed).
* 22 DPTX calls (numbers 22..44) were answered inside the SET_MODE wait,
  308-564 ms from op start:
  * WILL_CHANGE / SET_ACTIVE_LANE_COUNT / SET_LINK_RATE / DID_CHANGE, twice;
  * SET_ACTIVE_LANE_COUNT;
  * 4 × SET / GET_MAX_DRIVE_SETTINGS.
* The deciding factor was answering the calls. The mode set finished
  1.2 ms inside the old 500 ms window, so the window length alone would not
  have mattered.
* Frame: 1920×1200@60, PA 0x9dee40000, IOVA 0x1300000, fill 0x00ff8000.

**Whether the monitor showed the picture is not yet known.**

### If the user reports no picture although every result is 0 (TBX-S1e3, one variable at a time)

What to read first, from what exists already (no new run):
1. **The monitor's own message.** Record whether it says "no signal" /
   "unsupported mode" or shows a black screen with a signal. This one
   observation splits the two branches below.
2. **`frame.json`:** `result.width/height/fps_hz`, `bpp`, `colorimetry`,
   `encoding`, `eotf`, `colour`; `result.calls` (link retrain answered,
   final SET_ACTIVE_LANE_COUNT 2); `observed`.
3. **Console:** "TBX: frame ..." lines; any DCP/EPIC lines after
   SET_SURFACE.
4. **Port controller:** HPD still high and DP pin D (`s0c-after`).

Branch A, monitor says "no signal" or "unsupported":
* The 1920×1200 timing is not accepted by the dock's DP-to-HDMI converter
  or the monitor (U14), although iBoot listed it.
* Next single variable: the mode. Use
  `stage1e_frame.py --max-width 1920 --max-height 1080 ...`
  (m1n1 13f1c582: bits 31:16 of the width argument cap the height).
* Also record the full 45-entry timing list. S1f reads all of them; the
  list S1e prints holds only the first 8.

Branch B, black screen with a signal:
* The scanout is running but shows nothing visible.
* First suspect: **alpha**. The fill word 0x00ff8000 is BGRA in memory
  (bytes 00 80 ff 00), so the alpha byte is 0. If the pipe honours alpha
  on the single layer, the result is transparent, i.e. black.
  * Next single variable: `--colour 0xffff8000`. No m1n1 change is needed;
    the colour is an argument.
* If that is still black, the surface itself is suspect:
  * format FMT_BGRA versus what the pipe expects for 32 bpp;
  * stride = width × 4;
  * the IOVA mapped in `dart-dispext0` SID 0 only (the panel's
    full-owner path also has a PIODMA SID 4).
  * Next step: compare with m1n1 `display.c` (`display_swap`: the same
    layer fields) and with Asahi IOMFB swap fields. This is analysis only;
    pick one variable afterwards.

Image for both branches: m1n1 `tbx/afk-apcall` 13f1c582 = c5233f1d + the
height cap (only `tbx_dcpext.o` changes).
* Clean local reference build: sha256
  b2bf5a33dc1076997cdb7d4137c1c68d4545f271998ce0ab816ecc9ea91ae227.
* Tool: `stage1e_frame.py`, sha256
  c817d8f31c999e260ab973f18dec42d415ad66a6c25f5400cb1158949f660127
  (`--max-height`).

Allowed writes, time bounds, recovery, and the RISK/SSD lines: as S1e2.

## TBX-S1f-a - EXP2444 reproduced on the new bench base through dcp_ext, plus measurements (proxy, next display window)

* Hypothesis: the S1e2 result (EXP2444: SET_MODE 0, SET_SURFACE 0) is
  reproduced on the new bench base `gpu/rst2-reset-path` ecc084da with the
  bring-up moved into the production unit `dcp_ext.c` (TBX-S1d).
  Read-only additions record what the next decisions need:
  * all 45 timings and 16 colour modes;
  * the dock's DP capabilities (DP_SID_STATUS `mode_data`, for 4 lanes and
    U17).

WHY THIS HYPOTHESIS:
1. Rebase proof (S1C_DPTX_BACKEND 3.12): against a plain ecc084da build,
   every object outside the TBX-touched files disassembles identically,
   panel/DCP/IOMFB/HV included.
2. `dcp_ext.c` is the S1e2 code path moved, not changed: same calls, same
   order, same stage numbers. The TBX ops are thin wrappers with the same
   result blocks.
3. The measurements are reads (iBoot GET_TIMING/COLOR_MODES; port
   controller register 0x58 through the USB session's tool).

* Single variable: the image. It is the new base plus the `dcp_ext`
  refactor; equivalence is shown offline. The measurements do not change
  any state.
* Image: m1n1 `tbx/rst2-atc` f344e820 = ecc084da + the TBX line (13
  commits replayed, plus 9a2f1022 SET_MODE wait, 6c96f53e height cap,
  8150e563 dcp_ext, f344e820 modes op). The executor rebuilds with the
  bench flags and checks `git diff ecc084da..f344e820` together with the
  object comparison.
  * Local clean reference macho:
    `.local/tbx/TBX-S1f/m1n1-tbx-rst2-f344e820.macho`, sha256
    989746401626ac6b6164fb38a3e2a52b3835a91f1dd77b811f7ce3cd2a535b97.
* Tools:
  * `stage1c_dcpext_connect.py` (sha dcd40122…);
  * `stage1e_frame.py` (sha c817d8f3…);
  * new `stage1f_modes.py`, sha256
    0fc30a006376a409747d8ed54cd44b3ba82b4cea18ba28df3627d307eb502505;
  * the USB session's port-controller read tool for register 0x58.
* Order in one proxy session:
  1. chainload f344e820;
  2. S0c, and a read of register 0x58 (DP_SID_STATUS, 17 bytes) right
     after attach (USB session's tool, read-only);
  3. S1b precondition;
  4. route (0x1403);
  5. connect `--serve-ap-calls`; CONNECT_AUX_MODES expected;
  6. `stage1f_modes.py -o .local/tbx/TBX-S1f/modes.json`;
  7. `stage1e_frame.py --max-width 1920 --mode-timeout-ms 8500 --colour <value per the S1e2 picture result> -o .local/tbx/TBX-S1f/frame.json`;
  8. the operator records the monitor;
  9. `p.reboot()`, then the recovery boot with the panel check.
* Expected:
  * steps 5 and 7 repeat EXP2442 and EXP2444 (`connect_ret` 0,
    REQUEST_DISPLAY 0, link 2 × 5400; SET_MODE 0, SET_SURFACE 0, DPTX
    calls answered in the SET_MODE wait);
  * `modes.json` lists 45 timings and 16 colour modes with the estimated
    fit;
  * register 0x58 gives `mode_data`: bits 23:16 = the UFP_D pin
    assignments the dock offers (bit 2 = C, bit 4 = E).
* Failure:
  * any difference from EXP2444 in steps 5 or 7: the new base or the
    refactor is suspect; compare per stage;
  * a guard stop, or a proxy loss.
* Allowed writes, time bounds, recovery: as S1e2. Steps 2 and 6 are reads.
* RISK shared-domain teardown: none (no op powers off or gates anything;
  `RMX` and the ATC1 domains are only set ACTIVE).
* SSD state on this step: no guest; ANS/PCIe closures disjoint; the SSD
  is untouched.

## TBX-S1f-b - boot-time cold plug in m1n1 (design; depends on the USB session's answer)

* Goal: a monitor attached before boot shows a m1n1 test pattern through
  guest boot. The guest is unaware of it; USB3 on the dock keeps working.
* Sequence at m1n1 start, behind a build flag that is off by default:
  1. HPM port 1 read (STATUS, DATA_STATUS; SSPS 0 if needed, as S0c);
  2. if DP is configured: ATC1 PHY USB3_DP with DWC3 still in reset,
     published as an executed PHY_PLAN in the USB mailbox (proposal sent
     to the USB session; their answer pending);
  3. route 0x1403;
  4. `dcp_ext_boot` / `dcp_ext_connect` (AP calls answered);
  5. `dcp_ext_set_mode` (preferred timing within the link budget);
  6. `dcp_ext_alloc_fb` / `dcp_ext_show` (test pattern);
  7. continue to the guest.
* Panel identity proof: by disassembly, as before. The flag off must
  build identical objects.
* **USB session's answer (2026-11-14): accepted, with conditions.**
  * Their EL2 policy used to overwrite a pre-set mode. 500 ms after the
    first partner snapshot it would plan PHY_ON(USB2). This is fixed on
    `usb/port-dev` 1d0dab17 (`hv_typec_port_adopt(port, snapshot,
    USB3_DP, host=true)`, with a test): the port starts in HOST_UP with our
    mode, an unchanged first snapshot plans nothing, and a later unplug
    takes the normal stop → PHY → start bracket. Their executor (P3) is
    not wired yet, so nothing in their code calls `atcphy_set_mode` today.
  * PHY_PLAN reason 4 = "boot": the plan was executed by m1n1 before
    handoff, and PHY_RESULT is already done for that PLAN_SEQ. The port
    driver sends no PHY_REQUEST and only creates the xHCI child (their
    DESIGN 5.4 and §9c).
  * Scope:
    * only `atc-phy1` is touched;
    * `hpm1` is only read (no `atc-phy0`, no `hpm0`, no HPM commands);
    * the proxy port is excluded by its USB iodev use
      (`iodev_get_usage`), not by number.
  * **USB will run at USB2 in the first guest step.** dwc3-apple requires
    switching the PIPE (`atcphy_usb3_set_mode`) after the DWC3 core is
    initialised. Today Mu initialises DWC3 at EndOfDxe, after handoff, and
    nobody switches the PIPE to USB3, so the host uses the dummy PIPE and
    the dock's hub runs as USB2. The bench's input and network tolerate
    that. Full USB3 comes when their executor P3 takes over DWC3
    initialisation.
  * **Open risk to observe in the first guest step:** Mu's DWC3 soft
    reset toggles GUSB3PIPECTL.PHYSOFTRST while the PHY is already in
    USB3_DP. Asahi's sequence has no such step. Observe the DP picture and
    USB after Mu starts.
  * Their expectation for the first step: DP works, the dock's USB works
    at USB2, PHY_RESULT and PLAN_SEQ are visible. USB3 through the dock is
    not a success criterion.

### TBX-S1f-b BEFORE (ready offline, 2026-11-15): cold plug at m1n1 start, proxy only

Image line rebased onto the coming bench base `gpu/bench-next` 5b23029a
(= ecc084da + PD-1 d8049b5f + CPPC scale 5b23029a), branch
`tbx/benchnext-atc` in `.local/m1n1-wt-tbx-atcphy`; the cold plug is m1n1
3d8e8a6d.

* Hypothesis: with the dock and monitor attached before m1n1 starts, the
  cold-plug unit (`src/tbx_coldplug.c`, `TBX_COLDPLUG=1`) does on its own
  what EXP2477 did through six proxy ops, and the monitor shows the orange
  frame full screen at 3440×1440 before `Running proxy`.

WHY THIS HYPOTHESIS:
1. EXP2477: the same chain (PHY USB3_DP, route, dcp_ext boot/connect with
   AP calls answered, HPD, SET_MODE with 8.5 s wait, SET_SURFACE) gave a
   full-screen picture at the native mode.
2. The unit calls the same functions in the same order
   (`tbx_atcphy_set_mode`, `tbx_dpxbar_route`, `dcp_ext_*`); only the
   decisions moved into m1n1, and they are host-tested on the EXP2477
   registers and timing list (`tbx_coldplug_plan_test`: pin D, not
   flipped, USB3_DP; timing #32 3440×1440 @ 59.973).
3. Flag off builds identical objects (below), so the panel path and the
   bench behaviour cannot change unless the flag is set.

* Single variable: the m1n1 image, cold-plug build
  `m1n1-tbx-s1fb-on-3d8e8a6d.macho`.
  * No proxy op sends anything to the display hardware; the run only reads
    the record (op 0x1406).
  * It also replaces TBX-S1f-a: S1f-a's question (does dcp_ext on the new
    base repeat EXP2444) is answered by this run, and S1f-a's tools need
    not run.
* Images (clean builds of committed trees, `.local/tbx/TBX-S1f-b/`):

  | Build | sha256 |
  |---|---|
  | bench-next 5b23029a (reference) | f33caf21b24384ff2829a34ded9fca4fcc80d879477ec59209901708f22d5371 |
  | 3d8e8a6d, flag off | c7bf00822898cf41442a6a8d2ae191e744358813abf0ab83bfb5da1a4dee121b |
  | 3d8e8a6d, `TBX_COLDPLUG=1` (this run) | 7eed75f1fd8a4d82ff168e83dcf1ab34446142de0f1018c0bfeac7dc70d7de08 |

  Make flags as the bench (`AGX_LOCAL_RESERVE_V2=1 IOMFB_FULL_OWNER=1
  AGX_BROKER_LOCK_SPLIT=1 AGX_SCANOUT_TWO_LAYERS=1`) plus `TBX_COLDPLUG=1`.
  The executor rebuilds; my bench-next reference is not the bench's own
  build, so compare the executor's base build with its own.
* Panel identity proof (`llvm-objdump -dr --no-show-raw-insn` per object):
  * bench-next vs flag off: 197 objects identical. The 20 that differ are
    the TBX line's own (afk, afk_wait_policy, atc_tunables, atcphy,
    atcphy_adt, dptx_phy*, dptx_port_ep, dcp_ext, dcp_iboot, display_ext,
    kboot_atc, proxy, rtkit, tbx_*, usb), the same set as the rst2 proof.
    `display.o`, `display_guest.o`, `dcp.o`, `main.o` and every hv object
    are identical, so PD-1's release path is untouched.
  * flag off vs flag on: 215 identical; only `main.o`, `proxy.o` and the
    two new objects differ.
* Sequence inside m1n1 (`run_actions`, proxy path, after `usb_init` and
  `usb_iodev_init`, before `Running proxy`):
  1. hpm1 STATUS (0x1a) and DATA_STATUS (0x5f) read over i2c0 (read
     only; no HPM command from this code);
  2. plan: attached, **we are USB host** (STATUS bit 6), DP alt mode,
     pin C/D/E. Otherwise stage PLAN, nothing touched, outcome SKIPPED;
  3. USB iodev 1 down, DWC3 reset, ATC1 PHY to USB3_DP (pin D);
  4. crossbar route (same plan as 0x1403);
  5. `dcp_ext_boot` (AP calls answered in waits), `dcp_ext_connect`
     (SET_HPD not sent, as EXP2477);
  6. iBoot HPD with modes (≤ 3 s);
  7. budget from the trained link (trace lanes × rate × 0.8), largest
     fitting timing, nearest 60 Hz;
  8. power on, SET_MODE (≤ 8.5 s), framebuffer from the top of RAM,
     SET_SURFACE; two console lines `TBX coldplug: ...`.
* Order of the run:
  1. Chainload the cold-plug image with the monitor and dock attached on
     port 1 and the proxy cable on its usual port.
  2. Wait for `Running proxy`, then
     `stage1fb_coldplug_result.py -o .local/tbx/TBX-S1f-b/coldplug.json`
     (sha256 in CHANGES); keep the tty log with the two `TBX coldplug`
     lines.
  3. The operator records the monitor (full screen orange or not; OSD).
  4. `p.reboot()`, then the recovery boot with the panel check.
* Expected: outcome PASS, stage DONE, plan reason DP, pin D, link 2 × 5400,
  timing #32 3440×1440 fps 0x3bf8fd, need ≈ 7 985 519 kbps, SET_MODE 0,
  SET_SURFACE 0; orange full screen before `Running proxy`; the proxy
  session on its port works as before.
* Failure / branches:
  - outcome SKIPPED with NOT_HOST or NO_DP: the port controller had not
    finished alternate-mode entry when m1n1 started (EXP2477 ran later,
    after S0c). Record STATUS/DATA_STATUS; the next variable is a bounded
    wait for DP entry before planning.
  - stage BOOT/CONNECT/HPD: compare with EXP2477's connect timings; no
    retry in the same boot.
  - proxy does not come up: chainload the bench image (recovery below).
* Allowed writes: as EXP2477 (ATC1 PHY, ATC1 crossbar, dcpext power set,
  DART-dcpext and DART-dispext0 mappings, top-of-RAM framebuffer). The
  framebuffer comes off `boot_args.mem_size`, which the proxy client's
  guest launcher reads as the top of guest RAM (`hv/__init__.py`
  `mem_top = phys_base + mem_size`), so a later guest never owns it.
* RISK shared-domain teardown: none. The code powers on only; there is no
  teardown on any failure path (firmware may DMA; recovery is a reboot).
* SSD state on this step: no guest; the cold-plug code does not touch
  ANS, and every other object (nvme, hv_ans_*) is identical to the bench
  base; ANS/PCIe closures are disjoint from ATC1/dcpext; the SSD is
  untouched.
* Recovery: `p.reboot()` or a power cycle to the bench image (the
  flag-off build behaves as bench-next); the visible recovery boot as
  usual.
* Next, only after PASS: TBX-S1f-c, the same image with the normal guest
  launch (single variable: the guest runs). Expected: the orange frame
  stays through Mu and Windows; the dock's USB at USB2; PHY_RESULT and
  PLAN_SEQ visible once the USB session's mailbox exists on the bench
  line. Watch Mu's PHYSOFTRST (USB session's risk). The PHY_PLAN reason 4
  publication is not in 3d8e8a6d: it needs the USB session's mailbox code
  on the same base; until then the port driver sees the PHY as left by
  m1n1 without a PLAN record.

## EXP2451: first picture, and the side bars

**Result.** EXP2451 ran the S1e2 flow on image c5233f1d with `--colour
0xffff8000`.
* The operator saw a uniform opaque orange 16:10 area, full height and
  centred, on a curved ultrawide monitor. The internal panel was
  unchanged. Photo: `.local/experiments/EXP2451-tbxframe/operator-photo.jpg`.
* Chosen and set: 1920×1200 @ 60 Hz, colour mode 32 bpp (colorimetry 1,
  encoding 1, eotf 1), out of 45 timings and 16 colour modes. SET_MODE 0
  in 498.8 ms with 22 DPTX calls answered; SET_SURFACE 0.

**The side bars are the monitor's pillarboxing, not scanout.**
1. The surface equals the timing: the layer is width × height of the
   chosen timing, 1920×1200. dcpext sends exactly that active area.
   Uninitialised memory would appear inside the orange area, and it is
   uniform.
2. A 16:10 image scaled to the full height of a 21:9 panel
   (3440×1440 class) is 2304 px wide, leaving about 568 px on each side
   (about 16 % each). That matches the symmetric bars in the photo.
3. The bars' blue/violet tint and gradient come from the monitor's own
   fill and backlight on a curved VA/IPS panel, as the camera recorded
   it. The same tint appears whenever such a monitor pillarboxes.

**The native mode is not in EXP2451's log.** `frame.json` holds only the
first 8 of the 45 timings (640×480 … 1680×1050). The frame op picked
1920×1200 because `--max-width 1920` capped it. The native timing (likely
3440×1440) can only be confirmed from the full list.

## TBX-S1e4 - native mode (single variable: the mode)

* Hypothesis: the monitor's native timing is in the 45-entry list and fits
  the trained link (2 × HBR2, 8.64 Gbit/s). Setting it with a surface of
  the same size fills the whole screen with no bars.
  * 3440×1440 @ 60 with reduced blanking is about 319 MHz, about
    7.7 Gbit/s at 24 bpp, so it fits.
  * The dock's HDMI converter must pass about 319 MHz (HDMI 2.0, or 1.4 at
    its limit); that is U14.

WHY THIS HYPOTHESIS:
1. EXP2451: a picture at 1920×1200 with symmetric pillarbox bars, so the
   monitor's native timing is wider than 16:10.
2. The mode choice was capped only by the tool argument (`--max-width
   1920`), not by the link or the firmware.
3. The link budget for 3440×1440 @ 60 fits (ROADMAP section 4).

* Single variable (against EXP2451): the chosen mode. The read-only dump
  of all modes is a measurement.
* Image: m1n1 `tbx/afk-apcall` 3f6d03e8 = c5233f1d (EXP2451's image) +
  13f1c582 (optional height cap) + 3f6d03e8 (read-only op 0x1405, all
  modes).
  * `git diff c5233f1d..3f6d03e8`: `src/tbx_dcpext.{c,h}`,
    `src/proxy.{c,h}`.
  * Against 13f1c582 only `tbx_dcpext.o` and `proxy.o` differ; 201
    objects are identical.
  * Local clean reference macho:
    `.local/tbx/TBX-S1e4/m1n1-tbx-s1e4-3f6d03e8.macho`, sha256
    2e4e3c7e448aa32d9ebb470a553d091473018c45e233bcf1f13cefa4a4abfb68.
* Tools: `stage1f_modes.py` sha256 0fc30a006376a409747d8ed54cd44b3ba82b4cea18ba28df3627d307eb502505; `stage1e_frame.py`
  sha256 c817d8f31c999e260ab973f18dec42d415ad66a6c25f5400cb1158949f660127; the S1c/S1c2 tools as in EXP2451.
* Order: as EXP2451 up to the connect (`--serve-ap-calls`), then:
  1. `stage1f_modes.py -o .local/tbx/TBX-S1e4/modes.json`. Read the
     largest valid timing (expected 3440×1440) and its `est_fits`.
  2. `stage1e_frame.py --max-width <W> --max-height <H> --colour 0xffff8000 --mode-timeout-ms 8500 -o .local/tbx/TBX-S1e4/frame.json`,
     with W×H the native size from step 1. Among equal sizes the op takes
     the refresh nearest 60 Hz. If `est_fits` is false, use the largest
     fitting timing instead and record why.
  3. The operator records the monitor (full width or bars; its
     OSD/info).
  4. `p.reboot()`, then the recovery boot with the panel check.
* Expected:
  * SET_MODE 0 (DPTX calls answered, under 8.5 s); SET_SURFACE 0;
  * `frame.json` `result.width/height` = W×H;
  * framebuffer W×H×4 bytes (3440×1440: about 19.8 MB from the top of
    RAM);
  * orange fills the screen with no bars.
* Failure / branches:
  - SET_MODE ≠ 0 or the monitor says "no signal": the converter or the
    monitor refuses the timing at this link (U14). Record and fall back to
    the next smaller wide timing in the list (one variable per run).
  - Bars remain at the native size: the monitor's scaling setting; record
    the OSD.
  - A guard stop, or a proxy loss.
* Allowed writes and time bounds: as S1e2 (the larger framebuffer comes
  from the top of RAM).
* RISK shared-domain teardown: none (nothing is powered off; `RMX` and the
  ATC1 domains only set ACTIVE).
* SSD state on this step: no guest; ANS/PCIe closures disjoint; the SSD
  is untouched.

### TBX-S1e4 result (EXP2477, 2026-11-15 11:19Z, image 2e4e3c7e; reported by the architect)

* Modes dump: 45 timings, 16 colour modes; the largest valid timing is
  3440×1440 @ 59.973 Hz (16.16 0x3bf8fd), estimated 7.99 Gbit/s at 24 bits,
  fits 8.64.
* Frame at that size: SET_MODE 0 in 398 ms (21 DPTX calls answered),
  SET_SURFACE 0, framebuffer 19.8 MB at PA 0x9de420000.
* The operator saw the orange frame **edge to edge, no bars** (OSD not
  reported).
* Verdict: **CONFIRMED.** The EXP2451 bars were the monitor's pillarbox
  of a 16:10 timing; the native mode works through dock, converter and
  link. Evidence: `.local/experiments/EXP2477-tbxs1e4/`.
* Fact used by S1f-b: the colour mode with `bpp` 32 is carried at 24 wire
  bits (32 would need 10.6 Gbit/s, more than the link). The cold plug's
  budget uses wire = bpp × 3/4.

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

## TBX-S1p - broker display instance driven by a Python stand-in for the KMD (proxy, no Windows)

Fourth proxy-only step (C6 note section 7), after TBX-S0, TBX-S1a and TBX-S1.
Prerequisites: an m1n1 build with the v2 display-instance pages (BROKER_EXT_ABI.md
section 6) and the atcphy backend; the stand-in script reviewed offline
against `axd_extconn` (same register offsets).

* Hypothesis: the external display instance behaves as BROKER_EXT_ABI v2
  says, driven only through its page, with the same results a KMD will see.

WHY THIS HYPOTHESIS:
1. The connector block is the tested `axd_extconn` model; the present block
   is the panel broker that already drives the panel.
2. TBX-S1 will have shown the pipe, crossbar and PHY produce a picture.

* Single variable: the m1n1 image with the instance pages (`<sha256>`); the
  stand-in only reads/writes the instance page through the proxy.
* Steps logged in order: read CAP_DISPLAY_INSTANCES and every page's
  INSTANCE; register one pool in instance 1; plug the dock -> EVENT_SEQ +
  HOTPLUG, STATE CONNECTED, EDID dump, mode records dump (with totals);
  SET_MODE (EXPECT_SEQ) -> SETTLE_SEQ + MODE_SETTLED, ACTIVE_MODE; present a
  test pattern -> LATCHED per frame on instance 1 only; unplug during a
  present loop -> LATCHED | NO_SWAP receipts, STATE DISCONNECTED; replug.
* Expected checkpoint: every step matches the model; the panel instance is
  unaffected (its LATCHED cadence unchanged).
* Failure criterion: any mismatch with the model, a present that never
  completes after unplug, or panel latch disturbance.
* Evidence: `.local/tbx/TBX-S1p/` stand-in log, EDID and mode dumps, photo.
* Recovery: RELEASE on the instance, PHY back to USB through the port
  policy, power-cycle to `Running proxy` if needed; no guest involved.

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

## TBX-S1f-b result (EXP2484, 2026-11-15 14:21Z, image 7eed75f1; reported by the architect)

* Record v1: outcome SKIPPED, stage PLAN, reason NO_DP.
  - STATUS 0x108240ef: attached, we are host. PP_5V0 (bits 9:8) was 0 and
    PP_CABLE (bits 15:14) was 1, against 2 and 2 in EXP2477.
  - DATA_STATUS 0x00000071: no DP connection, no pin.
  - Nothing beyond the read ran; `t_done_us` 11279.
* Verdict: **REJECTED as run**. At m1n1 start after a chainload, the port
  controller had not finished power and alternate-mode negotiation.
* Evidence: `.local/experiments/EXP2484-tbxs1fb/` (coldplug.json, tty43.log).
* Next: the bounded wait (m1n1 ab8e9482). Run sheet R1 (TBX-S1f-b2) in
  `S1M_MIRROR.md`, followed by R2 (guest) and R3 (mirror).

## TBX-S1m - mirror in m1n1 (night 2026-11-17)

* Design, images, object-identity proof and the three run sheets:
  `S1M_MIRROR.md`.
* KMD second-target design: `KMD_SECOND_TARGET.md`.
