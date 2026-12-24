#include "display_targets.h"

static unsigned int MinU(unsigned int A, unsigned int B) { return A < B ? A : B; }

unsigned int AdmissionDisplayInstancesAdvertised(unsigned int Capabilities) {
  unsigned int count = (Capabilities >> 16) & 0xfu;
  return count > 1u ? count : 1u;
}

unsigned int AdmissionDisplayInstanceCount(unsigned int Capabilities,
                                           unsigned int InstanceRegister) {
  unsigned int count = AdmissionDisplayInstancesAdvertised(Capabilities);
  if ((InstanceRegister & 0xffu) != 1u || ((InstanceRegister >> 8) & 0xffu) != count)
    return 1u;
  return count;
}

void AdmissionDisplayTargetsInit(ADMISSION_DISPLAY_TARGETS *Targets, unsigned int SwitchOn,
                                 unsigned int Instances, unsigned int Clone,
                                 const ADMISSION_DISPLAY_MODE *PanelMode) {
  unsigned int i;
  unsigned char *bytes = (unsigned char *)Targets;

  for (i = 0u; i < (unsigned int)sizeof(*Targets); ++i)
    bytes[i] = 0u;
  Targets->SwitchOn = SwitchOn ? 1u : 0u;
  Targets->Instances = Instances;
  Targets->Clone = Clone ? 1u : 0u;
  Targets->Count = 1u;
  if (Targets->SwitchOn && Instances > 1u)
    Targets->Count = MinU(Instances, ADMISSION_DISPLAY_TARGETS_MAX);
  Targets->Target[0].Connected = 1u;
  Targets->Target[0].ModeListSeq = 1u;
  Targets->Target[0].ModeCount = 1u;
  Targets->Target[0].Modes[0] = *PanelMode;
  Targets->Target[0].Modes[0].Preferred = 1u;
}

unsigned int AdmissionDisplayTargetsChild(const ADMISSION_DISPLAY_TARGETS *Targets,
                                          unsigned int Uid, ADMISSION_DISPLAY_CHILD *Child) {
  if (Uid >= Targets->Count)
    return 0u;
  Child->ChildUid = Uid;
  Child->AcpiUid = 0u;
  Child->Instance = Uid;
  Child->Output = Uid ? AdmissionDisplayOutputDisplayPortExternal
                      : AdmissionDisplayOutputInternal;
  return 1u;
}

unsigned int AdmissionDisplayTargetsSourceOk(const ADMISSION_DISPLAY_TARGETS *Targets,
                                             unsigned int Source) {
  return Source < Targets->Count;
}

unsigned int AdmissionDisplayTargetsTargetOk(const ADMISSION_DISPLAY_TARGETS *Targets,
                                             unsigned int Target) {
  return Target < Targets->Count;
}

unsigned int AdmissionDisplayTargetsConnected(const ADMISSION_DISPLAY_TARGETS *Targets,
                                              unsigned int Target) {
  return AdmissionDisplayTargetsTargetOk(Targets, Target) &&
         Targets->Target[Target].Connected;
}

unsigned int AdmissionDisplayTargetsPathOk(const ADMISSION_DISPLAY_TARGETS *Targets,
                                           unsigned int Source, unsigned int Target) {
  if (!AdmissionDisplayTargetsSourceOk(Targets, Source) ||
      !AdmissionDisplayTargetsConnected(Targets, Target))
    return 0u;
  return Source == Target || (Targets->Clone && Source == 0u);
}

static unsigned int SameMode(const ADMISSION_DISPLAY_MODE *A, const ADMISSION_DISPLAY_MODE *B) {
  return A->Width == B->Width && A->Height == B->Height &&
         A->RefreshMilliHz == B->RefreshMilliHz;
}

