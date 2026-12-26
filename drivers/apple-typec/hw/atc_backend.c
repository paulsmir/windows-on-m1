/* SPDX-License-Identifier: MIT */
#include "atc_backend.h"

#include <string.h>

#define FOUR_GIB 0x100000000ull
#define DART_STREAMS 16u
#define HALT_TRIES 100u /* milliseconds; the specification allows 16 */

/* ---- DART ----------------------------------------------------------------- */

static bool AllocateTable(void *context, uint64_t **table, uint64_t *physical) {
  ATC_BACKEND *b = context;

  return b->Config.Os->AllocatePage(b->Config.OsContext, table, physical);
}
static void FreeTable(void *context, uint64_t *table, uint64_t physical) {
  ATC_BACKEND *b = context;

  b->Config.Os->FreePage(b->Config.OsContext, table, physical);
}
/* Tables are complete before a DART gets them, and never change afterwards. */
static bool NothingToInvalidate(void *context) {
  return !((ATC_BACKEND *)context)->DartWritten;
}
static uint64_t *NoFirmwareTable(void *context, uint64_t physical) {
  (void)context;
  (void)physical;
  return NULL;
}
static const DCP_DART_OPS DartOps = {NoFirmwareTable, AllocateTable, FreeTable,
                                     NothingToInvalidate};

bool AtcBackendInit(ATC_BACKEND *b, const ATC_BACKEND_CONFIG *config) {
  uint64_t *root;

  memset(b, 0, sizeof(*b));
  b->Config = *config;
  b->Input = ATC_CROSSBAR_NONE;
  if (config->Port->Owner != AtcOwnerWindows ||
      !AtcTableRows(config->Port, &b->Rows))
    return false;
  AtcTableTunables(config->Table, config->Port, &b->Tunables);
  b->Phy = atcphy_create("port", config->Port->Phy, &b->Config.Phy,
                         &b->Tunables);
  if (b->Phy == NULL)
    return false;
  if (!config->Os->AllocatePage(config->OsContext, &root, &b->Root)) {
    atcphy_destroy(b->Phy);
    b->Phy = NULL;
    return false;
  }
  DcpDartInit(&b->Dart, b->Rows.Dart, &DartOps, b, 0, FOUR_GIB);
  b->Dart.Root[0] = root;
  return true;
}

bool AtcBackendAddMemory(ATC_BACKEND *b, uint64_t start, uint64_t size) {
  uint64_t end = start + size;

  if (b->DartWritten || end < start)
    return false;
  if (start >= FOUR_GIB || size == 0)
    return true;
  if (end > FOUR_GIB)
    end = FOUR_GIB;
  start &= ~(uint64_t)(DCP_DART_PAGE - 1u);
  end = (end + DCP_DART_PAGE - 1u) & ~(uint64_t)(DCP_DART_PAGE - 1u);
  while (start < end) {
    DCP_DART_RANGE range = {0};
    uint32_t added;

    range.Address = start;
    range.Size = AtcTableTranslate(b->Config.Table, start, end - start,
                                   &range.Physical);
    /* A page may be shared with the previous piece: ensure, not map. */
    if (range.Size == 0 ||
        DcpDartEnsure(&b->Dart, &range, 1, &added) != DcpOk)
      return false;
    start += range.Size;
  }
  return true;
}

/* Our stream translates, all others reach nothing. */
static bool SetDart(ATC_BACKEND *b, uint32_t index, bool on) {
  const DCP_IO *io = &b->Config.DartIo[index];
  uint32_t ours = b->Config.Port->DartStream[index], stream;
  bool ok = true;

  for (stream = 0; stream < DART_STREAMS; stream++)
    if (stream != ours || !on)
      ok = DcpHwClearDart(io, DcpBlockDisplayDart, stream) == DcpOk && ok;
  if (on && ok)
    ok = DcpHwSetDart(io, DcpBlockDisplayDart, ours, &b->Root, 1) == DcpOk;
  return ok;
}

bool AtcBackendDartReady(ATC_BACKEND *b) {
  uint32_t i;

  if (b->Dart.TableCount == 0)
    return false; /* no memory was added */
  b->DartWritten = b->DartOpen = true;
  for (i = 0; i < ATC_DARTS; i++)
    if (!SetDart(b, i, true))
      return false;
  return true;
}

bool AtcBackendDartClose(ATC_BACKEND *b) {
  uint32_t i;
  bool ok = true;

  if (b->DartWritten)
    for (i = 0; i < ATC_DARTS; i++)
      ok = SetDart(b, i, false) && ok;
  b->DartOpen = b->DartOpen && !ok;
  return ok;
}

bool AtcBackendFree(ATC_BACKEND *b) {
  if (b->Phy == NULL)
    return true;
  atcphy_destroy(b->Phy);
  b->Phy = NULL;
  if (b->DartOpen)
    return false;
  b->DartWritten = false;
  if (DcpDartRelease(&b->Dart) != DcpOk)
    return false;
  b->Config.Os->FreePage(b->Config.OsContext, b->Dart.Root[0], b->Root);
  b->Dart.Root[0] = NULL;
  return true;
}

/* ---- PHY and USB controller ------------------------------------------------ */

