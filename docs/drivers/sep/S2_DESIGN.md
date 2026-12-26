# S2: design for Secure Enclave keys and Touch ID in Windows on J313

Status: 2026-12-26; decisions of the architect worked in. H0 is written and built, not run. Offline work
only. **The SEP allow list stays empty**
(S1 section 5). Nothing here permits a message to the SEP or to the sensor.

Marks as in S1: **[B]** binary, **[H]** existing hardware log, **[P]** public source, **[M]** our
code or device tree, **[A]** assumed.

## 0. Decision summary

1. **Windows Hello first.** Microsoft documents a check that a driver signed by us does not pass.
   Two projects disagree on whether it blocks a test-signed driver in practice. Test **H0** settles
   this with a fake sensor and no SEP. Run it before anything else.
2. A separate sign-in tile without Hello is possible, but it is a weaker product and is not pursued
   (section 1.3).
3. **Keys alone are not worth the risk.** They help few programs and enable neither BitLocker nor
   Hello.
4. **The first save by sepOS cannot be undone.** A backup of the store does not bring back the old
   state. This is the real point of no return, not a crash.
5. Decided: H0 is the only step now. R1 (reading the store) waits, because it copies the machine's own
   protected records and is useless before H0 has passed.
6. **If H0 fails, Touch ID is closed for good, and key storage with it** (point 3).
7. **If H0 passes, that is still not enough.** See the sensor gate in section 2.3.

## 1. WINDOWS CONTRACT

### 1.1 Does Windows Hello accept a sensor that matches in the SEP?

**As an architecture, yes.** The framework lets the vendor supply the engine adapter, and a sensor
mode exists for devices that match by themselves [P]. A public driver for a Xiaomi ARM64 tablet
follows the same pattern: matching runs in Qualcomm's secure world and the engine adapter passes on
the result [P].

**By signature, the documentation says no.** Microsoft states that Windows enforces "an OS check for
a specific signature" on biometric adapters. It is given only after a manual review with test
results from the vendor [P]. We cannot expect to get it for Apple's sensor [A].

**In practice, the sources disagree:**

| Source | Says |
|---|---|
| Microsoft, driver signing page | without the signature the adapter does not load for Hello |
| fingerprint-reader-simulator (test-signed) | Hello sign-in is not supported, for this reason |
| biofake (test-signed) | the sensor is listed and enrols; Hello sign-in may be refused |
| FpcFingerprint (ARM64; self-signed build, no Hello attribute in its INF) | describes unlocking through Hello |

The last claim is the author's own and was not verified. Only a test decides.

**Enhanced Sign-in Security is out of reach** in every case: it needs a certificate placed in the
sensor at the factory, plus virtualization-based security and a TPM [P].

### 1.2 Test H0: a fake sensor, no SEP

- Hypothesis: Windows 11 in test-signing mode loads our test-signed engine adapter for Hello, and
  allows enrolment and unlock.
- Steps, machine, and the rules for pass, fail and undecided: `H0_TEST_SHEET.md`. The rules were fixed
  before any run.
- It counts only if the lock screen unlocks with test signing and no other bypass.
- A second part answers separately for a **normal Windows** without test signing, because the final
  driver must run there.
- Place: a throwaway Windows 11 virtual machine, never J313. No host is chosen yet.
- **The signature check must not be patched or bypassed.** If it refuses, that is the answer.

### 1.3 Not pursued: a credential provider

Windows supports third-party sign-in tiles [P]. Such a tile could unlock with the SEP's match result.
It is not Windows Hello: no passkeys, no Hello in apps. It must also hold the Windows password or a
certificate, so it is only as safe as that storage. It carries the same SEP risk as section 3. **It is
not a fallback:** a failed H0 closes the line.

### 1.4 Who would use a key storage provider

- Programs that use a certificate from the Windows store whose key lives in our provider, such as
  client login in a browser, VPN or document signing [A].
- Programs that name our provider directly [P].
- **Not** BitLocker, and not Hello's own keys: those use a TPM or Microsoft's software storage [P].

## 2. APPLE SEP CONTRACT

### 2.1 Start and services

As in S1 section 2: the operating system starts sepOS, then serves xART; only then do sbio and sks
appear [B][H].

### 2.2 The store: format and write order [B]

One file on the APFS volume named xART, inside the small first partition (`disk0s1`, 524 MB [H]).
macOS opens it as a raw device and writes in place.

The file is a row of slots of `0x9000` bytes:

| Offset | Size | Field |
|---|---|---|
| 0x00 | 1 | not decoded |
| 0x01 | 1 | type: 1 USER xART, 2 SEP xART, 3 USER locker, 4 SEP locker |
| 0x02 | 16 | UUID; must be zero for types 1 and 2 |
| 0x12 | 4 | payload length, 1 to 0x8000 |
| 0x16 | 4 | CRC32 of the payload |
| 0x1a | 8 | revision, one counter for the whole file |
| 0x22 | | payload, encrypted by the SEP |

