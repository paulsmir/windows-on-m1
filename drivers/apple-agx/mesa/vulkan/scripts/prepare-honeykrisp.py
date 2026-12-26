"""Project the pinned Mesa source into a tree that builds Honeykrisp on Windows.

  prepare-honeykrisp.py --mesa PRISTINE --output NEW_DIRECTORY

The pristine tree is only read. Every changed file is listed here with the
SHA-256 of its upstream text (LF line ends) and exact replacements; a different
upstream or a missing anchor stops the run. The compiler overlays are the ones
the D3D and OpenGL drivers already use (../../windows-overlay).
"""
import argparse
import hashlib
import json
import re
import runpy
import shutil
from pathlib import Path

HERE = Path(__file__).resolve().parent
VULKAN = HERE.parent
OVERLAY = VULKAN.parent / 'windows-overlay'

# Not read by a Vulkan-only asahi configure; leaves the projection small.
SKIP = {
    'src': {'amd', 'broadcom', 'etnaviv', 'freedreno', 'gfxstream', 'imagination',
            'intel', 'kosmickrisp', 'microsoft', 'nouveau', 'panfrost', 'egl', 'glx',
            'loader', 'gbm', 'rusticl'},
    'src/gallium': {'drivers', 'frontends', 'targets', 'winsys', 'tests', 'tools'},
    '.': {'.git', '.gitlab-ci', '.ci-farms', '.ci-farms-disabled', 'docs', 'android'},
}

# src/meson.build names these as include directories in every configuration.
EMPTY = ('src/amd/common/nir', 'src/amd/vulkan/bvh', 'src/amd/vulkan/tools',
         'src/gallium/frontends', 'src/gallium/drivers/llvmpipe')

# %m is a glibc conversion; the UCRT stops the process on it. close() on a
# token of the kernel layer would do the same.
PERCENT_M = (re.compile(r'(?:: | )?%m'), '')
CLOSE = (re.compile(r'(?<![\w>.])close\('), 'agx_win32_close(')
MUTEX = [(re.compile(r'\bpthread_mutex_(lock|unlock)\('), r'simple_mtx_\1(')]
# vk_image::drm_format_mod exists only on DRM systems; hk reads it everywhere and
# the runtime sets it to INVALID, which is the value Windows needs.
IMAGE_MODIFIER = (re.compile(r'#if DETECT_OS_LINUX \|\| DETECT_OS_BSD\n'), '#if 1\n')

# Sparse binding repeats the zero and scratch pages, one kernel call per page.
NO_SPARSE = ['sparseBinding', 'sparseResidencyAliased', 'sparseResidencyImage2D',
             'sparseResidencyBuffer']

# The layer under win32/, and the driver's own description of an allocation.
# abi/apple_agx_g4_submit is the KMD's parser: the stub backend judges with it.
WIN32_SOURCES = ('agx_win32_kernel', 'agx_win32_vm', 'agx_win32_sync', 'agx_win32_submit',
                 'agx_win32_judge', 'agx_win32_inspect',
                 'agx_win32_backend_stub', 'agx_win32_backend_wddm',
                 'agx_win32_module', 'abi/render_allocation', 'abi/apple_agx_g4_submit',
                 # the builder of the firmware job, with its template
                 'abi/apple_agx_g4_builder', 'abi/apple_agx_render_template.generated',
                 'abi/apple_agx_render_template_rebase', 'abi/apple_agx_render_template_vm_slot',
                 'abi/apple_agx_relocation', 'abi/apple_agx_exp208_adapter')
# The kernel driver's own checks, for the model in tests/wddm_test.c.
TEST_SOURCES = {'wddm_test': ['abi/render_win32_transport.c']}
ABI = ('shared/include/j313_agx_g2.generated.h', 'shared/include/apple_agx_state.h',
       'shared/include/apple_agx_win32_abi.h',
       'shared/include/apple_agx_win32_device_info.h',
       'render-admission/include/render_allocation.h',
       'render-admission/include/render_win32_transport.h',
       'render-admission/src/render_allocation.c',
       'render-admission/src/render_win32_transport.c',
       'shared/include/apple_agx_g4_submit.h', 'shared/include/apple_agx_g4_preflight.h',
       'shared/include/apple_agx_g3_copy_abi.h',
       'shared/include/apple_agx_g3_copy_query_receipt.h',
       'shared/src/apple_agx_g4_submit.c', 'shared/include/apple_agx_g3_private_abi.h',
       'shared/include/apple_agx_g4_builder.h', 'shared/src/apple_agx_g4_builder.c',
       'shared/include/apple_agx_render_template.h',
       'shared/src/apple_agx_render_template.generated.c',
       'shared/include/apple_agx_render_template_rebase.h',
       'shared/src/apple_agx_render_template_rebase.c',
       'shared/include/apple_agx_render_template_vm_slot.h',
       'shared/src/apple_agx_render_template_vm_slot.c',
       'shared/include/apple_agx_relocation.h', 'shared/src/apple_agx_relocation.c',
       'shared/include/apple_agx_exp208_relocation.h',
       'shared/include/apple_agx_exp208_adapter.h', 'shared/src/apple_agx_exp208_adapter.c',
       'shared/include/apple_agx_backend_runtime.h', 'shared/include/apple_agx_firmware.h',
       'shared/include/apple_agx_submission.h')
