# H0: does Windows Hello accept a sensor package that Microsoft has not signed?

Status: written and built, **not run**. No host is chosen yet. Design: `S2_DESIGN.md` section 1.
Code: `drivers/biometric/h0-fake-sensor`.

The verdict rules in section 4 were fixed before any run. Do not change them after a result is seen.

## 1. What the package is

| Part | Does |
|---|---|
| `H0FakeSensor.dll` | user-mode driver with Microsoft's biometric interface, on a root device |
| `H0FakeEngine.dll` | engine adapter; compares a finger number with the number in the template |
| `h0ctl.exe` | installs, removes, lists, "touches" the sensor, tests it without Hello |

There is no fingerprint in it and no hardware behind it. Finger 1 is the enrolled one, finger 2 the
stranger. Sensor and storage adapters are Microsoft's own.

**It gives no security:** any administrator can touch it. Therefore:

- The driver and `h0ctl` refuse to run unless the firmware names a known virtual machine (Hyper-V,
  QEMU, VMware, Parallels, VirtualBox). J313 reports "Apple Inc." and is refused.
- It is signed by a certificate made for one build, whose key is deleted when the build ends. It is
  not one of the project's test certificates, because J313 trusts those.
- It claims neither "secure sensor" nor Enhanced Sign-in Security, and its INF does not ask for the
  Windows Hello signature.

## 2. The virtual machine

| Need | Value | Why |
|---|---|---|
| Processor | same as the host: ARM64 on an Apple silicon Mac, x64 on a PC | both packages exist; ARM64 is preferred, as J313 is ARM64 |
| Disk | 64 GB virtual, growing on demand | Microsoft's minimum. Real use is less; about 40 GB free on the host with installer and snapshots [A] |
| Memory, processors | 4 GB and 2 at least | Microsoft's minimum |
| Windows | 11 Pro, the same release as on J313, fully updated | Hello rules may change between releases; Home would do |
| Firmware | UEFI with Secure Boot that can be turned off | test signing cannot be set while Secure Boot is on |
| TPM | virtual TPM 2.0, on | Windows 11 requires it, and a normal PC has one |
| Account | local test account with a password; no Microsoft account | no personal data in the machine |
| Encryption | device encryption off | changing Secure Boot would ask for a recovery key |
| Screen | the machine's own console window | in a remote desktop or Hyper-V enhanced session the sensor may not be used |
| Snapshots | needed | each part starts from the clean one |

Prepare: install Windows and all updates, set the password, copy the package for the processor to
`C:\H0`, shut down, take snapshot **CLEAN**.

Not allowed: turning off driver signature enforcement at the boot menu, a kernel debugger, changed
Windows files, changed Hello or biometric policy, any patch of the signature check.

## 3. Steps

All commands run in an elevated PowerShell in `C:\H0`, after:

```powershell
Set-ExecutionPolicy -Scope Process Bypass
```

### Part T: test signing on

| Step | Action | Expect |
|---|---|---|
| T0 | Secure Boot off in the VM, `bcdedit /set testsigning on`, restart, `.\h0-collect.ps1 T0` | `StartOptions` contains `TESTSIGNING` |
| T1 | `.\h0-install.ps1` | device status OK, one unit named "H0 FAKE sensor" |
| T2 | `.\h0ctl.exe selftest`, window kept in front | `SELFTEST OK` |
| T3 | `.\h0-collect.ps1 T2` | logs saved |
| T4 | Settings, Accounts, Sign-in options: set a PIN, then add a fingerprint. Each time Settings asks for the finger: `.\h0ctl.exe touch 1` | enrolment finishes |
| T5 | `.\h0ctl.exe touch 2 20`, then Win+L, wait 40 s, touch nothing else. Three times | stays locked, 3 of 3 |
| T6 | `.\h0ctl.exe touch 1 20`, then Win+L, touch nothing else. Three times | unlocks, 3 of 3 |
| T7 | `.\h0-collect.ps1 T6` | `h0.txt` shows `identify finger=1 hr=0x00000000` at each unlock |
| T8 | record only: sign-in after a restart, with a start-up task (below) | noted, not part of the verdict |