unsigned int AdmissionDisplayTargetsConnector(ADMISSION_DISPLAY_TARGETS *Targets,
                                              unsigned int Target, unsigned int Connected,
                                              unsigned int ModeListSeq,
                                              const ADMISSION_DISPLAY_MODE *Modes,
                                              unsigned int Count) {
  ADMISSION_DISPLAY_TARGET *t;
  unsigned int notify, i, n, same;

  if (Target == 0u || !AdmissionDisplayTargetsTargetOk(Targets, Target))
    return 0u; /* the panel never changes through a connector block */
  t = &Targets->Target[Target];
  n = Connected ? MinU(Count, ADMISSION_DISPLAY_MODES_MAX) : 0u;
  same = t->ModeCount == n;
  for (i = 0u; same && i < n; ++i)
    same = SameMode(&t->Modes[i], &Modes[i]);
  notify = (t->Connected != (Connected ? 1u : 0u)) ||
           (Connected && (t->ModeListSeq != ModeListSeq || !same));
  t->Connected = Connected ? 1u : 0u;
  t->ModeListSeq = Connected ? ModeListSeq : 0u;
  t->ModeCount = n;
  for (i = 0u; i < n; ++i)
    t->Modes[i] = Modes[i];
  if (!Connected || notify) {
    t->Committed = 0u;
    t->Visible = 0u;
  }
  return notify;
}

unsigned int AdmissionDisplayTargetsModeOk(const ADMISSION_DISPLAY_TARGETS *Targets,
                                           unsigned int Target, unsigned int Width,
                                           unsigned int Height, unsigned int RefreshMilliHz) {
  const ADMISSION_DISPLAY_TARGET *t;
  unsigned int i;

  if (!AdmissionDisplayTargetsTargetOk(Targets, Target))
    return 0u;
  t = &Targets->Target[Target];
  for (i = 0u; i < t->ModeCount; ++i)
    if (t->Modes[i].Width == Width && t->Modes[i].Height == Height &&
        t->Modes[i].RefreshMilliHz == RefreshMilliHz)
      return 1u;
  return 0u;
}

static unsigned int Dist60(unsigned int MilliHz) {
  return MilliHz > 60000u ? MilliHz - 60000u : 60000u - MilliHz;
}

unsigned int AdmissionDisplayTargetsPreferred(const ADMISSION_DISPLAY_TARGETS *Targets,
                                              unsigned int Target,
                                              ADMISSION_DISPLAY_MODE *Mode) {
  const ADMISSION_DISPLAY_TARGET *t;
  unsigned int i, best = ADMISSION_DISPLAY_MODES_MAX;

  if (!AdmissionDisplayTargetsTargetOk(Targets, Target))
    return 0u;
  t = &Targets->Target[Target];
  for (i = 0u; i < t->ModeCount; ++i) {
    if (t->Modes[i].Preferred && t->Modes[i].Width && t->Modes[i].Height) {
      *Mode = t->Modes[i];
      return 1u;
    }
  }
  for (i = 0u; i < t->ModeCount; ++i) {
    const ADMISSION_DISPLAY_MODE *m = &t->Modes[i];
    unsigned long long area = (unsigned long long)m->Width * m->Height, barea;
    if (!area)
      continue;
    if (best == ADMISSION_DISPLAY_MODES_MAX) {
      best = i;
      continue;
    }
    barea = (unsigned long long)t->Modes[best].Width * t->Modes[best].Height;
    if (area > barea ||
        (area == barea && Dist60(m->RefreshMilliHz) < Dist60(t->Modes[best].RefreshMilliHz)))
      best = i;
  }
  if (best == ADMISSION_DISPLAY_MODES_MAX)
    return 0u;
  *Mode = t->Modes[best];
  return 1u;
}

unsigned int AdmissionDisplayTargetsCommit(ADMISSION_DISPLAY_TARGETS *Targets,
                                           unsigned int Source, unsigned int Target,
                                           const ADMISSION_DISPLAY_MODE *Mode) {
  ADMISSION_DISPLAY_TARGET *t;

  if (!AdmissionDisplayTargetsPathOk(Targets, Source, Target) ||
      !AdmissionDisplayTargetsModeOk(Targets, Target, Mode->Width, Mode->Height,
                                     Mode->RefreshMilliHz))
    return 0u;
  t = &Targets->Target[Target];
  t->Committed = 1u;
  t->Source = Source;
  t->Mode = *Mode;
  t->Visible = 1u;
  return 1u;
}

