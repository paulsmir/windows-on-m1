/* SPDX-License-Identifier: MIT */
#include "atc_hw.h"

#include <string.h>

static void Mask(const ATC_IO *io, ATC_BLOCK block, uint32_t offset,
                 uint32_t clear, uint32_t set) {
  io->Write32(io->Context, block, offset,
              (io->Read32(io->Context, block, offset) & ~clear) | set);
}

/* True once (register & mask) == value. */
static bool Poll(const ATC_IO *io, ATC_BLOCK block, uint32_t offset,
                 uint32_t mask, uint32_t value, uint32_t step, uint32_t limit) {
  uint32_t spent;

  for (spent = 0;; spent += step) {
    if ((io->Read32(io->Context, block, offset) & mask) == value)
      return true;
    if (spent >= limit)
      return false;
    io->Delay(io->Context, step);
  }
}

/* ---- I2C ------------------------------------------------------------------ */

#define I2C_TX 0x00u
#define TX_START (1u << 8)
#define TX_STOP (1u << 9)
#define TX_READ (1u << 10)
#define I2C_RX 0x04u
#define RX_EMPTY (1u << 8)
#define I2C_STATUS 0x14u
#define STATUS_BUSY (1u << 28)
#define I2C_CONTROL 0x1cu
#define CONTROL_CLEAR (1u << 9 | 1u << 10)
#define I2C_STEP 10u
#define I2C_LIMIT 50000u

static bool I2cIdle(const ATC_IO *io) {
  return Poll(io, AtcBlockI2c, I2C_STATUS, STATUS_BUSY, 0, I2C_STEP, I2C_LIMIT);
}

static bool I2cBegin(const ATC_IO *io, uint8_t address, uint8_t reg) {
  if (!I2cIdle(io))
    return false;
  Mask(io, AtcBlockI2c, I2C_CONTROL, 0, CONTROL_CLEAR);
  io->Write32(io->Context, AtcBlockI2c, I2C_STATUS, 0xffffffffu);
  io->Write32(io->Context, AtcBlockI2c, I2C_TX,
              TX_START | (uint32_t)address << 1);
  io->Write32(io->Context, AtcBlockI2c, I2C_TX, reg);
  return true;
}

static bool I2cByte(const ATC_IO *io, uint8_t *byte) {
  uint32_t spent, value;

  for (spent = 0;; spent += I2C_STEP) {
    value = io->Read32(io->Context, AtcBlockI2c, I2C_RX);
    if (!(value & RX_EMPTY))
      break;
    if (spent >= I2C_LIMIT)
      return false;
    io->Delay(io->Context, I2C_STEP);
  }
  *byte = (uint8_t)value;
  return true;
}

bool AtcI2cRead(const ATC_IO *io, uint8_t address, uint8_t reg, uint8_t *data,
                size_t size) {
  uint8_t length;
  size_t i;

  if (size == 0 || size > AXD_HPM_MAX_DATA || !I2cBegin(io, address, reg))
    return false;
  io->Write32(io->Context, AtcBlockI2c, I2C_TX,
              TX_START | (uint32_t)address << 1 | 1u);
  io->Write32(io->Context, AtcBlockI2c, I2C_TX,
              TX_READ | TX_STOP | (uint32_t)(size + 1u));
  /* The first byte says how much the controller has. */
  if (!I2cByte(io, &length) || length < size)
    goto failed;
  for (i = 0; i < size; i++)
    if (!I2cByte(io, &data[i]))
      goto failed;
  return I2cIdle(io);

failed:
  memset(data, 0, size);
  (void)I2cIdle(io);
  return false;
}

bool AtcI2cWrite(const ATC_IO *io, uint8_t address, uint8_t reg,
                 const uint8_t *data, size_t size) {
  size_t i;

  if (size == 0 || size > AXD_HPM_MAX_DATA || !I2cBegin(io, address, reg))
    return false;
  io->Write32(io->Context, AtcBlockI2c, I2C_TX, (uint32_t)size);
  for (i = 0; i < size; i++)
    io->Write32(io->Context, AtcBlockI2c, I2C_TX,
                data[i] | (i + 1u == size ? TX_STOP : 0));
  return I2cIdle(io);
}

/* ---- port controller ------------------------------------------------------- */

#define COMMAND_POLLS 5000u /* half a second */

