"""The AGX immediate flags keep their 64-bit values under the MSVC ABI.

Invariant caught: Mesa's generated agx_opcodes.h declares AGX_IMMEDIATE_* as
enumerators `(1ull << i)`. Under the MSVC ABI an enumerator is an int, so a
flag at bit 32 is 0: AGX_IMMEDIATE_SIMD_OP vanishes from the opcode table and
agx_pack never packs a reduction op. Every simd_reduce/simd_prefix then
executes as AND (EXP1306 disassembly "simd r4, r4, and"; FL 11_0 atomics
256/0/32 instead of 256/1515/1920; PSInvocations once per SIMD group). The
closure compiles the generated table against a projected header that declares
the flags as 64-bit constants.

The same width lost bit 58 of the texture and sampler state stores in a
preamble, agx_pack.c's (1ul << 58): "the offset is a constant". The GPU then
read the offset from an unwritten register (EXP3322). The closure's projection
writes 1ull, and its compiler flags refuse any constant shift that is too wide
for its type.
"""
from importlib.util import module_from_spec, spec_from_file_location
from pathlib import Path
import hashlib
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "drivers/apple-agx/mesa/scripts/build-asahi-runtime-closure.py"
FLAG = re.compile(r"(AGX_IMMEDIATE_\w+) = \(1ull << (\d+)\),")


def local(*parts):
    for base in (ROOT / ".local", ROOT.parents[1] / ".local"):
        path = base.joinpath(*parts)
        if path.exists():
            return path
    return None


def msvc_check(header_dir, flags):
    """clang targeting the MSVC ABI (freestanding: no Windows SDK on the
    host; util/macros.h reduced to the one macro the header uses): every flag
    equals its bit."""
    asserts = "".join('_Static_assert(%s == (1ull << %s), "%s");\n' % (n, b, n) for n, b in flags)
    with tempfile.TemporaryDirectory() as tmp:
        (Path(tmp) / "util").mkdir()
        (Path(tmp) / "util/macros.h").write_text("#define UNREACHABLE(msg) ((void)0)\n")
        unit = Path(tmp) / "flags.c"
        unit.write_text('#include "agx_opcodes.h"\n' + asserts)
        return subprocess.run(["clang", "--target=aarch64-pc-windows-msvc", "-ffreestanding",
                               "-fsyntax-only", "-I", str(header_dir), "-I", tmp, str(unit)],
                              capture_output=True, text=True)


