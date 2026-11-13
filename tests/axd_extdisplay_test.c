/* SPDX-License-Identifier: MIT */
/* Host tests for drivers/apple-extdisplay/common (HPM sequencer, DPTX
 * AP-call responder, DP alt-mode policy). Built by test_tb_extdisplay.py with
 * -Werror and AddressSanitizer/UndefinedBehaviorSanitizer. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "axd_altmode.h"
#include "axd_dptx.h"
#include "axd_extconn.h"
#include "axd_hpm.h"
#include "axd_platform_j313.h"

static int failures;

#define CHECK(cond)                                                            \
  do {                                                                         \
    if (!(cond)) {                                                             \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      failures++;                                                              \
    }                                                                          \
  } while (0)

/* ---------------------------------------------------------------- HPM ---- */

static void FeedRead4(AXD_HPM_CMD *cmd, const char *bytes) {
  AXD_HPM_IO io;
  CHECK(AxdHpmCmdNext(cmd, &io));
  CHECK(io.Kind == AxdHpmIoRead && io.Register == AXD_HPM_REG_CMD1 &&
        io.Length == 4);
  AxdHpmCmdComplete(cmd, true, (const uint8_t *)bytes, 4);
}

static void TestHpmSspsSequence(void) {
  AXD_HPM_CMD cmd;
  AXD_HPM_IO io;
  const uint8_t s0 = AXD_HPM_POWER_STATE_S0;
  const uint8_t zero[4] = {0, 0, 0, 0};

  memset(&cmd, 0, sizeof(cmd));
  CHECK(AxdHpmCmdStart(&cmd, "SSPS", &s0, 1, 0, 10) == AxdHpmOk);
  CHECK(AxdHpmCmdNext(&cmd, &io));
  CHECK(io.Kind == AxdHpmIoWrite && io.Register == 0x09 && io.Length == 1 &&
        io.WriteData[0] == 0);
  AxdHpmCmdComplete(&cmd, true, NULL, 0);
  CHECK(AxdHpmCmdNext(&cmd, &io));
  CHECK(io.Kind == AxdHpmIoWrite && io.Register == 0x08 && io.Length == 4 &&
        memcmp(io.WriteData, "SSPS", 4) == 0);
  /* Restarting a running command is refused. */
  CHECK(AxdHpmCmdStart(&cmd, "SSPS", &s0, 1, 0, 10) == AxdHpmBusy);
  AxdHpmCmdComplete(&cmd, true, NULL, 0);
  FeedRead4(&cmd, "SSPS"); /* still executing */
  CHECK(AxdHpmCmdNext(&cmd, &io));
  CHECK(io.Kind == AxdHpmIoDelay && io.DelayUs == AXD_HPM_POLL_DELAY_US);
  AxdHpmCmdComplete(&cmd, true, NULL, 0);
  CHECK(AxdHpmCmdNext(&cmd, &io));
  AxdHpmCmdComplete(&cmd, true, zero, 4);
  CHECK(cmd.State == AxdHpmCmdDone);
  CHECK(cmd.Polls == 2);
  CHECK(!AxdHpmCmdNext(&cmd, &io));
}

static void TestHpmFailures(void) {
  AXD_HPM_CMD cmd;
  AXD_HPM_IO io;
  const uint8_t out[3] = {0xa1, 0xb2, 0xc3};
  const uint8_t zero[4] = {0, 0, 0, 0};
  int i;

  memset(&cmd, 0, sizeof(cmd));
  CHECK(AxdHpmCmdStart(&cmd, "SS\001S", NULL, 0, 0, 1) ==
        AxdHpmInvalidParameter);
  CHECK(AxdHpmCmdStart(&cmd, "SSPS", NULL, 1, 0, 1) == AxdHpmInvalidParameter);
  CHECK(AxdHpmCmdStart(&cmd, "SSPS", NULL, 0, 65, 1) ==
        AxdHpmInvalidParameter);
  CHECK(AxdHpmCmdStart(&cmd, "SSPS", NULL, 0, 0, 0) == AxdHpmInvalidParameter);

  /* "!CMD" in register byte order. */
  CHECK(AxdHpmCmdStart(&cmd, "GAID", NULL, 0, 0, 5) == AxdHpmOk);
  CHECK(AxdHpmCmdNext(&cmd, &io));
  AxdHpmCmdComplete(&cmd, true, NULL, 0);
  FeedRead4(&cmd, "!CMD");
  CHECK(cmd.State == AxdHpmCmdFailedInvalid);

  /* The byte-reversed form m1n1 compares against is also a failure. */
  CHECK(AxdHpmCmdStart(&cmd, "GAID", NULL, 0, 0, 5) == AxdHpmOk);
  AxdHpmCmdNext(&cmd, &io);
  AxdHpmCmdComplete(&cmd, true, NULL, 0);
  FeedRead4(&cmd, "DMC!");
  CHECK(cmd.State == AxdHpmCmdFailedInvalid);
  /* "!CMD" read little-endian is Linux tipd's INVALID_CMD value. */
  CHECK(AXD_HPM_CMD_INVALID_LE == ((uint32_t)'!' | ((uint32_t)'C' << 8) |
                                   ((uint32_t)'M' << 16) |
                                   ((uint32_t)'D' << 24)));

  /* Any other non-zero value is unexpected, never "still running". */
  CHECK(AxdHpmCmdStart(&cmd, "GAID", NULL, 0, 0, 5) == AxdHpmOk);
  AxdHpmCmdNext(&cmd, &io);
  AxdHpmCmdComplete(&cmd, true, NULL, 0);
  FeedRead4(&cmd, "XXXX");
  CHECK(cmd.State == AxdHpmCmdFailedUnexpected);
  CHECK(cmd.LastCmd1 == 0x58585858u);

  /* Bounded polling. */
  CHECK(AxdHpmCmdStart(&cmd, "GAID", NULL, 0, 0, 3) == AxdHpmOk);
  AxdHpmCmdNext(&cmd, &io);
  AxdHpmCmdComplete(&cmd, true, NULL, 0);
  for (i = 0; i < 3; i++) {
    FeedRead4(&cmd, "GAID");
    if (cmd.State == AxdHpmCmdPollDelay) {
      AxdHpmCmdNext(&cmd, &io);
      AxdHpmCmdComplete(&cmd, true, NULL, 0);
    }
  }
  CHECK(cmd.State == AxdHpmCmdFailedTimeout);
  CHECK(cmd.Polls == 3);

  /* Transport error. */
  CHECK(AxdHpmCmdStart(&cmd, "GAID", NULL, 0, 0, 3) == AxdHpmOk);
  AxdHpmCmdComplete(&cmd, false, NULL, 0);
  CHECK(cmd.State == AxdHpmCmdFailedIo);

  /* Output data and its length check. */
  CHECK(AxdHpmCmdStart(&cmd, "GAID", NULL, 0, 3, 3) == AxdHpmOk);
  AxdHpmCmdNext(&cmd, &io);
  AxdHpmCmdComplete(&cmd, true, NULL, 0);
  FeedRead4(&cmd, (const char *)zero);
  CHECK(AxdHpmCmdNext(&cmd, &io));
  CHECK(io.Kind == AxdHpmIoRead && io.Register == 0x09 && io.Length == 3);
  AxdHpmCmdComplete(&cmd, true, out, 3);
  CHECK(cmd.State == AxdHpmCmdDone && cmd.Output[2] == 0xc3);

  CHECK(AxdHpmCmdStart(&cmd, "GAID", NULL, 0, 3, 3) == AxdHpmOk);
  AxdHpmCmdNext(&cmd, &io);
  AxdHpmCmdComplete(&cmd, true, NULL, 0);
  FeedRead4(&cmd, (const char *)zero);
  AxdHpmCmdNext(&cmd, &io);
  AxdHpmCmdComplete(&cmd, true, out, 2);
  CHECK(cmd.State == AxdHpmCmdFailedIo);
}

