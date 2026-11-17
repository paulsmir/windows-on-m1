# PWR2 — shutdown/restart/power-off, power button + lid, RTC, sleep (design)

Status: design only (2026-11-17 night). Continues `PWR1_DESIGN.md`. No code in this note
changes m1n1, Mu or SMC state. Every SMC / PMU write named here is listed in §5 and waits for
the user's explicit yes.

## Sources inspected (in addition to PWR1)

| Layer | Source | Established |
|---|---|---|
| m1n1 bench `54c329a4` (6a9c2435) | `src/hv_psci.c` `hv_psci_reset_system`, `hv_psci_turn_off_system`, function-id dispatch; `src/hv_exc.c` proxy exit paths; `src/wdt.c` `wdt_reboot`; `src/utils.c` `flush_and_reboot`; `src/smc.c` (C SMC client: init/write_u32/shutdown); no SPMI client in `src/`; proxyclient `m1n1/hw/spmi.py`, `m1n1/hw/pmu.py` (SPMI read/write, primary PMU lookup) | SYSTEM_OFF and SYSTEM_RESET both = bounded console flush + watchdog reset; SYSTEM_SUSPEND not advertised; HV prints `HV BUGCHECK` from KiBugCheckData at every PSCI reset |
| Mu MUCPC001 | `AppleSiliconPkg.dsc.inc:353-355,504-505,619` (`ArmPsciResetSystemLib` for both DXE and runtime ResetSystem; `VirtualRealTimeClockLib`); FADT flags | every Windows reset/shutdown path (HAL PSCI or EFI ResetSystem) ends in PSCI → m1n1; RTC = uptime-based virtual clock; FADT `PWR_BUTTON` flag = "power button is a control-method device", but no `PNP0C0C` exists |
| Asahi | `macsmc-reboot.c` (MBSE offw/off1, rest/phra; PMU boot_stage, shutdown_flag, error counters), `macsmc-input.c` (button/lid events, MSLD/bHLD initial state, wakeup mode), `rtc-macsmc.c` (CLKM + PMU rtc_offset), `cpuidle-apple.c`, `t8103.dtsi` nub_spmi PMU cells | §1–§4 below |
| WDK | `poclass.h` (`GUID_DEVICE_SYS_BUTTON`, `GUID_DEVICE_LID`, `IOCTL_GET_SYS_BUTTON_CAPS/EVENT`, `SYS_BUTTON_*`) | Windows-side button/lid interface used by the power manager |
| Project memory | bench m1n1 RST-2ABC: a crash reset self-returns to the proxy in ≈ 17 s; macOS restart → m1n1 proxy; booting INTO macOS needs the operator | the Mac's default boot object is our m1n1 step: any reboot or power-on lands at `Running proxy` |

## 1. Shutdown, restart, power-off

### 1.1 Today (bench m1n1 6a9c2435 + MUCPC001)

| Windows action | Path | What the Mac does | Bench effect |
|---|---|---|---|
| Restart | HAL → PSCI `SYSTEM_RESET` → m1n1 flush (bounded) → watchdog | full SoC reset → iBoot → m1n1 → `Running proxy` (≈ 17 s) | the normal bench return path; `HV BUGCHECK code=0` on a clean restart |
| Shut down | HAL → PSCI `SYSTEM_OFF` → identical to restart | **reboots** to the proxy; screen and SoC stay on | indistinguishable from a restart in the host log; battery drains |
| Bugcheck | Windows reboot after dump | same as restart | `HV BUGCHECK` code ≠ 0 |
| Power key held ≈ 10 s | SMC firmware forced off | Mac off; power key boots it again → proxy | operator only |

Device ordering is Windows' job (each line's D3/S5 callbacks; the AppleAns SHN ordering is the
critical one and is fixed). AppleSmc sends no SMC message at D0Exit/shutdown/restart (live attach; RUNSHEETS rev. 2).

### 1.2 Contract options for `SYSTEM_OFF` (owner: m1n1)

