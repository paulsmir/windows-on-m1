# TBX-S1m: "mirror in m1n1", and the run sheets that lead to it

Status 2026-11-17, offline only. Nothing here has run on hardware.

## 1. What it is

This is the shortest path to a monitor showing Windows. m1n1 shows on the external display (the
dcpext pipe the boot-time cold plug brought up) whatever the internal
panel shows, scaled with the panel's aspect. There is no KMD, UMD or Mu
change: Windows does not know the monitor exists.

**Sources inspected:**
- m1n1 on gpu/bench-int 54c329a4: `hv_agx_power_mmio.c` (service tick
  `hv_agx_scanout_service_run_once`, broker/service locks, ops table);
  `hv_agx_scanout_service.{c,h}` (pool register: contiguous PA, `owns_pool`,
  `request`, A1 `EMERGENCY_POLL`/`EMERGENCY`); `display.c`
  (`display_guest_surface_info`); `dcp_iboot.c` (asynchronous swap with
  source/target rectangles); `afk.c` / `afk_command.c` (`afk_epic_work`,
  `afk_epic_service_pending`, command poll); `rtkit.c` (a bounded, expired
  deadline makes every receive fail).
- The TBX line: `dcp_ext.c` (DARTs, `dcp_ext_alloc_fb` IOVA rule) and
  `tbx_coldplug.c`.
- The bench launcher (`prepare.sh` / `launch-exp.sh` from the tool backup):
  the experiment m1n1 is chainloaded once from the bench proxy, then
  `run_uefi.py` starts the guest in that instance. The cold plug therefore
  runs once per launch, inside a chainload, as in EXP2484.
- Asahi `drivers/gpu/drm/apple/iomfb*.c` (GPL-2.0-only OR MIT; behaviour
  only, nothing taken): the iBoot/IOMFB swap carries per-layer source and
  destination rectangles, and the DCP scales between them.

### Code (m1n1 branch `tbx/benchint-atc`, `.local/m1n1-wt-tbx-atcphy`)

| Commit | What |
|---|---|
| ab8e9482 | Cold plug waits up to 10 s for DP alternate mode (EXP2484); record v2 adds `hpm_reads`, `hpm_wait_us`; `tbx_coldplug_ext()` |
| 9c91c693 | `TBX_MIRROR=1`: `tbx_mirror.c` (runtime), `tbx_mirror_plan.c` (pure rules), hook in `hv_agx_scanout_service_run_once` |
| 71a80f85 | `TBX_MIRROR_NOSCALE=1`: R3's fallback, the panel placed 1:1, centred and cropped (`tbx_mirror_place_1to1`) |

### Ownership

| Concern | Owner |
|---|---|
| Internal panel, broker, service, PD-1, A1 | unchanged; the mirror only reads `scanout_service` and `scanout_broker` |
| External pipe after guest entry (dcpext RTKit/AFK, its two DARTs, iBoot swaps) | `tbx_mirror_step`, from the scanout-service tick, inside the broker lock, after the service step |
| Port controller, ATC PHY mode | USB line after guest start (contract `drv-usb.md`, night 2026-11-17). The mirror touches neither. The cold plug touches the PHY only before the guest exists. |
| Recovery | a reboot. After a pump error the mirror stops and leaves the pipe as it is: no unmap, because the firmware may still scan. |

## 2. Rules (host-tested: `tests/tbx_mirror_plan_test.c`)

**Fit.** The panel (2560×1600) is placed into the largest centred rectangle
with its aspect. On 3440×1440 that is 2304×1440 at x = 568, with black side
bars. On 1920×1200 it is full screen.

**Source: `tbx_mirror_pick`.**
- The A1 emergency state, or no pool owned by the service: the GOP surface.
  That covers Mu, the boot logo, Windows before the KMD starts, and what
  PD-1/A1 hand back to.
- RELEASE: the GOP surface.
- PRESENT (V1/V2): the whole surface.
- COMMIT_LAYERS: layer 0 only. Layer 1 (MPO, cursor plane) is not mirrored.
- QUERY, REGISTER_POOL, a pool not yet mapped on the external pipe, or a
  record that leaves the pool or has a bad format or source rectangle:
  keep what is shown.

**When a new swap is made.** Only when the surface or a rectangle changes. The pipe scans the
memory, so a redraw into the same buffer appears without a swap.

**Per tick, bounded.**
- One `afk_epic_work` when no swap is in flight, or one swap poll plus the
  DPTX port's pending calls.
- At most one 2 MiB map or unmap per DART pair.
- `dart_find_iova` runs once per pool.