static void TestHpmIrqBitmap(void) {
  uint8_t ev[AXD_HPM_IRQ_WIDTH] = {0};
  uint8_t mask[AXD_HPM_IRQ_WIDTH] = {0};
  uint8_t pend[AXD_HPM_IRQ_WIDTH];

  AxdHpmIrqSet(ev, 0);
  AxdHpmIrqSet(ev, 71);
  AxdHpmIrqSet(ev, 72); /* out of range: ignored */
  CHECK(ev[0] == 0x01 && ev[8] == 0x80);
  CHECK(AxdHpmIrqTest(ev, 71) && !AxdHpmIrqTest(ev, 72));
  CHECK(!AxdHpmIrqPending(ev, mask, pend));
  AxdHpmIrqSet(mask, 71);
  CHECK(AxdHpmIrqPending(ev, mask, pend));
  CHECK(pend[8] == 0x80 && pend[0] == 0);
}

static void TestHpmDecode(void) {
  AXD_HPM_PORT_STATUS st;
  AXD_HPM_PROFILE moved = AxdHpmProfileCd321x;
  /* A controller variant is a profile: same decoder, other bit positions. */
  moved.DataHpdLevel = 20;
  AxdHpmDecodeStatus(&moved, 0x1u, (1u << 8) | (1u << 20), &st);
  CHECK(st.HpdLevel);
  AxdHpmDecodeStatus(&moved, 0x1u, (1u << 8) | (1u << 15), &st);
  CHECK(!st.HpdLevel);
  AxdHpmDecodeStatus(NULL, 0x1u, (1u << 8), &st);
  CHECK(!st.PlugPresent && !st.Dp);
  /* pin bits 11:10 and USB3 bit 5 -> spec pin assignment */
  AxdHpmDecodeStatus(&AxdHpmProfileCd321x, 0x11u, (1u << 8) | (1u << 10), &st); /* 2 -> C */
  CHECK(st.PlugPresent && st.Flipped && st.Dp && st.PinLetter == 'C' &&
        !st.Usb3 && !st.HpdLevel);
  AxdHpmDecodeStatus(&AxdHpmProfileCd321x, 0x1u, (1u << 8) | (1u << 10) | (1u << 5) | (1u << 15), &st);
  CHECK(!st.Flipped && st.PinLetter == 'D' && st.Usb3 && st.HpdLevel);
  AxdHpmDecodeStatus(&AxdHpmProfileCd321x, 0x1u, (1u << 8), &st);
  CHECK(st.PinLetter == 'E');
  AxdHpmDecodeStatus(&AxdHpmProfileCd321x, 0x1u, (1u << 8) | (1u << 5), &st);
  CHECK(st.PinLetter == 'F');
  AxdHpmDecodeStatus(&AxdHpmProfileCd321x, 0x1u, (1u << 8) | (2u << 10), &st);
  CHECK(st.PinLetter == 'A');
  AxdHpmDecodeStatus(&AxdHpmProfileCd321x, 0x1u, (1u << 8) | (3u << 10), &st);
  CHECK(st.PinLetter == 'B');
  AxdHpmDecodeStatus(&AxdHpmProfileCd321x, 0x1u, (1u << 8) | (2u << 10) | (1u << 5), &st);
  CHECK(st.PinLetter == 0); /* undefined encoding */
  AxdHpmDecodeStatus(&AxdHpmProfileCd321x, 0x1u, (1u << 15) | (1u << 14), &st);
  CHECK(!st.Dp && !st.HpdLevel && !st.HpdIrq); /* HPD only meaningful with DP */
  AxdHpmDecodeStatus(&AxdHpmProfileCd321x, 0x1u, (1u << 16) | (1u << 23), &st);
  CHECK(st.Thunderbolt && st.Usb4);
}

static void TestHpmObservedDock(void) {
  /* EXP2396 (guest run, DP-alt-mode dock with HDMI monitor on port 1):
   * STATUS 0x108282ff, DATA_STATUS 0x00008573. */
  AXD_HPM_PORT_STATUS none, dock;
  AXD_EVENT ev[8];
  uint32_t n;

  AxdHpmDecodeStatus(&AxdHpmProfileCd321x, 0, 0, &none);
  AxdHpmDecodeStatus(&AxdHpmProfileCd321x, 0x108282ffu, 0x00008573u, &dock);
  CHECK(dock.PlugPresent && dock.Flipped && dock.Usb3 && dock.Dp);
  CHECK(dock.PinLetter == 'D' && dock.HpdLevel && !dock.HpdIrq);
  CHECK(!dock.Thunderbolt && !dock.Usb4);
  n = AxdHpmStatusToEvents(&none, &dock, 1, ev, 8);
  CHECK(n == 3 && ev[0].Kind == AxdEvAttach && ev[0].A == 1 && ev[0].B == 1 &&
        ev[1].Kind == AxdEvDpConfigure && ev[1].A == 'D' &&
        ev[2].Kind == AxdEvHpd && ev[2].A == 1);
  /* EXP2400 at the proxy: port 1 STATUS 0x10000000, DATA_STATUS 0. */
  AxdHpmDecodeStatus(&AxdHpmProfileCd321x, 0x10000000u, 0, &dock);
  CHECK(!dock.PlugPresent && !dock.Dp);
}

static void TestHpmStatusEvents(void) {
  AXD_HPM_PORT_STATUS none, plugged, dp, dpHpd, dpIrq, dpD;
  AXD_EVENT ev[8];
  uint32_t n;

  AxdHpmDecodeStatus(&AxdHpmProfileCd321x, 0, 0, &none);
  AxdHpmDecodeStatus(&AxdHpmProfileCd321x, 0x11u, (1u << 5), &plugged);
  AxdHpmDecodeStatus(&AxdHpmProfileCd321x, 0x11u, (1u << 8) | (1u << 10), &dp);
  AxdHpmDecodeStatus(&AxdHpmProfileCd321x, 0x11u, (1u << 8) | (1u << 10) | (1u << 15), &dpHpd);
  AxdHpmDecodeStatus(&AxdHpmProfileCd321x, 0x11u, (1u << 8) | (1u << 10) | (1u << 15) | (1u << 14),
                     &dpIrq);
  AxdHpmDecodeStatus(&AxdHpmProfileCd321x, 0x11u, (1u << 8) | (1u << 10) | (1u << 5) | (1u << 15),
                     &dpD);

  /* Cold plug of a monitor with HPD already high: attach, configure, HPD. */
  n = AxdHpmStatusToEvents(&none, &dpHpd, 1, ev, 8);
  CHECK(n == 3 && ev[0].Kind == AxdEvAttach && ev[0].A == 1 && ev[0].B == 0 &&
        ev[1].Kind == AxdEvDpConfigure && ev[1].A == 'C' &&
        ev[2].Kind == AxdEvHpd && ev[2].A == 1 && ev[2].B == 0 && ev[2].Port == 1);
  n = AxdHpmStatusToEvents(&none, &plugged, 1, ev, 8);
  CHECK(n == 1 && ev[0].Kind == AxdEvAttach && ev[0].B == 1);
  n = AxdHpmStatusToEvents(&plugged, &dp, 1, ev, 8);
  CHECK(n == 1 && ev[0].Kind == AxdEvDpConfigure);
  n = AxdHpmStatusToEvents(&dp, &dpHpd, 1, ev, 8);
  CHECK(n == 1 && ev[0].Kind == AxdEvHpd && ev[0].A == 1);
  n = AxdHpmStatusToEvents(&dpHpd, &dpIrq, 1, ev, 8);
  CHECK(n == 1 && ev[0].Kind == AxdEvHpd && ev[0].A == 1 && ev[0].B == 1);
  n = AxdHpmStatusToEvents(&dpHpd, &dp, 1, ev, 8);
  CHECK(n == 1 && ev[0].Kind == AxdEvHpd && ev[0].A == 0);
  n = AxdHpmStatusToEvents(&dpHpd, &dpD, 1, ev, 8); /* C -> D */
  CHECK(n == 3 && ev[0].Kind == AxdEvDpExit && ev[1].Kind == AxdEvDpConfigure &&
        ev[1].A == 'D' && ev[2].Kind == AxdEvHpd && ev[2].A == 1);
  n = AxdHpmStatusToEvents(&dpHpd, &plugged, 1, ev, 8);
  CHECK(n == 1 && ev[0].Kind == AxdEvDpExit);
  n = AxdHpmStatusToEvents(&dpHpd, &none, 1, ev, 8);
  CHECK(n == 1 && ev[0].Kind == AxdEvDetach);
  n = AxdHpmStatusToEvents(&dpHpd, &dpHpd, 1, ev, 8);
  CHECK(n == 0);
  n = AxdHpmStatusToEvents(&none, &dpHpd, 1, ev, 2); /* truncated */
  CHECK(n == 2);
}

