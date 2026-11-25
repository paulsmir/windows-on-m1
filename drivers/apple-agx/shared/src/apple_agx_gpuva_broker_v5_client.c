#include "apple_agx_gpuva_broker_v5_client.h"
#include <string.h>

typedef char gpuva_v5_request_abi_size[(sizeof(AGX_GPUVA_V5_REQUEST) == 128) ? 1 : -1];
typedef char gpuva_v5_response_abi_size[(sizeof(AGX_GPUVA_V5_RESPONSE) == 64) ? 1 : -1];
typedef char gpuva_v5_leaf_entry_abi_size[(sizeof(AGX_GPUVA_V5_LEAF_ENTRY) == 32) ? 1 : -1];

bool AppleAgxGpuvaV5ClientInit(APPLE_AGX_GPUVA_V5_CLIENT *client,
                               const APPLE_AGX_GPUVA_V5_IO *io)
{
    if (!client || !io || !io->Write64 || !io->Read64 || !io->Write32 ||
        !io->Barrier) return false;
    memset(client, 0, sizeof(*client));
    client->Io = *io;
    return true;
}

static bool ClientCallUntimed(APPLE_AGX_GPUVA_V5_CLIENT *client,
                              const AGX_GPUVA_V5_REQUEST *request,
                              AGX_GPUVA_V5_RESPONSE *response);

static void RecordFailure(APPLE_AGX_GPUVA_V5_CLIENT *client,
                          const AGX_GPUVA_V5_REQUEST *request,
                          const AGX_GPUVA_V5_RESPONSE *response, bool ok)
{
    APPLE_AGX_GPUVA_V5_FAILURE *f;
    if (!client || !request || (ok && response && !response->Status && !response->Flags))
        return;
    f = &client->Failures[client->FailureCount % APPLE_AGX_GPUVA_V5_FAILURE_RING];
    ++client->FailureCount;
    f->Command = request->Command;
    f->Answered = ok ? 1u : 0u;
    f->Status = ok && response ? response->Status : ~0u;
    f->Flags = ok && response ? response->Flags : 0u;
    f->Slot = request->Slot;
    f->Index = request->Index;
    f->Sequence = client->Sequence;
    f->ProcessId = request->ProcessId;
    f->ProcessGeneration = request->ProcessGeneration;
    f->TableIpa = request->TableIpa;
    f->AuxIpa = request->AuxIpa;
}

bool AppleAgxGpuvaV5ClientCall(APPLE_AGX_GPUVA_V5_CLIENT *client,
                               const AGX_GPUVA_V5_REQUEST *request,
                               AGX_GPUVA_V5_RESPONSE *response)
{
    unsigned long long start, elapsed;
    unsigned command;
    bool ok;
    if (!client || !client->Io.Now || !request) {
        ok = ClientCallUntimed(client, request, response);
        RecordFailure(client, request, response, ok);
        return ok;
    }
    start = client->Io.Now(client->Io.Context);
    ok = ClientCallUntimed(client, request, response);
    RecordFailure(client, request, response, ok);
    elapsed = client->Io.Now(client->Io.Context) - start;
    command = request->Command < APPLE_AGX_GPUVA_V5_TIMED_COMMANDS ?
        request->Command : 0u;
    ++client->Calls[command];
    client->Ticks[command] += elapsed;
    if (elapsed > client->MaxTicks[command]) client->MaxTicks[command] = elapsed;
    return ok;
}

