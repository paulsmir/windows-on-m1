# W4: data path - flowrings, TX, RX pool, completions (design note)

**Status:** 4a done (common code with host tests): `bcm_msgbuf` data-path codecs with offsetof
proofs, `bcm_flow.c`, `bcm_pktid.c` (+ RX post accounting), `bcm_frame.c`, test
`common/tests/test_bcm_w4.c`.  Not yet compiled with MSVC: the files join a vcxproj in 4b.

**Hardware gate:** the first W4 boot transmits, so it waits for the country decision (W3).
Before that, it runs only:
- the offline/host tests;
- a no-transmit bring-up: RXPOST posted, flowring create/delete without TX_POST, which
  creates rings but sends no frame.  This is listed separately in §6 and is only run if
  the architect wants it.

## 1. Sources inspected

**Asahi brcmfmac** (local copy, ISC):
- `msgbuf.c`:
  - message types 0x03–0x08 (flowring create, delete, flush and their completions), 0x0F
    TX_POST, 0x10 TX_STATUS, 0x11 RXBUF_POST, 0x12 RX_CMPLT;
  - `msgbuf_tx_msghdr`, `msgbuf_rx_bufpost`, `msgbuf_tx_status`, `msgbuf_rx_complete`,
    `msgbuf_tx_flowring_create_req` / `_delete_req`, the create/delete responses;
  - `brcmf_msgbuf_flowring_create(_worker)`, `brcmf_msgbuf_txflow`,
    `brcmf_msgbuf_process_txstatus`, `brcmf_msgbuf_rxbuf_data_post/_fill`,
    `brcmf_msgbuf_update_rxbufpost_count`, `brcmf_msgbuf_process_rx_complete`,
    `..._flow_ring_create/_delete_response`, `brcmf_msgbuf_delete_flowring`;
  - constants `NR_TX_PKTIDS` / `NR_RX_PKTIDS` 2048, `MAX_PKT_SIZE` 2048,
    `RXBUFPOST_THRESHOLD` 32, `TX_FLUSH_CNT1/2` 32/96, `DELAY_TXWORKER_THRS` 96,
    `TRICKLE_TXWORKER_THRS` 32, `UPDATE_RX_PTR_THRS` 48, `MAX_TXSTATUS_WAIT_RETRIES` 10.
- `flowring.c/.h`: hash of 512; STA hash `fifo + 16·ifidx`; AP hash
  `da[5]·2 + fifo + 16·ifidx`; `prio2fifo` {0,1,1,0,2,2,3,3}; states CLOSED / CLOSING /
  OPEN; per-ring queue limits HIGH 1024 / LOW 768 (block/unblock).
- `msgbuf.h`: TX flowring max items 512, item size 48.
- `bus.h`: flowring ring ID = flowid + 2 (`BRCMF_H2D_MSGRING_FLOWRING_IDSTART`).
- `pcie.c`: flowring indices continue the H2D index blocks after the two common H2D
  rings; the doorbell is H2D mailbox 0.

**Our proven layer:**
- the DMA index block: 4-byte slots, h2d_w / h2d_r of `max_sub` (43) slots, which already
  covers the 40 flowrings (EXP2516: max_flow 40, max_sub 43, max_compl 6);
- the common buffer inside the G3c window with the explicit bound;
- the TX/RX completion rings (TX_COMPLETE 1024 × 24, RX_COMPLETE 2048 × 40 for v7) already
  allocated and described to the firmware since rev 6;
- max_rxbufpost 575 (shared area, V6/EXP2515).

**Windows / NetAdapterCx / WiFiCx** (docs + WDK headers):
- TX queues are created with NetTxQueueCreate.  Required extensions (writing-a-wificx
  page): fragment virtual address, fragment logical address, packet Wi-Fi exemption
  action.
- RX capabilities: `NET_ADAPTER_RX_CAPABILITIES_INIT_DRIVER_MANAGED` (driver-owned buffers
  with EvtReturnRxBuffer) or system-managed with DMA.
- WMM TX demux (`WIFI_ADAPTER_TX_WMMINFO_DEMUX_INIT`, up to 8 queues by UP) and peer demux.
- **The TX/RX frame format (802.11 vs 802.3) is not stated in any WiFiCx page read.**
  - Evidence: the INF media is native 802.11, and the translator is NBL-based.
  - That points to native 802.11 frames: 802.11 data header + LLC/SNAP.
  - **This is the one item the WDK sample would settle.**

## 2. Observed contract

