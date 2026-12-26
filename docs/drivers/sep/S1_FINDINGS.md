# S1: Secure Enclave and Touch ID on J313 (T8103), findings

Status: research, 2026-12-26. Verdicts accepted by the architect the same day; the line stops here,
with no S2 and no S3. Reading only. No message was sent to any SEP, and no guest,
proxy or boot was used.

## Verdict

| Question | Verdict |
|---|---|
| Does the SEP start its system (sepOS) in our kind of boot? | **Yes**, seen on this Mac under m1n1 with macOS as the guest. Not yet tried with Windows. |
| Key storage for Windows | **Not possible within the limits of this task.** The key store starts only after the host serves macOS's anti-replay records. In use, sepOS then writes new versions of those records. |
| Touch ID for Windows | **Not possible within the limits of this task.** It depends on the same records, and also on the sensor pairing. The image is never readable by the main processor. |

"Within the limits" means: no change to macOS data, a counter or a pairing. This is not a proof
that the hardware could never do it. Section 7 names the test that would decide key storage, and
why it must not run on this Mac.

Recommendation: no S2 design and no S3 driver for keys or Touch ID.

## How each statement is marked

- **[B]** read in the macOS 15.7.8 J313 kernelcache (sha256 `36902c67fd695179…`). Addresses are
  given as `fffffe00` + the eight digits shown.
- **[H]** seen in a hardware log of this Mac that already existed (experiment ID, log line).
- **[P]** public source, listed in section 8.
- **[M]** read in our m1n1, launcher or a captured device tree.
- **[A]** assumed or inferred. Not proven.

## 1. The path in macOS

```
apps -> Security / LocalAuthentication -> system daemons               [P][A]
     -> kernel: AppleSEPKeyStore, AppleCredentialManager,
                AppleMesaSEPDriver + AppleBiometricSensor              [B]
     -> AppleSEPManager (endpoints, shared memory, xART, sepOS start)  [B]
     -> AppleA7IOP ASCWrap v4 mailbox + dart-sep                       [B][M]
     -> SEP: boot ROM first, then sepOS                                [B][P]
```

The user-space part was not taken apart. Its exact daemon chain is [A].

**Hardware [M]** (tree captured under m1n1 in EXP2430): `/arm-io/sep` is `iop-sep,ascwrap-v4` at
`0x242400000`; its DART `dart-sep` is at `0x2412c0000`; the sensor is `/arm-io/spi2/mesa`
(`biosensor,mesa`, `mesaType` 1, 8 MHz) on SPI2 at `0x235108000`.

**Message [B][M]**, 64 bits: endpoint 0-7, tag 8-15, opcode 16-23, parameter 24-31, data 32-63.
Large data goes through shared memory that the host gives to each endpoint.

**Endpoints.** Names [B], numbers [P]; the numbers marked * also appear in our logs [H].
They come from discovery at run time and must not be fixed in code.

| No. | Name | Use |
|---|---|---|
| 0x00 | cntl | control |
| 0x08* | sbio | Touch ID matching |
| 0x0a* | scrd | credential manager |
| 0x0c | sse | secure element |
| 0x0e* | hdcp | HDCP |
| 0x10 / 0x13* | xars / xarm | anti-replay service (xART) |
| 0x12* | sks | key store |
| 0x17* / 0x18* | skdl / stac | not studied |
| 0xfd / 0xfe / 0xff | discovery, shared memory setup, boot ROM | |

**xART [B]** (`AppleSEPXART::_handle_sep_driven_msg`, `0a0353e0`). sepOS has no large storage of
its own, so it asks the host to keep records for it: 0 fetch xART, 1 save xART, 5 fetch locker,
6 save locker, 7 delete locker, 0x0e boot state, 0x13 OS UUID. macOS keeps them, with a CRC, in
one file on the APFS volume named xART, the "gigalocker" [B][H].

**Key store [B].** The first call is `get_capabilities` (0x4d), then `set_env` (0x2a). Every call
has a header with a shortened SHA-256. Our logs show header version 2 agreed
(EXP2915 `vuart.log:1243`) [H].

## 2. What the SEP needs before it answers (the main question)

### 2.1 Who does what

| Step | Owner | Mark |
|---|---|---|
| Load the sepOS image (SEPFW) into memory, set the protected memory sizes | iBoot | [M] |
| Leave the SEP in its boot ROM, waiting | m1n1; at most it asks the ROM for random numbers (opcode 0x10) | [M] |
| Start sepOS | the operating system, not iBoot | [B][H] |
| Serve xART | the operating system | [B][H] |

