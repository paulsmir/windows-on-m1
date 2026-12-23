#!/usr/bin/env python3
"""TRI-MERGE: APPLE_AGX_D3D12_TRI_MERGE (mesa/winsys/agx_win32_tri_merge.h).

Projected into agx_state.c after the allocation-failure projection of
asahi_fast_link. The linked program is a cached object of its shader, so the
decision is taken once per link, on the word agx_fast_link packed; the linker
itself stays Asahi's. The mark that says why the main shader wants the bit comes
from the compiler (native-asahi-latency-schedule.py TRI_MERGE).
"""
import hashlib

STATE = 'src/gallium/drivers/asahi/agx_state.c'


def once(text, old, new):
    if text.count(old) != 1:
        raise RuntimeError('Ambiguous tri merge anchor: ' + old[:100])
    return text.replace(old, new, 1)


def project_state(s):
    s = once(s, '#include "libagx_dgc.h"\n',
             '#include "libagx_dgc.h"\n#include "agx_win32_tri_merge.h"\n\n'
             'void (*AgxWin32TriMergeHook)(const uint32_t *values, unsigned count);\n')
    s = once(s, '   /* Cache the fast linked program */\n',
             '''   /* TRI-MERGE: off, the linked word is Asahi's */
   if (so->type == MESA_SHADER_FRAGMENT && agx_win32_tri_merge_mode())
      agx_win32_tri_merge_link(linked, &key->main->b.info, &prolog->b.info,
                               &epilog->b.info, key->prolog.fs.statistics,
                               key->epilog.fs.nr_samples);

   /* Cache the fast linked program */
''')
    # The second word no longer carries the bit for a cleared program: lines and
    # points say it there too, so that no draw depends on how the hardware
    # combines the two words (Asahi's comment there: rasterizer_discard needs both).
    s = once(s, '      .fragment_control_2 = IS_DIRTY(FS_PROG) || IS_DIRTY(RS),\n',
             '      .fragment_control_2 = IS_DIRTY(FS_PROG) || IS_DIRTY(RS) ||\n'
             '                            (agx_win32_tri_merge_mode() && IS_DIRTY(PRIM)),\n')
    return once(s, '         cfg.tag_write_disable = rast->base.rasterizer_discard;\n',
                '         cfg.tag_write_disable = rast->base.rasterizer_discard;\n'
                '         cfg.disable_tri_merging =\n'
                '            agx_win32_tri_merge_mode() && (is_lines || is_points);\n')


def project_sources(out, project, overlays):
    text = project_state((out / STATE).read_text())
    (out / STATE).write_text(text)
    overlays.setdefault(STATE, {})['after_tri_merge'] = hashlib.sha256(text.encode()).hexdigest()