static bool ClientCallUntimed(APPLE_AGX_GPUVA_V5_CLIENT *client,
                              const AGX_GPUVA_V5_REQUEST *request,
                              AGX_GPUVA_V5_RESPONSE *response)
{
    AGX_GPUVA_V5_REQUEST q;
    AGX_GPUVA_V5_RESPONSE r;
    unsigned long long words[sizeof(q) / sizeof(unsigned long long)];
    unsigned long long result[sizeof(r) / sizeof(unsigned long long)];
    unsigned i;
    if (!client || !request || !response || !client->Io.Write64 ||
        !client->Io.Read64 || !client->Io.Write32 || !client->Io.Barrier ||
        client->Sequence == ~0ULL) return false;
    q = *request;
    q.Version = AGX_GPUVA_V5_VERSION;
    q.Bytes = sizeof(q);
    q.Sequence = ++client->Sequence;
    q.Epoch = client->Epoch;
    memcpy(words, &q, sizeof(q));
    if (client->Mailbox) {
        /* One trapped access per call: the broker snapshots the request from
         * the page and stores the response after it. */
        volatile unsigned long long *box =
            (volatile unsigned long long *)client->Mailbox;
        for (i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
            box[i] = words[i];
        client->Io.Barrier(client->Io.Context);
        if (!client->Io.Write32(client->Io.Context,
                                AGX_GPUVA_V5_OFFSET + AGX_GPUVA_V5_DOORBELL,
                                AGX_GPUVA_V5_DOORBELL_MAILBOX))
            return false;
        client->Io.Barrier(client->Io.Context);
        box = (volatile unsigned long long *)(client->Mailbox +
                                              AGX_GPUVA_V5_MAILBOX_RESPONSE);
        for (i = 0; i < sizeof(result) / sizeof(result[0]); ++i)
            result[i] = box[i];
    } else {
        for (i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
            if (!client->Io.Write64(client->Io.Context,
                                     AGX_GPUVA_V5_OFFSET + i * 8u, words[i]))
                return false;
        client->Io.Barrier(client->Io.Context);
        if (!client->Io.Write32(client->Io.Context,
                                AGX_GPUVA_V5_OFFSET + AGX_GPUVA_V5_DOORBELL,
                                AGX_GPUVA_V5_DOORBELL_WINDOW))
            return false;
        client->Io.Barrier(client->Io.Context);
        for (i = 0; i < sizeof(result) / sizeof(result[0]); ++i)
            if (!client->Io.Read64(client->Io.Context,
                                    AGX_GPUVA_V5_OFFSET +
                                        AGX_GPUVA_V5_RESPONSE_OFFSET + i * 8u,
                                    &result[i])) return false;
    }
    memcpy(&r, result, sizeof(r));
    if (r.Receipt != q.Sequence || !r.Epoch ||
        (client->Epoch && r.Epoch != client->Epoch)) return false;
    /* The first nonmutating stale-epoch call discovers the current epoch. */
    if (!client->Epoch) client->Epoch = r.Epoch;
    *response = r;
    return true;
}

bool AppleAgxGpuvaV5ClientAttachMailbox(APPLE_AGX_GPUVA_V5_CLIENT *client,
                                        volatile void *page,
                                        unsigned long long page_ipa)
{
    AGX_GPUVA_V5_REQUEST q;
    AGX_GPUVA_V5_RESPONSE r;
    if (!client || !page || !page_ipa ||
        (page_ipa & (AGX_GPUVA_V5_MAILBOX_BYTES - 1u)) || client->Mailbox ||
        !client->Epoch) return false;
    memset(&q, 0, sizeof(q));
    q.Command = AGX_GPUVA_V5_ATTACH_MAILBOX;
    q.AuxIpa = page_ipa;
    if (!AppleAgxGpuvaV5ClientCall(client, &q, &r) || r.Status) return false;
    client->Mailbox = (volatile unsigned char *)page;
    return true;
}

bool AppleAgxGpuvaV5ClientDetachMailbox(APPLE_AGX_GPUVA_V5_CLIENT *client)
{
    AGX_GPUVA_V5_REQUEST q;
    AGX_GPUVA_V5_RESPONSE r;
    if (!client) return false;
    if (!client->Mailbox) return true;
    memset(&q, 0, sizeof(q));
    q.Command = AGX_GPUVA_V5_ATTACH_MAILBOX;
    if (!AppleAgxGpuvaV5ClientCall(client, &q, &r) || r.Status) return false;
    client->Mailbox = 0;
    return true;
}

bool AppleAgxGpuvaV5ClientHasSysmem(APPLE_AGX_GPUVA_V5_CLIENT *client)
{
    AGX_GPUVA_V5_REQUEST q = {0};
    AGX_GPUVA_V5_RESPONSE r = {0};
    if (!client || !client->Epoch) return false;
    q.Command = AGX_GPUVA_V5_QUERY_CAPS;
    return AppleAgxGpuvaV5ClientCall(client, &q, &r) &&
           !r.Status && !r.Flags &&
           r.Reserved[1] == AGX_GPUVA_V5_SYSMEM_ABI &&
           (r.Reserved[0] & AGX_GPUVA_V5_CAP_SYSMEM) != 0;
}

/* Unknown appended commands mean extension absent, including old firmware. */
/* GC: the broker accepts GPU-private cached leaves (experiment builds). */
bool AppleAgxGpuvaV5ClientHasPrivateCached(APPLE_AGX_GPUVA_V5_CLIENT *client)
{
    AGX_GPUVA_V5_REQUEST q = {0};
    AGX_GPUVA_V5_RESPONSE r = {0};
    if (!client || !client->Epoch) return false;
    q.Command = AGX_GPUVA_V5_QUERY_CAPS;
    return AppleAgxGpuvaV5ClientCall(client, &q, &r) && !r.Status && !r.Flags &&
           (r.Reserved[0] & AGX_GPUVA_V5_CAP_PRIVATE_CACHED) != 0;
}

bool AppleAgxGpuvaV5ClientHasLiveAdditive(APPLE_AGX_GPUVA_V5_CLIENT *client)
{
    AGX_GPUVA_V5_REQUEST q = {0};
    AGX_GPUVA_V5_RESPONSE r = {0};
    bool answered;
    if (!client) return false;
    client->LiveAdditiveQueried = 0u;
    client->LiveAdditiveAnswered = 0u;
    memset(&client->LiveAdditiveCaps, 0, sizeof(client->LiveAdditiveCaps));
    if (!client->Epoch) return false;
    q.Command = AGX_GPUVA_V5_QUERY_CAPS;
    client->LiveAdditiveQueried = 1u;
    answered = AppleAgxGpuvaV5ClientCall(client, &q, &r);
    client->LiveAdditiveAnswered = answered ? 1u : 0u;
    if (answered) client->LiveAdditiveCaps = r;
    return answered && !r.Status && !r.Flags &&
           r.Reserved[1] == AGX_GPUVA_V5_LIVE_ABI &&
           (r.Reserved[0] & AGX_GPUVA_V5_CAP_LIVE_ADDITIVE) != 0;
}

unsigned int AppleAgxGpuvaV5ClientLeafBatchMax(APPLE_AGX_GPUVA_V5_CLIENT *client)
{
    AGX_GPUVA_V5_REQUEST q = {0};
    AGX_GPUVA_V5_RESPONSE r = {0};
    if (!client || !client->Epoch || !client->Mailbox) return 0u;
    q.Command = AGX_GPUVA_V5_QUERY_CAPS;
    if (!AppleAgxGpuvaV5ClientCall(client, &q, &r) || r.Status || r.Flags ||
        !(r.Reserved[0] & AGX_GPUVA_V5_CAP_LEAF_BATCH) || !r.Token ||
        r.Token > AGX_GPUVA_V5_LEAF_BATCH_CAPACITY) return 0u;
    return (unsigned int)r.Token;
}

bool AppleAgxGpuvaV5ClientCallLeafBatch(APPLE_AGX_GPUVA_V5_CLIENT *client,
                                        const AGX_GPUVA_V5_REQUEST *request,
                                        const AGX_GPUVA_V5_LEAF_ENTRY *entries,
                                        unsigned int count,
                                        AGX_GPUVA_V5_RESPONSE *response)
{
    AGX_GPUVA_V5_REQUEST q;
    volatile unsigned long long *box;
    unsigned long long words[sizeof(*entries) / sizeof(unsigned long long)];
    unsigned int i, w;
    if (!client || !client->Mailbox || !request || !entries || !response ||
        !count || count > AGX_GPUVA_V5_LEAF_BATCH_CAPACITY ||
        (request->Command != AGX_GPUVA_V5_MAP_LEAVES &&
         request->Command != AGX_GPUVA_V5_UNMAP_LEAVES)) return false;
    /* The entries precede the request in program order; the request store,
     * the barrier and the doorbell of ClientCall publish both. */
    box = (volatile unsigned long long *)(client->Mailbox +
                                          AGX_GPUVA_V5_LEAF_BATCH_OFFSET);
    for (i = 0; i < count; ++i) {
        memcpy(words, &entries[i], sizeof(words));
        for (w = 0; w < sizeof(words) / sizeof(words[0]); ++w)
            box[i * (sizeof(words) / sizeof(words[0])) + w] = words[w];
    }
    q = *request;
    q.Index = count;
    q.Token = AGX_GPUVA_V5_LEAF_BATCH_OFFSET;
    if (!AppleAgxGpuvaV5ClientCall(client, &q, response)) return false;
    /* Atomic contract: all entries on success, none on a refusal; anything
     * else is not an answer this client can trust. */
    return response->Status ? response->Reserved[0] == 0ULL
                            : response->Reserved[0] == count;
}
