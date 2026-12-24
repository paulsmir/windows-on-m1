# Mu part of the external display pages (TBX-S1p-b)

One opt-in flag, `J313_AGX_DISPLAY_INSTANCES`, default FALSE. No image and
no pin change here: the patch is made to go into the next shared Mu build.

## What it does

With the flag, the GPU device's `_CRS` reads m1n1's scan-out block and adds
one memory resource, 0x300030000 with 64 KiB, only when m1n1 counts more
than the internal panel. On every other boot `_CRS` returns today's bytes.

It touches two files, with small separate hunks:

| File | Change |
|---|---|
| `MacBookAirMid2020.dsc` | the flag after `J313_AGX_MAILBOX_IRQ`; one `ASLPP_FLAGS` line of its own (EDK2 appends repeated flag lines, so no existing line changes) |
| `AcpiTables/J313AppleAgxAbiAdmission.asl.inc` | one `#ifdef` block and the two `Return` lines of `_CRS` |

The patch applies to the sources of the standing image 170a91b4 and to Mu
95263b9785.

## Recipe

1. In the Mu tree: `patch -p1 < J313_AGX_DISPLAY_INSTANCES.patch`
2. Build once without the flag. The image must equal the build without the
   patch, byte for byte.
3. Build with `BLD_*_J313_AGX_DISPLAY_INSTANCES=TRUE` added to the flags of
   the shared build. Only `J313AppleAgxAbiAdmissionSsdt.aml` may differ.
4. Run the AGX interrupt gate (`verify_j313_agx_irq_aml.py`) on the image.

## Offline check, done

`python3 check_display_instances_aml.py <patched .inc> <unpatched .inc> <new dir>`
compiles the table and evaluates `_CRS` with ACPICA for twelve register
states. Flag off: identical AML. Flag on: the range appears only with the
right magic and a count of 2 or more; all other descriptors are unchanged.
It fails on the unpatched file. The interrupt gate passes with the flag on.
The full Mu build was **not** run.

## Condition for use

Turn the flag on only when the GPU driver in use accepts the resource
(`tbx/kmd-ext-3119`). Under an m1n1 without display pages the flag has no
effect, so the image itself is safe with any driver. An m1n1 that has them
must not boot with the driver of today: that driver would not start.