unsigned int AdmissionDisplayTargetsPresentMask(const ADMISSION_DISPLAY_TARGETS *Targets,
                                                unsigned int Source) {
  unsigned int i, mask = 0u;

  for (i = 0u; i < Targets->Count; ++i)
    if (Targets->Target[i].Committed && Targets->Target[i].Connected &&
        Targets->Target[i].Source == Source)
      mask |= 1u << i;
  return mask;
}

unsigned int AdmissionDisplayTargetsVsyncTarget(const ADMISSION_DISPLAY_TARGETS *Targets,
                                                unsigned int Instance) {
  return Instance < Targets->Count ? Instance : 0u;
}

unsigned int AdmissionDisplayTargetsPostTarget(const ADMISSION_DISPLAY_TARGETS *Targets,
                                               unsigned int TargetId) {
  (void)Targets;
  (void)TargetId;
  return 0u;
}

/* ---- EDID ---- */

static unsigned int BlockSumOk(const unsigned char *Block) {
  unsigned int i, sum = 0u;

  for (i = 0u; i < ADMISSION_DISPLAY_EDID_BLOCK; ++i)
    sum += Block[i];
  return (sum & 0xffu) == 0u;
}

/* One 18-byte detailed timing descriptor; 0 for a display descriptor
 * (pixel clock 0), an interlaced timing or zero totals. */
static unsigned int ParseDtd(const unsigned char *D, ADMISSION_DISPLAY_MODE *Mode) {
  unsigned int clock10k = (unsigned int)D[0] | ((unsigned int)D[1] << 8);
  unsigned int hActive, hBlank, vActive, vBlank;
  unsigned long long total, milliHz;

  if (clock10k == 0u || (D[17] & 0x80u) != 0u)
    return 0u;
  hActive = (unsigned int)D[2] | (((unsigned int)D[4] & 0xf0u) << 4);
  hBlank = (unsigned int)D[3] | (((unsigned int)D[4] & 0x0fu) << 8);
  vActive = (unsigned int)D[5] | (((unsigned int)D[7] & 0xf0u) << 4);
  vBlank = (unsigned int)D[6] | (((unsigned int)D[7] & 0x0fu) << 8);
  total = (unsigned long long)(hActive + hBlank) * (vActive + vBlank);
  if (!hActive || !vActive || !total)
    return 0u;
  /* refresh = clock / total; clock in Hz = clock10k * 10^4, result in mHz */
  milliHz = ((unsigned long long)clock10k * 10000000ull + total / 2u) / total;
  Mode->Width = hActive;
  Mode->Height = vActive;
  Mode->RefreshMilliHz = (unsigned int)milliHz;
  Mode->PixelClockKHz = clock10k * 10u;
  Mode->HTotal = hActive + hBlank;
  Mode->VTotal = vActive + vBlank;
  Mode->Preferred = 0u;
  return 1u;
}

static void AddMode(const ADMISSION_DISPLAY_MODE *Mode, ADMISSION_DISPLAY_MODE *Modes,
                    unsigned int Max, unsigned int *Count) {
  unsigned int i;

  for (i = 0u; i < *Count; ++i)
    if (SameMode(&Modes[i], Mode))
      return;
  if (*Count < Max)
    Modes[(*Count)++] = *Mode;
}

