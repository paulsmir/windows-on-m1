#!/usr/bin/env python3
"""Generate a bounded sparse C image from one validated AGX template."""

import argparse
import hashlib
import json
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from tools.agx_materialized_job import (  # noqa: E402
    instantiate_relocation_template,
    validate_relocation_template,
)

GPU_BASE = 0x1503800000
ALIGNMENT = 0x8000


def align_up(value, alignment=ALIGNMENT):
    return (value + alignment - 1) & ~(alignment - 1)


def nonzero_runs(image):
    runs = []
    start = None
    for index, value in enumerate(image):
        if value and start is None:
            start = index
        elif not value and start is not None:
            runs.append((start, bytes(image[start:index])))
            start = None
    if start is not None:
        runs.append((start, bytes(image[start:])))
    return runs


def render_source(template_bytes):
    manifest = validate_relocation_template(template_bytes)
    if (manifest["chip_generation"] != "G13" or
            manifest["firmware_version"] != "V13_5"):
        raise ValueError("template identity is not J313 G13/V13_5")

    offsets = {}
    object_indices = {}
    cursor = 0
    for object_index, item in enumerate(manifest["objects"]):
        cursor = align_up(cursor)
        offsets[item["original_gpu_va"]] = cursor
        object_indices[item["id"]] = object_index
        cursor += item["size"]
    image_bytes = align_up(cursor)
    addresses = {old: GPU_BASE + offset for old, offset in offsets.items()}
    instantiated = instantiate_relocation_template(template_bytes, addresses)
    image = bytearray(image_bytes)
    occupied = []
    for item in instantiated["objects"]:
        offset = offsets[item["original_gpu_va"]]
        end = offset + item["size"]
        if any(offset < other_end and other_start < end
               for other_start, other_end in occupied):
            raise ValueError("template object layout overlaps")
        occupied.append((offset, end))
        image[offset:end] = item["data"]

    runs = nonzero_runs(image)
    data = b"".join(payload for _, payload in runs)
    descriptors = []
    data_offset = 0
    for image_offset, payload in runs:
        descriptors.append((image_offset, data_offset, len(payload)))
        data_offset += len(payload)

    template_hash = hashlib.sha256(template_bytes).hexdigest()
    image_hash = hashlib.sha256(image).hexdigest()
    object_count = len(manifest["objects"])
    relocation_count = len(manifest["relocations"])
    arena_object_index = object_count
    runtime_object_count = object_count + 1
    lines = [
        '#include "apple_agx_render_template.h"',
        '',
        '/* Generated from the validated EXP208 G13/V13_5 relocation template.',
        f' * Template SHA-256: {template_hash}',
        f' * Materialized image SHA-256: {image_hash}',
        ' * Do not edit by hand; regenerate with generate_agx_render_template.py.',
        ' */',
        f'#define APPLE_AGX_RENDER_TEMPLATE_BYTES {image_bytes}u',
        f'#define APPLE_AGX_RENDER_TEMPLATE_OBJECT_COUNT {object_count}u',
        f'#define APPLE_AGX_RENDER_TEMPLATE_RELOCATION_COUNT {relocation_count}u',
        f'#define APPLE_AGX_RENDER_TEMPLATE_ARENA_OBJECT_INDEX {arena_object_index}u',
        f'#define APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT {runtime_object_count}u',
        '',
        'typedef struct _APPLE_AGX_RENDER_TEMPLATE_RUN {',
        '  APPLE_AGX_U32 ImageOffset;',
        '  APPLE_AGX_U32 DataOffset;',
        '  APPLE_AGX_U32 Bytes;',
        '} APPLE_AGX_RENDER_TEMPLATE_RUN;',
        '',
        'static const unsigned char AppleAgxRenderTemplateData[] = {',
    ]
    for index in range(0, len(data), 16):
        chunk = data[index:index + 16]
        lines.append('  ' + ', '.join(f'0x{byte:02x}' for byte in chunk) + ',')
    lines.extend(['};', '', 'static const APPLE_AGX_RENDER_TEMPLATE_RUN AppleAgxRenderTemplateRuns[] = {'])
    for image_offset, payload_offset, size in descriptors:
        lines.append(f'  {{{image_offset}u, {payload_offset}u, {size}u}},')
    lines.extend(['};', '',
        'static const APPLE_AGX_RENDER_TEMPLATE_OBJECT_LAYOUT',
        'AppleAgxRenderTemplateLayouts[APPLE_AGX_RENDER_TEMPLATE_OBJECT_COUNT] = {',
    ])
    for object_index, item in enumerate(manifest["objects"]):
        original_gpu_va = item["original_gpu_va"]
        original_physical = item.get("original_physical_address") or 0
        arena_offset = offsets[original_gpu_va]
        packed_gpu_va = GPU_BASE + arena_offset
        name = json.dumps(item["name"], ensure_ascii=True)
        lines.append(
            f'  {{{object_index}u, {name}, {item["context_id"]}u, '
            f'0x{original_gpu_va:x}ULL, 0x{original_physical:x}ULL, '
            f'{arena_offset}u, 0x{packed_gpu_va:x}ULL, {item["size"]}u}},'
        )
    lines.extend(['};', '',
        'static const APPLE_AGX_EXP208_RELOCATION',
        'AppleAgxRenderTemplateRelocationData[APPLE_AGX_RENDER_TEMPLATE_RELOCATION_COUNT] = {',
    ])
    address_spaces = {
        "gpu_va": "AppleAgxExp208RelocationGpuVa",
        "physical": "AppleAgxExp208RelocationPhysical",
    }
    encodings = {
        "exact_u64": "AppleAgxExp208RelocationExactU64",
        "ta_flagged_gpu_va": "AppleAgxExp208RelocationTaFlaggedGpuVa",
        "gpu_va_page_32k_u32": "AppleAgxExp208RelocationGpuVaPage32kU32",
    }
    for relocation in manifest["relocations"]:
        lines.append(
            f'  {{{object_indices[relocation["source_id"]]}u, '
            f'{relocation["source_offset"]}u, '
            f'{object_indices[relocation["target_id"]]}u, '
            f'{relocation["target_offset"]}u, '
            f'{address_spaces[relocation["address_space"]]}, '
            f'{encodings[relocation["encoding"]]}, '
            f'0x{relocation["encoding_bits"]:x}ULL}},'
        )
    lines.extend([
        '};', '',
        'APPLE_AGX_U32 AppleAgxRenderTemplateBytes(void) {',
        '  return APPLE_AGX_RENDER_TEMPLATE_BYTES;',
        '}', '',
        'APPLE_AGX_U32 AppleAgxRenderTemplateObjectCount(void) {',
        '  return APPLE_AGX_RENDER_TEMPLATE_OBJECT_COUNT;',
        '}', '',
        'APPLE_AGX_U32 AppleAgxRenderTemplateRuntimeObjectCount(void) {',
        '  return APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT;',
        '}', '',
        'APPLE_AGX_U32 AppleAgxRenderTemplateArenaObjectIndex(void) {',
        '  return APPLE_AGX_RENDER_TEMPLATE_ARENA_OBJECT_INDEX;',
        '}', '',
        'APPLE_AGX_U32 AppleAgxRenderTemplateRelocationCount(void) {',
        '  return APPLE_AGX_RENDER_TEMPLATE_RELOCATION_COUNT;',
        '}', '',
        'const APPLE_AGX_RENDER_TEMPLATE_OBJECT_LAYOUT *',
        'AppleAgxRenderTemplateObjectLayouts(void) {',
        '  return AppleAgxRenderTemplateLayouts;',
        '}', '',
        'const APPLE_AGX_EXP208_RELOCATION *AppleAgxRenderTemplateRelocations(void) {',
        '  return AppleAgxRenderTemplateRelocationData;',
        '}', '',
        'APPLE_AGX_BOOL AppleAgxRenderTemplateMaterialize(',
        '    void *Arena, APPLE_AGX_U32 ArenaCapacity,',
        '    APPLE_AGX_RENDER_TEMPLATE_ROOTS *Roots) {',
        '  unsigned char *arena = (unsigned char *)Arena;',
        '  APPLE_AGX_U32 index;',
        '  APPLE_AGX_U32 runIndex;',
        '',
        '  if (arena == (void *)0 || Roots == (void *)0 ||',
        '      ArenaCapacity < APPLE_AGX_RENDER_TEMPLATE_BYTES)',
        '    return APPLE_AGX_FALSE;',
        '  for (index = 0u; index < APPLE_AGX_RENDER_TEMPLATE_BYTES; ++index)',
        '    arena[index] = 0u;',
        '  for (runIndex = 0u;',
        '       runIndex < (APPLE_AGX_U32)(sizeof(AppleAgxRenderTemplateRuns) /',
        '                                  sizeof(AppleAgxRenderTemplateRuns[0]));',
        '       ++runIndex) {',
        '    const APPLE_AGX_RENDER_TEMPLATE_RUN *run =',
        '        &AppleAgxRenderTemplateRuns[runIndex];',
        '    for (index = 0u; index < run->Bytes; ++index)',
        '      arena[run->ImageOffset + index] =',
        '          AppleAgxRenderTemplateData[run->DataOffset + index];',
        '  }',
    ])
    for index, root in enumerate(instantiated['ta_roots']):
        lines.append(f'  Roots->Ta[{index}] = 0x{root:x}ULL;')
    for index, root in enumerate(instantiated['d3_roots']):
        lines.append(f'  Roots->D3[{index}] = 0x{root:x}ULL;')
    lines.extend([
        '  return APPLE_AGX_TRUE;',
        '}', '',
        'APPLE_AGX_BOOL AppleAgxRenderTemplateBuildRelocationObjects(',
        '    void *Arena, APPLE_AGX_U32 ArenaCapacity,',
        '    APPLE_AGX_U64 ArenaPhysicalAddress,',
        '    APPLE_AGX_EXP208_RELOCATION_OBJECT *Objects,',
        '    APPLE_AGX_U32 ObjectCapacity) {',
        '  unsigned char *arena = (unsigned char *)Arena;',
        '  APPLE_AGX_U32 index;',
        '  const APPLE_AGX_U64 maximumAddress = ~(APPLE_AGX_U64)0;',
        '',
        '  if (arena == (void *)0 || Objects == (void *)0 ||',
        '      ArenaCapacity < APPLE_AGX_RENDER_TEMPLATE_BYTES ||',
        '      ObjectCapacity < APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT ||',
        '      ArenaPhysicalAddress >',
        '          maximumAddress - APPLE_AGX_RENDER_TEMPLATE_BYTES)',
        '    return APPLE_AGX_FALSE;',
        '  for (index = 0u; index < APPLE_AGX_RENDER_TEMPLATE_OBJECT_COUNT;',
        '       ++index) {',
        '    const APPLE_AGX_RENDER_TEMPLATE_OBJECT_LAYOUT *layout =',
        '        &AppleAgxRenderTemplateLayouts[index];',
        '    Objects[index].GpuVa = layout->PackedGpuVa;',
        '    Objects[index].PhysicalAddress =',
        '        ArenaPhysicalAddress + layout->ArenaOffset;',
        '    Objects[index].Size = layout->Size;',
        '    Objects[index].Data = arena + layout->ArenaOffset;',
        '  }',
        '  Objects[APPLE_AGX_RENDER_TEMPLATE_ARENA_OBJECT_INDEX].GpuVa =',
        '      APPLE_AGX_RENDER_TEMPLATE_GPU_BASE;',
        '  Objects[APPLE_AGX_RENDER_TEMPLATE_ARENA_OBJECT_INDEX].PhysicalAddress =',
        '      ArenaPhysicalAddress;',
        '  Objects[APPLE_AGX_RENDER_TEMPLATE_ARENA_OBJECT_INDEX].Size =',
        '      APPLE_AGX_RENDER_TEMPLATE_BYTES;',
        '  Objects[APPLE_AGX_RENDER_TEMPLATE_ARENA_OBJECT_INDEX].Data = arena;',
        '  return APPLE_AGX_TRUE;',
        '}', '',
    ])
    report = {
        'template_sha256': template_hash,
        'image_sha256': image_hash,
        'image_bytes': image_bytes,
        'nonzero_bytes': len(data),
        'run_count': len(runs),
        'object_count': object_count,
        'runtime_object_count': runtime_object_count,
        'arena_object_index': arena_object_index,
        'relocation_count': relocation_count,
        'ta_roots': instantiated['ta_roots'],
        'd3_roots': instantiated['d3_roots'],
    }
    return '\n'.join(lines), report


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('template', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--report', type=Path)
    args = parser.parse_args()
    source, report = render_source(args.template.read_bytes())
    args.output.write_text(source, encoding='utf-8')
    if args.report:
        args.report.write_text(json.dumps(report, indent=2, sort_keys=True) + '\n',
                               encoding='utf-8')


if __name__ == '__main__':
    main()
