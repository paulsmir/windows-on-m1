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

## USB-U1 — CD3217 observation, read-only (polling, first stage)

WHY THIS HYPOTHESIS:
1. Asahi `dwc3-apple.c` documents that only a full PHY + DWC3 reset makes a new Type-C
   partner visible; our stack never resets, and nobody reads the CD3217 after boot.
2. `hv_init()` restores the guest port's CD3217 interrupt masks (m1n1 `src/hv.c:190`)
   but nothing services them, so the CD3217 state and latched events after boot have
   never been observed; both the USB policy and the TBX alt-mode decoder depend on them.

- Hypothesis: an EL2 read-only 1 Hz poll of both CD3217s over i2c0 is side-effect free
  and reports for hpm1 (port "left-front") `STATUS.PLUG_PRESENT=1`, `DATA_STATUS.USB2=1`,
  data role DFP, with the shadow policy reaching `host-up`; hpm0 (proxy) reports the
  host Mac connection.
- Single variable: m1n1 = bench line `gpu/s2-broker-v3` `63c13618` + m1n1 branch
  `usb/u1-observe-bench` @ `2a5f4e88` (five USB commits, **without** the tps6598x fix,
  which gets its own step), built with the bench flags plus `USB_TYPEC_OBSERVE=1`.  No
  other flag, FD, package or guest change.  With the flag off the same tree adds only
  unused functions.  Shared files touched: `Makefile` (flag + 3 objects), `src/hv.c`
  (one include, one `#ifdef` call in `hv_tick`), `src/tps6598x.c/.h` (read helper),
  `tests/run_host_tests.sh`.
- Artefact: `.local/experiments/<ID>/m1n1.macho` SHA-256 `<fill>`; manifest = bench
  manifest with only the m1n1 hash changed.  Recovery: the bench's known-good m1n1 +
  FD from the latest accepted manifest.
- Operator action: none.  (Run B with a dock is dropped: the external-display session's
  read-only TBX-S0 at the proxy reads the same registers with a monitor and supplies the
  DP bits; agreed order: U1 run A first.)
- Expected checkpoint: boot, desktop, hub input and SSH identical to the previous bench
  run; log lines `usb-observe: port 0 via i2c`, `port 1 via i2c`, `guest mask 0x2`, then `usb-observe: port1 status=… data=… power=… int=… shadow=…` at start,
  `would: phy-on,…` once, then only on change; heartbeat every 60 s with
  `poll_us max` (expected well below 5 ms; recorded, not assumed); zero read errors.
- Failure criteria: any change in boot, input or SSH; I2C errors or timeouts;
  `poll_us max` above 10 ms (would steal the interruptible CPU); hpm1 not reporting
  the hub (contract wrong).
- Evidence: `full.log` lines `usb-observe:`, guest `Get-PnpDevice -Class USB`.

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

- Hypothesis: RAZ/WI hooks over `tools/usb/usb_contract.py deny --port 1` plus
  `CONFIG.LOCK` on both `dart-usb1` instances leave Mu and Windows USB unchanged.
- Single variable: install the deny hooks + DART lock (U2 code retained).
- Expected checkpoint: boot, input, SSH as in U2; the hook log shows Mu's
  `AppleDartIoMmuDxe` writes to `0x502f00000/0x502f80000` being ignored (proves the
  hook) and no Windows access; a guest read of `0x502f00100` returns 0.
- Failure: Mu or Windows USB breaks (identifies a page the guest legitimately
  needs: shrink the list and record it), any EL2 exception.
