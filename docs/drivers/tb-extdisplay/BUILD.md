# External display: build and install recipe

Nothing here has been built on the Windows builder or installed on the J313.

## Host (Mac) - what runs today

```bash
cd tests && python3 -m unittest test_tb_extdisplay
```

The test compiles `drivers/apple-extdisplay/common/src/*.c` with
`tests/axd_extdisplay_test.c` using clang, `-std=c11 -Wall -Wextra -Werror
-Wpedantic -Wconversion -Wsign-conversion -fsanitize=address,undefined`.

Regenerate the hardware contract from a fresh ADT dump:

```bash
python3 tools/tb_extdisplay/extract_contract.py <adt.bin> -o config/j313-tb-extdisplay.json
```

`J313_ADT_BIN=<adt.bin>` makes `test_contract_regenerates_from_live_adt`
compare the committed JSON with a new dump.

## Linking the common code into its consumers (proposed, not done)

The common modules include only `<stdbool.h>`, `<stddef.h>`, `<stdint.h>`
(enforced by `test_common_sources_are_freestanding`), use no libc calls and no
nameless unions, and narrow only with explicit casts, so they are meant to
compile unchanged in all three places:

* **m1n1** (owner of the port controller, PHY and display path after the D3
  revision): add `axd_hpm.c`, `axd_altmode.c` and `axd_dptx.c` to the object list of `m1n1_windows/Makefile` with
  `-I../drivers/apple-extdisplay/common/include` and `-I../drivers/apple-extdisplay/common/platform` (the generated `axd_platform_<machine>.h`), or vendor a copy into
  `m1n1_windows/src/` with a provenance header. Build with the existing
  m1n1 recipe (`build-vgic-and-m1n1.sh`).
* **AppleAgx KMD**: no common code needed; it consumes broker events.
* **AppleTypeCPort** (USB session): may link `axd_hpm.c` to decode the raw
  STATUS/DATA_STATUS words it receives in the USB mailbox (same layout),
  as `ClCompile` items like `drivers/apple-input/windows/AppleInput.vcxproj`
  pulls in `..\protocol\src\*.c`.

On the builder the package builds keep `/W4 /WX`
(`TreatWarningAsError=true`); run the package build of the consuming driver,
then `sudo fstrim -av` in WSL if WSL was used.

## Adding a machine

```bash
python3 tools/tb_extdisplay/extract_contract.py <adt.bin> -o config/<machine>-tb-extdisplay.json
```

```bash
python3 tools/tb_extdisplay/gen_platform.py config/<machine>-tb-extdisplay.json -o drivers/apple-extdisplay/common/platform/axd_platform_<machine>.h
```

## Install

No driver package exists for this work yet; the consumers' existing
install scripts apply (`drivers/apple-input/windows/scripts/install-driver.ps1`
pattern for a KMDF port driver; the GPU package workflow for the KMD). Every
install must be preceded by a ledger BEFORE entry with the package SHA-256 and
the recovery artifact (AGENTS.md).