# Rules that only the DDI bodies have. The model in tests/wddm_test.c repeats
# them; if one changes in the kernel driver, the projection stops here.
DDI_RULES = {
    'render-admission/src/allocation_windows.c': [
        '      (classId != 0u &&\n'
        '       (description->Size & (ADMISSION_ALLOCATION_ALIGNMENT - 1u)) != 0ULL) ||\n'],
    'shared/include/apple_agx_g13_compute_work.h': [
        '#define APPLE_AGX_G13_COMPUTE_PREEMPT_BYTES 0x7fa0u\n'],
    'render-admission/src/objects.c': [
        '      EngineAffinity != 1u ||\n',
        '      Device->ContextCount >= ADMISSION_OBJECT_MAX_CONTEXTS_PER_DEVICE)\n'],
    'render-admission/src/callbacks.c': [
        '        (ULONG)previousGeneration != win32Generation)\n'],
    'render-admission/src/gpuva_g3_windows.c': [
        # DxgkDdiEscape, the mappings
        '  if (args->Flags.Value) NQ_RETURN(5u, STATUS_INVALID_PARAMETER);\n',
        '  if (args->PrivateDriverDataSize != sizeof(q)) NQ_RETURN(7u, STATUS_INVALID_PARAMETER);\n',
        '       q.Reserved > APPLE_AGX_G3_NATIVE_QUERY_POOL_ONLY) &&\n',
        '  if (q.GpuVa & 0xffffULL) NQ_QUERY_RETURN(16u);\n',
        '  if (q.GpuVa >= (1ULL << 39)) NQ_QUERY_RETURN(17u);\n',
        '  if (q.AllocationBytes > MAXULONG) NQ_QUERY_RETURN(19u);\n',
        '  if ((HANDLE)device != args->hDevice) NQ_UNLOCK(38u);\n',
        '  q.AllocationBytes = allocation->Object.Description.Size;\n',
        '        pte->AllocationOffset != page - q.GpuVa) goto Output;\n'
        '    if ((q.Reserved',
        '  if (batch.Bytes != args->PrivateDriverDataSize) NQB_RETURN(61u, NULL, 0x2u);\n',
        '    if (query.Ready != 1u) {\n      batch.FailedIndex = i;\n',
        # DxgkDdiEscape, the envelope
        '      !args->pPrivateDriverData || args->PrivateDriverDataSize != sizeof(q))\n'
        '    return STATUS_INVALID_PARAMETER;\n'
        '  state = (ADMISSION_G3_STATE *)adapter->GpuvaG3State;\n',
        '      !q.PrivateBytes || q.PrivateBytes > sizeof(q.Private) ||\n'
        '      q.Ready || q.Status || q.ParseResult || q.Failure.Subsite ||\n',
        # the size of a scene, for the clusters of the GPU
        '  if (!AppleAgxG4SceneRequiredBytes(&render,state->PrivatePool.Clusters,required)) {',
        '      AppleAgxG4SceneHoldsRender(&r,\n',
        # DxgkDdiSubmitCommandVirtual
        '      AppleAgxG4IsTouch(Args->pDmaBufferPrivateData,\n'
        '                        Args->DmaBufferUmdPrivateDataSize))\n',
        '  if (args->DmaBufferUmdPrivateDataSize == sizeof(envelope) &&\n'
        '      args->DmaBufferPrivateDataSize >= sizeof(envelope)) {\n',
        '  if (kind == AppleAgxG4AccessCpuEnvelope)\n'
        '    return !write && AdmissionG4LogicalEnvelopeAccess(process, va, bytes);\n',
        # DxgkDdiEscape, the scene of a render
        '      !AdmissionG3PrivateCachedScene(p,args->hContext,&q) &&\n'
        '      p->Graph.JobInFlight)\n'
        '    {status=STATUS_DEVICE_BUSY;',
        '    if (q.Width || q.Height || q.UtileWidth || q.UtileHeight || q.Layers || q.Samples)\n',
        '    scene->ReleaseRequested=1u;\n',
        '    status=AdmissionG3PrivateReleaseScene(p,scene,&view) ? STATUS_SUCCESS : '
        'STATUS_DEVICE_BUSY;\n',
        '      q.Layers!=1u || (q.Samples!=1u && q.Samples!=2u && q.Samples!=4u) ||\n'
        '      q.UtileWidth>32u || q.UtileHeight>32u)\n',
        '    q.SceneId=q.SceneGeneration=scene->Storage.Generation;\n'
        '    RtlCopyMemory(q.Ranges,scene->Storage.Ranges,sizeof(q.Ranges));\n'
        '    context->',
        # the envelope of a render, asked for and submitted
        '        v3.Lease.ManagerGeneration != context->GpuvaG3PrivateManagerGeneration)\n',
        '        scene->ReleaseRequested || scene->Quarantined || scene->Queued ||\n'
        '        scene->Submitting || scene->Started) return STATUS_INVALID_PARAMETER;\n',
        '      r.UtileHeightPx==scene->Geometry.UtileHeightPx &&\n'
        '      r.Layers==scene->Geometry.Layers &&\n',
        '      !view.AttachmentCount || view.AttachmentCount > APPLE_AGX_G4_MAX_ATTACHMENTS)\n',
        '  if (!AdmissionG4ResolveOutput(process, &color, &local, &packet)) {\n'
        '    q->Failure.Subsite = AppleAgxG4FailureOutput;\n'],
    'shared/src/apple_agx_g4_builder.c': ['  G4_REFUSE(5u, render.Layers != 1u);\n'],
}

NO_WINDOWS_EXTENSIONS = [
    # file descriptors and dma-buf
    'KHR_external_fence_fd', 'KHR_external_memory_fd', 'KHR_external_semaphore_fd',
    'EXT_external_memory_dma_buf', 'EXT_image_drm_format_modifier',
    'EXT_physical_device_drm', 'EXT_queue_family_foreign',
    # mmap(MAP_FIXED) over a kernel mapping
    'EXT_map_memory_placed',
    # needs a GPU/CPU clock pair from the kernel layer
    'KHR_calibrated_timestamps', 'EXT_calibrated_timestamps',
]

# Binds part of an allocation at a fixed address, which the KMD cannot prove.
NO_REPLAY = ['bufferDeviceAddressCaptureReplay', 'bufferDeviceAddressCaptureReplayEXT']

