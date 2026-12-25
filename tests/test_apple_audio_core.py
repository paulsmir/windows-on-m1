"""J313 audio deterministic core: C unit tests plus independent oracles.

* apple_audio_core_test.c: register plans (MCA, NCO, CS42L83), TAS caps and the
  speaker-protection interlock.
* The integer protection model is compared block by block with a float
  re-implementation of the equations documented in
  docs/drivers/audio/DESIGN.md section 4 (written here from the document, not
  from the GPL daemon source).
* NCO register triples are compared with m1n1's MIT-licensed reference
  (proxyclient/m1n1/hw/nco.py) when the m1n1 checkout is present.
"""
from pathlib import Path
import importlib.util
import math
import os
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
COMMON = ROOT / "drivers" / "audio" / "common"
SOURCES = sorted(str(p) for p in (COMMON / "src").glob("*.c"))
CFLAGS = ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(COMMON / "include")]


def _build(directory, main, name, defines=()):
    out = Path(directory) / name
    subprocess.run(CFLAGS + list(defines) + [str(COMMON / "tests" / main), *SOURCES, "-o", str(out)],
                   check=True, cwd=ROOT)
    return out


def _guard_root():
    """The m1n1 tree holding the SDZ guard (layout 3) and its host-test fixture, if present."""
    names = [Path(os.environ["AA_M1N1_GUARD_ROOT"])] if os.environ.get("AA_M1N1_GUARD_ROOT") else []
    names += [ROOT / ".local" / "m1n1-wt-audio-p2", ROOT / "m1n1_windows"]
    for root in names:
        if (root / "src" / "hv_apple_audio_guard.c").exists() and \
                (root / "tests" / "hv_apple_audio_guard_fixture.h").exists():
            return root
    return None


# J313 parameters as documented (DESIGN.md table 4.2).
P = dict(t_ambient=50.0, t_hyst=5.0, t_window=20.0, tr_coil=29.0, tr_magnet=36.0,
         tau_coil=2.4, tau_magnet=80.0, t_limit=120.0, t_headroom=15.0,
         is_scale=3.75, vs_scale=14.0, amp_gain_dbv=16.0, z=4.9)


def min_gain_db():
    max_pwr = (P["t_limit"] - P["t_ambient"]) / (P["tr_magnet"] + P["tr_coil"])
    peak_pwr = 10 ** (P["amp_gain_dbv"] / 10) / P["z"] * 2
    return min(10 * math.log10(max_pwr / peak_pwr), 0.0)


def _cdiv(a, b):
    q = abs(a) // abs(b)
    return q if (a >= 0) == (b > 0) else -q


