# Vulkan driver for Windows (Honeykrisp)

Builds Mesa's Honeykrisp (`src/asahi/vulkan`) from the pinned Mesa commit as a
Windows ICD. Present state: memory, GPU mappings and sync objects over WDDM ran on
the J313 (EXP3300). Compute submission is written and tested against a model of the
D3DKMT calls and with the parser of the kernel driver, **not yet on the GPU**. Render
submission does not exist and is refused. `AGX_VK_DEVICE` selects the device: `wddm`
the AppleAgx adapter, `stub` host memory only, unset no device. `AGX_VK_SUBMIT`
selects what a compute submission does: unset it fails, `check` asks the kernel driver
and does not send the job, `compute` sends it.
One VkDevice at a time in a process, because Windows gives a process one GPU
address space and the driver uses fixed addresses. Sparse binding is off.

- `scripts/prepare-honeykrisp.py`: pristine Mesa to a Windows source tree; all
  edits to Mesa are listed there and checked against `upstream.lock.json`.
- `win32/`: the kernel layer behind the Asahi DRM UAPI: `agx_win32_kernel.c`
  (checks, handles, bindings), `agx_win32_submit.c` (a compute command as the
  envelope of the kernel driver), `agx_win32_sync.c` (DRM syncobjs as points of one
  monitored fence), two backends, and the headers that route libdrm and mmap
  calls to it.
- `scripts/pregenerated-clc.py`, `pregenerated.lock.json`: the OpenCL C shader
  outputs, made once with the tools of the same commit, instead of LLVM.
- `scripts/build-honeykrisp.ps1`: meson and ninja for arm64 or x64.
- `tests/icd_smoke.c`: loads the DLL as the Vulkan loader does.
- `tests/wddm_test.c`: the WDDM backend and the sync objects against a model of the
  D3DKMT calls, with every single call failing once. Runs on any Windows.
- `tests/kernel_smoke.c`: 1000 real memory and mapping cycles without Vulkan.
- `tests/run-steps.ps1`: the series for the guest; stops at the first failure.

Licence: Mesa is MIT (recorded in `../mesa-source.lock.json`);
Honeykrisp, libasahi, poly, the Vulkan runtime and WSI files carry MIT terms, as
does `drm-uapi/asahi_drm.h`. `vk.xml` and the Vulkan headers are Apache-2.0 OR MIT.
The files here are original; no Linux kernel source is used.
