"""The submit parser and the scene builder agree on which renders are valid.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
A render the parser accepts and the builder refuses. On the deferred path
(another context's job holds the render slot) such a job is already queued
when the worker finds out, and the failed bind faults the scheduler for every
process. The opposite direction is held too: a job composed as the drivers
compose it is never refused.
"""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SHARED = ROOT / "drivers/apple-agx/shared"
SOURCES = ("apple_agx_g4_builder.c", "apple_agx_g4_submit.c",
           "apple_agx_render_template.generated.c", "apple_agx_render_template_rebase.c",
           "apple_agx_render_template_vm_slot.c", "apple_agx_relocation.c",
           "apple_agx_exp208_adapter.c")


def build(tmp, shared=SHARED, flags=("-O1", "-fsanitize=address,undefined")):
    binary = Path(tmp) / "corpus"
    subprocess.run([
        os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra", "-Werror",
        *flags, "-I", str(shared / "include"), str(ROOT / "tests/g4_render_rules_corpus.c"),
        *[str(shared / "src" / name) for name in SOURCES], "-o", str(binary)], check=True)
    return binary


def mutant(tmp, old, new, name="include/apple_agx_g4_render_rules.h"):
    """A copy of the shared tree with one rule changed."""
    shared = Path(tmp) / "shared"
    for part in ("include", "src"):
        (shared / part).mkdir(parents=True)
        for source in (SHARED / part).iterdir():
            if source.is_file():
                (shared / part / source.name).symlink_to(source)
    text = (SHARED / name).read_text()
    assert text.count(old) == 1, old
    (shared / name).unlink()
    (shared / name).write_text(text.replace(old, new))
    return shared


class G4RenderRules(unittest.TestCase):
    def test_accepted_renders_are_built_and_driver_renders_accepted(self):
        with tempfile.TemporaryDirectory(prefix="g4-rules-") as tmp:
            ran = subprocess.run([str(build(tmp)), "40000"], capture_output=True,
                                 text=True, timeout=120)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)
            self.assertIn("PASS", ran.stdout)

    def test_the_corpus_sees_a_missing_or_stricter_rule(self):
        submit = "src/apple_agx_g4_submit.c"
        for old, new, name in (
                # the parser forgets the shared rules, the heap range or version 1
                ("      if (rule) return refuse_rule(access, AppleAgxG4AccessRender, rule);",
                 "      (void)rule;", submit),
                ("  if (header.Magic == APPLE_AGX_G4_PRIVATE_MAGIC && preempt_bytes &&\n",
                 "  if (0 &&\n", submit),
                ("    if (header_v2.Process[APPLE_AGX_G4_HEAP_RANGE].Bytes !=\n"
                 "        APPLE_AGX_G4_HEAP_RANGE_BYTES)", "    if (0)", submit),
                # ... or one of its own rules
                ("(render->IspDbiasBase & 63ULL)", "(0)", submit),
                ("render.SamplerCount * APPLE_AGX_G4_SAMPLER_BYTES, 0);", "1u, 0);", submit),
                ("(render->SamplerCount != 0u) != (render->SamplerHeap != 0ULL)", "0", submit),
                ("(render->FragmentHelper.Binary == 0u) !=\n"
                 "      (render->FragmentHelper.Data == 0ULL)", "0", submit),
                # rules that would refuse what the drivers send
                ("(render->IspScissorBase & 63ULL)", "(render->IspScissorBase & 127ULL)", submit),
                ("render->SamplerCount > APPLE_AGX_G4_MAX_SAMPLERS",
                 "render->SamplerCount >= APPLE_AGX_G4_MAX_SAMPLERS", submit),
                ("(render->IspZlsPixels & 0x7fffu) >= 16384u",
                 "(render->IspZlsPixels & 0x7fffu) >= 16383u", submit),
                ("if (first->Size < minimum) return 15u;",
                 "if (first->Size <= minimum) return 15u;",
                 "include/apple_agx_g4_render_rules.h")):
            with self.subTest(old), tempfile.TemporaryDirectory(prefix="g4-rules-") as tmp:
                binary = build(tmp, mutant(tmp, old, new, name), ("-O1",))
                ran = subprocess.run([str(binary), "40000"], capture_output=True,
                                     text=True, timeout=120)
                self.assertNotEqual(ran.returncode, 0, "not seen: " + old)


if __name__ == "__main__":
    unittest.main()
