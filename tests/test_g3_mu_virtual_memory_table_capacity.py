"""Guard the PEI MMU descriptor array, including its terminator."""

from pathlib import Path
import re
import unittest


SOURCE = (Path(__file__).resolve().parents[1] / "mu/Silicon/Apple/T810XFamilyPkg/Library/MemoryInitPeiLib/MemoryInitPeiLib.c")


def descriptor_capacity(source: str) -> tuple[int, int]:
    limit = int(re.search(r"#define MAX_VIRTUAL_MEMORY_MAP_DESCRIPTORS\s+(\d+)", source).group(1))
    body = source.split("VOID BuildVirtualMemoryMap(OUT ARM_MEMORY_REGION_DESCRIPTOR **VirtualMemoryMap)\n{", 1)[1]
    writes = re.findall(r"VirtualMemoryTable\[(\+\+Index|Index)\]\.PhysicalBase\s*=\s*([^;]+);", body)
    assert writes and writes[0][0] == "Index" and writes[-1] == ("++Index", "0")
    assert sum(index == "Index" for index, _ in writes) == 1
    return 1 + sum(index == "++Index" for index, _ in writes), limit


def with_extra_entries(source: str, count: int) -> str:
    """The same table with count more regions written before the terminator."""
    terminator = source.rindex("VirtualMemoryTable[++Index].PhysicalBase")
    return source[:terminator] + "VirtualMemoryTable[++Index].PhysicalBase = 0x1000;\n  " * count + source[terminator:]


class VirtualMemoryTableCapacityTest(unittest.TestCase):
    def test_every_entry_and_the_terminator_fit(self):
        used, limit = descriptor_capacity(SOURCE.read_text())
        self.assertGreater(used, 1)
        self.assertLessEqual(used, limit)

    def test_one_entry_past_the_limit_is_detected(self):
        source = SOURCE.read_text()
        used, limit = descriptor_capacity(source)
        full, _ = descriptor_capacity(with_extra_entries(source, limit - used))
        self.assertEqual(full, limit)
        over, _ = descriptor_capacity(with_extra_entries(source, limit - used + 1))
        self.assertGreater(over, limit)

    def test_firmware_checks_and_allocates_by_the_same_limit(self):
        source = SOURCE.read_text()
        self.assertIn("ASSERT((Index + 1) <= MAX_VIRTUAL_MEMORY_MAP_DESCRIPTORS);", source)
        self.assertIn("sizeof (ARM_MEMORY_REGION_DESCRIPTOR) * MAX_VIRTUAL_MEMORY_MAP_DESCRIPTORS", source)


if __name__ == "__main__":
    unittest.main()
