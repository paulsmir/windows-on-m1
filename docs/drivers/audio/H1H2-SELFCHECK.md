# H1/H2 self-check against the driver as built (2026-11-17)

Package: AppleAudio 0.1.11.0, sys 87952cf4, built from commit 41038e54. `git diff --quiet 41038e54 HEAD --
drivers/audio/windows drivers/audio/common` passes, so the source read here is the built source.
Codec register names below are for the bench; the operator card has none.

## 1. The first thing the driver does to the codec after install

Order from source (`pnputil /add-driver ... /install` -> PnP start):

1. `AaEvtPrepareHardware` (device.c:42). Evaluates ACPI AMID and fails closed on an unknown machine or
   `speakers_enabled`. Checks the six `_CRS` ranges and two IRQs against the machine table and maps
   them. No device access. Model PREPARE_HW is bookkeeping only: PROBE needs D0.
2. `AaEvtD0Entry` (device.c:133). `AaI2cInit` (i2c.c:18) writes three I2C3 *controller* registers
   (IMASK 0, CTL, SMSTA clear). Nothing reaches the codec yet.
3. Model D0_ENTRY -> action PROBE (dev_model.c AaModelNext step 1) -> `AaHeadphoneProbe`
   (headphone.c:32):
   - **First codec transaction:** the page-select write (register 0x00 = 0x10; `CodecPage` was reset
     to 0xff). Then three reads: DEVID_AB/CD/E (0x1001-0x1003) at I2C address 0x48.
     - A NAK or timeout returns the I2C status.
     - An id other than 0x42a83 returns STATUS_DEVICE_CONFIGURATION_ERROR.
     - Either way the device shows Code 10 and **no codec register has been written** (only the
       page byte).
   - **First codec state write:** the init plan (codecs.c:58):
     - PWR_CTL1 = every block powered down (ASP DAO/DAI, mixer, EQ, HP, ADC), global power on;
     - ASP clock and frame config;
     - HP_CTL MUTE_A/B set.
   - Mixer A/B -> code 0x3f, mute (`AaHeadphoneMixerMute`; it does not rely on the reset default).
   - Tip-sense init plan, then one jack read. Only if the jack is already plugged: headset type
     detection (mic bias ramp, detection, bias off unless a mic is found). The headphone amplifier
     stays powered down throughout.
4. `AaEvtD0EntryPostInterruptsEnabled`: model POST_IRQ. With no stream, the model lists no action.
5. The jack poll (500 ms) only reads tip sense. On plug it runs headset detection; on unplug, bias
   off.

Before install, the codec is at its reset defaults: A1 action 7 releases reset and writes nothing
else.

## 2. No path produces output before Pavel starts the tone

Output needs **both** of these. Each is reachable only from an ACX render stream that a Windows
client opened:

- **HP amplifier powered and output unmuted:** `plan_unmute` (codecs.c:128) clears HP PDN and
  MUTE_A/B. Its only caller is `LinkAcquire` (headphone.c:105) <- model FSM_PREPARE <- ACX stream
  prepare (circuit.c:492).
- **Mixer above mute:** the only mixer writer is `Cs42l83PlanMixerRamp` (codecs.c:202-203), reached
  only through `MixerRamp`. Its two callers are:
  - mute (headphone.c:83);
  - the ramp in `HwStart` (headphone.c:241) <- model FSM_START. The model issues that only on ACX Run
    (circuit.c:505), with mapped packets, the DART on and the IRQ connected. The ramp runs after the
    ADMAC and SERDES carry DMA data.

PnP start, D0 entry, POST_IRQ, the jack poll and headset detection call neither. A stream that is
prepared but not running has the HP powered but the mixer at mute and no data.

**The level ceiling holds on every path:**
- The ramp target is `AaHpTargetDb(VolumeDbX100 = -2000, hp_max_db = -20)` = -20 dB.
- `VolumeDbX100` is written only in driver.c:58. The driver exposes no volume or mute KS node, so the
  Windows slider is software volume in the audio engine and can only attenuate.

**The one real exposure is not a driver path.** Any Windows render client on the "Headphones"
endpoint (system and notification sounds, another app) produces output through the same route as the
tone. That is possible whenever the jack is plugged, so in H1 and from the plug-in in H2 onward.

Worst case: a 0 dBFS Windows sound -> -20 dBFS at the DAC. That is **20 dB above the H2 tone**
(-20 dBFS tone + -20 dB mixer = -40 dBFS), before the shared Windows volume.

Hence hearing rule 1 on the operator card: headphones never on the ears unless a tone is announced.
Bench option, not done here because it changes a guest setting: set the interactive user's sound
scheme to "No Sounds" before H1, and restore it after the session.

With the jack unplugged, the endpoint is unplugged and Windows opens no stream on it.

## 3. Things H1/H2 can show that are not failures

- A faint click on plug-in. Headset detection drives the mic bias ring with a slow ramp; the HP
  amplifier is off.
- A soft click at tone start. Prepare powers the HP amplifier with the mixer at mute, then the ramp
  starts at mute. The sheet asks about clicks; a loud pop is a failure.

## 4. Unchanged by tonight's m1n1 base change

AppleAudio does not depend on the m1n1 build: the MMIO ranges, GSIVs 963/964 and the DART stream
come from the machine table and `_CRS`. The precondition still stands: never boot MUAUD004 with
AppleAudio installed on an m1n1 without the A1 platform plan.