| Element | Firmware (msgbuf) | Windows |
|---|---|---|
| TX unit | TX_POST in a **per-flow** H2D ring: 14-byte Ethernet header inline (`txhdr`), flags = 802_3 \| prio << 5, seg_cnt 1, data address/length of the payload after the Ethernet header, request_id = pktid + 1 | NET_PACKET + fragments on a TX queue (one queue per WMM UP with demux) |
| flow | flowring per (DA in AP mode / interface in STA mode, FIFO = prio2fifo[prio], ifidx); created by FLOW_RING_CREATE on the control ring with the host ring address, 512 × 48; OPEN on CREATE_CMPLT status 0; DELETE on peer loss | in STA mode one peer (the AP): up to 4 flows (one per FIFO) |
| TX completion | TX_STATUS on the TX-complete ring: request_id − 1 = pktid, flow_ring_id − 2 = flowid, status | return the packet to NetAdapter: advance BeginIndex in order (in-order return is required, so out-of-order completions are tracked per queue) |
| RX buffers | RXBUF_POST on the RXPOST ring: request_id = pktid, buffer address/length 2048; keep `max_rxbufpost` (575) posted; refill when fewer than max − 32 remain | driver-managed RX buffers from our own pool |
| RX completion | RX_CMPLT: pktid, data_offset (else the shared rx_dataoffset 0), data_len, flags (802_3 or 802_11 = monitor) | NET_PACKET with a fragment pointing at the pool buffer; returned via EvtReturnRxBuffer |
| frames | firmware TX/RX = **802.3** | WiFiCx frames: **native 802.11 + LLC/SNAP (inferred, to confirm)** → convert at the boundary |
| EAPOL | sent as ordinary data (ethertype 0x888E); the firmware's own `wsec` state decides encryption | ExemptionAction per packet; before keys exist the firmware sends unencrypted anyway; recorded per packet class |

**Byte layouts.** The structs have no `__packed`; natural alignment applies.

| Message | Size | Field offsets |
|---|---|---|
| `msgbuf_tx_msghdr` | 48 | txhdr 8, flags 22, seg_cnt 23, metadata addr 24, data addr 32, metadata len 40, data_len 42 |
| `msgbuf_rx_bufpost` | 32 | — |
| `msgbuf_tx_status` | 16 | compl hdr 8 (status, flow_ring_id), tx_status 14 |
| `msgbuf_rx_complete` | 32 | data_len 14, data_offset 16, flags 18 |
| `msgbuf_tx_flowring_create_req` | 40 | da 8, sa 14, tid 20, if_flags 21, flow_ring_id 22, max_items 28, len_item 30, ring address 32 |

The v7 completion items are larger (24 / 40) than the structs, which is padding.  The host
tests prove every offset with `offsetof` on mirrored structs, as for escan.

## 3. Ownership

| Piece | Layer | Host-testable? |
|---|---|---|
| message encoders/decoders (TX_POST, RXBUF_POST, FLOW_RING_CREATE/DELETE, TX_STATUS, RX_CMPLT, create/delete responses) | common `bcm_msgbuf` (extend) | yes (offsetof proofs) |
| flowring table: hash, prio2fifo, state machine CLOSED→(create sent)→OPEN→CLOSING→removed, the create-failure path, lookup | common `bcm_flow.c` (new) | yes |
| pktid maps (TX 2048 / RX 2048): alloc/free, generation-checked lookup, leak counters | common `bcm_pktid.c` (new) | yes |
| RX pool accounting: posted, max, threshold refill count | common (with pktid) | yes |
| 802.11+SNAP ↔ 802.3 converters (DA/SA/BSSID per ToDS/FromDS for STA; RFC1042 and bridge-tunnel stripped, RFC1042 IPX/AARP and non-SNAP kept as 802.3 length frames, as Linux `ieee80211_data_to_8023`; TX zero-copy: payload stays in the fragment at an offset) | common `bcm_frame.c` (new) | yes |
| per-flow ring memory (512 × 48 = 24 KiB each, up to 4 in STA) | bcmbus: a second common buffer, flowring slab inside the window, explicit bound | build + hardware |
| flowring index slots (2 + flowid) in the DMA index block | bcmbus (`bcm_mb` index helpers already address any ring id) | yes (index offsets) |
| TX/RX completion dispatch in the DPC (TX_COMPLETE and RX_COMPLETE rings, read today only for ctrl) | bcmbus DPC: generic D2H ring drain with per-type callbacks | partly |
| NetAdapter TX/RX queues, demux, packet return order, exemption handling, frame conversion calls | miniport | logic via common pieces |
| backpressure | flow queue HIGH/LOW (1024 / 768) as brcmfmac; ring full → stop Advance and wait for TX_STATUS; NetAdapter notification re-armed on completion | common counters + miniport |

**DMA** (corrected in 4b, 448dcd918):
- **TX is copied.** The first design used NetAdapter fragment logical addresses with a
  window check. But the guest has 6.88 GB of RAM and the DART window is 1 GiB, so most OS
  packet buffers would lie outside it and be dropped. Instead, every frame is copied into a
  bounce slot (512 × 2 KiB) inside the data buffer, and the slot address is window-checked
  again in `BcmTxPost`. This needs no DMA mapping, and the 802.11 header is parsed from
  contiguous memory.
