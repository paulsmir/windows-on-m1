# TBX line: registry of built artifacts

One row per artifact this line has built. The source is named by commit; the hash is the
artifact's sha256 (git output and `shasum` output only). An artifact is a bench candidate only if
its status says so. No Windows driver package has been built on this line: the KMD rows are
compile-gate builds of the `.sys`, never staged, signed for the bench or installed.

## m1n1 images

Recipe for every row: the integration line's `build-m1n1.sh` (archive of the commit, the bench
artwork, rust-fatfs and drivers copies, LLVM 22.1.8, `/tmp/agx-lld-dir` lld, untagged unless
noted). Files under `.local/tbx/<dir>/` of the worktree, `SHA256SUMS` beside them.

### Current: standing profile of 2026-12-24 (base c8caa0c4 = bench image 750619fa)

Branch `tbx/v3-flags`, commit e6e1ea56, dir `TBX-S1m-v3/` (its `build.sh` is the exact script). Flags of the
standing image (GPU, Wi-Fi, `HV_SOC_PERFSTATE=1`, `HV_DEEP_WFI=1`) plus:

| Image | Extra flags | Status | sha256 |
|---|---|---|---|
| `m1n1-tbxv3-off-e6e1ea56.macho` | none | identity proof: equals the bench image | 750619fa75d6d0b6c1b9d0a2c987725a187f2f7572bef1986352d286e9186694 |
| `m1n1-tbxv3-dcpext-e6e1ea56.macho` | TBX_ATCPHY TBX_DCPEXT | proxy bring-up only, no sheet | 880d5d300c2cb908642e53640a06d8f17fd07efc10bca219ee4ae285325ba46a |
| `m1n1-tbxv3-coldplug-e6e1ea56.macho` | + TBX_COLDPLUG | **candidate, kit TBX-V3-ATT2** | 90189ada1e7e23658a712d21372c10599198c2675d49dba4277c5799ebd01540 |
| `m1n1-tbxv3-mirror-e6e1ea56.macho` | + TBX_MIRROR | next after the kit passes | 74089d825914ef7a8f2cd3dc05c9a38a159b0a2c34a806dc8151e21b7ec8424c |
| `m1n1-tbxv3-noscale-e6e1ea56.macho` | + TBX_MIRROR_NOSCALE | mirror fallback | 6cfc72ff2830ab3b9c3fc204248e1ed6e99e3be3ecf19af9af4b4cd7d2315096 |

None of the five has run on hardware as a TBX image.

### Superseded: launch-contract v2 line (base 81c450e2, standing-v2 flags: GPU + Wi-Fi)

Branch `tbx/v2-flags`, commit 23f56b94, dir `TBX-S1m-v2/` (its `build.sh` is the exact script).

| Image | Extra flags | Status | sha256 |
|---|---|---|---|
| `m1n1-tbxv2-off-23f56b94.macho` | none | identity proof: equals standing-v2 | 68993d140c8fe68b24470f9c920698ca955dae1acdb6e6f40bd10919c6be2920 |
| `m1n1-tbxv2-dcpext-23f56b94.macho` | TBX_ATCPHY TBX_DCPEXT | proxy bring-up only, no sheet | d27acac59ed9b80f5f7a224cef2bb45b39471f5ad44527bd23ba3b883cf02586 |
| `m1n1-tbxv2-coldplug-23f56b94.macho` | + TBX_COLDPLUG | never run; superseded | 9393127258a52d86970c86cf84f5f4ce08a98119d779ecc4c459f3952e29b4b2 |
| `m1n1-tbxv2-mirror-23f56b94.macho` | + TBX_MIRROR | never run; superseded | 4d6aa454048378a8a7a58caa95cd526435fc719c835bf48db20632aa632e0bde |
| `m1n1-tbxv2-noscale-23f56b94.macho` | + TBX_MIRROR_NOSCALE | never run; superseded | 6697bc2a53b14a0d47c62c33ad406c7c21985bb5f4b6fcbbbdd8dd2bd7c070d3 |

Intermediate builds of d681720b and a8e38063 (same flags) were not kept as candidates: d681720b's
flags-off build failed (`dptx_phy.h` nesting), a8e38063's flags-off `afk.o` differed (assert line
numbers). Both fixed in 23f56b94.

### Superseded: integration/all-flags (base 628318e7)

Branch `tbx/int-flags`, images built from fa5c1faf (3874afe2 changes only the host-test runner),
dir `TBX-S1m-int/`. Superseded by the v2 line: the bench no longer runs the all-flags base.

| Image | Extra flags | sha256 |
|---|---|---|
| `m1n1-tbxint-off-untagged.macho` | none (equals 628318e7 built the same way) | cf3d28b346ef947633f8600ee7a47246be15f4724a81bbf4d18e1a244394bcc9 |
| `m1n1-tbxint-coldplug-fa5c1faf.macho` | TBX_ATCPHY TBX_DCPEXT TBX_COLDPLUG | 32da4e8f7d2e8f0456db7aa6057e5fb9d7eeeebf5642147724afca65ff846aff |
| `m1n1-tbxint-mirror-fa5c1faf.macho` | + TBX_MIRROR | 021f4cc97e463da25c640339c22d16ffb7ede245a59438d744dbd200d5000370 |
| `m1n1-tbxint-noscale-fa5c1faf.macho` | + TBX_MIRROR_NOSCALE | 8eabf562ace3cde1d731d01badde2a697538cea4767bd0a52a04da1806291dc8 |

