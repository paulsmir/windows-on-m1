# Track B (speaker render stream, P3 TX part): hardware facts

Scope: the speaker render stream at the D11 ceiling S (SPEAKER_STAGE3.md 4.9, 5b).  Sense capture
(cluster 2 RX) is out of scope here.  Sources: Asahi `mca.c`, `macaudio.c`, `apple-admac.c`,
`t8103.dtsi`, `t8103-j313.dts`; m1n1 `clk.c`, `pmgr.c`, `hv_apple_audio.c` (A1 plan); the live J313
ADT of EXP2417 (local, private; only node paths, numbers, bases and sizes are quoted here).

## A. Resolved offline (no bench read needed)

| Fact | Value | Evidence |
|---|---|---|
| Speaker FE cluster | 1 (clock provider, I2S, IB_IF, 8 slots x 32 bit, BCLK = 256 x fs) | macaudio Secondary FE bclk_ratio 256, slot width 32; config `speakers` |
| Speaker BE ports | 0 (left amp) and 1 (right amp); each port: DATA_SEL = TXA(cluster 1) = bit 2 = 0x4, CLOCK_SEL = (1 + 1) << 8 = 0x200, PORT_ENABLES TX_DATA + CLOCKS | j313 dts `dai-link@0` cpu = mca 0, mca 1; mca.c `mca_be_startup`. ADT `/arm-io/mca1/mca1a` routes data source "aud2" (= DATA_SEL bit 2) to pin0 and pin1 |
| Amp TDM slots | left = slot 0 (mask 0x1 on port 0), right = slot 1 (mask 0x2 on port 1); FE TX mask 0xff cropped to 2 channels = slots 0, 1 | macaudio left/right mask for num_bes = 2, `macaudio_be_assign_tdm`, `macaudio_fe_init` |
| NCO channel for cluster 1 | 1 | t8103.dtsi mca clocks `<&nco 0>, <&nco 1>, ...`; ADT `/arm-io/mca1/mca1a` mclk source NCO 1 |
| MCA clock mux for cluster 1 | set by m1n1 A1 (`clk_set_mca_muxes`: mux i <- NCO_BASE 5 + min(i, 4); mux 1 = 6), muxes at `/arm-io/mca-switch` reg[2] 0x2_3b04_00d4 size 0x18 (6 muxes) | m1n1 clk.c; ADT mca-switch reg[2] |
| MCA power domain of cluster 1 | ps_mca1 = PMGR device 0x40 (parents 0x2e AUDIO_P, 0x2f SIO_ADMA). The A1 plan powers `/arm-io/mca-switch`, whose clock-gates are all six clusters 0x3f..0x44 (MCA0..MCA5), so MCA1 is in the A1 plan (the config's `power_domains` list names only mca0/mca2; the plan powers all six) | ADT mca-switch clock-gates 0x3f 0x40 0x41 0x42 0x43 0x44; pmgr devices; m1n1 `pmgr_adt_power_enable` iterates every gate |
| ADMAC TX channel for cluster 1 | 4 = 4 x cluster + 0 (tx1a) | t8103.dtsi dma-names; ADT `/arm-io/mca1/mca1a` DMA channel 0x2c minus `/arm-io/admac-sio` channel offset 0x28 = 4 |
| ADMAC SRAM carve-out | per direction (TX and RX SRAMs separate), 2 KiB blocks, one block per channel, first free | apple-admac.c `admac_alloc_sram_carveout`. Driver: headphone TX ch 0 keeps TX block 0 (hardware-proven); speaker TX ch 4 takes TX block 1 = carve-out word (0x800 << 16) \| 0x800; headphone RX ch 3 keeps RX block 0 |
| DART stream of ADMAC channel 4 | stream 2, the same as every admac-sio channel (one stream per ADMAC, not per channel) | t8103.dtsi admac `iommus = <&sio_dart 2>`; ADT admac-sio iommu parent = `/arm-io/dart-sio/mapper-admac` (reg 2) |
| ADMAC interrupt | the same AIC line 626 / irq index 1 as the headphone channels (per-channel status in CHAN_INTSTATUS(ch, 1)) | t8103.dtsi admac interrupts-extended; ADT irq-destination-index 1 |
| DMA adapter A of cluster 1 | mca-switch base + 0x8000 = 0x2_3830_8000 | mca.c REG_DMA_ADAPTER_A; ADT `/arm-io/mca1` reg[1] |
| Speaker IOVAs | 0x200000 and 0x240000 (two 256 KiB slots right after the 1 MiB headphone window, same DART L2 table: L1 index 0 covers 0..32 MiB). Headphone IOVAs unchanged (0x100000, 0x140000, 0x180000, 0x1c0000) | apple_dart.h L1 granule 32 MiB; dart.c one L1 + one L2 |

## B. Needs the live machine (exact reads)

All addresses are physical (guest-visible through the /arm-io passthrough).  Read with the proxy
(`p.read32`) at "Running proxy" after the A1 plan, or from the guest at PrepareHardware time.

| # | Fact | Read | Expected / why it matters |
|---|---|---|---|
| H1 | ADMAC TX SRAM size | read32 0x2_3820_0094 (TX_SRAM_SIZE) and 0x2_3820_0098 (RX_SRAM_SIZE) | TX >= 0x1000 so that block 1 exists (ADT admac-sio buffer allocation suggests 0x4000). Below 0x1000 the driver refuses the speaker channel setup (fail closed, STATUS_DEVICE_CONFIGURATION_ERROR) |
| H2 | MCA1 powered after A1 | read32 0x2_3b70_02c0 (PMGR PS of device 0x40 MCA1); compare 0x2_3b70_02b8 (MCA0) and 0x2_3b70_02c8 (MCA2) | bits [7:4] (actual) = 0xf (active), like MCA0/MCA2. If not: m1n1 A1 must power it before any cluster-1 register access (an unpowered block stalls the fabric) |
| H3 | Cluster 1 clock mux | read32 0x2_3b04_00d8 (mux 1) | bits [27:24] = 6 (NCO 1).  Wrong mux = BCLK at the wrong rate or none |
| H4 | Port routing state at guest entry | read32 0x2_3840_0600 / 0604 / 0608 (port 0) and 0x2_3840_4600 / 4604 / 4608 (port 1) | **Left by the boot firmware (EXP2758):** both ports read PORT_ENABLES (+0x600) 0, CLOCK_SEL (+0x604) 0x200, DATA_SEL (+0x608) 0x4 = routed to cluster 1 with the enables off. The driver writes all three registers anyway at Prepare (the same selects, then both enable groups) and clears them at Unprepare; host test `TestFromFirmwareState` (apple_audio_spk_stream_test.c) starts the plans from this state |
| H5 | Cluster 1 FE idle at guest entry | read32 0x2_3840_4000 (STATUS), 0x2_3840_4100 (SYNCGEN_STATUS), 0x2_3840_4300 (TXA SERDES STATUS) | 0 (MCLK, SYNCGEN, SERDES off) |
| H6 | NCO channel 1 idle | read32 0x2_3b04_8000 (NCO 1 CTRL) | **Left by the boot firmware (EXP2758):** CTRL = 0x80300000, NCO 1 running (bit 31 set, bits 21:20 set). The plans disable it (enable bit only) before the DIV/INC writes and enable it again in ClocksOn, keeping 0x300000 (read-modify-write, as Linux clk-apple-nco); `TestFromFirmwareState` checks the order and the final 0x80300000. Nothing else may use NCO 1 while the speaker link owns it |
| H7 | ADMAC channel 4 unused | read32 0x2_3820_8800 (CHAN_CTL(4)), 0x2_3820_8850 (CARVEOUT(4)), 0x2_3820_0000 (TX_START) | channel idle, TX_START bit 2 (= 4 / 2) clear. **EXP2758:** CHAN_CTL(4) = 0x30000 and CARVEOUT(4) = 0x08000000 (block 0) left by the boot firmware; the channel setup rewrites CARVEOUT(4) to block 1 (0x08000800) before TX_START (`TestFromFirmwareState`) |
| H8 | Speaker port pins in the MCA function | (no register named in the sources: Asahi declares no pinctrl for the MCA, so the firmware sets the pin function, as for the headphone port 2) | observe with the first speaker stream: if the TX SERDES runs, DMA completes and the amps report a clock error (TAS2770 latched interrupt, Track A read), the pins are the first suspect |
| H9 | BCLK/FSYNC on ports 0/1 while the amps are in shutdown | amps' clock-error latch (TAS2770 INT_LTCH0) after FSM_PREPARE, before ACTIVE (Track A's amp read) | no clock error once the link is up; the model's order is link clocks (FSM_PREPARE) -> SDZ release -> amp init -> FSM_START -> ACTIVE |