static bool Command(const ATC_IO *io, uint8_t address, const char name[4],
                    const uint8_t *input, size_t size) {
  AXD_HPM_CMD cmd;
  AXD_HPM_IO op;

  memset(&cmd, 0, sizeof(cmd));
  if (AxdHpmCmdStart(&cmd, name, input, size, 0, COMMAND_POLLS) != AxdHpmOk)
    return false;
  while (AxdHpmCmdNext(&cmd, &op)) {
    uint8_t data[AXD_HPM_MAX_DATA];
    bool ok = true;

    if (op.Kind == AxdHpmIoDelay)
      io->Delay(io->Context, op.DelayUs);
    else if (op.Kind == AxdHpmIoWrite)
      ok = AtcI2cWrite(io, address, op.Register, op.WriteData, op.Length);
    else
      ok = AtcI2cRead(io, address, op.Register, data, op.Length);
    AxdHpmCmdComplete(&cmd, ok, data, op.Length);
  }
  return cmd.State == AxdHpmCmdDone;
}

static bool Active(const ATC_IO *io, uint8_t address) {
  uint8_t state;

  return AtcI2cRead(io, address, AXD_HPM_REG_POWER_STATE, &state, 1) &&
         state == AXD_HPM_POWER_STATE_S0;
}

static bool WidthOk(const AXD_HPM_PROFILE *profile) {
  return profile->IrqWidth != 0 && profile->IrqWidth <= AXD_HPM_IRQ_WIDTH;
}

bool AtcControllerStart(const ATC_IO *io, uint8_t address,
                        const AXD_HPM_PROFILE *profile) {
  uint8_t mask[AXD_HPM_IRQ_WIDTH] = {0}, back[AXD_HPM_IRQ_WIDTH];
  const uint8_t active = AXD_HPM_POWER_STATE_S0;

  if (!WidthOk(profile))
    return false;
  if (!Active(io, address) &&
      (!Command(io, address, "SSPS", &active, 1) || !Active(io, address)))
    return false;
  AxdHpmIrqSet(mask, profile->IntPlug);
  AxdHpmIrqSet(mask, profile->IntPowerStatus);
  AxdHpmIrqSet(mask, profile->IntDataStatus);
  return AtcI2cWrite(io, address, AXD_HPM_REG_INT_MASK1, mask,
                     profile->IrqWidth) &&
         AtcI2cRead(io, address, AXD_HPM_REG_INT_MASK1, back,
                    profile->IrqWidth) &&
         memcmp(mask, back, profile->IrqWidth) == 0;
}

bool AtcControllerStop(const ATC_IO *io, uint8_t address,
                       const AXD_HPM_PROFILE *profile) {
  const uint8_t none[AXD_HPM_IRQ_WIDTH] = {0};

  return WidthOk(profile) && AtcI2cWrite(io, address, AXD_HPM_REG_INT_MASK1,
                                         none, profile->IrqWidth);
}

static bool ReadEvents(const ATC_IO *io, uint8_t address,
                       const AXD_HPM_PROFILE *profile, uint8_t *events,
                       bool *any) {
  uint32_t i;

  memset(events, 0, AXD_HPM_IRQ_WIDTH);
  *any = false;
  if (!WidthOk(profile) || !AtcI2cRead(io, address, AXD_HPM_REG_INT_EVENT1,
                                       events, profile->IrqWidth))
    return false;
  for (i = 0; i < profile->IrqWidth; i++)
    *any = *any || events[i] != 0;
  return true;
}

bool AtcControllerPending(const ATC_IO *io, uint8_t address,
                          const AXD_HPM_PROFILE *profile, bool *pending) {
  uint8_t events[AXD_HPM_IRQ_WIDTH], mask[AXD_HPM_IRQ_WIDTH];
  uint8_t both[AXD_HPM_IRQ_WIDTH];

  memset(mask, 0, sizeof(mask));
  if (!ReadEvents(io, address, profile, events, pending))
    return false;
  if (!*pending)
    return true;
  if (!AtcI2cRead(io, address, AXD_HPM_REG_INT_MASK1, mask, profile->IrqWidth))
    return false;
  *pending = AxdHpmIrqPending(events, mask, both);
  return true;
}

static uint32_t Word(const uint8_t *p) {
  return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
         (uint32_t)p[3] << 24;
}

