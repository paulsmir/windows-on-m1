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

* **m1n1** (broker owner): add `axd_dptx.c` (and `axd_hpm.c` if m1n1 keeps
  issuing HPM commands) to the object list of `m1n1_windows/Makefile` with
  `-I../drivers/apple-extdisplay/common/include`, or vendor a copy into
  `m1n1_windows/src/` with a provenance header. Build with the existing
  m1n1 recipe (`build-vgic-and-m1n1.sh`).
* **AppleAgx KMD** (architect decision): add `axd_altmode.c` and
  `axd_dptx.c` (for `AxdDptxEncodeTarget`) as `ClCompile` items with
  `..\..\apple-extdisplay\common\include` in `AdditionalIncludeDirectories`,
  the same way `drivers/apple-input/windows/AppleInput.vcxproj` pulls in
  `..\protocol\src\*.c`.
* **Port-controller driver** (USB session): add `axd_hpm.c` the same way.

On the builder the package builds keep `/W4 /WX`
(`TreatWarningAsError=true`); run the package build of the consuming driver,
then `sudo fstrim -av` in WSL if WSL was used.

## Install

No driver package exists for this work yet; the consumers' existing
install scripts apply (`drivers/apple-input/windows/scripts/install-driver.ps1`
pattern for a KMDF port driver; the GPU package workflow for the KMD). Every
install must be preceded by a ledger BEFORE entry with the package SHA-256 and
the recovery artifact (AGENTS.md).
