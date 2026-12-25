# Vulkan driver for Windows (Honeykrisp)

Builds Mesa's Honeykrisp (`src/asahi/vulkan`) from the pinned Mesa commit as a
Windows ICD. Present state: **no GPU access**. The kernel layer is a stub; a
device appears only with `AGX_VK_STUB_DEVICE=1` and every submission fails.

- `scripts/prepare-honeykrisp.py`: pristine Mesa to a Windows source tree; all
  edits to Mesa are listed there and checked against `upstream.lock.json`.
- `win32/`: the kernel layer behind the Asahi DRM UAPI, and the headers that
  route libdrm and mmap calls to it.
- `scripts/pregenerated-clc.py`, `pregenerated.lock.json`: the OpenCL C shader
  outputs, made once with the tools of the same commit, instead of LLVM.
- `scripts/build-honeykrisp.ps1`: meson and ninja for arm64 or x64.
- `tests/icd_smoke.c`: loads the DLL as the Vulkan loader does.

Licence: Mesa is MIT (recorded in `../mesa-source.lock.json`);
Honeykrisp, libasahi, poly, the Vulkan runtime and WSI files carry MIT terms, as
does `drm-uapi/asahi_drm.h`. `vk.xml` and the Vulkan headers are Apache-2.0 OR MIT.
The files here are original; no Linux kernel source is used.