bool AtcControllerRead(const ATC_IO *io, uint8_t address,
                       const AXD_HPM_PROFILE *profile, uint32_t *status,
                       uint32_t *dataStatus, bool *plugEvent, bool *dataEvent,
                       bool *anyEvent) {
  uint8_t events[AXD_HPM_IRQ_WIDTH], word[4];

  *plugEvent = *dataEvent = false;
  if (!ReadEvents(io, address, profile, events, anyEvent))
    return false;
  /* Before the clearing: valid also when something fails after it. */
  *plugEvent = AxdHpmIrqTest(events, profile->IntPlug);
  *dataEvent = AxdHpmIrqTest(events, profile->IntDataStatus);
  if (*anyEvent && !AtcI2cWrite(io, address, AXD_HPM_REG_INT_CLEAR1, events,
                          profile->IrqWidth))
    return false;
  if (!AtcI2cRead(io, address, AXD_HPM_REG_STATUS, word, sizeof(word)))
    return false;
  *status = Word(word);
  if (!AtcI2cRead(io, address, AXD_HPM_REG_DATA_STATUS, word, sizeof(word)))
    return false;
  *dataStatus = Word(word);
  return true;
}

/* ---- interrupt pin --------------------------------------------------------- */

#define PIN(pin) (4u * (pin))
#define PIN_DATA (1u << 0)
#define PIN_MODE (7u << 1)
#define MODE_OUTPUT (1u << 1)
#define MODE_LOW (3u << 1) /* interrupt while low */
#define MODE_OFF (7u << 1) /* input without interrupt */
#define PIN_INPUT (1u << 9)
#define PIN_GROUP (7u << 16)
#define GROUP(group) ((group) << 16)
#define PIN_STATUS(pin, group) (0x800u + 0x40u * (group) + 4u * ((pin) >> 5))

bool AtcPinGroupFree(const ATC_IO *io, uint32_t count, uint32_t pin,
                     uint32_t group) {
  uint32_t i;

  for (i = 0; i < count; i++) {
    uint32_t value, mode;

    if (i == pin)
      continue;
    value = io->Read32(io->Context, AtcBlockPins, PIN(i));
    mode = value & PIN_MODE;
    if ((value & PIN_GROUP) == GROUP(group) && mode > MODE_OUTPUT &&
        mode != MODE_OFF)
      return false;
  }
  return true;
}

void AtcPinSet(const ATC_IO *io, uint32_t pin, uint32_t group, bool enable) {
  Mask(io, AtcBlockPins, PIN(pin), PIN_DATA | PIN_MODE | PIN_GROUP,
       PIN_INPUT | GROUP(group) | (enable ? MODE_LOW : MODE_OFF));
}

bool AtcPinFired(const ATC_IO *io, uint32_t pin, uint32_t group) {
  return (io->Read32(io->Context, AtcBlockPins, PIN_STATUS(pin, group)) &
          1u << (pin & 31u)) != 0;
}

void AtcPinClear(const ATC_IO *io, uint32_t pin, uint32_t group) {
  io->Write32(io->Context, AtcBlockPins, PIN_STATUS(pin, group),
              1u << (pin & 31u));
}

/* ---- display crossbar ------------------------------------------------------ */

/* One bit per input, except where noted.  "Gate": set = clock stopped. */
#define IN_WRITE_CLOCK 0x000u
#define IN_WRITE_GATE 0x004u
#define IN_WRITE_ENABLE 0x008u
#define IN_READ_CLOCK 0x020u
#define IN_READ_GATE 0x028u
#define IN_READ_ENABLE 0x02cu /* bit 2 * input */
#define OUT_CLOCK 0x040u      /* one bit per output */
#define OUT_GATE 0x048u
#define OUT_ENABLE 0x04cu
#define IN_ON 0x050u
#define SELECT 0x060u /* two fields of 4 bits per output */
#define OUT_ON 0x070u
#define TUNABLE 0xc00u

const ATC_CROSSBAR_ROW AtcCrossbarT8103 = {2, 0};

static const uint8_t OutputBit[ATC_CROSSBAR_OUTPUTS] = {8, 0, 4};
static const uint8_t SelectShift[ATC_CROSSBAR_OUTPUTS][2] = {
    {20, 8}, {12, 0}, {16, 4}};

static void XbarMask(const ATC_IO *io, uint32_t offset, uint32_t clear,
                     uint32_t set) {
  Mask(io, AtcBlockCrossbar, offset, clear, set);
}

