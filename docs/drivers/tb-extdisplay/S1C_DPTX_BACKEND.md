# TBX-S1c: DPTX PHY backends and the dcpext connect step (2026-11-14)

Scope: the architect's S1c brief. Five requirements:

1. Give the m1n1 DCP DPTX code a small PHY-backend interface, with lpdptx
   as the existing backend and the ATC PHY as the new one.
2. Backend and instance parameters come from a table or the ADT, never
   from model checks; instances are indexed.
3. The built-in panel path must stay byte-for-byte the same in behaviour.
4. Base the branch on the bench m1n1.
5. Offline only: the bench is not touched; this step is handed over
   prepared.

Code: m1n1 branch `tbx/bench-atc`, commit a2bb4c7b. Its parents:

* 85a73e90: TBX op 0x1400/0x1401.
* d4b62694: atcphy API names.
* a29b77bc: atcphy import (BSD-2-Clause, D7).
* bench 4215928f: s2v3-rq2. Bench macho sha 772d2ee7…; its flags are
  `AGX_LOCAL_RESERVE_V2=1 IOMFB_FULL_OWNER=1 AGX_BROKER_LOCK_SPLIT=1
  AGX_SCANOUT_TWO_LAYERS=1`.

Follow-up commit 5327f103 adds the RTKit deadline and records the raw
CONNECT reply (section 3.7); the S1c image is 5327f103.

No `usb/port-dev` commit is needed; the USB line is not in this branch.
The hardware step is TBX-S1c in `HARDWARE_PLAN.md`.

## Sources inspected

* m1n1, read on `tbx/bench-atc`:
  * DPTX code: `src/dcp/dptx_phy.{c,h}`, `src/dcp/dptx_port_ep.{c,h}`.
  * Panel and configuration: `src/dcp.{c,h}` (`dcp_init`,
    `dcp_hdmi_dptx_init`, `dcp_connect_dptx`, `dcp_shutdown`) and
    `src/display.c` (`display_config_*`, `display_get_config`,
    `display_start_dcp`).
  * Bring-up APIs: `src/dcp_iboot.h`, `src/afk.c` (`afk_epic_work`).
  * proxyclient: `m1n1/fw/dcp/dcpav.py` and
    `experiments/dcpext_iboot.py`.
* Asahi Linux 77cb8f2, `drivers/phy/apple/atc.c`:
  * `apple_atc_dp_phy_ops` (lines 2038-2115): `set_mode`, `validate`,
    `configure`.
  * `atcphy_dp_configure`.
* Live J313 contract `config/j313-tb-extdisplay.json`:
  * `ports[1].atc_phy.instance` is 1.
  * `ports[1].dpphy_native` is DFP port 0 of `display-crossbar0`, parent
    `atc1-dpxbar`.
  * `pipes[0]` is `/arm-io/dcpext`, `dart-dcpext`, `dart-dispext0`.
* Asahi Linux 77cb8f2 full tree, already in the local object store
  `.local/reference/asahi-linux-asahi` (`git show HEAD:<path>`, nothing
  downloaded):
  * `drivers/mux/apple-display-crossbar.c` (`GPL-2.0-only OR MIT`);
  * `drivers/gpu/drm/apple/dptxep.{c,h}` and `dcp.c` (DPTX connect, xbar
    `mux_control_select`);
  * `arch/arm64/boot/dts/apple/t8103.dtsi` (`atcphyN_xbar` nodes).
* m1n1 `src/pmgr.c`, `src/dart.c`, `src/asc.c`, `src/rtkit.c`,
  `src/afk.c`, `src/start.S` (`reboot`), `src/wdt.c`.
