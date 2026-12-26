"""The driver's heap range code for the host fixtures (agx_d3d12_ddi.cpp)."""


def _until(text, start, last):
    return text[text.index(start):text.index('\n}\n', text.index(last)) + 3]


def types(text):
    """AgxD3d12HeapRanges, before the fixture's AgxD3d12Dispatch"""
    start = text.index('enum : UINT { kRangeFirst')
    return '#include <cstddef>\nusing SIZE_T = size_t;\n' + text[start:text.index('struct AgxD3d12Dispatch {', start)]


def access(text):
    return _until(text, 'struct AgxD3d12HeapRange {', 'static void SetHeapRange(')


def lists(text):
    return _until(text, 'static void FreeHeapRanges(', 'static AgxD3d12HeapRanges *NewHeapRanges(')


def fill(fixture, text):
    """tests/d3d12_register_spaces_fixture.cpp with the production code"""
    return (fixture.replace('/* PRODUCTION_HEAP_RANGE_TYPES */', types(text))
            .replace('/* PRODUCTION_HEAP_RANGES */', access(text) + lists(text)))
