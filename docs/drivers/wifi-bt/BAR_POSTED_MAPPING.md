# Posted BAR access without a per-access EL2 trap (design note, not implemented)

Status: design only.  Today's working path is m1n1 `WOM1_WIFI_PCIE_BAR_TRAP`
(wifi/bench-int 53e85469): every guest access to the 16 MiB wireless BAR window takes a
stage-2 fault and is replayed by EL2 through m1n1's own Device-nGnRE mapping.

## Contract and evidence

- **Apple requires posted writes.** The ADT `pmap-io-ranges` give the APCIE window class
  0x8 = Device-nGnRE (posted), and XNU, Linux (`ioremap_np`) and m1n1 all map it that
  way.  A non-posted (nGnRnE) write to the window raises an SError: EXP2499 / EXP2500.
  With the trap, EXP2508–2516 have no SError.
- **Windows cannot express nGnRE.** The guest MAIR_EL1 recorded by the probe (rev 8+
  receipts, EXP2514) is `0x444400FF444400FF`:
  - attribute 0 = Normal WB;
  - attribute 1 = **Device-nGnRnE** (0x00);
  - attributes 2/3 = Normal-NC (0x44), repeated;
  - **no 0x04 (Device-nGnRE) entry.**

  So every Windows "noncached" mapping (`MmMapIoSpaceEx` PAGE_NOCACHE) is nGnRnE, and the
  only other option is Normal-NC (write-combining).  No ACPI or driver attribute can
  produce a posted Device mapping in this guest.  Windows owns MAIR_EL1.
- **Stage 2 alone cannot relax the type.** Without HCR_EL2.FWB the combined type is the
  stricter of stage 1 and stage 2.
- **Trap volume measured** (m1n1 ECAM stats, EXP2514/2516):
  - one R3/R4 probe load costs about 1.48 M trapped reads and 1.89 M trapped writes,
    almost all firmware download (1.46 MB as 32-bit writes), verification and the TCM
    clear;
  - reads alone never faulted without the trap (EXP2499 S1).
- **Runtime traffic with host-memory ring indices** (rev 15+, the brcmfmac model for this
  firmware): ring indices and rings live in host memory.  The BAR is touched only for:
  - the H2D doorbell (one write per submission batch);
  - MAILBOXINT read + ack write and mask writes per interrupt;
  - rare TCM reads: console, shared area.

## Options

| Option | Owner | What it changes | Pros | Cons / unknowns |
|---|---|---|---|---|
| **A. FEAT_S2FWB**: HCR_EL2.FWB = 1 with a stage-2 encoding that forces Device-nGnRE for the BAR window only | m1n1 (stage 2) | **Every** stage-2 descriptor must be re-encoded under FWB semantics (RAM, GPU, ANS, emulated devices), because FWB changes how S1 and S2 attributes combine globally | Zero traps; Windows unchanged | Needs (1) the CPU to implement FEAT_S2FWB, an **unmeasured** ID_AA64MMFR2_EL1.FWB on J313; (2) an audit of all m1n1 stage-2 encodings against the Arm ARM FWB rules; (3) revalidation of GPU/ANS/display.  Largest blast radius |
| **B. A Windows-honoured mapping type via Mu/ACPI** | Mu + Windows | — | — | **Ruled out by measurement**: the guest MAIR has no nGnRE attribute, so no ACPI `_CRS` / caching attribute can produce one.  Normal-NC (write-combine) is rejected: speculative reads and write merging into a register window that can point at a core in reset or a FIFO doorbell |
| **C. Trap only BAR0 (64 KiB registers); BAR2/TCM direct** | m1n1 | stage-2: BAR0 trapped, BAR2 identity-mapped | Fewer traps | Direct TCM **writes** would still be nGnRnE → SError (the posted requirement covers the whole window).  It only works if runtime TCM writes are zero, and the download still needs the trap |
| **D. Reads direct, writes trapped**: stage-2 maps the whole BAR window **read-only**; write permission faults are replayed posted by EL2 | m1n1 | stage-2 permission bits on the existing mapping; the write-forward path already exists (53e85469) | Reads, which outnumber writes at runtime (ISR MAILBOXINT polls, console) and are safe non-posted, cost nothing; writes keep today's proven posted path; no change to Windows, GPU or ANS mappings | Writes still trap.  The runtime write rate (doorbells and acks) must be measured to know the cost |