static bool XbarOk(const ATC_CROSSBAR_ROW *row, uint32_t output,
                   uint32_t previous) {
  return output < ATC_CROSSBAR_OUTPUTS && row->Inputs <= 16u &&
         (previous == ATC_CROSSBAR_NONE || previous < row->Inputs);
}

/* The output, then what fed it. */
static void XbarStop(const ATC_IO *io, uint32_t output, uint32_t previous) {
  uint32_t out = 1u << OutputBit[output];

  XbarMask(io, OUT_GATE, 0, out);
  XbarMask(io, OUT_ENABLE, out, 0);
  XbarMask(io, OUT_CLOCK, out, 0);
  XbarMask(io, OUT_ON, out, 0);
  if (previous != ATC_CROSSBAR_NONE) {
    uint32_t in = 1u << previous;

    XbarMask(io, IN_WRITE_GATE, 0, in);
    XbarMask(io, IN_READ_GATE, 0, in);
    XbarMask(io, IN_WRITE_ENABLE, in, 0);
    XbarMask(io, IN_READ_ENABLE, 1u << (2u * previous), 0);
    XbarMask(io, IN_WRITE_CLOCK, in, 0);
    XbarMask(io, IN_READ_CLOCK, in, 0);
    XbarMask(io, IN_ON, in, 0);
  }
}

static void XbarSelect(const ATC_IO *io, uint32_t output, uint32_t input) {
  uint32_t first = SelectShift[output][0], second = SelectShift[output][1];

  XbarMask(io, SELECT, 0xfu << first | 0xfu << second,
           input << first | input << second);
}

bool AtcCrossbarConnect(const ATC_IO *io, const ATC_CROSSBAR_ROW *row,
                        uint32_t output, uint32_t input, uint32_t previous) {
  uint32_t out, in;

  if (!XbarOk(row, output, previous) || input >= row->Inputs)
    return false;
  out = 1u << OutputBit[output];
  in = 1u << input;
  io->Write32(io->Context, AtcBlockCrossbar, TUNABLE, row->Tunable);
  XbarStop(io, output, previous);
  XbarSelect(io, output, input);
  XbarMask(io, IN_WRITE_GATE, in, 0);
  XbarMask(io, IN_READ_GATE, in, 0);
  XbarMask(io, OUT_GATE, out, 0);
  XbarMask(io, IN_WRITE_ENABLE, 0, in);
  XbarMask(io, IN_READ_ENABLE, 0, 1u << (2u * input));
  XbarMask(io, OUT_ENABLE, 0, out);
  XbarMask(io, IN_WRITE_CLOCK, 0, in);
  XbarMask(io, IN_READ_CLOCK, 0, in);
  XbarMask(io, OUT_CLOCK, 0, out);
  XbarMask(io, OUT_ON, 0, out);
  XbarMask(io, IN_ON, 0, in);
  /* Without this pause of the read clock the link does not come up. */
  XbarMask(io, IN_READ_CLOCK, in, 0);
  io->Delay(io->Context, 10);
  XbarMask(io, IN_READ_CLOCK, 0, in);
  return (io->Read32(io->Context, AtcBlockCrossbar, OUT_ON) & out) != 0;
}

bool AtcCrossbarDisconnect(const ATC_IO *io, const ATC_CROSSBAR_ROW *row,
                           uint32_t output, uint32_t previous) {
  if (!XbarOk(row, output, previous))
    return false;
  XbarStop(io, output, previous);
  XbarSelect(io, output, 0);
  return (io->Read32(io->Context, AtcBlockCrossbar, OUT_ON) &
          1u << OutputBit[output]) == 0;
}

/* ---- USB controller --------------------------------------------------------- */

#define CORE_CONTROL 0xc110u
#define CONTROL_NO_CLOCK_GATING (1u << 0)
#define CONTROL_NO_SCRAMBLE (1u << 3)
#define CONTROL_SCALE_DOWN (3u << 4)
#define CONTROL_ROLE (3u << 12)
#define CONTROL_ROLE_HOST (1u << 12)
#define CONTROL_U2_RESET_ECN (1u << 16)
#define CORE_ID 0xc120u
#define ID_PRODUCT 0x5533u
#define ID_RELEASE_190A 0x190au
#define CORE_PARAMETERS1 0xc144u
#define USB2_PHY 0xc200u
#define USB2_SUSPEND (1u << 6)
#define USB3_PIPE 0xc2c0u
#define USB3_SUSPEND (1u << 17)
#define DEVICE_CONTROL 0xc704u
#define DEVICE_RESET (1u << 30)
/* Apple's own registers; the values are those that macOS writes. */
#define APPLE_LFPS 0xcd38u
#define APPLE_LFPS_VALUE 0x0f800f80u
#define APPLE_BANDWIDTH 0xcd3cu
#define APPLE_BANDWIDTH_VALUE 0x0fc00fc0u
#define APPLE_LINK_TIMER 0xcd40u
#define APPLE_LINK_TIMER_MASK 0x00ffffffu
#define APPLE_LINK_TIMER_VALUE 0x00140a10u
#define CORE_RESET_LIMIT 100000u

