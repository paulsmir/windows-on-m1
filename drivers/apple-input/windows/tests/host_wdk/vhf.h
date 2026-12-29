/* Host stand-in, see ntddk.h. */
#pragma once
typedef void *VHFHANDLE;
typedef struct { PUCHAR reportBuffer; ULONG reportBufferLen; UCHAR reportId; } HID_XFER_PACKET, *PHID_XFER_PACKET;
typedef struct { PDEVICE_OBJECT DeviceObject; USHORT ReportDescriptorLength;
                 PUCHAR ReportDescriptor; PVOID VhfClientContext; } VHF_CONFIG;
typedef VOID EVT_VHF_ASYNC_OPERATION(PVOID, PVOID, PVOID, PHID_XFER_PACKET);
static inline void VHF_CONFIG_INIT(VHF_CONFIG *c, PDEVICE_OBJECT o, USHORT n, PUCHAR d)
{
    memset(c, 0, sizeof(*c));
    c->DeviceObject = o;
    c->ReportDescriptorLength = n;
    c->ReportDescriptor = d;
}
NTSTATUS VhfCreate(VHF_CONFIG *, VHFHANDLE *);
NTSTATUS VhfStart(VHFHANDLE);
VOID VhfDelete(VHFHANDLE, BOOLEAN);
NTSTATUS VhfReadReportSubmit(VHFHANDLE, PHID_XFER_PACKET);