## Decision (architect, 2026-11-16) and status

**D is approved as the next step after the full trap. It is not the production end
state.**  Every doorbell and interrupt acknowledgement remains a trap under D.  The end
state (D, or A) is decided on the numbers from the measurement plan below.  The read of
ID_AA64MMFR2_EL1.FWB at the next proxy session is approved (read-only).

- D keeps the layer ownership right.  Stage 2 belongs to m1n1, and Windows keeps
  ordinary nGnRnE MMIO for reads.
- D removes the read half of the traffic and changes nothing outside the wireless window.
- B is excluded by the MAIR measurement.
- C is a subset of D that fails on any TCM write.

## Measurement plan (decides D versus A)

Each measurement is opt-in and changes no behaviour.

| # | What | How | Output |
|---|---|---|---|
| M1 | FEAT_S2FWB present? | proxy `mrs ID_AA64MMFR2_EL1`, field [43:40] (approved, read-only) | 0 = A impossible on M1, stop; non-zero = the A audit (below) is worth doing |
| M2 | cost of one trapped access | probe diagnostic: 10 000 ChipId reads and 10 000 same-value writes of MAILBOXMASK (rings masked), timed with KeQueryPerformanceCounter, under the full trap and under D | ns per trapped read / write; ns per direct read under D |
| M3 | trap count per TX kick and per RX interrupt | m1n1 "BAR trap reads/writes" counters sampled with the driver's own TX-submit and RX-interrupt counters (miniport receipts); ratio = traps per kick / per interrupt | reads and writes per kick and per interrupt, under D and under the full trap |
| M4 | rate under load | iperf-class TCP TX and RX after association (W5+), 30 s each, both counters per second, CPU time of the HV trap path from the m1n1 stats line | traps/s and HV CPU share at line rate |
| M5 | interrupt coalescing effect | repeat M4 with the firmware's default and one coarser coalescing setting (brcmfmac exposes none; measure the default only first) | sensitivity of M4 to the interrupt rate |

**Decision rule** (to be confirmed by the architect when the numbers exist): D stays if
M4's HV trap share at line rate is small enough not to limit throughput (target: below a
few percent of one core); otherwise A is pursued if M1 permits.

## Option A audit list (only if M1 shows FWB)

With HCR_EL2.FWB = 1, the stage-2 MemAttr field changes meaning for **every** mapping, so
before any code:

1. **Enumerate every stage-2 mapping m1n1 creates for the guest** (hv_vm.c and its
   callers): guest RAM (low alias and high), emulated NVMe/ANS windows, the GPU and
   display windows, MMIO pass-through ranges (USB, SPI, I2C, SMC, AIC/vGIC), the APCIE
   ECAM filter range, the wireless BAR window, and carve-outs.
2. **For each mapping:** its current S2 MemAttr encoding, the stage-1 type the guest
   uses, the resulting type today, and the FWB encoding that gives the same resulting
   type (Arm ARM: stage 2 memory attributes with FWB).  Normal RAM must keep "stage 1
   decides" semantics; device ranges must not become more permissive than today.
3. **Cache maintenance:** FWB changes when the guest's cacheable view wins.  List every
   m1n1 path that relies on guest cache maintenance (DMA buffers shared with DARTs, the
   framebuffer, the emulated NVMe queues).
4. **Validation set:** GPU smoke, ANS boot disk, display scanout, USB input, Wi-Fi R4,
   one full GravityMark run, with no regression against the bench baseline.

## Measurements before implementing D (subset of the plan above)

1. **FEAT_S2FWB present?** Read ID_AA64MMFR2_EL1 bits [43:40] on the J313 through the
   proxy (`mrs`).  This is read-only with zero risk.  It decides whether A is possible at
   all.