macOS starts sepOS like this [B] (`AppleSEPBooter::bootSEP`, `0a038878`): status (2), protected
memory (5), status (2), signed image (6), then the shared memory address on endpoint 0xfe, then
wait for "OS active". A bad image makes the SEP panic until the next reset [P].

### 2.2 Our boot is accepted

- macOS under m1n1 on this Mac logged ROM status 1, "accepted Tz0", status 2, "accepted IMG4" and
  "SEP/OS is alive" (EXP2916, macOS 13.5; EXP2915, macOS 15.7.8) [H].
- So Permissive Security does not stop sepOS from starting. Asahi's Linux driver starts it the
  same way on J313 [P].
- Apple says some decryption keys become unavailable with an untrusted system [P]. Which ones is
  unknown.
- For Windows this is still [A]. The launcher copies SEPFW into the guest layout [M]. The two
  protected memory areas are unmapped from the guest: one hole of `0x1c30000`, exactly the sum of
  the two sizes in the device tree [M].

### 2.3 The key store does not start without macOS's records

| | macOS 13.5, internal storage blocked | macOS 15.7.8, storage present |
|---|---|---|
| Runs | EXP2908, 2909, 2911, 2916, 2918, 2964 | EXP2915, 2965, 2966 |
| "SEP/OS is alive" | 6 of 6 | 3 of 3 |
| xART requests answered | 0 | 25 to 28 replies per run |
| Endpoints enabled | 14 and 24 only | also 8 (sbio), 10, 23 and **18 (sks)** |
| Key store header agreed | never | 3 of 3 |

All [H]. In the 15.7.8 runs the order is always: gigalocker ready, xART replies, sbio, then more
locker replies, then sks (EXP2915 `vuart.log:1187-1243`).

- The missing lines in 13.5 are not a logging difference: the xART reply, endpoint and header
  messages exist in the 13.5 kernelcache too [B]. Only "registered for xART disable" is new.
- Asahi's documentation also says that xarm is needed for SKS to start [P].
- The two columns differ in macOS version as well as storage. The cause is therefore strongly
  supported, not isolated by one variable.

### 2.4 Once it runs, it changes the records

In all three 15.7.8 boots sepOS sent save requests, two or three for lockers and four to six for
the SEP xART record [H]. In all three, saves came **before** the user volume was unlocked
(EXP2915 `vuart.log:1796-1810`, unlock at 2127). Which host request causes them is not known.

This leaves Windows four choices:

| Choice | Result |
|---|---|
| Stay silent | sks does not start (2.3). |
| Serve macOS's records and store the changes | Windows writes macOS's anti-replay data. Forbidden here. |
| Serve macOS's records and drop the changes | sepOS and the file may disagree at the next macOS start. macOS could lose access to its keys [A]. |
| Serve an empty or separate store | sepOS may create new state and make macOS's records stale [A]. |

The last two are the danger. No public source or binary evidence shows them to be safe. The SEP
side is encrypted, and we do not try to open it.

**No harm seen in six runs (macOS 13.5):** starting sepOS without serving xART. After three such
13.5 runs (EXP2908, 2909, 2911) macOS 15.7.8 started, accepted the login and unlocked normally
(EXP2915). The same holds after three more (EXP2916, 2918, 2964, then EXP2965) [H].

## 3. Touch ID

- The sensor is on the main processor's SPI bus. The main processor moves the data but cannot
  read it: the sensor and the SEP share a factory key and agree on a session key [B][P].
- States are unprovisioned, half provisioned, provisioned and a factory test state [B]. **The
  macOS driver contains code to provision a sensor and to write and lock a root key in it** [B].
  A wrong step there could break the pairing for good [A].
- Matching runs in sbio. The host sends mode commands and receives a result. Templates are
  encrypted blobs ("catacomb") that the host stores [B][P].
- sbio also appears only after the first xART replies (EXP2915 `vuart.log:1202-1209`) [H].
- After a restart macOS needs the password before Touch ID works [P]. That unlock goes through
  the key store, so section 2.4 applies again [A].

### Windows Hello

| Microsoft requirement [P] | Could we meet it? |
|---|---|
| A WBDI driver, user mode recommended, KMDF allowed | Yes, as a driver form |
| Sensor, engine and storage adapters | Only with matching inside the SEP; there is no image for Windows to match |
| False accept below 0.002 %, false reject below 10 %, protection against fake fingers | Not measured by us |
| Enhanced Sign-in Security: match on the sensor, a Microsoft certificate burned in at the factory, virtualization-based security, TPM 2.0 | **No.** Matching is in the SEP, and this sensor is not a Microsoft-certified part [A] |

