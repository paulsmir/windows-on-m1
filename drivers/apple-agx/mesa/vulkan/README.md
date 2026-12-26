# Vulkan driver for Windows (Honeykrisp)

Builds Mesa's Honeykrisp (`src/asahi/vulkan`) from the pinned Mesa commit as a
Windows ICD. Present state: memory, GPU mappings and sync objects over WDDM ran on
the J313 (EXP3300), and so did one compute job and one render. The copy after that
render hung the GPU (EXP3322): a 64-bit constant written with `ul` lost its bit on
Windows, and a preshader took a descriptor offset from a register nobody had written.
That is corrected and tested on a host only, **not yet on the GPU**. `AGX_VK_DEVICE` selects the device: `wddm` the
AppleAgx adapter, `stub` host memory only, unset no device. `AGX_VK_SUBMIT` selects
what a submission does: unset it fails, `check` asks the kernel driver and does not
send the job, `compute` sends compute jobs only, `render` sends both.
The kernel driver renders one layer, so the device reports `maxFramebufferLayers` 1
and no multiview; Vulkan asks for more. Blits and resolves of several layers become
one render for each layer. A render with stencil alone, or with a depth buffer smaller
than a colour target, needs a kernel driver with `AGX_WIN32_DEVICE_FEATURE_FREE_DEPTH`;
without it this layer refuses the render (device lost). A colour target 0 smaller than
the render (another attachment is larger) is still refused by the builder, step 15.
`AGX_VK_INSPECT=1` (off by default, the guest series sets it) reads the streams, the
pipelines and the preshaders of every compute job and render before Windows gets the
job, and refuses one that uses a register, uniform or state nobody has set, or an
address that is not mapped. What it cannot know, because the CPU never mapped the
memory or an earlier GPU job may still write it, is counted as not checked and goes
through; the counts are printed when the device closes. It disassembles under the lock
of the device, so it is slow.
One VkDevice at a time in a process, because Windows gives a process one GPU
address space and the driver uses fixed addresses. Sparse binding is off.

- `scripts/prepare-honeykrisp.py`: pristine Mesa to a Windows source tree; all
  edits to Mesa are listed there and checked against `upstream.lock.json`. The build
  stops at a shift too wide for its type and at an enumerator of more than 32 bits
  (`../scripts/enum-value-suppressions.txt` names the headers with a harmless bit 31).
- `win32/`: the kernel layer behind the Asahi DRM UAPI: `agx_win32_kernel.c`
  (checks, handles, bindings), `agx_win32_submit.c` (a command as the envelope
  of the kernel driver), `agx_win32_judge.c` (the parser and the job builder of the
  kernel driver, asked before each render), `agx_win32_inspect.c` (a diagnostic, below), `agx_win32_sync.c` (DRM syncobjs as points of one
  monitored fence), two backends, and the headers that route libdrm and mmap
  calls to it.
- `scripts/pregenerated-clc.py`, `pregenerated.lock.json`: the OpenCL C shader
  outputs, made once with the tools of the same commit, instead of LLVM.
- `scripts/build-honeykrisp.ps1`: meson and ninja for arm64 or x64.
- `tests/icd_smoke.c`, `icd_smoke_draw.h`: loads the DLL as the Vulkan loader does;
  runs compute jobs or draws.
- `tests/wddm_test.c`: the WDDM backend and the sync objects against a model of the
  D3DKMT calls, with every single call failing once. Runs on any Windows.
- `tests/kernel_smoke.c`: 1000 real memory and mapping cycles without Vulkan.
- `tests/blit_layers_test.py`: the split of a blit into layers, against the layered
  formula of Mesa; host only.
- `tests/run-steps.ps1`: the series for the guest; stops at the first failure.
- `tests/hang-receipts.ps1`: the driver switches it needs, on before and off after.

Licence: Mesa is MIT (recorded in `../mesa-source.lock.json`);
Honeykrisp, libasahi, poly, the Vulkan runtime and WSI files carry MIT terms, as
does `drm-uapi/asahi_drm.h`. `vk.xml` and the Vulkan headers are Apache-2.0 OR MIT.
The files here are original; no Linux kernel source is used.
