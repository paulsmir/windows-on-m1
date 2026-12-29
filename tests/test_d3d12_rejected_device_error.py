"""Execute current D3D12 device, list and queue error routes for two devices."""
from pathlib import Path
import hashlib
import os
import re
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp'
WDK = ROOT / '.local/reference/wdk26100/d3d12umddi.h'
WDK_SHA256 = 'd338e00bbd079cfed42434b5bd8cb9c658238cfe22747fb7d3b7cff3a3cabc28'


def block(source, marker):
    start = source.index(marker)
    opening = source.index('{', start)
    depth, end = 1, opening + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


class RejectedDeviceError(unittest.TestCase):
    def test_rejection_uses_invoked_device_callback(self):
        self.assertEqual(hashlib.sha256(WDK.read_bytes()).hexdigest(), WDK_SHA256)
        wdk = WDK.read_text(encoding='utf-8-sig')
        table = re.search(r'typedef struct D3D12DDI_DEVICE_FUNCS_CORE_0003\s*\{(.*?)\}\s*D3D12DDI_DEVICE_FUNCS_CORE_0003', wdk, re.S)
        self.assertIsNotNone(table)
        slots = re.findall(r'\b(pfn\w+)\s*;', table.group(1))
        self.assertEqual(len(slots), 89)
        self.assertEqual(slots.index('pfnGetImplicitPhysicalAdapterMask'), 84)
        list_table = re.search(r'typedef struct D3D12DDI_COMMAND_LIST_FUNCS_3D_0003\s*\{(.*?)\}\s*D3D12DDI_COMMAND_LIST_FUNCS_3D_0003', wdk, re.S)
        list_slots = re.findall(r'\b(pfn\w+)\s*;', list_table.group(1))
        self.assertEqual(len(list_slots), 51)
        self.assertEqual(list_slots.index('pfnBlt'), 18)
        queue_table = re.search(r'typedef struct D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001\s*\{(.*?)\}\s*D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001', wdk, re.S)
        queue_slots = re.findall(r'\b(pfn\w+)\s*;', queue_table.group(1))
        self.assertEqual(len(queue_slots), 7)
        self.assertEqual(queue_slots.index('pfnSignalFence'), 5)
        source = SOURCE.read_text()
        selected = 'AGX_ASSIGN(D3D12DDI_DEVICE_FUNCS_CORE_0003, pfnGetImplicitPhysicalAdapterMask, AGX_REJECT(D3D12DDI_DEVICE_FUNCS_CORE_0003, pfnGetImplicitPhysicalAdapterMask));'
        self.assertEqual(source.count(selected), 1)
        rejected = source[source.index('template<class T> struct TableOf;'):source.index('#ifdef APPLE_AGX_D3D12_NATIVE_OWNER\n#define AGX_TILED_QUEUE(')]
        # Every table revision reports the type of its own table; the fixture
        # knows the records of the three tables whose slots it calls.
        types = {'DEVICE_FUNCS_CORE': 'DEVICE_CORE', 'COMMAND_LIST_FUNCS_3D': 'COMMAND_LIST_3D',
                 'COMMAND_QUEUE_FUNCS_CORE': 'COMMAND_QUEUE_3D'}
        known = {'DEVICE_FUNCS_CORE_0003', 'COMMAND_LIST_FUNCS_3D_0003', 'COMMAND_QUEUE_FUNCS_CORE_0001'}
        mapping = re.compile(r'template<> struct TableOf<D3D12DDI_(\w+)_(\d{4})> '
                             r'\{ static constexpr UINT value = D3D12DDI_TABLE_TYPE_(\w+); \};\n')
        found = mapping.findall(rejected)
        self.assertEqual(len(found), rejected.count('template<> struct TableOf<'))
        for table_name, revision, kind in found:
            self.assertEqual(kind, types[table_name], table_name + '_' + revision)
        self.assertLessEqual(known, {name + '_' + revision for name, revision, _ in found})
        rejected = mapping.sub(lambda m: m[0] if m[1] + '_' + m[2] in known else '', rejected)
        # The one owner of the device error, once the queue ingress worker exists.
        setter = 'static void SetDeviceError('
        actual = (block(source, 'struct AgxD3d12Device {') + ';\n' +
                  ('static thread_local bool t_ingress_worker;\n' + block(source, 'static void ErrorReceipt(') + '\n' + block(source, setter) + '\n'
                   if setter in source else '') +
                  block(source, 'static void ReportRejectedDeviceError(D3D12DDI_HDEVICE handle, HRESULT error, UINT line) {') + '\n' +
                  block(source, 'static HRESULT APIENTRY CreateDevice(') + '\n' +
                  re.search(r'\nstatic constexpr UINT kSoEntries = [^;]*;', source)[0] + '\n' +
                  block(source, 'struct AgxD3d12StreamOutput {') + ';\n' +
                  block(source, 'struct AgxD3d12Shader {') + ';\n' +
                  block(source, 'static void StoreShader(') + '\n' +
                  block(source, 'static VOID APIENTRY CreateShader(') + '\n' +
                  block(source, 'static VOID APIENTRY CreateComputeShader(') + '\n' +
                  block(source, 'template<class Desc, UINT Kind> struct AgxD3d12State {') + ';\n' +
                  re.search(r'\nusing BlendState = AgxD3d12State<[^;]*;\n', source)[0] +
                  block(source, 'struct AgxD3d12ElementLayout {') + ';\n' +
                  block(source, 'static VOID APIENTRY CreateElementLayout(') + '\n')
        for name in ('kSoTargets', 'kViewports'):
            actual += re.search(r'\nstatic constexpr UINT ' + name + ' = [^;]*;', source)[0] + '\n'
        for name in ('AgxD3d12SoTarget', 'AgxD3d12ViewportSet', 'AgxD3d12CommandList'):
            actual += block(source, 'struct ' + name + ' {') + ';\n'
        actual += block(source, 'static bool ReceiptDue(') + '\n'
        actual += block(source, 'static void ListError(') + '\n'
        list_helper = 'static void ReportRejectedListError(D3D12DDI_HCOMMANDLIST handle, HRESULT error, UINT line) {'
        if list_helper in source:
            actual += block(source, list_helper) + '\n'
        actual += block(source, 'static AgxD3d12Device *DeviceOf(') + '\n'
        actual += block(source, 'struct AgxD3d12CommandQueue {') + ';\n'
        if 'static void QueueListed(' in source:
            actual += block(source, 'static void QueueListed(') + '\n'
        actual += block(source, 'static SIZE_T APIENTRY CalcPrivateCommandQueueSize(') + '\n'
        actual += block(source, 'static HRESULT APIENTRY CreateCommandQueue(') + '\n'
        queue_helper = 'static void ReportRejectedQueueError(D3D12DDI_HCOMMANDQUEUE handle, HRESULT error, UINT line) {'
        if queue_helper in source:
            actual += block(source, queue_helper) + '\n'
        selected_list = 'AGX_ASSIGN(D3D12DDI_COMMAND_LIST_FUNCS_3D_0003, pfnBlt, AGX_REJECT(D3D12DDI_COMMAND_LIST_FUNCS_3D_0003, pfnBlt));'
        self.assertEqual(source.count(selected_list), 1)
        selected_queue = 'AGX_ASSIGN(D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001, pfnSignalFence, AGX_REJECT(D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001, pfnSignalFence));'
        self.assertEqual(source.count(selected_queue), 1)
        fixture = (ROOT / 'tests/d3d12_rejected_device_error_fixture.cpp').read_text()
        fixture = fixture.replace('/* ACTUAL_REJECTED */', rejected)
        fixture = fixture.replace('/* ACTUAL_DEVICE */', actual)
        fixture = fixture.replace('/* ACTUAL_TABLE_ASSIGNMENT */', selected)
        fixture = fixture.replace('/* ACTUAL_LIST_ASSIGNMENT */', selected_list)
        fixture = fixture.replace('/* ACTUAL_QUEUE_ASSIGNMENT */', selected_queue)
        with tempfile.TemporaryDirectory(prefix='d3d12-device-error-') as directory:
            cpp = Path(directory) / 'fixture.cpp'
            exe = Path(directory) / 'fixture'
            cpp.write_text(fixture)
            build = subprocess.run([os.environ.get('CXX', 'clang++'), '-std=c++17',
                                    '-fsanitize=address,undefined', '-I', str(SOURCE.parent), str(cpp), '-o', str(exe)],
                                   capture_output=True, text=True, timeout=60)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=20)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