## 4. Key storage: what would be useful

`perform_operation` (0x22) can create a key, sign, delete, agree on a shared key, wrap and unwrap
[B]. The matching Windows interface would be a **CNG key storage provider** for P-256 keys that
cannot be exported.

- Only programs that choose this provider would use it. Third-party providers are not loaded into
  the Windows key isolation process [P].
- It would not turn on BitLocker or the TPM part of Windows Hello; those use a TPM [P].
- A TPM 2.0 also needs platform measurements, its own persistent storage and an endorsement key.
  No equivalent was found in the key store's command list [B], so most of a TPM would be our own
  software. It must not be presented as a hardware TPM.

So even a success would bring Windows little, against a risk to the macOS volume keys.

## 5. Operations that must never be sent

**Project rule (architect, 2026-12-26): the allow list is EMPTY.** Nothing in Windows, Mu or a tool
sends anything to the SEP.

- The one existing exception is what m1n1 does today: random numbers from the boot ROM (opcode 0x10).
- Starting sepOS without serving xART is not allowed yet either. It would need its own review and
  Pavel's word, and only if the microphones prove to need it.
- `get_capabilities` (0x4d) and `get_device_state` (0x19) are also forbidden: they are read-only
  only by name.

The table explains the known dangers and is not complete: sbio commands below 0x54 and several
endpoints were not decoded.

| Endpoint | Operations | Could change |
|---|---|---|
| boot ROM 0xff | 5, 6 or 8 with any other image or address; SEPART message; 0x24, 0x25 patch data | SEP hangs until reset; boot state |
| cntl | ERASE_INSTALL, SEPOS_PANIC, sleep and nap messages | erase, crash, power state |
| xars / xarm, host side | 2 erase session seeds, **3 erase all seeds**, 8 set OS UUID, 9 authenticate, 0x0c flush, 0x0d shutdown, 0x0f generate nonce, 0x11 invalidate nonce, 0x12 commit hash, 0x14 disable for erase, 0x15 generate boot nonce, 0x16 commit epochs, 0x19 to 0x1b slot delete, promote, provisional | seeds, counters, boot policy, all macOS keys |
| xarm, replies | any reply to 0, 1, 5, 6, 7, including "not found" and "saved" when it is not true | anti-replay state |
| sks, lock and secret | 04, 07, 18, 1e, 21, 2c, 46; every passcode attempt | wrong-try counter, lock state, lockout |
| sks, keybags and escrow | 01, 03, 05, 0d to 11, 13 to 17, 29 to 2b, 2d, 2e, 30, 3c, 49 | keybags, backup and escrow data |
| sks, volumes | 40 to 43, 47, 4e, 50 | FileVault keys |
| sks, users | 4a, 4b, 51 to 53, 58 | personas, identities, volume owner |
| sks, other | 22 create or delete, 24, 25 to 28, 33 to 38, 54 to 56 | key and session state |
| sbio, host | 03, 04, 0d, **12 provision**, 2f, 31, **37 unprovision**, 3d to 40, 44, 48, 49, 4a, 4b, 4d, 59, 5a, 5c | templates, lockout, **sensor pairing** |
| sbio, SEP side | 57, 5b, 65, 6c, 6d, 70, 71 | templates, calibration, lockout |
| sensor over SPI | every write or reset | sensor state, pairing |
| APFS volume xART, macOS templates, NVRAM policy | every write | macOS data and boot policy |

`get_capabilities` (0x4d) and `get_device_state` (0x19) look read-only by name [B]. That they save
nothing is [A].

## 6. Still unknown

- Which request makes sepOS save records before login.
- What sepOS does with an empty or separate store.
- Which keys sepOS withholds in Permissive Security.
- Whether the key store would offer its endpoint after a truthful "not found". macOS itself gets
  one such answer in each boot, for one USER locker, and continues [H]. This does not show that a
  completely empty store is safe.

## 7. The test that would decide key storage

**SEP-EMPTY-STORE:** on a spare Mac with no needed data, one that may be erased and restored with
Apple's tools, start sepOS, answer xART from a separate empty store, create and use one P-256 key,
restart, and use it again. Then check that macOS still unlocks its volume.