unsigned int AdmissionDisplayEdidModes(const unsigned char *Edid, unsigned int Length,
                                       ADMISSION_DISPLAY_MODE *Modes, unsigned int Max,
                                       unsigned int *Count) {
  static const unsigned char header[8] = {0x00u, 0xffu, 0xffu, 0xffu,
                                          0xffu, 0xffu, 0xffu, 0x00u};
  unsigned int i, ext, blocks;
  ADMISSION_DISPLAY_MODE m;

  *Count = 0u;
  if (Edid == 0 || Length < ADMISSION_DISPLAY_EDID_BLOCK || !BlockSumOk(Edid))
    return 0u;
  for (i = 0u; i < 8u; ++i)
    if (Edid[i] != header[i])
      return 0u;
  for (i = 0u; i < 4u; ++i) {
    if (ParseDtd(Edid + 54u + 18u * i, &m)) {
      m.Preferred = (i == 0u) ? 1u : 0u;
      AddMode(&m, Modes, Max, Count);
    }
  }
  blocks = Length / ADMISSION_DISPLAY_EDID_BLOCK;
  ext = Edid[126];
  for (i = 1u; i <= ext && i < blocks; ++i) {
    const unsigned char *b = Edid + ADMISSION_DISPLAY_EDID_BLOCK * i;
    unsigned int d, off;

    if (b[0] != 0x02u || !BlockSumOk(b)) /* CTA-861 only */
      continue;
    d = b[2];
    if (d < 4u || d > ADMISSION_DISPLAY_EDID_BLOCK - 1u)
      continue;
    for (off = d; off + 18u <= ADMISSION_DISPLAY_EDID_BLOCK - 1u; off += 18u) {
      if (b[off] == 0u && b[off + 1u] == 0u)
        break;
      if (ParseDtd(b + off, &m))
        AddMode(&m, Modes, Max, Count);
    }
  }
  return 1u;
}

static unsigned int RefreshClose(unsigned int A, unsigned int B) {
  unsigned int d = A > B ? A - B : B - A;
  return (unsigned long long)d * 200u <= (unsigned long long)(A > B ? A : B); /* 0.5 % */
}

static unsigned int LinkFits(const ADMISSION_DISPLAY_MODE *M, unsigned long long LinkKbps,
                             unsigned int WireBpp) {
  /* need = W * H * Hz * bits * 1.12 (blanking), in kbit/s */
  unsigned long long need = (unsigned long long)M->Width * M->Height *
                            M->RefreshMilliHz / 1000u * WireBpp * 112u / 100u / 1000u;
  return need <= LinkKbps;
}

unsigned int AdmissionDisplayModesMerge(const ADMISSION_DISPLAY_MODE *Edid, unsigned int EdidCount,
                                        const ADMISSION_DISPLAY_MODE *Pipe, unsigned int PipeCount,
                                        unsigned long long LinkKbps, unsigned int WireBpp,
                                        ADMISSION_DISPLAY_MODE *Out, unsigned int Max) {
  unsigned int i, j, n = 0u;

  if (EdidCount == 0u) {
    for (j = 0u; j < PipeCount; ++j)
      if (LinkFits(&Pipe[j], LinkKbps, WireBpp))
        AddMode(&Pipe[j], Out, Max, &n);
    return n;
  }
  for (i = 0u; i < EdidCount; ++i) {
    for (j = 0u; j < PipeCount; ++j) {
      if (Pipe[j].Width == Edid[i].Width && Pipe[j].Height == Edid[i].Height &&
          RefreshClose(Pipe[j].RefreshMilliHz, Edid[i].RefreshMilliHz) &&
          LinkFits(&Edid[i], LinkKbps, WireBpp)) {
        ADMISSION_DISPLAY_MODE m = Pipe[j]; /* the pipe's refresh is what SET_MODE uses */
        m.PixelClockKHz = Edid[i].PixelClockKHz;
        m.HTotal = Edid[i].HTotal;
        m.VTotal = Edid[i].VTotal;
        m.Preferred = Edid[i].Preferred;
        AddMode(&m, Out, Max, &n);
        break;
      }
    }
  }
  return n;
}

/* ---- TBX-S2a 3/3: signal timing, topology, external path ---- */