* J313 ADT dump `.local/tbx/adt-wbt000.bin` (sha256 c1a1ac66…, another
  boot than the contract's ADT; same node structure). PMGR closures are
  from `tools/tb_extdisplay/pmgr_closure.py`.
* Hardware result TBX-S1a `.local/tbx/TBX-S1a/services-rerun.json`: two
  `dcpdptx-port-epic` services and one `disp0-service`.

## 1. WINDOWS CONTRACT

Nothing in this step is guest-visible. The m1n1 changes are proxy-only (op
0x1402) or behind `dptx_phy_*`, which the panel never reaches. The Windows
contract of DESIGN section 1 is unchanged. The external display reaches
Windows only through the broker instance pages (`BROKER_EXT_ABI.md`) once
TBX-S1/S1d have a lit pipe.

## 2. HARDWARE / ASAHI CONTRACT

* **DCP DPTX port.** The firmware is told which PHY drives the DP lanes by
  CONNECT (group 0, command 11).
  * The target word in m1n1 C is `core[3:0] | dfp[7:4] | die[11:8] |
    bit 15`.
  * The firmware answers with the same word and `unk = 0x100`;
    `dptxport_connect` checks both.
  * During link training it calls back: ACTIVATE, GET_MAX_LANE_COUNT,
    SET_ACTIVE_LANE_COUNT, GET/SET_LINK_RATE, and drive settings.
* **ATC PHY DP side** (Asahi atc.c):
  * The DP lanes are configured when the Type-C mux sets the PHY mode
    (`atcphy_set_mode`; here the alt-mode owner, at S1b op 0x1400).
  * `set_mode(PHY_MODE_DP)` does nothing.
  * `validate` reports 4 lanes for DP mode, 2 for USB3+DP and 0 otherwise.
  * `configure` refuses `set_lanes` and voltages. It accepts the link rates
    1620/2700/5400/8100 (0 is a no-op) and programs them through
    `atcphy_dp_configure`.
* **Standalone (LP)DPTX PHY** (`dptx-phy,t8112`, `dptx-phy,t602x`; M2 HDMI).
  It has its own register sequences for activate, lane count and link rate,
  and DFP value 5 or 4. They are unchanged here.
* **J313 pipe.**
  * The coprocessor is `/arm-io/dcpext`, with DARTs `dart-dcpext` and
    `dart-dispext0`, and PMGR device `DISPEXT_CPU0`.
  * It has two DPTX port services (TBX-S1a).
  * Port 1's native DP is ATC instance 1, so the DFP field is 1 and the
    word is 0x8010.

## 3. TRANSLATION

### 3.1 The backend interface (m1n1 `src/dcp/dptx_phy_backend.h`)

```
struct dptx_phy_backend {
    name; bind(phy, node path, ADT node, ADT path);
    activate; set_active_lane_count; set_link_rate;
    dcp_output;      /* DFP field of the remote-port word */
    max_lane_count;  /* GET_MAX_LANE_COUNT answer */
};
```

* **Selection.** `dptx_phy_init(path, dcp_index)` keeps its signature. It
  picks the backend from the node's ADT `compatible` through
  `dptx_phy_compat_table`:
  * `dptx-phy,t8112` selects lpdptx/T8112;
  * `dptx-phy,t602x` selects lpdptx/T602X;
  * `atc-phy,t8103` selects atc.

  A new SoC adds a row, plus a backend only if its sequence differs.
* **lpdptx** (`dptx_phy_lpdptx.c`). This is the former `dptx_phy.c` with
  its register sequences moved unchanged. Only the entry points are now
  static backend operations, and `type` is renamed `variant`.
  `max_lane_count` is 4, the value `dptx_port_ep.c` returned before.
* **atc** (`dptx_phy_atc.c`). It implements the Asahi contract above:
  * `bind` reads the ADT `instance` property and takes the shared PHY
    object `atcphy_adt_get(instance)`.
  * `max_lane_count` is `atcphy_dp_lanes`: 2 for pin D, 4 for pins C and E.
  * `set_active_lane_count` accepts a count up to the mode's lanes and
    writes no register.
  * `set_link_rate` is `atcphy_dp_set_link_rate`.
  * `activate` succeeds only in a DP-capable mode.
  * `dcp_output` is the ATC instance.
* **Shared PHY object.** `atcphy_adt_get()` gives one ATC PHY object per
  instance to every m1n1 user: the TBX ops, the DPTX backend, and later the
  Type-C port owner. The PHY mode and PIPE state live in that object, so two
  copies would disagree. The USB session's line should switch to it when
  merged.
* **Ownership.** `dcp.c` releases the PHY with `free()`, so a backend owns
  no other allocation.
* **Trace.** `dptx_phy_*` also count the calls and keep the last
  arguments and results (`struct dptx_phy_trace`), for TBX-S1c.
* **`dptx_port_ep.c`.**
  * GET_MAX_LANE_COUNT asks the backend.
  * CONNECT and REQUEST_DISPLAY results are stored and readable through
    `dcp_dptx_connect_status()`.
  * `dcp_dptx_connect` still returns 0, as before, so M2 behaviour does not
    change.

### 3.2 Indexed external pipes as data (`src/display_ext.c`)

* The table is `display_ext_pipes[]`, one row each for `dcpext`, `dcpext0`
  and `dcpext4`.
  * The `dcpext` row is J313-verified (contract plus S1a) and shares its
    names with the M2 `display_config_m2`.
  * The `dcpext0` and `dcpext4` rows are copied from `display.c`'s M2
    Pro/Max/Ultra configurations.
* A row applies when its coprocessor node exists in the ADT.
* `display_ext_pipe(i)` returns the i-th present row and
  `display_ext_count()` the number present.
* The PHY is not part of a row. It belongs to the port the sink is on,
  chosen at connect time, and `display_config_t`'s strings are `const`.
  The caller therefore holds the PHY node next to the row.

### 3.3 The proxy-only connect op (`src/tbx_dcpext.c`, P_TBX_DCPEXT_CONNECT 0x1402)

`dcp_init()` cannot boot a second DCP in the bench build, for two reasons:

* Under `DCP_IOMFB_FULL_OWNER` it always initialises
  `"/arm-io/dart-disp0"` SID 4, the panel's PIODMA DART.
* It keeps the PMGR device and die in file scope (`dcp_pmgr_dev`,
  `dcp_die`), which the panel's shutdown path also uses.

So the op does the pipe bring-up itself:

1. Power on the pipe and the ATC PHY.
2. Initialise its own two DARTs.
3. Map missing firmware segments, using the same rule as dcp.c.
4. Boot the ASC through RTKit, then start AFK.
5. Initialise the DPTX PHY through the backend.
6. Start the dpav, dptx-port and iBoot endpoints.
7. CONNECT, REQUEST_DISPLAY and SET_HPD 1.
8. Pump AP calls for at most 10 s.
9. Read iBoot GET_HPD.

It writes a 23-word result block (`struct tbx_dcpext_result`) that
`stage1c_dcpext_connect.py` decodes. It runs once per boot, does no
teardown, and its recovery is a proxy reboot.

### 3.4 Panel path: unchanged (requirement 3)

* **Reachability.** The J313 panel uses `display_config_m1`, which has no
  `dptx_phy`. `display_start_dcp` therefore sets `display_is_dptx = false`.
  `dcp_init` skips both `cfg->dptx_phy[0]` blocks, and `dcp_connect_dptx`
  is never called. Only `dcp_shutdown` frees `dcp->phy`, and that is NULL.
  The changed objects (`dcp/dptx_phy*.o`, `dcp/dptx_port_ep.o`,
  `atcphy_adt.o`, `tbx_*.o`, `display_ext.o`, `proxy.o`) are reachable only
  from the dptx path or the proxy.
* **Disassembly.** `llvm-objdump -dr --no-show-raw-insn` of the bench-flag
  builds before (85a73e90) and after (a2bb4c7b) gives identical output for
  `build/dcp.o` and `build/display.o` (the header changes are declarations
  only). Hashes of the listing without the file-name header:

  | Object | Before | After | Lines |
  |---|---|---|---|
  | `dcp.o` | 126458d95c165a60 | 126458d95c165a60 | 2552 |
  | `display.o` | 1b940f8450481120 | 1b940f8450481120 | 4673 |

  In `dptx_port_ep.o` only the expected functions differ: `dcp_dptx_connect`
  (stores the results), the new `dcp_dptx_connect_status`, and
  `dptxport_call` (max-lanes answer).
* **Tests.**
  * `tests/dptx_phy_test.c`, a host test with a fake ADT and fake ATC,
    covers:
    * backend selection by compatible, including the four refusals:
      unknown compatible, missing node, no `instance` property, no PHY
      object;
    * lpdptx dispatch and variant;
    * the ATC contract: pin D gives 2 lanes, the DFP field equals the
      instance, an over-count is refused, the link rate is passed through
      including atcphy's refusal, and ACTIVATE fails in a non-DP mode;
    * the trace;
    * no duplicate compatibles in the table.
  * `atcphy_test` passes.
  * The m1n1 host suite: 82 pass. Four fail identically on the bench base
    4215928f with this compiler: `asc_tx_gate_test`,
    `hv_autonomous_manifest_test`, `hv_bootstrap_manifest_test`,
    `hv_guest_cpu_state_test`.
  * `tests/test_tb_extdisplay.py`: 32 pass, including the result-layout
    check against the m1n1 header.
* **Image.** The bench-flag macho of a2bb4c7b had sha256
  69e23bb599c2d383a70ad920e1e1b252dc57cd69bb883adafba164f34355c777.
  Re-checked at 5327f103, the S1c image: `dcp.o` and `display.o` have the
  same hashes, `rtkit.o` differs only by the added `rtkit_set_deadline`,
  the host suite is unchanged (82 pass, the same 4 base failures), and
  `test_tb_extdisplay` passes 34/34. Macho sha256
  3390709afce58bf0c6dbeda5b86d7b5005608e7a4d3a655131f5ffac947eaac4. Both
  were built locally with the reused `librust.a`, so the executor rebuilds.

### 3.7 Architect review (2026-11-14): writes, reboot, hang points

**(a) Every write op 0x1402 can cause.** J313 addresses are from the ADT
(arm-io base 0x2_0000_0000).

| Step | Target | Panel / other counterpart (not touched) |
|---|---|---|
| PMGR `pmgr_adt_power_enable("/arm-io/dcpext")` | target ACTIVE, parents first: `RMX` (78), `DISPEXT_FE` (85), `DISPEXT_CPU0` (87). Virtual, so no write: `DISPEXT0_CPU0-V`, `DP0/DP1-SOC-VNAX` | panel `dcp` = `RMX`, `DISP0_FE` (84), `DISP0_CPU0` (132). **`RMX` is shared**: the panel keeps it ACTIVE, so the write sets the target it already has. `ans`/`apcie` closures (`ANS2`, `IMX`, `APCIE`, `APCIE_ST`, `APCIE_GP`, `PCIE_REF`) are disjoint; `smc` has no clock-gates |
| PMGR `pmgr_adt_power_enable("/arm-io/atc-phy1")` | `ATC1_USB_AON` (259), `ATC1_COMMON` (226); `AUSB1_AONUSB-V` virtual. All three are already ACTIVE after S1b (`usb-drd1` closure) | - |
| PMGR reset `DISPEXT_CPU0` | only if a firmware segment had to be mapped (`fw_mappings_created` > 0), as in `dcp_init` | `DISP0_CPU0` |
| `dart-dcpext` (0x27130c000, `mapper-dcpext` SID 0) | `ENABLED_STREAMS` bit 0; a TTBR only if iBoot left it invalid; `STREAM_SELECT`/`STREAM_COMMAND` TLB invalidate; page-table entries in RAM in its own `pt-region` and in m1n1 heap L2 tables | `dart-dcp` 0x23130c000 |
| `dart-dispext0` (0x271304000, `mapper-dispext0` SID 0) | same kinds of writes. SID 4 (`mapper-dispext0-piodma`) is not initialised | `dart-disp0` 0x231304000, SID 0 and SID 4 (full-owner PIODMA) |
| `dcpext` ASC (reg[0] 0x271c00000) | `CPU_CONTROL` (+0x44) start bit; A2I mailbox (+0x8000 block) | panel ASC 0x231c00000 |
| RAM | m1n1 heap buffers (RTKit, AFK rings, EPIC tx/rx), mapped into `dart-dcpext` in the IOVA window vm_base + 0x1000_0000 .. + 0x2000_0000 | the panel's window is in `dart-dcp` |
| ATC1 PHY | only `atcphy_dp_set_link_rate` from a SET_LINK_RATE AP call: ATC1 core / lpdptx regions, the same blocks S1b programs | ATC0 |
| Firmware-side | the `dcpext` firmware drives its own blocks. `dispext0` lists three regions that `disp0` lists too: reg[4] 0x23b3d0000 (0x4000), reg[5] 0x23b738000 (0x1000), reg[6] 0x23bc3c000 (0x1000). m1n1 never writes them. S1a booted the same firmware at the proxy. Guarded by the S1c tool (sha 9f557cfe…), which reads them before (twice, to mark volatile words) and after the request, stops the slot on a changed stable word, and the recovery boot checks the panel | residual risk, firmware-owned, now detected |

Not written by the op: any `disp0`/`dcp` register, DART or SID, dcp.c state
(`dcp_pmgr_dev`, `dcp_die`, global `dcp`), PCIe, ANS, SMC (the
`dp2hdmi`/SMC GPIO code of `dcp_hdmi_dptx_init` is not used), the HPM,
and the crossbars. The PMGR claims are checked by the test
`PmgrClosureTests` against the ADT dump.

**(b) `p.reboot()` and an error mid-op.**
* `P_REBOOT` calls m1n1 `reboot` (`start.S`), which ends in `wdt_reboot`:
  watchdog alarm 0x100000 and `WDT_CTL` = 4, a full SoC reset. `dcpext`,
  its DARTs and every PMGR domain are reset; iBoot runs again. Nothing of
  the op survives.
* The op does no explicit shutdown, on purpose. After `rtkit_boot` the
  firmware may DMA into the RTKit, AFK and EPIC buffers at any time, so
  freeing them could let it write into reused m1n1 heap. `dcp_shutdown`
  follows the same rule ("failure retains every owner buffer/mapping").
* The `dcpext` interrupts are not enabled in the proxy, so a firmware left
  running only fills its own rings until the reboot.
* The only clean-up inside is `dcp_ib_init`'s own EPIC shutdown if the
  iBoot service fails.

**(c) Hang points, now bounded.**

| Wait | Bound |
|---|---|
| `pmgr_set_mode` poll | 10 ms each |
| DART TLB invalidate poll | 100 µs |
| `asc_send` | 200 ms (bounded mode: the op deadline) |
| `rtkit_boot` HELLO / endpoint map | 1 s per message (bounded mode: the op deadline) |
| `afk_epic_start_interface` first-message loop (dpav, dptx-port, iBoot) | **was unbounded** (`while (1)` until the endpoint's first message). Now bounded by `rtkit_set_deadline` (5327f103): `rtkit_recv` returns -1 after the deadline, `afk_epic_work` returns < 0, and the loop exits |
| service announcements | 500 ms per endpoint |
| `afk_epic_command` (CONNECT, REQUEST_DISPLAY, SET_HPD, GET_HPD) | 500 ms each |
| pump | `pump_ms` (≤ 10 s) |
| ATC `readl_poll_timeout` | bounded by its `timeout_us` |

The op deadline is 5 s boot budget + `pump_ms` + 2 s, at most 17 s. When it
expires the op returns with `deadline_hit` = 1. Bounded mode also makes
RTKit quiet (no syslog or crash-log parsing), as in the lifecycle APIs. A
firmware crash is still visible as a stage error.

**CONNECT reply.** Asahi's `dptxport_connect` sends `unk` 0 and treats a
reply `unk` other than 0 as a notice only; the target echo is its
criterion. m1n1 C additionally requires `unk` 0x100 and returns -1
otherwise. The op now records the sent word and the reply's target and
`unk` (result v2), and the tool judges the echo by the Asahi rule. Asahi
and m1n1 C use the same remote-port encoding (`core[3:0] | atc[7:4] |
die[11:8] | bit 15`; `dptxep.h` `DCPDPTX_REMOTE_PORT_*`). So U5 is
source-resolved for the C path; S1c confirms it on this firmware.

**Display crossbar (U16).** Asahi's `apple-display-crossbar.c`, for
`apple,t8103-display-crossbar` at `atcN-dpxbar` (0x50304c000 for ATC1;
power domain `ps_atc1_usb`):
* Probe writes `UNK_TUNABLE` (0xc00) = 0 on t8103.
* Selecting DFP `dpphy` (mux 0) for UFP state s (dispext s >> 1, pipe
  s & 1; J313 `n_ufp` = 2) sequences these registers:
  * `OUT_N_CLK_EN` 0x48, `OUT_UNK_EN` 0x4c, `OUT_PCLK1_EN` 0x40,
    `CROSSBAR_ATC_EN` 0x70 (bit 8 = dpphy);
  * `CROSSBAR_MUX_CTRL` 0x60 (DPPHY_SELECT0/1 = s at bits 23:20 / 11:8);
  * `FIFO_WR/RD_N_CLK_EN` 0x04/0x28, `FIFO_WR/RD_UNK_EN` 0x08/0x2c,
    `FIFO_WR_DPTX_CLK_EN` 0x00, `FIFO_RD_PCLK1_EN` 0x20;
  * `CROSSBAR_DISPEXT_EN` 0x50;
  * finally a toggle of `FIFO_RD_PCLK1_EN` with a 10 µs gap (a hardware
    quirk).
* The DCP driver selects the mux at probe (`mux-index`) and points
  `apple,dptx-phy` at the ATC instance. That is the order S1c's successor
  would follow: the PHY in DP (S1b), the crossbar route, then CONNECT.
* The ADT's `display-crossbar0` has no `reg`; it only names
  `dispext0` → `atc0`/`atc1`.
* Using this source needs a licence decision like D7 (MIT option). Until
  then only facts are recorded, and no code exists.

### 3.8 TBX-S1c2: display-crossbar route (m1n1 5a11d6c2, our own code)

* **Windows contract:** none (proxy-only op 0x1403).
* **Hardware contract:** the facts of 3.7. Per DFP (native PHY / DP-in
  0 / DP-in 1) there is one bit in the output and DFP-enable registers
  (8 / 0 / 4) and two 4-bit UFP selectors in 0x060 (23:20+11:8 / 15:12+3:0
  / 19:16+7:4). Per UFP state s there is one bit in the FIFO and
  UFP-enable registers, and bit 2s in 0x02c. The read-side pixel-clock
  toggle is the documented quirk. The t8103 generation has 2 UFP states
  and tunable 0.
* **Translation:**
  * `tbx_dpxbar_plan.c` turns (generation, DFP, state) into 19 ordered
    read-modify-write steps: the tunable, then quiesce the DFP output,
    then the selectors, then ungate the N clocks, then the enables, then
    the quirk toggle.
  * `tbx_dpxbar.c` resolves everything from the ADT:
    * the ATC by `instance`;
    * its `atc-dpphy`, whose `dp-switch-dfp-port` is the DFP;
    * the dpphy's `dpxbar-parent`, whose compatible is the generation row
      and whose reg[0] is the base;
    * the power set of the `usb-drd` whose `atc-phy-parent` is the ATC;
    * the UFP state, `(dp-switch-ufp-endpoint << 1) | dp-switch-ufp-port`
      of the pipe's coprocessor. The pipe and the port must share
      `dp-switch-parent`.

    It refuses an already-enabled DFP and reports the registers before and
    after.
  * The state encoding follows the documented meaning of a state
    (dispext s >> 1, pipe s & 1); for J313 it gives 0. That is an
    inference from the source's semantics, confirmed or refuted by S1c2.
* **Panel path:** `dcp.o`, `display.o` and `rtkit.o` disassemble
  identically to 5327f103. Host test `tbx_dpxbar_plan_test` (5 cases)
  passes; the m1n1 host suite has 83 passing, with the same 4 base
  failures.
* **Still unknown:**
  * whether the route is the missing piece (S1c2 against S1c);
  * the meaning of the status mirrors at 0x800+ (recorded only);
  * the disconnect sequence (not needed for a one-shot proxy step; the
    proxy reboot resets the crossbar).
* **PORTABILITY:**
  * A new crossbar generation with the same layout (t8112: 4 UFP states;
    t600x: 9; tunables per SoC) is a row in `tbx_dpxbar_gens` once its
    values are verified.
  * The t602x layout differs and needs its own plan function.
  * DP-in (USB4 tunnel) routes are the same op with the `atc-dpin` node
    as the DFP.

### 3.9 EXP2418 (TBX-S1c) analysis: REQUEST_DISPLAY -110

**Observed** (`.local/tbx/TBX-S1c/port1-recovered.json`, result v2):
- stage DONE, no deadline, `max_lanes` 2;
- CONNECT 0x8010 echoed with `unk` 0, so m1n1's `connect_ret` is -1 and the Asahi rule passes;
- REQUEST_DISPLAY -110, SET_HPD 0;
- one ACTIVATE, no lane-count or link-rate call;
- iBoot HPD 0, no modes; `fw_mappings` 0.

The host tool died on its own 3 s UART timeout (the op runs up to about
17 s), so the guard's after-reads were not taken. The proxy stayed alive.

**What -110 is.** `afk_epic_command` gives up after
`AFK_EPIC_COMMAND_TIMEOUT_USEC` = 500 ms (m1n1 `src/afk.c:744`) and
returns -ETIMEDOUT.

**Why our op hits it (ranked):**

1. **AP calls are parked while a command waits.** This explains -110
   itself.
   * While `afk_epic_command` polls for the REQUEST_DISPLAY reply, every
     non-reply message on the same endpoint goes to a one-message
     deferred slot (`src/afk.c:671-674`; `afk_deferred_message.h`, a
     single `valid` slot).
   * It is answered only by a later `afk_epic_work`
     (`src/afk.c:430-434` → `afk_epic_dispatch_deferred`, `src/afk.c:715`).
   * A firmware that issues ACTIVATE while handling REQUEST_DISPLAY
     therefore waits for us while we wait for it, until the 500 ms
     timeout. Then the pump answers ACTIVATE, which fits
     `activate_calls` = 1.
   * The same pattern exists in m1n1's own M2 HDMI path, which ignores
     the result: `dcp_dptx_connect` in `src/dcp/dptx_port_ep.c:539-541`,
     then polls `dcp_ib_get_hpd` (`src/display.c:1222`, `:1248`).
   * Asahi services AP calls in a separate context and also ignores the
     REQUEST_DISPLAY return (`drivers/gpu/drm/apple/dcp.c:383`); its AFK
     call timeout is 1 s (`afk.c:951`).
   * **Not proven yet:** the timing of the ACTIVATE was not recorded.
     m1n1 709b939f adds the timestamps (result v3) to settle it.
   * Second-order risk: two AP calls inside one wait would block the ring
     (the slot is full, so the second message is left unread).
2. **No display-crossbar route (U16).** This explains the missing AUX and
   link training, not the -110.
   * After ACTIVATE the firmware would read the sink's DPCD over AUX and
     then configure the link. That produces SET_ACTIVE_LANE_COUNT (which
     completes Asahi's `linkcfg_completion`, `dptxep.c:334`) and
     SET_LINK_RATE. Neither came, and no HPD or modes either.
   * The only difference between our op and Asahi's working ATC flow
     (t600x HDMI on atcphy3) is the crossbar.
   * Asahi puts the PHY in DP mode (typec mux, our S1b) and selects the
     crossbar before CONNECT (`dcp.c:1263`, `mux_control_select` at
     probe). The ATC ACTIVATE needs nothing more (`dptxep.c:474-491`,
     nothing when `typec_mux` is set).
   * m1n1's working M2 flow uses a standalone PHY with no crossbar.
   * **Sufficient for "no AUX"; not needed for the -110**, which item 1
     already explains. It would also block REQUEST_DISPLAY only if the
     firmware holds that reply until the link is up; the v3 timing tells.
3. **SET_HPD sent too early.** We send it right after REQUEST_DISPLAY.
   Asahi sends it only after `linkcfg_completion` and only for a
   DisplayPort connector (`dcp.c:387-399`); m1n1's M2 path never sends
   it. Low to medium.
4. **IOMFB endpoint not started.** Asahi starts IOMFB after iBoot/DPTX
   and before any connect (`dcp.c:523-559`). m1n1's M2 flow works with
   iBoot only. Low.
5. **Pin D, 2 lanes.** The Asahi reference used DP state C (4 lanes).
   atc.c supports USB3+DP, and GET_MAX_LANE_COUNT answers 2. Low.

**Tool fixes:**
* **Host timeout.** The host UART timeout is raised to the op deadline
  (5 s + pump + 2 s) plus 15 s for the request and restored afterwards.
* **Pending file and `--recover`.** Before sending, the tool writes
  `<output>.pending.json` (result-buffer address, guard regions and both
  before-reads). On any host failure it prints the `--recover` command
  and exits 3. `--recover` (read-only, never resends) reads the result
  block and takes the guard's after-reads in a new session.
* **Verdict rule.** REQUEST_DISPLAY -110 is now an observation, not a
  failure: Asahi and the m1n1 M2 path both ignore the return. Other
  negative values still fail.
* **S1c2 tool.** It gets the same pending/`--recover` mode.

**Next step, one variable:** TBX-S1c2, the crossbar route, on m1n1
709b939f, which is the route op plus the v3 timing. The timing is a
diagnostic and does not change behaviour.

If the route is the missing piece, the S1c measurement after it shows a
SET_LINK_RATE (`t_rate_us` set) and SET_ACTIVE_LANE_COUNT, then iBoot HPD
with modes. If it still shows only ACTIVATE, the next variable is item 1:
answer parked AP calls inside the command wait (an m1n1 AFK change, with
the panel proof).

### 3.9a EXP2427 (TBX-S1c2) result

* The route op PASSed (base 0x50304c000, 19 steps); the guard was clean.
* The connect picture was unchanged from EXP2418: echo 0x8010 `unk` 0,
  REQUEST_DISPLAY -110, one ACTIVATE, no lane-count or link-rate call.
* The v3 timing confirms 3.9 item 1:
  * CONNECT at 141.65 ms;
  * REQUEST_DISPLAY timed out at 641.84 ms;
  * ACTIVATE answered at 642.10 ms, 0.26 ms after the wait ended.
* So the route is excluded as the cause, and S1c3 is next. The tool's
  outcome names are now split: `CONNECT_ACTIVATE_ONLY` is separate from
  `CONNECT_LINK_CONFIG`.

### 3.10 Next variable: answering AP calls inside the AFK wait (m1n1 9f5876e8, call log e849f8d2)

* **Windows contract:** none (proxy-only).
* **Hardware/firmware contract:** the DCP firmware may make AP calls on the
  dptx-port endpoint while it handles our command and wait for the answer
  (EXP2418, 3.9 item 1). Asahi answers received calls independently of an
  outstanding command (`afk.c` 441-511, 737-738, 951; GPL-2.0-only OR MIT).
* **Translation:**
  * `afk_wait_policy.c` classifies a message seen during
    `afk_epic_command`'s wait as REPLY, DEFER (old behaviour) or SERVE.
    SERVE means a standard-service call is answered at once via
    `afk_epic_handle_std_service`, as `afk_epic_notify_handler` would.
  * SERVE happens only when the endpoint's `serve_calls_in_wait` flag is
    set. Only `dcp_dptx_serve_calls_in_wait()` sets it, called only by op
    0x1402 with flags bit 0, for the external pipe's DPTX port endpoint
    (an instance parameter).
  * Result v4 adds `flags` and `calls_served_in_wait`.
  * Attribution: `3rdparty_licenses/NOTICE.asahi-afk` (the approach; no
    code taken; D8).
* **Shared code, panel unchanged:** the panel DCP uses the same `afk.c`.
  * Its endpoints are `calloc`ed, so the flag is false, and nothing on the
    panel path calls the setter.
  * With the flag false the policy equals the old rule for every (type,
    category, subtype): exhaustive host test `afk_wait_policy_test`.
  * Disassembly: the panel-path objects (`dcp`, `display`, `rtkit`,
    `dcp_iboot`, `dpav_ep`, `system_ep`) are identical. `afk.o` changes
    only in the guarded branch of `afk_epic_command_backend_poll_one`, plus
    two accessors and `__LINE__` immediates.
  * Enabling it for the panel is a separate, later proof.
* **Still unknown:**
  * whether the firmware actually calls inside the wait (S1c2's v3 timing
    answers that);
  * a second AP call arriving while one is being answered: it is handled
    in the next loop iteration, and the deferred slot is no longer
    involved for this endpoint.
* **Measurement (e849f8d2):** the DPTX port endpoint logs its first 24
  AP calls with time stamps (result v5), so S1c3 records the real call
  order. The expected sequence and its sources are in HARDWARE_PLAN
  TBX-S1c3.
* **PORTABILITY:** independent of SoC and firmware version; any endpoint
  can opt in.

### 3.11 EXP2442 (TBX-S1c3) CONFIRMED

* The executor's build of e849f8d2 had sha 94d567b6…; the diff contained
  the 14 expected files, and the panel objects were identical.
* With `--serve-ap-calls`: stage DONE, flags 1, `calls_served_in_wait` 3,
  `call_count` 22.
* Timing:

  | Event | Time |
  |---|---|
  | CONNECT | 141.761 ms |
  | ACTIVATE (inside the wait) | 142.489 ms |
  | REQUEST_DISPLAY returns 0 | 142.599 ms |
  | SET_HPD returns 0 | 157.115 ms |
  | SET_LINK_RATE 5400, 2 lanes | 187.379 ms |

* iBoot reports HPD 1, 45 timings and 16 colour modes; outcome
  `CONNECT_AUX_MODES`.
* Call order: GET_SUPPORTS_HPD, GET_MAX_LANE_COUNT, ACTIVATE,
  SET_TILED_DISPLAY_HINTS, GET_MAX_LINK_RATE, GET_SUPPORTS_DOWN_SPREAD,
  GET_MAX_LINK_RATE, SET_DOWN_SPREAD, WILL_CHANGE_LINK_CONFIG,
  SET_ACTIVE_LANE_COUNT, SET_LINK_RATE, DID_CHANGE_LINK_CONFIG,
  GET_SUPPORTS_DOWN_SPREAD, SET_ACTIVE_LANE_COUNT, then 4 ×
  SET_DRIVE_SETTINGS / GET_MAX_DRIVE_SETTINGS.
* Against the hypothesis in HARDWARE_PLAN S1c3:
  * the queries do come first;
  * WILL_CHANGE / DID_CHANGE bracket the lane-count and rate setting;
  * in this run the lane count came **before** the rate inside the
    bracket, and once more after it;
  * drive settings follow, as expected.

  The order hypothesis is confirmed in structure, with lane count before
  rate.
* Early HPD did not prevent training, so S1c4 is not needed.
* The m1n1 CONNECT rule (`unk` 0x100) reported the correct echo as -1. It
  is fixed on the branch (71756d9d; on the new base e04fe7e4): the echoed
  target alone is the check, as in Asahi.

### 3.12 TBX line moved onto the new bench base (ecc084da)

* **Base.** `gpu/rst2-reset-path` ecc084da (RST-1 995e1957, RST-2A
  ecafa286, RST-2B c630b6c2 and RST-2C ecc084da on rq2 4215928f). It was
  fetched locally from `.local/m1n1-wt-rst2`.
* **New branch.** `tbx/rst2-atc` e04fe7e4 = ecc084da + all 13 TBX commits
  4215928f..71756d9d, replayed. The only conflict was the host-test list
  (`hv_ntos_identity_test` vs `atcphy_test`); both were kept.
* **Commit mapping:**

  | Old | New | Old | New |
  |---|---|---|---|
  | a29b77bc | 47eef86d | 709b939f | 679c6f9a |
  | d4b62694 | dfc94c15 | c8797f2f | 9af19840 |
  | 85a73e90 | 3f8cb393 | 9f5876e8 | bc4abcc9 |
  | a2bb4c7b | 6fac640c | e849f8d2 | ab15714a |
  | 5327f103 | d99a9de8 | 5d2c5b64 | c3df060a |
  | 5a11d6c2 | 87cad284 | 71756d9d | e04fe7e4 |

* **Identity against a plain build of ecc084da** (bench flags; same local
  toolchain and reused `librust.a` for both builds):
  * 197 objects disassemble identically, including every panel/DCP/IOMFB
    object and every HV object, the RST-1/2 changes among them.
  * Differences are only in the files the TBX line touches:
    * `rtkit.o`: `rtkit_set_deadline` added; no other change.
    * `afk.o`: the guarded branch in
      `afk_epic_command_backend_poll_one` and two accessors; the rest
      `__LINE__` constants.
    * `usb.o`: `usb_iodev_shutdown_one` added; the other differences are
      `.rodata.str` relocation offsets only, no instruction changed.
    * `kboot_atc.o`: the table move, Linux kboot path only.
    * `dcp/dptx_phy.o`, `dcp/dptx_port_ep.o`, `proxy.o`: TBX code.
    * The new files.
* **Host suite.** 85 pass; the same 4 failures as the base
  (`asc_tx_gate`, `hv_autonomous_manifest`, `hv_bootstrap_manifest`,
  `hv_guest_cpu_state`).
* **Reference macho** (local, clean tag e04fe7e4, reused librust):
  sha256 18b1f2db5361564f16a470e88705d3998c272c1c4b18e3214de2b4e840ee16e0.
  The executor's builds use another toolchain, so a byte-equal macho is
  not expected; the object-level comparison is the proof.
* **Use.** S1e runs on 5d2c5b64 (old base) as ordered. All later TBX steps
  use `tbx/rst2-atc`.

### 3.13 EXP2443 (TBX-S1e) analysis: SET_MODE -110

1. **SET_MODE waits.**
   * m1n1 iBoot: generic AFK 500 ms (`dcp_iboot.c:180-190` →
     `afk_epic_command`, `afk.c:744`). The M2 external path retries once
     after 500 ms (`display.c:1294-1300`). The bench panel uses IOMFB
     full-owner, not iBoot SET_MODE.
   * Asahi (IOMFB `set_digital_out_mode`): 8.5 s, because the firmware's
     modeset timeout is about 8 s (`iomfb_template.c:1250-1256`). Every
     endpoint is received concurrently (`afk.c` work queues 737-738), so
     DPTX AP calls during the modeset are answered.
2. **Does the S1c3 opt-in act during an iBoot wait? No.**
   * It classifies messages on the waiting endpoint only (DPTX).
   * During an iBoot wait, `afk_epic_command_transport_step` (`afk.c:617`)
     consumes a doorbell meant for another endpoint and returns 0. The
     other ring is read only by `afk_epic_work`.
3. **"EPIC: rtkit_recv failed!" was not a real receive error.**
   * It comes from `afk_epic_poll` (`afk.c:190`) inside the frame op's
     `afk_epic_work` (HPD loop): `rtkit_recv_one_dispatch` refuses once a
     bounded deadline has expired (`rtkit.c:597`).
   * That deadline was armed by op 0x1402 (5 s + pump + 2 s from its
     start) and never cleared.
   * The command path uses `rtkit_recv_one_quiet` (`rtkit.c:510`), which
     ignores the deadline, so GET_HPD and SET_POWER still worked.
   * Fixed in c5233f1d: the frame op arms and clears its own deadline.
4. **Ranking of the candidates:**
   1. (c)+(d) together: the Asahi wait semantics (8.5 s and answering AP
      calls).
   2. (b) HPD order: low (EXP2442 trained with early HPD).
   3. (a) bandwidth: very low (about 3.7 Gbit/s needed, 8.64 available).
5. **Next step:** TBX-S1e2 on c5233f1d (HARDWARE_PLAN).

### 3.14 TBX-S1d: `dcp_ext.c` (m1n1 tbx/rst2-atc 8150e563)

* **What it is.** The proxy-proven bring-up became a production unit:
  * `dcp_ext_boot` (power, own DARTs, firmware mappings, RTKit under an
    optional deadline, AFK, PHY backend, dpav/dptx/iBoot endpoints, opt-in
    answering of DPTX AP calls);
  * `dcp_ext_connect` (CONNECT, REQUEST_DISPLAY, HPD now or after the link
    configuration);
  * `dcp_ext_pump`;
  * `dcp_ext_set_mode` (DPTX calls answered in the wait);
  * `dcp_ext_alloc_fb` / `dcp_ext_show`.
* **Per-instance state** (PMGR device, die, PHY node) lives in `dcp_ext_t`.
* **The panel keeps `dcp_init()` untouched.** Folding both into one
  `dcp_init` would change `dcp.o` and needs its own panel proof; that is
  deliberately deferred.
* **The TBX ops 0x1402 and 0x1404 are wrappers** with the same result
  blocks, stage numbers (the `dcp_ext_stage` values equal the TBX stage
  values) and prints.
* **Proof.** Against ecc084da, 195 objects are identical; the differences
  are only the TBX-touched files and the new `dcp_ext.o`. An apparent
  `usb_dwc3.o` difference in a pre-commit build was the USB product
  string's length (BUILD_TAG with "-dirty"); it is identical in the clean
  build.
* **Op 0x1405** (f344e820) dumps every iBoot timing and colour mode.

### 3.5 Ownership

| Concern | Owner |
|---|---|
| ATC PHY mode (USB3+DP / DP) | alt-mode owner in m1n1; at S1c the TBX op 0x1400 |
| Pipe coprocessor boot, DARTs, firmware mappings | m1n1 (proxy op now; `dcp_init` for N instances at S1d) |
| DPTX AP calls → PHY | m1n1 `dptx_port_ep.c` + backend |
| Display crossbar route | m1n1 (not implemented; U16) |
| Recovery | proxy reboot (S1c); teardown order of DESIGN 3.5 later |

### 3.6 What S1d must add (from the S1c findings)

To make `dcp_init()` serve N instances:

* Take the PIODMA DART path and SID from the instance. The ADT has
  `dart-dispext0/mapper-dispext0-piodma`.
* Move `dcp_pmgr_dev` and `dcp_die` into `dcp_dev_t`.
* Make dp2hdmi optional; J313 has no `dp2hdmi-gpio`.
* Take the PHY node outside the const `display_config_t`.
* Check the `V13_5` firmware gate against the bench firmware.

The panel proof is repeated for each of these.

## 4. WHAT IS STILL UNKNOWN

| Id | Unknown | Resolved by |
|---|---|---|
| U5 | the m1n1 C and Asahi encodings agree (source); does this `dcpext` firmware echo it, and with which `unk`? | TBX-S1c `connect_resp_target` / `connect_resp_unk` |
| U16 | the register sequence is now known from the local Asahi source (3.7). Open: the licence decision to use it, and whether AUX works without it | licence decision; S1c outcome `CONNECT_NO_AUX` vs `CONNECT_AP_CALLS` |
| U3 | max link rate actually trained | AP-call trace (`last_rate_mbps`) at S1c/S1 |
| U13 | ATC tunable/eFuse order | lane quality once a link trains |

## PORTABILITY (M2-M5)

* **New ATC generations.** A new ATC PHY generation needs three things,
  and no change to the DPTX code:
  * a row in `dptx_phy_compat_table`;
  * an `atcphy_supported()` generation;
  * an `atcphy_adt.c` region-table row.
* **Instance numbers.** The instance comes from the ADT `instance`
  property, so no path parsing or model check is involved.
* **Standalone PHYs.** These (M2 Pro/Max HDMI, later SoCs) stay rows in
  the same table.
* **Pipes.** More pipes (M1/M2 Pro/Max/Ultra and later) are more rows in
  `display_ext_pipes[]`, each applying by ADT presence. The second die is
  the `die` field.
* **Remote-port word.** It carries core, DFP and die. A multi-die machine
  sets `die` from the row, and a tunnelled DP-in (USB4) would use the DFP
  numbers of the `dpin` endpoints (`StandalonePhy` values 4/5 stay with
  lpdptx).
* **Test-side shim.** The host-test shim (`tests/dptx_phy_host_shim.h`)
  keeps backend selection testable without hardware for every new row.
