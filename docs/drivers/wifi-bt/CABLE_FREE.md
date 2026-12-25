# Wi-Fi as the only control link: what is proven, what is missing

Written 2026-12-24 from the records, offline.

## Answer

**As a fallback: ready now.** The guest answers over Wi-Fi in every normal boot.
**As the only link: not yet.** One thing blocks it: each boot gets its MAC address from our Mac over the
**cable**. A boot that comes up without the cable has no Wi-Fi at all.

## What the records say

| Need | State | Evidence |
|---|---|---|
| Wi-Fi up in a normal boot | proven | since EXP3164: 85 of 85 bring-ups connected, 84 with SSH over Wi-Fi proven. The miss (EXP3215) was a missing Python module on our side |
| Time to connect | proven | MAC stage to connected: median 19 s, maximum 66 s |
| **Boot without the cable** | **blocked** | the MAC is staged over wired SSH and cleared before every ordered end. EXP3270: no wired SSH, so no Wi-Fi |
| Connect with nobody there | partly | the script's explicit connect always worked. Windows' own auto-connect is blocked by a Windows rule while the cable is in, and worked within 3 s with the cable out (EXP2560, EXP2562); see AUTO_CONNECT.md. Never tested from a cold boot with the cable out |
| Reconnect after a drop | partly | radio off/on: back in 17 s (EXP3164). Access point restart, long lease renewal: not tested |
| Address without the cable | proven | `guest_wifi_find.py`, 84 boots. The guest ignores ping; use TCP 22 |
| Cable pulled on a running guest | proven once | EXP2798: more than 8.5 minutes, every probe answered |
| Throughput, raw TCP | proven | 196-214 Mbit/s (EXP3163); 99-minute soak passed (EXP2778) |
| **SSH / SCP throughput** | **not measured** | the wire gives 29-33 MB/s (EXP3208). Estimate for Wi-Fi: at most 25 MB/s, so 270 MB in 11 s or more, 20 MB in about 1 s |
| Effect on a GPU run, radio idle | already in the numbers | all runs since about EXP3240 had Wi-Fi associated: 10-11 interrupts per 10 s |
| Effect on a GPU run, with traffic | not measured | avoid copies during a timed run, as with the wire |

The ledger line "Wi-Fi: not connected (driver scan returns 0 BSS)" in the bench template is out of date;
96 entries carry it, EXP3271 included. The logs of the same boots show Wi-Fi up.

## Closing the gap

Decided 2026-12-24: the address comes **from the platform**. Nothing is stored in the guest.

- m1n1 already hands the ADT to the guest. Mu publishes the address and the transmit calibration in ACPI
  (flag `J313_WIFI_MAC_ACPI`, image MUWLANMAC01, not built yet).
- AppleBcmWlan 0.1.74.0 reads both there. Without them it takes the staged values, as today.
- Source: branch `wifi/platform-mac-0174`, document `MU_D17_MAC.md`.

Then one test decides: a cold boot with the cable out, nobody touching the guest. Pass: SSH over Wi-Fi
within 3 minutes of the desktop, address found by `guest_wifi_find.py`. The launch gate "guest is up"
must also accept the Wi-Fi address; today it asks the wired one only (patch proposed to the bench line).

## The helper: `tools/wifi_bt/guestlink`

Drop-in `airssh` and `airscp` for the bench scripts. Wire first, Wi-Fi while the wire is silent, back to
the wire at the next look.

    export GUESTLINK_TOOLS=$T                       # where the real airssh / airscp are
    T=<repo>/tools/wifi_bt/guestlink                # G and CP stay as they are

- A link counts as alive only when the port sends an SSH greeting. An open but dead port is silent.
- The link is chosen **before** a command. A command is never repeated on the other link.
- Neither link answers: the wire, as today.
- An outer `alarm N; exec` still kills the transfer. Cost per call: about 70 ms.
- `guestlink.py status` prints `GUESTLINK wire=ok|silent|unknown wifi=ok|silent use=wire|wifi`.
- `GUESTLINK_LOG=<file>` writes a line per switch. No address, user or network name anywhere.
- `AGX_GUEST_VIA`, when set, wins. Scripts that restart the Wi-Fi device or the wired adapter must set it.

Limits:

- A copy that breaks in the middle returns an error; the kit decides whether to repeat it. EXP3271 kept an
  incomplete file, so compare the size after each copy.
- In a boot that never had the cable there is no Wi-Fi to fall back to (above).
- Host-tested with stubs. Not yet run against the guest.
