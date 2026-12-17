#include "kbdbl_device.h"

#ifdef ALLOC_PRAGMA
#pragma alloc_text(PAGE, KbdblEvaluatePsta)
#pragma alloc_text(PAGE, KbdblEvaluatePackage)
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

/*
 * Evaluate a device method that returns a flat Package of integers: KCFG
 * (machine contract, enum kbdbl_kcfg_word order) or PSTH (power-up
 * receipt).  The ACPI driver returns a package as one ACPI_METHOD_ARGUMENT
 * per element.
 */
NTSTATUS KbdblEvaluatePackage(WDFDEVICE Device, const CHAR Method[4],
                              PULONG Words, ULONG Capacity, PULONG Count)
{
    ACPI_EVAL_INPUT_BUFFER input;
    WDF_MEMORY_DESCRIPTOR in_desc, out_desc;
    PACPI_EVAL_OUTPUT_BUFFER output;
    PACPI_METHOD_ARGUMENT argument;
    ULONG_PTR returned = 0;
    ULONG size = 512, i;
    PUCHAR end;
    NTSTATUS status;

    PAGED_CODE();
    if (!Method || !Words || !Count)
        return STATUS_INVALID_PARAMETER;
    *Count = 0;
    output = (PACPI_EVAL_OUTPUT_BUFFER)ExAllocatePool2(POOL_FLAG_PAGED, size,
                                                       KBDBL_POOL_TAG);
    if (!output)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(&input, sizeof(input));
    input.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE;
    input.MethodName[0] = (UCHAR)Method[0];
    input.MethodName[1] = (UCHAR)Method[1];
    input.MethodName[2] = (UCHAR)Method[2];
    input.MethodName[3] = (UCHAR)Method[3];
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&in_desc, &input, sizeof(input));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&out_desc, output, size);
    status = WdfIoTargetSendIoctlSynchronously(WdfDeviceGetIoTarget(Device),
        NULL, IOCTL_ACPI_EVAL_METHOD, &in_desc, &out_desc, NULL, &returned);
    if (NT_SUCCESS(status) &&
        (returned < FIELD_OFFSET(ACPI_EVAL_OUTPUT_BUFFER, Argument) ||
         output->Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE ||
         output->Length > returned || output->Count > Capacity))
        status = STATUS_ACPI_INVALID_DATA;
    if (NT_SUCCESS(status)) {
        argument = output->Argument;
        end = (PUCHAR)output + output->Length;
        for (i = 0; i < output->Count; i++) {
            if ((PUCHAR)argument + FIELD_OFFSET(ACPI_METHOD_ARGUMENT, Data) +
                    sizeof(ULONG) > end ||
                argument->Type != ACPI_METHOD_ARGUMENT_INTEGER ||
                argument->DataLength < sizeof(ULONG)) {
                status = STATUS_ACPI_INVALID_DATA;
                break;
            }
            Words[i] = argument->Argument;
            argument = ACPI_METHOD_NEXT_ARGUMENT(argument);
        }
        if (NT_SUCCESS(status))
            *Count = output->Count;
    }
    ExFreePoolWithTag(output, KBDBL_POOL_TAG);
    return status;
}