static void TestHpmEventsDriveController(void) {
  AXD_CONTROLLER c;
  AXD_HPM_PORT_STATUS none, dpHpd;
  AXD_EVENT ev[8];
  AXD_ACTIONS a;
  uint32_t n, i;

  CHECK(AxdControllerInit(&c, &AxdPlatformJ313, 0x2));
  AxdHpmDecodeStatus(&AxdHpmProfileCd321x, 0, 0, &none);
  AxdHpmDecodeStatus(&AxdHpmProfileCd321x, 0x1u, (1u << 8) | (1u << 10) | (1u << 15), &dpHpd);
  n = AxdHpmStatusToEvents(&none, &dpHpd, 1, ev, 8);
  for (i = 0; i < n; i++)
    CHECK(AxdControllerHandle(&c, &ev[i], &a) == AxdOk);
  CHECK(c.Ports[1].State == AxdPortDpConfigured && c.PipeOwner[0] == AXD_NO_PORT);
  ev[0].Kind = AxdEvPhyResult;
  ev[0].Port = 1;
  ev[0].A = 1;
  ev[0].B = 0;
  CHECK(AxdControllerHandle(&c, &ev[0], &a) == AxdOk);
  CHECK(c.Ports[1].State == AxdPortDpLinkPending && c.PipeOwner[0] == 1);
  n = AxdHpmStatusToEvents(&dpHpd, &none, 1, ev, 8);
  CHECK(n == 1 && AxdControllerHandle(&c, &ev[0], &a) == AxdOk);
  CHECK(c.Ports[1].State == AxdPortDetached && c.PipeOwner[0] == AXD_NO_PORT);
}

/* --------------------------------------------------------------- DPTX ---- */

static uint32_t Rd32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

static void Wr32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
  p[2] = (uint8_t)(v >> 16);
  p[3] = (uint8_t)(v >> 24);
}

static void TestDptxTargetAndRates(void) {
  uint32_t core, atc, die, mbps;
  uint8_t hpd[AXD_DPTX_SET_HPD_SIZE];
  uint8_t conn[AXD_DPTX_CONNECT_SIZE];

  CHECK(AxdDptxEncodeTarget(0, 1, 0) == 0x8010u);
  CHECK(AxdDptxEncodeTarget(0, 4, 0) == 0x8040u); /* lpdptx on M2 HDMI */
  CHECK(AxdDptxDecodeTarget(0x8010u, &core, &atc, &die));
  CHECK(core == 0 && atc == 1 && die == 0);
  CHECK(!AxdDptxDecodeTarget(0x0010u, &core, &atc, &die)); /* not connected */
  CHECK(!AxdDptxDecodeTarget(0x18010u, &core, &atc, &die));

  CHECK(AxdDpLinkRateMbps(AXD_DP_LINK_RBR, &mbps) && mbps == 1620);
  CHECK(AxdDpLinkRateMbps(AXD_DP_LINK_HBR, &mbps) && mbps == 2700);
  CHECK(AxdDpLinkRateMbps(AXD_DP_LINK_HBR2, &mbps) && mbps == 5400);
  CHECK(AxdDpLinkRateMbps(AXD_DP_LINK_HBR3, &mbps) && mbps == 8100);
  CHECK(AxdDpLinkRateMbps(0, &mbps) && mbps == 0);
  CHECK(!AxdDpLinkRateMbps(0x0b, &mbps));

  AxdDptxBuildSetHpd(hpd, true);
  CHECK(Rd32(hpd + 16) == 1 && Rd32(hpd) == 0);
  AxdDptxBuildSetHpd(hpd, false);
  CHECK(Rd32(hpd + 16) == 0);
  AxdDptxBuildConnect(conn, 0, 0x8010u);
  CHECK(Rd32(conn) == 0 && Rd32(conn + 4) == 0x8010u);
}

