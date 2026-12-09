"""T1 (gpu-line-etw-provider-plan.md): the KMD TraceLogging provider.

Real bugs these invariants catch:
- a provider GUID that is not the ETW name hash of "AppleAgx.Kmd" (sessions
  enabling *AppleAgx.Kmd or the decoder's GUID would see nothing);
- a registration left behind by a failed DxgkInitialize (the image unloads
  without DxgkDdiUnload: the provider's enable callback would point into
  freed code) or never undone at unload;
- an ETW call reachable from the ISR or a DPC (the design writes only at
  PASSIVE; the walk below starts from the registered routines, not from a
  handwritten list).
"""
import hashlib
import pathlib
import re
import unittest
import uuid

ROOT = pathlib.Path(__file__).resolve().parents[1]
RENDER = ROOT / "drivers" / "apple-agx" / "render-admission"
SRC = RENDER / "src"
HEADER = (RENDER / "include" / "render_etw.h").read_text()
ETW = (SRC / "etw_windows.c").read_text()
DRIVER = (SRC / "driver.c").read_text()
LIFECYCLE = (SRC / "lifecycle.c").read_text()
PROJECT = (RENDER / "AppleAgxRenderAdmission.vcxproj").read_text()

ETW_NAMESPACE = bytes.fromhex("482C2DB2C39047C887F81A15BFC130FB")


def etw_name_guid(name):
    digest = bytearray(hashlib.sha1(
        ETW_NAMESPACE + name.upper().encode("utf-16-be")).digest()[:16])
    digest[7] = (digest[7] & 0x0F) | 0x50
    return uuid.UUID(bytes_le=bytes(digest))


def strip_comments(source):
    source = re.sub(r"/\*.*?\*/", " ", source, flags=re.S)
    return re.sub(r"//[^\n]*", " ", source)


def body(source, name):
    match = re.search(rf"\b{name}\s*\([^;{{]*?\)\s*\{{", source, re.S)
    assert match, name
    depth, index = 1, match.end()
    while depth:
        depth += {"{": 1, "}": -1}.get(source[index], 0)
        index += 1
    return source[match.end():index - 1]


KEYWORDS = {"if", "for", "while", "switch", "return", "sizeof", "do", "else"}


def function_table():
    """Top-level function definitions of every KMD source: name -> body."""
    table = {}
    for path in sorted(SRC.glob("*.c")):
        text = strip_comments(path.read_text())
        depth, index = 0, 0
        for match in re.finditer(r"[{}]", text):
            pass
        index = 0
        while index < len(text):
            char = text[index]
            if char == "{":
                if depth == 0:
                    head = text[max(0, index - 400):index]
                    found = re.search(r"\b([A-Za-z_]\w*)\s*\(([^;{}()]|\([^()]*\))*\)\s*$", head)
                    start = index
                    level = 1
                    index += 1
                    while level and index < len(text):
                        level += {"{": 1, "}": -1}.get(text[index], 0)
                        index += 1
                    if found and found.group(1) not in KEYWORDS:
                        table.setdefault(found.group(1), "")
                        table[found.group(1)] += text[start:index]
                    continue
            index += 1
    return table


def interrupt_roots(table):
    roots = set()
    driver = strip_comments(DRIVER)
    for ddi in ("DxgkDdiInterruptRoutine", "DxgkDdiDpcRoutine"):
        match = re.search(rf"\.{ddi}\s*=\s*(\w+)", driver)
        assert match, ddi
        roots.add(match.group(1))
    for path in SRC.glob("*.c"):
        text = strip_comments(path.read_text())
        roots.update(re.findall(r"KeInitializeDpc\s*\([^,]+,\s*(\w+)", text))
        # DxgkCbSynchronizeExecution(handle, routine, ...): runs at DIRQL.
        roots.update(re.findall(
            r"DxgkCbSynchronizeExecution\s*\(\s*[^,]+,\s*\(?(?:PKSYNCHRONIZE_ROUTINE\)\s*)?(\w+)",
            text))
    return {root for root in roots if root in table}


def closure(table, roots):
    seen, pending = set(), list(roots)
    while pending:
        name = pending.pop()
        if name in seen:
            continue
        seen.add(name)
        # calls only: a routine passed by pointer (IoQueueWorkItem, a work
        # thread) runs later at PASSIVE; DPC and SynchronizeExecution
        # routines passed by pointer are roots of their own above.
        for ident in set(re.findall(r"\b([A-Za-z_]\w*)\s*\(", table.get(name, ""))):
            if ident in table and ident not in seen:
                pending.append(ident)
    return seen


