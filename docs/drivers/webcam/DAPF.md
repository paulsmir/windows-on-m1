# Camera — ISP DART address filter (DAPF): redesign proposal

Status: proposal, offline. It replaces "m1n1 B" (`HV_CAMERA_ISP_DAPF`), which
the camera m1n1 review (2026-11-17) found wrong:

- `dapf_init` powers the DAPF's domain through `pmgr_adt_power_enable`. That
  call recurses into the parent ISP_SYS.
- The matching disable (non-recursive) writes nothing, so ISP_SYS stays on at
  guest entry.
- Mu `_PS3` later turns ISP_SYS off, and the DAPF contents are presumably lost
  with it.

Nothing here is needed tonight: stage 1 (CAM-E2) is the check whether the
DAPF is needed at all (U6).

## Sources

| Source | What it establishes |
|---|---|
| m1n1 `src/dapf.c:12-43` (`struct dapf_t8020_config`, `dapf_init_t8020`) | 24-byte entries `{u64 start, u64 end, u8 unk1, u8 r0_hi, u8 r0_lo, u8 unk2, u32 r4}`. Per entry, in 0x40-byte slots from the DAPF base: `+0x04 = r4`, `+0x08 = start` (64-bit), `+0x10 = end` (64-bit), and **last** `+0x00 = (r0_hi << 4) \| r0_lo`. |
| m1n1 `src/dapf.c:45-85` (`dapf_init_t8110`) | The t8110 format (`dapf-instance-0`, 48-byte entries, plus `+0x20 = r20`): this is the portability axis. |
| m1n1 `src/dapf.c:87-137` (`dapf_init`, `dapf_entries`) | Base = `reg[index]` of the DART node; `/arm-io/dart-isp` uses index 5. The node's `clock-gates` domain is powered around the writes. |
| Recorded J313 ADT (EXP2417 `adt-WBT000c-E.bin`, EXP2426), read through proxyclient `adt.py` | `dart-isp` is compatible `dart,t8020`. `filter-data-instance-0` = 384 bytes = **16 entries**. `reg[5]` = `0x22c0ec000` + `0x4000`. `clock-gates` = [329]. |
| Camera m1n1 review 2026-11-17 (`review-camera-m1n1.md`) | Gate 329 is virtual with parent ISP_SYS. The power-enable recurses, the disable writes nothing. |

Recorded entries (r4 = 1 for all):

| # | start .. end | r0 | What it is |
|---|---|---|---|
| 0 | `0x800b0c000 .. 0x80152ffff` | 0x11 | **exactly the firmware `__TEXT` segment of this boot** (segment-ranges text phys + size 0xa24000) |
| 1 | `0xf00000000 .. 0xfffffffff` | 0x33 | a 4 GiB window, purpose unknown (labelled hypothesis: DART-translated or remap space) |
| 2–11 | PMGR ISP power-state page `0x23b704000..63`, `0x23b738000`, `0x23c260000/280000/290000/2a0000` pages, `0x23bc3c000`, `0x24a42c000`, `0x24a448000`, `0x26b460000` | 0x31 | MMIO windows the coprocessor may touch |
| 12–15 | `0x200014000`, `0x200054000`, `0x200094000`, `0x2000d4000` (+0x23fb) | 0x31 | four more MMIO windows (per-CPU-cluster blocks, hypothesis) |

Consequences:

- Entry 0 follows the iBoot placement of the firmware. The filter must
  therefore come from the **live ADT of the same boot**, never from a table
  compiled into the driver.
- The filter sits in the ISP_SYS domain. It has to be programmed **after
  every ISP_SYS power-up**, i.e. after `_PS0` and before the coprocessor
  runs, not once before guest entry.

## Options

**A — driver-owned DAPF (recommended).** The device owner programs its own
filter, exactly like it owns the DART tables. The changes:

1. **Mu.** `AispCameraAcpiDxe` already reads `/arm-io/isp` from the ADT at
   ReadyToBoot. It additionally copies `/arm-io/dart-isp`
   `filter-data-instance-0` into a second fixed-capacity ACPI buffer, `IDAP`:
   - version 1, format id (t8020 = 1, t8110 = 2), entry size, count, then
     up to 32 entries;
   - the same sentinel / exactly-once / all-or-nothing rules as ICFG, so a
     failed fill leaves the sentinels and the driver fails closed.
2. **ACPI `_CRS`.** One more window with role `dapf`: `dart-isp reg[5]`,
   `0x22c0ec000 + 0x4000` from `config/j313-isp.json`. It is inside the DART
   block; the generator adds it and the order test covers it.
3. **Core.** `aisp_dapf_plan(blob, len, format, writes[], cap)` produces the
   exact write sequence of `dapf_init_t8020`/`t8110` (r4, start, end, then
   r0 last; stride 0x40), with bounds and format checks. It is host-tested
   with the 16 recorded entries (RED first) and with a t8110 vector.
4. **Driver.** `AispHwPowerUpAndBoot` runs the plan after `aisp_power_on`
   (ISP_SYS on via `_PS0`, ISP-local domains on), before `DartInit` and
   before the ASC is released. It reads back `+0x00` of each slot and records
   `AispDapfEntries` / `AispDapfError` in the receipt. A mismatch is a
   `STATUS_DEVICE_CONFIGURATION_ERROR` before any firmware runs. This happens
   on every boot (detect and every stream), so a `_PS3` in between cannot
   leave a stale or empty filter behind.
5. **m1n1.** No change. `HV_CAMERA_ISP_DAPF` is dropped. The `/arm-io`
   pass-through already maps the page.

Ownership after A:

| Layer | Owns |
|---|---|
| Mu | delivers the per-boot data (as for the firmware segments) |
| driver | programs the hardware inside its own power window |
| m1n1 | nothing |

**B — hypervisor reprograms on a trapped power transition (rejected).** m1n1
would trap PMGR writes to `ps_isp_sys` (today PMGR is not trapped on the HV
path) and replay the DAPF after each power-on. This adds a trap on a block
the display shares (`ps_rmx`), puts device policy in the hypervisor, and
cannot order itself against the driver's ASC release without another
protocol. AGENTS: fix in the layer that owns the contract, and the filter
belongs to the DMA owner.

## Checkpoint (only if CAM-E2 fails at the DART or with a silent firmware)

- **CAM-E2a′.** Same boot as E2: the stage-1 package with the DAPF step,
  plus the Mu with `IDAP`. Two artifacts, so it is a bundle under the
  phase rule; the receipt attributes the result (`AispDapfEntries=16`,
  readback OK, then the E2 detect values).
- **Stop.** A readback mismatch, or any bus fault, means removing the
  package.
- **Hypothesis to falsify first (offline, from E2's receipt).**
  - A DART fault, or a timeout right after the boot-args kick, means the
    filter is needed.
  - A clean E2 means it is not needed on the Windows path, and A stays
    unimplemented.

## Portability

The format comes from the SoC DART table (`dart_gen`: t8020/t6000 → format
1, t8110 → format 2, as in `dapf_init`). The node path and reg index come
from `config/<machine>-isp.json`. M2+ (`dart-isp0`, t8110) adds no driver
logic.