- **RX buffers are driver-managed**, from the pool (640 × 2 KiB) inside the window. They are
  posted 64 bytes into each buffer, so the 802.3 → 802.11 + SNAP rewrite happens in place in
  that headroom. They come back through `EvtReturnRxBuffer` (return context = buffer + 1).
- Data buffer: RX pool + 4 flowring slots + TX pool ≈ 2.4 MiB, one 32-bit common buffer,
  bounded to the staged window at start (EXP2527: inside it at 0x3FC80000).
- Frame format: the WDK packet layout has `NetPacketLayer2TypeIeee80211`, which supports
  native 802.11 on the WiFiCx data path. RX packets are marked with it; TX frame-class
  counters confirm the format on the first data boot.
- **No transmission before association:** TX is dropped, never posted, while `Associated` is
  0. Only W5 sets it; static test `test_wifi_bt_w4_miniport`.

**IRQL.**
- TX Advance (NetAdapter) runs at DISPATCH and writes TX_POSTs under a per-flow spinlock.
- The DPC drains completions.
- Flowring create/delete go to the passive worker, like brcmfmac's flowring_work.
- Doorbells are posted writes through the trap, counted for measurement M3/M4.

**Firmware events, independent of scans** (W2 rev 5; EXP2525 showed an event delivered only
inside the next scan):
- Event buffers (8, `BCM_MB_POSTED_EVENT`) go back to the firmware from the DPC that consumed
  them, as brcmfmac's completion path does (`brcmf_msgbuf_process_event` →
  `brcmf_msgbuf_rxbuf_event_post`).  Before rev 5 they went back only on the next ioctl or
  inside a scan loop, so after 8 events with no ioctl the firmware had nowhere to put
  events: link, disconnect and scan results would wait for the next command.
- Every control-submit ring writer holds `CtrlLock` (spin lock): the DPC re-post,
  `BcmPostBuffers`, `BcmIoctl`, and the W4 flowring create/delete requests.  If the ring is
  full in the DPC, the leftover mask is deferred to the next passive re-post (counted).
- Dispatch: every parsed event goes to `EventHook` (DISPATCH, NULL until W4/W5).  The scan
  machine (`bcm_scan_sm`) is one consumer; W5 will add link/disconnect/auth.  The hook copies
  what it needs; the buffer is zeroed and re-posted right after.
- Receipts: EvRepostDpc, EvRepostPassive, EvWhileIdle, EvIdleLastType.

## 4. Differences

| Topic | brcmfmac | W4 |
|---|---|---|
| buffers | skb per packet, dma_map_single | NetAdapter fragments (TX), driver pool (RX) |
| TX queueing | per-flow skb list + txflow worker | NetAdapter rings are the queue; Advance posts directly while the ring has room; flowring create is deferred to the worker, and packets wait in the NetAdapter ring meanwhile (no extra queue) |
| completion order | free per skb | NetAdapter requires in-order return: a per-queue completion bitmap, advanced in order |
| frames | 802.3 both ways | 802.11+SNAP ↔ 802.3 conversion (pending confirmation) |
| peers | STA hash ignores DA (`ADDR_INDIRECT`) | STA only (no AP/TDLS): flows keyed by FIFO |

## 5. Rungs inside W4

| Step | Content | Proof |
|---|---|---|
| 4a | common: encoders/decoders + offsetof proofs; flowring table; pktid maps; RX accounting; frame converters | host tests (ASan/UBSan) |
| 4b | bcmbus: flowring slab + index slots, generic D2H drain (TX/RX complete), RXPOST fill to 575 | probe stage bit (new), no TX: RX buffers posted, no RX_CMPLT expected without association; regression of the existing ladder |
| 4c | miniport: queues + demux + conversion + exemption + backpressure | builds; static tests |
| 4d | hardware, **after W3 + W5 association**: open-AP or WPA2 association, DHCP, ping | gated (transmits) |

## 6. Optional no-transmit hardware check (only if ordered)

- **Setup:** probe rev with RXPOST fill + one flowring CREATE/DELETE pair.
- **Receipts:** RxPosted 575, FlowCreateStatus 0, FlowDeleteStatus 0, DART unchanged.
- **Why it doesn't transmit:** a flowring create is a host↔dongle control message.  No
  frame is sent over the air without a TX_POST.

## 7. Frame-format measurement (first W4 data boot)

- The miniport records, per TX queue, only:
  - the frame's first-octet class: 802.11 data FC `0x08`/`0x88` vs an Ethernet-looking
    header;
  - the LLC/SNAP presence flag.
- These are counters only, never bytes or addresses.  They confirm the converter direction
  if the sample is not available.
