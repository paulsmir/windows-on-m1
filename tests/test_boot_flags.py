"""tools/boot_flags.py and the platform/AGX launch-profile bits (F1 4.D)."""
import contextlib
import io
from pathlib import Path
import struct
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

import launch_profile  # noqa: E402
from bootstrap_image import BootstrapImageError, pack_bootstrap, parse_bootstrap  # noqa: E402
from standalone_image import ImageError, pack_image, parse_image  # noqa: E402
from tools import boot_flags  # noqa: E402

STAGE0 = b"\x10" * 0x3ff0 + b"ASIBOOT0" + b"\x11" * (0x4000 + 8)  # unaligned copy, like m1n1 rodata
STAGE1 = b"\x20" * 0x8000
FIRMWARE = bytes(range(256)) * 512


def two_stage(flags):
    inner = pack_image(STAGE1, FIRMWARE, layout_version=1, flags=flags)
    return pack_bootstrap(STAGE0, inner, flags=flags)


class LaunchProfileBitsTests(unittest.TestCase):
    def test_bits_match_the_m1n1_manifest_header(self):
        # m1n1 gpu/f1-platform-profile src/hv_autonomous_manifest.h
        self.assertEqual(launch_profile.PLATFORM_PRODUCTION_FLAG, 0x20)
        self.assertEqual(launch_profile.AGX_OFF_FLAG, 0x40)

    def test_round_trip_and_defaults(self):
        self.assertEqual(launch_profile.parse_profile().manifest_flags, 0x1)
        profile = launch_profile.parse_profile(platform="production", agx="off")
        self.assertEqual(profile.manifest_flags, 0x61)
        self.assertEqual(launch_profile.profile_from_manifest_flags(0x61), profile)
        decoded = launch_profile.profile_from_manifest_flags(0x25)
        self.assertEqual((decoded.debug.value, decoded.platform.value, decoded.agx.value),
                         ("uart", "production", "on"))
        # Host-wins is a UART-only variant.
        self.assertTrue(launch_profile.profile_from_manifest_flags(0x85).host_wins)
        self.assertEqual(launch_profile.parse_profile(debug="uart", host_wins=True).manifest_flags,
                         0x85)
        with self.assertRaises(ValueError):
            launch_profile.parse_profile(debug="off", host_wins=True)
        for flags in (0x80, 0x81, 0x89, 0x91, 0x100, 0x3C):
            with self.assertRaises(ValueError):
                launch_profile.profile_from_manifest_flags(flags)


class BootFlagsTests(unittest.TestCase):
    def test_safe_image_differs_only_in_flags_and_outer_crc(self):
        normal = two_stage(0x21)
        safe, old, new = boot_flags.flip(normal, launch_profile.AGX_OFF_FLAG, True)
        self.assertEqual((old, new), (0x21, 0x61))
        outer, inner = parse_bootstrap(safe)
        normal_outer, normal_inner = parse_bootstrap(normal)
        self.assertEqual(outer.flags, 0x61)
        self.assertEqual(parse_image(inner)[0].flags, 0x61)
        self.assertNotEqual(outer.crc32, normal_outer.crc32)
        # Stage 0 bytes are untouched; the inner image differs only in the flags word.
        self.assertEqual(safe[:outer.manifest_offset], normal[:normal_outer.manifest_offset])
        offset = parse_image(inner)[0].manifest_offset + 12
        self.assertEqual(inner[:offset], normal_inner[:offset])
        self.assertEqual(inner[offset + 4:], normal_inner[offset + 4:])
        self.assertEqual(struct.unpack_from("<I", inner, offset)[0], 0x61)
        # Clearing restores the original image byte for byte.
        restored, _, _ = boot_flags.flip(safe, launch_profile.AGX_OFF_FLAG, False)
        self.assertEqual(restored, normal)

    def test_one_stage_image(self):
        image = pack_image(STAGE1, FIRMWARE, layout_version=1, flags=0x1)
        safe, old, new = boot_flags.flip(image, launch_profile.AGX_OFF_FLAG, True)
        self.assertEqual((old, new), (0x1, 0x41))
        self.assertEqual(parse_image(safe)[0].flags, 0x41)
        self.assertEqual(len(safe), len(image))

    def test_refuses_mismatched_outer_and_inner_flags(self):
        inner = pack_image(STAGE1, FIRMWARE, layout_version=1, flags=0x1)
        image = pack_bootstrap(STAGE0, inner, flags=0x5)
        with self.assertRaisesRegex(ImageError, "outer flags"):
            boot_flags.flip(image, launch_profile.AGX_OFF_FLAG, True)

    def test_corrupt_input_is_refused(self):
        image = bytearray(two_stage(0x1))
        image[-1] ^= 1
        with self.assertRaises((BootstrapImageError, ImageError)):
            boot_flags.flip(bytes(image), launch_profile.AGX_OFF_FLAG, True)

    def test_cli_writes_output_and_never_edits_in_place(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "boot.bin"
            output = Path(directory) / "boot-safe.bin"
            source.write_bytes(two_stage(0x21))
            original = source.read_bytes()
            with contextlib.redirect_stdout(io.StringIO()) as out:
                self.assertEqual(boot_flags.main(["set", "agx-off", str(source),
                                                  "--output", str(output)]), 0)
            self.assertIn("agx=off", out.getvalue())
            self.assertEqual(source.read_bytes(), original)
            self.assertEqual(parse_bootstrap(output.read_bytes())[0].flags, 0x61)
            with contextlib.redirect_stdout(io.StringIO()) as out:
                self.assertEqual(boot_flags.main(["show", str(output)]), 0)
            self.assertIn("outer: flags=0x61", out.getvalue())
            with contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit):
                    boot_flags.main(["set", "agx-off", str(source), "--output", str(source)])
                with self.assertRaises(SystemExit):
                    boot_flags.main(["set", "agx-off", str(source)])
                with self.assertRaises(SystemExit):
                    boot_flags.main(["set", "gpu", str(source), "--output", str(output)])


if __name__ == "__main__":
    unittest.main()
