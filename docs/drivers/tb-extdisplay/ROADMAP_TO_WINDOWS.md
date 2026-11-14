# External display: from the proxy test frame to Windows output (2026-11-14)

Status this document starts from:
* **EXP2442 (TBX-S1c3) CONFIRMED.** With AP calls answered inside the AFK
  wait, REQUEST_DISPLAY returns 0 and the `dcpext` firmware trains a
  2-lane HBR2 link (SET_LINK_RATE 5400). iBoot reports HPD with 45 timings
  and 16 colour modes.
* **TBX-S1e** (one solid frame through iBoot, op 0x1404) is running.

Everything below is the plan for the guest. The four contract sections are
in DESIGN.md and BROKER_EXT_ABI.md; this note orders the steps and names
the smallest guest step.

## 1. Who owns what while a guest runs (unchanged decisions D2, D3, D6)

| Concern | Owner | Mechanism |
|---|---|---|
| `dcpext` coprocessor, its DARTs, link bring-up, modes, swaps | m1n1 (D2) | one display instance per pipe; the panel is instance 0, `dcpext` instance 1 (BROKER_EXT_ABI v2) |
| ATC PHY mode for DP | m1n1 alt-mode policy, coordinated with the USB port driver through the mailbox (D6; PHY_PLAN/PHY_REQUEST) | xHCI stopped around every PHY change (DWC3 rule) |
| HPM interrupt (pin 106), HPM decode | m1n1 (D3 revised) | `axd_hpm` + `axd_altmode` linked into m1n1 |
| Display crossbar route | m1n1 | `tbx_dpxbar_plan` facts, as op 0x1403 does today |
| Second display target, VidPN, presents to instance 1 | GPU KMD | child descriptor from instance 1's CONNECTOR/FLAGS; present block of instance 1 |
| ACPI resources (instance pages, `_DSD` list) | Mu generator | one QWordMemory per instance page |

## 2. Steps (each is one hardware variable; panel identity is proven every time)

1. **S1e, proxy: picture.** One solid frame through iBoot. This is in
   progress.
2. **S1d, m1n1 production code, offline then proxy.**
   * Fold the proxy-only bring-up into `dcp_init` for N instances:
     * a per-instance PIODMA DART and SID (`mapper-dispext0-piodma` SID 4);
     * the PMGR device and die in `dcp_dev_t` instead of file-scope
       globals;
     * dp2hdmi optional;
     * the PHY outside the const `display_config_t`;
     * the AFK answer-in-wait flag set for the `dcpext` DPTX endpoint.
   * Proxy check: the same S1c3/S1e results through `dcp_init` instead of
     the TBX ops.
3. **S1f, m1n1 boot-time cold plug, no guest change.**
   * At m1n1 start, before the guest:
     1. read the HPM (an already attached DP partner);
     2. ask the USB port owner for PHY mode USB3_DP (or DP), and do it
        before the guest's xHCI starts, so no live stop is needed;
     3. route the crossbar;
     4. connect;
     5. set a fixed mode (the preferred timing ≤ link budget, section 4);
     6. keep scanning out a m1n1 test pattern.
   * Checkpoint: the pattern stays on the monitor through guest boot. The
     guest is unaware of it.
4. **S1p, m1n1 broker instance page for `dcpext`, Python stand-in for the
   KMD.**
   * Instance page 1: present block plus connector block (STATE CONNECTED,
     EDID window, mode records from the iBoot timing list, SET_MODE).
   * Driven at the proxy by a script that registers a pool, presents a
     surface and reads LATCHED.
   * Open question to settle here: the present path. iBoot SET_SURFACE
     with async swaps (`dcp_ib_swap_async_*`, swap id → latch), or the
     IOMFB endpoint on `dcpext`, which the panel uses in full-owner mode.
     The smallest correct choice is iBoot swaps; IOMFB is preferred for
     multi-layer parity with the panel.
5. **S2a, the smallest guest step.** Covered in section 3.
6. **S3, hot plug.**
   * The HPM IRQ in m1n1 drives the alt-mode policy.
   * PHY changes go through the USB port driver mailbox (xHCI stop/start).
   * The instance raises HOTPLUG / EVENT_SEQ; the KMD calls
     `DxgkCbIndicateChildStatus`.
   * Unplug: NO_SWAP latches, DISCONNECTED.
7. **S4, mode switching from Windows.** VidPN commits drive SET_MODE
   (EXPECT_SEQ / SETTLE_SEQ) through the m1n1 iBoot SET_MODE.
8. **Later.** Port 0 (standalone profile only), DP audio, 4 lanes
   (section 4).

## 3. Smallest guest step (S2a): cold plug, fixed mode, second target

