"""Real driver sources with the real Windows headers, running on this Mac.

The Windows headers are not in the repository (tests that need them are
skipped without them).  A source is preprocessed for Windows ARM64, then its
types are rewritten so that the host compiler gives them the sizes they have
there: long is 32 bits, an enum is an int.  What is missing at link time gets a
stub that stops the test when it is called.
"""
import os
import re
import shutil
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / "drivers/apple-agx/render-admission"
DCP = ROOT / "drivers/apple-dcp"
COMMON = ROOT / "drivers/apple-extdisplay/common"
HOST = ["-std=c17", "-target", "arm64-apple-macos14", "-fms-extensions", "-fms-compatibility",
        "-fms-compatibility-version=19.44", "-mms-bitfields", "-fshort-wchar", "-fno-builtin",
        "-Wno-everything", "-g", "-O1", "-fsanitize=address,undefined",
        "-fno-sanitize-recover=all", "-fno-sanitize=null,object-size"]  # CONTAINING_RECORD
DEFINES = """_ARM64_ ARM64 _WIN64 WINNT=1 _WIN32_WINNT=0x0A00 WINVER=0x0A00 NTDDI_VERSION=0x0A000010
DEPRECATE_DDK_FUNCTIONS=1 DXGKDDI_INTERFACE_VERSION=DXGKDDI_INTERFACE_VERSION_WDDM3_2
ADMISSION_GPUVA_G1B_PAGE_PROFILE=16 ADMISSION_GPUVA_G1B_ALLOCATION_HINT=0
APPLE_AGX_PLATFORM_EXTERNAL_RENDER_ONLY=1 APPLE_AGX_FULL_CONTEXT0_BROKER=1
APPLE_AGX_GPUVA_G3_QUALIFICATION=1 APPLE_AGX_EXP907_FRAME_RECEIPT=1""".split()


def _headers():
    bases = [Path(os.environ["AGX_LOCAL_TREE"])] if "AGX_LOCAL_TREE" in os.environ else []
    for base in bases + [ROOT / ".local"] + [p / ".local" for p in ROOT.parents]:
        path = base / "reference/winsdk26100"
        if (path / "km").is_dir():
            return path
    return None


def _clang_cl():
    brew = sorted(Path("/opt/homebrew/opt").glob("llvm*/bin/clang-cl"))
    return shutil.which("clang-cl") or (str(brew[-1]) if brew else None)


WDK, CLANG_CL = _headers(), _clang_cl()
AVAILABLE = bool(WDK and CLANG_CL and os.uname().sysname == "Darwin")


# Hardware and shared data of the kernel, which a test puts in their place.
_CALLS = {"READ_REGISTER_ULONG": "NtRead32", "WRITE_REGISTER_ULONG": "NtWrite32",
          "READ_REGISTER_ULONG64": "NtRead64", "WRITE_REGISTER_ULONG64": "NtWrite64"}
_OURS = """extern unsigned char NtSharedData[];
unsigned int NtRead32(const volatile void *); unsigned __int64 NtRead64(const volatile void *);
void NtWrite32(volatile void *, unsigned int); void NtWrite64(volatile void *, unsigned __int64);
"""


def _redirect(text):
    """The driver's own lines call the test; the headers stay as they are."""
    text = re.sub(r"0xFFFFF78000000000(?:UI64|ULL)?", "((unsigned __int64)NtSharedData)", text,
                  flags=re.I)
    parts = re.split(r"^(#\s*(?:line\s+)?\d+ .*)$", text, flags=re.M)
    for i in range(1, len(parts), 2):
        if "winsdk26100" not in parts[i]:
            parts[i + 1] = re.sub(r"\b(%s)\b" % "|".join(_CALLS), lambda m: _CALLS[m[1]],
                                  parts[i + 1])
    return _OURS + "".join(parts)


