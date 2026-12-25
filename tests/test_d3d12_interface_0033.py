"""C50 (D3D12-C50-interface-0033.md): the 0033 tables reuse the validated
0012/0003 fills and reassign the retyped members; no hardware involved."""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
HEADER = Path('/Volumes/pwdev/public_windows/.local/reference/wdk26100/d3d12umddi.h')
SOURCE = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp'


def typed_members(text, name):
    body = re.search(r'typedef struct ' + name + r'\s*\{(.*?)\}\s*' + name + r'\s*;', text, re.S)
    assert body, name
    return re.findall(r'\b(PFN\w+)\s+(pfn\w+)\s*;', body.group(1))


def fill_body(source, table):
    body = re.search(r'static void Fill' + table + r'\(' + table + r' &f\) \{(.*?)\n\}', source, re.S)
    assert body, table
    return body.group(1)


class D3d12Interface0033(unittest.TestCase):
    def setUp(self):
        if not HEADER.exists():
            self.skipTest('pinned WDK header absent')
        self.header = HEADER.read_text(errors='replace')
        self.source = SOURCE.read_text()

    def reassigned(self, table):
        return re.findall(r'AGX_ASSIGN\(' + table + r',\s*(pfn\w+)\s*,', fill_body(self.source, table))

    def changed(self, old, new):
        before = dict((m, t) for t, m in typed_members(self.header, old))
        return {m for t, m in typed_members(self.header, new) if before.get(m) != t}

    def test_every_retyped_core_member_is_reassigned(self):
        # A slot keeping its CORE_0012 entry would be called with the 0033
        # argument structures (the reinterpret_cast prefix fill).
        expected = self.changed('D3D12DDI_DEVICE_FUNCS_CORE_0012', 'D3D12DDI_DEVICE_FUNCS_CORE_0033')
        self.assertEqual(len(expected), 23)
        assigned = self.reassigned('D3D12DDI_DEVICE_FUNCS_CORE_0033')
        self.assertEqual(set(assigned), expected)
        self.assertEqual(len(assigned), len(expected))
        self.assertEqual([m for _, m in typed_members(self.header, 'D3D12DDI_DEVICE_FUNCS_CORE_0012')],
                         [m for _, m in typed_members(self.header, 'D3D12DDI_DEVICE_FUNCS_CORE_0033')])

    def test_every_retyped_or_added_list_member_is_assigned(self):
        expected = self.changed('D3D12DDI_COMMAND_LIST_FUNCS_3D_0003', 'D3D12DDI_COMMAND_LIST_FUNCS_3D_0033')
        self.assertEqual(len(expected), 9)
        assigned = self.reassigned('D3D12DDI_COMMAND_LIST_FUNCS_3D_0033')
        self.assertEqual(set(assigned), expected)
        self.assertEqual(len(assigned), len(expected))

    def test_every_retyped_or_added_0040_member_is_assigned(self):
        # C51: CORE_0040 reuses the CORE_0033 fill (prefix cast) and 3D_0040
        # the 3D_0033 fill; the pool/list/recorder members must be reassigned
        expected = self.changed('D3D12DDI_DEVICE_FUNCS_CORE_0033', 'D3D12DDI_DEVICE_FUNCS_CORE_0040')
        self.assertEqual(len(expected), 10)
        assigned = self.reassigned('D3D12DDI_DEVICE_FUNCS_CORE_0040')
        self.assertEqual(set(assigned), expected)
        self.assertEqual(len(assigned), len(expected))
        expected = self.changed('D3D12DDI_COMMAND_LIST_FUNCS_3D_0033', 'D3D12DDI_COMMAND_LIST_FUNCS_3D_0040')
        self.assertEqual(expected, {'pfnResetCommandList'})
        self.assertEqual(self.reassigned('D3D12DDI_COMMAND_LIST_FUNCS_3D_0040'), ['pfnResetCommandList'])

    def test_every_retyped_or_added_0070_member_is_assigned(self):
        # C52: CORE_0070 reuses the CORE_0040 fill and 3D_0062 the 3D_0040 fill
        expected = self.changed('D3D12DDI_DEVICE_FUNCS_CORE_0040', 'D3D12DDI_DEVICE_FUNCS_CORE_0070')
        self.assertEqual(len(expected), 24)
        assigned = self.reassigned('D3D12DDI_DEVICE_FUNCS_CORE_0070')
        self.assertEqual(set(assigned), expected)
        self.assertEqual(len(assigned), len(expected))
        expected = self.changed('D3D12DDI_COMMAND_LIST_FUNCS_3D_0040', 'D3D12DDI_COMMAND_LIST_FUNCS_3D_0062')
        self.assertEqual(len(expected), 10)
        assigned = self.reassigned('D3D12DDI_COMMAND_LIST_FUNCS_3D_0062')
        self.assertEqual(set(assigned), expected)
        self.assertEqual(len(assigned), len(expected))

    def test_every_retyped_or_added_0075_member_is_assigned(self):
        # C54: CORE_0075 reuses the CORE_0070 fill (an entry is inserted
        # before AddToStateObject, so both slots are reassigned) and 3D_0074
        # the 3D_0062 fill
        expected = self.changed('D3D12DDI_DEVICE_FUNCS_CORE_0070', 'D3D12DDI_DEVICE_FUNCS_CORE_0075')
        self.assertEqual(len(expected), 11)
        assigned = self.reassigned('D3D12DDI_DEVICE_FUNCS_CORE_0075')
        self.assertEqual(set(assigned), expected)
        self.assertEqual(len(assigned), len(expected))
        expected = self.changed('D3D12DDI_COMMAND_LIST_FUNCS_3D_0062', 'D3D12DDI_COMMAND_LIST_FUNCS_3D_0074')
        self.assertEqual(expected, {'pfnDispatchMesh'})
        self.assertEqual(self.reassigned('D3D12DDI_COMMAND_LIST_FUNCS_3D_0074'), ['pfnDispatchMesh'])
        # the members before the inserted entry keep their CORE_0070 positions
        old = [m for _, m in typed_members(self.header, 'D3D12DDI_DEVICE_FUNCS_CORE_0070')]
        new = [m for _, m in typed_members(self.header, 'D3D12DDI_DEVICE_FUNCS_CORE_0075')]
        self.assertEqual(old[:115], new[:115])

    def test_every_retyped_or_added_0094_member_is_assigned(self):
        # CORE_0088 reuses the CORE_0075 fill and 3D_0094 the 3D_0074 fill: a
        # slot left behind would read a CREATERESOURCE_0088 as a _0075
        expected = self.changed('D3D12DDI_DEVICE_FUNCS_CORE_0075', 'D3D12DDI_DEVICE_FUNCS_CORE_0088')
        self.assertEqual(len(expected), 4)
        assigned = self.reassigned('D3D12DDI_DEVICE_FUNCS_CORE_0088')
        self.assertEqual(set(assigned), expected)
        self.assertEqual(len(assigned), len(expected))
        expected = self.changed('D3D12DDI_COMMAND_LIST_FUNCS_3D_0074', 'D3D12DDI_COMMAND_LIST_FUNCS_3D_0094')
        self.assertEqual(expected, {'pfnBarrier', 'pfnOmSetAlphaBlendFactor'})
        self.assertEqual(set(self.reassigned('D3D12DDI_COMMAND_LIST_FUNCS_3D_0094')), expected)

    def test_interface_0076_is_the_sm6_default_with_opt_outs(self):
        versions = self.source[self.source.index('static HRESULT APIENTRY GetVersions('):]
        versions = versions[:versions.index('\n}\n')]
        self.assertIn(': InterfaceOptIn() == D3D12DDI_SUPPORTED_0076 ? 6u', versions)
        self.assertIn('if (!scanned && offered >= 6u) versions[n++] = D3D12DDI_SUPPORTED_0076;', versions)
        self.assertIn(': InterfaceOptIn() == D3D12DDI_SUPPORTED_0094 ? 7u', versions)
        self.assertIn('if (!scanned && offered == 7u) versions[n++] = D3D12DDI_SUPPORTED_0094;', versions)
        self.assertIn('if (offered >= 5u) versions[n++] = D3D12DDI_SUPPORTED_0042;', versions)
        self.assertIn('if (offered >= 4u) versions[n++] = D3D12DDI_SUPPORTED_0033;', versions)
        self.assertIn('const UINT offered = ShaderModel66() ? 8u : Negotiated0094() || Negotiated0076() ? 7u : Negotiated0042() ? 4u : Negotiated0033() ? 3u : 2u;',
                      self.source)
        # C55 (EXP1872): an SM6 process negotiates 0076 unless APPLE_AGX_D3D12_DDI
        # names 0012 (R1 build 2), 0033 or 0042; APPLE_AGX_D3D12_SM6=0 keeps 0003
        opt = self.source[self.source.index('static UINT64 InterfaceOptIn() {'):]
        opt = opt[:opt.index('\n}\n')]
        self.assertIn('if (!ShaderModel6Enabled()) return UINT64{0};', opt)
        self.assertIn('!= 4) return D3D12DDI_SUPPORTED_0076;', opt)
        self.assertIn(': !memcmp(value, "0012", 4) ? UINT64{0}', opt)

    def test_extended_features_table_is_filled_from_r2(self):
        # EXP1868: the 0033 runtime filled the core and list tables, then
        # asked for table type 8 (EXTENDED_FEATURES, 0x20 bytes) and failed
        # D3D12CreateDevice (E_NOTIMPL) when it was refused.
        fill = self.source[self.source.index('static HRESULT APIENTRY FillDDITable(D3D12DDI_HADAPTER, D3D12DDI_TABLE_TYPE type'):]
        fill = fill[:fill.index('\n}\n')]
        self.assertIn('case D3D12DDI_TABLE_TYPE_0020_EXTENDED_FEATURES:', fill)
        self.assertIn('if (NegotiatedR2())', fill)
        self.assertIn('FillTable<D3D12DDI_EXTENDED_FEATURES_FUNCS_0021>', fill)
        body = fill_body(self.source, 'D3D12DDI_EXTENDED_FEATURES_FUNCS_0021')
        expected = {m for _, m in typed_members(self.header, 'D3D12DDI_EXTENDED_FEATURES_FUNCS_0021')}
        self.assertEqual(set(re.findall(r'f\.(pfn\w+) =', body)), expected)

    def test_r2_caps_answer_only_r2_runtimes(self):
        # EXP1869: the 0033 runtime destroyed the device on an unanswered
        # 1062 (UMD-based queue priority) after the tables; R1 runtimes keep
        # the E_NOTIMPL they were validated with (EXP1866: 1069/1071 refused)
        caps = self.source[self.source.index('static HRESULT APIENTRY GetCaps('):]
        caps = caps[:caps.index('\n}\n')]
        for case in ('0023_UMD_BASED_COMMAND_QUEUE_PRIORITY', '0022_CPU_PAGE_TABLE_FALSE_POSITIVES',
                     '0030_PROTECTED_RESOURCE_SESSION_SUPPORT', 'EXECUTECOMMANDLISTS_PARALLELISM'):
            body = caps[caps.index('case D3D12DDICAPS_TYPE_%s:' % case):]
            body = body[:body.index('break;')]
            self.assertIn('NegotiatedR2()', body, case)
        self.assertIn('static bool NegotiatedR2() { return adapter_object.negotiated >= D3D12DDI_SUPPORTED_0021; }',
                      self.source)

    def test_untabled_r2_interface_fails_closed(self):
        # the scan profile may negotiate any WDK build; only interfaces with
        # tables here may fill one (a CORE_0012 fill of a larger table would
        # hand the runtime wrongly typed entries)
        fill = self.source[self.source.index('static HRESULT APIENTRY FillDDITable(D3D12DDI_HADAPTER, D3D12DDI_TABLE_TYPE type'):]
        self.assertIn('const bool tabled = !NegotiatedR2() || Negotiated0033() || Negotiated0042() || Negotiated0076() || Negotiated0094();', fill)
        self.assertIn('switch (tabled ? type : static_cast<D3D12DDI_TABLE_TYPE>(~0u)) {', fill)

    def test_scan_bound_numbers_every_wdk_build(self):
        # sNNN keeps the builds numbered <= NNN: InterfaceNumber must give
        # every D3D12DDI_SUPPORTED_00NN its NN (absolute builds from 0090)
        import re as _re
        minors = {int(m.group(1)): int(m.group(2)) for m in
                  _re.finditer(r'#define D3D12DDI_MINOR_VERSION_R(\d+) (\d+)', self.header)}
        builds = {m.group(1): int(m.group(2)) for m in
                  _re.finditer(r'#define D3D12DDI_BUILD_VERSION_(\d{4}) (\d+)', self.header)}
        body = self.source[self.source.index('static UINT InterfaceNumber('):]
        self.assertIn('return build >= 90u ? build : static_cast<UINT>((version >> 32) & 0xffffu) + build;', body)
        for name in ('0043', '0054', '0065', '0071', '0076', '0081', '0089', '0090', '0099'):
            release = _re.search(r'#define D3D12DDI_SUPPORTED_%s .*D3D12DDI_INTERFACE_VERSION_R(\d+)' % name, self.header)
            minor, build = minors[int(release.group(1))], builds[name]
            number = build if build >= 90 else minor + build
            self.assertEqual(number, int(name), name)

    def test_d3d12_admission_default_needs_the_native_owner(self):
        # C56: with the native owner every process gets D3D12 unless
        # APPLE_AGX_D3D12=0; a build without it (e.g. a WOW64 UMD compiled
        # from this file without the owner) would admit devices that execute
        # nothing, so it keeps the APPLE_AGX_D3D12=1 opt-in
        opener = self.source[self.source.index('extern "C" HRESULT APIENTRY OpenAdapter12('):]
        opener = opener[:opener.index('FillD3D12DDI_ADAPTERFUNCS')]
        owner = opener[opener.index('#ifdef APPLE_AGX_D3D12_NATIVE_OWNER'):opener.index('#else')]
        other = opener[opener.index('#else'):opener.index('#endif')]
        self.assertIn("== 1 && enabled[0] == '0')\n        return E_NOTIMPL;", owner)
        self.assertIn("!= 1 || enabled[0] != '1')\n        return E_NOTIMPL;", other)

    def test_tables_follow_the_negotiated_interface(self):
        # CORE_0012 and CORE_0033 have one size: the table is chosen by the
        # version CalcPrivateDeviceSize received, not by the size.
        self.assertIn('adapter_object.negotiated = (static_cast<UINT64>(arg->Interface) << 32) | arg->Version;',
                      self.source)
        fill = self.source[self.source.index('static HRESULT APIENTRY FillDDITable('):]
        for table in ('DEVICE_FUNCS_CORE_0088', 'COMMAND_LIST_FUNCS_3D_0094'):
            self.assertIn('hr = Negotiated0094()\n                 ? FillTable<D3D12DDI_%s>' % table, fill)
        for table in ('DEVICE_FUNCS_CORE_0075', 'COMMAND_LIST_FUNCS_3D_0074'):
            self.assertIn(': Negotiated0076()\n                 ? FillTable<D3D12DDI_%s>' % table, fill)
        for table in ('DEVICE_FUNCS_CORE_0040', 'COMMAND_LIST_FUNCS_3D_0040'):
            self.assertIn(': Negotiated0042()\n                 ? FillTable<D3D12DDI_%s>' % table, fill)
        for table in ('DEVICE_FUNCS_CORE_0033', 'COMMAND_LIST_FUNCS_3D_0033'):
            self.assertIn(': Negotiated0033()\n                 ? FillTable<D3D12DDI_%s>' % table, fill)

    def test_sm66_never_comes_with_64_bit_integers(self):
        # WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? Int64Ops at shader
        # model 6.6 obliges 64-bit atomics on raw and structured buffers, which
        # this GPU lacks: whoever reports Int64Ops must leave SM 6.6 out.
        for line in re.findall(r'.*[.>]Int64Ops = .*', self.source):
            self.assertIn('!ShaderModel66()', line)


if __name__ == '__main__':
    unittest.main()
