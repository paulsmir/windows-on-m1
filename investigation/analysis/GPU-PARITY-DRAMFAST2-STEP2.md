# DRAMFAST-2 (step 2): hold the DRAM configuration from the hypervisor (offline build, for cross-review)

Status 2026-11-18: implemented and built offline; NOT run on hardware; not ordered. It runs only after
DRAMFAST-1 is read (CONFIRMED or PARTIAL), and only after the m1n1 cross-review.

## Why a second step

DRAMFAST-1 moves the DRAM configuration through the P cluster (a pinned busy thread). A positive result there is
"P cluster at speed": P-cluster frequency and DRAM configuration move together. Step 2 holds the DRAM
configuration by itself, in both directions, inside one boot, with the P cluster left to Windows:
- hold fast with the P cores parked = the DRAM configuration alone;
- hold slow under the P spinner = the P-cluster frequency alone.

## What was built

- m1n1 branch gpu/dram-policy 1d960754 (integration/all-flags-v2 a62d2ae4 + one commit), make flag
  `DRAM_POLICY_OP=1`. Without the flag nothing is compiled: the flag-off build of this commit is the
  Wi-Fi-profile image fab4356f bit for bit. With the flag: image 0f6cae84..., objects changed: `proxy.o`,
  `hv_cppc.o` only. Record: `.local/experiments/m1n1-drampolicy/artifact/BUILD-INFO.txt`.
- Pure decision `src/hv_dram_policy.h` (FOLLOW = the existing rule for every P state, HOLD_FAST, HOLD_SLOW;
  never fast when the platform names no fast configuration) with host test `tests/hv_dram_policy_test.c`;
  m1n1 host suite rc 0.
- Proxy op `P_HV_CPPC_DRAM_POLICY` 0xc31 (argument 0/1/2, returns the previous policy, -1 = refused): applies
  the target at once under the CPPC lock through the existing `mcc_dramcfg_set_fast`, and `cluster_update`
  uses the policy at every later P transition. The policy is kept only if the controller write succeeded.
- Host side: verb `dram follow|fast|slow` in `tools/host_request.py` (delivered while the guest runs, as the
  RQ-2 and `mse` verbs are); `tools/agx_dram_fast_arm.py --held fast|slow` gives FAST_HELD / SLOW_HELD only when
  every whole-window CPPC line is followed by m1n1's `HV: CPPC dram policy=N dram_fast=B` line with the
  matching values (P transitions are irrelevant under a hold; the hold is what the receipt proves).

## Contracts

- Platform: DCS DRAMCFG0/1 on all channels, values from the ADT (`dramcfg-data[0]`) for fast and the values
  iBoot left for slow; m1n1 already writes exactly these at every crossing of the threshold (EXP2468: 22..66 P
  transitions per 77..95 s window; how many of them crossed the threshold is not in the receipt). Step 2 adds no new register value and
  no new write site, only a different condition.
- Windows: none involved; the guest sees nothing (no ACPI, no register of the CPPC device changes).
- AGENTS: m1n1 change = its own layer, behind a default-off flag, with a host test; recovery image unchanged.

## WHAT IS STILL UNKNOWN

- Whether the fast configuration is electrically valid while the P cluster is at a low state. macOS and m1n1
  never hold it there (the rule ties them); EXP2246 held fast only with the P cluster pinned at state 12.
  The configuration is a memory-controller timing set, not a CPU setting, and the P cluster idles in deep
  states even at state 12, but that is my reasoning, not a measurement. First hardware step is therefore a
  60-s hold-fast with the P cores parked and nothing else running, memory test pattern + suite before any
  benchmark; a hang or data error = stop, `dram follow`, reboot, lever closed in that form.
- Whether op number 0xc31 is free on every m1n1 line (free on a62d2ae4 and on the Wi-Fi/audio/camera flags I
  read; to be confirmed by the m1n1 line in cross-review, as with 0xc21).
- Whether a host request during a GPU run disturbs the run (the guest is stopped for the proxy round trip).
  The policy is therefore switched between arms, never inside one.

## Run plan (draft, becomes a BEFORE only after DRAMFAST-1)

Same blocks and verdict rules as DRAMFAST-1, with arms 0 (`dram slow`), F (`dram fast`), P+S (P spinner with
`dram slow`), order 0 F F 0 P+S per block, each arm proven by `--held`. Ends with `dram follow` and one
receipt line showing the follow rule again. About 75 minutes.

Reading: F moves the numbers and P+S does not -> the DRAM configuration is the owner; the fix is the rule
(class C, platform policy: fast also while the GPU is busy), with an idle-power check. P+S moves them and F
does not -> the P-cluster frequency is the owner (CPU-side cost in the submit path), a different lever.
Both or neither -> recorded as measured.

## Cross-review request (m1n1 line)

1. `hv_cppc_dram_policy()` runs in proxy context with the guest stopped and takes `cppc_lock`; the hook takes
   the same lock from guest context. Is there a path where the proxy runs with the lock held (it is a
   spinlock; the hook never calls out with it held)?
2. Secondary CPUs: `mcc_dramcfg_set_fast` is already called from whichever CPU traps the CPPC write; the op
   calls it from the proxy CPU. Same registers, same lock.
3. Op number and the make-flag name.
