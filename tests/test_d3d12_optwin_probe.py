"""OPTWIN twin probes (D3D12 agx_d3d12_probe.c optwin_run + agx_d3d12_probe_cs_optwin.h, Metal
tools/macos/optwin_metal.m).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- The two sides drift apart: a constant, shape, R, input or oracle edited on one side only (the shared
  block must be byte-identical), or a kernel body using a macro that only one language preamble defines
  (the HLSL is compiled on the guest only, so this is the one offline check).
- The Wom1GpuPerf validity rule reads the wrong bytes (offsets restated from the KMD header) or
  computes the P6 share wrongly.
- Shapes that break the comparison: unequal total threads across S1 group sizes, out-of-range row or
  region indices, output larger than the buffer, a G1d permutation with short cycles (cache-resident
  chains), or an output line whose value contains a space (unparseable key=value).
"""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
ICD = ROOT / 'drivers/apple-agx/windows/icd'
HEADER = ICD / 'agx_d3d12_probe_cs_optwin.h'
PROBE = ICD / 'agx_d3d12_probe.c'
METAL = ROOT / 'tools/macos/optwin_metal.m'
PERF = ROOT / 'drivers/apple-agx/render-admission/include/render_gpu_perf.h'
BEGIN, END = '/* OPTWIN-SHARED-BEGIN */', '/* OPTWIN-SHARED-END */'


def shared(text):
    return text[text.index(BEGIN):text.index(END) + len(END)]