static void TestDptxApCalls(void) {
  AXD_DPTX_PORT port;
  AXD_PHY_OP op;
  uint8_t req[64], rep[64];

  /* PHY not in a DP mode: nothing may be activated. */
  AxdDptxPortInit(&port, 0, AXD_DP_LINK_HBR2, false);
  memset(req, 0xaa, sizeof(req));
  CHECK(AxdDptxHandleApCall(&port, AxdDptxActivate, req, 8, rep, 8, &op) ==
        AxdDptxReplied);
  CHECK(Rd32(rep) == 1 && op.Kind == AxdPhyOpNone && !port.Active);
  CHECK(AxdDptxHandleApCall(&port, AxdDptxGetMaxLaneCount, NULL, 0, rep, 32,
                            &op) == AxdDptxReplied);
  CHECK(Rd32(rep) == 1);

  /* Pin assignment D: two lanes, HBR2 PHY. */
  AxdDptxPortInit(&port, 2, AXD_DP_LINK_HBR2, false);
  CHECK(AxdDptxHandleApCall(&port, AxdDptxActivate, req, 8, rep, 8, &op) ==
        AxdDptxReplied);
  CHECK(Rd32(rep) == 0 && rep[4] == 0xaa && op.Kind == AxdPhyOpActivate);
  CHECK(AxdDptxHandleApCall(&port, AxdDptxGetMaxLaneCount, NULL, 0, rep, 32,
                            &op) == AxdDptxReplied);
  CHECK(Rd32(rep) == 0 && Rd32(rep + 16) == 2 && Rd32(rep + 20) == 0);
  CHECK(AxdDptxHandleApCall(&port, AxdDptxGetMaxLinkRate, NULL, 0, rep, 32,
                            &op) == AxdDptxReplied);
  CHECK(Rd32(rep + 16) == AXD_DP_LINK_HBR2);

  memset(req, 0, sizeof(req));
  Wr32(req + 16, AXD_DP_LINK_HBR2);
  CHECK(AxdDptxHandleApCall(&port, AxdDptxSetLinkRate, req, 32, rep, 32,
                            &op) == AxdDptxReplied);
  CHECK(Rd32(rep) == 0 && op.Kind == AxdPhyOpSetLinkRate && op.Value == 5400);
  Wr32(req + 16, AXD_DP_LINK_HBR3); /* above PHY capability */
  CHECK(AxdDptxHandleApCall(&port, AxdDptxSetLinkRate, req, 32, rep, 32,
                            &op) == AxdDptxReplied);
  CHECK(Rd32(rep) == 1 && op.Kind == AxdPhyOpNone);
  CHECK(port.LinkRateCode == AXD_DP_LINK_HBR2);
  Wr32(req + 16, 0x0b); /* not a DPCD rate */
  AxdDptxHandleApCall(&port, AxdDptxSetLinkRate, req, 32, rep, 32, &op);
  CHECK(Rd32(rep) == 1);
  CHECK(AxdDptxHandleApCall(&port, AxdDptxGetLinkRate, NULL, 0, rep, 32,
                            &op) == AxdDptxReplied);
  CHECK(Rd32(rep + 16) == AXD_DP_LINK_HBR2);

  memset(req, 0, sizeof(req));
  Wr32(req + 16, 4); /* more lanes than granted */
  AxdDptxHandleApCall(&port, AxdDptxSetActiveLaneCount, req, 32, rep, 32, &op);
  CHECK(Rd32(rep) == 1 && !port.LinkConfigured);
  Wr32(req + 16, 3); /* never a DP lane count */
  AxdDptxHandleApCall(&port, AxdDptxSetActiveLaneCount, req, 32, rep, 32, &op);
  CHECK(Rd32(rep) == 1);
  Wr32(req + 16, 2);
  AxdDptxHandleApCall(&port, AxdDptxSetActiveLaneCount, req, 32, rep, 32, &op);
  CHECK(Rd32(rep) == 0 && Rd32(rep + 16) == 2 && port.LinkConfigured);
  CHECK(op.Kind == AxdPhyOpNone); /* ATC lanes follow the pin assignment */
  AxdDptxHandleApCall(&port, AxdDptxGetActiveLaneCount, NULL, 0, rep, 32, &op);
  CHECK(Rd32(rep + 16) == 2);

  /* Drive settings: fields 5 and 7. */
  memset(req, 0, sizeof(req));
  Wr32(req + 32, 2);
  Wr32(req + 40, 1);
  CHECK(AxdDptxHandleApCall(&port, AxdDptxSetDriveSettings, req, 44, rep, 44,
                            &op) == AxdDptxReplied);
  CHECK(Rd32(rep) == 0 && op.Kind == AxdPhyOpSetDrive && op.Value == 2 &&
        op.Value2 == 1);
  Wr32(req, 2);
  AxdDptxHandleApCall(&port, AxdDptxGetDriveSettings, req, 44, rep, 44, &op);
  CHECK(Rd32(rep) == 2 && Rd32(rep + 32) == 2 && Rd32(rep + 40) == 1);
  Wr32(req + 32, 4);
  AxdDptxHandleApCall(&port, AxdDptxSetDriveSettings, req, 44, rep, 44, &op);
  CHECK(Rd32(rep) == 1 && port.DriveSettings[0] == 2);
  AxdDptxHandleApCall(&port, AxdDptxGetMaxDriveSettings, NULL, 0, rep, 28,
                      &op);
  CHECK(Rd32(rep + 16) == 3 && Rd32(rep + 20) == 3);

  /* HPD comes from the port controller; no HPD pin. */
  AxdDptxHandleApCall(&port, AxdDptxGetSupportsHpd, NULL, 0, rep, 32, &op);
  CHECK(Rd32(rep) == 0 && Rd32(rep + 16) == 0);

  /* Unhandled calls are acknowledged and counted. */
  memset(req, 0x55, sizeof(req));
  CHECK(AxdDptxHandleApCall(&port, AxdDptxForceHotplugDetect, req, 16, rep,
                            16, &op) == AxdDptxAckedUnhandled);
  CHECK(Rd32(rep) == 0 && rep[8] == 0x55 && port.UnhandledCalls == 1 &&
        port.LastUnhandledCall == AxdDptxForceHotplugDetect);

  /* Short buffers are rejected, not overrun. */
  CHECK(AxdDptxHandleApCall(&port, AxdDptxGetLinkRate, NULL, 0, rep, 31,
                            &op) == AxdDptxBadRequest);
  CHECK(AxdDptxHandleApCall(&port, AxdDptxSetActiveLaneCount, req, 31, rep,
                            32, &op) == AxdDptxBadRequest);

  /* Deactivate clears the link model. */
  AxdDptxHandleApCall(&port, AxdDptxDeactivate, req, 8, rep, 8, &op);
  CHECK(op.Kind == AxdPhyOpDeactivate && !port.Active &&
        !port.LinkConfigured && port.ActiveLanes == 0);

  /* Standalone (non-ATC) PHY gets an explicit lane operation. */
  AxdDptxPortInit(&port, 4, AXD_DP_LINK_HBR3, true);
  memset(req, 0, sizeof(req));
  Wr32(req + 16, 4);
  AxdDptxHandleApCall(&port, AxdDptxSetActiveLaneCount, req, 32, rep, 32, &op);
  CHECK(op.Kind == AxdPhyOpSetLanes && op.Value == 4);
}

/* ----------------------------------------------------------- alt mode ---- */

static AXD_ACTIONS acts;

static AXD_RESULT Ev(AXD_CONTROLLER *c, AXD_EVENT_KIND k, uint8_t port,
                     uint32_t a, uint32_t b) {
  AXD_EVENT e;
  e.Kind = k;
  e.Port = port;
  e.A = a;
  e.B = b;
  return AxdControllerHandle(c, &e, &acts);
}

static int Is(uint32_t i, AXD_ACTION_KIND k, uint8_t port, uint32_t v,
              uint32_t v2) {
  return i < acts.Count && acts.Items[i].Kind == k &&
         acts.Items[i].Port == port && acts.Items[i].Value == v &&
         acts.Items[i].Value2 == v2;
}