CHANGES = {
    'meson.build': {
        'replace': [
            ("  with_gallium_asahi,\n  with_asahi_vk,\n",
             "  with_gallium_asahi,\n")],  # with_vdrm: no virtio on Windows
        'region': ('with_vdrm = [', ']'),
    },
    'src/vulkan/runtime/meson.build': {
        'replace': [
            ("if dep_libdrm.found()\n  vulkan_lite_runtime_files",
             "if dep_libdrm.found() or with_asahi_vk\n  vulkan_lite_runtime_files")],
    },
    'src/util/u_sync_provider.h': {
        'replace': [
            ("static inline struct util_sync_provider *\nutil_sync_provider_drm(int drm_fd)\n"
             "{\n   return NULL;\n}",
             "struct util_sync_provider *agx_win32_sync_provider(int fd);\n"
             "static inline struct util_sync_provider *\nutil_sync_provider_drm(int drm_fd)\n"
             "{\n   return agx_win32_sync_provider(drm_fd);\n}")],
    },
    'src/vulkan/runtime/vk_drm_syncobj.c': {
        'replace': [
            ('#include <sched.h>\n', ''),
            ('#include "util/libsync.h"\n',
             '#include "c11/threads.h"\n'
             '#define sched_yield thrd_yield\n'
             '/* No sync files on Windows: exports fail before a merge is reached. */\n'
             '#define sync_merge(name, a, b) (-1)\n')],
        'regex': [PERCENT_M, CLOSE],
    },
    'src/asahi/lib/meson.build': {
        'replace': [
            ("  'agx_device_virtio.c',\n",
             ''.join(f"  '../win32/{name}.c',\n" for name in WIN32_SOURCES)),
            ("  link_with: [libasahi_decode, libvdrm, libpoly_nir],",
             "  link_with: [libasahi_decode, libpoly_nir],"),
            ("[inc_asahi, inc_virtio_gpu, inc_virtio_vdrm]",
             "[inc_asahi, inc_virtio_gpu, include_directories('../../virtio/vdrm', '../win32/abi')]"),
            ("if with_tests\n  test(\n    'libasahi_tests',",
             f"foreach name, extra : {{'kernel_smoke' : [], 'wddm_test' : {TEST_SOURCES['wddm_test']}}}\n"
             "  sources = ['../win32/tests/' + name + '.c']\n"
             "  foreach file : extra\n    sources += '../win32/' + file\n  endforeach\n"
             "  executable(\n    name, sources,\n"
             "    include_directories : [inc_asahi, include_directories('../win32', '../win32/abi')],\n"
             "    dependencies : [idep_mesautil], link_with : libasahi_lib,\n"
             "    build_by_default : false)\nendforeach\n\n"
             "if with_tests\n  test(\n    'libasahi_tests',")],
    },
    'src/asahi/vulkan/meson.build': {
        'replace': [
            ("    inc_virtio_vdrm,\n", "    include_directories('../../virtio/vdrm'),\n"),
            ("  link_whole : [libhk],\n  link_args: [ld_args_build_id],\n",
             "  link_whole : [libhk],\n  vs_module_defs : vulkan_api_def,\n"
             "  name_prefix : '',\n")],
    },
    'src/vulkan/runtime/vk_image.h': {'regex': [IMAGE_MODIFIER]},
    'src/vulkan/runtime/vk_image.c': {'regex': [IMAGE_MODIFIER]},
    'src/asahi/lib/agx_linker.h': {
        # MS bit-fields: a new declared type starts a new storage unit, and an
        # enum field is signed, so its top bit reads back negative (EXP1848).
        # Same edits as build-native-asahi-state.py.
        'replace': [
            ('struct agx_fs_epilog_link_info {', 'struct __attribute__((aligned(4))) agx_fs_epilog_link_info {'),
            *[(f'   enum {kind} {name}{" " * pad}: {bits};', f'   unsigned {name} : {bits}; /* enum {kind} */')
              for kind, name, pad, bits in (
                  ('pipe_blend_func', 'rgb_func', 10, 3),
                  ('pipe_blendfactor', 'rgb_src_factor', 3, 5),
                  ('pipe_blendfactor', 'rgb_dst_factor', 3, 5),
                  ('pipe_blend_func', 'alpha_func', 8, 3),
                  ('pipe_blendfactor', 'alpha_src_factor', 1, 5),
                  ('pipe_blendfactor', 'alpha_dst_factor', 1, 5),
                  ('pipe_advanced_blend_mode', 'op', 5, 8),
                  ('pipe_blend_overlap_mode', 'overlap', 1, 2))],
        ],
        'inside': [('struct __attribute__((aligned(4))) agx_fs_epilog_link_info {', '\n};',
                    '   unsigned ', '   uint8_t ')],
    },
    'src/asahi/vulkan/hk_shader.h': {
        'replace': [
            ('   enum tess_primitive_mode mode : 8;\n   enum gl_tess_spacing spacing  : 8;',
             '   uint8_t mode;    /* enum tess_primitive_mode */\n'
             '   uint8_t spacing; /* enum gl_tess_spacing */')],
    },
    'src/asahi/lib/agx_device.h': {
        'replace': [("   pthread_mutex_t bo_map_lock;", "   simple_mtx_t bo_map_lock;")],
    },
    'src/asahi/lib/agx_bo.c': {
        'replace': [
            ('#include "agx_bo.h"\n', '#include "agx_bo.h"\n#include "util/os_time.h"\n'),
            # An allocation is a multiple of 64 KiB: let the driver see and map all of it.
            ("   size = ALIGN_POT(size, AIL_PAGESIZE);\n   align = MAX2(align, AIL_PAGESIZE);\n",
             "   size = ALIGN_POT(size, 0x10000);\n   align = MAX2(align, 0x10000);\n")],
        'regex': [*MUTEX, (re.compile(r'clock_gettime\(CLOCK_MONOTONIC, &time\)'),
                           'timespec_from_nsec(&time, os_time_get_nano())')],
    },
    'src/asahi/lib/agx_device.c': {
        'replace': [
            ('#include "agx_device_virtio.h"\n', ''),
            ('#include "drm-uapi/dma-buf.h"\n', ''),
            ('#include "util/os_mman.h"\n',
             '#include <sys/mman.h>\n#define os_mmap mmap\n'),
            ("   if (dev->is_virtio) {\n"
             "      return agx_virtio_simple_ioctl(dev, cmd, req);\n"
             "   } else {\n"
             "      return drmIoctl(dev->fd, cmd, req);\n"
             "   }\n",
             "   return drmIoctl(dev->fd, cmd, req);\n"),
            ("      bo->size = lseek(fd, 0, SEEK_END);",
             "      bo->size = 0; /* no dma-buf on Windows; the import fails above */"),
            ("      bo->prime_fd = os_dupfd_cloexec(fd);", "      bo->prime_fd = fd;"),
            ("   return os_dupfd_cloexec(bo->prime_fd);", "   return bo->prime_fd;"),
            ("      if (dev->is_virtio) {\n"
             "         bo->uapi_handle = vdrm_handle_to_res_id(dev->vdrm, bo->handle);\n"
             "      } else {\n"
             "         bo->uapi_handle = bo->handle;\n"
             "      }\n",
             "      bo->uapi_handle = bo->handle;\n"),
            ("   pthread_mutex_init(&dev->bo_map_lock, NULL);",
             "   simple_mtx_init(&dev->bo_map_lock, mtx_plain);"),
            # The top of the window belongs to the KMD, see agx_win32_kernel.h.
            ("   util_vma_heap_init(&dev->usc_heap, dev->shader_base, shader_size);",
             "   assert(dev->shader_base == AGX_WIN32_USC_BASE);\n"
             "   util_vma_heap_init(&dev->usc_heap, dev->shader_base + AGX_WIN32_USC_FIRST,\n"
             "                      shader_size - AGX_WIN32_USC_FIRST - AGX_WIN32_USC_PRIVATE_TOP);"),
            # The KMD proves whole allocations at 64 KiB addresses. The zero page
            # and the scratch page are neighbours, so one BO backs both.
            ('agx_bo_create(dev, 16384, 0, 0, "Zero page")',
             'agx_bo_create(dev, 0x10000, 0, 0, "Zero and scratch pages")'),
            ('      void *bo = agx_bo_create(dev, AIL_PAGESIZE, 0, 0, "Scratch page");\n'
             '      int ret = agx_bo_bind(dev, bo, AGX_SCRATCH_PAGE_ADDRESS, AIL_PAGESIZE, 0,\n',
             '      struct agx_bo *bo = dev->zero_bo;\n'
             '      const uint32_t rest = 0x10000 - AIL_PAGESIZE;\n'
             '      agx_bo_reference(bo);\n'
             '      int ret = agx_bo_bind(dev, bo, AGX_SCRATCH_PAGE_ADDRESS, rest, AIL_PAGESIZE,\n'),
            ("      memset(agx_bo_map(dev->scratch_bo), 0xCA, AIL_PAGESIZE);",
             "      memset((char *)agx_bo_map(bo) + AIL_PAGESIZE, 0xCA, rest);"),
            ("                     LIBAGX_PRINTF_BUFFER_SIZE, 0,\n",
             "                     0x10000 /* all of the BO */, 0,\n"),
            # Refused while another VkDevice has the address space of the process.
            ('      fprintf(stderr, "DRM_IOCTL_ASAHI_QUEUE_CREATE failed: %m\\n");\n      assert(0);\n',
             '      queue_create.queue_id = 0; /* the caller checks it */\n'),
        ],
        'between': [
            ("   /* DRM version check */\n", "   params_size = dev->ops.get_params(",
             "   dev->is_virtio = false;\n\n"),
            ("int\nagx_import_sync_file(", "void\nagx_debug_fault(",
             "int\nagx_import_sync_file(struct agx_device *dev, struct agx_bo *bo, int fd)\n"
             "{\n   return -1;\n}\n\n"
             "int\nagx_export_sync_file(struct agx_device *dev, struct agx_bo *bo)\n"
             "{\n   return -1;\n}\n\n"),
        ],
        'regex': [PERCENT_M, CLOSE, *MUTEX],
    },
    'src/asahi/vulkan/hk_device.c': {
        'replace': [
            ("   drmFreeDevice(&drm_device);\n   if (!succ)", "   if (!succ)"),
            ("   return vk_check_printf_status(&dev->vk, &dev->dev.printf);",
             "   if (agx_win32_lost(dev->dev.fd))\n"
             "      return vk_device_set_lost(&dev->vk, \"the GPU or its kernel driver failed\");\n"
             "   return vk_check_printf_status(&dev->vk, &dev->dev.printf);"),
        ],
        'between': [
            ("   drmDevicePtr drm_device = NULL;\n",
             '   dev->perftest = debug_get_flags_option("HK_PERFTEST"',
             "   dev->dev.fd = agx_win32_open();\n"
             "   if (dev->dev.fd < 0) {\n"
             "      result = vk_errorf(dev, VK_ERROR_INITIALIZATION_FAILED,\n"
             "                         \"failed to open the GPU\");\n"
             "      goto fail_init;\n"
             "   }\n\n"),
        ],
        'regex': [PERCENT_M, CLOSE],
    },
    'src/asahi/vulkan/hk_device_memory.c': {
        'between': [
            ("      VK_FROM_HANDLE(hk_device, dev, device);\n\n      void *err = mmap(",
             "   } else {\n      if (mem->bo->_map) {",
             "      return VK_ERROR_MEMORY_MAP_FAILED; /* no placed maps */\n"),
        ],
        'regex': [CLOSE],
    },
    # A compute stream starts as in agx_batch_init_state of the Gallium driver, which our
    # D3D and OpenGL jobs use: Honeykrisp flushes after each launch only, so the first
    # launch could meet old shaders and descriptors in the USC caches.
    'src/asahi/vulkan/hk_cmd_buffer.h': {
        'replace': [
            ("void hk_cs_init_graphics(struct hk_cmd_buffer *cmd, struct hk_cs *cs);\n",
             "void hk_cs_init_graphics(struct hk_cmd_buffer *cmd, struct hk_cs *cs);\n"
             "void hk_cs_init_compute(struct hk_cmd_buffer *cmd, struct hk_cs *cs);\n"),
            ("      if (!compute)\n         hk_cs_init_graphics(cmd, cs);\n",
             "      if (compute)\n         hk_cs_init_compute(cmd, cs);\n"
             "      else\n         hk_cs_init_graphics(cmd, cs);\n")],
    },
    'src/asahi/vulkan/hk_cmd_buffer.c': {
        'replace': [
            ("void\nhk_cs_init_graphics(",
             "void\nhk_cs_init_compute(struct hk_cmd_buffer *cmd, struct hk_cs *cs)\n"
             "{\n"
             "   struct hk_device *dev = hk_cmd_buffer_device(cmd);\n"
             "   uint8_t *map = cs->current;\n\n"
             "   agx_push(map, CDM_BARRIER, cfg) {\n"
             "      cfg.usc_cache_inval = true;\n"
             "      cfg.unk_5 = true;\n"
             "      cfg.unk_6 = true;\n"
             "      cfg.unk_8 = true;\n"
             "      cfg.unk_4 = dev->dev.params.num_clusters_total > 1 &&\n"
             "                  dev->dev.params.gpu_generation == 13;\n"
             "   }\n"
             "   cs->current = map;\n"
             "}\n\n"
             "void\nhk_cs_init_graphics(")],
    },
    'src/asahi/vulkan/hk_queue.c': {
        # upstream "XXX: don't trap"; hk_queue_submit marks the queue lost
        'replace': [
            # The end of a stream is the address of its terminate, as in agx_flush_compute
            # and in the jobs of our kernel driver.
            ("size_t len = cs->stream_linked ? 65536 /* XXX */ : (cs->current - cs->start);",
             "size_t len = cs->stream_linked ? 65536 /* XXX */\n"
             "                                  : (cs->current - cs->start) -\n"
             "                                       AGX_CDM_STREAM_TERMINATE_LENGTH;"),
            ('failed: %m\\n");\n      assert(0);\n', 'failed\\n");\n      return VK_ERROR_DEVICE_LOST;\n'),
            ("   queue->drm.virt_ring_idx = drm_priority + 1;\n",
             "   queue->drm.virt_ring_idx = drm_priority + 1;\n"
             "   if (!queue->drm.id) {\n"
             "      vk_queue_finish(&queue->vk);\n"
             "      return vk_errorf(dev, VK_ERROR_INITIALIZATION_FAILED,\n"
             "                       \"the GPU address space is not available\");\n"
             "   }\n")],
        # upstream ignores the result; a lost signal would hang its waiter
        'regex': [PERCENT_M, (re.compile(r'\n      (drmSyncobjTransfer\([^;]*\));'),
                              r'\n      if (\1)\n         return VK_ERROR_DEVICE_LOST;')],
    },
    'src/asahi/vulkan/hk_wsi.c': {
        'replace': [
            # GDI path of wsi_common_win32: no D3D12 queue behind this device yet
            ("{.sw_device = false}", "{.sw_device = true}"),
            ("supports_modifiers = true", "supports_modifiers = false")],
    },
    'src/asahi/vulkan/hk_physical_device.h': {
        'replace': [
            ("VkResult hk_create_drm_physical_device(struct vk_instance *vk_instance,\n"
             "                                       struct _drmDevice *drm_device,\n"
             "                                       struct vk_physical_device **pdev_out);",
             "VkResult hk_enumerate_win32_physical_devices(struct vk_instance *vk_instance);"),
            ("#if defined(VK_USE_PLATFORM_WAYLAND_KHR) || ",
             "#if defined(VK_USE_PLATFORM_WIN32_KHR) || defined(VK_USE_PLATFORM_WAYLAND_KHR) || ")],
    },
    'src/asahi/vulkan/hk_physical_device.c': {
        'replace': [
            ('#include <sys/stat.h>\n#include <sys/sysmacros.h>\n', ''),
            # A conformance claim belongs to a tested implementation; this port has none.
            (".conformanceVersion = (VkConformanceVersion){1, 4, 0, 0},",
             ".conformanceVersion = (VkConformanceVersion){0, 0, 0, 0},"),
            ("VkResult\nhk_create_drm_physical_device(struct vk_instance *_instance,\n"
             "                              drmDevicePtr drm_device,\n"
             "                              struct vk_physical_device **pdev_out)",
             "static VkResult\nhk_create_win32_physical_device(struct vk_instance *_instance, int fd,\n"
             "                                struct vk_physical_device **pdev_out)"),
            ("   pdev->render_dev = render_dev;\n", ""),
            ("   properties.drmHasRender = true;\n"
             "   properties.drmRenderMajor = major(render_dev);\n"
             "   properties.drmRenderMinor = minor(render_dev);\n\n", ""),
            ("   if (pdev->master_fd)\n      close(pdev->master_fd);\n\n"
             "   vk_free(&instance->vk.alloc, pdev);",
             "   vk_free(&instance->vk.alloc, pdev);"),
            ("void\nhk_physical_device_destroy(",
             "VkResult\nhk_enumerate_win32_physical_devices(struct vk_instance *instance)\n"
             "{\n"
             "   int fd = agx_win32_open();\n"
             "   if (fd < 0)\n"
             "      return VK_SUCCESS; /* no adapter: an empty list */\n\n"
             "   struct vk_physical_device *pdev;\n"
             "   VkResult result = hk_create_win32_physical_device(instance, fd, &pdev);\n"
             "   if (result == VK_ERROR_INCOMPATIBLE_DRIVER)\n"
             "      return VK_SUCCESS;\n"
             "   if (result == VK_SUCCESS)\n"
             "      list_addtail(&pdev->link, &instance->physical_devices.list);\n"
             "   return result;\n"
             "}\n\n"
             "void\nhk_physical_device_destroy("),
            ("VK_QUEUE_TRANSFER_BIT | VK_QUEUE_SPARSE_BINDING_BIT,", "VK_QUEUE_TRANSFER_BIT,")],
        'between': [
            ("   if (!(drm_device->available_nodes & (1 << DRM_NODE_RENDER)) ||",
             "   struct hk_physical_device *pdev =\n      vk_zalloc(", ""),
        ],
        'regex': [CLOSE] + [
            (re.compile(r'(\n      \.' + name + r' = )true,'), r'\1false,')
            for name in NO_WINDOWS_EXTENSIONS + NO_SPARSE + NO_REPLAY],
    },
    'src/asahi/vulkan/hk_instance.c': {
        'replace': [
            ('#include "util/build_id.h"\n', '#include "agx_win32_kernel.h"\n'),
            ("#ifdef VK_USE_PLATFORM_WAYLAND_KHR\n   .KHR_wayland_surface = true,",
             "#ifdef VK_USE_PLATFORM_WIN32_KHR\n   .KHR_win32_surface = true,\n#endif\n"
             "#ifdef VK_USE_PLATFORM_WAYLAND_KHR\n   .KHR_wayland_surface = true,"),
            ("   instance->vk.physical_devices.try_create_for_drm =\n"
             "      hk_create_drm_physical_device;\n",
             "   instance->vk.physical_devices.enumerate =\n"
             "      hk_enumerate_win32_physical_devices;\n")],
        'between': [
            ("   const struct build_id_note *note =\n", "   *pInstance = hk_instance_to_handle",
             "   static_assert(sizeof(instance->driver_build_sha) == 32);\n"
             "   if (!agx_win32_module_identity(instance->driver_build_sha)) {\n"
             "      result = vk_errorf(NULL, VK_ERROR_INITIALIZATION_FAILED,\n"
             "                         \"Failed to identify the driver module\");\n"
             "      goto fail_init;\n"
             "   }\n\n"),
        ],
    },
}

