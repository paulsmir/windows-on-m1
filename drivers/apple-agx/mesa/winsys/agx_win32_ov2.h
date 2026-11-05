#ifndef AGX_WIN32_OV2_H
#define AGX_WIN32_OV2_H

/* OV2 (d3d12/agx_d3d12_job_barriers.h AgxD3d12Ov2Independent; device
 * feature AGX_WIN32_DEVICE_FEATURE_INDEPENDENT_SUBQUEUE): what each Mesa
 * batch holds, in D3D12 command positions, and which batch this backend
 * submitted last.
 *
 * The D3D12 replay tags the command it runs: {execution Gen, Lo, Seq,
 * class} (Lo < Seq when a draw absorbed deferred clears), class 0 outside
 * a command. A batch records the tag it was created under and every draw
 * (render batch) or dispatch (compute batch) that enters it; work of
 * another class, untagged work or a tag of another execution makes it
 * foreign. A foreign batch is never independent, and never the clean
 * render a compute batch may overlap.
 *
 * Plain C: host-tested; the batch path calls it only in MSVC builds (the
 * host models extract the submit bodies alone, like note_batch_deps). */
#define AGX_WIN32_OV2_CLASS_NONE 0u
#define AGX_WIN32_OV2_CLASS_DRAW 1u
#define AGX_WIN32_OV2_CLASS_DISPATCH 2u
#define AGX_WIN32_OV2_PAIR_VALUES 9u

/* Tag: Gen, Lo, Seq, Class. Batch: Gen, First, Last, Foreign (zeroed at
 * creation). Prev: Render, Clean, Gen, First, Last of the last submission. */
static inline void AgxWin32Ov2Note(const unsigned tag[4], unsigned batch[4], unsigned cls, int created) {
  if (batch[3]) return;
  if (!tag[0] || tag[3] != cls || !cls || (!created && batch[0] != tag[0])) {
    batch[3] = 1u;
    return;
  }
  if (created) {
    batch[0] = tag[0];
    batch[1] = tag[1];
    batch[2] = tag[2];
    return;
  }
  if (tag[1] < batch[1]) batch[1] = tag[1];
  if (tag[2] > batch[2]) batch[2] = tag[2];
}

static inline unsigned AgxWin32Ov2Clean(const unsigned batch[4]) {
  return batch[0] && batch[1] && !batch[3] ? 1u : 0u;
}

/* the values AgxD3d12Ov2Independent decides on for compute batch C */
static inline void AgxWin32Ov2Pair(const unsigned prev[5], const unsigned c[4],
                                   unsigned out[AGX_WIN32_OV2_PAIR_VALUES]) {
  out[0] = prev[0];
  out[1] = prev[1];
  out[2] = prev[2];
  out[3] = prev[3];
  out[4] = prev[4];
  out[5] = AgxWin32Ov2Clean(c);
  out[6] = c[0];
  out[7] = c[1];
  out[8] = c[2];
}

/* a submission was accepted (render: 1 for a render batch); a refused one
 * leaves Prev cleared: the KMD order is unknown */
static inline void AgxWin32Ov2Submitted(unsigned prev[5], const unsigned batch[4], int render) {
  prev[0] = render ? 1u : 0u;
  prev[1] = render ? AgxWin32Ov2Clean(batch) : 0u;
  prev[2] = batch[0];
  prev[3] = batch[1];
  prev[4] = batch[2];
}
static inline void AgxWin32Ov2Forget(unsigned prev[5]) {
  prev[0] = prev[1] = prev[2] = prev[3] = prev[4] = 0u;
}

#endif