class EtwProviderContractTests(unittest.TestCase):
    def test_guid_is_the_etw_name_hash_of_the_provider_name(self):
        name = re.search(r'ADMISSION_ETW_PROVIDER_NAME "([^"]+)"', HEADER).group(1)
        text = re.search(r'ADMISSION_ETW_PROVIDER_GUID_TEXT "([^"]+)"', HEADER).group(1)
        self.assertEqual(name, "AppleAgx.Kmd")
        # the algorithm reproduces TraceLoggingProvider.h's own example
        self.assertEqual(str(etw_name_guid("MyProvider")),
                         "b3864c38-4273-58c5-545b-8b3608343471")
        self.assertEqual(text, str(etw_name_guid(name)))
        fields = re.search(
            r"TRACELOGGING_DEFINE_PROVIDER\(\s*\w+\s*,\s*ADMISSION_ETW_PROVIDER_NAME\s*,"
            r"\s*\(([^)]*)\)\s*\)", ETW).group(1)
        values = [int(v, 16) for v in fields.replace(" ", "").split(",")]
        guid = uuid.UUID(text)
        expected = [guid.fields[0], guid.fields[1], guid.fields[2]] + list(guid.bytes[8:])
        self.assertEqual(values, expected)

    def test_one_register_one_unregister_in_the_provider_file_only(self):
        self.assertEqual(len(re.findall(r"\bTraceLoggingRegister\s*\(", strip_comments(ETW))), 1)
        self.assertEqual(len(re.findall(r"\bTraceLoggingUnregister\s*\(", strip_comments(ETW))), 1)
        for path in SRC.glob("*.c"):
            if path.name == "etw_windows.c":
                continue
            text = path.read_text()
            self.assertNotIn("TraceLoggingProvider.h", text, path.name)
            self.assertNotRegex(text, r"\bTraceLogging\w*\s*\(", path.name)
        self.assertIn(r"src\etw_windows.c", PROJECT)

    def test_driver_entry_unregisters_on_every_exit_after_registering(self):
        entry = strip_comments(body(DRIVER, "DriverEntry"))
        self.assertEqual(entry.count("AdmissionEtwRegister()"), 1)
        after = entry[entry.index("AdmissionEtwRegister()"):]
        returns = re.findall(r"\breturn\b\s*([^;]*);", after)
        self.assertEqual(returns, ["status"], "one exit after the register")
        init = after.index(";", after.index("status = DxgkInitialize(")) + 1
        guard = re.search(
            r"if\s*\(\s*!NT_SUCCESS\(status\)\s*\)\s*AdmissionEtwUnregister\(\)\s*;",
            after[init:])
        self.assertIsNotNone(guard, "a failed DxgkInitialize must unregister")
        self.assertNotRegex(after[init:init + guard.start()], r"\bstatus\s*=",
                            "status reassigned between init and the guard")
        # nothing before the register can fail out of DriverEntry with it held
        self.assertLess(entry.index("AdmissionEtwRegister()"), entry.index("DxgkInitialize("))

    def test_unload_unregisters(self):
        unload = strip_comments(body(LIFECYCLE, "AdmissionDdiUnload"))
        self.assertIn("AdmissionEtwUnregister();", unload)
        self.assertIn("initialization.DxgkDdiUnload = AdmissionDdiUnload;", DRIVER)

    def test_register_is_idempotent_and_unregister_pairs_with_it(self):
        reg = strip_comments(body(ETW, "AdmissionEtwRegister"))
        unreg = strip_comments(body(ETW, "AdmissionEtwUnregister"))
        self.assertRegex(reg, r"InterlockedCompareExchange\(&AdmissionEtwRegistered, 1, 0\) != 0\)\s*return;")
        self.assertRegex(unreg, r"InterlockedCompareExchange\(&AdmissionEtwRegistered, 0, 1\) != 1\)\s*return;")
        self.assertLess(reg.index("InterlockedCompareExchange"), reg.index("TraceLoggingRegister"))
        self.assertLess(unreg.index("InterlockedCompareExchange"), unreg.index("TraceLoggingUnregister"))

    def test_no_etw_call_in_the_isr_dpc_closure(self):
        table = function_table()
        roots = interrupt_roots(table)
        reach = closure(table, roots)
        # the walk must see the real interrupt paths, or it proves nothing
        for name in ("AdmissionDdiInterruptRoutine", "AdmissionDdiDpcRoutine",
                     "AdmissionPlatformMailboxInterrupt", "AdmissionPlatformMailboxDpc",
                     "AdmissionNotifyCompletionAtInterrupt"):
            self.assertIn(name, reach, name)
        etw_api = set(re.findall(r"\b(AdmissionEtw\w+)\s*\(", HEADER))
        self.assertTrue(etw_api)
        for name in sorted(reach):
            text = table[name]
            self.assertNotRegex(text, r"\bTraceLogging\w*\s*\(", name)
            for api in etw_api:
                self.assertNotRegex(text, rf"\b{api}\s*\(", f"{name} calls {api}")


if __name__ == "__main__":
    unittest.main()
