#ifndef APPLE_AGX_DISPLAY_TARGETS_H
#define APPLE_AGX_DISPLAY_TARGETS_H

/* TBX-S2a: display targets as data (docs/drivers/tb-extdisplay/
 * KMD_SECOND_TARGET.md on the TBX line).  Pure: neutral integers only, no
 * Windows header, so it compiles in the kernel (MSVC /W4 /WX) and in the
 * host test tests/display_targets_test.c.
 *
 * Classification (AGENTS.md "Keep display-only and full WDDM contracts
 * separate"): FULL GRAPHICS.  The AppleAgx KMD is a full WDDM 3.x driver;
 * per-target presentation is the flip path (DxgkDdiSetVidPnSourceAddress /
 * ...WithMultiPlaneOverlay3 on the source a target is committed to) and
 * vsync is DXGK_INTERRUPT_CRTC_VSYNC with VidPnTargetId (d3dkmddi.h
 * DXGKARGCB_NOTIFY_INTERRUPT_DATA.CrtcVsync.VidPnTargetId).  The
 * DISPLAY_ONLY path (DxgkDdiPresentDisplayOnly, KMDOD) does not apply.
 * Child status / descriptor / hot-plug (DXGK_CHILD_DESCRIPTOR,
 * DXGK_CHILD_STATUS, DXGK_DEVICE_DESCRIPTOR, DXGKCB_INDICATE_CHILD_STATUS
 * at <= DISPATCH_LEVEL, dispmprt.h) are common to both models.
 *
 * Default = today: with the switch (Wom1ExternalDisplays) off, or one broker
 * instance, there is one source, one child (internal panel, ChildUid 0) and
 * only the path 0 -> 0. */

/* The external display pages (TBX-S1p-b, INSTANCE_PAGE_S1PB.md on the TBX
 * line): one optional memory resource of the GPU device.  Mu publishes it
 * only when m1n1 advertises external instances; the resource checks at
 * StartDevice take it with or without the switch. */
#define ADMISSION_DISPLAY_INSTANCE_BASE 0x300030000ull
#define ADMISSION_DISPLAY_INSTANCE_SIZE 0x10000u
#define ADMISSION_DISPLAY_INSTANCE_STRIDE 0x4000u

#define ADMISSION_DISPLAY_TARGETS_MAX 4u
#define ADMISSION_DISPLAY_MODES_MAX 32u
#define ADMISSION_DISPLAY_EDID_BLOCK 128u

typedef enum _ADMISSION_DISPLAY_OUTPUT {
  AdmissionDisplayOutputInternal = 0,           /* D3DKMDT_VOT_INTERNAL */
  AdmissionDisplayOutputDisplayPortExternal = 1 /* D3DKMDT_VOT_DISPLAYPORT_EXTERNAL */
} ADMISSION_DISPLAY_OUTPUT;

typedef struct _ADMISSION_DISPLAY_MODE {
  unsigned int Width;
  unsigned int Height;
  unsigned int RefreshMilliHz;
  unsigned int PixelClockKHz; /* 0 = unknown */
  unsigned int HTotal;        /* 0 = unknown */
  unsigned int VTotal;        /* 0 = unknown */
  unsigned int Preferred;     /* 0 or 1 */
} ADMISSION_DISPLAY_MODE;

typedef struct _ADMISSION_DISPLAY_TARGET {
  unsigned int Connected;
  unsigned int ModeListSeq;
  unsigned int ModeCount;
  ADMISSION_DISPLAY_MODE Modes[ADMISSION_DISPLAY_MODES_MAX];
  unsigned int Committed;
  unsigned int Source;
  ADMISSION_DISPLAY_MODE Mode;
  unsigned int Visible;
} ADMISSION_DISPLAY_TARGET;

typedef struct _ADMISSION_DISPLAY_TARGETS {
  unsigned int SwitchOn;  /* Wom1ExternalDisplays == 1 */
  unsigned int Instances; /* broker display instances (1 = panel only) */
  unsigned int Clone;     /* admit source 0 -> every target */
  unsigned int Count;     /* sources == children == targets */
  ADMISSION_DISPLAY_TARGET Target[ADMISSION_DISPLAY_TARGETS_MAX];
} ADMISSION_DISPLAY_TARGETS;

typedef struct _ADMISSION_DISPLAY_CHILD {
  unsigned int ChildUid;
  unsigned int AcpiUid;
  ADMISSION_DISPLAY_OUTPUT Output;
  unsigned int Instance; /* broker instance that scans this target */
} ADMISSION_DISPLAY_CHILD;

/* Displays (panel included) advertised in the panel broker's capabilities
 * bits 19:16; 1 = no external pages, and they must not be touched. */
unsigned int AdmissionDisplayInstancesAdvertised(unsigned int Capabilities);
/* The count to use: the page's INSTANCE register must agree with the
 * capabilities, else 1. */
