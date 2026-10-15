# D3D H7: offline GPU timestamp contract

Status: **ABI, host validator, and gated byte patch helpers only; v6 submission is refused by the KMD.**
No hardware run, package, INF, or firmware write was made in this phase.

## Sources and observed contract

- Asahi resolves render vertex and fragment timestamp handles before job
  construction (`/Volumes/pwdev/public_windows/.local/reference/asahi-linux-asahi/drivers/gpu/drm/asahi/queue/render.rs:222-228`); compute does likewise (`queue/compute.rs:68-70`). Its common resolver treats handle zero as absent and checks that an 8-byte target fits a timestamp mapping (`queue/common.rs:14-42`).
- Asahi adds start and end Timestamp micro-operations around render fragment
  work (`queue/render.rs:525-559`) and compute work (`queue/compute.rs:164-195`),
  then places `user_timestamp_pointers` in its work command
  (`queue/render.rs:923-927`, `queue/compute.rs:347-351`). Mesa passes render
  vertex-start and fragment-end offsets (`/Volumes/pwdev/public_windows/.local/reference/mesa/src/gallium/drivers/asahi/agx_pipe.c:1424-1429`). Its compute path currently uses `comp_start` for both offsets (`agx_pipe.c:1539-1543`); that is not adopted here.
- This project's native parser rejects native timestamp handles
  (`drivers/apple-agx/shared/src/apple_agx_g4_submit.c:76-84,136-141`).
  Its G13 compute microsequence has no Timestamp operation
  (`drivers/apple-agx/shared/src/apple_agx_g13_compute_work.c:90-100`).
  The retained render image names user timestamp objects 32-35
  (`drivers/apple-agx/shared/src/apple_agx_render_template.generated.c:1741-1744`),
  but object names alone do not establish the writable pointer fields or
  micro-operation offsets for this J313 image.

## Private ABI and ownership

Private submit version 6 appends `APPLE_AGX_G4_USER_TIMESTAMP` to the v5
header. It contains an opaque allocation identity, two byte offsets, and a
render/compute flag. Native Asahi command bytes are unchanged. Versions 1-5
retain their existing sizes and parser paths. The host parser checks descriptor
shape; the portable validator calls a KMD supplied resolver for the identity,
mapped GPU VA, and allocation extent, checks both aligned 8-byte targets,
and holds the identity through an exact retirement fence. The slot refuses
reuse before retirement. The resolver must verify writable mapping in the
submitting process and hold the allocation against teardown; a raw user VA
cannot substitute for this check.

UMD owns query storage, descriptor production, and fence association. KMD
owns allocation identity, residency, writable mapping, resolved GPU pointers,
retirement, and reset cleanup. Firmware owns the write at execution. m1n1 and
Mu provide the GPU launch environment but neither owns per-query slots.
Windows query reporting must wait for the associated fence; frequency and
disjoint state cannot be changed from their current conservative behavior
until actual GPU timestamp units and continuity are measured.

The current G3 virtual submit has no allocation-list member
(`drivers/apple-agx/render-admission/src/gpuva_g3_windows.c:4143-4152`), and
its graph access check proves VA permissions but not allocation identity
(`gpuva_g3_windows.c:3205-3221`). Therefore its v6 admission is explicitly
refused. The portable resolver and parser cannot safely authorize execution
until KMD allocation identity, mapping hold, and retirement are wired into
that path. The current UMD and winsys do not produce v6.

## Firmware gate and smallest checkpoint

`APPLE_AGX_G4_J313_USER_TIMESTAMP_FW_WRITE` remains default **0**. The gated
helpers patch private work images from `AppleAgxG4TimestampAcquire` pointers;
the KMD never calls them. All addresses are 64-bit GPU VAs written little
endian, low 32 bits followed by high 32 bits (`apple_agx_g4_builder.c`,
`g4_put64`). The command layout is G13/V13_5, not a general AGX ABI.

