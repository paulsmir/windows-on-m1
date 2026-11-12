/*
 * AppleAudio: SIO DART mapping broker client.
 *
 * The SIO DART is owned by m1n1 (DESIGN.md 3.4).  The driver allocates its
 * RT packets in ordinary non-cached system memory (ACX requires system
 * memory for rebalance) and asks m1n1 to map exactly those pages into DART
 * stream 2; m1n1 validates that the pages are guest RAM, page aligned and
 * within the audio window budget, and returns the IOVA.
 *
 * The m1n1 hypercall number and ABI are NOT defined yet (open decision D3:
 * P_HV_ANS_WRITE_WINDOW = proxy op 0xc21 is taken; a new number must be
 * allocated in m1n1).  Until AA_DMA_BROKER_DEFINED is set by that change the
 * broker fails closed and no stream can start, so no DMA is ever issued to
 * an unmapped or bypassed DART.
 */
#include "apple_audio_device.h"

NTSTATUS AaDmaBrokerMap(_In_ PAA_DEVICE_CONTEXT Ctx, _Inout_ AA_RT_BUFFER *Buffer)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!Buffer || !Buffer->Va || (Buffer->Bytes & (PAGE_SIZE - 1)) || (Buffer->Pa.QuadPart & (PAGE_SIZE - 1)))
        return STATUS_INVALID_PARAMETER;
#ifdef AA_DMA_BROKER_DEFINED
#error "wire the m1n1 audio DART broker hypercall here (DESIGN.md 3.4)"
#else
    Buffer->Mapped = FALSE;
    Buffer->Iova = 0;
    return STATUS_NOT_SUPPORTED;
#endif
}

VOID AaDmaBrokerUnmap(_In_ PAA_DEVICE_CONTEXT Ctx, _Inout_ AA_RT_BUFFER *Buffer)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (Buffer) {
        Buffer->Mapped = FALSE;
        Buffer->Iova = 0;
    }
}
