#include "kbdbl_device.h"

#ifdef ALLOC_PRAGMA
#pragma alloc_text(PAGE, KbdblEvaluatePsta)
#endif

/*
 * Evaluate the device's PSTA method (generated ASL) through the ACPI driver
 * below us: IOCTL_ACPI_EVAL_METHOD, Windows SDK shared/acpiioct.h.  PSTA
 * returns the PMGR ACTUAL power state of FPWM1; 0xF means the block is
 * clocked and its MMIO may be touched.  Apple SoC MMIO in a power-gated
 * block raises an SError, so the driver never trusts _PS0 blindly.
 */
NTSTATUS KbdblEvaluatePsta(WDFDEVICE Device, PULONG Value)
{
    ACPI_EVAL_INPUT_BUFFER input;
    ACPI_EVAL_OUTPUT_BUFFER output;
    WDF_MEMORY_DESCRIPTOR in_desc, out_desc;
    ULONG_PTR returned = 0;
    NTSTATUS status;

    PAGED_CODE();
    if (!Value)
        return STATUS_INVALID_PARAMETER;
    *Value = 0;
    RtlZeroMemory(&input, sizeof(input));
    RtlZeroMemory(&output, sizeof(output));
    input.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE;
    input.MethodName[0] = 'P';
    input.MethodName[1] = 'S';
    input.MethodName[2] = 'T';
    input.MethodName[3] = 'A';
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&in_desc, &input, sizeof(input));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&out_desc, &output, sizeof(output));
    status = WdfIoTargetSendIoctlSynchronously(WdfDeviceGetIoTarget(Device),
        NULL, IOCTL_ACPI_EVAL_METHOD, &in_desc, &out_desc, NULL, &returned);
    if (!NT_SUCCESS(status))
        return status;
    if (returned < sizeof(output) ||
        output.Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE ||
        output.Count != 1 ||
        output.Argument[0].Type != ACPI_METHOD_ARGUMENT_INTEGER)
        return STATUS_ACPI_INVALID_DATA;
    *Value = output.Argument[0].Argument;
    return STATUS_SUCCESS;
}
