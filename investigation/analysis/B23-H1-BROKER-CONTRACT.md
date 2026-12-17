# B23 H1: broker exclusive local-page grants, contract for the KMD side (2026-11-27)

Source: the m1n1 line.
- Header: shared header ff59ec003 (apple_agx_gpuva_broker_v5.h; wire ABI 6).
- Broker side: el2/levers 8241baae0 (flag AGX_GPUVA_LOCAL_EXCLUSIVE; tests hv_agx_gpuva_v5_local_exclusive_test.c, hv_agx_gpuva_v5_mmio_local_test.c).
- Images:

| Image | Hash |
|---|---|
| flag off | 9bddd9aa (bit for bit the standing image) |
| lx | 1d97a176… |
| lx+deny | 86a997ad… |

Bench only after the KMD side exists.

## Commands
| Command | Request | Results |
|---|---|---|
| QUERY_CAPS 17 | every payload field 0 | OK with Reserved[0] = 8 and Reserved[1] = 1. Test the bit in Reserved[0] only; Reserved[1] is shared. Nonzero payload or Flags → INVALID. |
| NEGOTIATE_LOCAL 20 | Token = 8, AllocationGeneration = 1, rest 0 | OK; a repeat in the same epoch is OK. Any local grant (legacy included) → BUSY. Wrong token/ABI, Flags ≠ 0 or other nonzero payload → INVALID. A new broker epoch clears strict mode. |
| REGISTER_LOCAL_BACKING 21 | Flags bit 0 = shared; AllocationGeneration = allocation serial | see the rules below |

REGISTER_LOCAL_BACKING rules:
- **Envelope and state:** not negotiated, id 0 or id = local_base, an unaligned IPA, or an IPA outside the grantable part of segment 2 (the private span included) → INVALID. With deny built in, a scratch page → OWNERSHIP plus a DENY receipt. Unknown process or generation → STALE. Flags > 1 → INVALID.
- **Free page:** exclusive → OK and the page becomes EXCLUSIVE(id); shared → OK and it becomes SHARED(id).
- **EXCLUSIVE page:** any other request → OWNERSHIP.
- **SHARED(id) page:** a shared request with the same id from a new owner joins (OK). A different id, an exclusive request, or the legacy form → OWNERSHIP.
- **Pages already held:** the same owner registering a page it already holds → OWNERSHIP. A registered local page used as a table → OWNERSHIP.

Legacy REGISTER_SHARED_BACKING (AllocationGeneration = local_base) on a segment-2 page:
- before NEGOTIATE_LOCAL: today's behaviour, any owner joins;
- after it: OWNERSHIP;
- on a strict page at any time: OWNERSHIP.

REVOKE_BACKING on a local page:
- A strict page needs AllocationGeneration = its id; a legacy page needs local_base. Otherwise, or from a non-owner → STALE.
- An owner leaf that still maps the page → BUSY.
- When the last owner leaves, the page is reset to free (id 0). With sharers remaining it stays SHARED(id).

Broker guarantee: every OWNERSHIP / STALE / BUSY / INVALID leaves the broker state byte-identical. A strict page is never reachable through the legacy form. In this build commands 17, 20 and 21 reach the broker; 18, 19 and 22 still get the generic Status 1.

## KMD side (to implement on gpu/b23-hardening after the current fix set)
1. Cherry-pick ff59ec003.
2. After ATTACH_MAILBOX and before the first CREATE: QUERY_CAPS; if Reserved[0] has bit 8, send NEGOTIATE_LOCAL. Its BUSY or INVALID is a receipt plus legacy mode for that epoch; it never fails start.
3. Identity: a 64-bit, monotonically increasing allocation serial, assigned in DxgkDdiCreateAllocation and stored in the allocation object. OpenAllocation resolves to the same object, so every opener sees the same serial. Shared = created shared or opened through OpenAllocation.
4. TryLeafBackingEx, kind Local: with the cap negotiated, send REGISTER_LOCAL_BACKING (AllocationGeneration = serial, Flags = shared); otherwise the legacy form. REVOKE_BACKING carries the serial for strict pages.
5. Map refusals onto the existing unavailable path, with a receipt that names the code.
6. Host replay tests: every row above, as cases against a mock broker that follows this table.
