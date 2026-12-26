#ifndef APPLE_AGX_RENDER_PRESENT_H
#define APPLE_AGX_RENDER_PRESENT_H

#include "render_allocation.h"
#include "apple_agx_gdi.h"

#define ADMISSION_PRESENT_BLT_MAGIC 0x42504152u /* RAPB */
#define ADMISSION_PRESENT_BLT_VERSION 1u
#define ADMISSION_PRESENT_BLT_GPUVA_VERSION 2u
/* Wom1GdiAccel: a present into a window's GDI texture. As version 2, but only
 * the GPU job can run it: the destination rectangle is signed (a child window
 * may begin left of or above its parent's surface), source and destination
 * may differ in size (the back buffer keeps its size while the window does
 * not), and the destination may be A8B8G8R8 or X8B8G8R8 too. Every CPU copy
 * asks for version 1 or 2 and refuses it. */
#define ADMISSION_PRESENT_BLT_GPUONLY_VERSION 3u
/* The largest rectangle coordinate and extent of such a present. */
#define ADMISSION_PRESENT_BLT_MAX_EXTENT 16384
#define ADMISSION_PRESENT_BLT_DMA_MAX 4096u

#define ADMISSION_PRESENT_OPEN_OK 0u
#define ADMISSION_PRESENT_OPEN_NULL_HANDLE 1u
#define ADMISSION_PRESENT_OPEN_BAD_MAGIC 2u
#define ADMISSION_PRESENT_OPEN_FOREIGN_DEVICE 3u
#define ADMISSION_PRESENT_OPEN_NULL_ALLOCATION 4u
#define ADMISSION_PRESENT_OPEN_BAD_ALLOCATION_MAGIC 5u
#define ADMISSION_PRESENT_OPEN_BAD_DESCRIPTION 6u
#define ADMISSION_PRESENT_OPEN_READ_ONLY 7u

typedef struct _ADMISSION_PRESENT_OPEN_ENDPOINT {
  unsigned int Index, Reason, Segment, WriteOperation;
  unsigned long long Handle, GpuVirtualAddress, OpenedDevice, Allocation;
  unsigned int OpenedMagic, AllocationMagic, ReadOnly, DescriptionMagic;
} ADMISSION_PRESENT_OPEN_ENDPOINT;

typedef struct _ADMISSION_PRESENT_BLT_COMMAND {
  unsigned int Magic, Version, Bytes, RectCount;
  ADMISSION_ALLOCATION_DESCRIPTION SourceDescription;
  ADMISSION_ALLOCATION_DESCRIPTION DestinationDescription;
  APPLE_AGX_GDI_RECT SourceRect, DestinationRect;
  /* Private software-copy encoding: high byte segment id, low56 segment
   * address. These are Windows segment coordinates, never host physical PA. */
  unsigned long long SourceLocation, DestinationLocation, ContextToken;
} ADMISSION_PRESENT_BLT_COMMAND;

typedef struct _ADMISSION_PRESENT_BLT_INPUT {
  ADMISSION_PRESENT_BLT_COMMAND Command;
  const APPLE_AGX_GDI_RECT *Rects;
  unsigned int RectCount, MultipassOffset, SameAllocation;
} ADMISSION_PRESENT_BLT_INPUT;

/* What a blt between two D3DDDIFORMATs does to each 32-bit pixel. Allowed:
 * A8R8G8B8 -> A8R8G8B8, A8R8G8B8 -> X8R8G8B8, X8R8G8B8 -> X8R8G8B8 unchanged;
 * X8R8G8B8 -> A8R8G8B8 with alpha 0xff; A8B8G8R8 or X8B8G8R8 -> either BGRA
 * format with red and blue exchanged (alpha 0xff when an X8 source meets an A8
 * destination). Every other pair is refused; AdmissionPresentPair adds the
 * RGBA destinations of a GPU-only present (version 3). The GPU job does all
 * of them; the CPU copy does only the unchanged ones. */
#define ADMISSION_PRESENT_PAIR_REFUSED 0u
#define ADMISSION_PRESENT_PAIR_COPY 1u
#define ADMISSION_PRESENT_PAIR_SWAP 2u   /* bit: exchange red and blue */
#define ADMISSION_PRESENT_PAIR_OPAQUE 4u /* bit: alpha 0xff */
unsigned int AdmissionPresentFormatPair(unsigned int Source,
                                        unsigned int Destination);