T4 may need more touches than the six the engine asks for; Settings decides. At the lock screen press a
key first if the picture covers the sign-in options.

For T8, in elevated PowerShell, then restart and wait three minutes without touching anything:

```powershell
schtasks /create /tn H0Touch /ru SYSTEM /sc onstart /tr "C:\H0\h0ctl.exe touch 1 120"
```

### Part N: a normal Windows

The final driver must work on a Windows without test signing. Go back to **CLEAN**, turn Secure Boot
on, leave test signing off, and repeat all steps with the labels N0, N2 and N6. At N0 `SecureBoot`
must be `True` and `StartOptions` must not contain `TESTSIGNING`.

`h0-install.ps1` still makes this one machine trust our throwaway certificate. That is what an
installer of ours would have to do on a user's machine. Record it with the result.

Run part N whatever part T gives.

## 4. Verdict, fixed in advance

Each part gets its own verdict.

**PASS**, when all of these hold:

1. T1 and T2 as expected, so our own package works;
2. enrolment through Settings finished;
3. finger 1 unlocked the lock screen 3 of 3 times, and `h0.txt` has a match at each unlock;
4. finger 2 unlocked 0 of 3 times;
5. nothing from the "not allowed" list was done.

**FAIL**, when Windows itself refuses the package because of its signature:

1. the device starts (`h0.txt` has `start ok=1`), and
2. the adapter is not loaded, or Settings does not offer or refuses the fingerprint, and
3. a Windows log names the signature or trust of `H0FakeEngine.dll` as the reason, and
4. the same happens again from the clean snapshot.

**UNDECIDED**, in every other case. In particular:

- the self test fails without a signature reason: that is our defect, repair it and start again;
- the self test passes, but Settings offers no fingerprint and no log says why;
- Enhanced Sign-in Security or a policy is on and may be the reason;
- unlocks are fewer than 3 of 3;
- finger 2 unlocks: our defect.

An undecided result closes nothing and proves nothing. After two repair rounds without a decision, stop
and report it as undecided.

## 5. What each result means

| Part T | Part N | Meaning |
|---|---|---|
| FAIL | any but PASS | Touch ID is closed for good, and key storage with it |
| PASS | PASS | Hello does not stand in the way. **Not a permission for anything**: S2's sensor gate comes next |
| PASS | FAIL | Hello would accept our driver only in test-signing mode. The final driver would not run on a normal Windows; report that as the result |
| PASS | UNDECIDED | the question that matters for a normal Windows is still open |
| UNDECIDED | any | repair and repeat part T |
| FAIL | PASS | contradiction: something is wrong in the test, treat both as undecided |

Limits of the test:

- It shows what one Windows build does. Microsoft documents the check and may enforce it in any update.
- It covers the fingerprint package only. A driver for the SEP itself may need a kernel part, and a
  normal Windows has its own signing rule for that.
- It says nothing about the sensor, the SEP or macOS.

## 6. Clean up

`.\h0-remove.ps1` is there for a repair round. At the end **delete the virtual machine** with all its
snapshots. The saved results name the test account; keep them outside git and write only the verdict
and the relevant log lines, without account names, into the ledger.

## 7. Build

`scripts/build.ps1 -Arch arm64|x64 -Out <new folder>` on the builder. Both builds have warnings as
errors. The build also:

- runs the engine against a storage adapter in memory (x64 only; the ARM64 one is built, not run);
- checks the exports and the processor type, verifies the INF and the catalogue;
- deletes the signing key and stops if it is still there.

`python3 -m unittest tests.test_h0_fake_sensor` covers the portable logic on the Mac.

**Not tested so far:** the sensor driver has never been loaded, and Microsoft's sensor and storage
adapters have never met our package. T1 and T2 are the first test of both.
