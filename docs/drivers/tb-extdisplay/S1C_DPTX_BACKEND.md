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
* **Image.** The bench-flag macho has sha256
  69e23bb599c2d383a70ad920e1e1b252dc57cd69bb883adafba164f34355c777. It was
  built locally with the reused `librust.a`, so the executor rebuilds it.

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
| U5 | whether the J313 `dcpext` firmware echoes the m1n1 C remote-port word | TBX-S1c `connect_ret` |
| U16 | the display-crossbar route registers, and whether AUX reaches the sink without them (DESIGN section 4) | Asahi crossbar source (needs permission) or a macOS trace; S1c shows whether AP calls arrive anyway |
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