**What it is:**
* The monitor is connected before boot.
* m1n1 (S1f) has the link up and a fixed mode.
* Instance page 1 reports CONNECTED with exactly one mode record (the mode
  m1n1 set).
* The KMD reports a second target that is always connected, with that
  single mode.
* Windows can extend the desktop onto it; presents to instance 1 go
  through its present block.
* No hot plug and no mode switch.

**Preconditions, each already hardware-validated or proven offline before
S2a:**
1. S1e picture; S1d and S1f proxy and boot checks pass.
2. m1n1 instance pages (ABI v2) with the panel instance aliasing today's
   panel broker. Panel identity is proven by disassembly and by a normal
   GPU package boot passing the perf gate.
3. Mu publishes the instance page resources and the `_DSD` key. An old KMD
   ignores unknown resources (BROKER_EXT_ABI section 1).
4. The KMD branch with per-display state (`arch/c6-per-display`:
   `Display[4]`, `SourceToTarget[]`) and the second child behind a
   registry switch. The default stays single-display, so the GPU-visible
   recovery profile is unchanged.
5. **Agreed with the USB session (2026-11-14, `usb/port-dev` 1d0dab17).**
   * m1n1 puts the port-1 PHY into USB3_DP before handoff and publishes
     PHY_PLAN reason 4 "boot" (already executed).
   * The port driver adopts it and creates only the xHCI child.
   * The dock's USB runs at **USB2** in this step: the PIPE switch to USB3
     must follow DWC3 core init, which Mu does after handoff. USB3 comes
     with their executor P3.
   * To observe: Mu's DWC3 soft reset (GUSB3PIPECTL.PHYSOFTRST) while the
     PHY is already in USB3_DP. Check the DP picture and USB after Mu
     starts.

**Checkpoint:** Settings shows two displays; the external one shows the
desktop at the fixed mode; the internal panel is unaffected; recovery
works.

## 4. Link budget with this dock (2 lanes HBR2, pin D)

| Item | Value |
|---|---|
| Payload | 2 × 5.4 Gbit/s × 8/10 (8b/10b) = 8.64 Gbit/s |
| 1920×1080 @ 60 (148.5 MHz, 24 bpp) | 3.56 Gbit/s, fits |
| 2560×1440 @ 60 (CVT-RB 241.5 MHz, 24 bpp) | 5.80 Gbit/s, fits (10 bpc: 7.25, fits) |
| 2560×1440 @ 75 (about 300 MHz) | about 7.2 Gbit/s, fits |
| 3840×2160 @ 30 (297 MHz, 24 bpp) | 7.13 Gbit/s, fits (10 bpc: 8.91, does not fit) |
| 3840×2160 @ 60 (533–594 MHz) | 12.8–14.3 Gbit/s, does not fit at 4:4:4/RGB; only with 4:2:0 (about 7.1) or DSC, neither verified |

Maximum: 1440p60 (or 4K30) at 8 bpc.

**Converter limit.** The dock converts DP to HDMI (DESIGN 2.7). Its HDMI
TMDS limit can cut the list further (U14). The 45 timings iBoot reported
are the ground truth. S1e records the first 8; the full list is one more
read in the same session (`dcp_ib_get_timing_modes` returns all of them),
proposed as an addition to S1e's tool output.

**4 lanes (pin C or E)** needs all of:
1. **The dock must offer C or E as UFP_D.** This is not yet known. The
   dock's DP capabilities VDO is the `mode_data` word of DP_SID_STATUS
   (0x58: `u8 mode_status`, then le32 `status_tx`, `status_rx`,
   `configure`, `mode_data`; Asahi tipd `tps6598x.h:331-337`).
   * The port-1 S0 snapshots were taken before SSPS 0 and show all zeros.
   * One read-only S0c read after attach answers it: bits 23:16 of
     `mode_data` = UFP_D pin assignments (A=bit 0 … E=bit 4).
2. **The port controller must pick C/E.** With a multi-function partner it
   picks D (EXP2408: DATA_STATUS pin D with USB3).
   * Forcing C/E needs a host command to the CD3217 that no local source
     documents. Asahi's tipd does not do it; macOS AppleHPM is the only
     reference.
   * New unknown U17.
3. **USB3 on that port is lost** (all four lanes carry DP; the dock falls
   back to USB 2). That trade-off is the user's.
4. **m1n1:** ATC PHY mode DP (`atcphy_set_mode` DP, `DP_BOTH_PMA` per
   orientation); GET_MAX_LANE_COUNT then answers 4 (the ATC backend reads
   it from the mode).

**Verdict for this dock:** 4 lanes are unconfirmed. Until U17 is solved,
4K60 is out of reach; 1440p60 is the practical maximum.
