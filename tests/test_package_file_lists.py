"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? A file that the package installs but one of the lists does not know:
an ICD that stays in System32 after a removal and is loaded with the next package, a forwarder of another version, an
export that the forwarder does not pass on, an INF line that names a file under another name than the package has."""
import importlib.util
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
AGX = ROOT / 'drivers/apple-agx'
spec = importlib.util.spec_from_file_location('repack', ROOT / 'scripts/agx-finalize-repack-receipt.py')
repack = importlib.util.module_from_spec(spec)
spec.loader.exec_module(repack)


def read(path):
    return path.read_text(encoding='utf-8-sig').replace('\r\n', '\n')


INF = read(AGX / 'render-admission/AppleAgxRenderAdmission.inf')
REPACK = read(AGX / 'render-admission/scripts/repackage-driver.ps1')
VERIFY = read(AGX / 'render-admission/scripts/verify-package-version.ps1')
REMOVE = read(ROOT / 'scripts/agx-remove-experiment-driver.ps1')
REMOVE_OLD = read(AGX / 'windows/scripts/remove-experiment-driver.ps1')
SYSTEM32 = ['AppleAgxRenderAdmissionUmd.dll', 'AppleAgxOpenGLArm64.dll', 'AppleAgxOpenGLX64.dll',
            'AppleAgxRenderAdmissionUmdArm64.dll', 'AppleAgxRenderAdmissionUmdX64.dll']
STORE = ['AppleAgxRenderAdmission.sys', 'AppleAgxOpenGL32.dll', 'AppleAgxOpenGL64.dll']
FULL = STORE + SYSTEM32 + ['AppleAgxRenderAdmissionUmd32.dll']


def patched_inf():
    """The INF of the forwarder package: the two D3D lines that the package recipe adds, then the edits that
    repackage-driver.ps1 makes, with the anchors and the texts taken from the script."""
    text = INF
    for line, more in (('AppleAgxRenderAdmissionUmd.dll,,,0x4000', 'AppleAgxRenderAdmissionUmd%s.dll,,,0x4000'),
                       ('AppleAgxRenderAdmissionUmd.dll=1', 'AppleAgxRenderAdmissionUmd%s.dll=1')):
        assert text.count(line + '\n') == 1
        text = text.replace(line + '\n', '\n'.join([line, more % 'Arm64', more % 'X64']) + '\n')
    suffixes = re.search(r"foreach \(\$suffix in @\('', '(=1)'\)\)", REPACK).group(1)
    added = re.search(r'"AppleAgxOpenGL32\.dll\$suffix`r`n(AppleAgxOpenGL64\.dll)\$suffix"', REPACK).group(1)
    edits = [(r'(?m)^AppleAgxOpenGL32\.dll%s$' % s, [added + s]) for s in ('', suffixes)]
    pairs = re.findall(r"@\('(AppleAgxRenderAdmissionUmd[^']*)', '(AppleAgxOpenGL\{0\}[^']*)'\)", REPACK)
    assert len(pairs) == 2
    edits += [('(?m)^%s$' % anchor, [new.format('Arm64'), new.format('X64')]) for anchor, new in pairs]
    for anchor, lines in edits:
        found = re.findall(anchor, text)
        assert len(found) == 1, anchor
        text = re.sub(anchor, lambda m: '\n'.join([m.group(0)] + lines), text)
    return text


def directories(text):
    dirs = dict(re.findall(r'(?m)^(Admission\.\w+)=(\S+)$', re.search(r'\[DestinationDirs\](.*?)\n\[', text, re.S).group(1)))
    out = {}
    for name in re.search(r'(?m)^CopyFiles=(.+)$', text).group(1).split(','):
        body = re.search(r'\[%s\]\n(.*?)\n\[' % re.escape(name), text, re.S).group(1)
        for line in body.split('\n'):
            if line and not line.startswith(';'):
                out[line.split(',')[0]] = dirs[name]
    return out


def function(text):
    return re.search(r'(?ms)^function Get-InfCopiedFile.*?^\}\n', text).group(0)


class PackageFileLists(unittest.TestCase):
    def test_the_inf_of_the_package_copies_each_file_once_to_its_place(self):
        text = patched_inf()
        self.assertEqual(sorted(repack.inf_copied_files(text)), sorted(FULL))
        where = directories(text)
        self.assertEqual({n for n, d in where.items() if d == '11'}, set(SYSTEM32))
        self.assertEqual({n for n, d in where.items() if d == '13'}, set(STORE))
        self.assertEqual(where['AppleAgxRenderAdmissionUmd32.dll'], '10,SysWOW64')
        for name in FULL:
            self.assertEqual(len(re.findall(r'(?m)^%s=1$' % re.escape(name), text)), 1, name)
        named = re.search(r'(?m)^HKR,,OpenGLDriverName,%REG_SZ%,%13%\\(\S+)$', text).group(1)
        self.assertEqual(where[named], '13')

    def test_the_package_gets_the_files_under_the_names_of_the_inf(self):
        copied = set(re.findall(r"\(Join-Path \$Out '(\w+\.dll)'\)", REPACK))
        self.assertEqual(copied | {'AppleAgxRenderAdmission.sys'}, set(FULL))
        icd = read(AGX / 'windows/icd/build-icd-x86.ps1')
        for name in ('AppleAgxOpenGLX64', 'AppleAgxOpenGLArm64'):
            self.assertIn("'%s'" % name, icd)

    def test_removal_and_check_read_the_list_from_the_inf(self):
        self.assertEqual(function(VERIFY), function(REMOVE))
        for text, fixed in ((VERIFY, {'AppleAgxOpenGL32.dll'}), (REMOVE, {'AppleAgxRenderAdmissionUmd.dll'})):
            code = re.sub(r'(?m)#.*$', '', text)
            self.assertEqual(set(re.findall(r'AppleAgx\w+\.dll', code)), fixed)
        self.assertLess(REMOVE.index('$copies = @(Get-InfCopiedFile'), REMOVE.index('/remove-device'))
        self.assertLess(REMOVE.index('/delete-driver $Expected'), REMOVE.index('foreach ($file in @($sys) + $copies)'))
        self.assertIn('-or $result.Copies.Count', REMOVE)

    def test_a_held_file_does_not_stop_the_removal(self):
        # The behavior is in scripts/test-agx-remove-left-files.ps1 (Windows); here: both scripts have that code and
        # nothing between the deleted package and the receipt deletes a file in another way.
        block = r'(?ms)^\$LeftKey = .*?^function Clear-LeftFile.*?^\}\n'
        self.assertEqual(re.search(block, REMOVE).group(0), re.search(block, REMOVE_OLD).group(0))
        for text in (REMOVE, REMOVE_OLD):
            after = text[text.index('/delete-driver $Expected'):]
            order = [after.index(s) for s in ('{ Remove-InstalledFile $file })', 'Write-LeftFile ($earlier + $left)', 'sc.exe delete',
                                              'Cert:', 'FilesLeft = @($earlier + $left)', 'Set-Content -LiteralPath $ReceiptPath',
                                              'exact driver files remain')]
            self.assertEqual(order, sorted(order))
            self.assertEqual(re.findall(r'Remove-Item (\S+)', after), ['$cert'])
            self.assertRegex(text, r"!\[Environment\]::Is64BitProcess -or [^{]*\{ throw 'wrong host or privilege' \}")
            self.assertNotIn('ProgramData', text)  # ordinary users write there
            self.assertLess(text.index('$earlier = @(Clear-LeftFile)'), text.index('Get-PnpDevice -InstanceId'))

    def test_the_forwarder_and_the_arm64_icd_are_told_apart_before_the_output_is_touched(self):
        # Swapped arguments: render-admission/scripts/test-repackage-opengl.ps1 (Windows).
        target = re.search(r"\$OpenGLForwarder, 0xaa64, '([^']+)'\)", REPACK).group(1)
        native = read(AGX / 'windows/icd/forwarder/native.def')
        self.assertRegex(native, r'(?m)^\s*DrvValidateVersion=%s\s*$' % re.escape(target))
        self.assertLess(REPACK.index('if ($forwarder -cne $check[3])'), REPACK.index('$sys = Join-Path'))

    def test_the_forwarder_passes_on_every_driver_export(self):
        icd = re.findall(r'(?m)^\s*(Drv\w+)', read(AGX / 'windows/icd/agx_wgl_icd.def'))
        self.assertEqual(len(icd), 19)
        self.assertEqual(sorted(re.findall(r'"(Drv\w+)"', read(AGX / 'windows/icd/agx_icd_load_test.c'))), sorted(icd))
        for part, target in (('native', 'AppleAgxOpenGLArm64'), ('x64', 'AppleAgxOpenGLX64')):
            lines = read(AGX / ('windows/icd/forwarder/%s.def' % part)).split('\n')
            self.assertEqual(lines[0], 'EXPORTS')
            self.assertEqual(sorted(l.strip() for l in lines[1:] if l.strip()),
                             sorted('%s=%s.%s' % (n, target, n) for n in icd))

    def test_the_64_bit_icds_carry_the_package_version(self):
        for name in ('build-icd-x86.ps1', 'build-icd64-from-source.ps1'):
            text = read(AGX / 'windows/icd' / name)
            self.assertRegex(text, r"if ?\(\$Architecture -ne 'x86' -and !\$PackageBuild\) ?\{ ?throw")
        self.assertIn("'-PackageBuild',$PackageBuild)", text)
        self.assertIn('$objects += $res', read(AGX / 'windows/icd/build-icd-x86.ps1'))


if __name__ == '__main__':
    unittest.main()
