"""Pinned D3D12 ABI coverage; no hardware or packaged driver is involved."""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
HEADER = Path('/Volumes/pwdev/public_windows/.local/reference/wdk26100/d3d12umddi.h')
SOURCE = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp'
ROOT_LAYOUT = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_r1_root_layout.h'
TABLES = ('D3D12DDI_ADAPTERFUNCS', 'D3D12DDI_DEVICE_FUNCS_CORE_0003',
          'D3D12DDI_COMMAND_LIST_FUNCS_3D_0003',
          'D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001')


def members(text, name):
    body = re.search(r'typedef struct ' + name + r'\s*\{(.*?)\}\s*' + name + r'\s*;', text, re.S)
    assert body, name
    return re.findall(r'\b(pfn\w+)\s*;', body.group(1))


class D3d12AbiGate(unittest.TestCase):
    def test_every_negotiated_member_assigned_once(self):
        if not HEADER.exists():
            self.skipTest('pinned WDK header absent')
        source = SOURCE.read_text()
        header = HEADER.read_text(errors='replace')
        for table in TABLES:
            with self.subTest(table=table):
                expected = members(header, table)
                assignments = re.findall(r'AGX_ASSIGN\(' + table + r',\s*(pfn\w+)\s*,', source)
                if table == 'D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001':
                    assignments += re.findall(r'f\.(pfnUnused2?)\s*=\s*nullptr;', source)
                self.assertEqual(set(assignments), set(expected))
                self.assertEqual(len(assignments), len(expected))

    def test_adapter_handle_is_a_driver_object(self):
        # A3 (EXP1343): a NULL driver adapter handle made the runtime refuse
        # the adapter before GetSupportedVersions.
        source = SOURCE.read_text()
        self.assertNotIn('hAdapter.pDrvPrivate = nullptr', source)
        self.assertIn('arg->hAdapter.pDrvPrivate = &adapter_object;', source)
        self.assertIn('adapter_object.runtime = arg->hRTAdapter;', source)

    def test_no_unimplemented_feature_is_advertised(self):
        source = SOURCE.read_text()
        self.assertIn('D3D12DDI_SUPPORTED_0003', source)
        # C1: the development profile (APPLE_AGX_D3D12=1, checked first in
        # OpenAdapter12) answers only the 3D pipeline caps with FL 11_0.
        self.assertEqual(source.count('D3D12DDI_3DPIPELINELEVEL_11_0'), 1)
        self.assertIn('static const D3D12DDI_3DPIPELINELEVEL kProfileLevel = D3D12DDI_3DPIPELINELEVEL_11_0;', source)
        # FL 11_1 by default since EXP1890/1891 (C62A, C57A, C60A at 11_1);
        # APPLE_AGX_D3D12_FL111=0 keeps a process at 11_0
        level = source[source.index('static D3D12DDI_3DPIPELINELEVEL ProfileLevel() {'):]
        level = level[:level.index('\n}\n')]
        self.assertIn('GetEnvironmentVariableA("APPLE_AGX_D3D12_FL111", value, sizeof(value)) == 1', level)
        self.assertIn("value[0] == '0'", level)
        self.assertIn('return kProfileLevel;', level)
        # C68: a level is claimed only with its features -- 12_0 needs Tiled
        # Tier 2 (min/max with it), 12_1 also ROVs and CR Tier 1; an opt-out
        # of any of them (or APPLE_AGX_D3D12_FL12=0) lowers the level, never
        # an unsupported feature behind a higher one
        self.assertIn('if (fl12 && TiledTier2())', level)
        self.assertIn('RovEnabled() && ConservativeRasterEnabled() ? D3D12DDI_3DPIPELINELEVEL_12_1', level)
        self.assertLess(level.index('APPLE_AGX_D3D12_FL111'), level.index('D3D12DDI_3DPIPELINELEVEL_12_0'))
        self.assertTrue(level.rstrip().endswith('return D3D12DDI_3DPIPELINELEVEL_11_1;'))
        self.assertNotIn('= kProfileLevel;', source[source.index('static HRESULT APIENTRY GetCaps('):])
        caps = source[source.index('static HRESULT APIENTRY GetCaps('):]
        caps = caps[:caps.index('\n}\n')]
        self.assertEqual(set(re.findall(r'case (D3D12DDICAPS_TYPE_\w+)', caps)),
                         {'D3D12DDICAPS_TYPE_0081_3DPIPELINESUPPORT1', 'D3D12DDICAPS_TYPE_3DPIPELINESUPPORT',
                          'D3D12DDICAPS_TYPE_D3D12_OPTIONS', 'D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE',
                          'D3D12DDICAPS_TYPE_SHADER', 'D3D12DDICAPS_TYPE_ARCHITECTURE_INFO',
                          'D3D12DDICAPS_TYPE_GPUVA_CAPS', 'D3D12DDICAPS_TYPE_TEXTURE_LAYOUT',
                          'D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS', 'D3D12DDICAPS_TYPE_TEXTURE_LAYOUT1',
                          'D3D12DDICAPS_TYPE_SWIZZLE_PATTERN', 'D3D12DDICAPS_TYPE_0011_SHADER_MODELS',
                      'D3D12DDICAPS_TYPE_0050_HARDWARE_SCHEDULING_CAPS',
                      # EXP1869: R2+ caps answered with their "not supported" values
                      'D3D12DDICAPS_TYPE_0023_UMD_BASED_COMMAND_QUEUE_PRIORITY',
                      'D3D12DDICAPS_TYPE_0022_CPU_PAGE_TABLE_FALSE_POSITIVES',
                      'D3D12DDICAPS_TYPE_0030_PROTECTED_RESOURCE_SESSION_SUPPORT',
                      'D3D12DDICAPS_TYPE_EXECUTECOMMANDLISTS_PARALLELISM',
                      'D3D12DDICAPS_TYPE_0073_SUPPORT_BATCHED_MARKERS',
                      # EXP1870: the R2+ forms of the C21 layout registry
                      'D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT', 'D3D12DDICAPS_TYPE_0022_SWIZZLE_PATTERN',
                      'D3D12DDICAPS_TYPE_0074_PROTECTED_RESOURCE_SESSION_TYPE_COUNT',
                      # interface 0094: nothing in them is supported (all zero)
                      'D3D12DDICAPS_TYPE_OPTIONS_0090', 'D3D12DDICAPS_TYPE_OPTIONS_0091',
                      'D3D12DDICAPS_TYPE_OPTIONS_0093'})
        # C44: SM 6.0 and the R1 interface by default since EXP1865;
        # APPLE_AGX_D3D12_SM6=0 is the only way back to 0003/SM 5.1
        gate = source[source.index('static bool ShaderModel6Enabled() {'):]
        gate = gate[:gate.index('\n}\n')]
        self.assertIn("return !(GetEnvironmentVariableA(\"APPLE_AGX_D3D12_SM6\", value, sizeof(value)) == 1 && value[0] == '0');", gate)
        models = caps[caps.index('case D3D12DDICAPS_TYPE_0011_SHADER_MODELS:'):]
        models = models[:models.index('break;')]
        self.assertIn('if (ShaderModel6Enabled() &&', models)
        versions = source[source.index('static HRESULT APIENTRY GetVersions('):]
        versions = versions[:versions.index('\n}\n')]
        self.assertIn(': InterfaceOptIn() == D3D12DDI_SUPPORTED_0076 ? 6u', versions)
        self.assertIn('versions[n++] = D3D12DDI_SUPPORTED_0012;', versions)
        # C48: the wave caps (0012) only in the same SM6 processes
        shader = caps[caps.index('case D3D12DDICAPS_TYPE_SHADER:'):]
        shader = shader[:shader.index('Answer<D3D12DDI_SHADER_CAPS_0003>')]
        self.assertIn('if (ShaderModel6Enabled() && arg->DataSize >= sizeof(D3D12DDI_SHADER_CAPS_0012))', shader)
        self.assertEqual(caps.count('WaveOps = TRUE'), 1)
        self.assertIn('if (SUCCEEDED(hr) && arg->DataSize >= sizeof(D3D12DDI_SHADER_CAPS_0015))', shader)
        # C49: TypedUAVLoadAdditionalFormats obliges UAV_READS on the whole
        # required set (D3D12 typed UAV loads); CheckFormatSupport must cover it
        self.assertIn('static constexpr BOOL kTypedUavLoads = TRUE; /* C49 */', source)
        typed = source[source.index('static bool TypedUavLoadFormat('):]
        typed = typed[:typed.index('/* optional */')]
        for fmt in ('R32G32B32A32_FLOAT', 'R32G32B32A32_UINT', 'R32G32B32A32_SINT', 'R16G16B16A16_FLOAT',
                    'R16G16B16A16_UINT', 'R16G16B16A16_SINT', 'R8G8B8A8_UNORM', 'R8G8B8A8_UINT', 'R8G8B8A8_SINT',
                    'R16_FLOAT', 'R16_UINT', 'R16_SINT', 'R8_UNORM', 'R8_UINT', 'R8_SINT'):
            self.assertIn(f'case DXGI_FORMAT_{fmt}:', typed, fmt)
        self.assertIn('if (TypedUavLoadFormat(format)) *support |= D3D12DDI_FORMAT_SUPPORT_UAV_READS;', source)
        # nothing optional is claimed beyond resource binding tier 2 (C47: heap
        # ranges for SRVs, UAVs and samplers); tier 3 only where constant
        # buffer ranges read the heap too (DirectHeaps: interface 0094, or 0076
        # on request)
        self.assertIn('d.ResourceBindingTier = DirectHeaps() ? D3D12DDI_RESOURCE_BINDING_TIER_3 : D3D12DDI_RESOURCE_BINDING_TIER_2;', caps)
        self.assertEqual(caps.count('D3D12DDI_RESOURCE_BINDING_TIER_3'), 1)
        for claim in ('D3D12DDI_RESOURCE_HEAP_TIER_2',
                      'Doubles = TRUE', 'ROVs = TRUE', 'D3D12DDI_TILED_RESOURCES_TIER_3',
                      'D3D12DDI_CONSERVATIVE_RASTERIZATION_TIER_2'):
            self.assertNotIn(claim, caps)
        # 12_1: ROVs and conservative rasterization Tier 1 only behind their
        # opt-ins until the hardware probes (C59A, C61A) pass
        # EXP1889: both shader-caps answers (0003 and the SM 6 0012 one)
        self.assertEqual(caps.count('d.ROVs = RovEnabled();'), 2)
        self.assertEqual(caps.count('D3D12DDI_CONSERVATIVE_RASTERIZATION_TIER_1'), 1)
        self.assertIn('d.ConservativeRasterizationTier = ConservativeRasterEnabled() ? D3D12DDI_CONSERVATIVE_RASTERIZATION_TIER_1',
                      caps)
        # ROVs by default since EXP1893 (C59A/C59B) and conservative
        # rasterization since EXP1895/1896 (C61A-C61C; every pipeline with
        # triangles: VS, tessellation, application GS); =0 opts a process out
        for name, env, value in (('RovEnabled', 'APPLE_AGX_D3D12_ROV', '0'), ('ConservativeRasterEnabled', 'APPLE_AGX_D3D12_CR', '0')):
            body = source[source.index('static BOOL %s() {' % name):]
            body = body[:body.index('\n}\n')]
            self.assertIn('GetEnvironmentVariableA("%s", value, sizeof(value)) == 1 && value[0] == \'%s\'' % (env, value), body)
        for name in ('RovEnabled', 'ConservativeRasterEnabled'):
            body = source[source.index('static BOOL %s() {' % name):]
            self.assertIn("return !(GetEnvironmentVariableA", body[:body.index('\n}\n')])
        # C53: Tier 1 and the TILED format bit only behind APPLE_AGX_D3D12_TILED=1
        self.assertEqual(caps.count('D3D12DDI_TILED_RESOURCES_TIER_1'), 1)
        self.assertIn(': TiledEnabled() ? D3D12DDI_TILED_RESOURCES_TIER_1', caps)
        tiled = source[source.index('static BOOL TiledEnabled() {'):]
        tiled = tiled[:tiled.index('\n}\n')]
        self.assertIn('return !(GetEnvironmentVariableA("APPLE_AGX_D3D12_TILED", value, sizeof(value)) == 1 && value[0] == \'0\');', tiled)
        # C53T: Tier 2 by default; TILED=1 keeps Tier 1, TILED=0 none
        self.assertEqual(caps.count('D3D12DDI_TILED_RESOURCES_TIER_2'), 1)
        self.assertIn('d.TiledResourcesTier = TiledTier2()     ? D3D12DDI_TILED_RESOURCES_TIER_2', caps)
        tier2 = source[source.index('static BOOL TiledTier2() {'):]
        self.assertIn('return !(GetEnvironmentVariableA("APPLE_AGX_D3D12_TILED", value, sizeof(value)) == 1 && (value[0] == \'0\' || value[0] == \'1\'));', tier2[:tier2.index('\n}\n')])
        self.assertEqual(source.count('D3D12DDI_FORMAT_SUPPORT_TILED'), 1)
        self.assertIn('if (TiledEnabled() && TiledFormat(format)) *support |= D3D12DDI_FORMAT_SUPPORT_TILED;', source)
        # C57: OutputMergerLogicOp only with the logic op carried to Gallium
        # (one op for every render target; a disagreeing PSO is refused)
        self.assertIn('d.OutputMergerLogicOp = TRUE; /* C57 */', caps)
        self.assertIn('desc.LogicOp = rt.LogicOp;', source)
        self.assertIn('AdmissionUmdDiagnostic("measure-d3d12-logic-op", E_NOTIMPL', source)
        winsys = (ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp').read_text()
        self.assertIn('blend.logicop_func = logic_ops[desc->LogicOp];', winsys)

        opener = source[source.index('extern "C" HRESULT APIENTRY OpenAdapter12('):]
        self.assertLess(opener.index('APPLE_AGX_D3D12'), opener.index('FillD3D12DDI_ADAPTERFUNCS'))
        self.assertIn('return E_NOTIMPL;', source)
        self.assertIn('pfnSetErrorCb', source)
        self.assertIn('pfnSetCommandListErrorCb', source)
        # EXP1347: a refused DDI leaves an unbudgeted receipt naming its
        # table and member before the runtime sees the error.
        self.assertEqual(source.count('Rejected<decltype'), 1)  # only AGX_REJECT
        stub = source[source.index('struct Rejected<R (APIENTRY *)(A...), Table, Offset>'):]
        self.assertLess(stub.index('AdmissionUmdDiagnostic("measure-d3d12-rejected"'),
                        stub.index('ReportRejectedDeviceError(std::get<0>'))
        # C1d (EXP1348): device initialisation calls these; they answer
        # without SetErrorCb and claim no optional capability.
        for member in ('pfnCheckFormatSupport', 'pfnCheckMultisampleQualityLevels', 'pfnQueryNodeMap'):
            self.assertIn('AGX_ASSIGN(D3D12DDI_DEVICE_FUNCS_CORE_0003, %s, %s);' % (member, member[3:]), source)
        # C32: only the multisample bits of the multisampled cast sets
        # (test_d3d12_multisample_caps checks the D3D12Core cast-set rule)
        self.assertIn('*support = D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET | D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD;', source)
        self.assertIn('*levels = samples == 1 ? 1u : 0u;', source)
        self.assertIn('map[i] = 0;', source)
        # C1e (EXP1349 + d3d12core 26100 row-major validation): SubCaps[0]
        # nonzero, alignments nonzero powers of two within the runtime limits.
        sets = caps[caps.index('case D3D12DDICAPS_TYPE_TEXTURE_LAYOUT_SETS:'):]
        sets = sets[:sets.index('break;')]
        fields = dict(re.findall(r'd\.SubCaps\[0\]\.(\w+) = (\d+);', sets))
        self.assertEqual(set(fields), {'MaxElementSize', 'BaseOffsetAlignment',
                                       'PitchAlignment', 'DepthPitchAlignment'})
        limits = {'MaxElementSize': 0xffff, 'BaseOffsetAlignment': 512,
                  'PitchAlignment': 256, 'DepthPitchAlignment': 256}
        for name, value in fields.items():
            value = int(value)
            self.assertTrue(0 < value <= limits[name], name)
            if name != 'MaxElementSize':
                self.assertEqual(value & (value - 1), 0, name)
        self.assertNotIn('SubCaps[1]', sets)
        self.assertNotIn('d.Flags', sets)
        # C1f (EXP1350): the runtime creates a root signature during device
        # initialisation; the driver records the D3D12 root argument cost.
        for member in ('pfnCalcPrivateRootSignatureSize', 'pfnCreateRootSignature', 'pfnDestroyRootSignature'):
            self.assertIn('AGX_ASSIGN(D3D12DDI_DEVICE_FUNCS_CORE_0003, %s, %s);' % (member, member[3:]), source)
        cost = source[source.index('static UINT RootParameterDwords('):]
        cost = cost[:cost.index('\n}\n')]
        self.assertIn('D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE: return 1;', cost)
        self.assertIn('D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS: return p.Constants.Num32BitValues;', cost)
        self.assertIn('default: return 2;', cost)
        size = source[source.index('static SIZE_T APIENTRY CalcPrivateRootSignatureSize('):]
        size = size[:size.index('\n}\n')]
        self.assertIn('AgxD3d12MeasureR1RootPrivate', size)
        self.assertIn('root->NumParameters', ROOT_LAYOUT.read_text())
        # C1g (EXP1351): shader objects keep the tokenized program (length in
        # pShaderCode[1]); GS stream output stays refused (C37: hull and
        # domain shaders are stored, a hull shader with its pass-through
        # registers).
        for member, fn in (('pfnCalcPrivateShaderSize', 'CalcPrivateShaderSize'),
                           ('pfnCreateVertexShader', 'CreateShader'), ('pfnCreatePixelShader', 'CreateShader'),
                           ('pfnCreateGeometryShader', 'CreateShader'),
                           ('pfnCalcPrivateTessellationShaderSize', 'CalcPrivateTessellationShaderSize'),
                           ('pfnCreateHullShader', 'CreateTessellationShader'), ('pfnCreateDomainShader', 'CreateTessellationShader'),
                           ('pfnCreateComputeShader', 'CreateComputeShader'), ('pfnDestroyShader', 'DestroyShader')):
            self.assertIn('AGX_ASSIGN(D3D12DDI_DEVICE_FUNCS_CORE_0003, %s, %s);' % (member, fn), source)
        # C39: stream output keeps its declaration with the program
        for member, fn in (('pfnCalcPrivateGeometryShaderWithStreamOutput', 'CalcPrivateGeometryShaderWithStreamOutput'),
                           ('pfnCreateGeometryShaderWithStreamOutput', 'CreateGeometryShaderWithStreamOutput')):
            self.assertIn('AGX_ASSIGN(D3D12DDI_DEVICE_FUNCS_CORE_0003, %s, %s);' % (member, fn), source)
        self.assertIn('memcpy(shader->tokens, code, code[1] * sizeof(UINT));', source)
        self.assertIn('(dwords ? dwords : 1) * sizeof(UINT)', source)
        # C1h (EXP1352): the four state objects a graphics pipeline state
        # references keep copies of their descriptions.
        for member in ('ElementLayout', 'BlendState', 'DepthStencilState', 'RasterizerState'):
            for prefix in ('pfnCalcPrivate%sSize', 'pfnCreate%s', 'pfnDestroy%s'):
                name = prefix % member
                self.assertNotIn('AGX_REJECT(D3D12DDI_DEVICE_FUNCS_CORE_0003, %s)' % name, source)
        for kind, desc in ((1, 'D3D12DDI_BLEND_DESC'), (2, 'D3D12DDI_DEPTH_STENCIL_DESC'), (3, 'D3D12DDI_RASTERIZER_DESC')):
            self.assertIn('AgxD3d12State<%s, %d>' % (desc, kind), source)
        for member in ('pfnCalcPrivatePipelineStateSize', 'pfnCreatePipelineState', 'pfnDestroyPipelineState'):
            self.assertIn('AGX_ASSIGN(D3D12DDI_DEVICE_FUNCS_CORE_0003, %s, %s);' % (member, member[3:]), source)
        # C1i (EXP1353): residency succeeds while no object owns a kernel
        # allocation; heap creation (which would) is still refused.
        for member in ('pfnMakeResident', 'pfnEvict'):
            self.assertIn('AGX_ASSIGN(D3D12DDI_DEVICE_FUNCS_CORE_0003, %s, %s);' % (member, member[3:]), source)
        self.assertIn('arg->WaitMask = 0;', source)
        # C2a: committed heaps are one KMD General-class allocation, resident
        # and mapped until destroyed (so residency stays a no-op), inside the
        # GPUVA winsys window; CPU-visible heaps obey the 16 MiB class bound;
        # textures and placed resources are refused.
        for member, fn in (('pfnCheckResourceAllocationInfo', 'CheckResourceAllocationInfo'),
                           ('pfnCalcPrivateHeapAndResourceSizes', 'CalcPrivateHeapAndResourceSizes'),
                           ('pfnCreateHeapAndResource', 'CreateHeapAndResource'),
                           ('pfnDestroyHeapAndResource', 'DestroyHeapAndResource'),
                           ('pfnMapHeap', 'MapHeap'), ('pfnUnmapHeap', 'UnmapHeap'),
                           ('pfnCheckResourceVirtualAddress', 'CheckResourceVirtualAddress')):
            self.assertIn('AGX_ASSIGN(D3D12DDI_DEVICE_FUNCS_CORE_0003, %s, %s);' % (member, fn), source)
        heap = source[source.index('static HRESULT CreateHeap('):]
        heap = heap[:heap.index('\n}\n')]
        self.assertIn('create.ClassId = AgxWin32BufferClassGeneral;', heap)
        self.assertIn('resident.Flags.MustSucceed = 1;', heap)
        self.assertLess(heap.index('k->pfnMakeResidentCb(device'), heap.index('k->pfnMapGpuVirtualAddressCb(device'))
        self.assertIn('map.SizeInPages = heap->bytes >> 12;', heap)
        self.assertIn('heap->cpu_visible ? kCpuVisibleMaximum', heap)
        self.assertIn('static constexpr UINT64 kVaMinimum = 0x10000ULL;', source)
        self.assertIn('static constexpr UINT64 kVaLimit = 1ULL << 39;', source)
        self.assertIn('static constexpr UINT64 kCpuVisibleMaximum = ADMISSION_WIN32_ALLOCATION_LEGACY_MAX_BYTES;', source)
        self.assertIn('info->ResourceDataSize = ~0ULL;', source)
        create = source[source.index('static HRESULT APIENTRY CreateHeapAndResource('):]
        create = create[:create.index('\n}\n')]
        self.assertIn('return E_NOTIMPL;', create)
        # EXP1356: a committed heap's ByteSize can be >= 2^48; it is sized by
        # its resource and the rounding cannot wrap to 0.
        self.assertIn('sized.ByteSize = (resource_arg->Width + kHeapPage - 1) & ~(kHeapPage - 1);', create)
        self.assertIn('heap->bytes = arg.ByteSize > kVaLimit ? ~0ULL :', heap)
        # EXP1357: the runtime asks an existing resource's allocation info
        # and kernel allocation handle before Map.
        self.assertIn('AGX_ASSIGN(D3D12DDI_DEVICE_FUNCS_CORE_0003, pfnCheckExistingResourceAllocationInfo, '
                      'CheckExistingResourceAllocationInfo);', source)
        self.assertIn('*allocation = resource && resource->heap ? resource->heap->allocation : 0;', source)
        # EXP1358: a buffer is one subresource at offset 0 spanning its width
        self.assertIn('AGX_ASSIGN(D3D12DDI_DEVICE_FUNCS_CORE_0003, pfnCheckSubresourceInfo, CheckSubresourceInfo);', source)
        self.assertIn('if (resource && subresource == 0) info->RowStride = info->DepthStride = resource->bytes;', source)
        self.assertIn('D3D12DDI_RT_BUFFER', create)
        # the paging queue is created with the first heap, not with the device
        device = source[source.index('static HRESULT APIENTRY CreateDevice('):]
        device = device[:device.index('\n}\n')]
        self.assertNotIn('PagingQueue', device)
        # C1j (EXP1354): descriptor sizes hold the AGX descriptors (texture
        # 24 + PBE 24 + buffer record; sampler 8 + border colour 16); views
        # written into heaps stay refused until implemented.
        sizes = source[source.index('static UINT DescriptorBytes('):]
        sizes = sizes[:sizes.index('\n}\n')]
        # C6e: every descriptor is a 64-byte CPU record (a sampler record is
        # kind + D3D12DDI_SAMPLER_DESC, 56 bytes)
        self.assertIn('return 64u;', sizes)
        for member in ('pfnGetDescriptorSizeInBytes', 'pfnCalcPrivateDescriptorHeapSize', 'pfnCreateDescriptorHeap',
                       'pfnDestroyDescriptorHeap', 'pfnGetCPUDescriptorHandleForHeapStart',
                       'pfnGetGPUDescriptorHandleForHeapStart'):
            self.assertIn('AGX_ASSIGN(D3D12DDI_DEVICE_FUNCS_CORE_0003, %s, %s);' % (member, member[3:]), source)
        # C5c/C5d implement CBV and buffer UAV/SRV views (test_c5c_descriptor_tables)
        # C6f: every view DDI is implemented (DSVs too)
        self.assertIn('AGX_ASSIGN(D3D12DDI_DEVICE_FUNCS_CORE_0003, pfnCreateDepthStencilView, CreateDepthStencilView);', source)
        heap = source[source.index('static HRESULT APIENTRY CreateDescriptorHeap('):]
        heap = heap[:heap.index('\n}\n')]
        self.assertIn('D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE', heap)
        self.assertIn('hr = CreateHeap(device, memory, &heap->memory);', heap)
        # C3a (EXP1360): queue and fence objects record their arguments; no
        # submission exists, so queue-table Signal/Wait/Execute stay refused.
        for member in ('pfnCalcPrivateCommandQueueSize', 'pfnCreateCommandQueue', 'pfnDestroyCommandQueue',
                       'pfnCalcPrivateFenceSize', 'pfnCreateFence', 'pfnDestroyFence'):
            self.assertIn('AGX_ASSIGN(D3D12DDI_DEVICE_FUNCS_CORE_0003, %s, %s);' % (member, member[3:]), source)
        # C3b (EXP1361): the runtime signals through the kernel contexts a
        # queue owns; each queue owns one created for its runtime handle.
        queue = source[source.index('static HRESULT APIENTRY CreateCommandQueue('):]
        queue = queue[:queue.index('\n}\n')]
        self.assertIn('device->callbacks->pfnCreateContextVirtualCb(arg->hRTCommandQueue, &context)', queue)
        self.assertIn('contract.Magic = ADMISSION_WIN32_CONTEXT_MAGIC;', queue)
        # EXP1365: one Win32 generation per D3D12 device for all its contexts
        self.assertIn('contract.Generation = device->generation;', queue)
        self.assertIn('args.Generation = device->generation;', source)
        self.assertIn('pfnDestroyContextCb(queue->runtime, &destroy)', source)
        for member in ('pfnSignalFence', 'pfnWaitForFence'):
            self.assertIn('AGX_REJECT(D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001, %s)' % member, source)
        # C4a: allocators and lists exist; a list records nothing yet, so
        # ExecuteCommandLists has no GPU work; every recording DDI but
        # Close/Reset stays fail-closed.
        self.assertIn('AGX_ASSIGN(D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001, pfnExecuteCommandLists, ExecuteCommandLists);', source)
        self.assertIn('device->callbacks->pfnSetCommandListDDITableCb(arg->hRTCommandList, list_table);', source)
        for member in ('pfnCalcPrivateCommandAllocatorSize', 'pfnCreateCommandAllocator', 'pfnDestroyCommandAllocator',
                       'pfnResetCommandAllocator', 'pfnCalcPrivateCommandListSize', 'pfnCreateCommandList',
                       'pfnDestroyCommandList'):
            self.assertIn('AGX_ASSIGN(D3D12DDI_DEVICE_FUNCS_CORE_0003, %s, %s);' % (member, member[3:]), source)
        # C4b: heaps are buffers of the native owner (winsys BOs) so copies
        # and their residency see them; CopyBufferRegion records heap-relative
        # ranges and ExecuteCommandLists replays them through the owner, then
        # waits, before the runtime's queue signal.
        self.assertIn('#include "agx_d3d12_windows.h"', source)
        create = source[source.index('static HRESULT CreateHeap('):]
        create = create[:create.index('\n}\n')]
        self.assertLess(create.index('AgxD3d12OwnerCreateBuffer'), create.index('EXP1355: every early exit'))
        copy = source[source.index('static VOID APIENTRY CopyBufferRegion('):]
        copy = copy[:copy.index('\n}\n')]
        self.assertIn('bytes > d->bytes - dst_offset', copy)
        self.assertIn('bytes > r->bytes - src_offset', copy)
        self.assertIn('list->commands >= kListCommands', copy)
        execute = source[source.index('static HRESULT ReplayAndSubmit('):]
        execute = execute[:execute.index('\n}\n')]
        self.assertLess(execute.index('AgxD3d12OwnerCopy('), execute.index('AgxD3d12OwnerSubmitAndWait('))
        # C5: copies and dispatches replay in recording order through one loop
        self.assertLess(execute.index('ReplayDispatch(owner, command.dispatch)'), execute.index('AgxD3d12OwnerSubmitAndWait('))
        self.assertLess(execute.index('ReplayDraw(owner, command.draw,'), execute.index('AgxD3d12OwnerSubmitAndWait('))
        self.assertIn('command.kind == kCommandCopy', execute)
        # nothing can bind it yet: every command-list DDI stays fail-closed
        implemented = set(re.findall(r'AGX_ASSIGN\(D3D12DDI_COMMAND_LIST_FUNCS_3D_0003, (\w+), (?!AGX_REJECT)', source))
        # EXP1363: the runtime's default-state setters are accepted (recorded
        # as received state); every state consumer stays fail-closed.
        setters = {'pfnSetPredication', 'pfnSetDescriptorHeaps'}
        compute = {'pfnSetPipelineState', 'pfnSetComputeRootSignature', 'pfnSetComputeRootUnorderedAccessView',
                   'pfnDispatch', 'pfnClearRootArguments', 'pfnSetComputeRoot32BitConstant',
                   'pfnSetComputeRoot32BitConstants', 'pfnSetComputeRootConstantBufferView',
                   'pfnSetComputeRootDescriptorTable', 'pfnSetComputeRootShaderResourceView'}
        compute |= {'pfnClearRenderTargetView', 'pfnCopyTextureRegion'}  # C6a
        # C6b: graphics state setters (real; each still records its default-state bit) and DrawInstanced
        compute |= {'pfnIaSetTopology', 'pfnRsSetViewports', 'pfnRsSetScissorRects', 'pfnOmSetBlendFactor',
                    'pfnOmSetStencilRef', 'pfnOMSetRenderTargets', 'pfnIASetVertexBuffers', 'pfnDrawInstanced',
                    'pfnSetGraphicsRootSignature'}
        # C6c: graphics root arguments
        compute |= {'pfnSetGraphicsRoot32BitConstant', 'pfnSetGraphicsRoot32BitConstants',
                    'pfnSetGraphicsRootConstantBufferView', 'pfnSetGraphicsRootShaderResourceView',
                    'pfnSetGraphicsRootDescriptorTable'}
        compute |= {'pfnIASetIndexBuffer', 'pfnDrawIndexedInstanced'}  # C6d
        compute |= {'pfnClearDepthStencilView'}  # C6f
        compute |= {'pfnResourceCopy'}  # C8b
        compute |= {'pfnPresent'}  # C7c
        compute |= {'pfnClearUnorderedAccessViewUint', 'pfnClearUnorderedAccessViewFloat', 'pfnDiscardResource', 'pfnSetMarker'}  # C10
        compute |= {'pfnBeginQuery', 'pfnEndQuery', 'pfnResolveQueryData'}  # C11
        compute |= {'pfnExecuteIndirect'}  # C14
        compute |= {'pfnExecuteBundle'}  # C30: the bundle call log (test_d3d12_bundles)
        compute |= {'pfnResourceResolveSubresource'}  # C32: multisample resolve
        compute |= {'pfnSetGraphicsRootUnorderedAccessView'}  # C13 (EXP1375)
        compute |= {'pfnSOSetTargets'}  # C39: stream-output views
        compute |= {'pfnCopyTiles'}  # C53 T2D (AGX_TILED_DEVICE: rejected without the native owner)
        self.assertEqual(implemented, {'pfnCloseCommandList', 'pfnResetCommandList', 'pfnCopyBufferRegion',
                                       'pfnResourceBarrier'} | setters | compute)
        for member in setters:
            self.assertIn('AGX_LIST_STATE(%s)' % member, source)

    def test_logic_op_table_matches_the_wdk_truth_tables(self):
        # C57: logic_ops[] maps D3D12DDI_LOGIC_OP (WDK order, formula in its
        # comment) to enum pipe_logicop, whose value is the truth table with
        # bit (s << 1 | d). A swapped entry draws wrong pixels silently.
        wdk = HEADER.read_text(encoding='utf-8-sig')
        body = wdk[wdk.index('D3D12DDI_LOGIC_OP_CLEAR = 0'):wdk.index('} D3D12DDI_LOGIC_OP;')]
        formulas = re.findall(r'D3D12DDI_LOGIC_OP_(\w+)(?: = 0)?,\s*// (.+)', body)
        self.assertEqual(len(formulas), 16)
        blend = HEADER.parents[1] / 'mesa/src/util/blend.h'
        if not blend.exists():
            self.skipTest('Mesa reference not available')
        text = blend.read_text()
        pipe = re.findall(r'PIPE_LOGICOP_(\w+),', text[text.index('enum pipe_logicop {'):])[:16]
        winsys = (ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp').read_text()
        table = winsys[winsys.index('logic_ops[16] = {'):]
        table = re.findall(r'PIPE_LOGICOP_(\w+)', table[:table.index('};')])
        self.assertEqual(len(table), 16)
        for (name, formula), mapped in zip(formulas, table):
            truth = 0
            for s_bit in (0, 1):
                for d_bit in (0, 1):
                    expr = formula.strip().replace('s', str(s_bit)).replace('d', str(d_bit))
                    truth |= (eval(expr) & 1) << (s_bit << 1 | d_bit)
            self.assertEqual(pipe.index(mapped), truth, f'{name} ({formula}) -> {mapped}')

    def test_c5_compute_dispatch(self):
        # C5 (D3D12-C5-compute.md). Invariants: the pipeline keeps its own
        # copy of the compute program (the runtime may destroy the shader
        # object first); a new root signature resets the root arguments; a
        # root UAV argument must name a UAV parameter; Dispatch binds only
        # root UAVs in register space 0 at slot u#, leaves out what SM 5.0
        # cannot name (test_d3d12_refused_calls), and resolves
        # each root VA to a registered owner heap.
        source = SOURCE.read_text()
        def fn(name):
            start = source.index(name)
            return source[start:source.index('\n}\n', start)]
        size = fn('static SIZE_T APIENTRY CalcPrivatePipelineStateSize(')
        self.assertIn('cs->dwords', size)
        create = fn('static HRESULT APIENTRY CreatePipelineState(')
        self.assertIn('memcpy(pso->cs, cs->tokens, cs->dwords * sizeof(UINT));', create)
        root = fn('static VOID APIENTRY SetComputeRootSignature(')
        self.assertIn('memset(list->compute_root_va, 0, sizeof(list->compute_root_va));', root)
        uav = fn('static VOID APIENTRY SetComputeRootUnorderedAccessView(')
        self.assertIn('D3D12DDI_ROOT_PARAMETER_TYPE_UAV', uav)
        view = fn('static void SetRootBufferView(')
        self.assertIn('root->parameter[index].type != type', view)
        self.assertIn('index >= root->parameters', view)
        dispatch = fn('static void RecordDispatch(')
        self.assertIn('ResolveRoot(list, root, list->compute_root_va, list->compute_root_dwords, kAnyStage, &dispatch)', dispatch)
        resolve = fn('static UINT ResolveRoot(')
        self.assertIn('if (p.shader_register >= kSrvSlots) continue;', resolve)
        self.assertIn('BindTable(list, root, p, va[i], out)', resolve)
        self.assertIn('if (p.shader_register >= kUavSlots) continue;', resolve)
        self.assertIn('HeapAt(list->device, va[i], &out->uav_offset[p.shader_register])', resolve)
        # C5b: root CBVs resolve like root UAVs; root constants keep their
        # parameter's DWORD range, copied into the recorded dispatch
        self.assertIn('if (p.shader_register >= kCbSlots) continue;', resolve)
        self.assertIn('p.dwords > kRootArguments - p.offset', resolve)
        self.assertIn('memcpy(out->root_dwords, dwords, kRootArguments * sizeof(UINT));', resolve)
        constants = fn('static void SetRoot32BitConstants(')
        self.assertIn('count > root->parameter[index].dwords - offset', constants)
        self.assertIn('!= D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS', constants)
        clear = fn('static VOID APIENTRY ClearRootArguments(')
        self.assertIn('memset(list->compute_root_dwords, 0', clear)
        self.assertNotIn('compute_root =', clear)
        self.assertIn('"measure-d3d12-dispatch"', dispatch)
        self.assertIn('list->commands >= kListCommands', dispatch)
        reset = fn('static VOID APIENTRY ResetCommandList(')
        self.assertIn('list->compute_root = nullptr;', reset)
        # owner heaps are registered while they exist
        self.assertIn('RegisterHeap(device, heap);', fn('static HRESULT CreateHeap('))
        self.assertIn('UnregisterHeap(device, heap);', fn('static void ReleaseHeap('))
        destroy = fn('static VOID APIENTRY DestroyPipelineState(D3D12DDI_HDEVICE handle')
        self.assertIn('AgxD3d12OwnerDestroyCompute(', destroy)

    def test_c5c_descriptor_tables(self):
        # C5c invariants: the root signature sizes and keeps every table
        # range with APPEND offsets resolved; a table binds only CBV/UAV
        # ranges in space 0 inside its slot counts and its descriptor heap;
        # descriptors are read at execution (root signature 1.0 descriptors
        # are volatile until then); views record the buffer heap and byte
        # range and refuse typed/texture/counter UAVs with a receipt; copies
        # move whole descriptors.
        source = SOURCE.read_text()
        def fn(name):
            start = source.index(name)
            return source[start:source.index('\n}\n', start)]
        size = fn('static SIZE_T APIENTRY CalcPrivateRootSignatureSize(')
        self.assertIn('AgxD3d12MeasureR1RootPrivate', size)
        self.assertIn('add(ranges, sizeof(AgxD3d12Range))', ROOT_LAYOUT.read_text())
        create = fn('static HRESULT APIENTRY CreateRootSignature(')
        self.assertIn('D3D12DDI_DESCRIPTOR_RANGE_OFFSET_APPEND', create)
        self.assertIn('? next : in.OffsetInDescriptorsFromTableStart', create)
        table = fn('static UINT BindTable(')
        self.assertIn('range.type != D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV) return 4u;', table)
        self.assertIn('uav ? kUavSlots : srv ? kSrvSlots : kCbSlots', table)
        self.assertIn('range.space || range.base_register >= slots', table)
        self.assertIn('at + sizeof(AgxD3d12Descriptor) > DescriptorHeapBytes(heap)', table)
        execute = fn('static void OwnerBindings(')
        self.assertIn('DescriptorUav(*view, &o->uav_buffers[u], &o->uavs[u])', execute)
        self.assertIn('view.kind != kDescriptorUavBuffer', source[source.index('static bool DescriptorUav('):])
        self.assertIn('view->kind == kDescriptorCbv', execute)
        uav = fn('static VOID APIENTRY CreateUnorderedAccessView(')
        for reason in ('!= D3D12DDI_RD_BUFFER ? 4u', '!stride ? 5u', 'arg->Buffer.CounterOffsetInBytes % 4u',  # C33: counters of structured UAVs
                       'bytes > resource->bytes - offset'):
            self.assertIn(reason, uav)
        self.assertIn('"measure-d3d12-uav"', uav)
        cbv = fn('static VOID APIENTRY CreateConstantBufferView(')
        self.assertIn('HeapAt(device, desc->BufferLocation, &offset)', cbv)
        self.assertIn('static_cast<SIZE_T>(count) * DescriptorBytes(type)', fn('static VOID APIENTRY CopyDescriptorsSimple('))
        # C5d: buffer SRVs: raw (4-byte words) or structured; typed and
        # texture SRVs refuse with a receipt
        srv = fn('static VOID APIENTRY CreateShaderResourceView(')
        for reason in ('!= D3D12DDI_RD_BUFFER ? 4u', '!stride ? 5u', 'bytes > resource->bytes - offset'):
            self.assertIn(reason, srv)
        self.assertIn('"measure-d3d12-srv"', srv)
        self.assertIn('view->kind == kDescriptorSrvBuffer', execute)
        for member in ('pfnCopyDescriptors', 'pfnCopyDescriptorsSimple'):
            self.assertIn('AGX_ASSIGN(D3D12DDI_DEVICE_FUNCS_CORE_0003, %s, %s);' % (member, member[3:]), source)
        # C47: views written into CBV/SRV/UAV heaps also carry their heap form
        for member in ('pfnCreateConstantBufferView', 'pfnCreateUnorderedAccessView', 'pfnCreateShaderResourceView'):
            self.assertIn('AGX_ASSIGN(D3D12DDI_DEVICE_FUNCS_CORE_0003, %s, %sInHeap);' % (member, member[3:]), source)
            wrapper = fn('static VOID APIENTRY %sInHeap(' % member[3:])
            self.assertLess(wrapper.index('%s(handle, ' % member[3:]), wrapper.index('FillHeapForm(handle, dest, '))

    def test_c6a_textures(self):
        # C6a invariants (D3D12-C6-graphics.md): only single-sample 2D
        # textures of formats the owner creates get an allocation size (any
        # other texture keeps UINT64_MAX, which refuses creation); a texture
        # is one owner texture and never a VA range; RTVs are read when a
        # clear is recorded; CopyTextureRegion handles exactly one buffer
        # footprint side and one texture subresource side (subresource =
        # mip + slice * mips) and refuses others with a receipt.
        source = SOURCE.read_text()
        def fn(name):
            start = source.index(name)
            return source[start:source.index('\n}\n', start)]
        size = fn('static UINT64 TextureBytes(')
        for guard in ('arg->ResourceType != D3D12DDI_RT_TEXTURE2D', '(samples != 1 && ((samples != 2 && samples != 4) || arg->MipLevels != 1',
                      'AgxD3d12FormatBlock(arg->Format, &bw, &bh)'):
            self.assertIn(guard, size)
        info = fn('static VOID APIENTRY CheckResourceAllocationInfo(')
        self.assertIn('info->ResourceDataSize = ~0ULL;', info)
        create = fn('static HRESULT APIENTRY CreateHeapAndResource(')
        self.assertIn('AgxD3d12OwnerCreateTexture2D(', create)
        texture_path = create[create.index('AgxD3d12OwnerCreateTexture2D('):create.index('return hr;')]
        self.assertNotIn('RegisterHeap', texture_path)
        # EXP1829: a multisampled render target is never a single-sampled
        # presentation texture; C66 (EXP1899 Portal 2) gives it its own
        # multisampled texture of the full size, resolved at present
        self.assertIn('resource_arg->SampleDesc.Count, bytes,', create[create.index('AgxD3d12OwnerCreatePresentationTexture('):])
        owner = (ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp').read_text()
        p = owner[owner.index('extern "C" HRESULT AgxD3d12OwnerCreatePresentationTexture('):]
        p = p[:p.index('\n}\n')]
        self.assertIn('if (wide || bgrx || packed || samples > 1u) {', p)
        # C66b (EXP1901): a B8G8R8X8 back buffer (D3D9On12 X8R8G8B8) is
        # presentable but stored as BGRA8, the only 8-bit BGR storage the
        # presentation contract (umd.c AdmissionUmdDescribePrimary) accepts
        self.assertIn('resource_arg->Format == DXGI_FORMAT_B8G8R8X8_UNORM ||', create)
        self.assertLess(p.index('else if (format == DXGI_FORMAT_B8G8R8X8_UNORM) format = DXGI_FORMAT_B8G8R8A8_UNORM;'),
                        p.index('create.Format = format;'))
        self.assertIn('bytes, &converted, samples);', p)
        clear = fn('static VOID APIENTRY ClearRenderTargetView(')
        self.assertIn('clear.rtv = *rtv;', clear)
        self.assertIn('rtv->kind != kDescriptorRtv', clear)
        copy = fn('static VOID APIENTRY CopyTextureRegion(')
        self.assertIn('dst.footprint && src.footprint ? 4u /* buffer <-> buffer footprints */', copy)
        # C8b: texture <-> texture regions record a GPU region copy
        self.assertIn('slot->kind = kCommandTextureRegionCopy;', copy)
        # test_d3d12_stencil_planes runs the subresource arithmetic (mip, slice, plane)
        self.assertIn('TextureSubresource(texture.resource, texture.offset, &copy.level, &copy.layer, &copy.plane)', copy)
        self.assertIn('"measure-d3d12-copy-texture"', copy)
        side = fn('static bool CopySide(')
        self.assertIn('D3D12DDI_RL_SELECT_SUBRESOURCE', side)
        self.assertIn('D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED', side)
        execute = fn('static HRESULT ReplayAndSubmit(')
        self.assertIn('AgxD3d12OwnerClearRenderTarget(', execute)
        self.assertIn('AgxD3d12OwnerCopyTexture(', execute)
        # buffers carry their type so a footprint side is never a texture
        self.assertIn('resource->type = D3D12DDI_RT_BUFFER;', create)

    def test_replay_holds_the_owner_lock(self):
        # EXP1822: nBody executes lists from an async compute thread and its
        # render thread at once; the owner's pipe_context is not thread-safe
        source = SOURCE.read_text()
        execute = source[source.index('static VOID APIENTRY ExecuteCommandLists('):]
        execute = execute[:execute.index('\n}\n')]
        self.assertLess(execute.index('AgxD3d12OwnerLock(owner);'), execute.index('ReplayAndSubmit(queue, count, lists);'))
        self.assertLess(execute.index('ReplayAndSubmit(queue, count, lists);'), execute.index('AgxD3d12OwnerUnlock(owner);'))
        owner = (ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp').read_text()
        import re
        for m in re.finditer(r'extern "C" [^\n(]*\bAgxD3d12Owner(\w+)\(AGX_D3D12_OWNER \*owner[^{;]*\{\n(.*)\n', owner):
            # CompileOutside names the owner for this thread and touches nothing of it
            if m.group(1) in ('Destroy', 'Lock', 'Unlock', 'CompileOutside'):
                continue
            # Map*: translation only, on a worker beside a replay; it reads the
            # context's screen and must create no state on the context
            if m.group(1) in ('MapCompute', 'MapGraphics'):
                text = owner[m.start():owner.index('\n}\n', m.start())]
                self.assertNotIn('pipe->', text)
                self.assertNotIn('Context->', text)
                continue
            # DiskIdentity: also on such a worker; of the owner it reads only the
            # screen's device info, which nothing changes after the owner's creation
            if m.group(1) == 'DiskIdentity':
                text = owner[m.start():owner.index('\n}\n', m.start())]
                self.assertEqual(re.findall(r'owner->[\w.]+', text), ['owner->Runtime.Screen.Info'])
                self.assertIn('const AGX_WIN32_DEVICE_INFO &gpu = owner->Runtime.Screen.Info;', text)
                continue
            # DeferredWork: read once without the lock, or every Execute of a
            # queue with a bridge would wait for the replay of its worker
            if m.group(1) == 'DeferredWork':
                text = owner[m.start():owner.index('\n}\n', m.start())]
                self.assertIn('if (!owner || owner->Runtime.Lock2Ingress) return;\n  OwnerLock lock(owner);', text)
                self.assertNotIn('->Context', text)
                continue
            # GdiAccel (GDI-2): one bit of the same device info, asked by every blt present
            if m.group(1) == 'GdiAccel':
                text = owner[m.start():owner.index('\n}\n', m.start())]
                self.assertEqual(re.findall(r'owner->[\w.]+', text), ['owner->Runtime.Screen.Info.Features'])
                continue
            # PresentsEnd (GDI-2) waits, and a queue may need the lock to come to the end: only blt_take holds it
            if m.group(1) == 'PresentsEnd':
                text = owner[m.start():owner.index('\n}\n', m.start())]
                self.assertEqual(re.findall(r'owner->[\w.]+', text), ['owner->Runtime'])
                take = owner[owner.index('static HANDLE blt_take(AGX_D3D12_OWNER *owner'):]
                self.assertEqual(take[:take.index('\n}\n')].split('\n')[1].strip(), 'OwnerLock lock(owner);')
                continue
            first = m.group(2).strip()
            # a forwarder: the function it only calls takes the lock itself
            forward = re.fullmatch(r'return (owner_\w+)\(owner, .*\);', first)
            if forward:
                at = re.search(r'static HRESULT %s\(AGX_D3D12_OWNER \*owner[^{;]*\{\n(.*)\n' % forward.group(1), owner)
                self.assertIsNotNone(at, forward.group(1))
                first = at.group(1).strip()
            self.assertEqual(first, 'OwnerLock lock(owner);', m.group(1))

    def test_heaps_the_cpu_cannot_map_stay_unmapped(self):
        # EXP1847 ModelViewer: every heap got a persistent CPU map, so the
        # UMD treated each GPU-written DEFAULT buffer as CPU-visible and
        # downloaded it after every submission (the 64 MB light grid, ~163 ms
        # a frame). Only a heap whose CPU page property is not NOT_AVAILABLE
        # is mapped, and Map refuses the others.
        source = SOURCE.read_text()
        create = source[source.index('static HRESULT CreateHeap('):]
        create = create[:create.index('\n}\n')]
        self.assertIn('heap->cpu_visible = arg.CPUPageProperty != D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;', create)
        self.assertIn('AgxD3d12OwnerCreateBuffer(owner, heap->bytes, heap->cpu_visible, &buffer)', create)
        self.assertNotIn('heap->cpu_visible = TRUE', create)
        map_heap = source[source.index('static HRESULT APIENTRY MapHeap('):]
        map_heap = map_heap[:map_heap.index('\n}\n')]
        self.assertLess(map_heap.index('heap->native && heap->cpu'), map_heap.index('!heap->cpu_visible'))
        owner = (ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp').read_text()
        buffer = owner[owner.index('extern "C" HRESULT AgxD3d12OwnerCreateBuffer('):]
        buffer = buffer[:buffer.index('\n}\n')]
        self.assertIn('cpu_visible ? AgxWin32AsahiBufferWriteMap(owner->Context, resource) : NULL', buffer)
        self.assertIn('AgxWin32AsahiBufferMarkValid(owner->Context, resource)', buffer)

    def test_a_dispatch_does_not_force_a_submission(self):
        # EXP1850 ModelViewer: memory_barrier(PIPE_BARRIER_ALL) after every
        # launch flushed each UAV-writing dispatch into its own kernel
        # submission (~70 a frame, ~40 ms of replay). Asahi's CDM barrier
        # orders launches in a batch and its writer tracking orders batches.
        owner = (ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp').read_text()
        dispatch = owner[owner.index('extern "C" HRESULT AgxD3d12OwnerDispatch'):]
        dispatch = dispatch[:dispatch.index('\n}\n')]
        self.assertEqual(dispatch.count('pipe->launch_grid(pipe, &info);'), 2)
        self.assertNotIn('pipe->memory_barrier(', dispatch)

    def test_c6b_draw(self):
        # C6b invariants: a pipeline keeps copies of its VS/PS programs and
        # state descriptions (the runtime may destroy the objects); RTVs are
        # read when OMSetRenderTargets is recorded; every real setter still
        # records its default-state bit (EXP1363); a draw snapshots the list
        # state and refuses graphics root parameters, GS/HS/DS and a missing
        # RTV with a receipt; depth-stencil views refuse until C6c.
        source = SOURCE.read_text()
        def fn(name):
            start = source.index(name)
            return source[start:source.index('\n}\n', start)]
        size = fn('static SIZE_T APIENTRY CalcPrivatePipelineStateSize(')
        self.assertIn('(vs ? vs->dwords : 0) + (ps ? ps->dwords : 0)', size)
        create = fn('static HRESULT APIENTRY CreatePipelineState(')
        for copy in ('memcpy(pso->cs + pso->cs_dwords, vs->tokens', 'memcpy(&pso->blend,', 'memcpy(&pso->rasterizer,',
                     'memcpy(&pso->depth_stencil,', 'memcpy(pso->element, layout->element'):
            self.assertIn(copy, create)
        rt = fn('static VOID APIENTRY OMSetRenderTargets(')
        self.assertIn('list->rtv[i] = view && view->kind == kDescriptorRtv ? *view', rt)
        self.assertIn('AGX_LIST_BIT(pfnOMSetRenderTargets)', rt)
        for setter, bit in (('RsSetViewports', 'pfnRsSetViewports'), ('RsSetScissorRects', 'pfnRsSetScissorRects'),
                            ('IaSetTopology', 'pfnIaSetTopology'), ('OmSetBlendFactor', 'pfnOmSetBlendFactor'),
                            ('OmSetStencilRef', 'pfnOmSetStencilRef'), ('IASetVertexBuffers', 'pfnIASetVertexBuffers')):
            self.assertIn('AGX_LIST_BIT(%s)' % bit, fn('static VOID APIENTRY %s(' % setter))
        draw = fn('static void RecordDraw(')
        # C6c: the graphics root signature resolves per stage by visibility
        self.assertIn('D3D12DDI_SHADER_VISIBILITY_VERTEX, &vs_bind);', draw)
        self.assertIn('D3D12DDI_SHADER_VISIBILITY_PIXEL, &ps_bind);', draw)
        resolve = fn('static UINT ResolveRoot(')
        self.assertIn('p.visibility != D3D12DDI_SHADER_VISIBILITY_ALL && p.visibility != stage) continue;', resolve)
        self.assertNotIn('graphics UAVs: not yet', resolve)  # C13: graphics UAVs bind per stage
        self.assertIn('StageBindings(ps_bind, &draw.Ps); /* C13: graphics UAVs bind per stage too */', source)
        sig = fn('static VOID APIENTRY SetGraphicsRootSignature(')
        self.assertIn('memset(list->graphics_root_va, 0', sig)
        replay = fn('static __declspec(noinline) HRESULT ReplayDraw(')
        self.assertIn('OwnerBindings(d.vs_bind, &vs_bind);', replay)
        self.assertIn('OwnerBindings(d.ps_bind, &ps_bind);', replay)
        # the draw's owner records live on the heap, not in the replay frame
        # (STACK_FRAMES gate, EXP1369 build: 12944 bytes before)
        # EXP1838: one scratch per execution, the stage blocks reference the
        # binding sets; a pipeline stage without recorded bindings gets the
        # zeroed set (the owner reads every stage the pipeline has)
        self.assertIn('HeapAlloc(GetProcessHeap(), 0, sizeof(AgxD3d12DrawScratch))', source)
        self.assertIn('memset(&scratch->none, 0, sizeof(scratch->none));', source)
        self.assertNotIn('HeapAlloc', replay)
        self.assertIn('memset(&draw, 0, sizeof(draw));', replay)
        for stage in ('Gs', 'Hs', 'Ds'):
            self.assertIn('else StageBindings(scratch->none, &draw.%s);' % stage, replay)
        for stage in ('vs', 'ps'):
            self.assertIn('StageBindings(%s_bind, &draw.%s);' % (stage, stage.capitalize()), replay)
        # C27/C37: a GS, HS or DS draw records the stage's bindings in the
        # slots just before the draw, and replay hands them only to a draw
        # whose pipeline has the stage (a stage bound once must not reach
        # later draws); HS and DS come together, and patch topologies draw
        # exactly with them
        self.assertIn('!pso->hs_dwords != !pso->ds_dwords ? 4u', draw)
        self.assertIn('(list->topology >= 33u && list->topology <= 64u) != (pso->hs_dwords != 0) ? 9u', draw)
        for stage in ('{pso ? pso->gs_dwords : 0u, kCommandGsBind, D3D12DDI_SHADER_VISIBILITY_GEOMETRY, AGX_D3D12_HEAP_GS}',
                      '{pso ? pso->hs_dwords : 0u, kCommandHsBind, D3D12DDI_SHADER_VISIBILITY_HULL, AGX_D3D12_HEAP_HS}',
                      '{pso ? pso->ds_dwords : 0u, kCommandDsBind, D3D12DDI_SHADER_VISIBILITY_DOMAIN, AGX_D3D12_HEAP_DS}'):
            self.assertIn(stage, draw)
        self.assertLess(draw.index('bind_slot->kind = stage.kind;'), draw.index('command.kind = kCommandDraw;'))
        # the stages resolve into their slots (STACK_FRAMES, EXP1834 build);
        # a refused draw leaves no binding slots behind
        self.assertIn('stage.visibility, &bind_slot->dispatch);', draw)
        self.assertLess(draw.index('list->commands = first_slot;'), draw.index('command.kind = kCommandDraw;'))
        optional = fn('static AgxD3d12OptionalBinds DrawOptionalBinds(')
        for stage in ('gs', 'hs', 'ds'):
            self.assertIn('draw.pso->%s_dwords ? pending.%s : nullptr' % (stage, stage), optional)
        replay_loop = fn('static HRESULT ReplayAndSubmit(')
        self.assertIn('ReplayDraw(owner, command.draw, DrawOptionalBinds(command.draw, pending), draw_scratch);', replay_loop)
        self.assertIn('pending = {};', replay_loop)
        self.assertIn('"measure-d3d12-draw"', draw)
        self.assertIn('if (!pso->vb_packed) memcpy(draw.vb, list->vb, sizeof(draw.vb));', draw)
        self.assertIn('AgxD3d12OwnerDraw(', fn('static __declspec(noinline) HRESULT ReplayDraw('))
        # recorded commands share storage
        self.assertIn('    union {\n        AgxD3d12Copy copy;', source)

    def test_c6d_indexed(self):
        # C6d invariants: only R16_UINT/R32_UINT index buffers bind (VA ->
        # owner heap); an indexed draw without one draws nothing; the strip cut
        # value comes from the pipeline's IBStripCutValue; the owner turns the
        # index buffer's byte offset into whole indices and refuses a
        # misaligned one.
        source = SOURCE.read_text()
        def fn(name):
            start = source.index(name)
            return source[start:source.index('\n}\n', start)]
        ib = fn('static VOID APIENTRY IASetIndexBuffer(')
        self.assertIn('DXGI_FORMAT_R16_UINT ? 2u : view->Format == DXGI_FORMAT_R32_UINT ? 4u : 0u', ib)
        self.assertIn('AGX_LIST_BIT(pfnIASetIndexBuffer)', ib)
        self.assertIn('const bool no_indices = indexed && !list->index_heap;', fn('static void RecordDraw('))
        self.assertIn('d.pso->desc.IBStripCutValue', fn('static __declspec(noinline) HRESULT ReplayDraw('))
        owner = (ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp').read_text()
        draw = owner[owner.index('extern "C" HRESULT AgxD3d12OwnerDraw('):]
        draw = draw[:draw.index('\n}\n')]
        self.assertIn('draw->IndexOffset % draw->IndexSize', draw)
        self.assertIn('range.start += static_cast<unsigned>(draw->IndexOffset / draw->IndexSize);', draw)
        self.assertIn('range.index_bias = draw->BaseVertex;', draw)

    def test_c6e_textures_and_samplers(self):
        # C6e invariants: 2D texture SRVs record format/mips/layers (clamped
        # to the resource); samplers are records of their description; root
        # signatures keep their static samplers (sized and copied); sampler
        # tables and static samplers resolve per stage visibility; compute
        # refuses samplers until supported; static border colours map to
        # the D3D12 constants.
        source = SOURCE.read_text()
        def fn(name):
            start = source.index(name)
            return source[start:source.index('\n}\n', start)]
        srv = fn('static VOID APIENTRY CreateShaderResourceView(')
        self.assertIn('out->kind = kDescriptorSrvTexture;', srv)
        self.assertIn('resource->levels - v.MostDetailedMip', srv)
        self.assertIn('out->desc = *arg->pSamplerDesc;', fn('static VOID APIENTRY CreateSampler('))
        self.assertIn('AgxD3d12MeasureR1RootPrivate', fn('static SIZE_T APIENTRY CalcPrivateRootSignatureSize('))
        self.assertIn('add(root->NumStaticSamplers, sizeof(D3D12DDI_STATIC_SAMPLER))', ROOT_LAYOUT.read_text())
        self.assertIn('memcpy(StaticSamplersOf(root), desc.pStaticSamplers', fn('static HRESULT APIENTRY CreateRootSignature('))
        resolve = fn('static UINT ResolveRoot(')
        self.assertIn('out->static_sampler[s.ShaderRegister] = &s;', resolve)
        # C9: compute binds samplers (sampler tables and static samplers)
        self.assertNotIn('compute samplers: not yet', resolve)
        self.assertIn('bind.samplers,', fn('static __declspec(noinline) HRESULT ReplayDispatch('))
        uav = fn('static VOID APIENTRY CreateUnorderedAccessView(')
        self.assertIn('out->kind = kDescriptorUavTexture;', uav)
        self.assertIn('out->kind = typed ? kDescriptorUavTypedBuffer : kDescriptorUavBuffer;', uav)
        self.assertIn('if (typed) stride = AgxD3d12FormatBlockBytes(arg->Format);', uav)
        self.assertIn('out->format = typed ? arg->Format : DXGI_FORMAT_UNKNOWN;', fn('static VOID APIENTRY CreateShaderResourceView('))
        self.assertIn('uav->Texture = 1;', fn('static bool DescriptorUav('))
        # EXP1373: an explicit PIPE_BIND_SHADER_IMAGE made every owner heap
        # allocation fail (C4B onward E_OUTOFMEMORY); Asahi infers the bind
        owner = (ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp').read_text()
        create = owner[owner.index('extern "C" HRESULT AgxD3d12OwnerCreateBuffer('):]
        create = create[:create.index('\n}\n')]
        self.assertNotIn('| PIPE_BIND_SHADER_IMAGE', create)
        texture = owner[owner.index('extern "C" HRESULT AgxD3d12OwnerCreateTexture2D('):]
        texture = texture[:texture.index('\n}\n')]
        self.assertNotIn('? PIPE_BIND_SHADER_IMAGE', texture)
        table = fn('static UINT BindTable(')
        self.assertIn('D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER', table)
        bindings = fn('static void OwnerBindings(')
        self.assertIn('view->kind == kDescriptorSrvTexture', bindings)
        self.assertIn('{0, 0, 0, 0}, {0, 0, 0, 1}, {1, 1, 1, 1}, {0, 0, 0, 1}, {1, 1, 1, 1}', bindings)
        self.assertIn('AGX_ASSIGN(D3D12DDI_DEVICE_FUNCS_CORE_0003, pfnCreateSampler, CreateSamplerInHeap);', source) # C47

    def test_c6f_depth(self):
        # C6f invariants: depth textures carry the depth-stencil bind (typeless
        # formats translate as depth); DSVs are read when OMSetRenderTargets
        # or ClearDepthStencilView is recorded; a draw needs an RTV or a DSV;
        # a clear needs the depth or stencil flag.
        source = SOURCE.read_text()
        def fn(name):
            start = source.index(name)
            return source[start:source.index('\n}\n', start)]
        self.assertIn('D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) ? AGX_D3D12_BIND_DEPTH_STENCIL', fn('static HRESULT APIENTRY CreateHeapAndResource('))
        self.assertIn('out->kind = kDescriptorDsv;', fn('static VOID APIENTRY CreateDepthStencilView('))
        rt = fn('static VOID APIENTRY OMSetRenderTargets(')
        self.assertIn('if (view->kind == kDescriptorDsv) list->dsv = *view;', rt)
        clear = fn('static VOID APIENTRY ClearDepthStencilView(')
        self.assertIn('clear.dsv = *dsv;', clear)
        self.assertIn('!(flags & 3u)', clear)
        self.assertIn('if (list->dsv.kind == kDescriptorDsv) return list->rtvs;', fn('static UINT DrawTargets('))
        owner = (ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp').read_text()
        self.assertIn('FormatTranslate(format, (bind & AGX_D3D12_BIND_DEPTH_STENCIL) ? TRUE : FALSE)', owner)
        self.assertIn('fb.zsbuf.texture = texture;', owner)
        self.assertIn('desc->swizzle[1] != PIPE_SWIZZLE_NONE', owner)  # stencil only where present

    def test_c8b_resource_copy(self):
        # C8b invariants: CopyResource copies whole buffers (the smaller size)
        # or every common mip/layer of two 2D textures; buffer <-> texture
        # refuses; texture copies replay through the owner's GPU region copy.
        source = SOURCE.read_text()
        def fn(name):
            start = source.index(name)
            return source[start:source.index('\n}\n', start)]
        rc = fn('static VOID APIENTRY ResourceCopy(')
        self.assertIn('(d->type == D3D12DDI_RT_TEXTURE2D) != (s->type == D3D12DDI_RT_TEXTURE2D) ? 4u', rc)
        self.assertIn('rc.whole_levels = s->levels < d->levels ? s->levels : d->levels;', rc)
        self.assertIn('d->bytes < s->bytes ? d->bytes : s->bytes', rc)
        self.assertIn('AgxD3d12OwnerCopyTextureRegion(', fn('static HRESULT ReplayAndSubmit('))
        owner = (ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp').read_text()
        region = owner[owner.index('extern "C" HRESULT AgxD3d12OwnerCopyTextureRegion('):]
        region = region[:region.index('\n}\n')]
        self.assertIn('->resource_copy_region(', region)
        self.assertIn('texture_region_copy_valid(d, dst_level, dst_layer, dst_x, dst_y, s, src_level', region)  # element-aware (test_d3d12_texture_region_copy)

    def test_c8c_placed_buffers(self):
        # C8c invariants: a placed buffer (no heap description) resolves
        # ReuseBufferGPUVA to its parent heap with a bounds check; its heap
        # object aliases the parent and destroying it releases nothing; a
        # heap created alone gets a resource record spanning it.
        source = SOURCE.read_text()
        def fn(name):
            start = source.index(name)
            return source[start:source.index('\n}\n', start)]
        create = fn('static HRESULT APIENTRY CreateHeapAndResource(')
        self.assertIn('resource_arg->ReuseBufferGPUVA.BaseAddress.UMD.hResource.pDrvPrivate', create)
        self.assertIn('resource_arg->Width > base->heap->bytes - offset ? 6u', create)
        self.assertIn('heap->alias = TRUE;', create)
        # EXP1371: the runtime adds the placement offset to a Map itself, so
        # the alias heap must not be offset; copies add the resource's base
        # inside its heap (C8C read the heap start)
        self.assertNotIn('heap->cpu = static_cast<BYTE *>(heap->cpu) + offset;', create)
        self.assertNotIn('heap->gpuva += offset;', create)
        copy = fn('static VOID APIENTRY CopyBufferRegion(')
        self.assertIn('d->gpuva - d->heap->gpuva + dst_offset', copy)
        self.assertIn('r->gpuva - r->heap->gpuva + src_offset', copy)
        self.assertIn('d->type != D3D12DDI_RT_BUFFER', copy)
        self.assertIn('"measure-d3d12-placed"', create)
        self.assertIn('resource->bytes = heap->bytes;', create)
        self.assertIn('(heap->allocation || heap->tiles) && !heap->alias', fn('static VOID APIENTRY DestroyHeapAndResource('))

    def test_c7b_presentation_textures(self):
        # C7b invariants (EXP1370: dxgi.dll CreateProxiesAndActivateFlip
        # refused our swapchain buffers): 2D render targets of the
        # presentation formats with a runtime resource handle get a kernel
        # allocation of that resource through the owner's presentation path;
        # their heap reports that allocation and releases through it.
        source = SOURCE.read_text()
        def fn(name):
            start = source.index(name)
            return source[start:source.index('\n}\n', start)]
        create = fn('static HRESULT APIENTRY CreateHeapAndResource(')
        self.assertIn('runtime_resource.handle', create)
        self.assertIn('AgxD3d12OwnerCreatePresentationTexture(', create)
        self.assertIn('resource_arg->MipLevels == 1 && resource_arg->DepthOrArraySize == 1', create)
        self.assertIn('presentable ? presentation_allocation : AgxD3d12OwnerBufferAllocation(owner, &texture)', create)
        release = fn('static void ReleaseHeap(')
        self.assertLess(release.index('AgxD3d12OwnerDestroyPresentationTexture('), release.index('AgxD3d12OwnerDestroyBuffer('))
        owner = (ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp').read_text()
        p = owner[owner.index('extern "C" HRESULT AgxD3d12OwnerCreatePresentationTexture('):]
        p = p[:p.index('\n}\n')]
        for step in ('AdmissionUmdCreateResourceWithMetadata(device, &create, resource, runtime,', 'AdmissionUmdScreenAdoptAllocation(',
                     'AgxWin32AsahiImportLinearColor32(', 'D3D10_DDI_BIND_PRESENT'):
            self.assertIn(step, p)
        d = owner[owner.index('extern "C" void AgxD3d12OwnerDestroyPresentationTexture('):]
        d = d[:d.index('\n}\n')]
        self.assertLess(d.index('AdmissionUmdReleaseRuntimeResource('), d.index('collect_presentations(owner)'))

    def test_c7c_present(self):
        # C7c invariants (EXP1371: the runtime refused the swapchain present
        # at pfnGetPresentPrivateDriverDataSize and then pfnPresent): no
        # private data; the present returns the buffer's kernel allocation
        # on the queue's context only after the owner flushed for present
        # and published the direct map, and adds no GPU work.
        source = SOURCE.read_text()
        def fn(name):
            start = source.index(name)
            return source[start:source.index('\n}\n', start)]
        self.assertIn('pfnGetPresentPrivateDriverDataSize, GetPresentPrivateDriverDataSize);', source)
        self.assertIn('return 0;', fn('static UINT APIENTRY GetPresentPrivateDriverDataSize('))
        present = fn('static VOID APIENTRY Present(')
        self.assertLess(present.index('AgxD3d12OwnerPreparePresent('), present.index('out->hSrcAllocation = allocation;'))
        self.assertIn('out->hContext = queue->context;', present)
        self.assertIn('out->AddedGpuWork = FALSE;', present)
        self.assertIn('out->BackBufferMultiplicity = 1;', present)
        self.assertIn('ListError(list, hr)', present)
        owner = (ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp').read_text()
        p = owner[owner.index('extern "C" HRESULT AgxD3d12OwnerPreparePresent('):]
        p = p[:p.index('\n}\n')]
        self.assertLess(p.index('AgxWin32AsahiContextFlushForPresent('), p.index('AdmissionUmdGpuvaPublishDirectMap('))

    def test_c10_uav_clears(self):
        # C10 invariants: UAV clears read the CPU descriptor at record time
        # (it may be reused afterwards), refuse float clears of untyped views
        # and split more rects than a command holds; replay converts the descriptor with
        # the dispatch path's DescriptorUav; the owner clears untyped views
        # word-wise and typed views with one pixel of their format.
        source = SOURCE.read_text()
        def fn(name):
            start = source.index(name)
            return source[start:source.index('\n}\n', start)]
        record = fn('static void RecordClearUav(')
        self.assertIn('clear.view = *view;', record)
        self.assertIn('is_float && view->kind == kDescriptorUavBuffer ? 4u', record)
        self.assertIn('ClearPieces(rects)', record)  # more rects: several commands (test_d3d12_refused_calls)
        self.assertIn('DescriptorUav(*view, &o->uav_buffers[u], &o->uavs[u])', fn('static void OwnerBindings('))
        self.assertIn('AgxD3d12OwnerClearUav(owner, &uav, clear.values', source)
        owner = (ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp').read_text()
        c = owner[owner.index('extern "C" HRESULT AgxD3d12OwnerClearUav('):]
        c = c[:c.index('\n}\n')]
        self.assertIn('pipe->clear_buffer(pipe, resource, static_cast<unsigned>(uav->Offset + first * 4)', c)
        self.assertIn('u_default_clear_texture(pipe, resource, uav->Level, &box, pixel);', c)
        self.assertIn('clear_pixel(format, values, is_float, pixel)', c)
        pixel = owner[owner.index('static bool clear_pixel('):]
        pixel = pixel[:pixel.index('\n}\n')]
        self.assertNotIn('util_format_pack_rgba(', pixel)  # u_format.h inline helpers stay out of the UMD

    def test_c11_queries(self):
        # C11 invariants: occlusion/timestamp/statistics heaps only (other
        # heap types refuse); Begin/End/Resolve are list commands replayed in
        # order; a resolve targets a buffer at the resource's base + offset;
        # the owner resolves on the GPU timeline (get_query_result_resource
        # with WAIT) and zero-fills queries never used.
        source = SOURCE.read_text()
        def fn(name):
            start = source.index(name)
            return source[start:source.index('\n}\n', start)]
        create = fn('static HRESULT APIENTRY CreateQueryHeap(')
        self.assertIn('type > static_cast<UINT>(D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS) || !arg->Count ? E_NOTIMPL', create)
        self.assertIn('dst->gpuva - dst->heap->gpuva + offset', fn('static VOID APIENTRY ResolveQueryData('))
        self.assertIn('slot->kind = kCommandQuery;', fn('static void RecordQuery('))
        for member in ('pfnCalcPrivateQueryHeapSize', 'pfnCreateQueryHeap', 'pfnDestroyQueryHeap'):
            self.assertIn('AGX_ASSIGN(D3D12DDI_DEVICE_FUNCS_CORE_0003, %s, %s);' % (member, member[3:]), source)
        owner = (ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp').read_text()
        r = owner[owner.index('extern "C" HRESULT AgxD3d12OwnerResolveQueries('):]
        r = r[:r.index('\n}\n')]
        self.assertIn('get_query_result_resource(pipe, q, PIPE_QUERY_WAIT, PIPE_QUERY_TYPE_U64, 0, resource, at)', r)
        self.assertIn('pipe->clear_buffer(pipe, resource, at, 8u, &zero, 8);', r)
        q = owner[owner.index('extern "C" HRESULT AgxD3d12OwnerQuery('):]
        q = q[:q.index('\n}\n')]
        self.assertIn('PIPE_QUERY_PIPELINE_STATISTICS_SINGLE, s', q)
        self.assertIn('(heap->Type == 1 && (type != 2u || begin))', q)  # timestamps: EndQuery only

    def test_graphics_root_setters_mirror_compute(self):
        # EXP1375: C13 bound graphics UAVs but pfnSetGraphicsRootUnorderedAccessView
        # stayed AGX_REJECT, removing the device; every implemented compute
        # root setter needs its graphics twin
        source = SOURCE.read_text()
        for kind in ('32BitConstant', '32BitConstants', 'ConstantBufferView', 'ShaderResourceView',
                     'UnorderedAccessView', 'DescriptorTable'):
            # C30: through the bundle call log (Bundled<> or the constants copy)
            for bank, tail in (('Compute', 'false'), ('Graphics', 'true')):
                self.assertRegex(source, r'pfnSet%sRoot%s, (Bundled<Set%sRoot%s>::call|BundledRootConstants<%s>)\);'
                                 % (bank, kind, bank, kind, tail))

    def test_command_slots_start_zeroed(self):
        # EXP1374: AppendCommand handed out reused/realloc'd slots unzeroed;
        # a direct draw then replayed a previous command's bytes as its C14
        # indirect stream (device removed in C6C/C6D, crash in C6F)
        source = SOURCE.read_text()
        start = source.index('static AgxD3d12Command *AppendCommand(')
        append = source[start:source.index('\n}\n', start)]
        self.assertIn('memset(slot, 0, sizeof(*slot));', append)

    def test_c14_execute_indirect(self):
        # C14 invariants: only single Draw/DrawIndexed/Dispatch signatures
        # (the Gallium indirect layouts) with a stride covering the record;
        # argument/count placements are resource-relative (+ resource base);
        # indexed indirect view bases are covered by the executable replay;
        # the owner reads the
        # count buffer on the GPU for draws and refuses it for dispatches.
        source = SOURCE.read_text()
        def fn(name):
            start = source.index(name)
            return source[start:source.index('\n}\n', start)]
        create = fn('static HRESULT APIENTRY CreateCommandSignature(')
        self.assertIn('static const UINT bytes[4] = {0u, 16u, 20u, 12u};', create)
        self.assertIn('if (!refusal && arg->ByteStride < offset) refusal = 5u;', create)  # C31: test_d3d12_command_signature
        ei = fn('static VOID APIENTRY ExecuteIndirect(')
        self.assertIn('a->gpuva - a->heap->gpuva + args.BaseAddress.UMD.Offset', ei)
        self.assertIn('c->gpuva - c->heap->gpuva + count.BaseAddress.UMD.Offset', ei)
        owner = (ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp').read_text()
        d = owner[owner.index('extern "C" HRESULT AgxD3d12OwnerDraw('):]
        d = d[:d.index('\n}\n')]
        self.assertIn('indirect.indirect_draw_count = static_cast<struct pipe_resource *>(in->CountBuffer->Resource);', d)
        self.assertIn('pipe->draw_vbo(pipe, &info, 0, in->Buffer ? &indirect : NULL, &range, 1);', d)
        c = owner[owner.index('extern "C" HRESULT AgxD3d12OwnerDispatch('):]
        c = c[:c.index('\n}\n')]
        self.assertIn('indirect->CountBuffer ||', c)
        self.assertIn('info.indirect = static_cast<struct pipe_resource *>(indirect->Buffer->Resource);', c)

    def test_c8a_growing_lists(self):
        # C8a invariants: a list owns a growing command array (doubling from
        # 64), every recorder appends through it and stops with a list error
        # when the heap refuses; Reset keeps the capacity; DestroyCommandList
        # frees the array.
        source = SOURCE.read_text()
        def fn(name):
            start = source.index(name)
            return source[start:source.index('\n}\n', start)]
        append = fn('static AgxD3d12Command *AppendCommand(')
        self.assertIn('list->capacity ? list->capacity * 2u : 64u', append)
        self.assertIn('ListError(list, E_OUTOFMEMORY);', append)
        self.assertNotIn('list->command[list->commands++];\n', source.replace(append, ''))
        self.assertIn('HeapFree(GetProcessHeap(), 0, list->command);', fn('static VOID APIENTRY DestroyCommandList('))
        self.assertNotIn('capacity', fn('static VOID APIENTRY ResetCommandList('))

    def test_package_and_receipts(self):
        package = ROOT / 'drivers/apple-agx/render-admission/umd'
        exports = re.findall(r'(?m)^\s*(OpenAdapter\w+)\s*$',
                             (package / 'AppleAgxRenderAdmissionUmd.def').read_text())
        native = (package / 'AppleAgxRenderAdmissionUmd.vcxproj').read_text()
        wow64 = (package / 'build-umd-x86.ps1').read_text()
        implementations = {
            'OpenAdapter10_2': (r'render-admission\umd\src\umd.c', r'src\umd.c',
                                ROOT / 'drivers/apple-agx/render-admission/umd/src/umd.c'),
            'OpenAdapter12': (r'd3d12\agx_d3d12_ddi.cpp',
                              r'..\..\d3d12\agx_d3d12_ddi.cpp', SOURCE),
        }
        self.assertEqual(set(exports), set(implementations))
        for export, (wow64_unit, native_unit, implementation) in implementations.items():
            with self.subTest(export=export):
                self.assertIn(wow64_unit, wow64)
                self.assertIn(native_unit, native)
                self.assertRegex(implementation.read_text(),
                                 r'\bHRESULT APIENTRY ' + export + r'\s*\(')
        source = SOURCE.read_text()
        opened = source.split('extern "C" HRESULT APIENTRY OpenAdapter12', 1)[1]
        self.assertLess(opened.index('GetEnvironmentVariableA("APPLE_AGX_D3D12"'), opened.index('FillD3D12DDI_ADAPTERFUNCS'))
        for stage in ('d3d12-open-adapter', 'd3d12-versions', 'd3d12-caps',
                      'd3d12-create-device', 'd3d12-close-adapter'):
            with self.subTest(stage=stage):
                self.assertIn(f'AdmissionUmdDiagnostic("{stage}"', source)
