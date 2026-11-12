# USB hardware experiments: BEFORE drafts (not preregistered)

These are drafts for `investigation/EXPERIMENTS.md`.  They become entries only when
the architect session gives the go (GPU within 5 % of macOS), the artefacts exist and
their SHA-256 values are filled in.  Experiment IDs are assigned at that time with the
ledger tools; `USB-U1` etc. are placeholders.  Stages refer to
`docs/drivers/usb/DESIGN.md` section 7.  Every run is accompanied by the guest
watchdog and a notifying recovery waiter (project rules).

Common fields

- Repository `public_windows`, branch `claude/driver-usb-0460ed` (design/tests), m1n1
  branch `usb/typec-dma-policy` (base `882985fb47bc86d527eb08aaa18a920e1a7c49c3`), Mu
  unchanged (`4ffc47444fce`) for U1–U3.
- Recovery artefact: the bench's current known-good m1n1 + Mu FD pair as recorded in
  the latest accepted bench manifest (read the manifest, not the gitlink), unchanged by
  these runs.  The m1n1 proxy port (port 1, left-back) is not touched by any stage.
- Evidence: `.local/experiments/<ID>/full.log`, `full-chainload.log`, guest
  `Get-PnpDevice -Class USB` snapshot before/after, `pnputil /enum-devices /connected`.

---

## USB-U1 — CD3217 observe-only

WHY THIS HYPOTHESIS:
1. Asahi `dwc3-apple.c` documents that after the first connect only a full PHY +
   DWC3 reset makes a new Type-C partner visible; our stack never resets (m1n1
   `usb.c` masks all CD3217 interrupts, Mu initialises DWC3 once at EndOfDxe).
2. The user reports that a device plugged into the running machine is not
   recognised, while devices behind the boot-time hub work.
3. No log today shows CD3217 state after boot, so the claim "the CD3217 sees the
   replug but nobody acts" is unproven; this run makes it falsifiable.

- Hypothesis: an EL2 read-only poll of the CD3217s is side-effect free and reports
  the boot-time partner on port 2 as `STATUS.PLUG_PRESENT=1`, `DATA_STATUS.USB2=1`,
  data role DFP; a downstream replug behind the hub does not change it.  (The
  Type-C replug that reproduces the user's failure is part of U5.)
- Single variable: m1n1 image with a 1 Hz read-only poll of both CD3217s
  (`INT_EVENT1`, `STATUS`, `DATA_STATUS`, `POWER_STATUS`; `INT_EVENT1` cleared after
  read) and of `dart-usb1` `ERROR`/`ERROR_ADDR`; interrupt mask restored to bits 1, 9,
  10 on port 2 only.  No PHY, DWC3, DART or stage-2 change.
- Build: m1n1 cross build on the branch (command and log hash recorded at build
  time); artefact `.local/experiments/<ID>/m1n1.macho` SHA-256 `<fill>`; manifest
  profile = current bench profile with only the m1n1 hash changed.
- Launch: the bench launcher with `--m1n1 <artefact>` and the unchanged FD.
- Expected checkpoint: desktop + SSH + hub input as before; one log line per second
  `typec: port2 status=… data=…` with plug present + USB2, constant across the
  downstream replug; the stick behind the hub enumerates in Windows as today.
- Failure criteria: any change in boot, input or SSH versus the previous bench run;
  I2C errors or NAKs; port-2 status not reporting the hub (contract wrong).
- Operator action: replug a USB stick into a downstream port of the boot-time hub
  (works today) as a control; the CD3217 must **not** change for it.  The hub stays
  attached (it carries input and network); the Type-C replug itself is stage U5.
  U1 proves that the poll is correct and has no side effects.

## USB-U2 — strict DART window, pointer validation in log mode

WHY THIS HYPOTHESIS:
1. Bench trace EXP2366: every xHCI DMA pointer at route-enable is below 0x40000000
   (`DCBAAP 0x3ffd9000`, `ERSTBA 0x3ffde000`, `ERDP 0x3ffdd000`) and AC64 is masked.
2. The present view maps 3 GiB more guest RAM (`pages=524160 runs=4`) that an AC64=0
   guest cannot name (`tests/hv_usb_dma_policy_test.c`).

- Hypothesis: a DART view restricted to the LOW alias (IPA 0x100000 + 0x3ff00000)
  carries all xHCI DMA of a normal desktop session.
- Single variable: `hv_prepare_j313_xhci_darts()` maps the strict plan instead of
  the legacy view; DMA-pointer writes are validated and logged, not refused.
- Expected checkpoint: `pages=130944 runs=2` (2 × 65472), zero
  `xhci-dma: pointer outside window`, zero DART error flags, input + SSH + a 1 GiB
  `scp` over USB Ethernet complete; 30 minutes idle desktop.
- Failure: any DART fault, any out-of-window pointer (then the legacy alias is
  load-bearing and the hypothesis is rejected), loss of USB.

## USB-U3 — EL2 ownership of USB control registers

WHY THIS HYPOTHESIS:
1. `hv/__init__.py:1772` and `hv_autonomous_runtime.c:182` pass every `/arm-io` range
   to the guest; the only USB hook is xHCI page 0 (`hv_vgic.c:221`).
2. Neither Windows nor Mu needs the DART, DWC3-global, ATC PHY, pipehandler or
   `i2c0` pages after m1n1 owns them (Mu's DART writes are already overridden by m1n1
   before DMA; Windows binds only the xHCI window).

- Hypothesis: RAZ/WI hooks over `tools/usb/j313_usb_contract.py deny --port 1` plus
  `CONFIG.LOCK` on both `dart-usb1` instances leave Mu and Windows USB unchanged.
- Single variable: install the deny hooks + DART lock (U2 code retained).
- Expected checkpoint: boot, input, SSH as in U2; the hook log shows Mu's
  `AppleDartIoMmuDxe` writes to `0x502f00000/0x502f80000` being ignored (proves the
  hook) and no Windows access; a guest read of `0x502f00100` returns 0.
- Failure: Mu or Windows USB breaks (identifies a page the guest legitimately
  needs: shrink the list and record it), any EL2 exception.