| Mode | m1n1 behaviour | Mac afterwards | Bench return | Needs |
|---|---|---|---|---|
| `reboot` (today, default) | watchdog reset | on, at proxy | automatic, ≈ 17 s | nothing |
| `hold` | rendezvous all guest CPUs, print `HV POWEROFF` (+ BUGCHECK line), return to the proxy loop **without** reset | on, at proxy, HV still resident | automatic, immediate, and the host can tell shutdown from restart | small m1n1 change, no SMC/PMU access; recommended bench default |
| `off` (production) | rendezvous → SMC session (m1n1 `smc.c`) → `MBSE=offw` → PMU `boot_stage=0` → PMU `shutdown_flag=1` → `MBSE=off1` → wait 1 s → if still alive: PMU `shutdown_flag=0`, `boot_stage` restored, watchdog reset (= `reboot`) | **off**; power key → iBoot → our m1n1 → proxy | needs a human (power key) | SMC writes + PMU NVMEM writes (USER DECISION W2); a C SPMI client in m1n1 (none today; proxyclient `spmi.py` shows the protocol) |

Rules for `off`:
- The only persistent write is the PMU `shutdown_flag`; it is written immediately before `off1`
  and cleared again on the fall-back path, so a failed power-off can never leave the Mac set to
  "reboot into off".
- The guest is stopped (all CPUs in EL2) before m1n1 touches the SMC; m1n1 then talks to endpoint
  0x20 live if PWR-R1 shows it answers without a handshake, otherwise with its `smc.c` wake (the
  dcp.c desktop precedent) — the machine is powering off, so no later session is affected.
- Restart stays on the watchdog (proven, prints BUGCHECK). Asahi's `MBSE=phra` restart is not
  needed; PWR-R1 records PMU `error_counts` before and after a watchdog restart to check that a
  watchdog reset is not counted as a panic (if it is, restart moves to `rest/phra`, also W2).
- Selection is a launch-profile value (`power_off_mode`), recorded in the launch receipt;
  production image `off`, bench profile `hold`.

## 2. Power button and lid

### 2.1 Hardware contract (Asahi `macsmc-input.c`)
- Events (need `NTAP=1`): `0x7201 BB SS` button (0x01 power, 0x06 Touch ID/power; 0xfe held
  short; 0x00 held long ≈ 4 s before SMC force-off), `0x7203 LL ..` lid (LL ≠ 0 closed).
- State keys (reads): `MSLD` u8 lid closed, `bHLD` u32 bit0 power key down.
- Firmware keeps: the ≈ 10 s hardware force-off, lid-close display handling inside the panel/DCP
  are not involved (the lid sensor is read by the SMC).

### 2.2 Staged implementation (owner: AppleSmc, Windows)
| Stage | Source | Windows interface | Write? |
|---|---|---|---|
| B1 polled | `MSLD`, `bHLD` read on the existing 100 ms tick; edge detection in `smc_events` (`smc_lid_event`, `smc_power_button_event`, host-tested) | lid: `GUID_DEVICE_LID` + `IOCTL_GET_SYS_BUTTON_CAPS/EVENT` (`SYS_BUTTON_LID`, `LID_OPEN/CLOSED/CHANGED`); power key: VHF HID "System Control" collection (Generic Desktop 0x80, usage 0x81 System Power Down) like the Windows button array, or `GUID_DEVICE_SYS_BUTTON` (`SYS_BUTTON_POWER`) | none |
| B2 events | `NTAP=1` at start, `NTAP=0` at quiesce (Asahi); notifications decoded by `smc_event_decode`; no polling | same | NTAP (W1) |
| B3 wake | mailbox recv-not-empty IRQ (AIC 403 → GSIV 962, reserved) as a wake-capable interrupt; `SYS_BUTTON_WAKE` while the system is in low-power idle (Asahi `wakeup_mode`) | same + interrupt `_CRS` | NTAP |

B1 limits: a press shorter than the 100 ms tick can be missed; no wake from idle; ≈ 0.2 % CPU for
two SMC reads per tick. It exists so lid/power key work without any SMC write.

