#ifndef APPLE_AGX_GPUVA_BROKER_V5_H
#define APPLE_AGX_GPUVA_BROKER_V5_H


#define AGX_GPUVA_V5_OFFSET 0x700u
#define AGX_GPUVA_V5_WINDOW 0x100u
#define AGX_GPUVA_V5_DOORBELL 0xb8u
#define AGX_GPUVA_V5_RESPONSE_OFFSET 0xc0u
#define AGX_GPUVA_V5_VERSION 6u
/* Doorbell values: 1 executes the request in the MMIO window; 2 executes the
 * request at offset 0 of the attached 16-KiB mailbox page and also writes the
 * response at AGX_GPUVA_V5_MAILBOX_RESPONSE.  A broker without mailbox
 * support refuses AGX_GPUVA_V5_ATTACH_MAILBOX as INVALID. */
#define AGX_GPUVA_V5_DOORBELL_WINDOW 1u
#define AGX_GPUVA_V5_DOORBELL_MAILBOX 2u
#define AGX_GPUVA_V5_MAILBOX_BYTES 0x4000u
#define AGX_GPUVA_V5_MAILBOX_RESPONSE 0x80u

/* Optional extension 1; wire ABI remains 6. Query failure means absent.
 * Strict exclusive ordinary-RAM grants, one aligned 16-KiB leaf per call.
 * Caller pins backing until jobs retire, leaf clear/TLBI and revoke succeed. */
#define AGX_GPUVA_V5_SYSMEM_ABI 1u
#define AGX_GPUVA_V5_CAP_SYSMEM 1ULL
#define AGX_GPUVA_V5_SYSMEM_PAGE_BYTES 0x4000u

/* Q22b: optional live additive publication, negotiated per process. The
 * broker authenticates empty native descriptors and acknowledges table
 * visibility plus ASID invalidation before reporting success. */
#define AGX_GPUVA_V5_CAP_LIVE_ADDITIVE 2ULL
/* GC (experiment): UPDATE_LEAF accepts AGX_GPUVA_V5_LEAF_PRIVATE_CACHED. */
#define AGX_GPUVA_V5_CAP_PRIVATE_CACHED 4ULL
#define AGX_GPUVA_V5_LIVE_ABI 1u
/* Bit 8 and commands 20 and 21 are taken by unmerged branches (exclusive
 * local grants, the first leaf batch draft): do not reuse them. */
/* MAP_RUN is available through the mailbox doorbell; the QUERY_CAPS response
 * Token is the largest page count of one run. */
#define AGX_GPUVA_V5_CAP_MAP_RUN 16ULL

enum {
    AGX_GPUVA_V5_CREATE = 1,
    AGX_GPUVA_V5_REGISTER_TABLE,
    AGX_GPUVA_V5_REGISTER_BACKING,
    AGX_GPUVA_V5_UPDATE_PARENT,
    AGX_GPUVA_V5_UPDATE_LEAF,
    AGX_GPUVA_V5_RELOCATE_ROOT,
    AGX_GPUVA_V5_LEASE,
    AGX_GPUVA_V5_JOB_BEGIN,
    AGX_GPUVA_V5_JOB_END,
    AGX_GPUVA_V5_RELEASE,
    AGX_GPUVA_V5_DESTROY,
    AGX_GPUVA_V5_REVOKE_BACKING,
    AGX_GPUVA_V5_REVOKE_TABLE,
    AGX_GPUVA_V5_REGISTER_SHARED_BACKING,
    AGX_GPUVA_V5_FLUSH_TLB,
    /* AuxIpa = mailbox page IPA, or 0 to detach. */
    AGX_GPUVA_V5_ATTACH_MAILBOX,
    /* All payload fields zero. Reserved[0]=caps, Reserved[1]=extension ABI. */
    AGX_GPUVA_V5_QUERY_CAPS,
    /* Process/generation, AllocationGeneration, AuxIpa only; exclusive.
     * UPDATE_LEAF and REVOKE_BACKING retain their existing semantics. */
    AGX_GPUVA_V5_REGISTER_SYSMEM_BACKING,
    /* ProcessId/ProcessGeneration identify the owner; Token is the requested
     * capability (LIVE_ADDITIVE or zero), AllocationGeneration is LIVE_ABI.
     * All other payload fields are zero. Negotiation requires no live jobs. */
    AGX_GPUVA_V5_NEGOTIATE_LIVE,
    /* Map Token pages (1..AGX_GPUVA_V5_RUN_PAGES) at the consecutive leaf
     * entries Index.. of the level-2 table TableIpa; mailbox doorbell only.
     * Flags = AGX_GPUVA_V5_RUN_SHARED or 0, WritableMask = 15 or 0; the other
     * payload fields are zero. The page list is an AGX_GPUVA_V5_RUN_ENTRY
     * array at AGX_GPUVA_V5_MAILBOX_RUN. Per page: the REGISTER_(SHARED_)
     * BACKING of the page unless AGX_GPUVA_V5_RUN_REGISTERED, then the
     * UPDATE_LEAF of an invalid entry. The run stops at the first page those
     * calls would refuse or whose entry is valid. Response: Reserved[0] =
     * pages completed, always a prefix, visible and TLB-acknowledged; Status
     * = 0 when the whole run completed, else the first refusal. */
    AGX_GPUVA_V5_MAP_RUN = 22,
};

/* 48 pages keep one call near 200 us even with every broker table record
 * live (at most 4.3 us per page); about 65 us with a normal table count. */
#define AGX_GPUVA_V5_RUN_PAGES 48u
#define AGX_GPUVA_V5_RUN_SHARED 1u
#define AGX_GPUVA_V5_MAILBOX_RUN 0x100u
/* Entry flag in the low bits of Ipa: this owner already holds the grant. */
#define AGX_GPUVA_V5_RUN_REGISTERED 1ULL
typedef struct _AGX_GPUVA_V5_RUN_ENTRY {
    unsigned long long Ipa;                  /* 16-KiB page | RUN_REGISTERED */
    unsigned long long AllocationGeneration; /* of this page's grant */
} AGX_GPUVA_V5_RUN_ENTRY;

/* GC (experiment, m1n1 AGX_GPUVA_PRIVATE_CACHED builds only): UPDATE_LEAF
 * Flags bit 4 asks for a GPU-private cached (MEMATTR 0) leaf instead of the
 * shared/coherent one; the low four bits stay the update mask. A broker
 * without the capability rejects the bit (Flags > 15). Unmaps do not issue
 * the Asahi FwCtl cache invalidation: measurement only, not production. */
#define AGX_GPUVA_V5_LEAF_PRIVATE_CACHED 0x10u

typedef struct _AGX_GPUVA_V5_REQUEST {
    unsigned int Version, Bytes, Command, Flags;
    unsigned long long Sequence, Epoch, ProcessId, ProcessGeneration;
    unsigned long long TableIpa, AuxIpa, AllocationGeneration;
    unsigned long long LogicalIpa[4];
    unsigned long long Token;
    unsigned int Slot, Index, ValidMask, WritableMask;
} AGX_GPUVA_V5_REQUEST;

typedef struct _AGX_GPUVA_V5_RESPONSE {
    unsigned long long Receipt;
    unsigned int Status, Flags;
    unsigned long long Epoch, Token, RootGeneration, MapGeneration;
    unsigned long long Reserved[2];
} AGX_GPUVA_V5_RESPONSE;

#endif