class AgxImmediateFlagsLlp64(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.generated = local("accelerated-desktop-ad03", "mesa-build", "src", "asahi", "compiler")
        if cls.generated is None or shutil.which("clang") is None:
            raise unittest.SkipTest("generated Mesa compiler sources or clang not available")
        cls.header = cls.generated / "agx_opcodes.h"
        cls.flags = FLAG.findall(cls.header.read_text())
        spec = spec_from_file_location("closure_opcode_flags", SCRIPT)
        cls.closure = module_from_spec(spec)
        spec.loader.exec_module(cls.closure)

    def test_generated_enum_truncates_bit_32_under_msvc(self):
        self.assertGreater(len(self.flags), 32)
        result = msvc_check(self.generated, self.flags)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("AGX_IMMEDIATE_SIMD_OP", result.stderr)

    def test_projected_header_keeps_every_flag(self):
        with tempfile.TemporaryDirectory() as tmp:
            unit, include, provenance = self.closure.prepare_opcode_flags_source(
                self.generated / "agx_opcodes.c", Path(tmp))
            result = msvc_check(include, self.flags)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(unit.parent, include)
            self.assertEqual(unit.read_bytes(), (self.generated / "agx_opcodes.c").read_bytes())
            self.assertNotIn("enum agx_immediate", (include / "agx_opcodes.h").read_text())
            self.assertEqual(provenance["flags"], len(self.flags))

    def test_the_closure_compiles_the_projected_table_first(self):
        text = SCRIPT.read_text()
        self.assertIn("prepare_opcode_flags_source(", text)
        self.assertIn("includes.insert(0, opcode_include)", text)

    def compile_windows(self, source, *flags):
        return subprocess.run(["clang", "--target=aarch64-pc-windows-msvc", "-ffreestanding", "-w", *flags,
                               "-O2", "-S", "-emit-llvm", "-o", "-", "-xc", "-"],
                              input=source, capture_output=True, text=True)

    def state_store(self, text, kind):
        """the packing of agx_pack.c's state stores itself, compiled for Windows with constant operands"""
        case = text[text.index("   case AGX_OPCODE_TEX_STATE_STORE:"):text.index("   case AGX_OPCODE_IMAGE_WRITE: {")]
        raw = case[case.index("      uint64_t raw ="):case.index("      memcpy(")]
        unit = ("typedef unsigned long long uint64_t;\nenum { AGX_INDEX_REGISTER = 4, AGX_INDEX_IMMEDIATE = 3 };\n"
                "static const struct { struct { uint64_t exact; } encoding; } agx_opcodes_info[1] = {{{0x1000edu}}};\n"
                "struct ins { unsigned op, imm, scoreboard; struct { unsigned type; } src[2]; };\n"
                "uint64_t f(void) { struct ins v = {0, 6, 0, {{0}, {%s}}}, *I = &v; unsigned T = 96, U = 1;\n%s return raw; }\n"
                % (kind, raw))
        result = self.compile_windows(unit)
        self.assertEqual(result.returncode, 0, result.stderr)
        return int(re.search(r"ret i64 (-?\d+)", result.stdout).group(1)) & (1 << 64) - 1

    def projection(self):
        spec = spec_from_file_location("latency_schedule_llp64", SCRIPT.with_name("native-asahi-latency-schedule.py"))
        module = module_from_spec(spec)
        spec.loader.exec_module(module)
        return module

    def test_a_state_store_says_that_its_offset_is_a_constant(self):
        overlay = (ROOT / "drivers/apple-agx/mesa/windows-overlay/agx_pack.c").read_text()
        # the pinned evidence the package is made from today, and evidence made from the overlay as it is now
        pinned = overlay.replace("(1ull << 58)", "(1ul << 58)")
        self.assertEqual(hashlib.sha256(pinned.encode()).hexdigest(),
                         "447f210f538963d1f4a1d5d5386c5596c37c5548255cf9ffaaebf7c1d63a04dc")
        projected = [self.projection().project_pack(text) for text in (pinned, overlay)]
        self.assertEqual(projected[0], projected[1])
        register = 0x1000ed | 6 << 8 | 96 << 26 | 1 << 59
        for text in (overlay, projected[0]):
            self.assertEqual(self.state_store(text, "AGX_INDEX_IMMEDIATE"), register | 1 << 58)
            self.assertEqual(self.state_store(text, "AGX_INDEX_REGISTER"), register)

    def stops(self, source, architecture="arm64", file="u.c"):
        """does a unit with this text stop the build? With warnings of the pinned command line, which ours outrank"""
        self.closure.windows_argv = lambda command: command.split()
        flags = self.closure.compiler_flags(
            {"command": "clang-cl.exe /W3 -Wno-everything /c nir.c", "file": "nir.c"}, architecture)
        flags = [f.replace("/clang:", "") for f in flags if f.startswith(("-W", "/clang:"))]
        self.assertEqual(len(flags), 4)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / file
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(source)
            unit = Path(tmp) / "unit.c"
            unit.write_text('#include "%s"\n' % file)
            result = subprocess.run(["clang", "--target=aarch64-pc-windows-msvc", "-ffreestanding", *flags,
                                     "-fsyntax-only", str(unit)], capture_output=True, text=True)
        self.assertNotIn("unknown", result.stderr)
        return result.returncode != 0

    def test_the_closure_stops_where_a_value_loses_its_upper_bits(self):
        for architecture in ("arm64", "x64", "x86"):
            for value, stops in (("1ul << 58", True), ("1ull << 58", False), ("1u << 32", True)):
                self.assertEqual(self.stops("unsigned long long f(void) { return %s; }" % value, architecture), stops, value)
            for value, stops in (("1ull << 32", True), ("1ull << 30", False), ("0x100000000", True)):
                self.assertEqual(self.stops("enum e { E = %s };" % value, architecture), stops, value)
        # bit 31 stops too, but not in the two Mesa headers that have it
        for file, stops in (("other.h", True), ("src/compiler/nir/nir.h", False), ("src/vulkan/runtime/vk_meta.h", False)):
            self.assertEqual(self.stops("enum e { E = 1u << 31 };", file=file), stops, file)

    def test_the_drivers_own_receipt_passes_the_stop_on_x86(self):
        """the x86 UMD and OpenGL ICD take over the closure's flags: a pointer-sized value has 32 bits there"""
        text = (ROOT / "drivers/apple-agx/render-admission/umd/src/umd_draw_composer.c").read_text()
        start = re.search(r"\n    \w+ context=\(\w+\)render\.hContext;", text).start()
        body = text[start:text.index('    AdmissionUmdDiagnostic("native-render-callback"', start)]
        unit = ("typedef unsigned UINT; typedef unsigned long long ULONGLONG;\ntypedef __UINTPTR_TYPE__ UINT_PTR, ULONG_PTR;\n"
                "struct { void *hContext; UINT RenderCBSequence, NumAllocations, CommandLength; } render;\n"
                "UINT f(void) {%s return values[2]; }\n" % body)
        for target in ("i686", "x86_64", "aarch64"):
            result = subprocess.run(["clang", "--target=%s-pc-windows-msvc" % target, "-ffreestanding", "-fsyntax-only",
                                     "-Werror=shift-count-overflow", "-xc", "-"], input=unit, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, target + result.stderr)

    def test_the_two_headers_have_no_enumerator_above_bit_31(self):
        for name in ("src/compiler/nir/nir.h", "src/vulkan/runtime/vk_meta.h"):
            text = re.sub(r"/\*.*?\*/|//[^\n]*", "", (local("reference", "mesa") / name).read_text(), flags=re.S)
            values = [v for body in re.findall(r"\benum\b[^;{}()]*\{([^{}]*)\}", text) for v in re.findall(r"=\s*([^,]*)", body)]
            self.assertGreater(len(values), 2)
            for value in values:
                self.assertNotIn("64", value)
                self.assertNotRegex(value, r"ull|UL", value)
                for bit in re.findall(r"(?:BITFIELD_BIT\(|<<)\s*(\d+)", value):
                    self.assertLess(int(bit), 32, value)
                for number in re.findall(r"\b0x[0-9a-fA-F]+|\b\d+", value):
                    self.assertLess(int(number, 0), 1 << 32, value)

    def test_every_compiler_unit_sees_the_64_bit_flags(self):
        """clang-cl looks beside the includer first: agx_builder.h must stand beside the projected agx_opcodes.h"""
        with tempfile.TemporaryDirectory() as tmp:
            _, include, _ = self.closure.prepare_opcode_flags_source(self.generated / "agx_opcodes.c", Path(tmp))
            self.assertEqual((include / "agx_builder.h").read_bytes(), (self.generated / "agx_builder.h").read_bytes())


if __name__ == "__main__":
    unittest.main()