## C. Design as built (offline, track B branch audio/track-b-stream)

- **Third RT direction** `AA_RT_SPEAKER` (apple_audio_hw.h): slot size unchanged (window / 4 = 256 KiB),
  speaker slots 4..5 after the window (IOVA 0x200000, 0x240000, same L2 table). Headphone IOVAs unchanged.
- **ADMAC**: speaker TX channel from the machine table (`AaMachineSpeakerAdmacChannel`: even, inside the
  controller, not a headphone channel, else fail closed); carve-out TX block 1 (`AaRtAdmacCarveoutBlock`).
- **Link**: `AaMachineSpeakerLink` (apple_audio_spk_link.c) builds cluster 1 -> ports 0 and 1, 8 x 32-bit
  slots, BCLK 256 fs, slot mask 0xff cropped to slots 0/1, NCO 1, only for the speaker model's current link
  action (`AaSpkNext`); it carries the headphone port as forbidden. The headphone link keeps refusing ports
  0/1. Plans iterate `be_port_mask` (headphone plans byte-identical).
- **Device model**: the speaker direction is memory + DART + the DMA grant (its FSM_START grants the mapped
  packets, FSM_STOP revokes and stops running data); the link, amps and SDZ are the speaker model's. Model
  BFS runs per pair of directions (61190 states).
- **Speaker model D11 ceiling-only mode** (selected by the stage ceiling of speaker_stage.h: above the floor,
  at most S): `AMP_DVC` arg 2 / `AA_DVC_CEIL` opens to the ceiling without sense data; invariant SDZ low OR
  held volume at or below S OR fresh evidence; sense no prerequisite for SDZ; floor first, ACTIVE at the
  floor, lease, fault -> SDZ low unchanged.
- **Windows** (speaker build only): circuit "Speakers" (48 kHz, no jack, volume + mute elements, INF
  interface "Speakers"), added only with the model enabled and a speaker channel; speaker_stream.c executes
  the speaker model's link actions (clocks at FSM_PREPARE, before any SDZ release) and the device model's
  grant; up = device model first, down = speaker model first; user level clamped to the stage ceiling, then
  `SsSetUserVolume` + `USER_VOLUME`; receipts StreamRcptSpk, PosRcptSpk, SpkVolRcpt (decoder updated),
  AdmacErrSpk, RestoreFailSpk.