Which Windows interface the power manager accepts for a non-ACPI lid on a Modern-Standby-capable
system is a HYPOTHESIS until the MS Learn button/lid pages are read (DOWNLOADS WANTED) and B1 is
tested. ACPI alternative (fallback): `PNP0C0D`/`PNP0C0C` in the DSDT with `_LID` reading a
SystemMemory field that m1n1 maintains and Notify from a GED on a synthetic GSIV — rejected as the
first choice because it puts SMC polling into EL2 (PWR1 §2).

### 2.3 The NTAP decision (W1), written up
- What: one SMC key write `NTAP=1` (flag) when AppleSmc starts, `NTAP=0` when it quiesces.
- Effect: the SMC sends notifications (button, lid, charger/port/connector change, critical
  battery) on endpoint 0x20 instead of only answering requests.
- Precedent: Asahi does exactly this on every boot (`apple_smc_probe`), macOS's AppleSMC is the
  normal recipient.
- Risk: notifications arriving with nobody draining the mailbox (driver crashed or unloaded
  without quiesce) could fill the I2A FIFO; the SMC's behaviour then is unknown. Mitigation: the
  100 ms tick drains; device removal writes `NTAP=0`; PWR-R1 records the initial NTAP
  value (if iBoot leaves it 1, notifications already flow today and B2 costs no new state).
- Not affected: charging, power rails, thermal policy.
- Recommendation: YES after PWR-R2/R3 pass.

## 3. RTC read path

- Hardware (Asahi `rtc-macsmc.c`): `CLKM` (SMC, 6 bytes, 2^15 Hz counter) + PMU NVMEM
  `rtc_offset` (SPMI, `0xd100`, 6 bytes); unix seconds = `sign_extend48(CLKM + offset) >> 15`.
  `tools/smc_census.py rtc_seconds` implements it (selftest), PWR-R1 compares it with host time.
- Owner: **m1n1 before the guest**, not Mu and not the Windows driver.
  - Windows takes the RTC from UEFI `GetTime` (HW-reduced ARM64; no CMOS); a driver cannot set the
    boot-time clock.
  - Mu reading the SMC itself would need an RTKit client and an SPMI driver in DXE and would have
    to hand the SMC over cleanly at EBS — duplicating what m1n1 already has (`smc.c`).
  - m1n1 already owns pre-guest hardware state and passes data to Mu through the launch
    descriptor (`tools/j313_launch_descriptor.py`, `guest_layout.py`).
- Path: m1n1 (assisted: proxyclient before chainload; standalone: C `smc.c` + a small SPMI read)
  reads CLKM and `rtc_offset`, leaves the SMC as found, and passes `{rtc_unix_s, cntpct_at_read}` to Mu.
  Mu `VirtualRealTimeClockLib` returns `rtc_unix_s + (CNTPCT − cntpct_at_read)/CNTFRQ` instead of
  uptime. Read-only end to end.
- Windows `SetTime` (NTP): stays `EFI_UNSUPPORTED`; Windows keeps its own correction. A real
  `SetTime` writes PMU `rtc_offset` (W4).
- Open point: CLKM is 6 bytes, so it cannot come back in a reply; reading it needs the shared
  buffer, i.e. an SMC `INITIALIZE` on endpoint 0x20 (not an RTKit management message, but a
  session-level request whose effect on an iBoot-left session is unverified). Decision R-INIT after
  PWR-R1; until then the RTC path stays design only.
- Wake alarms (`ACPI000E`, SMC wake timer): not before sleep exists (§4); W4.

## 4. Sleep — staged design (no code)

