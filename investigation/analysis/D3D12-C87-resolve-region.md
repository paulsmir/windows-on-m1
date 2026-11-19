# D3D12 C87: ResourceResolveSubresourceRegion (AVERAGE colour regions)

Status: implemented offline (record + replay + host tests + probe step C87A);
no hardware result yet. The C-number may need renumbering if another session
took C87 first.

## Why this DDI (receipt ranking, 2026-11-19)

Scan of every UMD trace on the Mac (2230 files under `.local`, plain and
gzip: experiments EXP19xx-EXP2760, Codex hand-off traces, scratchpad
backups) for `measure-d3d12-rejected {table, offset}` (the `AGX_REJECT`
receipt) found **zero** rows. The ledger's last real-application
`AGX_REJECT` hit is EXP1834 PipelineStateCache (`pfnSerializeObject`, fixed
by C38); EXP1872/EXP1873 record 39 sample runs, ModelViewer and MiniEngine
"no measure-d3d12-rejected", and every later GravityMark, Night Raid and
desktop trace carries none either. The D3D12 failures real applications do
show are not missing DDIs (out-of-memory `8007000e` heap/texture creation,
device-removed propagation, `measure-d3d12-draw`/`-dispatch` refusal 6 =
unresolved descriptor heap or root VA after a failed allocation).

So no receipt ranks the remaining fail-closed DDIs; they are ranked by
whether a correct application can reach them on our caps:

- `ResourceResolveSubresourceRegion` (3D_0033+) is reachable with
  `D3D12_RESOLVE_MODE_AVERAGE` by any FL11+ application holding an
  `ID3D12GraphicsCommandList1`: no capability gates it (unlike
  `WriteBufferImmediate`, gated by `WriteBufferImmediateQueueFlags`, which we
  report as 0; queue `SignalFence`/`WaitForFence`, which the monitored-fence
  runtime does not call; raytracing/mesh/meta commands, denied by caps).
  Renderers that resolve a sub-rectangle (dynamic resolution, split views)
  need it; which bench application does is still unmeasured.
- It is a pure extension of the hardware-validated C32 whole-subresource
  resolve (EXP1873 C32A PASS on interface 0076).

## WINDOWS CONTRACT

Primary source: WDK 26100 `d3d12umddi.h`:

```
typedef VOID (APIENTRY* PFND3D12DDI_RESOURCERESOLVESUBRESOURCEREGION_0027)(
    D3D12DDI_HCOMMANDLIST, D3D12DDI_HRESOURCE DstResource, UINT DstSubresource,
    UINT DstX, UINT DstY, D3D12DDI_HRESOURCE SrcResource, UINT SrcSubresource,
    __in_opt D3D12DDI_RECT* pSrcRect, DXGI_FORMAT Format, D3D12DDI_RESOLVE_MODE ResolveMode);
D3D12DDI_RESOLVE_MODE: DECOMPRESS 0, MIN 1, MAX 2, AVERAGE 3,
                       ENCODE_SAMPLER_FEEDBACK_0073 4, DECODE_SAMPLER_FEEDBACK_0073 5
```

The member is `D3D12DDI_COMMAND_LIST_FUNCS_3D_0033::pfnResourceResolveSubresourceRegion`
(inherited unchanged by 3D_0040/0062/0074). API semantics
(`ID3D12GraphicsCommandList1::ResolveSubresourceRegion`): `pSrcRect` NULL
resolves the whole source subresource; otherwise the rectangle
`[left, right) x [top, bottom)` of the source is resolved to the destination
region whose top-left is `(DstX, DstY)` and whose size equals the rectangle;
`AVERAGE` is `ResolveSubresource` restricted to that region (same format
rules: a resolvable colour format, multisampled source, single-sampled
destination). A recording error is reported through the list's error
callback, like every other list DDI.

## AGX/ASAHI CONTRACT