Saving a record (`gl_rec_write`, `0a04c498`):

1. find the old slot and a free slot;
2. write the whole new slot with a higher revision, then flush the disk cache;
3. wipe the old slot, then flush;
4. only then answer sepOS; the answer carries the result, 0 for success.

At start (`gl_fixup_rev_init`, `0a0299a0`) macOS wipes records with a wrong CRC, a wrong size or a
UUID that must be zero, and keeps the higher revision of two copies. **So a crash during a write
does not damage the store itself.**

The main SEP record (type 2) is shared by every system on the Mac [B][H].

### 2.3 Sensor

Reading state, matching and enrolment all go through sbio. **Provision, unprovision and every write
to the sensor stay forbidden in S2 and later.** The macOS driver itself writes to the sensor during
a session (key exchange, reset) [B]. So a working Touch ID driver cannot exist under this rule.

**Sensor gate.** If a working driver needs session writes to the sensor, a passed H0 is not enough. The
question to Pavel is then a sensor risk that may be permanent. This gate is separate from the disk risk
of section 4: a yes to one is not a yes to the other. None is requested here.

## 3. TRANSLATION

### 3.1 Owners

| Block | At boot | At run time | Recovery |
|---|---|---|---|
| SEP boot ROM | iBoot loads the image; m1n1 only asks for random numbers | none | reset of the Mac |
| sepOS start, mailbox, dart-sep | Windows bus driver `AppleSep` | the same | no restart without a reset |
| Protected memory, SEPFW | iBoot and launcher; m1n1 keeps it unmapped | nobody | none |
| xART store | `AppleSep` | `AppleSep`, sole writer while Windows runs | the start check of 2.2 |
| Keys | none | user-mode provider through a small, checked interface | the key is reported lost |
| Sensor | untouched | untouched | none |

m1n1 gets no new role. Chip values (addresses, interrupts, DART) go into a per-chip table; endpoint
numbers come from discovery. Each function has its own switch, all **off** by default: start
sepOS, serve xART for reading, serve xART for saving, sks, key provider.

### 3.2 Serving the real store

- Find the file by reading APFS from the start on **every** boot. Never cache its position across
  boots, since a macOS update may move it.
- Refuse to start sepOS unless every check passes: known APFS version, file found, all extents
  inside `disk0s1`, slot count sane, at least one free slot, exactly one main record after the
  duplicate rule.
- Do not mount or change APFS. Overwrite only bytes inside the file's existing extents.
- Save in exactly the order of 2.2, with a real flush each time.
- If a write fails, return the error. **Never say "saved" when it is not.** Then stop all further
  SEP use until the next boot.
- Unknown request: return the error macOS returns (0x16) and stop.
- No new lockers for macOS's UUIDs, no deletes by our own choice.

Direct writes at file extents need confirmation that APFS keeps no checksum over this file's data.
This is [A] and must be shown on a copy first.

### 3.3 Crash and power cases

| Case | State on disk | Result |
|---|---|---|
| Crash before the new slot is complete | old copy valid, new one has a wrong CRC | wiped at next start, old copy used |
| New slot written, old one not wiped | two valid copies | higher revision wins |
| Wipe of the old slot interrupted | new copy valid, old one broken | wiped at next start |
| Disk written, answer to sepOS lost | new copy valid | same exposure as macOS |
| Windows stops with a request waiting | no write started | old copy used; sepOS ends at reset |
| Disk reports success without a real flush | unknown | **not safe**; flush must be proven for our disk driver first |

**Open point in every row:** when does sepOS advance its own hidden counter, before the save request
or after the answer? If before, an old copy could be rejected. macOS has the same window, so sepOS
should tolerate it [A].

### 3.4 Two systems, different versions

- Only one system runs at a time, and each reads the store at start. One file is therefore enough,
  as with two macOS installations [A].
- **Windows hibernation and Fast Startup must be off** for this device: Windows would return with
  an old idea of the store after macOS had changed it. The driver re-reads the store and restarts
  sepOS after every reset.
- **Never restore an older copy of the store.** The protection exists to reject exactly that.

### 3.5 Sleep

First version: sepOS keeps running in Modern Standby, and the SEP gets no sleep message. If the power
state is lost, all SEP functions stay off until the next boot.

## 4. What can be lost, and what brings it back

| Loss | Way back | Confidence |
|---|---|---|
| A key made by Windows | make a new one | certain |
| macOS volume keys or login | reinstall macOS, perhaps after a DFU restore | [A] |
| Boot policy, so that m1n1 no longer starts | revive or restore from a second Mac | [P] for the method, [A] that it is enough |
| Whole internal disk, after a DFU **restore** | reinstall everything; copy Windows back | [P] erases the Mac |
| Sensor pairing | **treat as permanent** | not proven repairable |