class AppleAudioCoreTests(unittest.TestCase):
    def test_c_unit_tests(self):
        with tempfile.TemporaryDirectory() as d:
            exe = _build(d, "apple_audio_core_test.c", "core")
            out = subprocess.run([str(exe)], check=True, text=True, capture_output=True)
            self.assertIn("apple_audio_core_test: ok", out.stdout)

    def test_device_model_exhaustive(self):
        # BFS over every reachable state of the device model x every event x failure
        # patterns, invariants I1-I5 (apple_audio_model_test.c).
        with tempfile.TemporaryDirectory() as d:
            exe = _build(d, "apple_audio_model_test.c", "model")
            out = subprocess.run([str(exe)], check=True, text=True, capture_output=True)
            self.assertIn("apple_audio_model_test: ok", out.stdout)
            states = int(re.search(r"model states (\d+)", out.stdout).group(1))
            self.assertGreater(states, 1000)

    def test_speaker_model_exhaustive(self):
        # Speaker stage 3 (rework after the cross-review): BFS over every reachable state x every
        # driver event x failure patterns, plus TIME (late/skipped/blocked ticks, stalled sense), S1-S7 (apple_audio_spk_model_test.c): SDZ low or the
        # amp volume at the lock floor unless fresh sense data and a valid model exist.
        with tempfile.TemporaryDirectory() as d:
            exe = _build(d, "apple_audio_spk_model_test.c", "spk")
            out = subprocess.run([str(exe)], check=True, text=True, capture_output=True)
            self.assertIn("apple_audio_spk_model_test: ok", out.stdout)
            m = re.search(r"spk model states (\d+) transitions (\d+) time (\d+) open (\d+) fault (\d+) "
                          r"disabled (\d+) lease-bound (\d+)", out.stdout)
            self.assertGreater(int(m.group(1)), 1000)
            for g in (3, 4, 5, 6, 7):  # time steps, open, fault, disabled and lease-bound states all reached
                self.assertGreater(int(m.group(g)), 0)
            self.assertIn("spk model mode evidence-only ceiling-states 0", out.stdout)

    def test_speaker_model_ceiling_only(self):
        # D11 (SPEAKER_STAGE3 4.9): built with the first-sound stage (AA_SPK_STAGE_S, the gate's ceiling S =
        # -30 dB) the model may open to the ceiling without sense data; S1 = SDZ low, OR the held volume at
        # or below S, OR fresh evidence; floor first, ACTIVE at the floor, lease, fault -> SDZ low kept.
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / "spk_s"
            subprocess.run(CFLAGS + ["-DAA_SPK_STAGE_S", str(COMMON / "tests" / "apple_audio_spk_model_test.c"),
                                     *SOURCES, "-o", str(exe)], check=True, cwd=ROOT)
            out = subprocess.run([str(exe)], check=True, text=True, capture_output=True)
            self.assertIn("apple_audio_spk_model_test: ok", out.stdout)
            m = re.search(r"spk model mode ceiling-only ceiling-states (\d+)", out.stdout)
            self.assertIsNotNone(m, out.stdout)
            self.assertGreater(int(m.group(1)), 0)
            # the silent stage (unattended checks): the same mode, the ceiling at the lowest volume step
            exe = _build(d, "apple_audio_spk_model_test.c", "spk_silent", ["-DAA_SPK_STAGE_SILENT"])
            out = subprocess.run([str(exe)], check=True, text=True, capture_output=True)
            self.assertRegex(out.stdout, r"spk model mode ceiling-only ceiling-states [1-9]")

    def test_speaker_closed_loop(self):
        # Speaker stage 3: model + executor + integer protection model + a TAS2770/SDZ/m1n1-lease
        # simulator, 1M pseudo-random steps with late/blocked timer ticks, sense stalls and I2C/m1n1/
        # drop failures; H1-H6 checked on the simulated registers (apple_audio_spk_loop_test.c).
        # The model's graded limiting is exercised without the stage ceiling (host-only switch); the
        # default build (ceiling = the floor) and the S build check every volume write against the ceiling.
        with tempfile.TemporaryDirectory() as d:
            for defines, ceiling in ((["-DAA_SPK_STAGE_S"], "0x3c"), (["-DAA_SPK_STAGE_SILENT"], "0xbf"), ([], "0xc8")):
                exe = _build(d, "apple_audio_spk_loop_test.c", "loop_" + ceiling, defines)
                out = subprocess.run([str(exe)], text=True, capture_output=True)
                self.assertEqual(out.returncode, 0, out.stderr[-2000:])
                self.assertIn(f"apple_audio_spk_loop_test: ok (stage ceiling {ceiling})", out.stdout)
            exe = _build(d, "apple_audio_spk_loop_test.c", "loop", ["-DAA_SPK_STAGE_TEST_UNCAPPED"])
            out = subprocess.run([str(exe)], check=True, text=True, capture_output=True)
            self.assertIn("apple_audio_spk_loop_test: ok", out.stdout)
            # seven runs (six on the proposed page + the legacy page); every run opens, rewrites on limit
            # moves (finding 1), faults and gets revoked; the legacy CTRL=1 renew re-grants late (N1)
            self.assertEqual(len(re.findall(r"opens [1-9]\d* limit-rewrites [1-9]\d* faults [1-9]\d* revokes [1-9]",
                                            out.stdout)), 7)
            # since F2 (SDZ only while streaming) the legacy late re-grant never reaches ACTIVE: re-grants occur,
            # no invariant breaks (before F2 line 139 caught ACTIVE on reset defaults)
            self.assertRegex(out.stdout, r"legacy CTRL=1 renew: [1-9]\d* late re-grants, 0 invariant violations")

    def test_speaker_stream(self):
        # Track B (P3 TX part, D9/D11): the third RT direction's IOVA slots (headphone IOVAs unchanged),
        # the ADMAC TX SRAM block, the speaker link and its TX plans against mca.c/macaudio.c, the
        # forbidden-port guard lifted only by the speaker model's current link action
        # (apple_audio_spk_stream_test.c).
        with tempfile.TemporaryDirectory() as d:
            exe = _build(d, "apple_audio_spk_stream_test.c", "spkstream")
            out = subprocess.run([str(exe)], check=True, text=True, capture_output=True)
            self.assertIn("apple_audio_spk_stream_test: ok", out.stdout)

    def test_plans_identical_to_exp2770_source(self):
        # Receipts package (EXP2770 analysis section 5): every plan the driver executes is byte-identical to the
        # EXP2770 package source 36077e4c5 - the receipts add reads, never a write or an order change.
        base = "36077e4c5"
        if subprocess.run(["git", "cat-file", "-e", base + "^{commit}"], cwd=ROOT).returncode != 0:
            self.skipTest("commit " + base + " not in this repository")
        with tempfile.TemporaryDirectory() as d:
            ref = Path(d) / "ref"
            ref.mkdir()
            tar = subprocess.run(["git", "archive", base, "drivers/audio/common"], cwd=ROOT, check=True,
                                 capture_output=True).stdout
            subprocess.run(["tar", "-x", "-C", str(ref)], input=tar, check=True)
            outs = []
            for root in (COMMON, ref / "drivers" / "audio" / "common"):
                exe = Path(d) / ("pd_" + str(len(outs)))
                srcs = sorted(str(x) for x in (root / "src").glob("*.c"))
                subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(root / "include"),
                                str(COMMON / "tests" / "plan_dump.c"), *srcs, "-o", str(exe)], check=True, cwd=ROOT)
                outs.append(subprocess.run([str(exe)], check=True, text=True, capture_output=True).stdout)
            self.assertIn("plan_dump: done", outs[0])
            self.assertGreater(outs[0].count("\n"), 500)
            self.assertEqual(outs[0], outs[1])

    def test_sense_capture_plans(self):
        # Sense stage 1 (SENSE_CAPTURE_STAGE0.md section 0): cluster 2 as a clock consumer on RXB, adapter B(2),
        # RX port mask 0x3, ADMAC channel 11 in RX SRAM block 1, DART slots 0x280000/0x2c0000; block-2 rule.
        with tempfile.TemporaryDirectory() as d:
            exe = _build(d, "apple_audio_sense_test.c", "sense")
            out = subprocess.run([str(exe)], check=True, text=True, capture_output=True)
            self.assertIn("apple_audio_sense_test: ok", out.stdout)

    def test_sense_feeds_the_protection_model(self):
        # Sense connected to the protection model (AA_SPK_SENSE_EVIDENCE): lost, late and stale blocks, stopped capture
        # and clock, stuck channels, wrong scales, stream restart, D-state change, driver hang - every doubt mutes.
        # Also under UBSan, and the closed loop and the model search in the evidence-only stage-S build.
        with tempfile.TemporaryDirectory() as d:
            ev = ["-DAA_SPK_STAGE_S", "-DAA_SPK_SENSE_EVIDENCE"]
            for i, extra in enumerate(([], ["-fsanitize=undefined", "-fno-sanitize-recover=all"])):
                exe = Path(d) / f"feed{i}"
                subprocess.run(CFLAGS + ["-O2"] + ev + extra + [str(COMMON / "tests" / "apple_audio_spk_feed_test.c"),
                               *SOURCES, "-lm", "-o", str(exe)], check=True, cwd=ROOT)
                out = subprocess.run([str(exe)], text=True, capture_output=True)
                self.assertEqual(out.returncode, 0, out.stderr[-3000:])
                self.assertIn("apple_audio_spk_feed_test: ok", out.stdout)
            exe = _build(d, "apple_audio_spk_loop_test.c", "loop_ev", ev)
            out = subprocess.run([str(exe)], text=True, capture_output=True)
            self.assertEqual(out.returncode, 0, out.stderr[-2000:])
            exe = _build(d, "apple_audio_spk_model_test.c", "model_ev", ev)
            out = subprocess.run([str(exe)], text=True, capture_output=True)
            self.assertEqual(out.returncode, 0, out.stderr[-2000:])
            self.assertIn("spk model mode evidence-only", out.stdout)

    def test_protection_shadow(self):
        # SpkShadowRcpt v1: the thermal model on the captured V/I chunks, receipt only (never drives the volume).
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / "spkshadow"
            subprocess.run(CFLAGS + [str(COMMON / "tests" / "apple_audio_spk_shadow_test.c"), *SOURCES, "-lm",
                                     "-o", str(exe)], check=True, cwd=ROOT)
            out = subprocess.run([str(exe)], check=True, text=True, capture_output=True)
            self.assertIn("apple_audio_spk_shadow_test: ok", out.stdout)

    def test_sense_receipt_analysis(self):
        # SpkSenseRcpt v1 (sense stage 1): per-chunk integer analysis - fundamental at the exact 1 kHz bin,
        # residual, THD+N, rails, raw frames - against synthetic signals with known answers.
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / "spksense"
            subprocess.run(CFLAGS + [str(COMMON / "tests" / "apple_audio_spk_sense_test.c"), *SOURCES, "-lm",
                                     "-o", str(exe)], check=True, cwd=ROOT)
            out = subprocess.run([str(exe)], check=True, text=True, capture_output=True)
            self.assertIn("apple_audio_spk_sense_test: ok", out.stdout)

    def test_speaker_receipts(self):
        # Receipts package after EXP2770 (analysis section 5): SpkLinkRcpt layout and plan echo, SpkPcmRcpt.
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / "spkrcpt"
            subprocess.run(CFLAGS + [str(COMMON / "tests" / "apple_audio_spk_rcpt_test.c"), *SOURCES, "-lm",
                                     "-o", str(exe)], check=True, cwd=ROOT)
            out = subprocess.run([str(exe)], check=True, text=True, capture_output=True)
            self.assertIn("apple_audio_spk_rcpt_test: ok", out.stdout)

    def test_sdz_page_protocol(self):
        # Guest side of m1n1's SDZ guard page (SPEAKER_STAGE3 4.7b guest side): access order,
        # reason classes, retry pacing, revokes, generation, lost reads, L7 probe, receipt, and the
        # supervisor's reaction to each class, against a fake layout-3 page.
        # Built at the floor and at S (the ceiling-only model holds CEIL after ACTIVE there).
        with tempfile.TemporaryDirectory() as d:
            for defines in ([], ["-DAA_SPK_STAGE_SILENT"], ["-DAA_SPK_STAGE_S"],
                            ["-DAA_SPK_STAGE_SILENT", "-DAA_SPK_GUARD_TEST"]):
                exe = _build(d, "speaker_sdz_page_test.c", "sdzp" + "".join(defines), defines)
                out = subprocess.run([str(exe)], text=True, capture_output=True)
                self.assertEqual(out.returncode, 0, out.stderr[-2000:])
                self.assertIn("speaker_sdz_page_test: ok", out.stdout)

    def test_sdz_page_protocol_against_m1n1_guard(self):
        # The same protocol against m1n1's own guard state machine and runtime layer (the lock, the
        # 1 ms access wait, the all-ones dropped read), at both build levels.
        root = _guard_root()
        if root is None:
            self.skipTest("m1n1 SDZ guard worktree not present (set AA_M1N1_GUARD_ROOT)")
        header = (root / "src" / "hv_apple_audio_guard.h").read_text()
        tick = ["-DGUARD_SECONDARY_TICK"] if "secondary_tick_hz" in header else []
        with tempfile.TemporaryDirectory() as d:
            for level, defs, want in (("release", ["-DHV_APPLE_AUDIO_SDZ_RAISE"], "level RELEASE"),
                                      ("lease", ["-DHV_APPLE_AUDIO_SDZ_RAISE", "-DAA_SPK_STAGE_SILENT", "-DAA_SPK_GUARD_TEST"],
                                       "level RELEASE"),
                                      ("guard", [], "level GUARD")):
                exe = Path(d) / ("sdzg_" + level)
                subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I", str(COMMON / "include"),
                                "-DHV_APPLE_AUDIO_GUARD_HOST_TEST", *tick, *defs,
                                "-I", str(root / "src"), "-I", str(root / "tests"),
                                str(COMMON / "tests" / "speaker_sdz_guard_test.c"), *SOURCES,
                                str(root / "src" / "hv_apple_audio_guard.c"), "-o", str(exe)],
                               check=True, cwd=ROOT)
                out = subprocess.run([str(exe)], text=True, capture_output=True)
                self.assertEqual(out.returncode, 0, out.stdout + out.stderr)
                self.assertIn(want, out.stdout)
                self.assertIn("speaker_sdz_guard_test: ok", out.stdout)

    def test_guard_test_code_only_with_the_silent_ceiling(self):
        # The guard-checkpoint code (AA_SPK_GUARD_TEST) must not compile at a louder ceiling, and a build without it
        # must not contain it.
        src = str(COMMON / "src" / "speaker_supervisor.c")
        with tempfile.TemporaryDirectory() as d:
            for stage, ok in (([], False), (["-DAA_SPK_STAGE_S"], False), (["-DAA_SPK_STAGE_SILENT"], True)):
                run = subprocess.run(CFLAGS + stage + ["-DAA_SPK_GUARD_TEST", "-c", src, "-o", str(Path(d) / "t.o")],
                                     cwd=ROOT, capture_output=True, text=True)
                self.assertEqual(run.returncode == 0, ok, run.stderr[-800:])
                if not ok:
                    self.assertIn("AA_SPK_GUARD_TEST needs the silent stage", run.stderr)
            subprocess.run(CFLAGS + ["-DAA_SPK_STAGE_S", "-c", src, "-o", str(Path(d) / "s.o")], check=True, cwd=ROOT)
            names = subprocess.run(["nm", str(Path(d) / "s.o")], check=True, capture_output=True, text=True).stdout
            self.assertNotIn("SsLeaseTest", names)
            self.assertNotIn("SsClockTest", names)

    def test_a_failed_invalidate_leaves_no_entry(self):
        # Review of e09e15ca3, D1: the page entries of a mapping whose invalidate failed stayed in the table, and the
        # caller then freed the buffer.  The real AaDmaMap and AaDmaUnmap, compiled here with a DART that fails.
        dart = (ROOT / "drivers" / "audio" / "windows" / "src" / "dart.c").read_text()
        fns = dart[dart.index("NTSTATUS AaDmaMap("):dart.index("/*\n * Dx (review audio-0160 #1)")]
        src = """
#include <stdio.h>
#include <string.h>
#include "apple_audio_hw.h"
#include "apple_audio_machine.h"
#include "apple_dart.h"
#define _In_
#define _Inout_
#define VOID void
#define TRUE 1
#define FALSE 0
#define NT_SUCCESS(s) ((s) >= 0)
#define STATUS_SUCCESS 0
#define STATUS_INVALID_PARAMETER (-1)
#define STATUS_INTERNAL_ERROR (-2)
#define KeMemoryBarrier() ((void)0)
typedef int NTSTATUS;
typedef unsigned char BOOLEAN;
typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
typedef size_t SIZE_T;
typedef struct { void *Raw, *Va; struct { long long QuadPart; } Pa; SIZE_T Bytes; ULONGLONG Iova; BOOLEAN Mapped; } AA_RT_BUFFER;
typedef struct { const struct aa_machine *Machine; struct { volatile uint64_t *L2; } Dart; } CTX, *PAA_DEVICE_CONTEXT;
void AaDmaUnmap(PAA_DEVICE_CONTEXT Ctx, AA_RT_BUFFER *Buffer, BOOLEAN Invalidate); /* apple_audio_device.h */
static uint64_t g_l2[AA_DART_TABLE_ENTRIES], g_at_run;
static int g_runs, g_fail;
static int Entries(void) { int i, n = 0; for (i = 0; i < (int)AA_DART_TABLE_ENTRIES; i++) n += g_l2[i] != 0; return n; }
static NTSTATUS AaDartEnable(PAA_DEVICE_CONTEXT c) { (void)c; return 0; }
static NTSTATUS AaRunPlan(PAA_DEVICE_CONTEXT c, const struct aa_plan *p)
{ (void)c; (void)p; g_at_run = (uint64_t)Entries(); return ++g_runs <= g_fail ? -3 : 0; }
""" + fns + """
int main(void)
{
    static char mem[1];
    CTX c = {0};
    AA_RT_BUFFER b = {0};
    c.Machine = AaMachineFind("j313", 4);
    c.Dart.L2 = g_l2;
    b.Va = mem; b.Pa.QuadPart = 0x9df3f0000ll; b.Bytes = 2u * AA_DART_PAGE;
    if (!c.Machine || AaDmaMap(&c, &b, AA_RT_SPEAKER, 0) != 0 || !b.Mapped || b.Iova != 0x200000u || Entries() != 2) return 1;
    AaDmaUnmap(&c, &b, TRUE);
    if (b.Mapped || Entries() != 0 || g_runs != 2) return 2;
    for (g_fail = 1; g_fail <= 2; g_fail++) { /* the second invalidate, after the entries went, works or fails too */
        g_runs = 0;
        if (AaDmaMap(&c, &b, AA_RT_SPEAKER, 0) != -3) return 3; /* the first error is reported */
        if (Entries() != 0 || b.Mapped || b.Iova != 0) return 4;
        if (g_runs != 2 || g_at_run != 0) return 5; /* once more, with the entries gone */
        AaDmaUnmap(&c, &b, TRUE);               /* the callers do this as well */
        if (g_runs != 2) return 6;
    }
    puts("dart map: ok");
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / "map.c").write_text(src)
            subprocess.run(CFLAGS + [str(Path(d) / "map.c"), *SOURCES, "-lm", "-o", str(Path(d) / "map")], check=True, cwd=ROOT)
            out = subprocess.run([str(Path(d) / "map")], text=True, capture_output=True)
            self.assertEqual(out.returncode, 0, out.stdout + out.stderr)
            self.assertIn("dart map: ok", out.stdout)

    def test_dart_test_code_only_with_the_silent_ceiling(self):
        # The S-RING test switches (AA_SPK_DART_TEST) must not compile at a louder ceiling, nor with the guard test.
        with tempfile.TemporaryDirectory() as d:
            src = str(COMMON / "src" / "apple_audio_spk_rcpt.c")
            for stage, want in (([], "needs the silent stage"), (["-DAA_SPK_STAGE_S"], "needs the silent stage"),
                                (["-DAA_SPK_STAGE_SILENT"], None),
                                (["-DAA_SPK_STAGE_SILENT", "-DAA_SPK_GUARD_TEST"], "one test at a time")):
                run = subprocess.run(CFLAGS + stage + ["-DAA_SPK_DART_TEST", "-c", src, "-o", str(Path(d) / "t.o")],
                                     cwd=ROOT, capture_output=True, text=True)
                self.assertEqual(run.returncode == 0, want is None, run.stderr[-800:])
                if want:
                    self.assertIn("AA_SPK_DART_TEST: " + want, run.stderr)

    def test_amp_write_gate(self):
        # SPEAKER_STAGE3 4.8: the write list equals the TAS2770 plans' ops, everything else refused
        # (whole plan), volume/gain clamped to the protection limit, ACTIVE only after a volume write.
        with tempfile.TemporaryDirectory() as d:
            for defines, ceiling in (([], "0xc8"), (["-DAA_SPK_STAGE_SILENT"], "0xbf"), (["-DAA_SPK_STAGE_S"], "0x3c")):
                exe = _build(d, "speaker_amp_gate_test.c", "gate_" + ceiling, defines)
                out = subprocess.run([str(exe)], text=True, capture_output=True)
                self.assertEqual(out.returncode, 0, out.stderr[-2000:])
                self.assertIn(f"speaker_amp_gate_test: ok (ceiling {ceiling})", out.stdout)

    def test_c_suites_under_ubsan(self):
        # Cross-review finding 2 (int64 overflow in Step at coil - magnet > ~53.7 degC): every C
        # suite also runs with UndefinedBehaviorSanitizer, aborting on the first report.
        ub = ["-fsanitize=undefined", "-fno-sanitize-recover=all"]
        with tempfile.TemporaryDirectory() as d:
            for main, marker in (("apple_audio_core_test.c", "apple_audio_core_test: ok"),
                                 ("apple_audio_spk_model_test.c", "apple_audio_spk_model_test: ok"),
                                 ("apple_audio_spk_loop_test.c", "apple_audio_spk_loop_test: ok"),
                                 ("apple_audio_model_test.c", "apple_audio_model_test: ok"),
                                 ("speaker_sdz_page_test.c", "speaker_sdz_page_test: ok"),
                                 ("speaker_amp_gate_test.c", "speaker_amp_gate_test: ok"),
                                 ("apple_audio_spk_stream_test.c", "apple_audio_spk_stream_test: ok"),
                                 ("apple_audio_sense_test.c", "apple_audio_sense_test: ok"),
                                 ("apple_audio_spk_sense_test.c", "apple_audio_spk_sense_test: ok"),
                                 ("apple_audio_spk_shadow_test.c", "apple_audio_spk_shadow_test: ok")):
                out_exe = Path(d) / ("ub_" + main[:-2])
                subprocess.run(CFLAGS + ub + [str(COMMON / "tests" / main), *SOURCES, "-lm", "-o", str(out_exe)],
                               check=True, cwd=ROOT)
                out = subprocess.run([str(out_exe)], check=True, text=True, capture_output=True)
                self.assertIn(marker, out.stdout)
                self.assertNotIn("runtime error", out.stderr)

    def test_min_gain_constant_matches_equation(self):
        # -11.787 dB, rounded toward more attenuation to -11.79 dB (-1179 cdB).
        self.assertAlmostEqual(min_gain_db(), -11.7865, places=3)
        self.assertEqual(math.floor(min_gain_db() * 100), -1179)

    def test_integer_model_tracks_float_oracle(self):
        with tempfile.TemporaryDirectory() as d:
            exe = _build(d, "sp_trace.c", "trace")
            for cold in (1, 0):
                text = subprocess.run([str(exe), str(cold)], check=True, text=True,
                                      capture_output=True).stdout
                rows = [line.split() for line in text.splitlines() if not line.startswith(("nco", "dart"))]
                ref = _float_trace_both(cold)
                self.assertEqual(len(rows), len(ref))
                for got, exp in zip(rows, ref):
                    state, gain, coil_mdeg, mag_mdeg = int(got[1]), int(got[2]), int(got[3]), int(got[4])
                    self.assertEqual(state, 1, got)  # PROTECTED, never fault in this scenario
                    self.assertAlmostEqual(coil_mdeg / 1000, exp[2], delta=0.05, msg=got)
                    self.assertAlmostEqual(mag_mdeg / 1000, exp[3], delta=0.05, msg=got)
                    # integer gain is never less attenuating than the float model (1 cdB slack)
                    self.assertLessEqual(gain, exp[1] + 1.0, msg=got)
                    self.assertGreaterEqual(gain, exp[1] - 2.0, msg=got)

    def test_nco_matches_m1n1_reference(self):
        rel = Path("m1n1_windows") / "proxyclient" / "m1n1" / "hw" / "nco.py"
        candidates = [ROOT / rel]
        common = subprocess.run(["git", "rev-parse", "--path-format=absolute", "--git-common-dir"],
                                cwd=ROOT, text=True, capture_output=True).stdout.strip()
        if common:
            candidates.append(Path(common).parent / rel)
        nco_py = next((c for c in candidates if c.exists()), None)
        if nco_py is None:
            self.skipTest("m1n1 checkout not present")
        spec = importlib.util.spec_from_file_location("m1n1_nco_reference", nco_py)
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        with tempfile.TemporaryDirectory() as d:
            exe = _build(d, "sp_trace.c", "trace")
            text = subprocess.run([str(exe)], check=True, text=True, capture_output=True).stdout
        lines = [l.split()[1:] for l in text.splitlines() if l.startswith("nco")]
        self._check_dart_against_m1n1(text, nco_py.parents[3] / "src" / "dart.c")
        self.assertEqual(len(lines), 5)
        for rate, div, inc1, inc2 in lines:
            ref = mod.NCO.calc_regvals(900_000_000, int(rate))
            self.assertEqual([int(div), int(inc1), int(inc2)], [ref[1], ref[2], ref[3]], rate)
            self.assertAlmostEqual(mod.NCO.calc_rate(900_000_000, ref), int(rate), delta=1)

    def _check_dart_against_m1n1(self, text, dart_c):
        """DART t8020 encodings vs the m1n1 dart.c (MIT) definitions."""
        src = dart_c.read_text()
        def mask(hi, lo):
            return ((1 << (hi - lo + 1)) - 1) << lo
        d = {}
        for name, val in re.findall(r"#define (DART_\w+)\s+(.+)", src):
            d[name] = val.strip()
        def ev(name):
            v = d[name]
            m = re.fullmatch(r"GENMASK\((\d+), (\d+)\)", v)
            if m:
                return mask(int(m.group(1)), int(m.group(2)))
            m = re.fullmatch(r"BIT\((\d+)\)", v)
            if m:
                return 1 << int(m.group(1))
            return int(v, 0)
        off_mask, valid = ev("DART_T8020_PTE_OFFSET"), ev("DART_PTE_VALID")
        flags = (0xfff << 40) | ev("DART_T8020_PTE_DISABLE_SP") | valid  # SP_END=0xfff, SP_START=0
        self.assertEqual(ev("DART_PTE_SP_END"), mask(51, 40))
        rows = [l.split()[1:] for l in text.splitlines() if l.startswith("dart")]
        self.assertEqual(len(rows), 3)
        for pa, pte, l1, tcr, ttbr in rows:
            pa = int(pa)
            self.assertEqual(int(pte), ((pa >> 14 << 14) & off_mask) | flags)
            self.assertEqual(int(l1), ((pa >> 14 << 14) & off_mask) | valid)
            self.assertEqual(int(tcr), ev("DART_T8020_TCR_OFF") + 4 * 2)
            self.assertEqual(int(ttbr), ev("DART_T8020_TTBR_OFF") + 4 * 4 * 2)


def _float_trace_both(cold):
    # Two speakers with independent state; build them explicitly.
    rate, block = 48000.0, 4096
    step = 1 / rate
    a_c = step / (P["tau_coil"] + step)
    a_m = step / (P["tau_magnet"] + step)
    init_c = (P["t_limit"] - P["t_window"] - 1) if cold else P["t_limit"]
    init_m = P["t_ambient"] + (init_c - P["t_ambient"]) * P["tr_magnet"] / (P["tr_magnet"] + P["tr_coil"])
    st = [[init_c, init_m, init_c, init_m] for _ in range(2)]
    mg = -11.79
    rows = []
    for b in range(400):
        amp = min(b, 200) * 4915 // 200
        vs = [_cdiv(amp * (48 - abs(f % 96 - 48) * 2), 48) for f in range(96)]
        gains = []
        for spk in (0, 1):
            c, m, hc, hm = st[spk]
            for f in range(block):
                v = vs[f % 96]
                i = _cdiv(v * 31, 32)
                if spk == 1:
                    i = _cdiv(i, 2)
                p = (v / 32768 * P["vs_scale"]) * (i / 32768 * P["is_scale"])
                ct = m + p * P["tr_coil"]
                mt = P["t_ambient"] + p * P["tr_magnet"]
                c = ct * a_c + c * (1 - a_c)
                m = mt * a_m + m * (1 - a_m)
            hc = min(max(hc, c), c + P["t_hyst"])
            hm = min(max(hm, m), m + P["t_hyst"])
            red = (max(hc, hm) - (P["t_limit"] - P["t_window"])) / P["t_window"]
            g = mg * max(red, 0.0) * 100
            gains.append(0.0 if g > -1.0 else g)
            st[spk] = [c, m, hc, hm]
        rows.append((b, min(gains), st[0][0], st[0][1]))
    return rows


if __name__ == "__main__":
    unittest.main()
