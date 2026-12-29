# Pin 106 and the filter of the speaker guard

Question of the architect (2026-12-29): the AP GPIO filter in deny mode hides the interrupt pin of
the USB-C port controllers from Windows. Can one more row give Windows this pin only, and does the
speaker guard's promise still hold?

**Answer: yes, if the row is two registers with fixed bits, not "the pin".** The filter belongs to
the audio line. This page proposes; it changes nothing. All statements are from source; none was
tried on the machine.

Sources: m1n1 `da162d21` (`src/hv_apgpio_filter.[ch]`, `src/hv_apgpio_filter_hv.c`,
`src/hv_apple_audio_guard.[ch]`, `tests/hv_apgpio_filter_contract_test.py`), m1n1 `362cd61d` (guard
mark), the port driver (`drivers/apple-typec/hw/atc_hw.c`, `windows/src/own_port.c`), the ADT of
J313, the audio line's `AP_GPIO_INVENTORY.md` and `SPEAKER_SHEETS.md`.

## 1. What the filter hides today

The block is 1 MiB at 0x23C100000 with 212 pins. In deny mode Windows reaches **one word**:

| Register | Offset | Windows may |
|---|---|---|
| pin 195, keyboard power | 0x30C | read; write output mode and level only |
| all other pins, all interrupt status words, everything else | | read 0; writes are dropped and counted |

Count-only mode hides nothing, but then the guard refuses to release the speakers.

## 2. What the port driver does with the block

| Access | Register | When |
|---|---|---|
| read, write | pin word 0x1A8 (4 x 106) | mask and unmask |
| read, write one bit | status word 0x80C, bit 10 (group 0, pins 96 to 127) | every interrupt |
| read | the words of all other pins | each time the port starts: does another pin use group 0? |

With deny mode and **no** row this fails badly, not softly:

* the check of the other pins reads zeros and says "group is free";
* status reads 0, so the driver says "not mine" at every interrupt;
* after 1000 of those it masks the pin, but that write is dropped. If the pin is active and its line
  is routed, Windows is interrupted for ever.

That is why the build refuses `TYPEC_WINDOWS_PORTS` together with `APGPIO_FILTER_DENY`. So today
**one image cannot have both the speakers and the USB-C port under Windows.** The row removes this.

## 3. The row

| Register | Read | Write |
|---|---|---|
| 0x1A8 | the real word | only if all hold: mode is "interrupt while low" (3) or "off" (7); group is 0; input enable is 1; data is 0; every other bit is as in the hardware |
| 0x80C | bit 10 only, the rest 0 | bit 10 only. The word clears by writing 1, so the other bits are written as 0. Pins 104 and 108 (Touch ID) share this word |

Both only as aligned 32-bit accesses. A 64-bit write at 0x1A8 would also reach pin 107; the width
rule already refuses it.

Conditions around the row:

1. **Source of the number.** Pin and group come from the device tree (`hpmBusManager` interrupt),
   as in the driver's table. The row is refused if the pin is 181 (amplifier shutdown), 195, or
   outside the block. Today the configuration does not know 181 at all; it should.
2. **One owner.** The row exists only with `TYPEC_WINDOWS_PORTS`. The older plan gave pin 106 to
   m1n1 (`el2_pin`, now unused). Row and `el2_pin` together must be refused.
3. **The check of the other pins moves to m1n1.** Windows reads zeros there, so m1n1 makes the
   check when it installs the filter, and leaves the row out if another pin uses group 0 for
   interrupts. Afterwards the answer cannot change, because Windows cannot write those words.
4. **Without the row, no interrupt line.** If the row is refused, m1n1 must not route line 190.
   The driver must then read the port once per second. It cannot see this case yet (section 5).

## 4. Does the guard's promise hold?

The promise: while the filter denies, Windows has no way to raise pin 181 (word 0x2D4). The guard
releases the speakers only then.

| Way to break it | With the row |
|---|---|
| write 0x2D4 directly | still dropped: the row matches two exact offsets |
| a wide or unaligned write that reaches 0x2D4 | refused by the width rule |
| a wrong device tree names pin 181 | refused by condition 1 |
| writing the pin word or status of pin 106 changes pin 181 | no: each pin has its own word (Asahi `pinctrl-apple-gpio.c`), and the status word only clears events |
| the hook is taken off the block | unchanged: the guard checks that the whole block is still hooked, and the row keeps the hook on all of it |
| the port's interrupts delay the guard | about 7 trapped accesses for each event of the port, each one register access. The guard has its own time limits and drives the pin low when it is late. **Not measured** |

So the promise holds. One thing must be said in the code: `hv_apgpio_filter_deny_active()` proves
that the hook is in place, **not what the hook lets through**. Today the list is one word and a test
pins it. With a second row the test must prove that no allowed offset or bit reaches pin 181.

## 5. Work, and whose

| Owner | Work |
|---|---|
| audio line | the row in `hv_apgpio_filter.[ch]`, off by default; refuse 181; check of group 0 at install |
| audio line | `hv_apgpio_filter_contract_test.py` allows exactly one word today and must be changed with it |
| this line | then remove the build refusal of ports + deny; route line 190 only with the row |
| this line | after the review: the port driver writes its pin word and reads it back. If it does not hold, it does not use the pin and reads the port once per second |

Tests the row needs, each seen failing first: every one of the 212 pin words except 106 and 195 is
dropped; every bit of 0x1A8 outside the table is refused; a write of all ones to 0x80C changes only
bit 10; 8, 16 and 64 bit accesses are refused; pin 181 as the row's pin is refused; without
`TYPEC_WINDOWS_PORTS` the image is the same byte for byte.

First check on the machine, before the speakers are ever released in such an image: the audio
line's step L3 (a deliberate write to pin 181 is refused and counted), with the port in use.

## 6. Open

* What iBoot leaves in the word of pin 106 is not recorded. It decides whether the line can be
  active before the driver starts.
* Until the row exists, an image has either the speakers or the port. For the first check of the
  external monitor that is enough.