/* The pair of a command, by its version. */
unsigned int AdmissionPresentPair(const ADMISSION_PRESENT_BLT_COMMAND *Command);
/* Why AdmissionPresentBltEncode refuses an input, for the receipt. */
#define ADMISSION_PRESENT_BLT_ACCEPTED 0u
#define ADMISSION_PRESENT_BLT_BAD_ARGUMENT 1u
#define ADMISSION_PRESENT_BLT_BAD_DESCRIPTION 2u
#define ADMISSION_PRESENT_BLT_BAD_FORMAT_PAIR 3u
#define ADMISSION_PRESENT_BLT_BAD_RECT 4u   /* empty, or outside a surface */
#define ADMISSION_PRESENT_BLT_STRETCH 5u    /* source and destination size */
#define ADMISSION_PRESENT_BLT_BAD_SUBRECT 6u
#define ADMISSION_PRESENT_BLT_SPLIT_OVERLAP 7u
#define ADMISSION_PRESENT_BLT_NOT_ENCODED 8u /* LinearToSrgb, linear pixels */
unsigned int AdmissionPresentBltRefusal(
    const ADMISSION_PRESENT_BLT_INPUT *Input);

typedef int (*ADMISSION_PRESENT_COPY_IO)(void *Context,
    unsigned long long Offset, void *Bytes, unsigned int ByteCount);
typedef int (*ADMISSION_PRESENT_GPUVA_TRANSLATE)(void *Context,
    unsigned long long GpuVa, unsigned long long *GuestIpa);
typedef int (*ADMISSION_PRESENT_GPUVA_READ)(void *Context,
    unsigned long long GuestIpa, void *Bytes, unsigned int ByteCount);
typedef int (*ADMISSION_PRESENT_GPUVA_WRITE)(void *Context,
    unsigned long long GuestIpa, const void *Bytes, unsigned int ByteCount,
    int Commit);

/* DXGK_PRESENTFLAGS of a blt that this driver copies: Blt alone, or with
 * LinearToSrgb (d3dkmddi.h, 0x40), which Windows adds for the half-float back
 * buffer of a window (EXP3310: refused, every present came back as occluded).
 * Its allocation holds 8-bit pixels which the user-mode driver has encoded as
 * sRGB before the present and marked ADMISSION_PRESENT_RESOURCE_SRGB_ENCODED:
 * the copy is the same one.
 * An unmarked source may hold linear 8-bit pixels. A Direct3D 9 program asks
 * for that with D3DPRESENT_LINEAR_CONTENT, which takes effect where
 * D3DCAPS3_LINEAR_TO_SRGB_PRESENTATION is reported; here D3D9On12 reports it,
 * always. The copy does not encode, so that present stays refused. */
#define ADMISSION_PRESENT_FLAG_LINEAR_TO_SRGB 0x40u
int AdmissionPresentBltFlags(unsigned int Flags);
int AdmissionPresentColourReady(unsigned int Flags, unsigned int SrgbEncoded);
int AdmissionPresentLocationEncode(unsigned int Segment,
    unsigned long long Address, unsigned long long *Location);
int AdmissionPresentLocationDecode(unsigned long long Location,
    unsigned int *Segment, unsigned long long *Address);
int AdmissionPresentBltEncode(const ADMISSION_PRESENT_BLT_INPUT *Input,
    void *Buffer, unsigned int Capacity, unsigned int *BytesUsed,
    unsigned int *NextRect);
int AdmissionPresentBltValidate(const void *Buffer, unsigned int Bytes,
    int RequireResidency, ADMISSION_PRESENT_BLT_COMMAND *Command);
int AdmissionPresentBltScratchBytes(const ADMISSION_PRESENT_BLT_COMMAND *Command,
    unsigned int *Bytes);
int AdmissionPresentBltExecute(const void *Buffer, unsigned int Bytes,
    ADMISSION_PRESENT_COPY_IO ReadSource, ADMISSION_PRESENT_COPY_IO WriteDestination,
    void *IoContext, void *Scratch, unsigned int ScratchBytes,
    unsigned long long *BytesCopied);
int AdmissionPresentBltExecuteGpuva(const void *Buffer, unsigned int Bytes,
    ADMISSION_PRESENT_GPUVA_TRANSLATE Translate,
    ADMISSION_PRESENT_GPUVA_READ Read,
    ADMISSION_PRESENT_GPUVA_WRITE Write, void *Context, void *Scratch,
    unsigned int ScratchBytes, unsigned long long *BytesCopied);
int AdmissionPresentBltExecuteGpuvaSeparate(const void *Buffer,
    unsigned int Bytes, ADMISSION_PRESENT_GPUVA_TRANSLATE SourceTranslate,
    ADMISSION_PRESENT_GPUVA_TRANSLATE DestinationTranslate,
    ADMISSION_PRESENT_GPUVA_READ Read, ADMISSION_PRESENT_GPUVA_WRITE Write,
    void *Context, void *Scratch, unsigned int ScratchBytes,
    unsigned long long *BytesCopied);

#endif