def run_c(code):
    with tempfile.TemporaryDirectory() as tmp:
        c = Path(tmp) / 'p.c'
        exe = Path(tmp) / 'p'
        c.write_text(code)
        subprocess.run(['clang', '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                        '-fsanitize=address,undefined', '-I', str(ICD), str(c), '-o', str(exe), '-lm'], check=True)
        return subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout


class OptwinProbe(unittest.TestCase):
    def test_shared_block_is_identical_on_both_sides(self):
        self.assertEqual(shared(HEADER.read_text()), shared(METAL.read_text()))

    def test_bodies_use_only_macros_both_preambles_define(self):
        header, metal = HEADER.read_text(), METAL.read_text()
        hlsl = header[header.index('optwin_hlsl_preamble[]'):]
        msl = metal[metal.index('optwin_msl_preamble'):]
        defined = lambda text: set(re.findall(r'#define (\w+)', text))
        bodies = ''.join(re.findall(r'"([^"\n]*)\\n"', shared(header)))
        used = (set(re.findall(r'\b([A-Z][A-Z0-9_]+)\b', bodies)) | set(re.findall(r'\b([A-Z][A-Z0-9_]*)\(', bodies))) \
            - {'NV', 'NTX', 'NTY', 'ALT'}
        self.assertIn('P', used)
        self.assertTrue(used)
        self.assertLessEqual(used, defined(hlsl), 'macro missing from the HLSL preamble')
        self.assertLessEqual(used, defined(msl), 'macro missing from the MSL preamble')
        self.assertIn('#define NV 23u', shared(header))
        self.assertIn('#define OPTWIN_S1O_NV 23u', shared(header))
        self.assertIn('#include "agx_d3d12_probe_cs_optwin.h"', PROBE.read_text())
        for step in ('OPTWIN', 'OPTWINS1', 'OPTWING1', 'OPTWINT1', 'OPTWINB1', 'OPTWINC1'):
            self.assertIn('{"%s", optwin_' % step, PROBE.read_text())

    def test_wom1gpuperf_offsets_match_the_kmd_header(self):
        out = run_c(r'''
#include <stddef.h>
#include <stdio.h>
#include "%s"
#include "agx_d3d12_probe_cs_optwin.h"
int main(void) {
 printf("%%d %%d %%d %%d %%d %%d %%d %%d\n",
  sizeof(ADMISSION_GPU_PERF_STATE)==OPTWIN_PERF_BYTES, ADMISSION_GPU_PERF_VERSION==OPTWIN_PERF_VERSION,
  offsetof(ADMISSION_GPU_PERF_STATE,Samples)==OPTWIN_PERF_OFF_SAMPLES,
  offsetof(ADMISSION_GPU_PERF_STATE,QpcFrequency)==OPTWIN_PERF_OFF_FREQUENCY,
  offsetof(ADMISSION_GPU_PERF_STATE,LastQpc)==OPTWIN_PERF_OFF_LAST_QPC,
  offsetof(ADMISSION_GPU_PERF_STATE,SampledTicks)==OPTWIN_PERF_OFF_SAMPLED,
  offsetof(ADMISSION_GPU_PERF_STATE,ActualTicks)==OPTWIN_PERF_OFF_ACTUAL,
  offsetof(ADMISSION_GPU_PERF_STATE,Gaps)==OPTWIN_PERF_OFF_GAPS);
 return 0;
}''' % PERF)
        self.assertEqual(out.split(), ['1'] * 8)

    def test_p6_share_from_two_snapshots(self):
        out = run_c(r'''
#include <assert.h>
#include <stdio.h>
#include "%s"
#include "agx_d3d12_probe_cs_optwin.h"
static void snap(ADMISSION_GPU_PERF_STATE *s, unsigned samples, unsigned long long p6, unsigned long long p5, unsigned gaps) {
 AdmissionGpuPerfInitialize(s, 1000000ull);
 s->Samples = samples; s->ActualTicks[6] = p6; s->ActualTicks[5] = p5; s->SampledTicks = p6 + p5; s->Gaps = gaps;
}
int main(void) {
 ADMISSION_GPU_PERF_STATE a, b; double pct, ms; unsigned gaps; int valid;
 snap(&a, 10, 5000000, 1000, 1); snap(&b, 90, 5000000 + 1990000, 1000 + 10000, 3);
 assert(optwin_perf_delta((unsigned char *)&a, (unsigned char *)&b, &pct, &ms, &gaps, &valid) == 1);
 assert(gaps == 2 && valid == 1 && ms > 1999.99 && ms < 2000.01 && pct > 99.49 && pct < 99.51);
 snap(&b, 90, 5000000 + 1970000, 1000 + 30000, 1);
 assert(optwin_perf_delta((unsigned char *)&a, (unsigned char *)&b, &pct, &ms, &gaps, &valid) == 1 && valid == 0);
 assert(pct > 98.49 && pct < 98.51);
 snap(&b, 10, 5000000, 1000, 1); /* no new sample: unusable, not "valid" */
 assert(optwin_perf_delta((unsigned char *)&a, (unsigned char *)&b, &pct, &ms, &gaps, &valid) == 0 && valid == 0);
 snap(&b, 90, 6000000, 1000, 1); b.Version = 2;
 assert(optwin_perf_delta((unsigned char *)&a, (unsigned char *)&b, &pct, &ms, &gaps, &valid) == 0 && pct < 0);
 puts("ok");
 return 0;
}''' % PERF)
        self.assertEqual(out.strip(), 'ok')

    def test_shapes_inputs_and_output_lines(self):
        out = run_c(r'''
#include <assert.h>
#include "agx_d3d12_probe_cs_optwin.h"
int main(void) {
 unsigned i, m, s1_threads[OPTWIN_MAX_CASES] = {0}, s1_seen = 0;
 assert(optwin_region_offset(OPTWIN_REGIONS - 1u) + optwin_region_elems(OPTWIN_REGIONS - 1u) * 16u == OPTWIN_DATA_BYTES);
 assert(OPTWIN_VIEW * OPTWIN_ROWS_PER_VIEW + 31u < OPTWIN_ROWS);
 for (i = 0; i < OPTWIN_VARIANTS; ++i) {
  const optwin_variant *v = &optwin_variants[i];
  optwin_case c[OPTWIN_MAX_CASES];
  const unsigned n = optwin_cases(v, c);
  assert(n >= 2 && n <= OPTWIN_MAX_CASES && v->kernel < OPTWIN_KERNELS && v->region < OPTWIN_REGIONS);
  for (m = 0; m < n; ++m) {
   const optwin_params p = optwin_case_params(v, &c[m]);
   assert(c[m].R > 0 && c[m].nb > c[m].na && c[m].ntx * c[m].nty <= 1024u);
   assert(optwin_threads(&c[m]) * 4u + 32u * 4u <= OPTWIN_OUT_BYTES);
   if (!strcmp(c[m].shape, "L1") || !strcmp(c[m].shape, "L8") || !strcmp(c[m].shape, "W56") || !strcmp(c[m].shape, "W224"))
    assert(optwin_threads(&c[m]) == (!strcmp(c[m].shape, "L1") ? 1024u : !strcmp(c[m].shape, "L8") ? 8192u
                                     : !strcmp(c[m].shape, "W56") ? 57344u : 229376u));
   if (!strcmp(v->probe, "S1") && !v->alt && !v->indirect && v->kernel == OPTWIN_K_S1) {
    if (!s1_seen) s1_threads[m] = optwin_threads(&c[m]);
    assert(s1_threads[m] == optwin_threads(&c[m])); /* equal total threads across group sizes */
   }
   if (v->indirect) assert(p.n == c[m].gx && p.view == c[m].gy);
   assert(p.w == c[m].gx * c[m].ntx && p.mask + 1u == optwin_region_elems(v->region));
  }
  if (!strcmp(v->probe, "S1") && !v->alt && !v->indirect && v->kernel == OPTWIN_K_S1) ++s1_seen;
 }
 assert(s1_seen == 4);
 {
  /* every G1d region is one cycle through all elements */
  float *data = (float *)malloc(OPTWIN_DATA_BYTES);
  unsigned r;
  assert(data && optwin_fill_data(data));
  for (r = 0; r < OPTWIN_REGIONS; ++r) {
   const float *base = data + optwin_region_offset(r) / 4u;
   const unsigned n = optwin_region_elems(r);
   unsigned idx = 0, steps = 0;
   do { idx = (unsigned)base[4u * idx + 3u]; ++steps; assert(idx < n); } while (idx != 0u && steps <= n);
   assert(steps == n);
  }
  free(data);
 }
 {
  const double best[2] = {1.0, 5.0}, wall[2] = {1.5, 5.5}, missing[2] = {1e30, 5.0};
  optwin_case c[OPTWIN_MAX_CASES];
  (void)optwin_cases(&optwin_variants[0], c);
  optwin_print_case(&optwin_variants[0], &c[5], best, wall, 99.5);
  optwin_print_case(&optwin_variants[0], &c[5], missing, wall, -1.0);
  optwin_print_rep(2, &optwin_variants[0], &c[5], 5, 0, 0.0, 0.0, 7.0, 0);
  optwin_print_p6(&optwin_variants[0], 99.5, 2000.0, 0, 1, 812.5, 1400.0);
  optwin_print_shader("S1o", 8, 8, 0, 0x0123456789abcdefull, 512, 200, 300, 0, 0, "umd-trace");
 }
 return 0;
}''')
        lines = out.splitlines()
        self.assertEqual(len(lines), 5)
        self.assertIn(' span_ms=missing0.0000 jobsum_ms=-1.0000 ', lines[2])
        self.assertIn(' busy_ms=812.5 block_ms=1400.0', lines[3])
        self.assertIn('hash=0123456789abcdef threads_per_core=512 gprs16=200', lines[4])
        keys = None
        for line in lines:
            tag, *fields = line.split(' ')
            self.assertTrue(tag.startswith('OPTWIN_'))
            self.assertTrue(all(re.fullmatch(r'[A-Za-z0-9_]+=\S+', f) for f in fields), line)
            if tag == 'OPTWIN_CASE':
                k = [f.split('=')[0] for f in fields]
                self.assertTrue(keys is None or keys == k)
                keys = k
        first = dict(f.split('=') for f in lines[0].split(' ')[1:])
        self.assertEqual((first['variant'], first['shape'], first['groups'], first['nt']), ('S1_64', 'GM', '160x90', '8x8'))
        self.assertEqual(first['per_dispatch_ms'], '1.0000')
        self.assertEqual(dict(f.split('=') for f in lines[1].split(' ')[1:])['per_dispatch_ms'], '-1.0000')


    def test_shader_stats_join_key_and_row_parser(self):
        """The OPTWIN_SHADER hash must equal the UMD's key (FNV-1a 64 of the program tokens, not the
        container), and the trace row parser must read the value slots, or threads_per_core is misjoined."""
        stats = ROOT / 'drivers/apple-agx/mesa/winsys/agx_win32_shader_stats.h'
        out = run_c(r'''
#include <assert.h>
#include <stdio.h>
#include "%s"
#include "agx_d3d12_probe_cs_optwin.h"
int main(void) {
 unsigned char blob[32 + 8 + 4 + 8 + 24]; unsigned bytes, v[16], prog[6] = {0x00050050u, 6u, 1u, 2u, 3u, 4u}, x;
 memset(blob, 0, sizeof(blob)); memcpy(blob, "DXBC", 4);
 x = 2; memcpy(blob + 28, &x, 4); x = 40; memcpy(blob + 32, &x, 4); x = 60; memcpy(blob + 36, &x, 4);
 memcpy(blob + 40, "ISGN", 4);
 memcpy(blob + 60, "SHEX", 4); x = 24; memcpy(blob + 64, &x, 4);
 {
  unsigned char full[68 + 24]; memcpy(full, blob, 68); memcpy(full + 68, prog, 24);
  assert(optwin_dxbc_program_hash(full, sizeof(full), &bytes) == agx_win32_shader_hash(prog, 24) && bytes == 24);
  full[0] = 'X'; assert(optwin_dxbc_program_hash(full, sizeof(full), &bytes) == 0 && bytes == 0);
 }
 assert(optwin_parse_stats_line("measure-d3d12-shader-stats hr=0x00000000 pid=3036 tid=6756 session=1 qpc=9587454224 "
   "dbb08655 48a92141 00000005 00000428 00000008 00000002 000000c8 00000200 00000000 00000001 00000002 00000000 "
   "00000032 00000000 00000000 00000000\n", v));
 assert(v[0] == 0xdbb08655u && v[1] == 0x48a92141u && v[2] == 5 && v[6] == 200 && v[7] == 512 && v[9] == 1 && v[10] == 2);
 assert(!optwin_parse_stats_line("measure-d3d12-dispatch hr=0 qpc=1 0 0", v));
 assert(!optwin_parse_stats_line("measure-d3d12-shader-stats hr=0 qpc=1 00000001 00000002", v));
 puts("ok");
 return 0;
}''' % stats)
        self.assertEqual(out.strip(), 'ok')

    def test_metal_register_count_to_threads_per_core(self):
        """Highest-register parsing and the Asahi occupancy table: a wrong mapping misreports S1o occupancy."""
        import importlib.util
        spec = importlib.util.spec_from_file_location('regs', ROOT / 'tools/macos/optwin_metal_regs.py')
        regs = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(regs)
        listing = ('   0: 0a00  fmadd32  r12, r3.discard, u4, r95h\n'
                   '   4: 0b00  mov      r0_r1, r2l\n'
                   '   8: 0c00  device_load 0, i32, xyzw, r40_r41_r42_r43, u2_u3, r1, signed\n')
        self.assertEqual(regs.halfregs_of(listing), 2 * 95 + 2)
        self.assertEqual(regs.halfregs_of('   0: 00  mov r7l, r1\n'), 15)
        self.assertEqual([regs.threads_per_core(h) for h in (104, 105, 184, 185, 208, 209, 256, 257)],
                         [1024, 896, 576, 512, 512, 448, 384, 0])
        asahi = Path('/Volumes/pwdev/public_windows/.local/reference/mesa/src/asahi/compiler/agx_performance.c')
        if asahi.exists():
            pairs = re.findall(r'\{(\d+),\s*(\d+)\}', asahi.read_text().split('occupancies[] = {', 1)[1].split('};', 1)[0])
            self.assertEqual([(int(a), int(b)) for a, b in pairs], regs.OCCUPANCY)


    # OPTWINSWEEP (gather region-size sweep): the row list, the hold / row-selector parameters and the ROW
    # line are what the bench and the macOS session join on; a drift on one side or in the list breaks the join.
    SWEEP_ROWS = [(f'{k}_{n}', k, b) for k in ('G1u', 'G1du') for n, b in (
        ('256K', 256 << 10), ('512K', 512 << 10), ('1M', 1 << 20), ('2M', 2 << 20), ('4M', 4 << 20),
        ('8M', 8 << 20), ('16M', 16 << 20), ('64M', 64 << 20))] + [('G1cu_64M', 'G1cu', 64 << 20)] \
        + [('G1u_32M', 'G1u', 32 << 20)] + [(f'G1cu_{n}', 'G1cu', b) for n, b in (
            ('1M', 1 << 20), ('4M', 4 << 20), ('8M', 8 << 20), ('16M', 16 << 20), ('32M', 32 << 20))] \
        + [('G1pu_4M64M', 'G1pu', 64 << 20), ('S1_256', 'S1', 0)]
    ROW_KEYS = ['name', 'shape', 'kernel', 'region_kib', 'begin_utc', 'begin_qpc', 'end_utc', 'end_qpc', 'qpc_hz',
                'reps', 'got', 'median_ms', 'min_ms', 'p90_ms', 'p6_pct']

    def test_sweep_row_list_sizes_shapes_and_data(self):
        out = run_c(r"""
#include <assert.h>
#include "agx_d3d12_probe_cs_optwin.h"
static const optwin_variant *classic(const optwin_variant *v) { /* the first OPTWIN row of the same kernel and group */
 unsigned i;
 /* GATHER-SHAPE G1pu has no OPTWIN row: it takes G1u's shape, R and constants */
 const unsigned k = v->kernel == OPTWIN_K_G1PU ? OPTWIN_K_G1U : v->kernel;
 for (i = 0; i < OPTWIN_VARIANTS; ++i)
  if (optwin_variants[i].kernel == k && optwin_variants[i].ntx == v->ntx && optwin_variants[i].nty == v->nty &&
      !optwin_variants[i].alt && !optwin_variants[i].indirect) return &optwin_variants[i];
 return NULL;
}
int main(void) {
 unsigned i, m;
 float *all = (float *)malloc(OPTWIN_DATA_BYTES), *one = (float *)malloc(64u << 20);
 assert(all && one && optwin_fill_data(all));
 for (i = 0; i < OPTWIN_SWEEP_VARIANTS; ++i) {
  const optwin_variant *v = &optwin_sweep_variants[i], *g = classic(v);
  const int gather = optwin_g1_base(v->kernel) != v->kernel;
  const unsigned bytes = gather ? optwin_region_elems(v->region) * 16u : 0u;
  optwin_case c[OPTWIN_MAX_CASES], ref[OPTWIN_MAX_CASES];
  const unsigned n = optwin_sweep_cases(v, c), rn = optwin_cases(g, ref);
  assert(g && !strcmp(v->probe, "SWEEP") && n == 2u && rn == 6u);
  if (!gather) assert(!strcmp(g->variant, "S1_256"));
  printf("%s %s %u", v->variant, optwin_kernels[v->kernel].name, bytes);
  for (m = 0; m < n; ++m) {
   const unsigned r = !strcmp(c[m].shape, "N32") ? 0u : 5u;
   const optwin_params p = optwin_case_params(v, &c[m]), q = optwin_case_params(g, &ref[r]);
   /* same shape, R and constants as the OPTWING1 / OPTWINS1 row; only the mask (region size) differs */
   assert(!strcmp(c[m].shape, ref[r].shape) && !memcmp(&c[m].ntx, &ref[r].ntx, 7u * sizeof(unsigned)));
   assert(p.R == q.R && p.n == q.n && p.w == q.w && p.view == q.view && p.a == q.a && p.b == q.b && p.c == q.c);
   if (gather) assert(p.mask + 1u == optwin_region_elems(v->region));
   printf(" %s", c[m].shape);
  }
  printf("\n");
  if (!gather) continue;
  assert(optwin_region_offset(v->region) == 0u && bytes % 16384u == 0u && bytes % 16u == 0u && bytes <= (64u << 20));
  assert(optwin_fill_region(one, v->region));
  {
   const unsigned elems = optwin_region_elems(v->region);
   unsigned r, idx = 0, steps = 0;
   for (r = 0; r < OPTWIN_REGIONS; ++r) /* the OPTWING1 sizes carry the OPTWING1 bytes */
    if (optwin_region_elems(r) == elems) assert(!memcmp(one, all + optwin_region_offset(r) / 4u, bytes));
   do { idx = (unsigned)one[4u * idx + 3u]; ++steps; assert(idx < elems); } while (idx != 0u && steps <= elems);
   assert(steps == elems); /* one cycle: the dependent chain is not cache-resident */
  }
 }
 free(all); free(one);
 return 0;
}""")
        rows = [line.split() for line in out.splitlines()]
        self.assertEqual([(r[0], r[1], int(r[2])) for r in rows], self.SWEEP_ROWS)
        self.assertTrue(all(r[3:] == ['N32', 'GM'] for r in rows))

    def test_g1p_spreads_4mb_of_bytes_over_4096_pages(self):
        """GATHER-SHAPE: G1p touches exactly 2^18 distinct float4 (4 MiB) in exactly 4096 16 KiB pages of its 64 MiB
        region, 64 per page; its oracle (optwin_expect_g1) follows the kernel text's index walk; the u form maps to it."""
        out = run_c(r"""
#include <assert.h>
#include "agx_d3d12_probe_cs_optwin.h"
int main(void) {
 static unsigned char seen[1u << 22], page[4096];
 unsigned e, pages = 0, elems = 0;
 for (e = 0; e <= OPTWIN_G1P_ELEMS_MASK; ++e) {
  const unsigned a = (e & OPTWIN_G1P_PAGES_MASK) * OPTWIN_G1P_PAGE_ELEMS + (e >> OPTWIN_G1P_PAGE_SHIFT);
  assert(a < (1u << 22) && !seen[a]); seen[a] = 1; ++elems;
  if (!page[a / 1024u]++) ++pages;
 }
 for (e = 0; e < 4096u; ++e) assert(page[e] == 64u);
 assert(optwin_g1_base(OPTWIN_K_G1PU) == OPTWIN_K_G1P && optwin_is_gather(OPTWIN_K_G1PU) && optwin_is_gather(OPTWIN_K_G1P));
 assert(!strcmp(optwin_kernels[OPTWIN_K_G1PU].name, "G1pu") && optwin_kernels[OPTWIN_K_G1PU].res == OPTWIN_RES_SRCU);
 {
  /* oracle against a direct walk of the kernel text on a synthetic region */
  float *r = (float *)malloc(64u << 20); optwin_params p = {3u, (1u << 22) - 1u, 0u, 0u, 1840u, 0.f, 0.f, 0.f};
  unsigned i, lin = 777u, idx = 777u; volatile float acc[4] = {0, 0, 0, 0}; volatile float s;
  assert(r); for (i = 0; i < (1u << 24); ++i) r[i] = (float)(i % 1000u) * 0.001f;
  for (i = 0; i < p.R * 4u; ++i) {
   unsigned q, c; idx = (idx + lin) * 1664525u + 1013904223u; q = idx & 262143u;
   for (c = 0; c < 4u; ++c) acc[c] = acc[c] + r[4u * ((q & 4095u) * 1024u + (q >> 12u)) + c];
  }
  s = acc[0]; s = s + acc[1]; s = s + acc[2]; s = s + acc[3];
  assert(s == optwin_expect_g1(OPTWIN_K_G1P, lin, &p, r));
  free(r);
 }
 printf("G1P_OK %u %u\n", elems, pages);
 return 0;
}""")
        self.assertEqual(out.split(), ['G1P_OK', str(1 << 18), '4096'])
        body = HEADER.read_text()
        body = body[body.index('optwin_body_g1p[]'):]
        body = body[:body.index(';\n')]
        self.assertIn('uint e=idx&262143u;', body)
        self.assertIn('acc+=SRC((e&4095u)*1024u+(e>>12u));', body)

    def test_sweep_parameters_selector_and_row_line(self):
        out = run_c(r"""
#include <assert.h>
#include "agx_d3d12_probe_cs_optwin.h"
int main(void) {
 char a0[] = "probe", a1[] = "only", a2[] = "OPTWINSWEEP", a3[] = "hold=25", a4[] = "rows=G1u_4M,G1du_64M:N32";
 char b3[] = "hold=2x", b4[] = "hold=3601";
 char *argv[] = {a0, a1, a2, a3, a4}, *bad1[] = {a0, b3}, *bad2[] = {a0, b4}, *none[] = {a0, a1, a2};
 unsigned hold = 99u; const char *rows = "x";
 double per[5] = {3.0, 1.0, 5.0, 2.0, 4.0};
 char utc[32];
 optwin_case c[OPTWIN_MAX_CASES];
 assert(optwin_sweep_args(3, none, &hold, &rows) && hold == 0u && rows == NULL);
 assert(optwin_sweep_args(5, argv, &hold, &rows) && hold == 25u && !strcmp(rows, "G1u_4M,G1du_64M:N32"));
 assert(!optwin_sweep_args(2, bad1, &hold, &rows) && !optwin_sweep_args(2, bad2, &hold, &rows));
 assert(optwin_sweep_row_selected(NULL, "G1u_1M", "GM") && optwin_sweep_row_selected("", "G1u_1M", "GM"));
 assert(optwin_sweep_row_selected("G1u_4M,G1du_64M:N32", "G1u_4M", "GM"));
 assert(optwin_sweep_row_selected("G1u_4M,G1du_64M:N32", "G1u_4M", "N32"));
 assert(optwin_sweep_row_selected("G1u_4M,G1du_64M:N32", "G1du_64M", "N32"));
 assert(!optwin_sweep_row_selected("G1u_4M,G1du_64M:N32", "G1du_64M", "GM"));
 assert(!optwin_sweep_row_selected("G1u_4M,G1du_64M:N32", "G1u_4", "GM"));
 assert(!optwin_sweep_row_selected("G1u_4M,G1du_64M:N32", "G1u_64M", "GM"));
 optwin_utc_format(0ull, utc); puts(utc);
 optwin_utc_format(1795046400123ull, utc); puts(utc);
 optwin_utc_format(951782399999ull, utc); puts(utc);
 (void)optwin_sweep_cases(&optwin_sweep_variants[4], c);
 optwin_print_sweep_row(&optwin_sweep_variants[4], &c[1], 1795046400123ull, 1000ull, 1795046425456ull, 254000000ull,
                        10000000ull, 7u, per, 5u, 99.5);
 optwin_print_sweep_row(&optwin_sweep_variants[4], &c[0], 1795046400123ull, 1000ull, 1795046400200ull, 2000ull,
                        10000000ull, 5u, per, 0u, -1.0);
 return 0;
}""")
        lines = out.splitlines()
        self.assertEqual(lines[:3], ['1970-01-01T00:00:00.000Z', '2026-11-19T00:00:00.123Z', '2000-02-28T23:59:59.999Z'])
        for line in lines[3:]:
            tag, *fields = line.split(' ')
            self.assertEqual(tag, 'AGX_D3D12_OPTWINSWEEP_ROW')
            self.assertEqual([f.split('=')[0] for f in fields], self.ROW_KEYS)
        row = dict(f.split('=') for f in lines[3].split(' ')[1:])
        self.assertEqual(row, {'name': 'G1u_4M', 'shape': 'GM', 'kernel': 'G1u', 'region_kib': '4096',
                               'begin_utc': '2026-11-19T00:00:00.123Z', 'begin_qpc': '1000',
                               'end_utc': '2026-11-19T00:00:25.456Z', 'end_qpc': '254000000', 'qpc_hz': '10000000',
                               'reps': '7', 'got': '5', 'median_ms': '3.0000', 'min_ms': '1.0000', 'p90_ms': '5.0000',
                               'p6_pct': '99.50'})
        empty = dict(f.split('=') for f in lines[4].split(' ')[1:])
        self.assertEqual((empty['shape'], empty['got'], empty['median_ms'], empty['min_ms'], empty['p90_ms']),
                         ('N32', '0', '-1.0000', '-1.0000', '-1.0000'))

    def test_sweep_step_on_both_sides_and_classic_rows_unchanged(self):
        probe, metal = PROBE.read_text(), METAL.read_text()
        self.assertIn('{"OPTWINSWEEP", optwin_sweep}', probe)
        for side in (probe, metal):
            self.assertIn('optwin_sweep_args(', side)
            self.assertIn('optwin_sweep_row_selected(', side)
            self.assertIn('optwin_print_sweep_row(', side)
            self.assertIn('optwin_fill_region(', side)
        self.assertIn('"SWEEP"', metal)
        out = run_c(r"""
#include "agx_d3d12_probe_cs_optwin.h"
int main(void) {
 unsigned i;
 for (i = 0; i < OPTWIN_VARIANTS; ++i) printf("%s/%s/%u ", optwin_variants[i].probe, optwin_variants[i].variant, optwin_variants[i].region);
 return 0;
}""")
        # the OPTWIN / OPTWING1 rows of EXP2393 (exp/optwin 520237720), unchanged
        self.assertEqual(out.split(), (
            'S1/S1_64/0 S1/S1_128/0 S1/S1_256/0 S1/S1_1024/0 S1/S1o/0 S1/S1i/0 S1/S1n/0 '
            'G1/G1_1M/0 G1/G1_4M/1 G1/G1_16M/2 G1/G1_64M/3 G1/G1d_1M/0 G1/G1d_4M/1 G1/G1d_16M/2 G1/G1d_64M/3 '
            'G1/G1c_1M/0 G1/G1c_64M/3 G1/G1u_1M/0 G1/G1u_4M/1 G1/G1u_16M/2 G1/G1u_64M/3 G1/G1du_1M/0 G1/G1du_4M/1 '
            'G1/G1du_16M/2 G1/G1du_64M/3 G1/G1cu_1M/0 G1/G1cu_64M/3 T1/T1/0 T1/T1l/0 B1/B1_128/0 B1/B1_256/0 '
            'B1/B1b_128/0 B1/B1b_256/0 C1/C1/0').split())


if __name__ == '__main__':
    unittest.main()