bool AtcBackendPhySet(ATC_BACKEND *b, AXD_PHY_MODE mode, bool flipped) {
  static const atcphy_mode_t modes[] = {
      [AxdPhyOff] = ATCPHY_MODE_OFF,
      [AxdPhyUsb2] = ATCPHY_MODE_USB2,
      [AxdPhyUsb3] = ATCPHY_MODE_USB3,
      [AxdPhyUsb3Dp2] = ATCPHY_MODE_USB3_DP,
      [AxdPhyDp4] = ATCPHY_MODE_DP,
  };

  if ((uint32_t)mode >= sizeof(modes) / sizeof(modes[0]) || b->Released ||
      (mode != AxdPhyOff && modes[mode] == ATCPHY_MODE_OFF))
    return false;
  if (mode == AxdPhyOff) {
    /* A set-up that failed half way leaves the PHY's own notion at "off";
     * the full sequence does not ask it. */
    atcphy_reset_to_off(b->Phy);
    return atcphy_set_mode(b->Phy, ATCPHY_MODE_OFF, false) == 0;
  }
  return atcphy_set_mode(b->Phy, modes[mode], flipped) == 0;
}

/* Order: Asahi dwc3-apple.c (read for behaviour), m1n1 hv_usb_typec. */
bool AtcBackendUsbUp(ATC_BACKEND *b, bool superSpeed) {
  /* While the controller is in reset, or it takes effect one start later. */
  if (atcphy_usb2_set_mode(b->Phy, true) != 0)
    return false;
  atcphy_dwc3_reset_deassert(b->Phy);
  b->Released = true;
  if (!AtcUsbStartHost(&b->Config.Io))
    return false;
  /* Needs a running core.  Without USB 3 the PIPE goes to the dummy. */
  (void)superSpeed; /* the PHY knows it from its mode */
  return atcphy_usb3_set_mode(b->Phy, true) == 0;
}

void AtcBackendUsbDown(ATC_BACKEND *b) {
  if (!b->Released)
    return; /* registers of a controller in reset must not be touched */
  AtcUsbStop(&b->Config.Io);
  /* The PIPE leaves the USB 3 PHY while the core still runs; then the reset. */
  (void)atcphy_usb3_power_off(b->Phy);
  atcphy_dwc3_reset_assert(b->Phy);
  b->Released = false;
}

bool AtcBackendXhciHalted(ATC_BACKEND *b) {
  return b->Released && AtcXhciHalted(&b->Config.Io);
}

void AtcBackendXhciStop(ATC_BACKEND *b) {
  if (b->Released)
    AtcXhciStop(&b->Config.Io);
}

bool AtcBackendTakeOver(ATC_BACKEND *b) {
  const ATC_IO *io = &b->Config.Io;
  uint32_t i;

  b->Released = AtcUsbReleased(io);
  if (b->Released && !AtcXhciHalted(io)) {
    AtcXhciStop(io);
    for (i = 0; !AtcXhciHalted(io); i++) {
      if (i == HALT_TRIES)
        return false;
      io->Delay(io->Context, 1000);
    }
  }
  /* Its routes, if any, end before the PHY does. */
  for (i = 0; i < ATC_CROSSBAR_OUTPUTS; i++)
    (void)AtcCrossbarDisconnect(io, b->Rows.Crossbar, i, ATC_CROSSBAR_NONE);
  b->Input = ATC_CROSSBAR_NONE;
  AtcBackendUsbDown(b);
  return AtcBackendPhySet(b, AxdPhyOff, false);
}

/* ---- display ---------------------------------------------------------------- */

bool AtcBackendRoute(ATC_BACKEND *b, uint32_t pipe) {
  uint32_t input;

  if (pipe >= ATC_TABLE_MAX_PIPES || b->Input != ATC_CROSSBAR_NONE)
    return false;
  input = b->Config.Port->PipeInput[pipe]; /* "none" is refused below */
  if (!AtcCrossbarConnect(&b->Config.Io, b->Rows.Crossbar, ATC_CROSSBAR_PHY,
                          input, ATC_CROSSBAR_NONE)) {
    (void)AtcCrossbarDisconnect(&b->Config.Io, b->Rows.Crossbar,
                                ATC_CROSSBAR_PHY, input);
    return false;
  }
  b->Input = input;
  return true;
}

void AtcBackendUnroute(ATC_BACKEND *b) {
  if (b->Input == ATC_CROSSBAR_NONE)
    return;
  (void)AtcCrossbarDisconnect(&b->Config.Io, b->Rows.Crossbar,
                              ATC_CROSSBAR_PHY, b->Input);
  b->Input = ATC_CROSSBAR_NONE;
}

bool AtcBackendLinkRate(ATC_BACKEND *b, uint32_t mbps) {
  return atcphy_dp_set_link_rate(b->Phy, mbps) == 0;
}

/* ---- port controller --------------------------------------------------------- */

bool AtcBackendReadController(ATC_BACKEND *b, ATC_CONTROLLER *c) {
  return AtcControllerRead(&b->Config.Io, (uint8_t)b->Config.Port->Address,
                           b->Rows.Controller, &c->Status, &c->DataStatus,
                           &c->PlugEvent, &c->DataEvent, &c->AnyEvent);
}
