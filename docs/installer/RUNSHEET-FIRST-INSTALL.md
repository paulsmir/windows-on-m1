# Run sheet: first real check of the J313 Windows installer

Status: preregistered 2026-11-17, nothing run. Bundle source: this branch
(`python3 tools/installer/j313_installer.py --execute bundle --out <dir>`, pins in
`tools/installer/artifacts.json`, bench standard of 2026-11-15). Each run gets its own entry
in `investigation/EXPERIMENTS.md`, written before and after the run (AGENTS.md); the IDs
below are placeholders (INST-R0 …).

## Where to run it

- **Target machine.** Use a J313 whose data is backed up (Time Machine) and which may lose
  its free space to Windows. **Not the bench J313.** The bench already has an Asahi entry and
  Windows volumes; `preflight` and `install` refuse there by design, and its disk is the
  development guest. Only INST-R0 (read-only) may run on the bench's macOS, and only in a
  slot the bench owner frees.
- **Equipment.** A USB stick of 16 GB or more (it will be erased), a USB-C hub with a USB
  keyboard (WinPE has no internal-keyboard driver), mains power, and the internet.
- **macOS.** 13.5 or newer. The Asahi bootstrap refuses an older curl, and stub firmware 13.5
  must be offered (H13).
- **Operator.** Needed for every power-button step and for the Asahi and 1TR prompts.

Recovery that works at every point, in this order:

1. Hold the power button, choose Macintosh HD in Startup Options. macOS is never modified.
2. `sh j313-install.sh uninstall` prints the removal steps for the WINDOWS and WINESP
   partitions, the stub and the ESP.
3. Before INST-R2, nothing on the internal disk has been written.

## INST-R0: read-only checks on macOS (0 boots; H1 part, H8, H10)

- **Hypothesis:** the shell installer reads a real J313 layout and Microsoft's live
  download flow without writing anything.
- **Single variable:** none (read-only).
- **Commands** (as the normal user, from the unpacked bundle):
  - `sh j313-install.sh plan`
  - `sh j313-install.sh preflight`
  - `sh j313-install.sh windows-iso --language ru --links-only --accept-microsoft-terms`
- **Expected:**
  - `plan`: `bundle verified (N files)`.
  - `preflight`: J313 confirmed and the partition table printed. On the bench this ends in
    the expected refusal "already exists". On a fresh Mac it ends in "exactly one Asahi
    ESP".
  - Links probe: `H10 PASS`, with an Arm64 ISO file name and Microsoft's hash for Russian.
- **Failure:**
  - The partition table differs from `diskutil list`: a parser defect (H1). Fix it offline.
  - `H10 FAIL`: the installer will use the browser fallback. Record the error key.
- **Evidence:** the terminal transcript, plus `diskutil list` and `diskutil info -plist` for
  each partition (for the regression fixture).

## INST-R1: Windows ISO and USB stick (0 boots; H8, H9/H10 live, media)

- **Hypothesis:** the scripted download returns an ISO whose SHA-256 equals Microsoft's
  published value, and the stick carries a verified payload.
- **Single variable:** `--execute` for `windows-iso` and `media` only.
- **Commands:**
  - `sh j313-install.sh --execute windows-iso --language ru` (type `ACCEPT`)
  - `sh j313-install.sh --execute --confirm ERASE-USB-diskN media --usb diskN --install-id <12 hex> --iso ~/Downloads/<iso>`
- **Expected:**
  - `verified <iso>`.
  - The edition index of "Windows 11 Pro" is resolved.
  - The payload on the USB is re-verified, then the stick is ejected.
- **Failure:**
  - A hash mismatch: the installer refuses. Keep the file, do not reuse it.
  - The edition is not found: list them with `sh j313-install.sh editions --wim /Volumes/J313ISO/sources/install.wim`.
- **Recovery:** none needed. Only the stick is written.

## INST-R2: Asahi installer with our OS entry (1 shutdown; H11, H12, H13)

- **Hypothesis:** the official Asahi installer accepts our local `installer_data.json` and
  package. It creates the stub, an ESP with our `boot.bin`, and FAT32 WINESP and WINDOWS
  volumes with the `INSTALL_ID` marker. It sets the new volume as the default and shuts down.
- **Single variable:** our OS entry (the official installer is otherwise unchanged).
- **Command:** `sh j313-install.sh --execute --confirm RUN-ASAHI install --language ru --usb diskN`.
  The ISO and USB from INST-R1 can be reused by running `asahi-package` and then the A2 step;
  for the first check, run `install` in full.
- **In the Asahi prompts:**
  1. Resize macOS (note the size).
  2. Choose "Install an OS into free space".
  3. Choose "Windows 11 for MacBook Air M1 (windows-on-m1 project)".
  4. Give the size: 64 GB or more.
  5. Keep the OS name "Windows".
  6. Enter the password.
- **Expected:**
  - Asahi prints "Using macOS 13.5 for OS firmware".
  - Its "Adding partition" lines show EFI, WINESP and WINDOWS.
  - "Installation successful", then a shutdown.
- **Optional inspection boot** (+1 boot, recommended for the first run): Startup Options →
  Macintosh HD. Read-only, run:
  - `diskutil list`: EFI - Windo…, WINESP - Wi…, WINDOWS - W…;
  - `cat "/Volumes/WINDOWS - W"*/J313-TARGET.txt`: shows the INSTALL_ID;
  - `shasum -a 256 /Volumes/EFI*/m1n1/boot.bin`: equals the bundle's boot.bin.