static void TestAltModeSinglePort(void) {
  AXD_CONTROLLER c;
  AXD_PHY_MODE mode;
  uint32_t lanes;

  CHECK(AxdPinAssignment('C', &mode, &lanes) && mode == AxdPhyDp4 &&
        lanes == 4);
  CHECK(AxdPinAssignment('E', &mode, &lanes) && mode == AxdPhyDp4);
  CHECK(AxdPinAssignment('D', &mode, &lanes) && mode == AxdPhyUsb3Dp2 &&
        lanes == 2);
  CHECK(!AxdPinAssignment('A', NULL, NULL));
  CHECK(!AxdPinAssignment('B', NULL, NULL));
  CHECK(!AxdPinAssignment('F', NULL, NULL));

  /* Assisted profile: port 0 carries the m1n1 proxy link. */
  CHECK(AxdControllerInit(&c, &AxdPlatformJ313, 0x2));
  CHECK(Ev(&c, AxdEvAttach, 0, 0, 1) == AxdIgnoredDisabledPort);
  CHECK(acts.Count == 0);
  CHECK(Ev(&c, AxdEvAttach, 2, 0, 1) == AxdBadEvent); /* beyond PortCount */

  CHECK(Ev(&c, AxdEvHpd, 1, 1, 0) == AxdRejected); /* not attached */
  CHECK(Ev(&c, AxdEvAttach, 1, 1, 1) == AxdOk);
  CHECK(acts.Count == 3 && Is(0, AxdActUsbStop, 1, 0, 0) &&
        Is(1, AxdActPhyMode, 1, AxdPhyUsb3, 1) &&
        Is(2, AxdActUsbStart, 1, 1, 0));
  CHECK(Ev(&c, AxdEvDpConfigure, 1, 'A', 0) == AxdRejected);
  CHECK(Ev(&c, AxdEvDpConfigure, 1, 'D', 0) == AxdOk);
  CHECK(acts.Count == 3 && Is(1, AxdActPhyMode, 1, AxdPhyUsb3Dp2, 1) &&
        Is(2, AxdActUsbStart, 1, 1, 0));
  CHECK(Ev(&c, AxdEvDpConfigure, 1, 'D', 0) == AxdOk && acts.Count == 0);
  CHECK(Ev(&c, AxdEvDpConfigure, 1, 'C', 0) == AxdRejected);
  CHECK(Ev(&c, AxdEvLinkResult, 1, 1, 0) == AxdRejected);
  /* HPD before the PHY confirms DP mode is remembered, not acted on. */
  CHECK(Ev(&c, AxdEvHpd, 1, 1, 0) == AxdOk && acts.Count == 0);
  CHECK(Ev(&c, AxdEvPhyResult, 1, 0, 0) == AxdRejected && acts.Count == 0);
  CHECK(Ev(&c, AxdEvHpd, 1, 0, 0) == AxdOk && acts.Count == 0);
  CHECK(Ev(&c, AxdEvPhyResult, 1, 1, 0) == AxdOk && acts.Count == 0);
  CHECK(Ev(&c, AxdEvPhyResult, 1, 1, 0) == AxdOk && acts.Count == 0);

  CHECK(Ev(&c, AxdEvHpd, 1, 1, 0) == AxdOk);
  CHECK(acts.Count == 3 && Is(0, AxdActXbarRoute, 1, 1, 0) &&
        Is(1, AxdActDptxConnect, 1, 0x8010u, 0) &&
        Is(2, AxdActDptxHpd, 1, 1, 0));
  CHECK(c.PipeOwner[0] == 1 && c.Ports[1].State == AxdPortDpLinkPending);
  CHECK(Ev(&c, AxdEvLinkResult, 1, 1, 0) == AxdOk);
  CHECK(acts.Count == 1 && Is(0, AxdActTarget, 1, 1, 0));
  CHECK(Ev(&c, AxdEvHpd, 1, 1, 1) == AxdOk);
  CHECK(acts.Count == 1 && Is(0, AxdActDptxIrqHpd, 1, 0, 0));
  CHECK(Ev(&c, AxdEvHpd, 1, 1, 0) == AxdOk && acts.Count == 0);

  /* HPD low: HPD, release, crossbar, target - in that order. */
  CHECK(Ev(&c, AxdEvHpd, 1, 0, 0) == AxdOk);
  CHECK(acts.Count == 4 && Is(0, AxdActDptxHpd, 1, 0, 0) &&
        Is(1, AxdActDptxRelease, 1, 0, 0) && Is(2, AxdActXbarRelease, 1, 0, 0) &&
        Is(3, AxdActTarget, 1, 0, 0));
  CHECK(c.PipeOwner[0] == AXD_NO_PORT &&
        c.Ports[1].State == AxdPortDpConfigured);

  /* Replug, then unplug the cable: link teardown precedes PHY off. */
  Ev(&c, AxdEvHpd, 1, 1, 0);
  Ev(&c, AxdEvLinkResult, 1, 1, 0);
  CHECK(Ev(&c, AxdEvDetach, 1, 0, 0) == AxdOk);
  CHECK(acts.Count == 7 && Is(0, AxdActDptxHpd, 1, 0, 0) &&
        Is(3, AxdActTarget, 1, 0, 0) && Is(4, AxdActUsbStop, 1, 0, 0) &&
        Is(5, AxdActPhyMode, 1, AxdPhyOff, 0) && Is(6, AxdActUsbStart, 1, 0, 0));
  CHECK(c.Ports[1].State == AxdPortDetached && c.PipeOwner[0] == AXD_NO_PORT);
  CHECK(Ev(&c, AxdEvDetach, 1, 0, 0) == AxdOk && acts.Count == 0);

  /* Four-lane DP removes SuperSpeed from the port. */
  Ev(&c, AxdEvAttach, 1, 0, 1);
  CHECK(Ev(&c, AxdEvDpConfigure, 1, 'C', 0) == AxdOk);
  CHECK(Is(1, AxdActPhyMode, 1, AxdPhyDp4, 0) && Is(2, AxdActUsbStart, 1, 0, 0));
  /* HPD first, PHY confirmation second: allocation happens at the PHY result. */
  CHECK(Ev(&c, AxdEvHpd, 1, 1, 0) == AxdOk && acts.Count == 0);
  CHECK(Ev(&c, AxdEvPhyResult, 1, 1, 0) == AxdOk);
  CHECK(acts.Count == 3 && Is(0, AxdActXbarRoute, 1, 1, 0));
  Ev(&c, AxdEvHpd, 1, 0, 0);

  /* DP exit while active: teardown, then back to USB3. */
  Ev(&c, AxdEvHpd, 1, 1, 0);
  Ev(&c, AxdEvLinkResult, 1, 1, 0);
  CHECK(Ev(&c, AxdEvDpExit, 1, 0, 0) == AxdOk);
  CHECK(acts.Count == 7 && Is(3, AxdActTarget, 1, 0, 0) &&
        Is(4, AxdActUsbStop, 1, 0, 0) && Is(5, AxdActPhyMode, 1, AxdPhyUsb3, 0) &&
        Is(6, AxdActUsbStart, 1, 1, 0));
  CHECK(c.Ports[1].State == AxdPortUsb);
  CHECK(Ev(&c, AxdEvDpExit, 1, 0, 0) == AxdRejected);

  /* Link training failure releases the pipe and does not retrain on IRQ_HPD. */
  Ev(&c, AxdEvDpConfigure, 1, 'C', 0);
  Ev(&c, AxdEvPhyResult, 1, 1, 0);
  Ev(&c, AxdEvHpd, 1, 1, 0);
  CHECK(Ev(&c, AxdEvLinkResult, 1, 0, 0) == AxdOk);
  CHECK(acts.Count == 3 && Is(0, AxdActDptxHpd, 1, 0, 0) &&
        Is(2, AxdActXbarRelease, 1, 0, 0));
  CHECK(c.Ports[1].State == AxdPortDpLinkFailed && c.PipeOwner[0] == AXD_NO_PORT);
  CHECK(Ev(&c, AxdEvHpd, 1, 1, 1) == AxdOk && acts.Count == 0);
  CHECK(Ev(&c, AxdEvHpd, 1, 0, 0) == AxdOk && acts.Count == 0);
  CHECK(Ev(&c, AxdEvHpd, 1, 1, 0) == AxdOk && acts.Count == 3);
  CHECK(c.Rejected > 0);
}

