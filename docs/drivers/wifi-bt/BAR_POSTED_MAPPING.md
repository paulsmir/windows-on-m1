# Posted BAR access without a per-access EL2 trap (design note)

**Update 2026-12-24 (NO_HV_LAYER.md): option E supersedes A as the candidate end state.**
- **E:** Windows maps the BARs `PAGE_WRITECOMBINE` (Normal-NC), stage 2 maps the window Device-nGnRE. With
  HCR_EL2.FWB = 0 this combines to Device-nGnRE: posted, no trap, only this window changes.
- **Correction to option B:** Normal-NC was rejected because of merging and speculation. That holds for a
  plain stage-2 pass-through only. With a stage-2 Device type, Device wins and neither happens.
- **Gate 0 is answered:** with FWB = 1, stage 2 can force Device-nGnRE over a guest nGnRnE (Linux
  `MT_S2_FWB_DEVICE_nGnRE`, QEMU `combined_attrs_fwb`). Option A would work, but re-encodes every mapping.
- Not run on hardware yet. The full trap is still the standing mode; option D is not in the standing image.

**Status:**
- **Option D is hardware-confirmed (EXP2529).**
  - It becomes the Wi-Fi launch default after one more confirming boot with the miniport
    and scans on it. The architect orders that boot with the next functional package.
- **FEAT_S2FWB is present** (EXP2528).
  - The option A audit below is the candidate end state. No code yet.
- The full trap, `WOM1_WIFI_PCIE_BAR_TRAP` (wifi/bench-int 53e85469), stays the recovery
  path.
  - Under it, every guest access to the 16 MiB wireless BAR window takes a stage-2 fault and
    is replayed by EL2 through m1n1's own Device-nGnRE mapping.

## Results

**EXP2528** (m1n1 609a98bc, full trap):
- **Probe rev 25 at 0x7DFF, two loads:** identical.
- **AppleBcmWlan 0.1.9.0, 6 minutes:** 9 scans, 92 BSS.
- **Trap totals over the three loads:** reads 1 878 966, writes 2 368 094.
- **M1:** `ID_AA64MMFR2_EL1 = 0x1201111100001011`, FWB [43:40] = **1**, so FEAT_S2FWB is
  implemented on J313.

**EXP2529** (m1n1 wifi/bar-ro bb05566f, `WOM1_WIFI_PCIE_BAR_RO=1`): **CONFIRMED.**
- **Probe ladder:** identical to the trap run.
- **After load 1:** "read-only reads=0 writes=947038 unexpected=0".
  - Trap mode for the same load: reads 751 501, writes 947 050.
  - So every read went direct, and the writes match within 12, the load-to-load ECAM
    difference.
- **No SError.**
- **One-boot timings, D vs trap:**

  | Step | D | Trap |
  |---|---|---|
  | DlWriteMs | 271 / 359 | 413 / 431 |
  | DlVerifyMs | 465 / 470 | 762 / 761 |
  | FwUpMs | 150 | — |

  The verify step (reads) gets about 39 % faster, and the write step about 17–34 %.
- **Load 2's total was never printed:** the stats line came only at ECAM events.
  - Fixed on wifi/bar-ro by 0620873349b326e3aa99725626c1799263271f7f, which prints the
    line again at PSCI SYSTEM_RESET/OFF.
  - Default build still sha256 6a9c2435 (= bench).
  - Wireless build 886307c6…, `.local/handoff/wifi-bt/m1n1-barro-06208733-wifi.macho`.
- **Bench build note:** pass the make variables split under **bash**. Under zsh one
  string was not split and LLDDIR was lost.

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

## Option A audit list (superseded by the FWB audit below)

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

## FWB audit (candidate end state; M1 = 1, no code yet)

### Gate 0: does FWB help at all?

To be decided from the Arm ARM text, not from memory.
- **The question:** under HCR_EL2.FWB = 1, does a stage-2 Device-nGnRE (or forced-type)
  encoding **override** a stage-1 Device-nGnRnE?
