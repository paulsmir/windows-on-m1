# Wi-Fi speed

State 2026-12-25, after EXP3295. AppleBcmWlan 0.1.77.0 is installed and works. Its two transmit switches were tested, brought no
measurable gain, and stay off.

## Short answer

There is no 200 Mbit/s ceiling in the driver. A browser speed test on the guest gave **476 Mbit/s down and just under 300 up**.
The 200 came from the way we measured. The Mac at the other end is on Wi-Fi too, on the same channel, so each packet crossed
the air twice and both links shared the air time. Links of 648 and 816 Mbit/s in series carry 361 Mbit/s at most; EXP3163 got
196 to 214, 54 to 59 % of that. Two machines without our driver got 37 to 59 % of their limit over the same access point.
SSH copies had the same two hops.

This explanation fits the numbers but has no direct proof. EXP3275 repeated the test to the Mac on 0.1.73.0 with better links
(-60 dBm, 649 to 865 on the guest, 1225 to 1297 on the Mac): **275 and 298 up, 302 and 343 down** (1 and 4 streams), above the old
200. It was meant to use the cable as the fast reference. The cable path turned out slower than Wi-Fi: 315 up and only 80 to 88
down, with the processor nearly idle. That limit is outside the Wi-Fi driver and its cause is not known.

## The link

| Item | Value | Source |
|---|---|---|
| Mode | 802.11ax, 80 MHz, 2 streams | the rates exist only there |
| Channel | 100, centre 106 | receipt `WlanJoinChanspec` 57450 |
| Rates seen | 576.5, 648.5, 720.6, 864.7 Mbit/s (MCS 5 to 8) | receipts, Windows |
| Highest rate | 1201 Mbit/s (MCS 11) | 80 MHz, 2 streams |
| 160 MHz | offered by the access point, not by this firmware | its channel list ends at 80 MHz (EXP2564) |
| Signal | -65 dBm in EXP3163, -60 to -72 dBm on 2026-12-24 | receipt `WlanLinkQRssi` |

Just after the browser test the receive rate was 720.6 and the transmit rate 576.5 to 648.5. Download reached 66 % of its rate,
a good value. Upload reached about 46 to 52 %.

That upload figure is probably not the limit of the radio or the driver: EXP3295 sent 302 to 319 Mbit/s to the Mac with 4 streams,
although those packets crossed the air twice. One hop should do better than that, not worse. The internet line, the test server or
the browser may be the limit. Not checked, and the two tests differ: the browser ran at about -70 dBm on 0.1.72.0, EXP3295 at -60 dBm. A speed test on another machine on the same line would tell: if it also stops near 300 up, the line is
the limit.

## Levers, best first

1. **Signal.** At -70 dBm the link runs at half its highest rate. A better place for the access point or the machine is worth
   more than any driver change.
2. **Find what limits the upload** before changing the driver again: the speed test on another machine, as described above.

Tested without gain (EXP3295): a deeper upload queue, and fewer doorbells.

Not limits at these rates: the BAR trap (1.1 us per doorbell), the copy per packet, ring indices (host memory), power save.
Write-combining BARs (0.1.73.0) bring no speed by themselves, because the trap stays.

## EXP3291: 0.1.76.0 works, its switches could not be turned on

`TxEarlyDone` 1 was written to Device Parameters and read back, but the driver reported it as off. Cause: `BcmClearReceipts` deletes
every value of that key (except `Wdf*`) in PrepareHardware, and the switches were read from it later, in the D0 entry. The value was
missing from the key after the start. `TxBellBatch` had the same fault. **0.1.77.0 reads both from the service's `Parameters` key**, where
`BarMapWc` is read too. Other driver values in the device key are read at each use and work when written after a start.

So the experiment says nothing about the switches. Speeds in Mbit/s, two rounds each, in the order they ran:

| | 0.1.73.0 | 0.1.76.0, off | 0.1.76.0, off (meant as switch on) |
|---|---|---|---|
| up, 4 streams | 275 / 273 | 308 / 317 | 302 / 294 |
| down, 4 streams | 315 / 316 | 323 / 332 | 328 / 320 |
| up, 1 stream | 289 / 292 | 283 / 298 | 248 / 287 |
| down, 1 stream | 274 / 269 | 276 / 278 | 286 / 279 |