| Stage | What it is | Achievable now? | Why / what is missing | Owner |
|---|---|---|---|---|
| S-a display-off idle | monitor off after the idle timeout, devices in their own runtime idle, CPUs in WFI (trapped by m1n1) | **yes** (kbd-backlight line saw display-off → dark, EXP2494) | nothing; this is what "sleep" effectively is today | Windows + each line |
| S-b CPU deep idle | idle CPUs enter Apple deep WFI (`CYC_OVRD[25:24]=3` + WFI, Asahi cpuidle state 1, ≈ 10 µs exit, 10 ms residency); `_LPI` returned to Windows | **not yet**: m1n1 `CPU_SUSPEND` implements standby only (power-down states commented out), `_LPI` methods are commented out in the DSDT | m1n1: power-down `CPU_SUSPEND` with state save/restore, vGIC timer and IPI forwarding across power-down; Mu: return `PLPI`/`CLPI` with real latencies and PSCI state ids; measured with SMC `PSTR` | m1n1 + Mu |
| S-c Modern Standby (S0 low-power idle) | Windows "sleep" = S0 with every device in D3/idle, network-connected or not; lid close / power key enter and leave it | **partially**: FADT advertises it; `powercfg /a` unknown (PWR-R2 records it) | needs: S-b; every driver line's D3 + wake path; wake sources = SMC events (B3, needs NTAP) and USB/keyboard interrupts as wake-capable; a PEP is optional for a first version (devices manage their own D-states) | all lines + AppleSmc |
| S-d hibernate (S4) | memory image to disk, power off, resume from disk at power-on | **after W2**: needs real power-off (§1.2 `off`) and a boot chain that resumes `hiberfil.sys` (Mu → bootmgr normal path; the ANS native SSD driver must work in the resume path) | user decision W2; boot-policy not touched | m1n1 + Mu + Windows |
| S-e suspend-to-RAM (DRAM self-refresh, SoC off) | the macOS "sleep" | **not achievable** | Apple's sleep sequence (AOP, PMU, DCP, SEP, DRAM controller) is not public and not implemented by Asahi either (Asahi stops at s2idle = S-b/S-c); ARM64 Windows has no S3 under HW-reduced ACPI, and m1n1 has no `SYSTEM_SUSPEND` | — |

Order: S-b (m1n1 + Mu, measurable with `PSTR` receipts) → S-c with lid/power key (needs B2/B3,
i.e. W1) → S-d (needs W2). S-e is out of scope.

## 5. SMC / PMU writes that wait for the user's explicit yes

| ID | Write | Layer | Purpose |
|---|---|---|---|
| W1 | SMC `NTAP=1` / `NTAP=0` | AppleSmc | events: lid, power key, charger, critical battery (B2/B3) |
| W2 | SMC `MBSE=offw/off1`; PMU `boot_stage`, `shutdown_flag` (SPMI NVMEM); optionally `MBSE=rest/phra` | m1n1 | real power-off (`off` mode), hibernate prerequisite |
| W3 | SMC `CHWA` (80 % limit) or `CHLS` | AppleSmc | charge limit |
| W4 | PMU `rtc_offset` (SPMI NVMEM); SMC wake-alarm keys | m1n1 / AppleSmc | RTC set, wake alarms |
| W5 | SMC `CHTE`/`CH0C`/`CH0I`/`CH0K`/`CH0B` (Asahi resets them at probe) | — | not planned: optimised-charging state stays as macOS left it |
| W6 | SMC GPIO keys (`gP..`, e.g. Wi-Fi `pwren` = GPIO 13) | m1n1 (Wi-Fi line) / AppleSmc later | rail control for D3cold — owned by the Wi-Fi line's decision |

## PORTABILITY
- PSCI power-off modes and the PMU cell addresses come from the device tree / ADT
  (`nub-spmi` primary PMU node, Asahi `nvmem-layout`) per machine table, never hard-coded in logic;
  M2+ PMUs (`pmu,d2422`, `pmu,d2449`) use the same SPMI NVMEM scheme with different cell offsets.
- `MSLD`/`bHLD` presence decides lid/power-key support (desktops: power key only, no lid), as in
  Asahi `macsmc_input_probe`.
- Deep-idle register (`CYC_OVRD`) is per CPU core type in m1n1's chicken tables.
