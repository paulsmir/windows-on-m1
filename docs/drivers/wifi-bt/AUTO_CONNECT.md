# Why Wi-Fi stays disconnected after a restart while the cable is in

State 2026-12-25. **It is a Windows rule, not a defect of AppleBcmWlan.** With an active cable Windows starts no automatic Wi-Fi
connection. Without the cable it connects by itself within seconds.

## The setting

- Name: "Minimize the number of simultaneous connections to the Internet or a Windows Domain"
  (Computer Configuration > Administrative Templates > Network > Windows Connection Manager).
- Registry: `HKLM\SOFTWARE\Policies\Microsoft\Windows\WcmSvc\GroupPolicy`, `fMinimizeConnections`, DWORD.
- 0 allows both at once. 1 blocks a new **automatic** connection while a preferred one is active; cable comes before Wi-Fi.
  A connect by hand still works. 3 also forbids that.
- **Not set means 1.** Read with `WcmQueryProperty` on another Windows 11 machine (build 26300): value 1, not from a policy, no
  registry value. **The guest reads the same** (EXP3291, build 26200): value 1, not from a policy, no registry value.

It was **not** changed. Setting 0 is the owner's decision and is not needed for a machine without a cable.

## Evidence

| Cable | Seen | Runs |
|---|---|---|
| in | the driver was up and had scanned, no connect request came from Windows in 45 to 180 s | EXP2728 (3 starts), 2730, 2736, 2981, 3275 |
| in, with Internet | everything ready 83 s after an ordinary guest boot: one saved network set to automatic, country applied, 3 scans done. No connect request (`WlanConnectTasks` 0, `ConnectRefused` 0) | EXP3285 |
| in | still disconnected 60 to 79 s after the device start, then the script's connect worked | 17 boots from EXP2856 to EXP3272 |
| out | connected by itself 3 s after a driver reload | EXP2560 |
| **pulled** | silent since a driver reload 3 minutes earlier, connected by itself 3 s after the plug came out | EXP2562 |
| back in | Windows disconnected Wi-Fi again (event 8003, reason 5) | EXP2560, EXP2562 |

"Wi-Fi Up" in the boot kits proves nothing here: each kit sends its own connect command.

**Our side, checked in the source of 0.1.76.0:** the link is reported as disconnected before the adapter starts, scan results are
delivered, an aborted scan is always completed, and no Windows command was refused (`WlanUnsupported` 0). The country was not the
cause: Windows never asked, so nothing was refused for it.

**One open exception:** in EXP3164 Windows reconnected after three device starts and one radio cycle with the cable in. In that session the owner had
connected by hand from the network list. Microsoft ranks networks "manually connected in the current user session" directly after
the cable, which would fit. Against it: before the silent minutes of EXP2562 the owner had also connected by hand, though Windows
had dropped that link itself after a stall. It is also possible that the cable had no Internet during EXP3164; nobody recorded it.

## What follows

- Nothing to fix in the driver, and no driver switch for it.
- With the cable in, a script that needs Wi-Fi must connect itself, as today.
- Auto-connect can only be tested with the cable out.

Sources: Microsoft Learn, "Understanding and configuring Windows Connection Manager", "Policy CSP - ADMX_WCM", `WcmQueryProperty`.