unsigned int AdmissionDisplaySignalFromMode(const ADMISSION_DISPLAY_MODE *Mode,
                                            ADMISSION_DISPLAY_SIGNAL *Signal) {
  unsigned long long rate;
  unsigned int ht, vt;

  if (!Mode->Width || !Mode->Height || !Mode->RefreshMilliHz)
    return 0u;
  ht = Mode->HTotal >= Mode->Width ? Mode->HTotal : Mode->Width + 160u;
  vt = Mode->VTotal >= Mode->Height ? Mode->VTotal : Mode->Height + 41u;
  if (Mode->PixelClockKHz)
    rate = (unsigned long long)Mode->PixelClockKHz * 1000u;
  else
    rate = ((unsigned long long)ht * vt * Mode->RefreshMilliHz + 500u) / 1000u;
  if (rate > 0xffffffffull)
    return 0u; /* HSyncFreq.Numerator is 32-bit */
  Signal->ActiveWidth = Mode->Width;
  Signal->ActiveHeight = Mode->Height;
  Signal->TotalWidth = ht;
  Signal->TotalHeight = vt;
  Signal->PixelRate = rate;
  Signal->HSyncNumerator = (unsigned int)rate;
  Signal->HSyncDenominator = ht;
  Signal->VSyncNumerator = Mode->RefreshMilliHz;
  Signal->VSyncDenominator = 1000u;
  return 1u;
}

unsigned int AdmissionDisplayTopologyOk(const ADMISSION_DISPLAY_TARGETS *Targets,
                                        const ADMISSION_DISPLAY_PATH *Paths, unsigned int Count) {
  unsigned int i, j;

  for (i = 0u; i < Count; ++i) {
    const ADMISSION_DISPLAY_PATH *p = &Paths[i];
    if (!AdmissionDisplayTargetsPathOk(Targets, p->Source, p->Target))
      return 0u;
    if (p->Target == 0u && p->Source != 0u)
      return 0u;
    if (p->Source != 0u && p->Source != p->Target)
      return 0u;
    for (j = 0u; j < i; ++j)
      if (Paths[j].Target == p->Target)
        return 0u;
  }
  return 1u;
}

unsigned int AdmissionDisplayExternalPathOk(const ADMISSION_DISPLAY_TARGETS *Targets,
                                            unsigned int Target, unsigned int HaveSource,
                                            unsigned int SourceWidth, unsigned int SourceHeight,
                                            unsigned int HaveTarget, unsigned int TargetWidth,
                                            unsigned int TargetHeight,
                                            unsigned int TargetRefreshMilliHz) {
  const ADMISSION_DISPLAY_TARGET *t;
  unsigned int i;

  if (Target == 0u || !AdmissionDisplayTargetsConnected(Targets, Target))
    return 0u;
  t = &Targets->Target[Target];
  if (HaveTarget) {
    if (!AdmissionDisplayTargetsModeOk(Targets, Target, TargetWidth, TargetHeight,
                                       TargetRefreshMilliHz))
      return 0u;
    return !HaveSource || (SourceWidth == TargetWidth && SourceHeight == TargetHeight);
  }
  if (!HaveSource)
    return 1u;
  for (i = 0u; i < t->ModeCount; ++i)
    if (t->Modes[i].Width == SourceWidth && t->Modes[i].Height == SourceHeight)
      return 1u;
  return 0u;
}

unsigned int AdmissionDisplayTargetModeFitsSource(const ADMISSION_DISPLAY_MODE *Mode,
                                                  unsigned int HaveSource, unsigned int SourceWidth,
                                                  unsigned int SourceHeight) {
  return !HaveSource || (Mode->Width == SourceWidth && Mode->Height == SourceHeight);
}

unsigned int AdmissionDisplayExternalPrimaryOk(const ADMISSION_DISPLAY_TARGETS *Targets,
                                               unsigned int Source, unsigned int Width,
                                               unsigned int Height) {
  const ADMISSION_DISPLAY_TARGET *t;
  unsigned int i;

  if (Source == 0u || !AdmissionDisplayTargetsConnected(Targets, Source))
    return 0u;
  t = &Targets->Target[Source];
  for (i = 0u; i < t->ModeCount; ++i)
    if (t->Modes[i].Width == Width && t->Modes[i].Height == Height)
      return 1u;
  return 0u;
}

