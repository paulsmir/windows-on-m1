"""LVL-GPU owner wiring (agx_d3d12_windows.cpp level_upload, native-asahi-level-upload.py, native-asahi-level-tile.py,
umd_gpuva_windows.c), architect approval 2026-12-07 (shader-ab-LVL-GPU-wiring-design.md, conditions (0)-(2)).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- The switch: APPLE_AGX_D3D12_LEVEL_GPU, read once; 3084: default on, exactly "0" = off (kill switch), which is the rc103 / rc113
  CPU path byte for byte: level_upload with the marked GPU block removed is ed5bf33f5's level_upload, character for character.
- Order: the GPU attempt sits after level_upload's own admission and before any ring, scratch or buffer_map work, so a level that
  takes the GPU path allocates nothing on the CPU path and a refused one falls through unchanged.
- Residency (condition 2): the GPU path is tried only for a source whose UMD slot is the RC25 canonical map (Mapped, SystemDirect,
  not PrivateStaging, canonical GPU VA), checked under the screen-buffer lock; otherwise the CPU path.
- The Asahi side refuses unaligned pitch / offset, a source range past the buffer, an element size outside 1/2/4/8/16, faults and
  missing VAs, and records one generated-kernel dispatch with the batch reading the source and writing the level.
- The generated shaders reach libagx through a projection that checks the kernel's manifest (as RC67's query-ia does).
- Per frame, measure-d3d12-level-path counts levels by path {gpu, cpu ring, staged blit, gpu KiB, cpu KiB, gpu refusals, switch}.
"""
import re
import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OWNER = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp'
LEVEL = ROOT / 'drivers/apple-agx/mesa/scripts/native-asahi-level-upload.py'
TILE_PROJ = ROOT / 'drivers/apple-agx/mesa/scripts/native-asahi-level-tile.py'
UMD = ROOT / 'drivers/apple-agx/render-admission/umd/src/umd_gpuva_windows.c'
BASE = 'ed5bf33f5680b0b49b13bb29d240072d450a1269'


def function(text, head):
    i = text.index(head)
    j = text.index('\n}\n', i)
    return text[i:j + 3]


class LevelGpuWiring(unittest.TestCase):
    def setUp(self):
        self.owner = OWNER.read_text()

    def test_switch_default_on_exact_zero_off_read_once(self):
        f = function(self.owner, 'static bool level_gpu_enabled()')
        self.assertIn('static volatile LONG state;', f)
        self.assertIn('GetEnvironmentVariableA("APPLE_AGX_D3D12_LEVEL_GPU"', f)
        self.assertIn("length == 1 && flag[0] == '0' ? 2 : 1", f)

    def test_default_path_is_the_3061_function_byte_for_byte(self):
        now = function(self.owner, 'static HRESULT level_upload(')
        a, b = now.index('  /* LVL-GPU begin'), now.index('  /* LVL-GPU end */\n')
        stripped = now[:a] + now[b + len('  /* LVL-GPU end */\n'):]
        old = subprocess.run(['git', '-C', str(ROOT), 'show', f'{BASE}:drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp'],
                             capture_output=True, text=True, check=True).stdout
        self.assertEqual(stripped, function(old, 'static HRESULT level_upload('))

    def test_gpu_attempt_precedes_every_cpu_path_resource(self):
        f = function(self.owner, 'static HRESULT level_upload(')
        g = f.index('AgxWin32AsahiTileToLevel(')
        for later in ('AgxD3d12LevelRingPlace(', 'owner->LevelRing.Resource', 'LevelScratchBytes', 'pipe->buffer_map('):
            self.assertLess(g, f.index(later), later)
        block = f[f.index('  /* LVL-GPU begin'):f.index('  /* LVL-GPU end */')]
        self.assertIn('level_gpu_enabled()', block)
        self.assertIn('AdmissionUmdGpuvaCanonicalMapped(', block)
        self.assertLess(block.index('AdmissionUmdGpuvaCanonicalMapped('), block.index('AgxWin32AsahiTileToLevel('))
        self.assertIn('return S_OK;', block)
        self.assertNotIn('return S_FALSE', block)   # a refusal falls through to the CPU path, never skips it

    def test_canonical_map_predicate(self):
        f = function(UMD.read_text(), 'int AdmissionUmdGpuvaCanonicalMapped(')
        self.assertIn('AcquireSRWLockShared(&device->ScreenBufferLock);', f)
        for clause in ('slot->Mapped', 'slot->SystemDirect', '!slot->PrivateStaging', 'slot->CanonicalGpuVa', 'device->DirectCpuPool'):
            self.assertIn(clause, f)

    def test_asahi_side_refusals_and_dispatch(self):
        t = LEVEL.read_text()
        f = t[t.index('AgxWin32AsahiTileToLevel(struct pipe_context'):]
        f = f[:f.index('\n}\n')]
        for clause in ('ctx->any_faults', '!from->bo->va', '!dst->bo->va', 'src_pitch_B % blocksize_B', 'src_offset % blocksize_B',
                       'AgxWin32AsahiLevelUploadBytes(', 'agx_batch_reads(batch, from)', 'agx_batch_writes(batch, dst, level)'):
            self.assertIn(clause, f)
        for n in ('u8', 'u16', 'u32', 'u64', 'u128'):
            self.assertIn(f'libagx_win32_tile_level_{n}(batch', f)

    def test_projection_checks_the_kernel_manifest(self):
        t = TILE_PROJ.read_text()
        self.assertIn("'level-tile-generated'", t)
        self.assertIn("manifest['inputs'][path.name]", t)
        for n in ('U8', 'U16', 'U32', 'U64', 'U128'):
            self.assertIn(f'LIBAGX_WIN32_TILE_LEVEL_{n}', t)

    def test_receipt_names_are_defined_before_use(self):
        # 72b2978b9 defined level_gpu_enabled and AGX_D3D12_LEVEL_PATH_* after owner_level_path_receipt used them: the
        # whole translation unit failed to compile (the host fixtures extract functions and missed it)
        use = self.owner.index('static void owner_level_path_receipt(')
        for name in ('static bool level_gpu_enabled() {', '#define AGX_D3D12_LEVEL_PATH_GPU ',
                     '#define AGX_D3D12_LEVEL_PATH_GPU_KIB ', '#define AGX_D3D12_LEVEL_PATH_REFUSED '):
            self.assertLess(self.owner.index(name), use, name)

    def test_per_frame_path_receipt(self):
        self.assertIn('"measure-d3d12-level-path"', self.owner)
        f = function(self.owner, 'static void owner_level_path_receipt(')
        # cpu-ring levels are derived (new LevelUploads - gpu levels): the default path stays byte-identical to 3061
        self.assertIn('owner->LevelUploads - owner->LevelUploadsSeen', f)
        self.assertIn('AdmissionUmdDiagnostic("measure-d3d12-level-path", S_OK, values, 5u);', f)
        r = function(self.owner, 'static HRESULT level_upload(')
        self.assertIn('++owner->LevelPath[AGX_D3D12_LEVEL_PATH_GPU]', r)
        self.assertIn('++owner->LevelPath[AGX_D3D12_LEVEL_PATH_REFUSED]', r)
        # staged_upload is unchanged (fixtures extract it with a stub owner); staging blits keep their own receipt
        s = function(self.owner, 'static HRESULT staged_upload(')
        self.assertNotIn('LevelPath', s)
        p = function(self.owner, 'extern "C" HRESULT AgxD3d12OwnerPreparePresent(')
        self.assertIn('owner_level_path_receipt(owner);', p)


if __name__ == '__main__':
    unittest.main()