- **Failure:**
  - "firmware too old" (H13): update macOS first. Nothing has been written yet.
  - An exception in the package or partition step: H11/H12 defect. Asahi's log is in
    `~/j313-windows/asahi/installer/`.
- **Recovery:** if the partitions exist but something failed, remove them with Disk Utility
  or `diskutil eraseVolume free none …`, then delete the stub container. macOS is untouched.

## INST-R3: 1TR Finish Installation, our image, WinPE deploy (2 boots; H14, H3, H4, H5 part)

- **Hypothesis:** after `step2.sh`, the Mac boots stage 1, which chainloads our `boot.bin`.
  That boots Mu, Mu boots the USB stick first, the `windowsPE` RunSynchronous starts
  `deploy.cmd`, and the deploy finishes and powers off.
- **Single variable:** none new (the first boot of our image on this machine).
- **Operator:**
  1. Leave the stick and the hub with a USB keyboard plugged in.
  2. Hold the power button and choose "Windows".
  3. In 1TR, complete "Finish Installation" with the macOS password.
  4. The Mac reboots. Wait for the power-off: Windows Setup's UI must not appear first.
- **Expected:**
  - The `deploy.log` on the stick (read it later on macOS) ends in `J313 deploy DONE`.
  - `DONE.txt` exists.
  - The BCD enumeration shows `testsigning Yes`.
- **Failure points:**
  - No picture or a reset loop after 1TR: our image does not start on this machine (H3).
    Recovery: Startup Options → macOS. On this path the stock Asahi stage 2 was never on the
    ESP, so `restore-esp` has nothing to restore. Remove the entry with the `uninstall` steps.
    To test another image, copy it to `<ESP>/m1n1/boot.bin` from macOS.
  - Setup UI appears: RunSynchronous did not run (H4). Do not click Install. Power off and
    record what is on screen.
  - `deploy.log` shows `FAILED`: the line before it names the step. Fix it, delete
    `DONE.txt`, rerun.

## INST-R4: first Windows boot, OOBE, first-boot drivers (1–2 boots; H6, H5)

- **Hypothesis:** with the stick removed, Mu boots the internal `\EFI\BOOT\BOOTAA64.EFI`, and
  Windows Setup completes. `SetupComplete.cmd` then runs `firstboot.ps1`, which:
  - installs AppleInput with publication values 0/1/1;
  - installs AppleAns 0.4.8.9 with `BounceEnable=1`;
  - copies AppleAgx and AppleKbdBacklight without staging them.
- **Operator:** remove the stick, power on, complete OOBE with the USB keyboard (local
  account; `ms-cxh:localonly` if needed).
- **Expected:**
  - `C:\ProgramData\J313\firstboot-receipt.json` shows `Result FIRSTBOOT_OK`, with steps
    payload / appleinput / appleans / appleagx / applekbdbacklight.
  - `pnputil /enum-drivers` lists AppleInput and AppleAns, and no AppleAgx.
  - The built-in keyboard and trackpad work after the next restart.
  - `Services\AppleAns\Parameters\Device\BounceEnable` is 1.
  - The `AnsStartOverrideGuard` task exists.
- **Failure:**
  - `FIRSTBOOT_FAILED`: the receipt names the error. Re-run `firstboot.ps1` elevated after
    the fix.
  - A 0x7B or reset on the restart after first boot: AppleAns boot-start on the bridge
    image. Clear `StartOverride` (see the memory note startoverride-0x7b) via the guard, or
    boot WinPE from the stick and repair offline.

## INST-R5: working profile (only once its image exists; about 3 boots)

Precondition: `boot_working_profile` is `available`, with the cold-boot verdict of the m1n1
standalone line, and INST-R4 has passed.

- **Hypothesis:** the installed Windows boots the working-profile image on native AppleAns
  (the dual-boot guard keeps both boot-start drivers usable). `working-profile.ps1` installs
  the backlight and stages and arms the GPU. After one reboot, APPL0002 is at Code 0 and
  DWM runs on AppleAgx.
- **Single variable:** the ESP image (install vehicle → working profile).
- **Steps:**
  1. In macOS:
     `sh j313-install.sh --execute --confirm WRITE-ESP-<esp> stage-esp --profile working-profile --esp <esp>`.
  2. Boot Windows, then run `powershell -ExecutionPolicy Bypass -File C:\ProgramData\J313\firstboot\working-profile.ps1`
     elevated.
  3. Reboot.
- **Expected:**
  - `KBDBACKLIGHT_INSTALLED`, then `GPU_STAGED_AND_ARMED_FOR_NEXT_BOOT oemNN.inf`.
  - After the reboot: APPL0002 problem 0, and `Wom1*` receipts absent (no switches set).
- **Failure:**
  - 0x7B: StartOverride; see the memory note startoverride-0x7b.
  - A GPU bugcheck: the arm is one-shot, so the next boot comes up without the GPU.
    Collect the dump, then `pnputil /delete-driver <oem> /uninstall`.
- **Recovery:** from macOS, restore the previous image:
  `sh j313-install.sh --execute --confirm RESTORE-ESP-<esp> restore-esp --esp <esp>`.

## Not in this sheet

Building and qualifying the working-profile image itself (DESIGN.md section 3, H7) belongs to
the m1n1 standalone line. Until it exists, the GPU and the keyboard backlight can only be
checked on the bench through the assisted launcher.

Estimated total: INST-R0 0 boots, INST-R1 0, INST-R2 1 shutdown (+1 optional inspection
boot), INST-R3 2, INST-R4 1–2. That is about 5 operator power-button actions and roughly
2–3 hours, mostly the ISO download and the Windows apply.
