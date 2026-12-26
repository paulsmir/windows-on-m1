"""Shader programs at an offset of a shared buffer (winsys/agx_win32_shader_code.h).

Runs after every other projection. A place that still takes the buffer's own
address for a program's stops the build: the GPU would run another program.
"""
import hashlib
import re


def project_sources(out, project, overlays):
    def change(path, edits):
        target = out/path
        text = target.read_text()
        for old, new, count in edits:
            if text.count(old) != count:
                raise SystemExit('Ambiguous shader pack anchor: %s: %s' % (path, old))
            text = text.replace(old, new)
        for name in ('cs', 'linked', 'compiled', 'binary'):
            if re.search(r'\b%s->bo->va->addr(?! \+ %s->bo_offset)' % (name, name), text) or \
               re.search(r'\b%s->bo = agx_bo_create' % name, text):
                raise SystemExit('Shader address without its offset: ' + path)
        target.write_text(text)
        overlays.setdefault(path, {})['after_shader_pack'] = hashlib.sha256(target.read_bytes()).hexdigest()

    gallium = 'src/gallium/drivers/asahi/'
    field = '   struct agx_bo *bo;\n\n   /* %s'
    offset = '   struct agx_bo *bo;\n   unsigned bo_offset; /* of the program in bo */\n\n   /* %s'
    change(gallium + 'agx_state.h', [(field % 'Uniforms the driver must push', offset % 'Uniforms the driver must push', 1)])
    change('src/asahi/lib/agx_linker.h', [(field % 'Set if the linked SW', offset % 'Set if the linked SW', 1)])
    change('src/asahi/lib/agx_linker.c', [
        ('#include "agx_linker.h"\n', '#include "agx_linker.h"\n#include "agx_win32_shader_code.h"\n', 1),
        ('   linked->bo = agx_bo_create(dev, size, 0, AGX_BO_EXEC | AGX_BO_LOW_VA,\n'
         '                              "Linked executable");',
         '   linked->bo = AgxWin32AsahiShaderCode(dev, size, "Linked executable",\n'
         '                                        &linked->bo_offset);', 1),
        ('      linked->bo = NULL;\n      return;\n   }',
         '      linked->bo = NULL;\n      return;\n   }\n   linked_map += linked->bo_offset;', 1),
        ('linked->bo->va->addr', 'linked->bo->va->addr + linked->bo_offset', 1)])
    change(gallium + 'agx_state.c', [
        ('#include "agx_state.h"\n', '#include "agx_state.h"\n#include "agx_win32_shader_code.h"\n', 1),
        ('      compiled->bo = agx_bo_create(dev, compiled->b.info.binary_size, 0,\n'
         '                                   AGX_BO_EXEC | AGX_BO_LOW_VA, "Executable");',
         '      compiled->bo = AgxWin32AsahiShaderCode(dev, compiled->b.info.binary_size,\n'
         '                                             "Executable", &compiled->bo_offset);', 1),
        ('      memcpy(mapped, compiled->b.binary, compiled->b.info.binary_size);',
         '      memcpy((uint8_t *)mapped + compiled->bo_offset, compiled->b.binary,\n'
         '             compiled->b.info.binary_size);', 1)])
    change(gallium + 'agx_win32_pipeline.inc', [
        ('cs->bo->va->addr', 'cs->bo->va->addr + cs->bo_offset', 6),
        ('linked->bo->va->addr,\n         linked->bo->size,',
         'linked->bo->va->addr + linked->bo_offset,\n         linked->bo->size - linked->bo_offset,', 1)])
    create = ('binary->bo = agx_bo_create(&screen->dev, size, 0,\n%s'
              'AGX_BO_EXEC | AGX_BO_LOW_VA, "Executable");')
    pack = 'binary->bo = AgxWin32AsahiShaderCode(&screen->dev, size, "Executable",\n%s&binary->bo_offset);'
    change(gallium + 'agx_disk_cache.c', [
        ('#include "agx_disk_cache.h"\n', '#include "agx_disk_cache.h"\n#include "agx_win32_shader_code.h"\n', 1),
        (create % (' ' * 36), pack % (' ' * 47), 1),
        (create % (' ' * 33), pack % (' ' * 44), 1),
        ('memcpy(mapped, binary->b.binary, size);', 'memcpy((uint8_t *)mapped + binary->bo_offset, binary->b.binary, size);', 1),
        ('blob_copy_bytes(blob, mapped, size);', 'blob_copy_bytes(blob, (uint8_t *)mapped + binary->bo_offset, size);', 1),
        ('code_size ? agx_bo_map(binary->bo) : NULL, code_size);',
         'code_size ? (uint8_t *)agx_bo_map(binary->bo) + binary->bo_offset : NULL,\n         code_size);', 1)])