The 4-stream upload was 7 to 16 % higher on 0.1.76.0. The old driver was not measured again afterwards, so a change of the link
during the run is not excluded.

## EXP3295: both switches on for the first time, no gain

0.1.77.0, one guest, order A1, B, C, A2, a device start before each arm. Mbit/s to the Mac over Wi-Fi, two rounds each:

| | A1, off | B, `TxEarlyDone` 1 | C, `TxBellBatch` 32 | A2, off |
|---|---|---|---|---|
| up, 4 streams | 310 / 312 | 310 / 315 | 319 / 312 | 315 / 302 |
| up, 1 stream | 292 / 283 | 304 / 296 | 308 / 298 | 281 / 304 |
| down, 4 streams | 340 / 335 | 346 / 337 | 325 / 331 | 342 / 323 |
| down, 1 stream | 275 / 284 | 292 / 280 | 287 / 277 | 282 / 278 |
| most packets in flight | 255 | 512 | 255 | 255 |
| doorbells / packets | 854868 / 854868 | 865636 / 865636 | 59426 / 863341 | 845599 / 845599 |

- **Both did what they were built for.** B filled the whole 512-buffer pool, C sent 93 % fewer doorbells.
- **Depth is not the limit in this test.** With twice the queue the 4-stream upload stayed the same. The queue fills because
  something behind it is slower, not because it is short.
- **Doorbells are not the limit either.** The processor load in C lies inside the spread of the arms without switches. That
  spread is wide, so a small saving could be hidden.
- **What the test cannot say:** both links share one channel, so a gain that shows only with one radio hop is not excluded.
- **Nothing broke:** 5 device starts, each connected at the first attempt; `TxRescues`, firmware traps and dropped receive packets 0.

`RxStarved` was 41028 to 67044 per arm. This is not packet loss. It counts refill calls that found the pool of 640 buffers empty,
because Windows still held the rest. By the driver's count the firmware always had at least 320 of 575 buffers. All received packets went to
Windows. A larger pool is therefore not justified by this data.

## How the two switches work (0.1.77.0), both off by default

**`TxEarlyDone` 1.** The driver copies each frame into its own buffer anyway, so the packet can go back to Windows right after the
copy.
- *Waiting time.* Up to 255 packets may always wait, as today. More only while the measured rate empties the queue within
  20 ms and the radio keeps reporting. In the host simulation nothing changes up to 150 Mbit/s; at 300 Mbit/s about 500
  packets wait for 20 ms instead of 10. If the rate drops suddenly, what is already queued waits longer than it would today.
- *Lifetime of the copy.* The buffer belongs to the device, not to the packet. A slot is reused only after its TX_STATUS. The
  buffer is freed at release only, after interrupts, DPCs and posting have stopped and the chip is reset or its DMA is off.
  After a sleep or a firmware trap the firmware is loaded again before the slots are handed out anew.
- *EAPOL* frames keep the old order, because the key installation waits for them.
- *Ring deletes* do not leak: after 10 and 11 deletes all 512 slots were back (EXP2728, EXP2771, EXP2773).

**`TxBellBatch` 32.** One doorbell per 32 packets, as brcmfmac does. Each pass ends with a doorbell for the rest, so the last packet
of a burst never waits for the next one. EAPOL rings at once.

`tests/test_wifi_bt_tx_depth_0177.py` (branch `wifi/tx-depth-0175`) searches every order of events for a sender that is never woken and finds none; the same
search finds the fault in two weaker versions. `TxRescues` counts if a wake-up was ever missed on hardware.

Receipts: `LinkRateTxMbps`, `LinkRateRxMbps`, `TxInFlightMax`, `TxWaitAvgUs`, `TxWaitMaxUs`, `TxEarlyReturned`, `TxWakes`, `TxRescues`,
`LiveTxBells`, `RxFreeMin`, `RxPostedMin`, `RxStarved`.

0.1.75.0 was an earlier form of this package, with the switches on by default. It was withdrawn and never installed.