unsigned int AdmissionDisplayInstanceCount(unsigned int Capabilities,
                                           unsigned int InstanceRegister);

/* StartDevice: Count = 1 unless SwitchOn and Instances > 1 (capped). */
void AdmissionDisplayTargetsInit(ADMISSION_DISPLAY_TARGETS *Targets, unsigned int SwitchOn,
                                 unsigned int Instances, unsigned int Clone,
                                 const ADMISSION_DISPLAY_MODE *PanelMode);
/* QueryChildRelations entry Uid; 0 past Count.  Child 0 keeps today's
 * descriptor (internal, HpdAwarenessInterruptible, AcpiUid 0). */
unsigned int AdmissionDisplayTargetsChild(const ADMISSION_DISPLAY_TARGETS *Targets,
                                          unsigned int Uid, ADMISSION_DISPLAY_CHILD *Child);
unsigned int AdmissionDisplayTargetsSourceOk(const ADMISSION_DISPLAY_TARGETS *Targets,
                                             unsigned int Source);
unsigned int AdmissionDisplayTargetsTargetOk(const ADMISSION_DISPLAY_TARGETS *Targets,
                                             unsigned int Target);
/* QueryChildStatus(StatusConnection). */
unsigned int AdmissionDisplayTargetsConnected(const ADMISSION_DISPLAY_TARGETS *Targets,
                                              unsigned int Target);
/* VidPN path admission: identity; 0 -> k with Clone; connected targets only. */
unsigned int AdmissionDisplayTargetsPathOk(const ADMISSION_DISPLAY_TARGETS *Targets,
                                           unsigned int Source, unsigned int Target);
/* Connector update of external target (>= 1): nonzero when the KMD must
 * call DxgkCbIndicateChildStatus.  A disconnect or a new list drops the
 * target's committed state. */
unsigned int AdmissionDisplayTargetsConnector(ADMISSION_DISPLAY_TARGETS *Targets,
                                              unsigned int Target, unsigned int Connected,
                                              unsigned int ModeListSeq,
                                              const ADMISSION_DISPLAY_MODE *Modes,
                                              unsigned int Count);
unsigned int AdmissionDisplayTargetsModeOk(const ADMISSION_DISPLAY_TARGETS *Targets,
                                           unsigned int Target, unsigned int Width,
                                           unsigned int Height, unsigned int RefreshMilliHz);
/* RecommendMonitorModes: a Preferred mode first, else the largest area,
 * then the refresh nearest 60 Hz, then the earlier entry. */
unsigned int AdmissionDisplayTargetsPreferred(const ADMISSION_DISPLAY_TARGETS *Targets,
                                              unsigned int Target,
                                              ADMISSION_DISPLAY_MODE *Mode);
unsigned int AdmissionDisplayTargetsCommit(ADMISSION_DISPLAY_TARGETS *Targets,
                                           unsigned int Source, unsigned int Target,
                                           const ADMISSION_DISPLAY_MODE *Mode);
/* Targets a flip on Source goes to (bit mask). */
unsigned int AdmissionDisplayTargetsPresentMask(const ADMISSION_DISPLAY_TARGETS *Targets,
                                                unsigned int Source);
/* Vsync of broker instance -> VidPnTargetId (identity; 0 when unknown). */
unsigned int AdmissionDisplayTargetsVsyncTarget(const ADMISSION_DISPLAY_TARGETS *Targets,
                                                unsigned int Instance);
/* StopDeviceAndReleasePostDisplayOwnership: always the internal panel. */
unsigned int AdmissionDisplayTargetsPostTarget(const ADMISSION_DISPLAY_TARGETS *Targets,
                                               unsigned int TargetId);

/* EDID (VESA E-EDID 1.4 base block + CTA-861 extension blocks): detailed
 * timing descriptors as modes; the first DTD of the base block is
 * Preferred.  0 when the base block is not a valid EDID (header, checksum);
 * extension blocks with a bad checksum are skipped.  Count <= Max. */
unsigned int AdmissionDisplayEdidModes(const unsigned char *Edid, unsigned int Length,
                                       ADMISSION_DISPLAY_MODE *Modes, unsigned int Max,
                                       unsigned int *Count);

/* The modes the target can use: EDID modes the pipe also offers (Width,
 * Height equal, refresh within 0.5 %) and the link carries
 * (W x H x Hz x WireBpp x 1.12 <= LinkKbps); with no EDID, the pipe's list
 * filtered by the link.  Out keeps the EDID's Preferred flag. */
unsigned int AdmissionDisplayModesMerge(const ADMISSION_DISPLAY_MODE *Edid, unsigned int EdidCount,
                                        const ADMISSION_DISPLAY_MODE *Pipe, unsigned int PipeCount,
                                        unsigned long long LinkKbps, unsigned int WireBpp,
                                        ADMISSION_DISPLAY_MODE *Out, unsigned int Max);


