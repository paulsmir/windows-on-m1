#pragma once
/* Which 320 KiB blocks (2048 records) of a shader-visible descriptor heap were
 * written, and which of them hold anything but null. Counts only, made when the
 * trace is on: it says what a heap that backs only written blocks would save.
 * Descriptors are written from several threads. */
struct AgxD3d12HeapBlocks {
    static constexpr UINT kDescriptors = 2048u;
    UINT blocks;
    volatile LONG written, filled;
    volatile LONG bits[1]; /* one bit per block for written, then as many words for filled */

    static AgxD3d12HeapBlocks *Create(UINT descriptors) {
        const UINT blocks = descriptors / kDescriptors + (descriptors % kDescriptors != 0u);
        auto *self = static_cast<AgxD3d12HeapBlocks *>(
            HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(AgxD3d12HeapBlocks) + 2u * Words(blocks) * sizeof(LONG)));
        if (self) self->blocks = blocks;
        return self;
    }
    static UINT Words(UINT blocks) { return (blocks + 31u) / 32u; }
    static bool Mark(volatile LONG *words, volatile LONG *count, UINT block) {
        const LONG bit = static_cast<LONG>(1u << (block & 31u));
        if ((words[block >> 5] & bit) || (InterlockedOr(&words[block >> 5], bit) & bit)) return false;
        InterlockedIncrement(count);
        return true;
    }
    bool Filled(UINT descriptor) const {
        const UINT block = descriptor / kDescriptors;
        return (bits[Words(blocks) + (block >> 5)] >> (block & 31u)) & 1;
    }
    void Fill(UINT descriptor) { Mark(bits + Words(blocks), &filled, descriptor / kDescriptors); }
    /* true when a receipt is due: the count of written blocks reached a power of two, so that a game that ends
     * without destroying its heaps still leaves its number */
    bool Write(UINT first, UINT count) {
        bool due = false;
        for (UINT block = first / kDescriptors; count && block <= (first + count - 1u) / kDescriptors; ++block)
            if (Mark(bits, &written, block)) due = due || !(written & (written - 1));
        return due;
    }
};
