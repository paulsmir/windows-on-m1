"""Single source of the AppleAgx trace events (gpu-line-etw-provider-plan.md).

The KMD's TraceLoggingWrite calls, the decoder and the tests import these
tables; tests/test_etw_jobdone.py parses the C call and compares it with
JOB_DONE field by field (name, type, element count, order).

Types: u32 / u64 scalars, ("u64", n) fixed arrays of n elements. Times are
QPC ticks of the guest (QpcFrequency per event) unless the name says Fw
(firmware ticks, the counter's frequency with a constant offset: EXP1112).
"""

KMD_PROVIDER_NAME = "AppleAgx.Kmd"
KMD_PROVIDER_GUID = "16ed8006-3c68-5e2f-b2d9-d87295371a1b"
UMD_PROVIDER_NAME = "AppleAgx.Umd"
UMD_PROVIDER_GUID = "860e899e-fc8e-53c7-d0d9-18e10d6d87be"
LEVEL = 5
KEYWORD_JOB_TIMING = 0x1
# JobDone JobInfo bits (render_job_timing.h ADMISSION_JOB_INFO_*)
JOB_INFO_COMPUTE = 0x1
JOB_INFO_UMD_BATCH = 0x2

# ADMISSION_JOB_PHASE order (render_job_timing.h)
PHASES = ("Submit", "Worker", "BeginBefore", "BeginAfter", "BackendBefore",
          "KickTa", "Kick3d", "BackendAfter", "FirstProgress", "Complete",
          "JobEnd", "Notify")
# ADMISSION_JOB_SUB order
SUBS = ("Staged", "Copied", "Relocated", "Managed", "Prelude", "Flushed",
        "Saved", "Released", "SuccessorBound", "TaDone", "TaStamp",
        "PreludeDone", "PreludeStamp")

# E1 JobDone: one per completed fence of every process, written by the job
# worker at PASSIVE after the next kick (or before it idles). Every field of
# the Wom1JobTiming971 v5 slot, then the T2 interrupt stamps, the
# completion status and the QPC frequency.
JOB_DONE_EVENT = "JobDone"
JOB_DONE = (
    ("Fence", "u32"),
    ("ProcessId", "u32"),
    ("DmaBytes", "u32"),
    ("DelayCount", "u32"),
    ("ContextToken", "u64"),
    ("TargetBytes", "u64"),
    ("Qpc", ("u64", len(PHASES))),
    ("FwTaStart", "u64"),
    ("FwTaEnd", "u64"),
    ("FwPstate3dStart", "u64"),
    ("FwPstate3dEnd", "u64"),
    ("FirmwareValid", "u32"),
    ("CpuBuild", "u32"),
    ("CpuComplete", "u32"),
    ("Flags", "u32"),
    ("AheadRefusals", "u32"),
    ("Sub", ("u64", len(SUBS))),
    ("FwStamp3dStart", "u64"),
    ("FwStamp3dEnd", "u64"),
    ("FwBlockStart", "u64"),
    ("FwBlockEnd", "u64"),
    ("FirmwareStamps", "u32"),
    ("IsrQpc", "u64"),
    ("DpcQpc", "u64"),
    ("Completion", "u32"),
    ("JobInfo", "u32"),
    ("QpcFrequency", "u64"),
)

# E2 FrameMark (UMD): one per ExecuteCommandLists and one per Present, with
# the process-wide counters after this mark. No fence: the UMD learns a
# job's KMD fence only from the later completion escape, so frames are cut
# by QPC as agx_gpu_frame_breakdown.py does (the event header carries the
# process id).
FRAME_MARK_EVENT = "FrameMark"
FRAME_KIND_EXECUTE = 1
FRAME_KIND_PRESENT = 2
FRAME_MARK = (
    ("Kind", "u32"),
    ("Execution", "u64"),
    ("Present", "u64"),
    ("Qpc", "u64"),
)

# E3 Dispatch (UMD, keyword KEYWORD_DISPATCH): one per compute dispatch at
# replay (submit order). Groups are 0 for an indirect grid. Split: 1 = the
# every-dispatch arm (APPLE_AGX_D3D12_SPLIT_TAGS=all: the dispatch is a
# compute job of its own), 2 = a SPLIT_TAGS match (split before it), 0 = none.
# Only the low byte is the split mode: an in-run variant comparison
# (agx_win32_shader_ab.h) puts variant + 1 in bits 8..15 and the low 16 bits of
# the frame number in bits 16..31 (all 0 outside such a run).
KEYWORD_DISPATCH = 0x2
DISPATCH_EVENT = "Dispatch"
DISPATCH = (
    ("Sequence", "u64"),
    ("ShaderHash", "u32"),
    ("GroupsX", "u32"),
    ("GroupsY", "u32"),
    ("GroupsZ", "u32"),
    ("ThreadsX", "u32"),
    ("ThreadsY", "u32"),
    ("ThreadsZ", "u32"),
    ("Indirect", "u32"),
    ("IndirectOffset", "u64"),
    ("Split", "u32"),
    ("Qpc", "u64"),
)
SPLIT_MODE = 0xff
SPLIT_ALL = 1
SPLIT_TAG = 2

# Schema version 2 (2026-12-16, EXP3179 R5): adds E4 Submit; version 1 dumps
# (no Submit events) still parse, they only lack the per-dispatch join.
SCHEMA_VERSION = 2

# E4 Submit (UMD, keyword KEYWORD_DISPATCH): one per pfnSubmitCommandCb call
# (batches and touches, failed calls too). Sequence: the device's
# RenderCBSequence (contiguous per Context: a gap is a lost event). Context:
# the UMD's kernel context handle. Kind: SUBMIT_KIND_*. Status: the call's
# HRESULT. Recorded: the last Dispatch Sequence the replay recorded into a
# batch before the call (a split dispatch's own job is the first submit that
# names it). Qpc: before the call (the KMD's JobDone Submit stamp is later).
SUBMIT_EVENT = "Submit"
SUBMIT_KIND_RENDER = 0
SUBMIT_KIND_COMPUTE = 1
SUBMIT_KIND_TOUCH = 2
SUBMIT = (
    ("Sequence", "u32"),
    ("Context", "u64"),
    ("Kind", "u32"),
    ("Status", "u32"),
    ("CommandBytes", "u32"),
    ("PrivateBytes", "u32"),
    ("Recorded", "u64"),
    ("Qpc", "u64"),
)


def flat_columns(fields):
    """Column names of one decoded event: arrays as Name[i]."""
    columns = []
    for name, kind in fields:
        if isinstance(kind, tuple):
            columns.extend(f"{name}[{i}]" for i in range(kind[1]))
        else:
            columns.append(name)
    return columns