/* TBX-S2a 3/3: the D3DKMDT_VIDEO_SIGNAL_INFO numbers of a target mode.
 * VSync = RefreshMilliHz / 1000 exactly; totals and pixel rate from the
 * mode when known (EDID), else active + CVT reduced-blanking minimums
 * (H + 160, V + 41) and PixelRate = HTotal * VTotal * Hz.  HSync =
 * PixelRate / HTotal. */
typedef struct _ADMISSION_DISPLAY_SIGNAL {
  unsigned int ActiveWidth, ActiveHeight;
  unsigned int TotalWidth, TotalHeight;
  unsigned long long PixelRate;
  unsigned int HSyncNumerator, HSyncDenominator;
  unsigned int VSyncNumerator, VSyncDenominator;
} ADMISSION_DISPLAY_SIGNAL;
unsigned int AdmissionDisplaySignalFromMode(const ADMISSION_DISPLAY_MODE *Mode,
                                            ADMISSION_DISPLAY_SIGNAL *Signal);

/* A VidPN topology given as (source, target) pairs: every path admitted
 * (PathOk), each target at most once, an external source (k >= 1) only on
 * its own target, and the panel target only from source 0. */
typedef struct _ADMISSION_DISPLAY_PATH {
  unsigned int Source;
  unsigned int Target;
} ADMISSION_DISPLAY_PATH;
unsigned int AdmissionDisplayTopologyOk(const ADMISSION_DISPLAY_TARGETS *Targets,
                                        const ADMISSION_DISPLAY_PATH *Paths, unsigned int Count);

/* An external path's pinned modes: the target mode must be in the target's
 * list (exact size and refresh); a pinned source must have the target's
 * size (no scaling on external targets in this version). */
unsigned int AdmissionDisplayExternalPathOk(const ADMISSION_DISPLAY_TARGETS *Targets,
                                            unsigned int Target, unsigned int HaveSource,
                                            unsigned int SourceWidth, unsigned int SourceHeight,
                                            unsigned int HaveTarget, unsigned int TargetWidth,
                                            unsigned int TargetHeight,
                                            unsigned int TargetRefreshMilliHz);

/* Review finding 7: a target mode is cofunctional with a pinned source
 * only at the source's size (external paths are identity-scaled). */
unsigned int AdmissionDisplayTargetModeFitsSource(const ADMISSION_DISPLAY_MODE *Mode,
                                                  unsigned int HaveSource, unsigned int SourceWidth,
                                                  unsigned int SourceHeight);

/* Review finding 1: a shared primary for source k >= 1 must have the size
 * of one of target k's modes (identity). */
unsigned int AdmissionDisplayExternalPrimaryOk(const ADMISSION_DISPLAY_TARGETS *Targets,
                                               unsigned int Source, unsigned int Width,
                                               unsigned int Height);

/* Callback-order check 2026-11-17: an overlay plane on an external source
 * is supported only as that source's full-screen primary: layer 0, source
 * and destination rectangles of the committed mode at the origin (no
 * scaling, no clip), identity rotation. */
unsigned int AdmissionDisplayExternalPlaneOk(const ADMISSION_DISPLAY_TARGETS *Targets,
                                             unsigned int Source, unsigned int LayerIndex,
                                             unsigned int SrcWidth, unsigned int SrcHeight,
                                             int DstLeft, int DstTop, unsigned int DstWidth,
                                             unsigned int DstHeight, unsigned int RotationIdentity);

/* Review finding 6: software vsync of an external target between flips.
 * Time in 100 ns units (KeQueryInterruptTime).  The period grid starts at
 * the latch of a real flip (that latch is the period's vsync, reported by
 * the ISR); period n ends at Phase + ceil(n * 1e10 / RefreshMilliHz).
 * Advance is nonzero once per new period (missed periods coalesce).  No
 * vsync before the first latch or with a refresh outside 1..1000 Hz. */
typedef struct _ADMISSION_DISPLAY_VSYNC {
  unsigned long long Phase100ns;
  unsigned long long LastPeriod;
  unsigned int RefreshMilliHz;
  unsigned int Valid; /* a latch set the phase */
} ADMISSION_DISPLAY_VSYNC;
void AdmissionDisplayVsyncStart(ADMISSION_DISPLAY_VSYNC *Vsync, unsigned int RefreshMilliHz);
void AdmissionDisplayVsyncLatch(ADMISSION_DISPLAY_VSYNC *Vsync, unsigned long long Now100ns);
unsigned int AdmissionDisplayVsyncAdvance(ADMISSION_DISPLAY_VSYNC *Vsync,
                                          unsigned long long Now100ns);
unsigned int AdmissionDisplayVsyncDeadline(const ADMISSION_DISPLAY_VSYNC *Vsync,
                                           unsigned long long *Deadline100ns);

#endif