**Pool lifetime.**
- Mapping starts after the service has finished its own mapping
  (`owns_pool`, service state past MAP_DCP).
- The pool is unmapped only after the shown frame and any in-flight frame
  are not pool frames. RELEASE has already switched the pick to GOP.

**Known hazard: the external pipe reads a frame the guest may reuse.**
The external pipe keeps scanning the last forwarded surface until its next swap
applies. If the guest renders into that buffer again (flip-chain reuse)
before then, the monitor can show a torn frame. This is a display
artefact only; m1n1 never writes guest memory.

## 3. Images

All images are clean `git archive` builds with the bench flags
`AGX_LOCAL_RESERVE_V2=1 IOMFB_FULL_OWNER=1 AGX_BROKER_LOCK_SPLIT=1
AGX_SCANOUT_TWO_LAYERS=1 CPPC_CAPACITY_SCALE=1`, the procedure the USB line
validated (llvm 22.1.8, `USE_CLANG=1`, rust-fatfs 4eccb50d, drivers from
`m1n1-s2v3-rq2-rst2abc/src`). They are in
`.local/tbx/TBX-S1m/` of this worktree.

| Image | Extra flags | sha256 (macho) |
|---|---|---|
| base 54c329a4 | – | 6a9c2435257e20bacbe078e54d71e0dfd79101c3ea3ac739b3eed8dac13e209f (= bench, bit for bit) |
| `m1n1-tbx-s1m-off-9c91c693.macho` | – | 71f0ba4c565124e0a14a53cc92b78703966d363142a2e2bdb6caea8c6a075cb8 |
| `m1n1-tbx-s1m-coldplug-9c91c693.macho` | `TBX_COLDPLUG=1` | 5ac400abb95b28cc2e8978a0d3cae577689585ad069aea0456153a0952704a7c |
| `m1n1-tbx-s1m-mirror-9c91c693.macho` | `TBX_COLDPLUG=1 TBX_MIRROR=1` | bb87422a695cb907cd7afbeb4c8d10fd79d7a2ed6808092524587566eb2f1c11 |
| `m1n1-tbx-s1m-mirror-71a80f85.macho` (**R3**) | `TBX_COLDPLUG=1 TBX_MIRROR=1` | 9e6d27c062ffe7448bf2acc20b83255e0a1d0af848deee957b5797e961ce0dab |
| `m1n1-tbx-s1m-noscale-71a80f85.macho` (R3 fallback) | `+ TBX_MIRROR_NOSCALE=1` | 527e0df41a983cbac71478b43cd0c497c1306c982dcd95d8ac3a2612d8648dba |

The coldplug image built from 71a80f85 has the same sha256, 5ac400ab…, as the
9c91c693 build. R3 uses the 71a80f85 mirror image, so the fallback differs
from it by one object.

ELF images (symbols for crash triage):
- coldplug: 3c1852e9015a19217862c1ad07cb541025ffde776dd5b477c5cbc9f343ab3164
- mirror 9c91c693: 563e4d4cd441b6e29de76085c84f5b08e76459b091c247438bec37aa3cb1ba2b
- mirror 71a80f85: 162bd780851321c6422cdea24ef5d98a9e8df9b9ef2a2ee078eed3c31b7115d2
- noscale 71a80f85: 765905e74f44244c4ac68a8b37255b19027c50116ef142820adf8d7ac2bbd8ae

### Object identity (`llvm-objdump -dr --no-show-raw-insn`, per object)

| Comparison | Identical | Differ |
|---|---|---|
| base vs off | 197 | The 20 TBX-line objects, as in the S1f-b proof. `display.o`, `dcp.o`, `main.o` and every `hv_*.o` are identical. |
| off vs coldplug | 215 | `main.o`, `proxy.o`, `tbx_coldplug.o`, `tbx_coldplug_plan.o` |
| coldplug vs mirror (both commits) | 218 | `hv_agx_power_mmio.o` (the `#ifdef` call), `tbx_mirror.o`, `tbx_mirror_plan.o` |
| mirror vs noscale (71a80f85) | 220 | `tbx_mirror.o` |
| coldplug 9c91c693 vs 71a80f85 | 219 | none |

**Host tests on 9c91c693:** 89 pass. The same 4 fail as on the base (host
compiler warnings): asc_tx_gate, hv_autonomous_manifest,
hv_bootstrap_manifest, hv_guest_cpu_state.

## 4. Run sheets, in order

**Common to all three:**
- **Bench pair:** m1n1 6a9c2435 + Mu MUCPC001 + pkg/next 04fe217c2.
- **Hardware setup:** the dock with the 3440×1440 monitor on port 1, attached before the
  launch. The proxy cable stays on its usual port.