- Pass: the key works after the restart **and** macOS unlocks. Fail: either one does not.
- **It must not run on this J313.** A failure could cost the macOS data, and there is no proven way
  back.
- No test on this Mac both answers the question and stays within the limits. Starting sepOS and
  staying silent showed no harm in six runs, but section 2.3 already shows its result.

## 8. Sources

- Binary: macOS 15.7.8 kernelcache (Darwin 24.6.0) and 13.5 kernelcache (sha256
  `861adca19a048a76…`), both only under `.local`. Main functions: `AppleSEPBooter::bootSEP`
  `0a038878`, `AppleSEPXART::_handle_sep_driven_msg` `0a0353e0`, `nonce_generate` `0a03681c`,
  `erase_all_xART_seeds` `0a042de8`, `AppleMesaSEPDriver::performKeyExchange` `09daa6bc`,
  `provisionSensor` `09dae740`.
- Logs: `.local/experiments/EXP<id>-*/evidence/*/vuart.log`; runs described in `EXPERIMENTS.md`.
- m1n1 `src/sep.c`, `src/kboot.c`, `proxyclient/m1n1/hw/sep.py`, `proxyclient/m1n1/hv/__init__.py`;
  `docs/superpowers/specs/2026-11-06-hv-stage2-above-ram-isolation.md` (protected memory hole).
- Asahi Linux `drivers/soc/apple/sep.rs` at 77cb8f24 (GPL-2.0-only OR MIT; read, not copied) and
  `t8103-j313.dts`; asahilinux.org `docs/hw/soc/sep`, feature support for M1, progress report 6.14.
- Apple Platform Security: Secure Enclave, Biometric security, Sealed Key Protection, LocalPolicy
  contents, Startup Disk security policy.
- Microsoft Learn: Windows Hello Enhanced Sign-in Security; Windows Hello biometric requirements;
  Getting started with biometric drivers; Biometric Framework overview; Key Storage and Retrieval;
  Trusted Platform Module 2.0; How Windows uses the TPM. Some adapter and provider reference pages
  did not load and were not read.

## 9. One useful by-product

Asahi's 6.14 report says the SEP controls the microphone switch, and that this is why a contributor
wrote the driver that starts sepOS [P]. If the built-in microphones stay silent in Windows, starting
sepOS without serving xART may be needed. That belongs to the audio line; see the rule in section 5.

## 10. Addendum, 2026-12-26: if macOS on this Mac may be lost

Pavel said that the macOS on this J313 holds nothing he would miss, and asked for a more serious
look. The verdicts above rest on the no-change limit, so this section looks at the case without it.
It is analysis only. **The empty allow list in section 5 stays in force** until the architect and
Pavel change it in words.

**New evidence: one main record for the machine, separate lockers below it.** In all three 15.7.8
runs every saved SEP xART record has type 2 and an all-zero UUID; the saved lockers have type 4 and
their own UUIDs [H]. `gl_rec_write` (`0a04c498`) accepts a UUID only for types 3 and 4; types
1 and 2 must have a zero UUID [B]. The full format is in `S2_DESIGN.md`, section 2.2.

Consequences:

- Windows cannot have a fully separate store next to macOS: the main record is shared.
- The choice missing from section 2.4 is the best one: **do what macOS does.** Serve the real
  store and write every save back completely before answering "saved". Then sepOS and the file stay
  in step, so macOS should survive as well [A]. An empty store is the worse option and would be
  only a fallback after macOS is given up.
- This needs a writer for one file inside an APFS volume, safe against power loss. That is the main
  engineering risk.

**Revised outlook, not a verdict:**

| Goal | Outlook without the no-change limit |
|---|---|
| Key storage | Plausible. Decided by a test in which sks appears, a new P-256 key signs, survives a restart, and macOS still unlocks. |
| Touch ID | Open, and much harder. It needs working key storage first, then a user identity with its own secret in the SEP, the sensor session, and enrolment. The existing pairing must be used as it is. Enhanced Sign-in Security stays out of reach. |

**The possible loss is larger than macOS.** If the SEP state and the store no longer match, the
repair may be a DFU restore from a second Mac. That erases the whole internal disk, **Windows and
the m1n1 boot setup included** [P][A]. The sensor pairing is a separate case: a restore is not known
to repair it, so provisioning and unprovisioning stay forbidden in every case.

Needed before any hardware step: Pavel's yes to that worst case, a tested backup of Windows and the
boot setup, a copy of the xART store, a second Mac ready for DFU with enough free space for the
restore image, and the reviewed S2 design.
