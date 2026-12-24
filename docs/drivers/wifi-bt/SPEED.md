# Wi-Fi speed: where 200 Mbit/s comes from

State 2026-12-24. Package 0.1.75.0 is built and has not run on hardware.

## Short answer

The flat 200 Mbit/s is mostly the measuring path. The other end of every test, the Mac, is itself on Wi-Fi on the same channel.
Each packet crosses the air twice and both links share the air time. Two links of 648 and 816 Mbit/s in series can carry 361
Mbit/s at most; 196 to 214 Mbit/s (EXP3163) is 54 to 59 % of that, a normal share for TCP. A control run between two machines
without our driver, over the same access point, gave 37 to 59 % of its own limit.

This is a calculation plus a control, not yet a direct measurement. The direct one is a test with one end on a cable.

## What the link is

| Item | Value | Source |
|---|---|---|
| Mode | 802.11ax, 80 MHz, 2 streams | rates 648.5 / 720.6 / 864.7 Mbit/s exist only there |
| Channel | 100, centre 106 | receipt `WlanJoinChanspec` |
| Highest rate | 1201 Mbit/s | 80 MHz, 2 streams, MCS 11 |
| 160 MHz | offered by the access point, not by this firmware | its channel list ends at 80 MHz (EXP2564) |
| Signal in EXP3163 | -65 dBm | receipt `WlanLinkQRssi` |

Estimate for the guest's radio alone: 390 to 450 Mbit/s at that signal, 700 to 800 near the access point.

## What the driver spends at 200 Mbit/s

About 17,000 packets a second.

| Item | Cost | A limit at 200? |
|---|---|---|
| BAR trap per doorbell | 1.1 us per write, about 18 ms per second | no |
| Ring indices | in host memory, no BAR access | no |
| One copy per packet each way | 25 MB/s | no |
| Transmit depth | **255 packets**, see below | no, but it is a limit at higher rates |
| Receive buffers posted | 575 of 640 | not proven; receipts added |
| Power save, beamforming, mpc | same settings as brcmfmac | no |

0.1.73.0 (write-combining BARs) brings no speed by itself: the trap stays until the direct window is used.

## Two real limits in the transmit path, both changed in 0.1.75.0

**Depth.** The Windows packet ring has 256 entries, so 255 packets can be in flight. The driver kept each one until the firmware
reported it sent. EXP2559 shows that edge: with the queue stopped, exactly 255 of the 512 own buffers were in use. One 802.11ax
aggregate can hold 256 packets, so there was never a second one ready. The driver copies each frame into its own buffer
anyway, so the packet now goes back to Windows right after the copy, and the depth is that of our own pool and ring (511).
EAPOL frames keep the old order, because the key installation waits for them. Switch: `TxEarlyDone`.

**Doorbells.** The driver rang once per packet. brcmfmac rings once per batch. Now: after 32 packets and at the end of each
pass, EAPOL at once. Switch: `TxBellBatch`.

The risk of the first change is a sender that stops on a full pool and is never woken.
`tests/test_wifi_bt_tx_depth_0175.py` searches every order of events and finds none; the same search does find the fault in two
weaker versions, one of them my first. A check once a second backs this up, and `TxRescues` counts if it was ever needed.
Deeper queues do not leak on a ring delete: after 10 and 11 deletes all 512 buffers were back (EXP2728, EXP2771, EXP2773).

## Receipts

`LinkRateTxMbps`, `LinkRateRxMbps`, `TxInFlightMax`, `TxEarlyReturned`, `TxWakes`, `TxRescues`, `LiveTxBells`, `RxFreeMin`, `RxPostedMin`,
`RxStarved`.