- **Camera:** the stand camera ("Камера-наблюдатель стенда") takes the
  looks: the internal panel and the monitor in one JPEG.
- **Recovery:** the usual bench recovery (`recover.sh` with the visible
  recovery boot and the panel check). The flag-off image behaves as the
  bench image.
- **Ledger:** the executor writes EXPERIMENTS.md before and after each run.
  The text below is the BEFORE.

### R1: TBX-S1f-b2, cold plug with the alt-mode wait (proxy only)

* Hypothesis: with up to 10 s of re-reads, the port controller reaches DP
  alternate mode during the cold plug and the chain completes as in EXP2477.

WHY THIS HYPOTHESIS:
1. EXP2484 read STATUS 0x108240ef / DATA_STATUS 0x71: attached, we are
   host, but the 5 V power path (PP_5V0, bits 9:8) was 0 and the cable
   switch (PP_CABLE, bits 15:14) was 1. EXP2477, read seconds later, had
   2 and 2, with DATA_STATUS 0x8571 (DP, pin D). The controller was still
   in power negotiation, not refusing DP. (Field names from Asahi
   `tps6598x.h`, facts only.)
2. No HPM command was sent in EXP2477 either: DP entry is autonomous.

* Single variable: the image `m1n1-tbx-s1m-coldplug-9c91c693.macho`
  (vs EXP2484's 7eed75f1): the wait, plus the v2 record and the rebase to
  bench-int (A1, which only acts after a guest pool exists).
* Order:
  1. Chainload the image.
  2. At `Running proxy`, run `stage1fb_coldplug_result.py -o
     .local/tbx/TBX-S1f-b2/coldplug.json`. The tool reads v1 and v2.
  3. Take a camera look.
  4. Run `p.reboot()`, then recovery.
* Expected:
  - outcome PASS, stage DONE;
  - `hpm_reads` > 1 and `hpm_wait_us` < 10 000 000: the measured alt-mode
    entry time after a chainload;
  - pin D, link 2 × 5400, #32 3440×1440, SET_MODE 0, SET_SURFACE 0;
  - orange full screen on the monitor.
* Failure:
  - SKIPPED with NO_DP after about 10 s of reads: alt mode does not come up
    by itself after a chainload. Next variable: the USB line's port
    controller command path (their BEFORE; not mine to send).
  - Any later stage: compare with EXP2477; no retry in the same boot.
* Allowed writes: as S1f-b (ATC1 PHY, ATC1 crossbar, dcpext power set,
  DART-dcpext and DART-dispext0, top-of-RAM framebuffer).
* RISK shared-domain teardown: none. Power on only; no teardown on any
  path.
* SSD state on this step: no guest. The image's `nvme`/`hv_ans*` objects are
  identical to the bench image. ANS/PCIe closures are disjoint from
  ATC1/dcpext.
* Boots: 1 proxy boot + 1 recovery boot. Operator: none (camera).

### R2: TBX-S1f-c, the same image with the guest

* Hypothesis: the orange frame stays on the monitor through Mu and Windows,
  and the internal panel, the dock's USB and every bench gate behave as on
  the bench image.

WHY THIS HYPOTHESIS:
1. The cold-plug framebuffer is outside guest RAM: `mem_size` is reduced by
   `top_of_memory_alloc`, and the launcher's `mem_top = phys_base +
   mem_size`.
2. `hv_init` quiesces an external DCP only when `display_is_external`,
   which is false on J313. Nothing else in the HV path touches dcpext or its
   DARTs: the coldplug image's `hv_*.o` are identical to the bench image's.
3. Whether dcpext keeps scanning while nobody answers it is the open
   question this run measures. At the proxy, the EXP2477 frame stayed up
   between ops while nothing serviced the pipe. How long it stays up was not
   measured.

* Single variable: the guest runs (same image as R1). Launch with
  `AGX_M1N1=<coldplug image>`, otherwise as the bench standard.
* Expected:
  - the monitor orange from the cold plug through the whole run;
  - the panel, SSH, input, perf gate and CS bench as the bench image;
  - one `TBX coldplug` pair in the HV log, then nothing more from TBX.
* Watch:
  - Mu's PHYSOFTRST and the USB-C handling (USB line's risk). Expected: the
    dock's USB at USB2 on that port.
  - The dock is the bench's input/network path, so a USB loss shows as
    loss of SSH or input. This is the main risk.
* Failure branches:
  - Monitor goes dark when Mu starts: Mu resets the ATC PHY. Record the
    time from the HV log and stop. Mu owner decision.
  - Monitor goes dark later: dcpext stalls without service. R3 serves it.
  - Any internal-panel, SSH or input change: stop. Recovery, then the
    flag-off image.
* RISK shared-domain teardown: none from TBX code after guest entry. The
  USB/PHY interaction is the USB line's executor or Mu.
* SSD state on this step: native ANS as the bench (`hv_ans*` identical).
* Boots: 1 launch + recovery if needed. Operator: none (camera).

### R3: TBX-S1m, the mirror

* Hypothesis: with `TBX_MIRROR=1` the monitor shows Mu, then the Windows
  desktop, scaled into 2304×1440 at x = 568 with black side bars. The swap
  rate follows the panel's presents, and the internal panel and the perf
  gate are unchanged.

WHY THIS HYPOTHESIS:
1. The pipe is already proven to take iBoot swaps at this mode (EXP2477
   SET_SURFACE). The mirror uses the same iBoot interface with the
   asynchronous begin/set-layer/end that the panel's iBoot frontend uses
   (`display.c`).
2. The rules are host-tested on the J313 numbers. The only new hardware
   behaviour is a scaled source/destination pair, which the IOMFB/iBoot
   protocol carries per layer.
3. The coldplug and mirror images differ only in `hv_agx_power_mmio.o` (one
   `#ifdef` call) and the two mirror objects.

* Single variable: `TBX_MIRROR=1` (image
  `m1n1-tbx-s1m-mirror-71a80f85.macho`, 9e6d27c0, vs R2's).
* Expected, in the HV log:
  - `TBX mirror: on, external 3440x1440, panel 2560x1600 fitted at 568,0 2304x1440`;
  - `TBX mirror: GOP pa=... -> ext dva ...`;
  - `TBX mirror: 1 swaps (0 failed), last gop 2560x1600 ...`;
  - after the KMD starts: `pool pa=... size 0x3b800000 -> ext dva ...`,
    then `pool mapped`;
  - `N swaps` lines every 1024 swaps, with `failed` 0.
* Expected on the monitor:
  - Mu and the Windows boot screen, then the desktop, mirrored, with side
    bars;
  - moving windows on the panel moves them on the monitor.
* Expected perf: the post-experiment perf gate within 2 % of the bench.
  - The mirror adds one AFK poll per tick and one iBoot swap per present.
  - Measure `swap_us` (printed) against the 16.7 ms frame.
* At the end, the normal shutdown:
  - `TBX mirror: pool unmapped` after RELEASE;
  - the monitor back on the GOP surface.
* Failure branches:
  - `swap begin refused` or `swap failed` on the first GOP swap: the iBoot
    service refuses the scaled pair. Next variable: the already-built
    `m1n1-tbx-s1m-noscale-71a80f85.macho` (527e0df4). Source size equals
    destination size, the panel is centred 1:1 (440 px bars, 80 lines
    cropped top and bottom), and only `tbx_mirror.o` differs. Expected
    line: `TBX mirror: NOSCALE`.
  - `TBX mirror: stopped, error -5` (pump): dcpext firmware stopped. Record
    the time; the R2 result decides whether it happens without the mirror
    too.
  - Perf gate drop > 2 %, or a panel deadline miss: stop. The per-tick
    budget is wrong; reduce the work per tick before any rerun.
  - Any internal-panel change: stop and recover.
* RISK shared-domain teardown: the pool is unmapped from the external
  DARTs only after the external pipe left it. Nothing of the internal pipe
  is unmapped by TBX code.
* SSD state on this step: as R2.
* Boots: 1-3 launches (a second only for the NOSCALE branch, a third for a
  repeat with the perf gate). Operator: none (camera).

### After R3

- **Reboot with the monitor attached** is covered by R3's shutdown: RELEASE,
  then GOP, then reset, then the next launch's cold plug.
- **Bugcheck:** A1's emergency state → GOP on both. This is checked whenever
  a bugcheck happens; no forced bugcheck run is planned.
- **Total for the first visible result:** 3-5 boots plus recoveries, no
  physical operator action.

## 5. PORTABILITY

- **SoC data.**
  - Panel size comes from `HV_AGX_SCANOUT_J313_WIDTH/HEIGHT`. Another SoC
    passes its panel row; the fit and scale rules take sizes as inputs.
  - External mode, DART pair and pipe come from the cold-plug record and
    `dcp_ext` (ADT-driven).
- **Firmware layout.** The iBoot swap layer is versioned in `dcp_iboot.c`
  (`V12_3` / `V13_3` set-layer payloads), not here.
- **Second external pipe (M1 Pro/Max/M2+).** The mirror state is one
  struct. An N-pipe version keys it by `dcp_ext_t *`, the same step as
  S1p-b's per-instance ops.
