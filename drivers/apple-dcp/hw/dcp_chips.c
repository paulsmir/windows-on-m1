/* SPDX-License-Identifier: MIT */
/*
 * What differs between chips and pipes.  Data only; one row per pipe.  First
 * row: the external display pipe of t8103 with display firmware 13.5.
 *
 * Sources: Asahi Linux arch/arm64/boot/dts/apple/t8103.dtsi (GPL-2.0-only OR
 * MIT): bandwidth words, two usable surfaces, clock; dcp.c and iomfb_plane.h:
 * endpoints, plane limits.  This project's m1n1 dcp_ext.c (MIT): endpoint
 * order and RTKit versions.
 */
#include "dcp_hw.h"

const DCP_PIPE_ROW DcpPipeT8103External = {
    .Label = "t8103-external",
    .Abi = &DcpIomfbAbi13_5,
    .RtkitMin = 11,
    .RtkitMax = 12,
    .EndpointCount = 4,
    .Endpoints =
        {
            {0x20, DcpRoleIdle, false, 0, 0, NULL},
            {0x23, DcpRoleIdle, false, 0, 0, NULL},
            {0x28, DcpRoleMonitor, false, 0xc000, 0, "dcpav-service-epic"},
            {0x2a, DcpRoleLink, true, 0x4000, 0, "dcpdptx-port-epic"},
        },
    .LinkCore = 0,
    .LinkDie = 0,
    .ScratchRegister = 5,
    .ScratchOffset = 0x18,
    .DoorbellRegister = 6,
    .DoorbellBit = 3, /* 2 + number of the pipe */
    .ClockHz = 0,     /* the device tree states 0 for this pipe */
    .Planes = {.Layers = 2, .MinTarget = 32, .MaxUp = 4, .MaxDown = 2},
    /* The firmware lists only what pipe and link can do, and Asahi relies on
     * that too.  No measured limit exists yet; 16384 is Asahi's. */
    .Modes = {.MaxWidth = 16384, .MaxHeight = 16384, .MaxPixelClock = UINT64_MAX},
    .Style =
        {
            .Background = 0xff000000u,
            .ColorSpace = 0,
            .Transfer = 13,
            .PixelSize = 1,
        },
};

const DCP_HW_ROW DcpHwT8103External = {
    .Pipe = &DcpPipeT8103External,
    .DartFormat = &DcpDartT8020,
    .FirmwareStream = 0,
    .ScanoutStream = 0,
    .PiodmaStream = 4,
};
