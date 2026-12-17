# PWR6 — shutdown/restart: what PSCI SYSTEM_OFF does today vs a real power-off (USER DECISION)

Status: decision paper (2026-11-17). The full mechanism is in PWR2 §1. Nothing is
implemented and no SMC/PMU write is designed to happen automatically.

## Sources inspected

m1n1 bench 6a9c2435 `hv_psci.c` (`SYSTEM_OFF`/`SYSTEM_RESET` handling, the PSCI capability
set), m1n1 `smc.c` and `dcp.c` (desktop SMC use), proxyclient `spmi.py` / PMU NVMEM cells,
Asahi `macsmc-reboot.c` (`MBSE` values, PMU `boot_stage`/`shutdown_flag`), Asahi `macsmc.c`
(`apple_smc_enter_atomic`), Mu `ArmPsciResetSystemLib` (Windows `ResetSystem` → PSCI).

## 1. Today

| Windows action | Path | Result on the Mac |
|---|---|---|
| Restart | HAL → PSCI `SYSTEM_RESET` → m1n1 → watchdog | full SoC reset → iBoot → m1n1 → proxy (≈ 17 s). Clean; `HV BUGCHECK code=0` |
| Shut down | PSCI `SYSTEM_OFF` → m1n1 → **the same watchdog reset** | the Mac **does not turn off**: it reboots to the proxy, the screen and SoC stay powered and the battery drains |
| Power key held ≈ 10 s | SMC firmware | off (operator only) |

So "Shut down" in Windows is a restart in disguise. On the bench that is harmless, even
convenient. On a laptop in use it is a defect: closing the lid after "Shut down" leaves the
machine on.

## 2. What a real power-off requires (Asahi `macsmc-reboot.c` sequence, PWR2 §1.2 `off`)

1. Stop every guest CPU (in EL2), so that no Windows code runs while m1n1 owns the SMC.
2. SMC: `MBSE = offw` (power-off warning).
3. PMU NVMEM (SPMI): `boot_stage = 0`, then `shutdown_flag = 1`.
4. SMC: `MBSE = off1` → the SMC removes power.
5. Fallback if the Mac is still alive after 1 s: `shutdown_flag = 0`, restore `boot_stage`,
   then the watchdog reset (today's behaviour). A failed power-off never leaves the PMU set to
   "next boot = off".

Writes involved: 2 SMC key writes and 2–4 PMU NVMEM cell writes. These are W2 in the PWR2 §5
list. m1n1 has the SMC client (`smc.c`) but no C SPMI client today.

## 3. USER DECISIONS NEEDED

| ID | Question | Options | Recommendation | Consequence of "no" |
|---|---|---|---|---|
| D-OFF-BENCH | What should `SYSTEM_OFF` do on the bench? | `reboot` (today) / `hold` (m1n1 stops the guest, prints `HV POWEROFF`, stays at the proxy without a reset; no SMC/PMU access) | `hold`: an m1n1-only change. The host can then tell a shutdown from a restart, and the bench returns immediately. Needs the user's OK for an m1n1 change (allowed since 2026-11-06, still preregistered) | shutdown stays indistinguishable from restart; no harm |
| D-OFF-PROD (= W2) | May m1n1 really power the Mac off (SMC `MBSE` + PMU `shutdown_flag`/`boot_stage`)? | yes / no / later | **later**: after PWR-R1 (does the SMC answer without a handshake?) and R1-bis (does a watchdog restart increment PMU `error_counts`?). Then implement it, opt-in per launch profile (`power_off_mode=off`), with a written recovery: power key → iBoot → our m1n1 | Windows "Shut down" keeps rebooting to the proxy; hibernate (S4) stays impossible (PWR5 §4) |
| D-RESTART | Keep restart on the watchdog? | watchdog (today) / SMC `MBSE=rest` or `phra` (Asahi) | keep the watchdog unless R1-bis shows it counts as a panic. Only then move restart to `MBSE` (also W2) | — |

Whatever the answers, the following are firmware-owned and untouched: the ≈ 10 s force-off,
the SMC's emergency shutdown on critical cell voltage, and the boot policy, NVRAM and SPI.

## 4. Smallest falsifiable checkpoints (when approved)

- `hold`: Windows "Shut down" → the host log shows `HV POWEROFF` + `BUGCHECK code=0`. No
  reset, the proxy answers immediately. Recovery: the normal launcher.
- `off`: Windows "Shut down" → the Mac's power LED/screen are off and `PSTR` cannot be read (no
  proxy). The power key boots iBoot → m1n1 → proxy. Recovery: power key. If that fails, the
  ≈ 10 s force-off followed by the power key.

## PORTABILITY

- `MBSE` values and the PMU cell offsets come from the ADT / per-machine table (PMU node
  `pmu,d2422`/`d2449`… on M2+, Asahi `nvmem-layout`), never literals in the shutdown logic.
- The mode is a launch-profile value, so desktops (no battery) and laptops share one
  implementation.
- The PSCI side is SoC-independent; only the SMC/PMU back end is per machine.
