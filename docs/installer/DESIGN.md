# J313 Windows installer run from macOS: design

Status: implemented offline (`tools/installer/`), **never run on hardware**. Every
destructive step is a dry run unless `--execute --confirm <TOKEN>` is given. Nothing in
this document has a hardware verdict. The dry-run transcript is in
[`dry-run-example.txt`](dry-run-example.txt).

## 1. Sources inspected

Repository (this branch, based on `main` 6c6567321):

- `documentation/INSTALL.md`: the validated manual procedure. The official Asahi installer
  creates a "UEFI environment only" boot entry. 1TR "Finish Installation" sets the boot
  policy. `scripts/install-esp.sh` replaces stage 2 (`<ESP>/m1n1/boot.bin`). Windows media
  goes on an exFAT USB stick. WinPE `diskpart` creates the partitions; DISM, bcdboot and
  the `EFI\BOOT\BOOTAA64.EFI` fallback do the rest. OOBE uses `ms-cxh:localonly`.
- `documentation/RUN.md`, `LIMITATIONS.md`, `DEVELOPMENT_HISTORY.md`,
  `PLATFORM_STABILITY.md`, `STABLE_8CORE_INPUT.md`: standalone and assisted launch
  contracts and their validation status.
- `scripts/install-esp.sh`, `scripts/build-standalone.sh`, `standalone_image.py`,
  `bootstrap_image.py`, `tools/pack_boot.py`, `tools/artifact_manifest.py`,
  `launch_profile.py`: the standalone image format. Manifest flags carry only the
  display and debug fields.
- `run_uefi.py` and `m1n1_windows/proxyclient/m1n1/hv/__init__.py`, as used by the bench
  (`.local/m1n1-wt-ans-direct-slc`, m1n1 06616be7). The working profile's guest
  configuration lives here, in host Python: `--storage-mode ANS_NATIVE --ans-direct`,
  `--guest-ram-profile expanded`, `--low-mem`, plus the environment variables
  `WOM1_CPPC`, `WOM1_ANS_CONTRACT`, `WOM1_DRAMCFG_FOLLOW_PSTATE`,
  `WOM1_AGX_G2_POWER_BROKER`, `WOM1_PCPU_PSTATE=12` and `WOM1_ALLOW_LEGACY_LAUNCH_CONTRACT`.
- m1n1 standalone path: `src/hv_launch_j313.c` (golden fixed contract) and
  `src/hv_autonomous_runtime.c` (stages including `HV_AUTONOMOUS_STAGE_PCI_NVME` = the
  vNVMe bridge). There is no ANS-DIRECT stage, no CPPC or expanded-RAM configuration, and
  no AGX power-broker enable.
- Unmerged branch `feature/guarded-unattended-reinstall` (20 commits, 2026-09-02/03):
  `scripts/reinstall-windows.cmd` (formats volumes chosen by label, never selects a
  disk), `scripts/reinstall/unattend-arm64.xml` and `configure-first-boot.ps1`
  (AppleInput + OpenSSH at first boot), and `payload.sha256`. This design reuses its
  rules: label-based formatting, no partition creation in WinPE, pinned payload hashes.
  It does not reuse the files.
- `drivers/storage/appleans/tools/install-appleans.ps1` and `ans-dual-boot.ps1`: the
  standard AppleAns install. It sets up the signer, a boot-start service, the
  DriverDatabase records, the `Enum\ACPI\APPL0003\0` devnode and the
  `AnsStartOverrideGuard` that keeps both bridge and native boots bootable.
- The bench stage script `.local/experiments/EXP2341-fold-band2/stage2341.ps1`. It is
  the GPU install contract: signer in Root and TrustedPublisher, `signtool verify`,
  `pnputil /add-driver`, one-shot `Device Parameters\G3Armed=1`, and
  `HKLM\SOFTWARE\Microsoft\Windows\Dwm\DisableDDisplay=1`.
- `drivers/apple-agx/render-admission/src/lifecycle.c` (branch `gpu/memory-latency`):
  `AdmissionConsumeGpuvaArm(context, L"G3Armed", TRUE)` consumes the arm at every
  StartDevice.

Microsoft documentation, read 2026-11-11:

- [Add and remove drivers to an offline Windows image](https://learn.microsoft.com/en-us/windows-hardware/manufacture/desktop/add-and-remove-drivers-to-an-offline-windows-image)
  and the [DISM driver servicing options](https://learn.microsoft.com/en-us/windows-hardware/manufacture/desktop/dism-driver-servicing-command-line-options-s14).
  The docs name `/ForceUnsigned` only for X64. They say nothing about test-signed or
  boot-critical drivers added offline: "When the image boots, Plug and Play (PnP) runs
  and associates the driver packages".
- [Add a custom script to Windows Setup](https://learn.microsoft.com/en-us/windows-hardware/manufacture/desktop/add-a-custom-script-to-windows-setup).
  `%WINDIR%\Setup\Scripts\SetupComplete.cmd` runs as local system. It is "disabled when
  using OEM product keys, except on Enterprise editions". It cannot reboot and resume.
- [TESTSIGNING boot option](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/the-testsigning-boot-configuration-option).
  The command is `bcdedit -set TESTSIGNING ON`. Secure Boot policy can block it. The page
  does not mention offline `/store` use.
- [BCDBoot options](https://learn.microsoft.com/en-us/windows-hardware/manufacture/desktop/bcdboot-command-line-options-techref-di):
  `bcdboot W:\Windows /s S: /f UEFI`. With `/s` no NVRAM entry is created.
- [RunSynchronous (windowsPE)](https://learn.microsoft.com/en-us/windows-hardware/customize/desktop/unattend/microsoft-windows-setup-runsynchronous):
  commands run in the system context, in order. The page does not say whether they run
  before the Setup UI.
- [DISM image management, /Apply-Image](https://learn.microsoft.com/en-us/windows-hardware/manufacture/desktop/dism-image-management-command-line-options-s14).

The Asahi installer source was read on 2026-11-11 with the user's permission (section
4b). The installer is not reimplemented: the official one runs with our OS entry.

## 2. Launch contracts and what was last validated

- **Assisted**: another Mac drives the J313 over USB. `chainload.py` loads an m1n1 macho
  and `run_uefi.py` configures the guest from host Python. Every GPU and ANS-DIRECT result
  is assisted. Since 2026-11-15 the bench standard (`.local/experiments/BENCH-M1N1.json`) is
  m1n1 6a9c2435 (54c329a4, gpu/bench-int) + Mu MUCPC001 d9fe3a34 + GPU package line pkg/next
  04fe217c2 + AppleAns 0.4.8.9 (BounceEnable=1) + AppleKbdBacklight LVL-9c930a8f, validated by
  EXP2480/2481/2491/2492. (Until 2026-11-11 it was closedv5 e6ac18bb + MUANSCPPC002.)
- **Standalone**: iBoot starts the Asahi stage 1, which starts `<ESP>/m1n1/boot.bin`.
  That file is the two-stage m1n1 with Mu embedded. Then Mu starts the internal
  `\EFI\BOOT\BOOTAA64.EFI`. The installer targets this contract. The last recorded
  standalone cold boot of installed Windows is the release profile in `dist/j313/release`
  (built 2026-08-13; root 0a7abb65, m1n1 dda293c5, Mu 63942398; "both the monitor and quiet
  physical-only standalone profiles have cold-booted the installed Windows", RUN.md). That
  run used vNVMe bridge storage and had no GPU. **No experiment ID in
  `investigation/EXPERIMENTS.md` records that cold boot.** No standalone run of the
  working profile (native ANS + GPU) exists.

## 3. Missing artifact: working-profile boot.bin

No standalone `boot.bin` exists for the working profile. It cannot be produced by a build
recipe alone. The m1n1 autonomous runtime first needs the host-side configuration that
`run_uefi.py` and `proxyclient/m1n1/hv/__init__.py` apply today:

| Host knob (assisted) | Standalone equivalent needed in m1n1 autonomous runtime |
|---|---|
| `--storage-mode ANS_NATIVE --ans-direct`, `WOM1_ANS_CONTRACT` | ANS-DIRECT stage instead of `HV_AUTONOMOUS_STAGE_PCI_NVME` |
| `WOM1_AGX_G2_POWER_BROKER=1` + make flags `AGX_LOCAL_RESERVE_V2 IOMFB_FULL_OWNER AGX_BROKER_LOCK_SPLIT AGX_SCANOUT_TWO_LAYERS CPPC_CAPACITY_SCALE` | AGX G2 full-owner broker, two-layer scanout and CPPC capacity scale enabled at autonomous boot |
| `WOM1_CPPC=1`, `WOM1_PCPU_PSTATE=12`, `WOM1_DRAMCFG_FOLLOW_PSTATE=1` | the same CPPC / p-state / DRAM config |
| `--guest-ram-profile expanded`, `--low-mem` | the expanded guest layout in the generated layout |
| Mu `MUCPC001` (APPL0002 + APPL0003 + APPL0005 KBDL + CPPC capacity) | `build-standalone.sh` packing that FD with a matching layout version |

Owner: m1n1 (the autonomous runtime) and `build-standalone.sh`, not the installer. The
smallest falsifiable checkpoint is one standalone cold boot of a packed
`6a9c2435-source + MUCPC001` image with the bench's assisted rollback in place. Success means
the installed Windows reaches the desktop on native AppleAns, with APPL0002 at Code 0
after `working-profile.ps1` and one reboot. The installer encodes this gap as
`boot_working_profile.status = "missing"`.

**Interface** (2026-11-17). The session m1n1-standalone-boot-of builds this image; the
installer does not duplicate that work. When the image exists with a cold-boot verdict:

1. Its `dist` files (`boot.bin`, `MANIFEST.json`, `BUILD-METADATA.json`, `SHA256SUMS`) are
   pinned in `boot_working_profile` and its status is set to `available`.
2. The bundle tool ships them as `boot/working-profile/`.
3. After Windows is installed with the install vehicle,
   `sh j313-install.sh --execute --confirm WRITE-ESP-<esp> stage-esp --profile working-profile --esp <esp>`
   swaps the image. WinPE itself needs the bridge storage: stock WinPE has no AppleAns.
   `stage-esp` keeps the previous `boot.bin` as its one-time backup.
4. Under the new image, `working-profile.ps1` installs the backlight and stages and arms the
   GPU. One more reboot binds the GPU.

Without the image, `stage-esp --profile working-profile` refuses with this explanation.

## 4. What the installer does

Inputs:

1. A Windows 11 ARM64 ISO, downloaded from Microsoft's official page in the chosen language
   and verified against Microsoft's published SHA-256 (section 4a). Its edition comes from `--edition`
   (resolved from the WIM XML, read-only) or from `--edition-index`.
2. Driver packages pinned in `tools/installer/artifacts.json`, each with its SHA-256:
   - AppleAgx 30.0.2481.0 from pkg/next 04fe217c2 (EXP2481), signer E9BE15BD…;
   - AppleAns 0.4.8.9 (ANSBUILD029-AA) with its install scripts from the same pkg/next
     commit (the `git` root in `artifacts.json`), signer 35F48BAE…;
   - AppleInput (CI 33113494073), the installed bench bytes (sys 15FBB42E);
   - AppleKbdBacklight LVL-9c930a8f, signer 35F48BAE….
   A test cross-checks these pins against `BENCH-M1N1.json` when that file is present.
   Wi-Fi and Bluetooth are not included; they are still in development.
3. Boot artifacts: the standalone release image `dist/j313/release/*` as the install
   vehicle. The assisted bench pair (m1n1 6a9c2435, Mu MUCPC001 d9fe3a34) is recorded only
   as a reference.

No Python, git, Xcode tools or Homebrew are needed on the J313 (user decision
2026-11-11: "easy to install from any computer"). The end-user installer is
`tools/installer/j313-install.sh`. It is plain `/bin/sh` and uses only programs that ship
with macOS: `curl`, `openssl` (SHA-256), `plutil` (plist and JSON), `diskutil`,
`hdiutil`, `ditto`, `awk`, `sed`, `iconv`, `od`, `uuidgen` and `tar`. It sits at the root
of the release bundle, next to `SHA256SUMS`, and verifies the bundle before using any
file from it.

The developer tool `tools/installer/j313_installer.py` (Python) stays on the development
Mac. It checks the pins in `artifacts.json` and builds the bundle (`plan`, `bundle`).
The bundle holds:

- the shell installer, `release.txt` (provenance) and `SHA256SUMS`;
- the drivers, the AppleAns signer extracted from its catalog, and the boot image;
- `deploy.cmd`, `autounattend.xml` and the first-boot scripts.

Phases (`sh j313-install.sh [--execute] [--confirm TOKEN] <phase>`; `guided` runs D–G with
typed tokens):

| | Where | Command | Writes | Automated |
|---|---|---|---|---|
| A | dev Mac | `python3 j313_installer.py --execute bundle --out DIR` | a new directory only | yes |
| B | J313 macOS | official Asahi installer, "UEFI environment only", Windows extent left free | APFS resize, stub, ESP | **user** |
| C | J313 1TR | "Finish Installation": boot policy + stage 1 | boot policy | **user** (Apple security; cannot be scripted) |
| D | J313 macOS | `preflight` | nothing | yes |
| E | J313 macOS | `stage-esp --esp diskXsY` | `<ESP>/m1n1/boot.bin` (backup to `/var/backups/m1n1-windows`) | yes, token `WRITE-ESP-diskXsY` |
| F | J313 macOS | `partition` | 2 new partitions in the free extent + marker files | yes, token `PARTITION-disk0` |
| W | J313 macOS | `windows-iso --language L` | the ISO in `~/Downloads` | yes; you accept Microsoft's terms |
| G | J313 macOS | `media --usb diskN --iso … --install-id …` | erases one external USB | yes, token `ERASE-USB-diskN` |
| H | J313 WinPE | `autounattend.xml` → `j313\deploy.cmd` | formats the 2 marked volumes, applies the image, writes boot files | unattended, after the user boots the stick |
| I | J313 Windows | `SetupComplete.cmd` → `firstboot.ps1` | installs drivers | unattended; the user creates the account in OOBE |
| J | J313 | working-profile `boot.bin`, `working-profile.ps1` | — | **blocked** (section 3) |

Disk layout and protection of macOS data:

- The APFS resize happens only inside the official Asahi installer. The installer never
  resizes, deletes or reformats an existing partition on macOS.
- `preflight` checks four things. The host is `MacBookAir10,1` with `target-type` J313.
  There is exactly one ESP named `EFI - …`, preceded by an APFS stub container that is not
  the largest container. No WINDOWS or WINESP volume exists yet. The free extent directly
  after that ESP is at least 512 MiB plus 64 GiB.
- `partition` runs only `diskutil addPartition` anchored at the Asahi ESP: a FAT32
  "WINESP" of 512 MiB, then an ExFAT "WINDOWS" placeholder. It writes
  `J313-TARGET.txt` with a random `INSTALL_ID` into both new volumes.
- WinPE `deploy.cmd` never runs `diskpart` and never selects a disk. It formats a volume
  only if all of these hold: the volume carries `J313-TARGET.txt` with the same
  `INSTALL_ID` as `deploy.cfg` on the stick; its label is WINDOWS or WINESP; its file
  system is exFAT or FAT32 respectively; and exactly one volume of each kind matches.
  Any deviation leads to a log entry on the stick and a shutdown.
- `media` refuses disks that are internal, not removable, or larger than 512 GiB. Before
  writing, it re-verifies the bundle against its `SHA256SUMS`.

Driver injection and first boot:

- The installer uses no offline DISM driver injection. Microsoft does not document the
  ARM64, test-signed or boot-critical cases. Instead, `firstboot.ps1` runs from
  `SetupComplete.cmd` as SYSTEM and uses the online install paths the bench has proven
  (pnputil, and `install-appleans.ps1` from pkg/next, which also sets BusType 0x11).
- AppleInput: after `pnputil /add-driver /install`, `firstboot.ps1` writes the bench
  publication values `TransportOnly=0`, `PublishKeyboard=1` and `PublishTrackpad=1` and
  reads them back. The INF writes 1/0/0, which hides the built-in keyboard and trackpad
  (EXP-144).
- Storage on first boot: the install vehicle boots through the vNVMe bridge, so Windows
  uses the in-box stornvme. AppleAns is installed boot-start, with records, the devnode and
  the StartOverride guard (`ans-dual-boot.ps1`). That keeps both bridge and native boots
  working, which is what makes the later switch to native ANS possible. Then
  `Parameters\Device BounceEnable=1` is written and read back, the bench configuration of
  0.4.8.9 (the bounce path fixes the 0.4.8.3 unaligned-write stall).
- GPU and keyboard backlight: both packages are copied to `C:\ProgramData\J313\drivers`
  but not staged at first boot. A GPU package staged under a profile without the full-owner
  m1n1 bugchecked the bench (0x133, 2026-11-15), and `firstboot.ps1` refuses if one is
  staged. Their devices (APPL0002 and APPL0005) exist only with a working-profile image.
  Under that image, `working-profile.ps1`:
  - refuses unless both devices are present and the payload hashes match;
  - installs the backlight;
  - verifies and trusts the GPU signer, then stages the GPU package;
  - arms `G3Armed=1` and `DisableDDisplay=1` for the next boot, as stage2481.ps1 does.
  No `Wom1*` switch is set; a test asserts that.
- Test signing: `deploy.cmd` runs `bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {default}
  testsigning on`. All three driver signers are test certificates.
- OOBE: there is no `oobeSystem` pass and no stored password. The user creates the local
  account (INSTALL.md section 12, `ms-cxh:localonly` if needed).

Uninstall and rollback (`uninstall` only prints these steps):

1. Stage 2: `sh j313-install.sh --execute --confirm RESTORE-ESP-<esp> restore-esp --esp <esp>`.
   This uses the backup that `stage-esp` keeps once in `/var/backups/m1n1-windows/`.
2. Windows: `diskutil eraseVolume free none` on the WINDOWS and WINESP partitions. The
   identifiers are in the receipt at
   `~/Library/Application Support/j313-windows-installer/receipt.json`.
3. Asahi stub and ESP, and returning the space to macOS: the Asahi uninstall procedure.
   The installer never touches macOS or its Recovery.

## 4a. One-script bootstrap (requirement added 2026-11-11)

The user's requirement: a single script, run on macOS, that clones the repository and
everything it needs, downloads Windows from Microsoft's site in a chosen language, and
installs everything with the drivers.

`tools/installer/bootstrap.sh --language <name|code> --usb diskN [--edition NAME]
[--execute]` is plain sh and a dry run by default. It is fetched with `curl -fsSLO` and
run with `sh`. Prompts read from `/dev/tty`, so `curl … | sh -s -- …` also works.

Revised 2026-11-11: there is no git clone. Stock macOS has no git (the system git is a
Command Line Tools stub). The repository sources are not needed to install either,
because the release bundle carries every file the installation uses, including the
installer itself. `release.txt` in the bundle names the source commit for audit.

Steps:

1. **Host and tools.** macOS on arm64. It checks that the built-in tools are present.
2. **Release bundle** (built and signed binaries plus the installer). Either `$J313_RELEASE_URL` plus a
   mandatory `$J313_RELEASE_SHA256` pin, or `--bundle DIR`. After unpacking, every file
   is checked against the bundle's `SHA256SUMS`, which is produced by the `bundle` phase
   and itself pinned per file in `artifacts.json`. **Nothing is published yet.** With
   `--execute` and no bundle the script refuses (open decision 7).
3. **Path.** With no Asahi entry yet, the script runs `install` (section 4b): ISO, USB
   stick, then the official Asahi installer with our OS entry, so there is one reboot in
   total. With an existing "UEFI environment only" entry it runs `guided`.
4. **`guided`** (existing Asahi entry). `j313-install.sh guided` runs preflight → stage-esp → partition → windows-iso → media. Each
   disk write asks the user to type its token (`WRITE-ESP-…`, `PARTITION-disk0`,
   `ERASE-USB-…`). Tokens are never pre-filled, and a non-interactive `--execute` refuses.

### Windows image from Microsoft (primary source)

Source: <https://www.microsoft.com/en-us/software-download/windows11arm64>, read
2026-11-11 (HTML only, no ISO downloaded):

- The page offers one download: "Download Windows 11 (multi-edition ISO for Arm64)". The
  current release is 26H2. The edition is unlocked by the product key.
- The flow is edition, then language (38 languages), then "Confirm". Links are generated
  per request ("Validating your request…", template `GetProductDownloadLinksBySku`) and
  are "valid for 24 hours". This request API is undocumented and session-gated.
- The page publishes "Hash values for the ISO files for Each Language" (SHA-256 per
  `<language> 64-bit` row) and a "Verify your download" section.
- Terms: "governed by the Microsoft Terms of Use for this website". There is no
  click-through on the page.

Chosen design (`windows-iso --method api`, the default; in `j313-install.sh`).
The user chose option (b) on 2026-11-11.

- The person running the installer accepts Microsoft's Terms of Use: they type `ACCEPT`,
  or pass `--accept-microsoft-terms` themselves. The script never sets this flag.
- The script repeats the official page's own requests with curl, following the page's
  script `sdsbase/.../site.*.min.js`, read 2026-11-11. It reproduces the observable
  request sequence only; no Microsoft code is copied:
  1. Discover from the live page the edition id (option "Windows 11 (multi-edition ISO
     for Arm64)", currently 3816), the `endpoint-svc` URL and the script URL. From the
     script, read `profile` (currently 606624d44113) and the fingerprint `instanceId`.
  2. Create a new session UUID and register it as the page does: `GET
     https://ov-df.microsoft.com/mdt.js?instanceId=…&pageId=si&session_id=<session>`.
  3. `getskuinformationbyproductedition?profile=…&ProductEditionId=3816&SKU=undefined&friendlyFileName=undefined&Locale=en-US&sessionID=…`
     returns the SKU for the chosen language.
  4. `GetProductDownloadLinksBySku?profile=…&ProductEditionId=undefined&SKU=<sku>&…`
     returns exactly one https `*Arm64*.iso` link, valid for 24 h.
  5. `curl -fL -C - --retry 3` saves the ISO to `~/Downloads`. The signed query string is
     never printed.
- If Microsoft refuses (`ErrorSettings.SentinelReject`) or the page or API changes, the
  script falls back automatically to the browser path (`--method browser`). The browser
  path opens the official page in the chosen language, the user clicks download, and the
  script waits for a finished `*Arm64*.iso` in `~/Downloads`; partial `.download`,
  `.crdownload` and `.part` files block it.
- On either path, the ISO is accepted only if its SHA-256 equals the value the en-us page
  publishes for that language ("Hash values for the ISO files for Each Language").
  Otherwise the script refuses.
- The Windows licence itself is accepted by the user in Setup/OOBE, as usual.

Verified live from the development Mac on 2026-11-11 (metadata only, no ISO):

- the hash table parses to all 38 languages;
- edition, endpoint, profile and instance discovery works on the live page and script;
- `getskuinformationbyproductedition` returned 38 SKUs, "Windows 11 ARM 64 26H2
  26300.9457" (Russian SKU 27190).

The `GetProductDownloadLinksBySku` call was **not** executed from the development session:
the session's safety classifier blocked it. Its reply shape is taken from the page script
(`ProductDownloadOptions[].Uri`, `DownloadType`, `DownloadExpirationDatetime`,
`Errors[].Key`) and covered by fixtures only. This is checkpoint H10.

Risks of option (b): the API is undocumented and anti-automation gated, so Microsoft can
change or block it without notice. The hash check and the browser fallback bound the
consequence to "the user clicks once".

Not implemented: (c) third-party fetchers (Fido) or UUP-based builders.

The edition is chosen with `--edition` (default "Windows 11 Pro"). After mounting the
verified ISO it is resolved to an index from the `install.wim` XML. Activation depends
on the user's licence.

## 4b. One reboot: the Asahi installer lays down our OS entry (2026-11-11)

Source read 2026-11-11: `AsahiLinux/asahi-installer` main (MIT; tarball about 60 KB, kept
outside the repository; no code copied), `scripts/bootstrap-prod.sh`, `src/main.py`,
`src/osinstall.py`, `src/step2/step2.sh`, and the published
`asahi-installer-data/data/installer_data.json`.

Facts that make one reboot possible:

- The installer installs whatever its `installer_data.json` lists. The official bootstrap
  downloads `installer-<ver>.tar.gz` from `cdn.asahilinux.org/installer` plus the data
  file, then runs `install.sh`. It reads `installer_data.json` from its working directory.
  A package path without `http` is opened from `REPO_BASE/os/` (`osinstall.py`
  `load_package`).
- Each partition of an OS entry is added after the stub with `diskutil addPartition`
  (`%type%`), formatted FAT32 with `newfs_msdos` when `format` is `fat`, and filled from
  the package's `source` tree. The stage-1 boot object is built from the installer's own
  `m1n1.bin` with `chainload=<ESP>;m1n1/boot.bin`, which is how "UEFI environment only"
  works.
- Step 1 runs `bputil -g` and `bless --setBoot` on the new volume, then shuts down.
  `step2.sh` (in 1TR) runs `bputil -nc` and `kmutil configure-boot` for stage 1 only. It
  never touches the ESP. Then it reboots into the new OS, which is the default.

Flow (`j313-install.sh install`, chosen by `bootstrap.sh` when no Asahi ESP exists):

1. Download and verify the Windows ISO, then write the USB stick. Both need typed
   confirmation (`ACCEPT`, `ERASE-USB-diskN`).
2. Build our OS entry under `~/j313-windows/asahi/`:
   - `installer_data.json`, with one entry: boot_object `m1n1.bin`, next_object
     `m1n1/boot.bin`, `supported_fw ["13.5"]` (the G13 firmware ABI the AppleAgx driver
     and m1n1 target);
   - `os/j313-windows-<ID>.zip`, with `esp/m1n1/boot.bin` (our install-vehicle image)
     and `winesp/` and `windows/` `J313-TARGET.txt` markers.
   - Partitions: EFI 500 MB fat; WINESP Basic Data 512 MiB fat; WINDOWS Basic Data
     64 GiB fat, expand. Only one partition is of type EFI, so Asahi's ESP variable points
     at our ESP.
3. After the typed token `RUN-ASAHI`, download the official installer the way its
   bootstrap does, and run `sudo -E ./install.sh` with `REPO_BASE=~/j313-windows/asahi`.
   No `REPORT` URL is set, so no install statistics are sent. The user chooses resize,
   then "Install an OS into free space", then our entry, then the size, and gives the
   password. The installer shuts the Mac down.
4. The user holds the power button, chooses the entry and runs "Finish Installation" in
   1TR. The Mac reboots into stage 1, which runs our `boot.bin`, then Mu, then WinPE from
   the USB stick. `deploy.cmd` accepts the FAT32 WINDOWS placeholder (its label is
   "WINDOWS - W…", and it must carry the marker), installs Windows and powers off.
5. The user removes the stick, powers on and completes OOBE.

The older path (an existing Asahi entry: `guided` = stage-esp + partition + ISO + USB)
stays for machines that already ran the official "UEFI environment only".

New checkpoints:

- H11: the Asahi installer accepts our entry from a local `REPO_BASE`.
- H12: a FAT32 WINDOWS partition of more than 64 GB is created and found by `deploy.cmd`.
- H13: `choose_ipsw` offers 13.5 stub firmware on the user's macOS/iBoot. If it does not,
  the installer exits with "firmware too old", meaning macOS must be updated first.
- H14: after 1TR, Mu boots the USB stick first.

## 5. Not automated, and why

- The APFS resize and the Asahi stub / boot object: the official Asahi installer owns
  these, and they need a download.
- The 1TR boot-policy change: Apple requires the machine owner's credentials in 1TR.
- Booting the USB stick, removing it afterwards, and powering on the J313.
- The OOBE account.
- Only when Microsoft refuses the scripted request: choosing the ISO on Microsoft's page and
  clicking download (browser fallback, section 4a).
- GPU and native ANS boot (phase J): blocked by the missing working-profile image.

## 6. Unverified points: hardware checkpoints, in order

| # | Checkpoint | Owner | Recovery |
|---|---|---|---|
| H1 | `preflight` parses a real post-Asahi J313 layout (the parser was tested on fixtures only) | installer | none needed (read-only) |
| H2 | `diskutil addPartition` anchored at the Asahi ESP places both partitions in the free extent | installer | delete the two new partitions from macOS |
| H3 | The Aug-13 release image still boots current WinPE and Windows 11 ARM64 media (no APPL0001 keyboard expected: use a USB keyboard) | m1n1/Mu | `install-esp.sh restore` |
| H4 | The `windowsPE` RunSynchronous starts `deploy.cmd` before any Setup UI, and `vol`/`find`/`fsutil` exist in Setup's WinPE | installer | logs on the stick; WinPE stops at shutdown |
| H5 | `bcdedit /store … testsigning on` is honoured; Mu has Secure Boot off | Windows/Mu | Startup Options → macOS |
| H6 | `SetupComplete.cmd` runs (retail ISO, not an OEM key) and `firstboot-receipt.json` reports FIRSTBOOT_OK | installer | re-run `firstboot.ps1` elevated |
| H7 | The working-profile standalone image (section 3) | m1n1 | bench assisted recovery |

## 7. Decisions open for the user

1. Ship the bench "normal switch set" (`Wom1JobDiagnostics`, `Wom1CrossProcessPairs`,
   `Wom1SubmitRequeue` = 1, the bench switch set of the EXP2481 measurements), or nothing (the current
   default)?
2. GPU arm policy for daily use. The KMD needs `G3Armed=1` before every boot. The options
   are a manual `working-profile.ps1`-style arm, a re-arm after each healthy boot, or a release KMD
   build without the one-shot gate.
3. Who builds the working-profile image (section 3), and whether to refresh the install
   vehicle first: `scripts/build-standalone.sh --release --display physical --debug off`
   on current `main` gives 8 cores and APPL0001, but it has no cold-boot verdict.
4. The AGX INF references `AppleAgxOpenGL64.dll`, which the package does not contain
   (native ARM64 OpenGL ICD).
5. Whether to download and read the Asahi installer source, to document its exact
   partition layout instead of inferring it.
6. The source repository's URL and visibility, recorded in `release.txt` for audit. The
   installer no longer clones it.
7. Where release binaries are published and who builds and signs them: for example a
   GitHub Release asset holding the `bundle` output as `.tar.gz`, whose SHA-256 is pinned
   in the bootstrap invocation or in a signed release manifest. Also whether drivers
   keep test-signing certificates (testsigning on) or get production-signed. Nothing is
   published; this session publishes nothing.
8. Windows download: decided 2026-11-11, option (b): scripted API with browser fallback.
9. The default edition (`Windows 11 Pro`) and whether to ask for it interactively.

Additional checkpoints for the bootstrap:

- H8: the live hash table parses. Passed on 2026-11-11 (38/38); re-checked at every run by
  construction.
- H9: in the browser fallback, the download lands in `~/Downloads` with an `Arm64` file
  name.
- H10: `GetProductDownloadLinksBySku` answers a scripted session with one Arm64 link and
  no `SentinelReject`. Not executed yet. Probe, run by the user, which downloads nothing:
  `sh j313-install.sh windows-iso --language ru --links-only --accept-microsoft-terms`
  It prints the file name, the redacted link, the expiry and Microsoft's hash, then
  `H10 PASS` (exit 0) or `H10 FAIL` (exit 1, meaning the installer would fall back to the
  browser).

## 8. Driver payload manifest (2026-11-17)

Source of truth: `tools/installer/artifacts.json`. Every group carries a `validation` block
with three fields: `state` (`validated` or `not_validated`), `experiments`, and `default`
(`on` or `off`). `load_manifest` refuses a default-on group that is not validated and
available. `bundle` ships exactly the default-on set. `bundle --include <group>` adds a
default-off driver under `drivers/optional/<name>/`; no installer script installs from there.

| Group | Package | Hashes (sys) | Validated by | Default | Installed by |
|---|---|---|---|---|---|
| boot_install_vehicle | release boot.bin 2026-08-13 (bridge storage) | 94852ee9… | RUN.md cold boot (no EXP id) | on | Asahi entry / `stage-esp` |
| boot_working_profile | candidate dist/working boot.bin 37309f5c… (m1n1 ef1f9698 + MUCPC001) | — (status missing) | SA-1 pending | off | `stage-esp --profile working-profile` |
| driver_appleans | AppleAns 0.4.8.9 ANSBUILD029-AA + pkg/next scripts | 5acda2a3… | EXP2482, EXP2488 | on | firstboot (+BounceEnable=1) |
| driver_appleinput | AppleInput irq-gate 33113494073 | 15fbb42e… | bench oem2; EXP-144 values | on | firstboot (+0/1/1) |
| driver_appleagx | AppleAgx 30.0.2481.0 (pkg/next 04fe217c2) | e20e622f… | EXP2480, EXP2481 | on | working-profile.ps1 |
| driver_applekbdbacklight | AppleKbdBacklight LVL-9c930a8f | 2b1e3706… | EXP2452/2454/2493/2494/2495 | on | working-profile.ps1 |
| driver_applebcmwlan | AppleBcmWlan 0.1.44.0 (W544, diagnostic line) | 8f41604d… | not validated: TX stall after an associated off-channel scan open | off | none |
| driver_applebcmbt | AppleBcmBt 0.0.12.0 (f18d875a8), unsigned | 1570296e… | tier 1 only, EXP2611–2613; pairing not run | off | none |
| driver_applebcmbt_0013 | AppleBcmBt 0.0.13.0 (4d2145d71), unsigned; pairing candidate | f065b4a0… | none yet | off | none |
| driver_appleaudio | AppleAudio 0.1.10.0 (18619654) | 3de1c9d2… | never on hardware | off | none |
| driver_applesmc_0104 / _0108 | AppleSmc 0.1.0.4 / 0.1.0.8 (4e3cbc95) | 130049bc… / b53985ff… | none; SMC endpoint not live (EXP2607) | off | none |
| driver_appleisp | AppleIsp fccc1c07 | — (status missing: no signed build yet) | never on hardware | off | none |
| firmware_m1n1_integration_off | m1n1 integration/all-flags 628318e7, flags off (macho) | dcf1b9b8… | EXP2612: regression only, inert | off | never |
| firmware_mu_muint001 | Mu MUINT001 | 40a8d7fd… | not validated: EXP2613 inconclusive (hang at ordered restart, EL2 abort on a Wi-Fi BAR read), repeat needed | off | never |
| driver_applekbdbacklight_next | BL-dee0c2e0 | b51ebf5d… | no hardware run | off | none |
| driver_appleinput_next | AI-068bbbfa | 4075dc0f… | no hardware run | off | none |

**not_to_be_staged** (refreshed 2026-11-17 from `GPU_CURRENT_STATE` UPDATE 11:13:53Z on
29caa8a25 and the BENCH-QUEUE notes). It is machine-readable in `artifacts.json`, and
`load_manifest` refuses any group that matches it. A group can match in three ways:
- by version: AppleAudio ≤ 0.1.9.0, AppleSmc 0.1.0.5–0.1.0.7, AppleBcmBt ≤ 0.0.11.0;
- by tag: webcam builds b143e08e, 2a72392f, 37ad361a, ebf05048 and dde13551, AppleInput
  B3-09949850, PREF-d34245a9, Mu MUAUD001/MUAUD002;
- by m1n1 macho SHA-256 prefix (6447a295, 563b9817), or by the 57 exact file hashes of those
  superseded artifacts found on this host.

A test mutates the manifest once per rule and checks the refusal.

Wi-Fi, Bluetooth, audio, power (SMC) and webcam also need m1n1/Mu support (launch-wifi pair,
audio route GSIV 963/964 + MUAUD003, MUSMC001/MUINT001, MUISP001) that the standard and working-profile images do not carry. They stay
default-off until their lines name a validating experiment and the matching image.

## 9. Standalone hand-off with the m1n1 standalone line

The other line's report is `.local/handoff/night-20261117/m1n1-standalone-working.md`, and
its note to this line is `installer-boot-working-profile.md`. The candidate is
`.local/experiments/m1n1-standalone-working/dist/working/`:
- boot.bin 37309f5c…, flags 0xc1e1: physical display, debug off, ANS-DIRECT, AGX G2, CPPC,
  expanded RAM, P12;
- MANIFEST.json 595e3254…: profile debug, capability working-profile;
- embedded Mu MUCPC001 d9fe3a34, m1n1 `standalone/working-profile` ef1f9698.

`boot_working_profile` stays `missing` until their run SA-1 is CONFIRMED. Then this line:
1. pins boot.bin, MANIFEST.json, BUILD-METADATA.json and SHA256SUMS in
   `boot_working_profile`, sets status `available` and `validation` to
   `{validated, [SA-1 EXP id], off}`, and adds the m1n1/Mu provenance;
2. ships it as `boot/working-profile/` in the bundle (automatic once it is available).

What the installer places, and what stays manual:

| Step | Who | Notes |
|---|---|---|
| APFS resize, Asahi stub, ESP, WINESP and WINDOWS partitions | Asahi installer, run by our `install` after the typed token `RUN-ASAHI`; the user answers its prompts | The ESP gets the install vehicle, never the working image: WinPE has no AppleAns, and the working image has no bridge storage |
| 1TR "Finish Installation" (bputil, kmutil) | **user** (Apple security) | The installer never calls bless, bputil, kmutil or nvram; a test asserts this |
| Windows install | WinPE `deploy.cmd` (unattended) | |
| AppleAns + BounceEnable, AppleInput 0/1/1 | `firstboot.ps1` | Required **before** the working image: storage is native AppleAns from its first boot |
| ESP swap to the working image | `sh j313-install.sh --execute --confirm WRITE-ESP-<esp> stage-esp --profile working-profile --esp <esp>`, run in macOS | Needs a macOS boot: Startup Options is the user's action. The previous image is kept as the one-time backup |
| GPU stage + arm, backlight install | **user** runs `working-profile.ps1` elevated, then reboots | Refuses unless APPL0002 and APPL0005 are present |
| Daily GPU arm | **open decision** (§7.2) | The KMD consumes `G3Armed` each boot |

Not placed by the installer: the m1n1 standalone build itself; a proxy-capable stage 2 for
development (the working image is quiet: physical display, debug off); the monitor variant
`working-monitor` (SA-1b, diagnostics only).

## 10. Rollback and uninstall, by how far the install got

`sh j313-install.sh uninstall` prints this; the installer never runs it. Every step runs in
macOS, reached with the power button → Startup Options → Macintosh HD. macOS and its
Recovery are never modified.

| Reached | Undo |
|---|---|
| Only the bundle or the USB stick written | Delete `~/j313-windows`; reformat the stick |
| `asahi-package` written | `rm -rf ~/j313-windows/asahi` |
| Asahi installer ran (stub, ESP, WINESP and WINDOWS exist), before or after 1TR | Remove the WINDOWS and WINESP volumes: `diskutil eraseVolume free none <id>`, ids from `diskutil list` with labels `WINDOWS - …` and `WINESP - …`. Remove the stub and ESP with the Asahi uninstall procedure (delete the stub APFS container, free the ESP). Give the space back with `diskutil apfs resizeContainer <macOS container> 0`. The boot entry disappears with the stub |
| Windows installed (install vehicle) | As above. Windows data on WINDOWS is lost: back it up first |
| ESP swapped to the working image | `sh j313-install.sh --execute --confirm RESTORE-ESP-<esp> restore-esp --esp <esp>` restores the backup taken by the first `stage-esp`. If the GPU misbehaves, the next boot comes up without it (one-shot arm). Remove it in Windows with `pnputil /delete-driver <oemNN.inf> /uninstall` |
| Guided path (existing Asahi entry): `stage-esp` ran | `restore-esp` returns the stock Asahi stage 2 kept in `/var/backups/m1n1-windows/<esp>.boot.bin.original` |
| Boot-start storage problem (0x7B) after an image change | Clear `Services\stornvme\StartOverride` and `Services\AppleAns\StartOverride`. The AnsStartOverrideGuard task does this at boot, or do it offline from WinPE on the stick. Or restore the previous ESP image |


## 11. State on 2026-11-19: registries, launch contract v2, end-to-end dry run

**Line package registries.** Two lines keep a registry of built packages with source hashes:
- audio: `drivers/audio/windows/PACKAGES.json`, a dict keyed by version;
- camera: `drivers/webcam/windows/PACKAGES.json`, a list of records.

No other line had one on 2026-11-19, checked across all 551 local refs. A manifest group can
name a registry instead of a hand-copied path:
`"registry": {"ref": <40-hex line commit>, "path": ..., "version": ..., "checkout": ..., "source_hash": ...}`.
The bundle tool then:
1. reads the record from the git object `ref:path` (read-only; the line's working tree is
   never used);
2. takes the artifact directory from the record;
3. refuses when the record's `sys_sha256` differs from the pinned `.sys`, or its
   `source_hash` from the pinned one;
4. still hash-checks every file.

AppleAudio 0.1.12.15 is the first registry-backed group. Lines without a registry stay pinned
by path and hash until they publish one. Tests cover both schemas, a version absent from the
registry, a `.sys` mismatch, and a non-commit ref.

**Launch contract v2.** On 2026-11-18/19 the bench moved to launch contract v2 (EXP2751,
EXP2753 and EXP2755 PASS):
- run_uefi.py delegates to `tools/launch_contract.py`;
- the proxy client is 81c450e2;
- contract records are 3480 bytes (v1) or 5784 bytes (v2).

The installer's own path is standalone and never runs the launcher or the proxy client. The
contract therefore matters only for which image may fill `boot_working_profile`: one built from
an m1n1 that implements v2, checked against a v2 capture. The 2026-11-17 candidate ef1f9698
predates v2, so the group stays `missing`. The GPU package's equality check on contract v2 has
not run yet. That does not change the installer, which stages the GPU only under a
working-profile image, but it is one more reason that image does not exist yet.

**What the end-to-end dry run covers.** Every user-facing command and both bootstrap paths
run against fake macOS commands. The checks:
- the whole file tree is unchanged afterwards;
- there is no network call;
- no disk, USB, sudo, boot-policy, NVRAM, newfs, dd or asr tool is called;
- the plan is printed.

It also covers the decision logic: J313 identity, the Asahi layout, refusals, tokens, the
WIM index, Microsoft's hash table, and the Asahi OS-entry package that the real `zipfile`
and `json` modules read.

**What it cannot cover.**
- Real `diskutil` output on a post-Asahi J313 (H1).
- Asahi accepting our OS entry, the partitions it creates, and its firmware choice
  (H11–H13).
- The 1TR step.
- Mu booting the stick (H14), and WinPE running RunSynchronous and `deploy.cmd` (H4).
- bcdboot and testsigning on this machine (H5).
- SetupComplete and `firstboot.ps1` on a fresh Windows (H6).
- Microsoft's link call from a scripted session (H10).
- Any working-profile boot (H7).

These need the run sheet on a spare J313 (`RUNSHEET-FIRST-INSTALL.md`).

## 12. Refresh on 2026-12-16 (M7): standing set, start policy, wireless data, manual ISO

**Pins.** The default-on groups are the standing set from `.local/experiments/STANDING.json`
(recorded 2026-12-08). Each hash is taken from the package's own `SHA256SUMS`, whose path and
SHA-256 the group records under `sha256sums`. The bundle tool refuses when that file changed
or a pin differs from it.

| Group | Package | SHA256SUMS (path, sha256) | Validated |
|---|---|---|---|
| driver_appleagx | 30.0.3086.0, 15d17d564 (was 30.0.3067.0, c7cac03a6, EXP3152; see section 14) | `.local/experiments/AGX-S86-15d17d564-signed/package/SHA256SUMS` 8c8cb396… | EXP3201 (valid on pair 23e826a5+170a91b4) |
| driver_applebcmwlan | 0.1.71.2, 0f51aefd2 | `.local/experiments/BCMWLAN-W5712-0f51aefd2-signed/SHA256SUMS` ad2ffaee… | EXP2977/2980/2981 |
| driver_applebcmbt | 0.0.20.0 signed, 9ccab2936 | `.local/experiments/BTBCM-B140-9ccab2936-signed/SHA256SUMS` eaf58d4f… | EXP2729 |
| driver_applesmc | 0.1.0.23, b8664076 | power worktree `drv-power-pkg-PWR-SMC-0.1.0.23/SHA256SUMS` a8e2b7fb… | EXP2998–3000 |
| driver_appleinput | AI-068bbbfa 11.32.20.182 | `.local/handoff/kbd-backlight/box4-night/AI-068bbbfa-release/SHA256SUMS` a4dff106… | EXP2799/2801 |
| driver_applekbdbacklight | BL-dee0c2e0 11.32.13.372 | `…/BL-dee0c2e0-signed/SHA256SUMS` df13e14a… | EXP2783 |
| driver_appleans | 0.4.8.9 ANSBUILD029-AA | none on disk; the pins equal STANDING `standard_2026_11_20.AppleAns.sys` and the build zip members | EXP2482/2488 |

The reference pair is now the standing assisted pair: m1n1 23e826a5 and Mu 170a91b4.

**GPU start contract.** `working-profile.ps1` no longer writes the one-shot `G3Armed`. It
writes the standing switches of the accepted package to the GPU's `Device Parameters`:
`Wom1StartPolicy=1`, `Wom1CrossProcessPairs=1`, `Wom1SubmitRequeue=1` and
`Wom1MpoTwoPlanes=1` (STANDING `accepted_gpu_package.switches`). The KMD reads it as follows,
source c7cac03a6:
- `render-admission/src/lifecycle.c:364` reads `Wom1StartPolicy` from the device key
  (`IoOpenDeviceRegistryKey(..., PLUGPLAY_REGKEY_DEVICE, ...)`, lines 348-352) at every start
  attempt;
- lines 742-752: policy 1 starts without an arm once `Wom1StartPending` is durable, and
  policy 0 keeps the one-shot arm.

`DisableDDisplay` is left at the Windows default; the EXP3152 stage receipt records 0.

**Crash latch and "Uninstall device".** After a crash during GPU start, or repeated unclean boots, the driver sets a latch
in the device key and refuses to start. "Uninstall device" in Windows deletes that key, so this deliberate administrator action
may clear the latch; a new crash sets it again.

**Wi-Fi/BT data of the target (phase `wireless`, macOS, plain sh).**
- Firmware: from the target's own `/usr/share/firmware`, for its board only (module-instance
  `shikoku`, chip 4378), using the grammar of the Wi-Fi line's `macos_firmware_extract.py`.
  - Symlinks are followed only inside their directory.
  - The selection is recorded in a SHA-256 manifest.
  - Choice: `shikoku.trx`, the newest `P-shikoku-<antenna>_…_V-u__m-*.txt`,
    `shikoku-<antenna>.clmb` and `.txcb`, and BT `…_Shikoku_…_USI_…{bin,ptb}`.
  - The vendor letters u/USI are those the standing package was validated with (NVRAM-u,
    EXP2981). They can be overridden for another module (`J313_WLAN_VENDOR`,
    `J313_BT_VENDOR`).
- Per-machine data, read from the target's device tree with `ioreg -a -p IODeviceTree`:
  - Wi-Fi MAC: `/chosen mac-address-wifi0`;
  - Wi-Fi calibration: `/arm-io/wlan wifi-calibration-msf`;
  - BT address: `/chosen mac-address-bluetooth0`;
  - BT Taurus calibration: `/arm-io/bluetooth bluetooth-taurus-calibration{,-bf}`.
  These are kept in 0600 files and never printed (only lengths). A test checks the output for
  every textual form of the addresses and for calibration slices.
- Carrier: the WINESP placeholder on the target's own internal disk. On the install path the
  data goes into the `winesp/j313-wireless/` tree of the Asahi package zip (mode 0600 in
  `~/j313-windows/asahi`). On the guided path it goes to `/Volumes/WINESP/j313-wireless`.
  - `deploy.cmd` copies it to the WinPE RAM disk before formatting WINESP.
  - After the image is applied it goes to `C:\ProgramData\J313\wireless`, and the
    `secret\` folder is restricted to SYSTEM and Administrators.
  - Nothing goes on the USB stick.
- `working-profile.ps1`, under the working image:
  - copies the firmware to `C:\ProgramData\AppleBcm\firmware`;
  - writes Wi-Fi Parameters: FirmwareFile, NvramFile, ClmFile, TxcapFile, MacAddress (6 bytes),
    CalBlob, and DmaWindow 0x100000/0x3ff00000 (`wlan_mac_stage.py:49` default);
  - writes BT Parameters: BdAddr, CalBlob, CalBfBlob, Board, FirmwarePath, PtbPath, DmaWindow,
    and the standing persistent start (StartMode 1, PersistentForVersion 0.0.20.0,
    RadioPolicy 4, ClearAtShutdown 1);
  - installs both drivers and wipes the secret files.
- **CountryCode** is a required install input (`--country XX`). After the Wi-Fi install,
  `working-profile.ps1` writes it as REG_SZ to the device's driver key, which the driver reads
  through `PLUGPLAY_REGKEY_DRIVER` (`BcmBus.c` CountryCode, 0f51aefd2). It reads the value
  back, then restarts the device. A devnode reinstall resets it to "0" = Not set, after which
  the driver refuses every connect (EXP3163).

**Windows ISO: a manual step.** The default is now `--method browser`: the installer prints the
official page for the chosen language and takes the downloaded file with `--iso`. The ISO is
accepted only if its SHA-256 equals Microsoft's published value. That value is read from the
page, or given with `--iso-sha256`, copied by the user from the page's "Verify your download"
section, so the check needs no network. The scripted API path (`--method api`) is kept but is
no longer the default, and the scripted request has still never been executed (H10).

**New open points.**
- H15: the NVRAM/BT vendor letter on another module.
- H16: `ioreg` exposing the calibration properties on the J313's own macOS. The ADT names
  come from the machine row; on macOS they have not been checked.
- H17: CountryCode surviving the restart-device.

## 13. Wi-Fi 0.1.72.0 and automatic country (2026-12-16, after EXP3164)

This supersedes the Wi-Fi row and the CountryCode item of section 12.

- **Pin.** `driver_applebcmwlan` is AppleBcmWlan 0.1.72.0 (source 0418d399f, branch
  wifi/country-0172). Hashes come from `.local/experiments/BCMWLAN-W5720-0418d399f-signed/SHA256SUMS`
  (3a4412d4…); the signed sys is d40295ac…. It was validated by EXP3164 PASS. This is the one pin
  newer than `STANDING.json` (2026-12-08, 0.1.71.2): it was pinned on the architect's order after
  its own hardware verdict. Rollback: 0.1.71.2 with `CountryCode=FR`.
- **Country.** `--country` is optional, and the default is `AUTO`. The driver derives the
  regulatory country from nearby access points (802.11d, INF default `AUTO`; `BcmCountryStep` at
  0418d399f). An explicit two-letter code is still accepted, written as given, and wins over the
  derived one (EXP3164). `working-profile.ps1` accepts only `AUTO` or `^[A-Z]{2}$`, writes the value
  as REG_SZ to the driver key, reads it back and restarts the device. `OFF` (passive scan only) is
  not offered by the installer.
- H17 now covers both values: AUTO and an explicit code surviving the restart-device.

## 14. GPU pin moved to 30.0.3086.0 (2026-12-17, done)

The `driver_appleagx` pin now follows the standing GPU package 30.0.3086.0
(`AGX-S86-15d17d564-signed`, STANDING `accepted_gpu_package`, standing proof EXP3201 STD_3086
PASS). Every file hash is taken from that package's own `package/SHA256SUMS` (sha256
`8c8cb396f04b80e7f92c847e1fb5a03a35d38e7d8e2b559dee6c3b093f429c87`), as for every other group;
the catalog signer is the pinned E9BE15BD. The start contract switches are unchanged.
`tests/test_installer_macos.py` passes against the current STANDING.json. The Wi-Fi pin
(0.1.72.0) already matched the standing set.