# Replaced whole by the files the D3D and OpenGL drivers use.
OVERLAID = ('src/asahi/compiler/agx_compiler.h', 'src/asahi/compiler/agx_pack.c',
            'src/util/lut.h')


LOST_BITS = (
    ('src/asahi/compiler/agx_pack.c',
     '((I->src[1].type == AGX_INDEX_IMMEDIATE) ? (1ul << 58) : 0)',
     '((I->src[1].type == AGX_INDEX_IMMEDIATE) ? (1ull << 58) : 0)'),
    ('src/asahi/compiler/agx_opcodes.h.py',
     'enum agx_immediate {\n% for i, imm in enumerate(immediates):\n'
     '   AGX_IMMEDIATE_${imm.upper()} = (1ull << ${i}),\n% endfor\n};\n',
     '% for i, imm in enumerate(immediates):\n'
     '#define AGX_IMMEDIATE_${imm.upper()} (1ull << ${i})\n% endfor\n'),
)


def read(path):
    return path.read_bytes().replace(b'\r\n', b'\n').decode('utf-8')


def digest(text):
    return hashlib.sha256(text.encode('utf-8')).hexdigest()


# What the KMD needs to know of a render and the Asahi UAPI does not say: which
# images it writes (include/agx_win32_kernel.h). Honeykrisp fills the list where
# it already looks at the attachments, and sends it right before the render.
# Besides that, only what our KMD cannot do is taken away.
RENDER_CHANGES = {
    'src/asahi/vulkan/hk_cmd_buffer.h': [
        ('#include "asahi/lib/agx_nir_lower_vbo.h"\n',
         '#include "asahi/lib/agx_nir_lower_vbo.h"\n#include "drm-uapi/asahi_drm.h"\n'),
        ("      struct hk_bg_eot partial;\n   } eot;\n};\n",
         "      struct hk_bg_eot partial;\n   } eot;\n\n"
         "   /* DRM_ASAHI_SET_FRAGMENT_ATTACHMENTS, see agx_win32_kernel.h */\n"
         "   struct drm_asahi_attachment attachments[HK_MAX_RTS + 2];\n"
         "   uint32_t attachment_count;\n};\n")],
    'src/asahi/vulkan/hk_cmd_draw.c': [
        ("VKAPI_ATTR void VKAPI_CALL\nhk_CmdBeginRendering(",
         "static void\n"
         "hk_add_attachment(struct hk_render_registers *cr, const struct hk_image *image,\n"
         "                  unsigned plane, uint32_t pixel_size_B)\n"
         "{\n"
         "   const struct ail_layout *layout = &image->planes[plane].layout;\n\n"
         "   assert(cr->attachment_count < ARRAY_SIZE(cr->attachments));\n"
         "   cr->attachments[cr->attachment_count++] = (struct drm_asahi_attachment){\n"
         "      .pointer = hk_image_base_address(image, plane) + layout->level_offsets_B[0],\n"
         "      .size = layout->size_B - layout->level_offsets_B[0],\n"
         "      .flags = pixel_size_B,\n"
         "   };\n"
         "}\n\n"
         "/* The images that a render writes, for the KMD (agx_win32_kernel.h) */\n"
         "static void\n"
         "hk_list_attachments(struct hk_rendering_state *render)\n"
         "{\n"
         "   struct hk_render_registers *cr = &render->cr;\n\n"
         "   for (uint32_t i = 0; i < render->color_att_count; i++) {\n"
         "      const struct hk_image_view *view = render->color_att[i].iview;\n"
         "      if (view) {\n"
         "         const struct hk_image *image =\n"
         "            container_of(view->vk.image, struct hk_image, vk);\n"
         "         const unsigned plane = view->planes[0].image_plane;\n"
         "         hk_add_attachment(\n"
         "            cr, image, plane,\n"
         "            util_format_get_blocksize(image->planes[plane].layout.format));\n"
         "      }\n"
         "   }\n\n"
         "   if (render->depth_att.iview) {\n"
         "      hk_add_attachment(cr,\n"
         "                        container_of(render->depth_att.iview->vk.image,\n"
         "                                     struct hk_image, vk), 0, 0);\n"
         "   }\n\n"
         "   if (render->stencil_att.iview) {\n"
         "      const struct hk_image *image = container_of(\n"
         "         render->stencil_att.iview->vk.image, struct hk_image, vk);\n"
         "      hk_add_attachment(cr, image, image->plane_count - 1, 0);\n"
         "   }\n\n"
         "   if (!cr->attachment_count) {\n"
         "      cr->attachments[cr->attachment_count++] = (struct drm_asahi_attachment){\n"
         "         .pointer = AGX_SCRATCH_PAGE_ADDRESS,\n"
         "         .size = AIL_PAGESIZE,\n"
         "      };\n"
         "   }\n"
         "}\n\n"
         "VKAPI_ATTR void VKAPI_CALL\nhk_CmdBeginRendering("),
        ("   render->cr.layers = layer_count;\n",
         "   render->cr.layers = layer_count;\n   hk_list_attachments(render);\n")],
    'src/asahi/vulkan/hk_queue.c': [
        ("static VkResult\nqueue_submit_looped(",
         "/* The attachments of a render belong to it and do not count as a command. */\n"
         "static uint32_t\n"
         "hk_skip_attachments(const uint8_t *cmdbuf, uint32_t offs)\n"
         "{\n"
         "   const struct drm_asahi_cmd_header *cmd = (const void *)(cmdbuf + offs);\n\n"
         "   return cmd->cmd_type == DRM_ASAHI_SET_FRAGMENT_ATTACHMENTS\n"
         "             ? offs + sizeof(*cmd) + cmd->size : offs;\n"
         "}\n\n"
         "static VkResult\nqueue_submit_looped("),
        ("         struct drm_asahi_cmd_header *cmd = (void *)(cmdbuf + offs);\n",
         "         offs = hk_skip_attachments(cmdbuf, offs);\n"
         "         struct drm_asahi_cmd_header *cmd = (void *)(cmdbuf + offs);\n"),
        ("         struct drm_asahi_cmd_header *cmd = (void *)(cmdbuf + base_offs);\n",
         "         struct drm_asahi_cmd_header *cmd =\n"
         "            (void *)(cmdbuf + hk_skip_attachments(cmdbuf, base_offs));\n"),
        ("         util_dynarray_append(&payload, header);\n",
         "         if (cs->type == HK_CS_VDM) {\n"
         "            const struct drm_asahi_cmd_header attachments = {\n"
         "               .cmd_type = DRM_ASAHI_SET_FRAGMENT_ATTACHMENTS,\n"
         "               .size = cs->cr.attachment_count * sizeof(cs->cr.attachments[0]),\n"
         "               .vdm_barrier = DRM_ASAHI_BARRIER_NONE,\n"
         "               .cdm_barrier = DRM_ASAHI_BARRIER_NONE,\n"
         "            };\n"
         "            util_dynarray_append(&payload, attachments);\n"
         "            util_dynarray_append_array(&payload, struct drm_asahi_attachment,\n"
         "                                       cs->cr.attachments,\n"
         "                                       cs->cr.attachment_count);\n"
         "         }\n\n"
         "         util_dynarray_append(&payload, header);\n")],
    # One layer: AdmissionGpuvaG3PrivateEscape (Layers != 1) and G4_REFUSE(5) of
    # apple_agx_g4_builder.c. Vulkan asks for more; the device says what is true.
    'src/asahi/vulkan/hk_physical_device.c': [
        (".maxFramebufferLayers = 2048,", ".maxFramebufferLayers = 1,"),
        ("      .KHR_multiview = true,\n", "      .KHR_multiview = false,\n"),
        ("      .multiview = true,\n", "      .multiview = false,\n")],
    # So the runtime's own renders must have one layer too: a blit or resolve of
    # several becomes one render for each. The source keeps its view; its layer
    # or slice comes from z_off, which moves by one destination layer.
    'src/vulkan/runtime/vk_meta_blit_resolve.c': [
        ("static void\ndo_blit(struct vk_command_buffer *cmd,\n",
         "static void\ndo_blit_layer(struct vk_command_buffer *cmd,\n"),
        ("         .viewType = vk_image_sampled_view_type(dst_image),\n",
         "         .viewType = vk_image_render_view_type(dst_image, 1),\n"),
        ("void\nvk_meta_blit_image(struct vk_command_buffer *cmd,\n",
         "static void\n"
         "do_blit(struct vk_command_buffer *cmd,\n"
         "        struct vk_meta_device *meta,\n"
         "        struct vk_image *src_image,\n"
         "        VkFormat src_format,\n"
         "        VkImageLayout src_image_layout,\n"
         "        VkImageSubresourceLayers src_subres,\n"
         "        struct vk_image *dst_image,\n"
         "        VkFormat dst_format,\n"
         "        VkImageLayout dst_image_layout,\n"
         "        VkImageSubresourceLayers dst_subres,\n"
         "        VkSampler sampler,\n"
         "        struct vk_meta_blit_key *key,\n"
         "        const struct vk_meta_blit_push_data *push,\n"
         "        const struct vk_meta_rect *dst_rect,\n"
         "        uint32_t dst_layer_count)\n"
         "{\n"
         "   const uint32_t base_layer = dst_subres.baseArrayLayer;\n\n"
         "   dst_subres.layerCount = 1;\n"
         "   for (uint32_t l = 0; l < dst_layer_count; l++) {\n"
         "      const uint32_t layer = dst_rect->layer + l;\n"
         "      struct vk_meta_blit_push_data layer_push = *push;\n"
         "      struct vk_meta_rect layer_rect = *dst_rect;\n\n"
         "      dst_subres.baseArrayLayer = base_layer + layer;\n"
         "      layer_push.z_off += layer * push->z_scale;\n"
         "      layer_rect.layer = 0;\n"
         "      do_blit_layer(cmd, meta,\n"
         "                    src_image, src_format, src_image_layout, src_subres,\n"
         "                    dst_image, dst_format, dst_image_layout, dst_subres,\n"
         "                    sampler, key, &layer_push, &layer_rect, 1);\n"
         "   }\n"
         "}\n\n"
         "void\nvk_meta_blit_image(struct vk_command_buffer *cmd,\n")],
}
for name, changes in RENDER_CHANGES.items():
    CHANGES.setdefault(name, {}).setdefault('replace', []).extend(changes)