### Superseded: old bench pair (base 54c329a4 = 6a9c2435)

Branch `tbx/benchint-atc`, dir `TBX-S1m/`. Superseded: TBX code not behind build flags, old
launch contract.

| Image | Source | sha256 |
|---|---|---|
| `m1n1-tbx-s1m-off-9c91c693.macho` | 9c91c693, TBX objects off | 71f0ba4c565124e0a14a53cc92b78703966d363142a2e2bdb6caea8c6a075cb8 |
| `m1n1-tbx-s1m-coldplug-9c91c693.macho` | 9c91c693 (same bytes from 71a80f85) | 5ac400abb95b28cc2e8978a0d3cae577689585ad069aea0456153a0952704a7c |
| `m1n1-tbx-s1m-mirror-9c91c693.macho` | 9c91c693 | bb87422a695cb907cd7afbeb4c8d10fd79d7a2ed6808092524587566eb2f1c11 |
| `m1n1-tbx-s1m-mirror-71a80f85.macho` | 71a80f85 | 9e6d27c062ffe7448bf2acc20b83255e0a1d0af848deee957b5797e961ce0dab |
| `m1n1-tbx-s1m-noscale-71a80f85.macho` | 71a80f85 | 527e0df41a983cbac71478b43cd0c497c1306c982dcd95d8ac3a2612d8648dba |

## m1n1 S1p-b, display instance page (2026-12-24)

Branch `tbx/v3-instance` (on `tbx/v3-flags`, base c8caa0c4), dir `TBX-S1p-v1/`, `build.sh`, standing flags of
750619fa. None of these images has run. `instance` needs a KMD that accepts the display resource and Mu with
`J313_AGX_DISPLAY_INSTANCES`; see INSTANCE_PAGE_S1PB.md section 7 for the order.

| Image | Flags added | sha256 |
|---|---|---|
| `m1n1-tbxs1p-off-19cceb9d.macho` | none; equals the standing image | 750619fa75d6d0b6c1b9d0a2c987725a187f2f7572bef1986352d286e9186694 |
| `m1n1-tbxs1p-coldplug-19cceb9d.macho` | cold plug; equals `m1n1-tbxv3-coldplug-e6e1ea56` | 90189ada1e7e23658a712d21372c10599198c2675d49dba4277c5799ebd01540 |
| `m1n1-tbxs1p-instance-19cceb9d.macho` | cold plug + `TBX_INSTANCE_PAGES=1` | 81a5310937af792b5b395b4405c849a8ca503c89aa12a92e8a5e78f0bbf565ff |

## AppleAgx KMD compile-gate builds (not packages)

Branch `tbx/kmd-second-target` (from pkg/next 04fe217c2, the source of the accepted package
30.0.2481.0 per EXP2481; pkg/next has not moved since). Builder directory `tbx-kmd-gate`,
`gate.ps1`: WDK 26100, ARM64 Release, `/W4 /WX`, code analysis; flag on = the vcxproj patched with
`APPLE_AGX_EXTERNAL_DISPLAY_VIDPN=1` (tlog count is the evidence), `AppleAgxVersionBuild=9999`.
500854f78 is branch `tbx/kmd-ext-3113` on 6e3741e7d (package 30.0.3113.0), built with MSBuild 17.14 by `kmdgate/gate7.ps1`.
0b5c9f771 is branch `tbx/kmd-ext-3119` on 1640072b9 (3119), same gate.
None of these `.sys` files is a candidate: a bench package needs the GPU line's packaging,
version and signing.

| Source | Flag | `.sys` bytes | sha256 of `.sys` |
|---|---|---|---|
| 0b5c9f771 | on (137 units) | 752,200 | 494626a29288d93a2af404d91f3ff8aebd461511f01aabc3f78709200c1318f0 |
| 0b5c9f771 | off (0 units) | 736,184 | d2855e3e990cf817969856f35503fdc0424718b4111c3719efcf460744d750bc |
| 500854f78 | on (137 units) | 744,448 | 14c0cef68796634e63ed3b589a305c803889ed5b0c2b5e1a59879248604807b2 |
| 500854f78 | off (0 units) | 729,968 | 3a6519508f5ecece7c4c6f1de13198d1eeae665f8cf939547ea513161120fc5f |
| fedbee6ce | on (137 units) | 724,296 | 2cbced63e10659cd705f944c852da2048d0cf957effa6801b21ee26eed27d68a |
| fedbee6ce | off (0 units) | 708,792 | b75f1d6a58634591c6abda8e9f31a1571f5ea53187f4806452f88ac5798e0f4b |
| c6c876be8 | on / off | 722,216 / 708,792 | not recorded |
| aaa58de41 | on / off | 720,680 / 708,792 | not recorded |
| 376f4c706 | off | 708,792 | not recorded |