unsigned int AdmissionDisplayExternalPlaneOk(const ADMISSION_DISPLAY_TARGETS *Targets,
                                             unsigned int Source, unsigned int LayerIndex,
                                             unsigned int SrcWidth, unsigned int SrcHeight,
                                             int DstLeft, int DstTop, unsigned int DstWidth,
                                             unsigned int DstHeight, unsigned int RotationIdentity) {
  const ADMISSION_DISPLAY_TARGET *t;

  if (Source == 0u || !AdmissionDisplayTargetsConnected(Targets, Source))
    return 0u;
  t = &Targets->Target[Source];
  if (!t->Committed || t->Source != Source || LayerIndex != 0u || !RotationIdentity)
    return 0u;
  return DstLeft == 0 && DstTop == 0 && SrcWidth == t->Mode.Width &&
         SrcHeight == t->Mode.Height && DstWidth == t->Mode.Width &&
         DstHeight == t->Mode.Height;
}

/* Review finding 6.  One period lasts 1e10 / RefreshMilliHz units of 100 ns.
 * Products are split so nothing overflows for any 64-bit time. */
#define ADMISSION_VSYNC_SCALE 10000000000ull /* 100 ns units per second x 1000 */
#define ADMISSION_VSYNC_MIN_MHZ 1000u
#define ADMISSION_VSYNC_MAX_MHZ 1000000u
#define ADMISSION_VSYNC_U64_MAX 0xffffffffffffffffull

static unsigned int VsyncRateOk(const ADMISSION_DISPLAY_VSYNC *Vsync) {
  return Vsync->RefreshMilliHz >= ADMISSION_VSYNC_MIN_MHZ &&
         Vsync->RefreshMilliHz <= ADMISSION_VSYNC_MAX_MHZ;
}

void AdmissionDisplayVsyncStart(ADMISSION_DISPLAY_VSYNC *Vsync, unsigned int RefreshMilliHz) {
  Vsync->Phase100ns = 0ull;
  Vsync->LastPeriod = 0ull;
  Vsync->RefreshMilliHz = RefreshMilliHz;
  Vsync->Valid = 0u;
}

void AdmissionDisplayVsyncLatch(ADMISSION_DISPLAY_VSYNC *Vsync, unsigned long long Now100ns) {
  Vsync->Phase100ns = Now100ns;
  Vsync->LastPeriod = 0ull;
  Vsync->Valid = VsyncRateOk(Vsync);
}

unsigned int AdmissionDisplayVsyncAdvance(ADMISSION_DISPLAY_VSYNC *Vsync,
                                          unsigned long long Now100ns) {
  unsigned long long elapsed, period, rate;

  if (!Vsync->Valid || !VsyncRateOk(Vsync) || Now100ns < Vsync->Phase100ns)
    return 0u;
  rate = Vsync->RefreshMilliHz;
  elapsed = Now100ns - Vsync->Phase100ns;
  period = (elapsed / ADMISSION_VSYNC_SCALE) * rate +
           ((elapsed % ADMISSION_VSYNC_SCALE) * rate) / ADMISSION_VSYNC_SCALE;
  if (period <= Vsync->LastPeriod)
    return 0u;
  Vsync->LastPeriod = period;
  return 1u;
}

unsigned int AdmissionDisplayVsyncDeadline(const ADMISSION_DISPLAY_VSYNC *Vsync,
                                           unsigned long long *Deadline100ns) {
  unsigned long long n, rate, delta, fraction;

  if (!Vsync->Valid || !VsyncRateOk(Vsync) || Vsync->LastPeriod == ADMISSION_VSYNC_U64_MAX)
    return 0u;
  rate = Vsync->RefreshMilliHz;
  n = Vsync->LastPeriod + 1ull;
  /* ceil(n * SCALE / rate) = (n / rate) * SCALE + ceil((n % rate) * SCALE / rate) */
  if (n / rate > ADMISSION_VSYNC_U64_MAX / ADMISSION_VSYNC_SCALE)
    return 0u;
  delta = (n / rate) * ADMISSION_VSYNC_SCALE;
  fraction = ((n % rate) * ADMISSION_VSYNC_SCALE + rate - 1ull) / rate;
  if (fraction > ADMISSION_VSYNC_U64_MAX - delta)
    return 0u;
  delta += fraction;
  if (delta > ADMISSION_VSYNC_U64_MAX - Vsync->Phase100ns)
    return 0u;
  *Deadline100ns = Vsync->Phase100ns + delta;
  return 1u;
}