#define PIPE_RESET 0x1cu
#define PIPE_RESET_RELEASED (1u << 0)

bool AtcUsbReleased(const ATC_IO *io) {
  return (io->Read32(io->Context, AtcBlockPipe, PIPE_RESET) &
          PIPE_RESET_RELEASED) != 0;
}

bool AtcUsbStartHost(const ATC_IO *io) {
  uint32_t id = io->Read32(io->Context, AtcBlockUsb, CORE_ID);
  uint32_t parameters, clear, set = 0;

  if (id >> 16 != ID_PRODUCT)
    return false;
  parameters = io->Read32(io->Context, AtcBlockUsb, CORE_PARAMETERS1);
  Mask(io, AtcBlockUsb, DEVICE_CONTROL, 0, DEVICE_RESET);
  if (!Poll(io, AtcBlockUsb, DEVICE_CONTROL, DEVICE_RESET, 0, 10,
            CORE_RESET_LIMIT))
    return false;
  clear = CONTROL_SCALE_DOWN | CONTROL_NO_SCRAMBLE;
  if ((parameters >> 24 & 3u) == 1u)
    clear |= CONTROL_NO_CLOCK_GATING;
  if ((id & 0xffffu) < ID_RELEASE_190A)
    set = CONTROL_U2_RESET_ECN;
  Mask(io, AtcBlockUsb, CORE_CONTROL, clear, set);
  io->Write32(io->Context, AtcBlockUsb, APPLE_LFPS, APPLE_LFPS_VALUE);
  io->Write32(io->Context, AtcBlockUsb, APPLE_BANDWIDTH, APPLE_BANDWIDTH_VALUE);
  Mask(io, AtcBlockUsb, APPLE_LINK_TIMER, APPLE_LINK_TIMER_MASK,
       APPLE_LINK_TIMER_VALUE);
  Mask(io, AtcBlockUsb, CORE_CONTROL, CONTROL_ROLE, CONTROL_ROLE_HOST);
  /* Needed before the PHY can switch the USB 3 lanes to the controller. */
  Mask(io, AtcBlockUsb, USB2_PHY, 0, USB2_SUSPEND);
  Mask(io, AtcBlockUsb, USB3_PIPE, 0, USB3_SUSPEND);
  return (io->Read32(io->Context, AtcBlockUsb, CORE_CONTROL) & CONTROL_ROLE) ==
         CONTROL_ROLE_HOST;
}

void AtcUsbStop(const ATC_IO *io) {
  Mask(io, AtcBlockUsb, USB2_PHY, 0, USB2_SUSPEND);
  Mask(io, AtcBlockUsb, USB3_PIPE, 0, USB3_SUSPEND);
}

/* xHCI 1.2: 5.3.1 CAPLENGTH, 5.4.1 USBCMD, 5.4.2 USBSTS. */
#define XHCI_RUN (1u << 0)
#define XHCI_HALTED (1u << 0)

static bool XhciCommand(const ATC_IO *io, uint32_t *offset) {
  *offset = io->Read32(io->Context, AtcBlockUsb, 0) & 0xffu;
  return *offset >= 0x20u && *offset % 4u == 0 && *offset != 0xffu;
}

bool AtcXhciHalted(const ATC_IO *io) {
  uint32_t command;

  return XhciCommand(io, &command) &&
         (io->Read32(io->Context, AtcBlockUsb, command) & XHCI_RUN) == 0 &&
         (io->Read32(io->Context, AtcBlockUsb, command + 4u) & XHCI_HALTED) !=
             0;
}

void AtcXhciStop(const ATC_IO *io) {
  uint32_t command;

  if (XhciCommand(io, &command))
    Mask(io, AtcBlockUsb, command, XHCI_RUN, 0);
}