def _convert(text):
    text = _redirect(text)
    text = re.sub(r"^\s*#pragma\s+alloc_text.*$", "", text, flags=re.M)
    text = re.sub(r"\blong\s+long\b", "__int64", text)
    text = re.sub(r"\blong\b", "int", text)
    text = re.sub(r"\bint\s+int\b", "int", text)
    text = re.sub(r"\b__int64\s+int\b", "__int64", text)
    text = re.sub(r"typedef\s+(?:unsigned\s+__int64|__int64\s+unsigned(?:\s+int)?)\s+size_t;",
                  "typedef __SIZE_TYPE__ size_t;", text)

    def enum(match):
        body = re.sub(r"\b(0[xX][89a-fA-F][0-9a-fA-F]{7}[uUlL]*)\b", r"(int)\1", match[2])
        return "enum%s : int {%s}" % (match[1] or "", body)
    # The headers define these two in every object file.
    weak = "#pragma weak __nop\n#pragma weak ReadTimeStampCounter\n"
    return weak + "enum _POOL_TYPE : int;\n" + re.sub(r"\benum(\s+\w+)?\s*\{([^{}]*)\}", enum, text)


def windows_object(source, out, *defines, includes=()):
    """An object file of a source that includes Windows headers."""
    flags = ["--target=aarch64-pc-windows-msvc", "/nologo", "/E", "/kernel", "/W3"]
    flags += ["/D" + d for d in [*DEFINES, *defines]]
    flags += ["/I%s" % d for d in (RENDER / "include", ROOT / "drivers/apple-agx/shared/include",
                                   DCP / "core/include", DCP / "hw", COMMON / "include",
                                   ROOT / "drivers/apple-typec/shared/include", *includes)]
    for d in ("km", "km/crt", "shared", "msvc", "um"):
        flags += ["/imsvc", str(WDK / d)]
    text = subprocess.run([CLANG_CL, *flags, str(source)], capture_output=True, text=True)
    if text.returncode:
        raise AssertionError(text.stderr[-3000:])
    converted = Path(str(out) + ".i")
    converted.write_text(_convert(text.stdout))
    subprocess.run(["clang", "-x", "c", *HOST, "-c", str(converted), "-o", str(out)], check=True)
    converted.unlink()
    return out


def plain_object(source, out, *flags):
    """An object file of a portable source."""
    subprocess.run(["clang", "-std=c11", "-target", "arm64-apple-macos14", "-g", "-O1", "-Wall",
                    "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                    "-I", str(DCP / "core/include"), "-I", str(DCP / "hw"),
                    "-I", str(COMMON / "include"), "-I", str(RENDER / "include"), *flags,
                    "-c", str(source), "-o", str(out)], check=True)
    return out


def _symbols(objects, flag):
    out = subprocess.run(["nm", flag, *map(str, objects)], check=True, capture_output=True,
                         text=True).stdout
    return {line.split()[-1] for line in out.splitlines()
            if line.strip() and not line.endswith(":")}


def link(objects, exe):
    """Links; every missing Windows or driver function becomes a stopping stub."""
    missing = _symbols(objects, "-u") - _symbols(objects, "-gU")
    stub = Path(str(exe) + ".stub.c")
    names = sorted(n[1:] for n in missing
                   if re.match(r"_(Admission|AppleAgx|Apple|Dex|Nt|Zw|Ke|Ex|Io|Mm|Rtl|Ob|Ps|Dxgk|Aux|Etw|Po"
                               r"|Dbg|Fs|READ_REG|WRITE_REG|_)", n)
                   and not re.match(r"___(asan|ubsan|stack|sanitizer|chkstk|darwin|bzero|std)", n))
    stub.write_text("#include <stdio.h>\n#include <stdlib.h>\n" + "".join(
        'void %s(void) { fprintf(stderr, "called: %s\\n"); abort(); }\n' % (n, n) for n in names))
    subprocess.run(["clang", "-w", "-target", "arm64-apple-macos14",
                    "-fsanitize=address,undefined", *map(str, objects), str(stub), "-o",
                    str(exe)], check=True)
    return exe
