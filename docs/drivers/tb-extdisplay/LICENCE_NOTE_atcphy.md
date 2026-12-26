# Licence note: importing the Asahi ATC PHY sequence into m1n1 (decision D7)

Decision owner: the user (Pavel). **Decided 2026-11-13: "Да, бери"** (asked
by the architect: "Можно ли взять код порта Type-C из Asahi с указанием
авторства?"). Imported in m1n1 branch `tbx/atcphy-import` commit 1a501976
exactly as proposed below; GPL-only files remain facts-only.

## The file

* `drivers/phy/apple/atc.c`, AsahiLinux/linux commit 77cb8f2, local copy
  `/Volumes/pwdev/public_windows/.local/reference-tbx/asahi-linux-77cb8f2/`
  (sha256 in `SHA256SUMS` there).
* SPDX line (line 1): `// SPDX-License-Identifier: GPL-2.0 OR BSD-2-Clause`
* Copyright and author (lines 21-22): `Copyright (C) The Asahi Linux
  Contributors`, `Author: Sven Peter <sven@kernel.org>`.
* Note: line 2514 says `MODULE_LICENSE("GPL")`; that macro only tells the
  Linux module loader the module is GPL-compatible and does not narrow the
  SPDX dual licence.
* `drivers/phy/apple/dptx.c` (standalone M2 DP PHY) carries the same
  dual licence; it is not needed for J313.

## What would be imported

Only hardware facts already expressed as code in `atc.c`, rewritten to m1n1
style:

* register offsets and field masks of the ATC core, `lpdptx`, AUSPLL and
  CIO3PLL blocks used by the DP and USB3+DP modes;
* the mode table (crossbar protocol, lane modes, DP lane selection per
  orientation) for OFF, USB2, USB3, USB3_DP and DP;
* the t8103 power-on override sequence, DP AUX enable, lane configuration,
  and the RBR/HBR/HBR2/HBR3 link-rate table with the AUSPLL APB command
  sequence.

Not imported: anything Linux-framework specific (typec mux/switch, phy ops,
reset controller, DT parsing), USB4/Thunderbolt modes, and
`<linux/soc/apple/tunable.h>` (a separate file whose licence was not checked;
m1n1 already has its own tunable code in `src/tunables.c`).

## Where the notice would live in m1n1

* The ported file (e.g. `m1n1_windows/src/atc_dp_phy.c`) starts with
  `/* SPDX-License-Identifier: BSD-2-Clause */`, the original copyright line
  and a provenance line naming `atc.c` and commit 77cb8f2.
* The full BSD-2-Clause text goes to `m1n1_windows/3rdparty_licenses/`,
  following the existing pattern (`LICENSE.BSD-2.libfdt`,
  `LICENSE.BSD-3.dwc3`), e.g. `LICENSE.BSD-2.atcphy`.
* m1n1 itself is MIT; BSD-2-Clause is compatible as long as the copyright
  notice, the conditions and the disclaimer are kept.

## Files that give facts only

* `drivers/usb/typec/tipd/core.c` and `i2c.c`: `GPL-2.0` (GPL-2.0-only).
* `drivers/usb/typec/tipd/tps6598x.h`: `GPL-2.0+`; Copyright (C) 2017,
  Intel Corporation, Heikki Krogerus.
* `drivers/usb/dwc3/dwc3-apple.c`: `GPL-2.0`; Asahi Linux Contributors, with
  parts based on Linux Foundation and TI code.

From these, only register addresses, bit positions and sequencing rules are
used (they are recorded in `config/j313-hpm-cd3217-candidates.json` and
DESIGN.md); no code is copied into the repository.

## The question

May the m1n1 owner port the `atc.c` DP/USB3+DP PHY sequence into m1n1 under
the BSD-2-Clause option, with the notice handled as above? The alternative is
a clean-room rewrite from a written behaviour description (slower; the same
hardware facts).