- **If the result is still "the more restrictive of the two"**, the guest's nGnRnE wins
  and A cannot make the window posted.
  - D then stays the end state.
  - The only remaining lever would be the trap cost itself.
- **Not resolved offline.** No local copy of the Arm ARM (DDI 0487) or Linux KVM
  (`MT_S2_FWB_*`, `kvm/hyp/pgtable.c`) exists, and the web fetch of both failed
  (HTTP 429 / empty page).
- **Needed:** the DDI 0487 section "Stage 2 memory type and Cacheability attributes when
  FEAT_S2FWB is enabled", as a download with the user's permission.

### 1. Every stage-2 encoding m1n1 writes (source: m1n1_windows `src/hv_vm.c`, proxyclient `m1n1/hv/__init__.py`)

| Producer | Encoding today | Ranges |
|---|---|---|
| `hv_map_hw` (C) and `HV.map_hw` (Python), `PTE_ATTRIBUTES` = AF \| SH 0b11 \| S2AP RW \| **MemAttr 0b1111** | FWB = 0: Normal Inner/Outer WB at stage 2, so the guest's stage-1 type decides | below |
| `hv_map_hw_ro` (D) | the same MemAttr with S2AP read-only | wireless BAR window |
| `hv_map_sw`, `hv_map_hook`, proxy hooks (SPTE_*) | invalid descriptors (software PTE types); every access traps | no hardware attribute; unaffected by FWB |

**`map_hw` users, all with the single encoding:**
- **RAM and DMA buffers:**
  - guest RAM low alias and high (`hv_autonomous_runtime.c` layout phys_base and low_mem;
    Python RAM-LOW / RAM-HIGH);
  - everything the guest shares with DARTs from RAM: AGX/UAT buffers, ANS queues and
    buffers, the Wi-Fi DMA window, DCP surfaces, the framebuffer.
- **MMIO:**
  - every ADT `/arm-io` range the Python HV maps "HW" by default, which covers GPU, ANS,
    DCP/display, USB, SPI, I2C, SMC, PMGR and the APCIE ports;
  - the C autonomous runtime's ADT `ranges` pass-through (`hv_autonomous_runtime.c:198`);
  - the Apple input window (`hv_apple_input.c:313`);
  - the ADT copy (`hv.c:422`).
- **Single pages remapped HW** by the Python exception path for unhandled atomics and
  exclusives.

### 2. Per class, what FWB must preserve

| Class | Guest stage 1 | Today's result | FWB requirement |
|---|---|---|---|
| Guest RAM | Normal WB (and NC where Windows asks) | stage 1 decides | an encoding that keeps "stage 1 decides" for RAM. If FWB can only *force* WB, list every guest NC / write-combine use: the framebuffer, GPU-visible memory, the DMA pools of AGX, ANS and Wi-Fi |
| Device MMIO except the wireless window | Device-nGnRnE | nGnRnE | unchanged or stricter; never more permissive than today |
| Wireless BAR window | Device-nGnRnE | nGnRnE plus the D trap for writes | nGnRE: the purpose of A, valid only if gate 0 says stage 2 can override |
| Hooks / sw | none | trap | none |

### 3. Cache-maintenance dependencies

FWB changes who decides cacheability, so every path that relies on today's semantics needs
review:
- the guest's DMA buffers for each DART: AGX/UAT, ANS, Wi-Fi window, DCP;
- m1n1's own reads of guest memory (the BUGCHECK reader, receipts, and the vUART and NVMe
  emulation queues);
- the framebuffer.

### 4. Validation set (unchanged)

GPU smoke, ANS boot disk, display scanout, USB input, Wi-Fi probe ladder and miniport scans,
and one full GravityMark run. No regression against the bench baseline.

### 5. Sequencing

1. Gate 0 from the Arm ARM.
2. If it passes, the table in §2 with the exact FWB encodings, reviewed.
3. One encoding per class, behind a default-off switch, so the default build stays
   byte-identical.
4. The validation set.

Until then D is the posted path.

