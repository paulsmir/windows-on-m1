# USB line: registry of built packages and images

**Rule:** one version number, or one image hash, means one source.
- Every row names the source commit and the artefact hash.
- A package whose source changes gets a new version.
- A rebuild of the same source must reproduce the hash, or the row says why not.

Paths under `.local/` are relative to this worktree (`claude/driver-usb-0460ed`). Builder folders are under the builder root `APPLE AGX\active` (`APB12E~1\active`).

## AppleTypeCPort (UrsCx port driver, `drivers/apple-typec`)

| Version | Source | Builder folder | AppleTypeCPort.sys sha256 | INF / CAT sha256 | Checks | State |
|---|---|---|---|---|---|---|
| 11.0.15.594 (time-stamped by stampinf) | root `20e6d0ef` + script `e7ba7e59` | `usb-typec-20261117b` | `7c1b0060752f856e7e7cd96193632a715013327479f9203ee3e80755cd1a4c4e` | `2dc9d544…` / `3e61445a…` | /W4 /WX + /analyze DriverMinimumRules 0/0; Inf2Cat clean | superseded |
| (time-stamped) | root `3a2f3455` | `usb-typec-20261117` | `955a2cd0c5d96983f12ff115684cead19046e6ae15158a548b5d2264953a1ddd` | `b79b7cd3…` / `58788cbc…` | /W4 /WX 0/0; Inf2Cat clean | superseded |
| 14.11.43.111 (time-stamped) | working tree before the version pin (host-child sections added) | `usb-typec-20261119b` | `66ee4b9f2e5490ec44f2ffd7f83b858b962560a53e4f1801a1ca2e1f459df4f6` | `c4b1df3f…` / `6de0e52c…` | 0/0 + /analyze; InfVerif /w and /h VALID | superseded at once (version not tied to source) |
| **0.1.2.0** | root `d92c5e3e1` (adds the version pin and the URS host-child sections) | `usb-typec-20261119c` | `fab818b43a9b59663fe74ae2b0ae57194763cd8674d20129b0a0ef88df224b26` | `b89c578f263bccc8ed83544f9a7e54bb16c0add595da6012173877af0c299b9e` / `9480828c0047591cbc20dd196e6ce53c952eb2d8b1ff4686d39477407ed1fa04` | Release ARM64 /W4 /WX + /analyze 0/0; Inf2Cat clean; InfVerif /w and /h VALID | **current**; unsigned, never installed |
| 0.2.0.0, development | root `1ddefd35b` (TBX E3: the driver can own the port) | `typec-e3` | `e18b15993fc4fa9ef22e4879ea92b6d3859fa48bb77339b9e5a94117abcbb540` | `bb28696402a5de762ce162251e33d5bf2b15b364edcc1dfbf3dea638042009fc` / `a785729b…` | /W4 /WX 0/0, /analyze DriverMinimumRules 0/0 (separate build); Inf2Cat clean; InfVerif /w and /h valid | unsigned, not kept, never installed. The package for the machine is built in E7 and gets a new version |

- From 0.1.2.0 on, the version is pinned in `AppleTypeCPort.vcxproj` (`<Inf><TimeStamp>`) and in the INF `DriverVer`. Bump both with every source change.
- The time-stamped builds above cannot be reproduced by version; they are identified by hash only.

## m1n1 images built by the USB line

| Image | Source | Flags | macho sha256 | State |
|---|---|---|---|---|
| U1b (observer, old bench line) | `usb/u1b-benchint` `ce2861eb` (on `54c329a4`) | bench flags + `USB_TYPEC_OBSERVE=1` | `c98b334ce4018add51635bc0bffe6b6152746ae359554613400dd070586299bc` | superseded by the contract-v2 line (observer is in `81c450e2`) |
| port-int off / observe / on | `usb/port-int` `169c1776` (on `628318e7`) | Wi-Fi bench flags (+ `USB_TYPEC_OBSERVE=1` / `USB_TYPEC_PORT=1`) | off `55bc0f71…`, observe `fbdd9dd1…`, on `458f2ebe014189edb696497d714dba2c5f9bef0ea4e05c6073497535fd57235b` | superseded (merged into integration as `8e4d73f2`) |
| **xobs-standing** | `usb/xhci-observe-v2` `030b70fa` = contract-v2 standing `81c450e2` + the observer commit | standing flags (`AGX_LOCAL_RESERVE_V2 IOMFB_FULL_OWNER AGX_BROKER_LOCK_SPLIT AGX_SCANOUT_TWO_LAYERS CPPC_CAPACITY_SCALE WIFI_PCIE_LINK APCIE_BAR_FAULT_FIXUP IRQ_STAT IRQ_PACE APCIE_ECAM_FN_SET`) + `USB_XHCI_OBSERVE=1`, untagged | `7c42907bb6cbf3bc4ee1659af3d1c31ad8d33b2dfc1e6564ff9b14f753064061` (elf `a59ee5a8…`) | **current candidate** (sheet USB-X1) |
| xobs flag off (identity) | same commit, flag off | standing flags | `68993d140c8fe68b24470f9c920698ca955dae1acdb6e6f40bd10919c6be2920` = the standing-v2 image, bit for bit | identity proof |

- Artefacts: `.local/usb-builds/xobs-030b70fa/artifact/` (with `SHA256SUMS`), and `build.sh` and `matrix.txt` beside it.
- Build procedure: the integration line's `build-m1n1.sh`, working-tree mode, `M1N1_VERSION_TAG=unknown`, LLD from `/tmp/agx-lld-dir`.
- Launch-contract v2 budget of `USB_XHCI_OBSERVE`: **0 stage-2 operations, 0 IRQ routes.** No `hv_map*` or `hv_irq_route_register` call is added (the m1n1 `hv_launch_budget_contract_test` passes unchanged). It reuses the xHCI page hook that `hv_vgic.c` already installs on T8103.
