/* SPDX-License-Identifier: MIT */
#include "axd_coldplug.h"
#include "axd_dptx.h"

uint32_t AxdColdplugRateCode(uint32_t rateMbps) {
  switch (rateMbps) {
  case 1620:
    return AXD_DP_LINK_RBR;
  case 2700:
    return AXD_DP_LINK_HBR;
  case 5400:
    return AXD_DP_LINK_HBR2;
  case 8100:
    return AXD_DP_LINK_HBR3;
  default:
    return 0;
  }
}

uint32_t AxdColdplugRefreshMilliHz(uint32_t fps16_16) {
  return (uint32_t)(((uint64_t)fps16_16 * 1000u + 32768u) >> 16);
}

bool AxdExtConnFromColdplug(AXD_EXTCONN *c, const AXD_COLDPLUG_VIEW *v) {
  AXD_EXTCONN_MODE m = {0};
  uint32_t rate, wire;

  if (c == NULL || v == NULL || c->Fixed || v->Stage != AXD_COLDPLUG_STAGE_DONE ||
      v->TimingIndex < 0 || !v->Width || !v->Height || !v->Fps16_16 || !v->Lanes ||
      v->Lanes > 4u || v->Width > 0xffffu || v->Height > 0xffffu)
    return false;
  rate = AxdColdplugRateCode(v->RateMbps);
  wire = v->ColourBpp * 3u / 4u; /* EXP2477: bpp 32 is carried at 24 wire bits */
  if (!rate || !wire || wire % 3u)
    return false;
  m.Width = v->Width;
  m.Height = v->Height;
  m.RefreshMilliHz = AxdColdplugRefreshMilliHz(v->Fps16_16);
  m.Flags = AXD_EXTCONN_MODE_FLAG_PREFERRED;
  m.DcpId = (uint32_t)v->TimingIndex;
  m.Bpc = (uint16_t)(wire / 3u);
  /* The iBoot timing list carries only width, height and 16.16 refresh, so
   * the totals are not known here: the model requires totals >= active, and
   * the active size is that lower bound.  PixelClockKHz 0 and ColorId 0
   * mean unknown (the KMD derives nothing from them for a fixed mode). */
  m.HTotal = (uint16_t)v->Width;
  m.VTotal = (uint16_t)v->Height;
  if (!AxdExtConnLinkPending(c, v->Port, v->Pin, v->Lanes, rate))
    return false;
  if (!AxdExtConnLinkUp(c, NULL, 0, &m, 1u))
    return false;
  /* The cold plug already set this mode: it is active and settled without
   * a guest SET_MODE (AxdExtConnActionDone only completes a guest request). */
  c->ActiveMode = 0u;
  c->Result = AxdConnOk;
  c->SettleSeq++;
  return true;
}