| Command / field | Byte offset | Primary source and local cross-check |
| --- | ---: | --- |
| Render TA start / end | `0x5cc` / `0x5d4` | m1n1 `cmdqueue.py:358-359`, `microsequence.py:31-34`; Asahi `fw/vertex.rs:160-164`, `fw/job.rs:120-123`; retained relocation object 19 to objects 34/35 at `apple_agx_render_template.generated.c:1910-1911` (1484/1492 decimal). |
| Render 3D start / end | `0x930` / `0x938` | m1n1 `cmdqueue.py:278-279`, `microsequence.py:31-34`; Asahi `fw/fragment.rs:262-266`, `fw/job.rs:120-123`; retained relocation object 18 to objects 32/33 at `apple_agx_render_template.generated.c:1883-1884` (2352/2360 decimal). |
| Compute start / end | `0x2c8` / `0x2d0` | m1n1 `cmdqueue.py:181-183`, `microsequence.py:31-34`; Asahi `fw/compute.rs:83-87`, `fw/job.rs:120-123`; local `apple_agx_g13_compute_work.c:48-80` puts client sequence at `0x2d8` after the two pointers. |
| Timestamp micro-operation | `0x00` header, `0x04` command-time pointer, `0x0c` timestamp-pointers pointer, `0x14` update pointer, `0x1c` queue pointer, `0x24` user-pointers pointer, `0x2c` V13_5 extra pointer, `0x34` UUID, `0x38` padding; size `0x3c` | m1n1 `microsequence.py:911-930`; Asahi `fw/microseq.rs:26,117-122,153-168`. Header opcode `0x19`; flag is bit 31 (header bytes `19 00 00 80` when set). The retained render template contains `0x19` operations (`apple_agx_render_template.generated.c:38-47`), but this phase does not rewrite them. |

The generated render relocation rows prove the *actual* TA/3D byte offsets;
the Rust field order and m1n1 construct order independently explain each
start/end pair. The compute offsets follow the same field order and the local
client-sequence write at `0x2d8`; there is no retained compute template.
The local compute microsequence currently has no Timestamp operation
(`apple_agx_g13_compute_work.c:90-100`), so pointer patching alone cannot
make compute timestamps execute.

For G3 virtual submit, identity must be resolved under `state->Lock` to an
allocation owned by the submitting `ADMISSION_G3_PROCESS`, with a writable
mapping in that process held until `SubmissionFenceId` retires. The current
`AdmissionG4GraphAccessTyped` only checks graph VA access
(`gpuva_g3_windows.c:3205-3221`), and the packet uses one opaque
`AllocationToken` for the context because the G3 path has no allocation list
(`gpuva_g3_windows.c:4143-4152`). A future identity table/hold must release
on normal completion, fault, cancellation, and reset. Until then the explicit
v6 rejection at `gpuva_g3_windows.c:4070-4075` stays in force.

The smallest subsequent hardware checkpoint, after KMD identity and firmware
layout are established and offline tested, is one render job with two distinct
sentinel-filled 64-bit targets. Record pre-submit bytes, post-fence bytes,
completion status, and two physical-counter readings. A pass requires both
targets to change during GPU execution, ordered start <= end, without a reset.
Compare their delta to a 24 MHz counter and to nanoseconds (1 GHz), without
assuming either unit. On failure, collect the first receipt/dump and restore
the recorded known-good recovery artifact and ordinary Code28 profile.

## Open questions

1. What stable allocation identity can G3 virtual submit resolve and pin under
   its lock, and where must its retirement hold be released on every fault,
   cancellation, and reset path?
2. Where will a future compute microsequence insert its two Timestamp
   operations, and what per-command pointer/extra-field values does J313
   firmware require? The encoding is known; execution is untested.
3. Does J313 write nanoseconds, raw 24 MHz ticks, or another unit? Does reset
   or power cycling make a D3D timestamp interval disjoint?
4. Is Mesa's identical compute start/end offset deliberate? A separate end
   target is required by this private descriptor.

## Architect decision (2026-10-15): KMD-owned timestamp slots

The firmware Timestamp micro-operation writes through the firmware's own
address space, with kernel privilege, not through the submitting
process's UAT context. A descriptor naming a process allocation by VA can
therefore never be trusted (G3 virtual submit has no allocation-list
identity and the graph mappings are not OS pins:
apple_agx_gpuva_g3_graph.h:8-10). Decision:

- The KMD owns, per GPU context, a small firmware-mapped timestamp page
  (for example 256 slots x 16 bytes, start/end UINT64), allocated with
  the context and freed with it; nothing in it is process memory.
- The v6 descriptor names slot indices (start slot, end slot), not an
  allocation; the KMD validates the indices against the context's page and
  resolves the firmware VA itself. A slot is reusable once the fence of
  the submission that wrote it has retired (a per-slot fence stamp).
- The UMD reads results after its query's fence completed, through a KMD
  escape that copies the slot values (timestamp queries are few per frame;
  a mapped read-only view is a later optimisation).
- Frequency/units: established by the sentinel hardware checkpoint (ns vs
  24 MHz ticks), then reported in TIMESTAMP_DISJOINT.Frequency.

Status: parked after phase 1b (layout and gated patch helpers committed);
GPU timestamps are not on the FL 11_0 / D3D12 critical path. Next steps
when resumed: slot page per context, escape readback, compute microsequence
Timestamp ops (queue/compute.rs:164-195), render via the template
relocations (apple_agx_render_template.generated.c), then the hardware
checkpoint with the switch on in an experiment build.