**What a DFU restore brings back [P]:** firmware and a new macOS, factory settings, everything else
erased. A *revive* does not erase the disk. No source read says that a restore repairs a broken SEP
counter or main record. A restore creates new volumes, so a fresh store is likely [A], not proven.

**Pairing.** Apple's M1 Air repair guide says to finish a Touch ID board replacement with Repair
Assistant, a separate step. That suggests a restore alone does not pair a sensor, and that Apple has
a way to pair a *new* board. Whether it repairs a damaged pairing on the *existing* board is not
stated. We plan as if it cannot.

This J313 is the only test machine of every driver line. Losing its boot setup stops all of them.

## 5. Backup before any SEP step

| What | Size | Note |
|---|---|---|
| Partition table and all small partitions | 0.5 GB + 2.5 GB + 5.4 GB [H], and the EFI partition | |
| macOS partition | 122.6 GB [H] | Pavel says it may be lost; copying is optional |
| Windows partition | read it on the machine | must be copied |
| xART store | a few MB at most | evidence only, **not** a way back |

- Space today: 11 GB free on the work Mac and 16 GB on the external disk. **A new external disk is
  needed**, larger than the full internal disk.
- The Mac used for a DFU restore needs enough free space; Apple says 60 GB should be more than
  enough. A USB-C data cable is needed too, not Thunderbolt 3.
- "Tested" means: compare hashes, then start the copied Windows partition somewhere, or restore
  selected files. A full restore on J313 can only be tested by erasing it.
- **After a DFU restore only Windows and EFI are copied back.** Old Apple partitions would bring an
  old store and an old boot policy that the SEP may reject. m1n1 is installed anew.
- The backup and the store contain Pavel's data and encrypted keys. They never enter git.

## 6. Steps

| Step | Action | SEP touched | Reversible |
|---|---|---|---|
| H0 | fake sensor in a virtual machine | no | yes |
| R1 | read `disk0s1` from Windows into a file, check the format of 2.2 on the Mac. **Not allowed now**; only after H0 has passed | no | yes, read only |
| M1 | store writer on copies, with power loss at every write; SEP model; request fuzzing | no | yes |
| -- | **Gate 1, disk: architect's review and Pavel's yes to section 4, backup done** | | |
| K1 | start sepOS, answer nothing | yes | yes; no harm seen in six macOS 13.5 runs |
| K2 | serve the store for reading; no sks request; stop at the first save request | yes | probably; the refused save is itself a risk [A] |
| K3 | serve reading and saving, `get_capabilities` only | yes | **no, from the first save** |
| K4 | create a key, sign, restart, sign again, then check macOS | yes | **no** |
| -- | **Gate 2, sensor (2.3): Pavel's own yes to a risk that may be permanent.** Before any Touch ID step | | |

K2 has no clean end, because sepOS may ask to
save at any time. It is better to go from K1 to K3 once M1 is proven. Hardware steps come after the
present GPU, display and sound runs.

## 7. WHAT IS STILL UNKNOWN

1. Does Windows Hello load a test-signed adapter? **H0.**
2. Does sepOS allow a new key without a loaded user keybag? macOS makes its calls with a keybag
   handle. If a keybag must be created, keybag commands from the forbidden list would be needed, and
   key storage becomes much riskier.
3. When does sepOS advance its counter (3.3)?
4. Which keys does it refuse in Permissive Security?
5. Which request causes the saves before login?
6. Does a DFU restore fully reset the SEP's own storage?
7. Can the sensor work at all without the session writes forbidden in 2.3? By the macOS driver, no.

Points 2 to 6 cannot be settled by more reading of the main processor's side alone.

## 8. Sources added since S1

- Binary: `gl_open` `0a0296f0`, `gl_rec_find` `0a04c12c`, `gl_rec_delete` `0a04c340`,
  `_block_dev_read_write` `0a04c7b8`; save branch of `_handle_sep_driven_msg` from `0a035a00`.
- Microsoft Learn: Windows Hello driver signing; Signing WBDI drivers; Installing a biometric driver;
  Adapter workflow; Sensor mode constants; Credential providers in Windows;
  NCryptOpenStorageProvider.
- Apple Support: How to revive or restore a Mac (108900); MacBook Air (M1, 2020) Touch ID Board
  (100601).
- GitHub, descriptions and packaging files only, no code taken: `zyc9512/FpcFingerprint` (AGPL-3.0),
  `hussainbiedouh/fingerprint-reader-simulator` (MIT), `Morrigan-Ship/biofake` (MIT).
