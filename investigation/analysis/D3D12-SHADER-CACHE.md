# D3D12 persistent shader cache for AppleAgx: contract, price, design

Status: offline research note, 2026-11-27. No code, no hardware.
Labels: **R** = read in a source, header or document (file:line or URL given); **I** = inference; **U** = unknown.
Paths: `MESA` = `.local/reference/mesa`, `WDK` = `.local/reference/wdk26100/d3d12umddi.h`,
`SDK` = `.local/reference/winsdk26100/um/d3d12.h`, `STD` = `.worktrees/standing/drivers/apple-agx`.

---

## WINDOWS CONTRACT

### W1. The DDI: an extended feature, "shader caching", with two runtime callbacks
- R `WDK:4065` `D3D12DDI_FEATURE_0021_SHADERCACHING = 4,` (in `enum D3D12DDI_FEATURE_0020`).
- R `WDK:4236-4241` the section header: `// D3D12 Extended Feature Shader Cache`, `// Feature: D3D12DDI_FEATURE_0021_SHADERCACHING`,
  `// Version: D3D12DDI_FEATURE_VERSION_SHADERCACHE_0021_0`, `// Usermode DDI Min Version: D3D12DDI_SUPPORTED_0021`, `#define D3D12DDI_FEATURE_VERSION_SHADERCACHE_0021_0 1u`.
- R `WDK:4243-4246` `typedef struct D3D12DDI_SHADERCACHE_HASH { BYTE Hash[16]; } D3D12DDI_SHADERCACHE_HASH;`
- R `WDK:4248-4255` `PFND3D12DDI_SHADERCACHEGETVALUE_CB_0021(D3D12DDI_HRTDEVICE hRTDevice, D3D12DDI_HRTPIPELINESTATE hRTPSO, const D3D12DDI_SHADERCACHE_HASH* pPrecomputedHash, const void* pKey, SIZE_T KeyLen, void* pValue, SIZE_T* pValueLen)`.
- R `WDK:4256-4263` `PFND3D12DDI_SHADERCACHESTOREVALUE_CB_0021(...same first five..., const void* pValue, SIZE_T ValueLen)`.
- R `WDK:4265-4270` `// D3D12DDI_TABLE_TYPE_0021_SHADERCACHE_CALLBACKS with D3D12DDI_FEATURE_VERSION_SHADERCACHE_0021_0`
  `typedef struct D3D12DDI_SHADERCACHE_CALLBACKS_0021 { pfnShaderCacheGetValueCb; pfnShaderCacheStoreValueCb; }`.
- R `WDK:2498` `D3D12DDI_TABLE_TYPE_0021_SHADERCACHE_CALLBACKS = 10,`.
- R `WDK:4072-4103` the feature plumbing: `D3D12DDI_EXTENDED_FEATURES_FUNCS_0021 { pfnGetSupportedExtendedFeatures; pfnGetSupportedExtendedFeatureVersions; pfnEnableExtendedFeature; pfnSetExtendedFeatureCallbacks; }`,
  with `PFND3D12DDI_SET_EXTENDED_FEATURE_CALLBACKS_0021(D3D12DDI_HDEVICE, D3D12DDI_TABLE_TYPE Table, const void* pTable, SIZE_T TableSize)` (`WDK:4092-4093`).
- R `WDK:4111` `PFND3D12DDI_CREATE_PIPELINE_STATE_0021(D3D12DDI_HDEVICE, const D3D12DDIARG_CREATE_PIPELINE_STATE_0010*, D3D12DDI_HPIPELINESTATE, D3D12DDI_HRTPIPELINESTATE)`: from 0021 the driver receives the runtime PSO handle at creation, i.e. the `hRTPSO` the callbacks take.
- R `WDK:5550` `D3D12DDIARG_CREATE_SHADER_0026` carries `D3D12DDI_SHADERCACHE_HASH ShaderCodeHash;` (a runtime-computed 16-byte hash of the shader bytecode, available from interface 0026).
- I Flow (not documented step-by-step in what I read): driver lists `D3D12DDI_FEATURE_0021_SHADERCACHING` from `pfnGetSupportedExtendedFeatures`, version `1` from `pfnGetSupportedExtendedFeatureVersions`; the runtime calls `pfnEnableExtendedFeature(SHADERCACHING, 1)` and then `pfnSetExtendedFeatureCallbacks(TABLE_TYPE_0021_SHADERCACHE_CALLBACKS, &callbacks, sizeof)`; the driver keeps the table and calls it during `CreatePipelineState` with `hRTDevice` and that PSO's `hRTPSO`.

Microsoft documentation (semantics):
- R https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3d12umddi/nc-d3d12umddi-pfnd3d12ddi_shadercachegetvalue_cb_0021 :
  "gets a value stored in the shader cache"; `pKey`: "The key uniquely identifies the shader data in the cache."; `pPrecomputedHash`: "contains the hash value to use for cache lookup"; size query: if `*pValueLen` is zero and `pValue` NULL the size is returned for a second call; "if the buffer ... is too small, the function should fail." Remarks: the pair is "used to store and retrieve compiled shader code or other shader-related data in the driver's shader cache."
