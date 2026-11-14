# Licence note: Asahi Linux code with a permissive option (decision D8)

Decision owner: the user. **Decided 2026-11-14.** The decision was relayed
by the architect; this session did not hear it directly. Asahi Linux code
whose SPDX line offers a permissive option (MIT, BSD, or a dual licence
with one of them) may be taken under that option with attribution. This
holds from now on and extends D7, which covered `atc.c`.

Rules (architect, 2026-11-14):

* **Per-file check.** Read the SPDX line of each file. A missing SPDX line
  counts as "not covered".
* **Permissive option present:**
  * the code may be taken;
  * the copyright notice is kept;
  * the source file and the Asahi commit are recorded in the receiving
    tree's licence/attribution file (m1n1: `3rdparty_licenses/`) and in
    `investigation/CHANGES.csv`.
* **GPL-only files:** used only as a description of hardware behaviour,
  with our own code written from it. A specific file can be handed to the
  architect as a question.
* **Downloads** still need a separate permission. Everything below was
  already in the local object store at `.local/reference/asahi-linux-asahi`
  (commit 77cb8f24c) or `.local/reference-tbx/asahi-linux-77cb8f2`.

## SPDX survey of the Asahi files this work relies on (77cb8f2)

| File | SPDX | Use under D8 |
|---|---|---|
| `drivers/mux/apple-display-crossbar.c` | GPL-2.0-only OR MIT | may be taken (MIT) |
| `drivers/phy/apple/atc.c` | GPL-2.0 OR BSD-2-Clause | taken (D7, BSD-2-Clause) |
| `drivers/phy/apple/dptx.c`, `dptx.h` | GPL-2.0 OR BSD-2-Clause | may be taken (not needed for J313) |
| `drivers/gpu/drm/apple/dptxep.c` | GPL-2.0-only OR MIT | may be taken (MIT) |
| `drivers/gpu/drm/apple/dptxep.h` | none | not covered: facts only, or ask |
| `drivers/gpu/drm/apple/dcp.c`, `afk.c`, `afk.h`, `iomfb.c`, `ibootep.c`, `dcp-internal.h` | GPL-2.0-only OR MIT | may be taken (MIT) |
| `arch/arm64/boot/dts/apple/t8103.dtsi` | GPL-2.0+ OR MIT | may be taken (MIT) |
| `drivers/usb/typec/tipd/core.c` | GPL-2.0 | facts only |
| `drivers/usb/typec/tipd/tps6598x.h` | GPL-2.0+ | facts only |
| `drivers/usb/dwc3/dwc3-apple.c` | GPL-2.0 | facts only |

## Applied so far

* **TBX-S1c2 crossbar route** (m1n1 `src/tbx_dpxbar_plan.c`, 5a11d6c2). It
  stays our own code: per the architect, there is no rewrite. On
  2026-11-14 its order was checked against the working sequence in
  `apple-display-crossbar.c` (lines 297-300, 317, 320-330, 339-341; probe
  tunable 390-392) and found identical for every DFP and state. The order
  is locked by `tests/tbx_dpxbar_plan_test.c`
  (`TestOrderMatchesWorkingSequence`, m1n1 c8797f2f, test only). No code
  was taken, so no attribution file is needed in m1n1 for it.
* **Possible later use, borrowing only where it removes a divergence:**
  * `dptxep.c` call handling;
  * `afk.c`, servicing AP calls while a command is outstanding: the m1n1
    AFK defect found in EXP2418 (S1C_DPTX_BACKEND 3.9, item 1).

  m1n1's `afk.c` has its own history, so a borrowed piece would be
  recorded per this note.
* **AFK AP calls inside a command wait** (m1n1 `tbx/afk-apcall` 9f5876e8):
  the approach of Asahi `afk.c` (GPL-2.0-only OR MIT) was used, and no code
  was taken. The attribution is in m1n1
  `3rdparty_licenses/NOTICE.asahi-afk` and in CHANGES.