static void TestAltModeArbitration(void) {
  AXD_CONTROLLER c;

  /* Standalone profile: both ports, one dispext0. */
  CHECK(AxdControllerInit(&c, &AxdPlatformJ313, 0x3));
  Ev(&c, AxdEvAttach, 0, 0, 1);
  Ev(&c, AxdEvDpConfigure, 0, 'C', 0);
  Ev(&c, AxdEvPhyResult, 0, 1, 0);
  Ev(&c, AxdEvHpd, 0, 1, 0);
  CHECK(Is(1, AxdActDptxConnect, 0, 0x8000u, 0));
  Ev(&c, AxdEvLinkResult, 0, 1, 0);
  CHECK(c.PipeOwner[0] == 0);

  Ev(&c, AxdEvAttach, 1, 0, 1);
  Ev(&c, AxdEvDpConfigure, 1, 'D', 0);
  Ev(&c, AxdEvPhyResult, 1, 1, 0);
  CHECK(Ev(&c, AxdEvHpd, 1, 1, 0) == AxdOk);
  CHECK(acts.Count == 0 && c.Ports[1].State == AxdPortDpPipeBusy);
  CHECK(Ev(&c, AxdEvLinkResult, 1, 1, 0) == AxdRejected);
  CHECK(Ev(&c, AxdEvHpd, 1, 1, 1) == AxdOk && acts.Count == 0);

  /* Unplug port 0: its link is torn down, port 1 gets the pipe, and only
   * then is port 0's PHY switched off. */
  CHECK(Ev(&c, AxdEvDetach, 0, 0, 0) == AxdOk);
  CHECK(acts.Count == 10);
  CHECK(Is(0, AxdActDptxHpd, 0, 0, 0) && Is(1, AxdActDptxRelease, 0, 0, 0) &&
        Is(2, AxdActXbarRelease, 0, 0, 0) && Is(3, AxdActTarget, 0, 0, 0));
  CHECK(Is(4, AxdActXbarRoute, 1, 1, 0) &&
        Is(5, AxdActDptxConnect, 1, 0x8010u, 0) && Is(6, AxdActDptxHpd, 1, 1, 0));
  CHECK(Is(7, AxdActUsbStop, 0, 0, 0) && Is(8, AxdActPhyMode, 0, AxdPhyOff, 0) &&
        Is(9, AxdActUsbStart, 0, 0, 0));
  CHECK(!acts.Overflow);
  CHECK(c.PipeOwner[0] == 1 && c.Ports[1].State == AxdPortDpLinkPending);

  /* A waiting port whose HPD drops simply returns to configured. */
  CHECK(AxdControllerInit(&c, &AxdPlatformJ313, 0x3));
  Ev(&c, AxdEvAttach, 0, 0, 0);
  Ev(&c, AxdEvDpConfigure, 0, 'C', 0);
  Ev(&c, AxdEvPhyResult, 0, 1, 0);
  Ev(&c, AxdEvHpd, 0, 1, 0);
  Ev(&c, AxdEvAttach, 1, 0, 0);
  Ev(&c, AxdEvDpConfigure, 1, 'C', 0);
  Ev(&c, AxdEvPhyResult, 1, 1, 0);
  Ev(&c, AxdEvHpd, 1, 1, 0);
  CHECK(Ev(&c, AxdEvHpd, 1, 0, 0) == AxdOk && acts.Count == 0);
  CHECK(c.Ports[1].State == AxdPortDpConfigured && c.PipeOwner[0] == 0);
}

static void TestPhyPlanContract(void) {
  uint32_t w;
  AXD_EVENT e;

  /* Pin C/E: DP, USB host stays USB2-only. */
  CHECK(AxdPhyPlanEncode(AxdPhyDp4, true, true, false, AxdPlanDpEnter, &w));
  CHECK(w == (3u | (1u << 8) | (1u << 9) | (1u << 12) | (1u << 31)));
  /* Pin D: USB3_DP with SuperSpeed. */
  CHECK(AxdPhyPlanEncode(AxdPhyUsb3Dp2, true, false, true, AxdPlanDpEnter, &w));
  CHECK(w == (4u | (1u << 8) | (1u << 10) | (1u << 12) | (1u << 31)));
  /* DP-only partner without USB. */
  CHECK(AxdPhyPlanEncode(AxdPhyDp4, false, false, false, AxdPlanDpEnter, &w));
  CHECK((w & (1u << 8)) == 0 && (w & 7u) == 3u);
  CHECK(AxdPhyPlanEncode(AxdPhyUsb3, true, false, true, AxdPlanDpExit, &w));
  CHECK(((w >> 12) & 0xfu) == 2u && (w & 7u) == 2u);
  /* Detach plan: mode 0, no host, no SuperSpeed, not flipped, reason 3. */
  CHECK(AxdPhyPlanEncode(AxdPhyOff, false, false, false, AxdPlanDetach, &w));
  CHECK(w == ((3u << 12) | (1u << 31)));
  CHECK(!AxdPhyPlanEncode(AxdPhyOff, true, false, false, AxdPlanDetach, &w));
  CHECK(!AxdPhyPlanEncode(AxdPhyOff, false, true, false, AxdPlanDetach, &w));
  CHECK(!AxdPhyPlanEncode(AxdPhyDp4, true, false, true, AxdPlanDpEnter, &w));
  CHECK(!AxdPhyPlanEncode(AxdPhyUsb3, false, false, true, AxdPlanAttach, &w));
  CHECK(!AxdPhyPlanEncode(AxdPhyUsb2, true, false, false, (AXD_PLAN_REASON)4, &w));

  CHECK(!AxdPhyResultToEvent(0, 1, &e)); /* pending */
  CHECK(!AxdPhyResultToEvent(9, 1, &e));
  CHECK(AxdPhyResultToEvent(1, 1, &e) && e.Kind == AxdEvPhyResult && e.A == 1 &&
        e.Port == 1);
  CHECK(AxdPhyResultToEvent(8, 1, &e) && e.A == 0 && e.B == 8); /* plan mismatch */
  CHECK(AxdPhyResultToEvent(2, 0, &e) && e.A == 0);              /* xHCI mapped */
}

static uint32_t Rd(const AXD_EXTCONN *c, uint32_t off) {
  uint32_t v = 0xdeadbeefu;
  CHECK(AxdExtConnRead(c, off, &v));
  return v;
}

static void Wr(AXD_EXTCONN *c, uint32_t off, uint32_t v,
               AXD_EXTCONN_ACTION *act, uint32_t *mode) {
  CHECK(AxdExtConnWrite(c, off, v, act, mode));
}