- R the same page says nothing about thread safety, size limits, the miss HRESULT, or corruption. **U**: the exact miss code (likely a failure HRESULT), whether the runtime adds its own driver-version/adapter key, whether calls are legal outside `CreatePipelineState`.
- R https://microsoft.github.io/DirectX-Specs/d3d/ShaderCache.html (D3D12 Shader Cache APIs spec):
  `D3D12_SHADER_CACHE_KIND_FLAG_IMPLICIT_D3D_CACHE_FOR_DRIVER` "Refers to the cache which is managed by D3D12 to store driver compilations of application shaders"; such caches are "an alternative to IHV-provided custom-built shader caches"; D3DSCache is "Process-local: the cache is tied to the executable that created it", "Integrated with disk cleanup and other OS policy", "Versioned"; "By default, caches are stored in temporary storage, and can be cleared by disk cleanup."
  `IMPLICIT_DRIVER_MANAGED` = "the cache which is managed by the driver", operations on it are "hints"; the driver reports it with `DriverManagedShaderCachePresent` and must then provide `pfnImplicitShaderCacheControl`; control is developer-mode only.
- R The older D3D11 path (`PFND3DWDDM2_2DDI_CREATE_SHADERCACHE_SESSION`, d3d10umddi.h) describes the same callbacks being directed "towards a process-local cache or a per-component cache which is shared by multiple processes": https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3d10umddi/nc-d3d10umddi-pfnd3dwddm2_2ddi_create_shadercache_session
- U The on-disk location. Common knowledge says `%LOCALAPPDATA%\D3DSCache\<app>`; none of the pages I read states it ("temporary storage" is the spec's only wording). Verify on the guest with `dir %LOCALAPPDATA%\D3DSCache` after a run with the feature enabled.

### W2. Driver-managed cache (alternative, later interface)
- R `WDK:10182` `BOOL DriverManagedShaderCachePresent;` (last member of `D3D12DDI_D3D12_OPTIONS_DATA_0080`); `WDK:10185-10193` `D3D12DDI_IMPLICIT_SHADER_CACHE_CONTROL_FLAG_0080_DISABLE = 1 / _ENABLE = 2 / _CLEAR = 4`, `PFND3D12DDI_IMPLICITSHADERCACHECONTROL_0080(D3D12DDI_HDEVICE, flags)`; `WDK:10356` `pfnImplicitShaderCacheControl` in `D3D12DDI_DEVICE_FUNCS_CORE_0080`.
- R Learn: https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3d12umddi/nc-d3d12umddi-pfnd3d12ddi_implicitshadercachecontrol_0080 (found in search, not fetched).
- I This only *reports* that a driver has its own private cache (as NVIDIA/AMD/Intel do) and lets developer tools clear/disable it. It needs interface 0080; we negotiate 0076 by default (R `STD/d3d12/agx_d3d12_ddi.cpp:255`), so this path is not available without an interface step.

### W3. Application-facing API (what apps see; not the driver's store)
- R `SDK:2343` `D3D12_FEATURE_SHADER_CACHE = 19`; `SDK:2644-2660` `D3D12_SHADER_CACHE_SUPPORT_NONE 0, _SINGLE_PSO 0x1, _LIBRARY 0x2, _AUTOMATIC_INPROC_CACHE 0x4, _AUTOMATIC_DISK_CACHE 0x8, _DRIVER_MANAGED_CACHE 0x10, _SHADER_CONTROL_CLEAR 0x20, _SHADER_SESSION_DELETE 0x40`, `D3D12_FEATURE_DATA_SHADER_CACHE { SupportFlags; }`.
- R Learn https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_shader_cache_support_flags : SINGLE_PSO = CachedPSO, "This is always supported"; LIBRARY = ID3D12PipelineLibrary; AUTOMATIC_INPROC_CACHE = "an OS-managed shader cache that stores compiled shaders in memory during the current run"; AUTOMATIC_DISK_CACHE = "an OS-managed shader cache that stores compiled shaders on disk to accelerate future runs of the application."
- I There is no `D3D12DDICAPS_TYPE_*` for the shader cache in WDK (grep of `SHADER_CACHE`/`SHADERCACHE` finds only the items above), so the runtime answers `D3D12_FEATURE_SHADER_CACHE` itself: AUTOMATIC_* from whether the driver enabled `SHADERCACHING`, DRIVER_MANAGED from `DriverManagedShaderCachePresent`, LIBRARY from the pipeline-library DDIs. **U** until probed with CheckFeatureSupport on the guest.
- R `SDK:22094-22118` `D3D12_SHADER_CACHE_MODE_MEMORY/DISK`, `D3D12_SHADER_CACHE_FLAG_DRIVER_VERSIONED 0x1`, `_USE_WORKING_DIR 0x2`, `D3D12_SHADER_CACHE_SESSION_DESC { GUID Identifier; Mode; Flags; MaximumInMemoryCacheSizeBytes; MaximumInMemoryCacheEntries; MaximumValueFileSizeBytes; UINT64 Version; }`; `SDK:22535-22542` `ID3D12Device9::CreateShaderCacheSession`, `ShaderCacheControl(D3D12_SHADER_CACHE_KIND_FLAGS, D3D12_SHADER_CACHE_CONTROL_FLAGS)`; `SDK:22497-22502` kinds `IMPLICIT_D3D_CACHE_FOR_DRIVER 0x1, IMPLICIT_D3D_CONVERSIONS 0x2, IMPLICIT_DRIVER_MANAGED 0x4, APPLICATION_MANAGED 0x8`.
- R Learn https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_shader_cache_session_desc : `MaximumValueFileSizeBytes` "Defaults to 128MB"; `MaximumInMemoryCacheEntries` "Defaults to 128"; `Version` mismatch: the cache "will be wiped and re-created". Spec: DRIVER_VERSIONED means "implicitly versioned by the driver being used", "stored side-by-side for each adapter".
- I The implicit driver cache is a D3DSCache instance of the same machinery, so its limits are presumably of the same order (one value file per cache, 128 MB-class); the driver-facing limits are **U**.

### W4. Which mechanism a UMD should use, and its obligations
- I The documented driver path is the runtime callbacks (W1): the OS owns location, per-app/per-user separation, UWP sandboxing, disk cleanup, and process-local sharing; the driver owns the key and the value format. A private file cache is what IHVs do, but then W2 (0080 + `pfnImplicitShaderCacheControl`) is the documented way to declare it, and the driver owns location, locking, eviction, cleanup.
- Obligations (I, from the contract above plus general correctness): key must make a hit impossible across a different compiler, i.e. include driver build identity and every compile input; value must be self-validating (the store is a disk file other software may clear/truncate); a miss or a bad value must fall back to compiling, never fail PSO creation; the callbacks may be called from any app thread creating PSOs concurrently (apps create PSOs on worker threads: R 9 threads in GM, PRICE), so the driver-side code must be reentrant; the size protocol (query, then fetch) must be honoured.

---

## MESA-ASAHI CONTRACT

### M1. What `agx_disk_cache` caches and its key
- R `MESA/src/gallium/drivers/asahi/agx_disk_cache.c:28-51` key = `disk_cache_compute_key(cache, nir_blake3 || shader_key)`, where the shader key part is `sizeof(shader_key->vs)` for VS/TES, `sizeof(shader_key->fs)` for FS, **0 for compute/GS** (compute is keyed by the NIR hash alone).
- R `MESA/src/gallium/drivers/asahi/agx_state.c:1842-1845` `nir_blake3` = BLAKE3 of `nir_serialize(nir)` taken **after** Gallium-side preprocessing (`agx_preprocess_nir`, lowering passes at `agx_state.c:1800-1832`). So a hit still pays the front end (for us: DXIL->NIR + those passes) and saves only `agx_compile_variant`.
- R `MESA/src/util/disk_cache.c:684-692` final key = BLAKE3(`driver_keys_blob` || data); `disk_cache.c:170-200` `driver_keys_blob` = `CACHE_VERSION` byte, `driver_id` string, `gpu_name` string, pointer size, `driver_flags`.
- R `agx_disk_cache.c:202-223` `agx_disk_cache_init`: disabled if `agx_get_compiler_debug()` or any `dev.debug` flag outside `ALLOWED_FLAGS (AGX_DBG_NO16)` (`:23`, `:206`); `gpu_name` = `pscreen.get_name()`; `driver_id` = hex of the ELF/Mach-O **build-id note** found by `build_id_find_nhdr_for_addr(agx_disk_cache_init)`, with `assert(note && build_id_length(note) == BUILD_ID_EXPECTED_HASH_LENGTH)`; `driver_flags = screen->dev.debug`.
- R `agx_disk_cache.c:53-134` value = `agx_shader_info` + binary bytes + `uvs` + `attrib_components_read` + `epilog_key` + push ranges (+ pre-GS/GS-copy/GS-count recursively for GS); `read_shader` recreates the executable BO (`AGX_BO_EXEC | AGX_BO_LOW_VA`) and copies the binary. No checksum at this layer (the disk layer has one, M2).
- R `agx_state.c:1664-1676` lookup point: `agx_get_shader_variant` does `retrieve`, else `agx_compile_variant` + `store`. This is the variant level, so it also catches **graphics variants compiled at draw time** (key includes VS/FS keys).

### M2. util/disk_cache: storage, location, safety, size
- R `MESA/src/util/disk_cache.c:218-290` type by env: `MESA_DISK_CACHE_SINGLE_FILE` (Fossilize), `MESA_DISK_CACHE_DATABASE`, default `MESA_DISK_CACHE_MULTI_FILE`; size `MESA_SHADER_CACHE_MAX_SIZE` (K/M/G suffixes) else build-time `MESA_SHADER_CACHE_MAX_SIZE`, else **1 GiB** (`:284-285`).
- R `MESA/src/util/disk_cache_os.c:878-888` location: `$MESA_SHADER_CACHE_DIR`, `$XDG_CACHE_HOME`, `$HOME/.cache`, `<pw_dir>/.cache`, directory `mesa_shader_cache` / `_sf` / `_db`.
- R writes are asynchronous on a `util_queue` "disk$" (`disk_cache.c:90`, `:564-578`); multi-file write = `<file>.tmp` + `flock(LOCK_EX|LOCK_NB)` + `rename` (`disk_cache_os.c:784-869`); the cross-process index is an mmap'd file updated with atomics and no lock, relying on the cryptographic key plus CRC to make a torn entry equivalent to an eviction (`disk_cache_os.c:1150-1160`); entries carry a CRC32 of the compressed data, checked on read (`disk_cache_os.c:591-602`, `:745-749`).
- R eviction: multi-file evicts LRU items while `size + new > max_size` (up to 8 per put, `disk_cache.c:466-470`); database type uses `mesa_cache_db_multipart_set_size_limit` (`:163-164`).
- R hook for an external store: `disk_cache_set_callbacks(cache, put, get)` (`disk_cache.c:695ff`); when set, `cache_put` uses `blob_put_compressed` and `disk_cache_get` uses `blob_get_compressed` instead of files (`disk_cache.c:455-456`, `:613-614`). This is the Android EGL blob-cache adapter, the same shape as the D3D12 callbacks. I: but `disk_cache_put` returns early unless the queue was initialized, and the queue is only initialized when a cache directory was created (`disk_cache.c:120-165`), so it cannot be used as-is with no directory.

### M3. Why our projection removes it
- R `STD/mesa/scripts/native-asahi-batch-lifecycle.py:878` `original=original.replace('   agx_disk_cache_init(agx_screen);','')` inside the Windows screen rewrite, with no comment; introduced by `982968954` (2026-09-13, "Integrate native Asahi batch lifecycle with Windows capture and KMD materialization"; `git log --all -S agx_disk_cache_init -- drivers/apple-agx/mesa` finds only that commit). The store call is kept (`STD/mesa/scripts/build-native-asahi-state.py:154-157` adds a NULL check around `agx_compile_variant` before `agx_disk_cache_store(screen->disk_cache, ...)`), and `store`/`retrieve` return immediately for a NULL cache (`agx_disk_cache.c:149-150`, `:175-176`).
- R The upstream reason it cannot work on Windows: `MESA/meson.build:1256-1258` `.require(host_machine.system() != 'windows', error_message : 'Shader Cache does not currently work on Windows')`; `MESA/src/util/disk_cache_os.h:30-32` and `disk_cache_os.c:84-86` `/* TODO: implement disk cache support on windows */` (the whole OS layer, mmap/flock/dirent/pwd, is POSIX-only); `agx_disk_cache_init` asserts an ELF/Mach-O build-id note, which a PE DLL does not have. Upstream's Windows identifier fallback is the DLL's **last-write FILETIME** (`disk_cache_os.c:45-78`), a weak identity.
- I So the removal is forced, not a choice: without `ENABLE_SHADER_CACHE` the calls are stubs, and with it the init asserts and the OS layer does not compile.

---

## MACOS (Metal)

From `.local/reference/macos-metal-cache-20261028/com.tellusim.GravityMark/` (the source of `.local/metal-oracle`):
- R three per-app caches under the app bundle id directory: `com.apple.metalfe/3VI18LG6PFYT4/monolithic_metal.pcm` + `modules.idx` (Metal front-end Clang module cache), `com.apple.metal/32024/libraries.{list,data}`, `com.apple.metal/16777235_322/functions.{list,data}`; `com.apple.gpuarchiver` empty.
- R `libraries.data` (2.9 MB) holds 248 `MTLB` metallibs (AIR; extracted to `metal-oracle/air/lib*.metallib/.bc/.ll`); `functions.data` (1.8 MB) holds 274 Mach-O objects, cpu type 0x01000013 (AGX G13) (201 compute, 29 vertex, 44 fragment, per memory note `metal-oracle`).
- R both `.list` files start with magic `0x18273645`, then 56-byte records = 32-byte hash + (count|0, size, offset); the first record carries the entry count (522 in functions.list, 248 in libraries.list) and offset 0 / size 1440 resp. 3244 (an index blob). Offsets/sizes fit inside the `.data` file sizes (max end 1,819,072+30,968 < 1,835,008).
- I Two-level, content-addressed: level 1 = MSL source (+options) -> AIR, keyed by a 32-byte (SHA-256-sized) hash, directory `32024` probably the front-end/AIR version; level 2 = AIR function (+pipeline/specialization state) -> G13 binary, directory `16777235_322` = `<GPU cpu type 0x01000013>_<compiler version 322>`, so a GPU or compiler change selects a different directory (whole-cache invalidation by path). functions.list has 522 records for 274 Mach-Os: likely binary + per-function metadata records (reflection/stats) (I).
- I Per-app, per-user, in the user cache directory (`DARWIN_USER_CACHE_DIR`), maintained by the Metal compiler service, so a second GravityMark start skips both MSL compile and backend compile. Exact location and key composition are **U** (the capture path was not recorded with the copy).

---

## OUR STATE (`STD` = `.worktrees/standing`)

- R No shader-cache feature: `STD/d3d12/agx_d3d12_ddi.cpp:8955-8973` (EXP1868 comment: "No extended feature (video, shader caching, content protection, render passes, downlevel support) is offered."): `GetSupportedExtendedFeatures0020` returns count 0; `GetSupportedExtendedFeatureVersions0020` and `EnableExtendedFeature0020` return `E_INVALIDARG`; `SetExtendedFeatureCallbacks0021` returns `S_OK` and keeps nothing ("callbacks belong to enabled features; none is enabled, nothing is kept"). The table is filled at `:9028-9031`.
- R No `DriverManagedShaderCachePresent` / `pfnImplicitShaderCacheControl` anywhere in `STD/d3d12` (grep); default interface is 0076 (`:255`), below the 0080 that carries them.
- R `ShaderCodeHash` is dropped: `:7842-7844` "_0026 adds ... ShaderCodeHash (the shader-cache hash; no cache session is offered)".
- R CachedPSO / pipeline library exist but cache nothing compiled: `:5620-5627` (C38) a serialized PSO is a blob of the descriptions and **the shader tokens**, "a deserialized pipeline state ... compiles at its first use"; pipeline libraries are the "zero-cache library" (`:8327-8333`, `STD/d3d12/agx_d3d12_zero_cache_library.cpp`, "holds nothing" `:1276`). I: so the runtime will report SINGLE_PSO|LIBRARY and an app using them still pays every compile.
- R No in-process dedup across PSOs: `CompileCompute` (`:5416ff`) compiles per PSO under `pso->compile_lock`, keyed by nothing shared; compute compile depends on the root signature (`RootViews(root, &pso->root_views)` then `AgxD3d12OwnerCreateComputeRoot(owner, pso->cs, ..., &pso->root_views, ...)`).
- R Eager compile at `CreatePipelineState` (`:5530-5595`, receipt `measure-d3d12-pso-eager {compute, microseconds, CS tag}`); graphics PSOs compile what `CompileGraphics` covers, while Asahi still compiles graphics variants at draw time (`STD/mesa/winsys/agx_d3d12_windows.cpp:456-459`: "the pipeline's stages around draw_vbo (Asahi compiles graphics variants there)").
- R Compile-affecting switches are many and env-driven, e.g. `APPLE_AGX_D3D_ADDRESS_FOLD` (CHANGES `CHG-20261127-0f0bc1cb-ADDRESS-FOLD`), `APPLE_AGX_LATENCY_SCHED`, `APPLE_AGX_LOCAL_LOAD_SCHED`, `APPLE_AGX_RA_WEB/RA_PACK/RA_GROUPS`, `APPLE_AGX_REMAT_INPUTS`, `APPLE_AGX_SHARED_LOAD_VECTORIZE/STORE_VECTORIZE`, `APPLE_AGX_D3D_LICM`, `APPLE_AGX_D3D_LICM_CONST`, `APPLE_AGX_D3D_LOAD_RUNS`, `APPLE_AGX_D3D_BUFFER_BRANCHES`, `APPLE_AGX_D3D_CRAWL_SPECULATE`, `APPLE_AGX_D3D12_SRV_SSBO`, `APPLE_AGX_D3D12_CRAWL_BINDFUL`, `APPLE_AGX_D3D12_ROOT_BOUNDS`, `APPLE_AGX_DIAG_CUT`, `ASAHI_MESA_DEBUG` (grep of string literals in `STD/mesa/winsys`, `STD/dxil`, `STD/mesa/scripts`). I: there is no single "compile configuration" object today; each switch is read where it is used.

---

## PRICE

### P1. GravityMark, real guest numbers (EXP3022 gm3022off1, address fold off)
Source R: `.local/experiments/EXP3022-k48/evidence/gate/gm-gm3022off1/gm3022off1-umd.log`, 242 `measure-d3d12-pso-eager` lines, one process (pid 11260), all `hr=0`.

| | PSOs | sum of compile time | median | p90 | max |
|---|---|---|---|---|---|
| compute | 192 (180 distinct CS tags, 12 repeats) | **8 811 ms** | 19.5 ms | 145.6 ms | 476 ms |
| graphics (`CompileGraphics` part only) | 50 | 1 649 ms | 5.7 ms | 14.9 ms | 1 262 ms (one PSO) |

- R compiles ran on 9 threads (tid 9116: 91, others 18-26).
- I QPC rate: same-thread consecutive receipts give min (Δqpc / compile µs) = 24.07, so the QPC is 24 MHz (it cannot be 10 MHz). With 24 MHz: first-to-last compile span **9.7 s**; wall time with at least one compile in flight **3.40 s** (any kind), **1.76 s** for compute alone. That is the part of the load the cache can remove (if the load is compile-bound in those windows; I).
- I Guest vs host: host 182 CS = 1 795 ms single-threaded (median 2.25 ms); guest sums 8 811 ms (median 19.5 ms), roughly 5-9x per shader. Part of that is 9 threads sharing 4P+4E cores (contention, E-core placement); the receipt also includes the DXIL->NIR front end and the D3D binding setup (U: whether the host number included the front end).
- I With the compile-twice address fold (host 1 795 -> 3 365 ms, x1.87) the guest compute sum would be about 16.5 s CPU, about 3.3 s compute wall time at the same parallelism. A cache makes the second compile free on every later start, which removes the load-time objection to compile-twice.
- I Graphics variants compiled at draw time (render thread, inside scored frames) are not in this receipt; their cost is **U** (needs the RC74 stats tag receipts or a draw-time compile receipt).

### P2. The corpus
- R the offline compiler corpus is 215 compute shaders (CHANGES `ADDRESS-FOLD` row: "corpus 215 compute shaders: 73 folded kept, 30 rejected").
- I At the host median 2.25 ms that is about 0.5 s median-weighted, but the sum is dominated by the tail (GM: max 198 ms host); expect about 2 s host, 4 s with compile-twice. A warm cache would let corpus regression runs skip compiles only if keyed identically, which is not wanted for a compiler test (tests must compile); the cache must be disabled for compiler tests (I).

### P3. What a warm cache leaves
- I per compute PSO: hash of the DXIL (BLAKE3 over a few to tens of KB: microseconds) + key assembly + one GetValue (two with the size query) + validate + BO allocate + copy of the binary (largest GM binary about 25 KB: C0 `bdb1944a`, 24.5 KB per memory note `metal-oracle`). Estimate 0.1-1 ms each, i.e. **20-200 ms total CPU for GM's 192**, spread across the same threads; versus 8.8 s CPU / 1.76 s wall now. **U** until measured: D3DSCache read latency on the guest disk (ANS-direct SSD).
- I with a Mesa-level key (nir_blake3) instead, the DXIL->NIR front end and the preprocessing passes stay on every start; their share of the 19.5 ms median is **U** (measure with the N6 prefix-cut diagnostic or a split receipt).

---

## RECOMMENDATION

### D1. Design: runtime shader-cache callbacks, keyed at the D3D compile boundary
1. Offer `D3D12DDI_FEATURE_0021_SHADERCACHING` version 1 (we negotiate 0076 >= 0021: R `WDK:4239`, `STD/d3d12/agx_d3d12_ddi.cpp:255`), accept `EnableExtendedFeature(SHADERCACHING, 1)`, and keep the `D3D12DDI_SHADERCACHE_CALLBACKS_0021` given to `SetExtendedFeatureCallbacks(TABLE_TYPE 10)` per device. Do not offer `DriverManagedShaderCachePresent` (needs 0080, and it is for a private store).
2. Lookup in `CompileCompute` / `CompileGraphics` (eager at CreatePipelineState, where `hRTPSO` is in hand). Value = the finished compiled object (AGX binary + `agx_shader_info` + our D3D-side binding/push/root-view metadata needed to rebuild `pso->compute` without NIR). On a hit, rebuild the BO and state; on a miss, compile as today and `StoreValue`.
3. Later, second level for draw-time graphics variants: Mesa's own `agx_disk_cache_store/retrieve` at `agx_get_shader_variant` with `screen->disk_cache` backed by the same callbacks, either via `disk_cache_set_callbacks` with a Windows-safe `disk_cache` stub (no directory/queue) or a small direct adapter. U: whether the callbacks are legal with a PSO's `hRTPSO` outside `CreatePipelineState` (at draw time); if not, keep draw-time variants uncached or pre-compile the likely variant at creation.

Why not the alternatives:
- Port Mesa's disk_cache to Win32 files: the whole OS layer (mmap index, flock, dirent, pwd, rename semantics) is POSIX and upstream has not done it (R M3); we would own location, locking, eviction, cleanup, UWP/AppContainer write access, and would have to declare it via 0080 to be a documented driver-managed cache. More code, more risk, no benefit over D3DSCache.
- UMD-private files under a runtime-provided per-user directory: there is no DDI that hands the driver a directory (R: nothing in WDK); `%LOCALAPPDATA%` is not writable from AppContainer apps (I). Same ownership burden as above.
- Mesa-level key only: keeps the front end on every start (P3) and cannot see D3D-side inputs (root signature projection) that live outside NIR.

### D2. Key (driver-built; the runtime's `pPrecomputedHash` is a 16-byte digest of the same key)
Hash with BLAKE3 (already in our Mesa); store the full key bytes in `pKey`, a 16-byte truncation in `pPrecomputedHash`:
- format version of our value layout (bump on any layout change);
- **driver build identity**: a build id baked into the UMD at build time (git commit of the tree + dirty diff hash + Mesa projection hash, the same values the package manifest records) and the UMD's own VERSIONINFO/DriverVer; not a file timestamp (upstream's Windows fallback, R `disk_cache_os.c:45-78`, is too weak);
- GPU identity: chip (G13G) and anything the compiler reads from `dev.params` (e.g. core count/config if used);
- stage and the DXIL/DXBC token bytes (full hash, not the runtime `ShaderCodeHash` alone), IO signatures for graphics;
- the root-signature projection actually consumed (`root_views`, binding limits `AGX_D3D12_*_SLOTS`), robustness mode, and every PSO field the compile reads (stream output, sample count, formats where the FS epilogue/key depends on them);
- **compile configuration vector**: one struct filled once per process from every compile-affecting switch (`APPLE_AGX_D3D_ADDRESS_FOLD` and the fold's decision rule version, LATENCY_SCHED, LOCAL_LOAD_SCHED, RA_*, REMAT_INPUTS, SHARED_*_VECTORIZE, D3D_LICM*, LOAD_RUNS, BUFFER_BRANCHES, CRAWL_*, SRV_SSBO, ROOT_BOUNDS, `ASAHI_MESA_DEBUG`, ...). Rule: any diagnostic switch (`DIAG_CUT`, `SHADER_DUMP*`, `SHADER_TRACE`, `SHADER_NIR`, `ROBUST_DIAG`) disables the cache entirely, as upstream does for debug flags (R `agx_disk_cache.c:206`).
- Address fold: the compile-twice *decision* need not be keyed separately (it is a deterministic function of input + config); key the switch and the rule version, cache the chosen binary.

### D3. Invalidation and validation
- I Invalidation is by key: a new driver build changes the build id, so old entries are never hit and age out with D3DSCache cleanup. U: whether the runtime also partitions the implicit cache by driver version/adapter (the spec's DRIVER_VERSIONED wording is for app sessions); do not rely on it.
- Value header: magic, value format version, full key digest (repeat), payload length, payload checksum (BLAKE3 or CRC32). Any mismatch, short read, or deserialization failure = miss -> compile -> StoreValue over it. Never fail PSO creation because of the cache.
- An opt-out switch (`APPLE_AGX_D3D12_SHADER_CACHE=0`) for A/B and for compiler tests; compiler tests and corpus runs set it.

### D4. Correctness risks
- Missing key input -> silent wrong binary on a later run (the dominant risk): mitigate with the single config vector, a debug "verify" mode (on hit, also compile and compare bytes; receipt on mismatch), and the diagnostic-switch kill rule.
- Value must not carry addresses: the binary is uploaded into a fresh BO; any pointer/VA/descriptor address in the metadata must be re-derived (I: Asahi's value has none, R `agx_disk_cache.c:53-83`; our D3D-side metadata must be checked).
- Callback reentrancy/threading: GM creates PSOs on 9 threads; keep no global lock across the callbacks.
- Disk-space/cleanup: the OS owns it with the callback path (R spec "can be cleared by disk cleanup").
- Graphics draw-time variants remain uncached in step 1 (scored-frame stalls stay until step 3).

### D5. Smallest checkpoint
1. Offline: unit test that serialize(compiled) -> deserialize -> byte-identical binary and metadata for the 215-shader corpus; a key-sensitivity test (flip each config switch -> different key); corrupt-value test -> miss.
2. One-variable hardware check (feature offered + callbacks used, compute only, default config): run GM twice in the same standing guest. Pass: receipts show `EnableExtendedFeature(SHADERCACHING,1)` and `SetExtendedFeatureCallbacks(10)` on the first run; run 1 = misses + stores; run 2 = 192 compute hits with eager compute sum < 0.3 s (from 8.8 s), per-tag binary hash identical to run 1 (verify receipt), GM score and image unchanged; `CheckFeatureSupport(D3D12_FEATURE_SHADER_CACHE)` reports AUTOMATIC_DISK_CACHE. Fail: no Enable call (runtime does not use the feature: re-read the spec), hits with differing binaries (key gap), or a score change.
Recovery: the feature is off with the opt-out switch; the package rollback is the standing accepted package.

---

## WHAT IS STILL UNKNOWN
- U Whether the D3D12 runtime on 26100 actually enables `SHADERCACHING` for a driver that lists it, and on which interfaces; where it stores entries (`%LOCALAPPDATA%\D3DSCache` is unverified here); its size limit and eviction for the implicit driver cache; whether it adds a driver-version/adapter partition.
- U The miss HRESULT of `pfnShaderCacheGetValueCb`, and whether the callbacks may be called outside `CreatePipelineState` (draw time) or from threads other than the creating one.
- U What `D3D12_FEATURE_SHADER_CACHE` returns today on our driver (expected SINGLE_PSO|LIBRARY; probe it).
- U The front-end (DXIL->NIR + preprocessing) share of the per-PSO compile time, which decides how much a Mesa-level (nir_blake3) cache would leave.
- U The draw-time graphics variant compile cost in GM and in games (not in `measure-d3d12-pso-eager`).
- U The 1.26 s graphics PSO (row 230 of the EXP3022 receipt list): a one-time init inside it or a real compile.
- U D3DSCache read latency on the guest's ANS-direct disk (sets the warm-start floor in P3).
- U macOS cache key composition and exact location (inferred from the captured directory layout only).

## Architect review (plan row B22, 7b0a1ffb4): order, the address-fold question, security
**Order of work** (behind the fold A/B package, C2 result handling and the K48MUT3 follow-up):
1. A probe-only diagnostic build, run under its own experiment ID. It only accepts D3D12DDI_FEATURE_0021, keeps the callbacks, does one dummy Store and one Get, and writes receipts for:
   - whether the 26100 runtime offers 0021 to us at all;
   - what a Get on an absent key returns;
   - which threads and which DDIs invoke the callbacks.
   Nothing is compiled into the cache.
2. Then the cache itself. Offline tests come first, on the 215-shader corpus: round trip, key sensitivity per field, corrupt value = miss, verify mode. After that, the GM-twice checkpoint.

**Address fold and the static predicate (item 3).**
- The fold decision and the fold rule version go into the compile-config struct from the start. The cached value is the binary the compile-twice rule kept, so a warm run pays nothing for compile-twice. (I)
- Cold runs still pay it: first start after install, after a driver update (the build id changes the key), and after cache eviction or cleanup. Test and corpus compiles pay it too, because the cache is off for them.
- So the cache removes the per-run cost but not the cold-start cost. The static device-address predicate stays worthwhile if it reproduces the kept set exactly. Without it, compile-twice remains correct and its cost moves to cold starts only. (I)

**Security (corrected after architect review).** Cached values are executable GPU code, loaded from disk.

Threat model, stated plainly:
1. **Same-user code.** Any process running as this user can already run arbitrary code as this user, including arbitrary D3D12 work. Out of scope.
2. **Another user, or a lower-integrity process of this user, writing into this user's cache.** This is the case to settle. The answer depends on where the runtime's D3DSCache lives and on its ACL and integrity label, not on any check we add.
   - (U) To be read from Microsoft documentation and on the guest: the path; `icacls` on the directory and its files, including the mandatory integrity label; whether a low-integrity process can write it.
   - (I) A directory under the user's %LOCALAPPDATA% inherits a user-only ACL at medium integrity. Windows' "no write up" policy would then block low-integrity writers. If the guest confirms this, case 2 is closed by the OS.
   - If the guest shows the directory is writable by others or by low integrity, the cache must not be enabled until the location is fixed.
3. **Stale or foreign-build values, disk corruption.** The header holds magic, format version, the full key digest (build id included) and the length. An ordinary strong hash (BLAKE3 or SHA-256) covers header and payload. A mismatch is a miss and triggers a compile.

**The MAC is dropped.** Its key would sit in the driver binary, which every local user can read. Under this model it authenticates nothing against case 2's attacker, who can read that binary. Against case 3 the plain strong hash does the same job. Keeping it would claim protection the design does not have.

**The real execution boundary is the structural validator.** A cached binary is used only if it passes every bound our own compile path guarantees: code size, preamble/main offsets, register and preamble-register counts, push ranges, rodata base and size, shared-memory size, and texture/sampler state counts against the PSO's layout. Anything else is a miss and triggers a compile.

**Can a structurally valid hostile binary reach state that a compiled shader cannot?**
- (I) The application can already run arbitrary shaders through the API. It can also aim root descriptors at any 64-bit GPU VA of its own address space: root UAV and SRV addresses are app-supplied and unguarded. So arbitrary loads and stores inside the process's GPU VA space are already reachable through compiled code. A cached binary adds nothing there.
- (U) What a raw binary could reach that our compiler never emits:
  - (a) GPU VA mappings in the process's UAT context that are not app allocations: driver-internal or kernel-visible structures mapped into the user context, such as owner/shared regions, ring or doorbell pages, firmware-visible buffers. This needs a review of what our KMD maps into each user context and with what permissions.
  - (b) special or uniform registers our compiler never reads, e.g. uniforms beyond the pushed range. Whether they hold another launch's data needs the hardware/firmware model.
  - (c) instruction encodings our compiler never emits, which could fault or hang the GPU. This is no worse than an app's infinite loop under TDR, but needs the recovery path to hold.
- Until (a) is reviewed and shows nothing kernel-visible writable from a user context, the claim "no worse than the API" is not made. (a) is a prerequisite of the cache, alongside the D3DSCache ACL check for case 2.