Mesa `src/gallium/drivers/asahi/agx_blit.c` `agx_blit`: a multisampled
source never takes the compute blitter (`asahi_compute_blit_supported`
requires `nr_samples <= 1`), so it reaches `util_blitter_blit_generic`
(`u_blitter.c`), which takes arbitrary `src.box`/`dst.box`; equal box sizes
with `PIPE_TEX_FILTER_NEAREST` make it a resolve of that box (the averaging
of colour samples is u_blitter's resolve shader). The C32 owner function
`AgxD3d12OwnerResolve` already checks the format support u_blitter needs
(`is_format_supported` RENDER_TARGET / SAMPLER_VIEW) because `agx_blit`
traps (`UNREACHABLE`) rather than failing on an unsupported blit. No new
Gallium entry is called.

## TRANSLATION

- Record (`agx_d3d12_ddi.cpp` `ResolveSubresourceRegion0033`): the same
  resource checks as C32 (native 2D textures, subresources in range), then
  `agx_d3d12_resolve_region()` (`agx_d3d12_resolve_region.h`, pure C, host
  tested) validates the mode and the geometry with 64-bit arithmetic and
  yields the source and destination boxes. Refusals (receipt
  `measure-d3d12-resolve-region {refusal, dst_sub, src_sub, format, mode,
  width|height<<16}` and a list error E_INVALIDARG): 1 missing resource,
  4 not a 2D texture, 5 subresource out of range, 3 list full, 8 mode other
  than AVERAGE, 9 inverted or out-of-source rectangle, 10 destination region
  outside the destination level. An empty rectangle records nothing (S_OK
  receipt with width 0).
- The command is the C32 `kCommandResolve` slot with an explicit region
  (`region` = 1, `src_x/src_y/dst_x/dst_y/width/height`); a C32 record
  keeps `region` = 0 and the validated whole-level owner call unchanged.
- Replay: `AgxD3d12OwnerResolveRegion` (winsys) = the C32 checks without
  the whole-level size equality, plus box-in-range checks against the
  Gallium resources, then one `pipe->blit` with the two boxes.

## WHAT IS STILL UNKNOWN

- Whether the 26100 runtime passes MIN/MAX/DECOMPRESS to a driver whose
  caps report `ProgrammableSamplePositionsTier` 0 (the receipt's mode field
  answers it). They stay refused: Gallium has no min/max resolve, and
  DECOMPRESS (in-place metadata decompression) has no AGX meaning to prove.
- Whether any application on the bench calls the DDI at all (no receipt so
  far; the probe step is the first caller).
- sRGB/typeless `Format` handling is the C32 path's (`FormatTranslate`).

## Checkpoint

Probe step `C87A` (`agx_d3d12_probe.c`, fresh device): 64x64 4x MSAA
R8G8B8A8_UNORM target cleared green, 64x64 single-sample target cleared red;
`ResolveSubresourceRegion(dst, 0, 40, 24, src, 0, {8,8,24,24},
R8G8B8A8_UNORM, AVERAGE)`; copy to a readback buffer.
PASS = execute and fence S_OK, the 16x16 region at (40,24) green
(0xff00ff00 exactly), every other pixel red (0xff0000ff); prints
`AGX_D3D12_C87A: PASS|FAIL` with the bad-pixel counts. Failure split: a
`measure-d3d12-resolve-region` refusal names the record check; red inside
the region with a recorded command = the owner blit; green outside = the
boxes.

## Offline verification (2026-11-19)

- Host tests `tests/test_d3d12_resolve_region.py`: 6 of 7 RED before the
  change (helper missing, 0033 slot still `AGX_REJECT`, no record/replay/owner
  function, no probe step), 7/7 GREEN after.
- Builder compile gate `syncheck-d3d12-run.sh`: SYNCHECK_FAIL on the parent
  commit 3d5079620 and on this change with the identical 96-line error set
  (line numbers normalised). The builder's syncheck tree carries stale
  `render-admission/include` and admission-UMD headers
  (`AdmissionPresentationSizeCheck`, `ADMISSION_PRESENTATION_SIZE_OK`,
  `CreateRefusalSticky`, `AdmissionUmdScreenReplayScope`,
  `ADMISSION_UMD_CREATE_RUNTIME_PRIMARY` undeclared) that the script does not
  copy; no error or warning names a C87 line. The gate needs the script to
  also refresh those headers before it can say SYNCHECK_OK.
- Probe built for arm64/x64/x86 with the stock `build-d3d12probe.sh`
  (worktree and scratchpad paths only); arm64 SHA-256
  4ecc9bc77fdc496cff924d7b69785fca66fdf71137088eba6e236cec72541f1a.