static void TestExtConn(void) {
  /* Three instances on a synthetic machine: 0 = panel (fixed), 1 and 2 =
   * external pipes.  Nothing in the model knows which is which except the
   * data it was initialised with. */
  static AXD_EXTCONN inst[3];
  AXD_EXTCONN *c = &inst[1];
  AXD_EXTCONN_MODE panel = {2560, 1600, 60000, 268500, AXD_EXTCONN_MODE_FLAG_PREFERRED, 1,
                            2720, 1646, 1, 10};
  AXD_EXTCONN_MODE modes[2] = {
      {3840, 2160, 60000, 594000, AXD_EXTCONN_MODE_FLAG_PREFERRED, 7, 4400, 2250, 1, 8},
      {1920, 1080, 60000, 148500, 0, 3, 2200, 1125, 1, 8},
  };
  AXD_EXTCONN_MODE bad = modes[1];
  uint8_t edid[256];
  uint32_t i, v, mode, seq, settle;
  AXD_EXTCONN_ACTION act;

  for (i = 0; i < sizeof(edid); i++)
    edid[i] = (uint8_t)i;
  CHECK(!AxdExtConnInit(c, 3, 3, AXD_EXTCONN_CONNECTOR_DISPLAYPORT)); /* index >= count */
  CHECK(!AxdExtConnInit(c, 0, 0, AXD_EXTCONN_CONNECTOR_DISPLAYPORT));
  CHECK(!AxdExtConnInit(c, 0, 17, AXD_EXTCONN_CONNECTOR_DISPLAYPORT));
  CHECK(AxdExtConnInitFixed(&inst[0], 0, 3, &panel, NULL, 0));
  CHECK(AxdExtConnInit(&inst[1], 1, 3, AXD_EXTCONN_CONNECTOR_DISPLAYPORT));
  CHECK(AxdExtConnInit(&inst[2], 2, 3, AXD_EXTCONN_CONNECTOR_DISPLAYPORT));

  /* The panel instance: same layout, always connected, one mode. */
  CHECK(Rd(&inst[0], AXD_EXTCONN_REG_INSTANCE) == (0u | (3u << 8)));
  CHECK(Rd(&inst[0], AXD_EXTCONN_REG_CONNECTOR) == AXD_EXTCONN_CONNECTOR_INTERNAL);
  CHECK(Rd(&inst[0], AXD_EXTCONN_REG_FLAGS) == 0);
  CHECK(Rd(&inst[0], AXD_EXTCONN_REG_STATE) == AxdConnConnected);
  CHECK(Rd(&inst[0], AXD_EXTCONN_REG_MODE_COUNT) == 1 &&
        Rd(&inst[0], AXD_EXTCONN_REG_ACTIVE_MODE) == 0);
  CHECK(Rd(&inst[0], AXD_EXTCONN_REG_MODE_RECORD + AXD_EXTCONN_MODE_TOTALS) ==
        (2720u | (1646u << 16)));
  CHECK(Rd(&inst[0], AXD_EXTCONN_REG_MODE_RECORD + AXD_EXTCONN_MODE_COLOR) ==
        (1u | (10u << 16)));
  CHECK(!AxdExtConnLinkPending(&inst[0], 0, 'C', 4, 0x14));
  CHECK(!AxdExtConnDisconnected(&inst[0]));
  Wr(&inst[0], AXD_EXTCONN_REG_EXPECT_SEQ, 1, &act, &mode);
  Wr(&inst[0], AXD_EXTCONN_REG_COMMAND, AXD_EXTCONN_CMD_SET_MODE, &act, &mode);
  CHECK(act == AxdConnActNone && Rd(&inst[0], AXD_EXTCONN_REG_RESULT) == AxdConnFixed);

  CHECK(Rd(c, AXD_EXTCONN_REG_MAGIC) == AXD_EXTCONN_MAGIC);
  CHECK(Rd(c, AXD_EXTCONN_REG_VERSION) == 2);
  CHECK(Rd(c, AXD_EXTCONN_REG_INSTANCE) == (1u | (3u << 8)));
  CHECK(Rd(c, AXD_EXTCONN_REG_FLAGS) == AXD_EXTCONN_FLAG_HOTPLUG);
  CHECK(Rd(c, AXD_EXTCONN_REG_STATE) == AxdConnDisconnected);
  CHECK(Rd(c, AXD_EXTCONN_REG_ACTIVE_MODE) == AXD_EXTCONN_NO_MODE);
  /* Window rules: alignment, range, write-only command, read-only regs. */
  CHECK(!AxdExtConnRead(c, 0x202, &v));
  CHECK(!AxdExtConnRead(c, 0x1fc, &v));
  CHECK(!AxdExtConnRead(c, 0x800, &v));
  CHECK(!AxdExtConnRead(c, AXD_EXTCONN_REG_COMMAND, &v));
  CHECK(!AxdExtConnWrite(c, AXD_EXTCONN_REG_STATE, 1, &act, &mode));
  CHECK(Rd(c, 0x300) == 0);

  Wr(c, AXD_EXTCONN_REG_COMMAND, AXD_EXTCONN_CMD_SET_MODE, &act, &mode);
  CHECK(act == AxdConnActNone && Rd(c, AXD_EXTCONN_REG_RESULT) == AxdConnNoSink);

  /* Link pending, then up; a mode with totals below the active size is
   * refused (it could not be described to Windows). */
  CHECK(AxdExtConnLinkPending(c, 1, 'C', 4, 0x14));
  CHECK(AxdExtConnTakeIrq(c) == AXD_IRQ_HOTPLUG && AxdExtConnTakeIrq(c) == 0);
  CHECK(AxdExtConnTakeIrq(&inst[2]) == 0); /* instances are independent */
  CHECK(Rd(c, AXD_EXTCONN_REG_LINK) == (1u | ('C' << 8) | (4u << 16) | (0x14u << 24)));
  bad.HTotal = 100;
  CHECK(!AxdExtConnLinkUp(c, edid, 256, &bad, 1));
  CHECK(!AxdExtConnLinkUp(c, edid, 100, modes, 2));
  CHECK(!AxdExtConnLinkUp(c, edid, 256, modes, 0));
  CHECK(AxdExtConnLinkUp(c, edid, 256, modes, 2));
  CHECK(AxdExtConnTakeIrq(c) == AXD_IRQ_HOTPLUG);
  CHECK(Rd(c, AXD_EXTCONN_REG_STATE) == AxdConnConnected);
  CHECK(Rd(c, AXD_EXTCONN_REG_EDID_LENGTH) == 256);
  CHECK(Rd(c, AXD_EXTCONN_EDID_WINDOW) == 0x03020100u);
  CHECK(Rd(c, AXD_EXTCONN_EDID_WINDOW + 252) == 0xfffefdfcu);
  CHECK(Rd(c, AXD_EXTCONN_EDID_WINDOW + 256) == 0);
  seq = Rd(c, AXD_EXTCONN_REG_MODE_LIST_SEQ);
  CHECK(seq == Rd(c, AXD_EXTCONN_REG_EVENT_SEQ));
  Wr(c, AXD_EXTCONN_REG_MODE_SELECT, 1, &act, &mode);
  CHECK(Rd(c, AXD_EXTCONN_REG_MODE_RECORD + AXD_EXTCONN_MODE_WIDTH) == 1920);
  CHECK(Rd(c, AXD_EXTCONN_REG_MODE_RECORD + AXD_EXTCONN_MODE_TOTALS) ==
        (2200u | (1125u << 16)));
  CHECK(Rd(c, AXD_EXTCONN_REG_MODE_RECORD + AXD_EXTCONN_MODE_COLOR) == (1u | (8u << 16)));
  Wr(c, AXD_EXTCONN_REG_MODE_SELECT, 0, &act, &mode);

  /* SET_MODE: stale list sequence, bad index, then success + settle event. */
  Wr(c, AXD_EXTCONN_REG_COMMAND, AXD_EXTCONN_CMD_SET_MODE, &act, &mode);
  CHECK(act == AxdConnActNone && Rd(c, AXD_EXTCONN_REG_RESULT) == AxdConnModeStale);
  Wr(c, AXD_EXTCONN_REG_EXPECT_SEQ, seq, &act, &mode);
  Wr(c, AXD_EXTCONN_REG_MODE_SELECT, 2, &act, &mode);
  Wr(c, AXD_EXTCONN_REG_COMMAND, AXD_EXTCONN_CMD_SET_MODE, &act, &mode);
  CHECK(act == AxdConnActNone && Rd(c, AXD_EXTCONN_REG_RESULT) == AxdConnModeIndex);
  Wr(c, AXD_EXTCONN_REG_MODE_SELECT, 0, &act, &mode);
  settle = Rd(c, AXD_EXTCONN_REG_SETTLE_SEQ);
  Wr(c, AXD_EXTCONN_REG_COMMAND, AXD_EXTCONN_CMD_SET_MODE, &act, &mode);
  CHECK(act == AxdConnActSetMode && mode == 0);
  Wr(c, AXD_EXTCONN_REG_COMMAND, AXD_EXTCONN_CMD_SET_MODE, &act, &mode);
  CHECK(act == AxdConnActNone && Rd(c, AXD_EXTCONN_REG_RESULT) == AxdConnBusy);
  AxdExtConnActionDone(c, AxdConnActSetMode, true, 0);
  CHECK(Rd(c, AXD_EXTCONN_REG_ACTIVE_MODE) == 0 && Rd(c, AXD_EXTCONN_REG_RESULT) == AxdConnOk);
  CHECK(Rd(c, AXD_EXTCONN_REG_SETTLE_SEQ) == settle + 1);
  CHECK(AxdExtConnTakeIrq(c) == AXD_IRQ_MODE_SETTLED);
  Wr(c, AXD_EXTCONN_REG_COMMAND, 0x11, &act, &mode); /* v1 BLANK is gone */
  CHECK(Rd(c, AXD_EXTCONN_REG_RESULT) == AxdConnInvalidCommand);

  /* Guest reset: link and mode stay, a fresh hot-plug event. */
  v = Rd(c, AXD_EXTCONN_REG_EVENT_SEQ);
  AxdExtConnGuestReset(c);
  CHECK(AxdExtConnTakeIrq(c) == AXD_IRQ_HOTPLUG);
  CHECK(Rd(c, AXD_EXTCONN_REG_EVENT_SEQ) == v + 1);
  CHECK(Rd(c, AXD_EXTCONN_REG_STATE) == AxdConnConnected &&
        Rd(c, AXD_EXTCONN_REG_ACTIVE_MODE) == 0 && Rd(c, AXD_EXTCONN_REG_EXPECT_SEQ) == 0);

  /* Unplug during a pending SET_MODE: sink cleared, the mode settles as a
   * failure so a bounded wait in the KMD ends. */
  Wr(c, AXD_EXTCONN_REG_EXPECT_SEQ, seq, &act, &mode);
  Wr(c, AXD_EXTCONN_REG_COMMAND, AXD_EXTCONN_CMD_SET_MODE, &act, &mode);
  CHECK(act == AxdConnActSetMode);
  CHECK(AxdExtConnDisconnected(c));
  AxdExtConnActionDone(c, AxdConnActSetMode, false, 0);
  CHECK(AxdExtConnTakeIrq(c) == (AXD_IRQ_HOTPLUG | AXD_IRQ_MODE_SETTLED));
  CHECK(Rd(c, AXD_EXTCONN_REG_STATE) == AxdConnDisconnected &&
        Rd(c, AXD_EXTCONN_REG_EDID_LENGTH) == 0 && Rd(c, AXD_EXTCONN_REG_MODE_COUNT) == 0 &&
        Rd(c, AXD_EXTCONN_REG_ACTIVE_MODE) == AXD_EXTCONN_NO_MODE &&
        Rd(c, AXD_EXTCONN_REG_LINK) == 0 && Rd(c, AXD_EXTCONN_EDID_WINDOW) == 0 &&
        Rd(c, AXD_EXTCONN_REG_RESULT) == AxdConnLinkDown);

  /* Training failure. */
  CHECK(AxdExtConnLinkPending(c, 1, 'D', 2, 0x14));
  CHECK(AxdExtConnLinkFailed(c));
  CHECK(Rd(c, AXD_EXTCONN_REG_STATE) == AxdConnLinkFailed);
  CHECK(!AxdExtConnLinkUp(c, edid, 128, modes, 1));
  Wr(c, AXD_EXTCONN_REG_COMMAND, AXD_EXTCONN_CMD_SET_MODE, &act, &mode);
  CHECK(Rd(c, AXD_EXTCONN_REG_RESULT) == AxdConnLinkDown);

  /* The second external instance works on its own. */
  CHECK(AxdExtConnLinkPending(&inst[2], 0, 'C', 4, 0x1e));
  CHECK(AxdExtConnLinkUp(&inst[2], NULL, 0, modes, 1));
  CHECK(Rd(&inst[2], AXD_EXTCONN_REG_STATE) == AxdConnConnected &&
        Rd(&inst[2], AXD_EXTCONN_REG_EDID_LENGTH) == 0);
}

