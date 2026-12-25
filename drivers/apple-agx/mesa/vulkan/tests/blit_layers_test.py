"""The do_blit that prepare-honeykrisp.py puts into the Vulkan runtime: one render for
each layer must read and write what the one layered render of Mesa did. Runs with any
C compiler: python3 blit_layers_test.py"""
import os
import runpy
import subprocess
import tempfile
from pathlib import Path

changes = runpy.run_path(str(Path(__file__).parents[1] / 'scripts/prepare-honeykrisp.py'))['RENDER_CHANGES']
code = changes['src/vulkan/runtime/vk_meta_blit_resolve.c'][-1][1]
code = code[:code.index('void\nvk_meta_blit_image(')]

SOURCE = r'''
#include <math.h>
#include <stdint.h>
#include <stdio.h>
typedef int VkFormat, VkImageLayout, VkSampler;
typedef struct { uint32_t aspectMask, mipLevel, baseArrayLayer, layerCount; } VkImageSubresourceLayers;
struct vk_command_buffer; struct vk_meta_device; struct vk_image; struct vk_meta_blit_key;
struct vk_meta_blit_push_data { float x_off, y_off, x_scale, y_scale, z_off, z_scale; uint32_t pad, stencil_bit; };
struct vk_meta_rect { uint32_t x0, y0, x1, y1; float z; uint32_t layer; };
static struct { uint32_t layer, source_base, source_count, x0; float z, x_off; } seen[64];
static unsigned count, bad;
static void
do_blit_layer(struct vk_command_buffer *cmd, struct vk_meta_device *meta, struct vk_image *src_image,
              VkFormat src_format, VkImageLayout src_layout, VkImageSubresourceLayers src,
              struct vk_image *dst_image, VkFormat dst_format, VkImageLayout dst_layout,
              VkImageSubresourceLayers dst, VkSampler sampler, struct vk_meta_blit_key *key,
              struct vk_meta_blit_push_data *push, const struct vk_meta_rect *rect, uint32_t layers)
{
   bad += dst.layerCount != 1 || layers != 1 || rect->layer || src_format != 1 || src_layout != 2 ||
          dst_format != 3 || dst_layout != 4 || sampler != 5;
   /* build_blit_shader: gl_Layer + 0.5, scale, offset */
   seen[count].z = (rect->layer + 0.5f) * push->z_scale + push->z_off;
   seen[count].layer = dst.baseArrayLayer + rect->layer;
   seen[count].x0 = rect->x0;
   seen[count].x_off = push->x_off;
   seen[count].source_base = src.baseArrayLayer;
   seen[count++].source_count = src.layerCount;
}
CODE
int main(void)
{
   const float scales[] = {1, -1, 0.25f, -0.25f, 1.0f / 3, 0.0625f};
   for (unsigned base = 0; base < 5; base += 2)
      for (unsigned first = 0; first < 4; ++first)
         for (unsigned layers = 1; layers < 9; ++layers)
            for (unsigned s = 0; s < 6; ++s) {
               const struct vk_meta_blit_push_data push = {.x_off = 7, .z_off = 0.75f, .z_scale = scales[s]};
               const struct vk_meta_rect rect = {.x0 = 9, .x1 = 10, .layer = first};
               count = 0;
               do_blit(0, 0, 0, 1, 2, (VkImageSubresourceLayers){1, 0, 6, layers}, 0, 3, 4,
                       (VkImageSubresourceLayers){1, 0, base, layers}, 5, 0, &push, &rect, layers);
               bad += count != layers;
               for (unsigned l = 0; l < layers; ++l)
                  bad += seen[l].layer != base + first + l || seen[l].x0 != 9 || seen[l].x_off != 7 ||
                         seen[l].source_base != 6 || seen[l].source_count != layers ||
                         fabsf(seen[l].z - ((first + l + 0.5f) * scales[s] + 0.75f)) > 1e-5f;
            }
   printf(bad ? "FAIL %u\n" : "PASS\n", bad);
   return bad != 0;
}
'''
with tempfile.TemporaryDirectory() as folder:
    source = Path(folder, 'blit.c')
    source.write_text(SOURCE.replace('CODE', code))
    subprocess.run([os.environ.get('CC', 'cc'), '-Wall', '-Wno-format-extra-args', '-Wno-format-security', '-Werror', source, '-lm',
                    '-o', source.with_suffix('.exe')], check=True)
    raise SystemExit(subprocess.run([source.with_suffix('.exe')]).returncode)