2. **Cost of one trapped access.** A probe diagnostic stage, opt-in and no behaviour
   change: time 10 000 reads of a constant register (ChipId) and 10 000 writes of the
   current value to the PCIe2 MAILBOXMASK while the rings are masked, with
   KeQueryPerformanceCounter.  Run it under the trap and under D for the reads.  It gives
   ns per access.
3. **Runtime access rate.** Deltas of the m1n1 "BAR trap reads/writes" counters per
   second during the R6 scan, and later under a TCP throughput test after association.
   Multiplied by (2), this gives the CPU cost of the trap at line rate.
4. **Gate for A:** a full list of m1n1 stage-2 descriptor encodings and their FWB
   equivalents (Arm ARM, stage-2 memory attributes with FWB), reviewed before any code.

## Implementation status (D)

**Code:** m1n1 branch `wifi/bar-ro` (based on `wifi/bench-int` 6468a0ae), commits 40a35be0 and
bb05566f9fdbea9bbbb7099ef12fb3fafcec7e08.
- `src/apcie_bar_ro.c/.h`: pure decisions with host test `tests/apcie_bar_ro_test.c`:
  - stage-2 leaf with S2AP read-only and MemAttr "unchanged";
  - window check;
  - DFSC permission fault;
  - classification: NOT_OURS / REPLAY_WRITE / UNEXPECTED.
- `hv_vm.c` (under `PCIE_WLAN_DMA`): `hv_map_hw_ro`, `hv_vm_set_ro_window`, and
  `hv_ro_window_fault` in the hardware-page branch of `hv_handle_dabort`, before the "race"
  retry.
  - A write permission fault inside the window is decoded with `emulate_store` and handed to
    the existing posted hook (53e85469). The caller steps over the store.
  - Anything else inside the window is refused and counted, with the first 4 printed.
  - Faults outside the window keep their path.
- `hv_apcie_ecam.c`: `hv_apcie_bar_ro_init`, proxy op `P_HV_APCIE_BAR_RO` 0xc47.
  - The stats line reads "APCIE BAR read-only reads=… writes=… unexpected=…".
  - In D, reads must stay 0.
- Python: `WOM1_WIFI_PCIE_BAR_RO=1`, exclusive with `WOM1_WIFI_PCIE_BAR_TRAP`.
- FWB read helper (M1): `proxyclient/tools/wifi_fwb_probe.py`. It reads ID_AA64MMFR2_EL1
  [43:40] at the proxy and writes nothing.

**Builds:**
- Default build: byte-identical to the bench m1n1, **6a9c2435**, verified by building
  bb05566f.
  - `#line` directives after each inserted block keep every `__LINE__` that asserts embed.
  - The first attempt without them differed in 32 bytes.
- Wireless build (`WIFI_PCIE_LINK=1`): m1n1.macho sha256
  6d9b9a4dafc9f9e8fb6dde4beb9fd6f23b92e38c117657d8307e4cf4c54d7a3f. Copy in
  `.local/handoff/wifi-bt/m1n1-barro-bb05566f-wifi.macho`.

**Static test:** public_windows `tests/test_wifi_bt_bar_ro.py`.

## Smallest falsifiable checkpoint (D)

- An m1n1 opt-in `WOM1_WIFI_PCIE_BAR_RO=1`: the BAR window is stage-2 read-only, writes
  are forwarded.
- **Checkpoint:** probe R4 passes; "BAR trap reads" ≈ 0 while "writes" counts the
  download; no SError.
- **Recovery:** the switch off (today's full trap).

## PORTABILITY

- The posted requirement comes from the ADT `pmap-io-ranges` class of the APCIE window,
  which is per-SoC data.  m1n1 already reads it.  M2/M3 machines use the same mechanism;
  the window address and size come from the ADT, never a constant.
- The MAIR finding is about Windows, not the SoC.  Recheck it per Windows build (the probe
  records MAIR_EL1 every load).
- FWB availability is per CPU core generation.  Measure it on each SoC before relying
  on A.