static void TestPlatformTables(void) {
  /* A synthetic later machine: three ports, two external pipes, pipe 0
   * reaches ports 0/1 and pipe 1 reaches ports 1/2; port 2 on die 1. */
  static const AXD_PLATFORM three = {
      3, 2,
      {{0, 0, 0, 0}, {1, 0, 1, 0}, {0, 1, 1, 0}},
      {{0x03, 0}, {0x06, 0}},
  };
  AXD_PLATFORM bad = three;
  AXD_CONTROLLER c;

  CHECK(AxdPlatformValid(&AxdPlatformJ313));
  CHECK(AxdPlatformValid(&three));
  bad.Pipes[1].RouteMask = 0;
  CHECK(!AxdPlatformValid(&bad));
  bad = three;
  bad.Pipes[0].RouteMask = 0x08; /* port 3 does not exist */
  CHECK(!AxdPlatformValid(&bad));
  bad = three;
  bad.PipeCount = 0;
  CHECK(!AxdPlatformValid(&bad));
  CHECK(!AxdControllerInit(&c, &bad, 0x7));

  CHECK(AxdControllerInit(&c, &three, 0x7));
  Ev(&c, AxdEvAttach, 0, 0, 0);
  Ev(&c, AxdEvDpConfigure, 0, 'C', 0);
  Ev(&c, AxdEvPhyResult, 0, 1, 0);
  CHECK(Ev(&c, AxdEvHpd, 0, 1, 0) == AxdOk);
  CHECK(Is(0, AxdActXbarRoute, 0, 0, 0) && acts.Items[0].Pipe == 0);
  Ev(&c, AxdEvAttach, 2, 0, 0);
  Ev(&c, AxdEvDpConfigure, 2, 'C', 0);
  Ev(&c, AxdEvPhyResult, 2, 1, 0);
  CHECK(Ev(&c, AxdEvHpd, 2, 1, 0) == AxdOk);
  /* Port 2 gets pipe 1 at its crossbar endpoint 1, on die 1. */
  CHECK(Is(0, AxdActXbarRoute, 2, 1, 0) && acts.Items[0].Pipe == 1);
  CHECK(Is(1, AxdActDptxConnect, 2, AxdDptxEncodeTarget(0, 0, 1), 0));
  Ev(&c, AxdEvAttach, 1, 0, 0);
  Ev(&c, AxdEvDpConfigure, 1, 'C', 0);
  Ev(&c, AxdEvPhyResult, 1, 1, 0);
  CHECK(Ev(&c, AxdEvHpd, 1, 1, 0) == AxdOk && acts.Count == 0);
  CHECK(c.Ports[1].State == AxdPortDpPipeBusy);
  /* Port 0 unplugs: pipe 0 goes to port 1, which it reaches. */
  CHECK(Ev(&c, AxdEvHpd, 0, 0, 0) == AxdOk);
  CHECK(acts.Count == 6 && Is(2, AxdActXbarRelease, 0, 0, 0));
  CHECK(Is(3, AxdActXbarRoute, 1, 1, 0) && acts.Items[3].Pipe == 0);
  CHECK(c.Ports[1].Pipe == 0 && c.PipeOwner[0] == 1 && c.PipeOwner[1] == 2);
}

int main(void) {
  TestPlatformTables();
  TestExtConn();
  TestPhyPlanContract();
  TestHpmSspsSequence();
  TestHpmFailures();
  TestHpmIrqBitmap();
  TestHpmDecode();
  TestHpmObservedDock();
  TestHpmStatusEvents();
  TestHpmEventsDriveController();
  TestDptxTargetAndRates();
  TestDptxApCalls();
  TestAltModeSinglePort();
  TestAltModeArbitration();
  if (failures) {
    fprintf(stderr, "%d check(s) failed\n", failures);
    return 1;
  }
  printf("axd_extdisplay_test: OK\n");
  return 0;
}