def once(text, anchor, where):
    if text.count(anchor) != 1:
        raise SystemExit(f'{where}: anchor found {text.count(anchor)} times: {anchor[:70]!r}')
    return text.index(anchor)


def apply(text, change, where):
    for start, end, new in change.get('between', []):
        first = once(text, start, where)
        last = text.index(end, first)
        text = text[:first] + new + text[last:]
    for old, new in change.get('replace', []):
        begin, stop = 0, len(text)
        if 'region' in change:
            begin = once(text, change['region'][0], where)
            stop = text.index(change['region'][1], begin)
        part = text[begin:stop]
        once(part, old, where)
        text = text[:begin] + part.replace(old, new) + text[stop:]
    for start, end, old, new in change.get('inside', []):
        first = once(text, start, where)
        last = text.index(end, first)
        text = text[:first] + text[first:last].replace(old, new) + text[last:]
    for pattern, new in change.get('regex', []):
        text, count = pattern.subn(new, text)
        if not count:
            raise SystemExit(f'{where}: nothing matches {pattern.pattern}')
    return text


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--mesa', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--print-hashes', action='store_true')
    args = parser.parse_args()

    if args.print_hashes:
        names = [*CHANGES, *OVERLAID]
        print(json.dumps({'files': {name: digest(read(args.mesa / name)) for name in names}}, indent=2))
        return
    expected = json.loads((VULKAN / 'upstream.lock.json').read_text())['files']

    def ignore(directory, names):
        relative = Path(directory).relative_to(args.mesa).as_posix()
        return SKIP.get(relative, set()) & set(names)

    if args.output.exists():
        raise SystemExit('output exists: ' + str(args.output))
    shutil.copytree(args.mesa, args.output, ignore=ignore)

    for name, change in CHANGES.items():
        text = read(args.mesa / name)
        if digest(text) != expected[name]:
            raise SystemExit('upstream differs from the pin: ' + name)
        (args.output / name).write_bytes(apply(text, change, name).encode('utf-8'))

    for patch, name in (('agx-null-device.json', 'agx_compile.c'),
                        ('agx-spill-alloca.json', 'agx_spill.c')):
        spec = json.loads((OVERLAY / patch).read_text())
        text = read(args.mesa / 'src/asahi/compiler' / name)
        if digest(text) != spec['source_sha256']:
            raise SystemExit('upstream differs from the pin: ' + name)
        once(text, spec['old'], name)
        (args.output / 'src/asahi/compiler' / name).write_bytes(
            text.replace(spec['old'], spec['new']).encode('utf-8'))
    for name in OVERLAID:
        if digest(read(args.mesa / name)) != expected[name]:
            raise SystemExit('upstream differs from the pin: ' + name)
        shutil.copyfile(OVERLAY / Path(name).name, args.output / name)
    # The shared overlay leaves three enum bit-fields signed; the values 8, 5/7
    # and 2/3 then read back negative and spread over the instruction word.
    name = 'src/asahi/compiler/agx_compiler.h'
    text = read(args.output / name)
    for old, new in (('   enum agx_dim dim       : 4;', '   unsigned dim           : 4;'),
                     ('   enum agx_gather gather : 3;', '   unsigned gather        : 3;'),
                     ('   enum agx_interpolation interpolation : 2;', '   unsigned interpolation : 2;')):
        once(text, old, name)
        text = text.replace(old, new)
    (args.output / name).write_bytes(text.encode('utf-8'))
    # Two values that need 64 bits and lose them here, where long and an
    # enumerator have 32. Without bit 58 the preshader takes the offset of a
    # descriptor from a register that nothing writes (EXP3322, a hung GPU);
    # without bit 32 every subgroup reduction is an AND (EXP1306).
    for name, old, new in LOST_BITS:
        text = read(args.output / name)
        once(text, old, name)
        (args.output / name).write_bytes(text.replace(old, new).encode('utf-8'))
    # the same signed enum bit-fields in Mesa's shader_info; this projector checks its own hash
    project = runpy.run_path(str(VULKAN.parent / 'scripts/project-shader-info-abi.py'))['project']
    name = 'src/compiler/shader_info.h'
    (args.output / name).write_bytes(project(read(args.mesa / name).encode('utf-8')))
    for name in EMPTY:
        (args.output / name).mkdir(parents=True)
        (args.output / name / 'empty').write_text('')
    for name, rules in DDI_RULES.items():
        text = read(VULKAN.parent.parent / name)
        for rule in rules:
            once(text, rule, name)
    layer = args.output / 'src/asahi/win32'
    shutil.copytree(VULKAN / 'win32', layer)
    shutil.copytree(VULKAN / 'tests', layer / 'tests')
    (layer / 'abi').mkdir()
    for name in ABI:
        shutil.copyfile(VULKAN.parent.parent / name, layer / 'abi' / Path(name).name)
    print('PREPARED', args.output)


if __name__ == '__main__':
    main()
