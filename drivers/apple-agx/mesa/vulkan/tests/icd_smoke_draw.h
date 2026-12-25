/* The draws of icd_smoke.c: small targets, one triangle over half of them. With
 * a GPU every pixel is compared; the stub only judges the commands. */

/* Two shaders written as SPIR-V assembly and put through
 * spirv-as and spirv-val; the GLSL says what they do. */
/* The half of the target above and left of its diagonal, at depth 0.5:
 *   void main() { gl_Position = vec4(gl_VertexIndex == 1 ? 1.0 : -1.0,
 *                                    gl_VertexIndex == 2 ? 1.0 : -1.0, 0.5, 1.0); } */
static const uint32_t vertex_shader[] = {
   0x07230203, 0x00010600, 0x00070000, 0x00000018, 0x00000000, 0x00020011,
   0x00000001, 0x0003000e, 0x00000000, 0x00000001, 0x0007000f, 0x00000000,
   0x00000001, 0x6e69616d, 0x00000000, 0x00000002, 0x00000003, 0x00040047,
   0x00000002, 0x0000000b, 0x0000002a, 0x00040047, 0x00000003, 0x0000000b,
   0x00000000, 0x00020013, 0x00000004, 0x00030021, 0x00000005, 0x00000004,
   0x00040015, 0x00000006, 0x00000020, 0x00000001, 0x00030016, 0x00000007,
   0x00000020, 0x00020014, 0x00000008, 0x00040017, 0x00000009, 0x00000007,
   0x00000004, 0x00040020, 0x0000000a, 0x00000001, 0x00000006, 0x00040020,
   0x0000000b, 0x00000003, 0x00000009, 0x0004003b, 0x0000000a, 0x00000002,
   0x00000001, 0x0004003b, 0x0000000b, 0x00000003, 0x00000003, 0x0004002b,
   0x00000006, 0x0000000c, 0x00000001, 0x0004002b, 0x00000006, 0x0000000d,
   0x00000002, 0x0004002b, 0x00000007, 0x0000000e, 0xbf800000, 0x0004002b,
   0x00000007, 0x0000000f, 0x3f800000, 0x0004002b, 0x00000007, 0x00000010,
   0x3f000000, 0x00050036, 0x00000004, 0x00000001, 0x00000000, 0x00000005,
   0x000200f8, 0x00000011, 0x0004003d, 0x00000006, 0x00000012, 0x00000002,
   0x000500aa, 0x00000008, 0x00000013, 0x00000012, 0x0000000c, 0x000500aa,
   0x00000008, 0x00000014, 0x00000012, 0x0000000d, 0x000600a9, 0x00000007,
   0x00000015, 0x00000013, 0x0000000f, 0x0000000e, 0x000600a9, 0x00000007,
   0x00000016, 0x00000014, 0x0000000f, 0x0000000e, 0x00070050, 0x00000009,
   0x00000017, 0x00000015, 0x00000016, 0x00000010, 0x0000000f, 0x0003003e,
   0x00000003, 0x00000017, 0x000100fd, 0x00010038,
};

/* layout(location = 0..3) out vec4 o0, o1, o2, o3;
 *   void main() { o0 = o1 = o2 = o3 = vec4(0.2, 0.4, 0.6, 1.0); } */
static const uint32_t fragment_shader[] = {
   0x07230203, 0x00010600, 0x00070000, 0x00000011, 0x00000000, 0x00020011,
   0x00000001, 0x0003000e, 0x00000000, 0x00000001, 0x0009000f, 0x00000004,
   0x00000001, 0x6e69616d, 0x00000000, 0x00000002, 0x00000003, 0x00000004,
   0x00000005, 0x00030010, 0x00000001, 0x00000007, 0x00040047, 0x00000002,
   0x0000001e, 0x00000000, 0x00040047, 0x00000003, 0x0000001e, 0x00000001,
   0x00040047, 0x00000004, 0x0000001e, 0x00000002, 0x00040047, 0x00000005,
   0x0000001e, 0x00000003, 0x00020013, 0x00000006, 0x00030021, 0x00000007,
   0x00000006, 0x00030016, 0x00000008, 0x00000020, 0x00040017, 0x00000009,
   0x00000008, 0x00000004, 0x00040020, 0x0000000a, 0x00000003, 0x00000009,
   0x0004003b, 0x0000000a, 0x00000002, 0x00000003, 0x0004003b, 0x0000000a,
   0x00000003, 0x00000003, 0x0004003b, 0x0000000a, 0x00000004, 0x00000003,
   0x0004003b, 0x0000000a, 0x00000005, 0x00000003, 0x0004002b, 0x00000008,
   0x0000000b, 0x3e4ccccd, 0x0004002b, 0x00000008, 0x0000000c, 0x3ecccccd,
   0x0004002b, 0x00000008, 0x0000000d, 0x3f19999a, 0x0004002b, 0x00000008,
   0x0000000e, 0x3f800000, 0x0007002c, 0x00000009, 0x0000000f, 0x0000000b,
   0x0000000c, 0x0000000d, 0x0000000e, 0x00050036, 0x00000006, 0x00000001,
   0x00000000, 0x00000007, 0x000200f8, 0x00000010, 0x0003003e, 0x00000002,
   0x0000000f, 0x0003003e, 0x00000003, 0x0000000f, 0x0003003e, 0x00000004,
   0x0000000f, 0x0003003e, 0x00000005, 0x0000000f, 0x000100fd, 0x00010038,
};

#define SIZE 256 /* pixels, both ways */

struct draw_case {
   const char *name;
   unsigned targets, samples;
   VkFormat depth;
};

static const struct draw_case draw_cases[] = {
   {"one target", 1, 1, VK_FORMAT_UNDEFINED},
   {"depth and stencil", 1, 1, VK_FORMAT_D32_SFLOAT_S8_UINT},
   {"four targets", 4, 1, VK_FORMAT_UNDEFINED},
   {"four samples and a resolve", 1, 4, VK_FORMAT_D16_UNORM},
   {"depth only", 0, 1, VK_FORMAT_D32_SFLOAT},
   {"no target", 0, 1, VK_FORMAT_UNDEFINED},
};

struct draw_image {
   VkImage image;
   VkDeviceMemory memory;
   VkImageView view;
};

static int
make_image(PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr, VkDevice device, VkFormat format,
           unsigned samples, VkImageUsageFlags usage, VkImageAspectFlags aspects,
           struct draw_image *out)
{
   DEVICE(vkCreateImage);
   DEVICE(vkGetImageMemoryRequirements);
   DEVICE(vkAllocateMemory);
   DEVICE(vkBindImageMemory);
   DEVICE(vkCreateImageView);
   VkImageCreateInfo info = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
   info.imageType = VK_IMAGE_TYPE_2D;
   info.format = format;
   info.extent = (VkExtent3D){SIZE, SIZE, 1};
   info.mipLevels = info.arrayLayers = 1;
   info.samples = samples;
   info.usage = usage;
   CHECK(!vkCreateImage(device, &info, NULL, &out->image));
   VkMemoryRequirements needs;
   vkGetImageMemoryRequirements(device, out->image, &needs);
   VkMemoryAllocateInfo allocate = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, needs.size, 0};
   CHECK(needs.memoryTypeBits & 1);
   CHECK(!vkAllocateMemory(device, &allocate, NULL, &out->memory));
   CHECK(!vkBindImageMemory(device, out->image, out->memory, 0));
   VkImageViewCreateInfo view = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
   view.image = out->image;
   view.viewType = VK_IMAGE_VIEW_TYPE_2D;
   view.format = format;
   view.subresourceRange = (VkImageSubresourceRange){aspects, 0, 1, 0, 1};
   CHECK(!vkCreateImageView(device, &view, NULL, &out->view));
   return 0;
}

static int
draw_pipeline(PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr, VkDevice device,
              const struct draw_case *c, VkPipelineLayout layout, VkPipeline *pipeline)
{
   DEVICE(vkCreateShaderModule);
   DEVICE(vkDestroyShaderModule);
   DEVICE(vkCreateGraphicsPipelines);
   VkShaderModuleCreateInfo modules[2] = {
      {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(vertex_shader),
       vertex_shader},
      {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(fragment_shader),
       fragment_shader}};
   VkPipelineShaderStageCreateInfo stages[2] = {
      {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT,
       VK_NULL_HANDLE, "main"},
      {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0,
       VK_SHADER_STAGE_FRAGMENT_BIT, VK_NULL_HANDLE, "main"}};
   for (unsigned i = 0; i < 2; ++i)
      CHECK(!vkCreateShaderModule(device, &modules[i], NULL, &stages[i].module));

   const VkFormat formats[4] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM,
                                VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM};
   VkPipelineRenderingCreateInfo rendering = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
   rendering.colorAttachmentCount = c->targets;
   rendering.pColorAttachmentFormats = formats;
   rendering.depthAttachmentFormat = c->depth;
   if (c->depth == VK_FORMAT_D32_SFLOAT_S8_UINT)
      rendering.stencilAttachmentFormat = c->depth;
   VkPipelineVertexInputStateCreateInfo input = {
      VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
   VkPipelineInputAssemblyStateCreateInfo assembly = {
      VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0,
      VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
   VkViewport viewport = {0, 0, SIZE, SIZE, 0, 1};
   VkRect2D scissor = {{0, 0}, {SIZE, SIZE}};
   VkPipelineViewportStateCreateInfo view = {
      VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, &viewport, 1, &scissor};
   VkPipelineRasterizationStateCreateInfo raster = {
      VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
   raster.lineWidth = 1;
   VkPipelineMultisampleStateCreateInfo samples = {
      VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, c->samples};
   VkPipelineDepthStencilStateCreateInfo depth = {
      VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
   depth.depthTestEnable = depth.depthWriteEnable = VK_TRUE;
   depth.depthCompareOp = VK_COMPARE_OP_LESS;
   VkPipelineColorBlendAttachmentState blend[4] = {
      {.colorWriteMask = 15}, {.colorWriteMask = 15}, {.colorWriteMask = 15},
      {.colorWriteMask = 15}};
   VkPipelineColorBlendStateCreateInfo blends = {
      VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
   blends.attachmentCount = c->targets;
   blends.pAttachments = blend;
   VkGraphicsPipelineCreateInfo info = {
      VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rendering, 0, 2, stages, &input,
      &assembly, NULL, &view, &raster, &samples, &depth, &blends, NULL, layout};
   CHECK(!vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, pipeline));
   for (unsigned i = 0; i < 2; ++i)
      vkDestroyShaderModule(device, stages[i].module, NULL);
   return 0;
}

/* Pixels whose center is above and left of the diagonal have the colour of the
 * shader, those below it `clear`; the ones on the diagonal are left out. */
static int
compare_pixels(const char *what, const uint32_t *pixels, uint32_t drawn, uint32_t clear)
{
   uint32_t wrong = 0;
   for (uint32_t y = 0; y < SIZE; ++y)
      for (uint32_t x = 0; x < SIZE; ++x) {
         const uint32_t got = pixels[y * SIZE + x], want = x + y < SIZE - 1 ? drawn : clear;
         if (x + y != SIZE - 1 && got != want && !wrong++)
            printf("%s: pixel %u,%u is 0x%08x, not 0x%08x\n", what, x, y, got, want);
      }
   if (wrong)
      printf("%s: %u of %u pixels are wrong\n", what, wrong, SIZE * SIZE);
   return wrong != 0;
}

/* Every case `rounds` times: clear, one triangle, copy to a buffer, compare. Two
 * of each in one submission, so that a render follows another command, and with
 * "no target" is also the last one. */
static int
draw_test(PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr, VkDevice device, VkQueue queue,
          VkCommandPool pool, VkPipelineLayout layout, unsigned rounds, int executed)
{
   DEVICE(vkCreateBuffer);
   DEVICE(vkDestroyBuffer);
   DEVICE(vkGetBufferMemoryRequirements);
   DEVICE(vkBindBufferMemory);
   DEVICE(vkAllocateMemory);
   DEVICE(vkFreeMemory);
   DEVICE(vkMapMemory);
   DEVICE(vkDestroyImage);
   DEVICE(vkDestroyImageView);
   DEVICE(vkDestroyPipeline);
   DEVICE(vkAllocateCommandBuffers);
   DEVICE(vkFreeCommandBuffers);
   DEVICE(vkBeginCommandBuffer);
   DEVICE(vkEndCommandBuffer);
   DEVICE(vkCmdBindPipeline);
   DEVICE(vkCmdPipelineBarrier);
   DEVICE(vkCmdBeginRendering);
   DEVICE(vkCmdDraw);
   DEVICE(vkCmdEndRendering);
   DEVICE(vkCmdCopyImageToBuffer);
   DEVICE(vkCreateFence);
   DEVICE(vkDestroyFence);
   DEVICE(vkResetFences);
   DEVICE(vkWaitForFences);
   DEVICE(vkQueueSubmit);

   /* room for five images: the targets, then depth */
   VkBufferCreateInfo buffer_info = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
   buffer_info.size = 5 * SIZE * SIZE * 4;
   buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
   VkBuffer buffer;
   CHECK(!vkCreateBuffer(device, &buffer_info, NULL, &buffer));
   VkMemoryRequirements needs;
   vkGetBufferMemoryRequirements(device, buffer, &needs);
   VkMemoryAllocateInfo allocate = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, needs.size, 1};
   VkDeviceMemory memory;
   uint32_t *map;
   CHECK(!vkAllocateMemory(device, &allocate, NULL, &memory));
   CHECK(!vkBindBufferMemory(device, buffer, memory, 0));
   CHECK(!vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, (void **)&map));
   VkFenceCreateInfo fence_info = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
   VkFence fence;
   CHECK(!vkCreateFence(device, &fence_info, NULL, &fence));

   for (unsigned n = 0; n < sizeof(draw_cases) / sizeof(draw_cases[0]); ++n) {
      const struct draw_case *c = &draw_cases[n];
      const int stencil = c->depth == VK_FORMAT_D32_SFLOAT_S8_UINT;
      const VkImageAspectFlags aspects =
         VK_IMAGE_ASPECT_DEPTH_BIT | (stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
      struct draw_image targets[4], resolved = {0}, depth = {0};
      VkPipeline pipeline;
      for (unsigned i = 0; i < c->targets; ++i)
         CHECK(!make_image(vkGetDeviceProcAddr, device, VK_FORMAT_R8G8B8A8_UNORM, c->samples,
                           VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                           VK_IMAGE_ASPECT_COLOR_BIT, &targets[i]));
      if (c->samples > 1)
         CHECK(!make_image(vkGetDeviceProcAddr, device, VK_FORMAT_R8G8B8A8_UNORM, 1,
                           VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                           VK_IMAGE_ASPECT_COLOR_BIT, &resolved));
      if (c->depth)
         CHECK(!make_image(vkGetDeviceProcAddr, device, c->depth, c->samples,
                           VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                              VK_IMAGE_USAGE_TRANSFER_SRC_BIT, aspects, &depth));
      CHECK(!draw_pipeline(vkGetDeviceProcAddr, device, c, layout, &pipeline));

      VkCommandBufferAllocateInfo info = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL,
                                          pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
      VkCommandBuffer commands;
      CHECK(!vkAllocateCommandBuffers(device, &info, &commands));
      VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
      begin.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
      const VkCommandBuffer twice[2] = {commands, commands};
      CHECK(!vkBeginCommandBuffer(commands, &begin));

      VkImageMemoryBarrier images[6];
      unsigned count = 0;
      for (unsigned i = 0; i < c->targets + 2; ++i) {
         const VkImage image = i < c->targets ? targets[i].image
                               : i == c->targets ? resolved.image : depth.image;
         if (image)
            images[count++] = (VkImageMemoryBarrier){
               VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_MEMORY_WRITE_BIT,
               VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED,
               VK_QUEUE_FAMILY_IGNORED, image,
               {i > c->targets ? aspects : VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
      }
      vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                           VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, count, images);

      VkRenderingAttachmentInfo colors[4], zs = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
      for (unsigned i = 0; i < c->targets; ++i) {
         colors[i] = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
         colors[i].imageView = targets[i].view;
         colors[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
         colors[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
         colors[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
         colors[i].clearValue.color.float32[i] = 1.0f; /* another one for each target */
         if (resolved.view) {
            colors[i].resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
            colors[i].resolveImageView = resolved.view;
            colors[i].resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
         }
      }
      zs.imageView = depth.view;
      zs.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
      zs.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
      zs.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
      zs.clearValue.depthStencil.depth = 1.0f;
      VkRenderingInfo rendering = {VK_STRUCTURE_TYPE_RENDERING_INFO};
      rendering.renderArea.extent = (VkExtent2D){SIZE, SIZE};
      rendering.layerCount = 1;
      rendering.colorAttachmentCount = c->targets;
      rendering.pColorAttachments = colors;
      rendering.pDepthAttachment = c->depth ? &zs : NULL;
      rendering.pStencilAttachment = stencil ? &zs : NULL;
      vkCmdBeginRendering(commands, &rendering);
      vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
      vkCmdDraw(commands, 3, 1, 0, 0);
      vkCmdEndRendering(commands);

      VkMemoryBarrier barrier = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL,
                                 VK_ACCESS_MEMORY_WRITE_BIT,
                                 VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_HOST_READ_BIT};
      vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
      VkBufferImageCopy copy = {0};
      copy.imageExtent = (VkExtent3D){SIZE, SIZE, 1};
      copy.imageSubresource =
         (VkImageSubresourceLayers){VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      for (unsigned i = 0; i < c->targets; ++i) {
         copy.bufferOffset = i * SIZE * SIZE * 4;
         vkCmdCopyImageToBuffer(commands, resolved.image ? resolved.image : targets[i].image,
                                VK_IMAGE_LAYOUT_GENERAL, buffer, 1, &copy);
      }
      const int read_depth = c->depth && c->depth != VK_FORMAT_D16_UNORM;
      if (read_depth) {
         copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
         copy.bufferOffset = 4 * SIZE * SIZE * 4;
         vkCmdCopyImageToBuffer(commands, depth.image, VK_IMAGE_LAYOUT_GENERAL, buffer, 1, &copy);
      }
      vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                           0, 1, &barrier, 0, NULL, 0, NULL);
      CHECK(!vkEndCommandBuffer(commands));

      for (unsigned round = 0; round < rounds; ++round) {
         memset(map, 0xa5, (size_t)buffer_info.size);
         VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
         submit.commandBufferCount = 2;
         submit.pCommandBuffers = twice;
         VkResult result = vkQueueSubmit(queue, 1, &submit, fence);
         if (!result)
            result = vkWaitForFences(device, 1, &fence, VK_TRUE, WAIT_NS);
         if (result)
            printf("%s: result %d\n", c->name, result);
         CHECK(!result);
         CHECK(!vkResetFences(device, 1, &fence));
         for (unsigned i = 0; i < c->targets && executed; ++i)
            CHECK(!compare_pixels(c->name, map + i * SIZE * SIZE, 0xff996633, 0xffu << 8 * i));
         if (read_depth && executed)
            CHECK(!compare_pixels("its depth", map + 4 * SIZE * SIZE, 0x3f000000, 0x3f800000));
      }
      printf("draw, %s: %u times, %s\n", c->name, rounds,
             executed ? "every pixel right" : "accepted");

      vkFreeCommandBuffers(device, pool, 1, &commands);
      vkDestroyPipeline(device, pipeline, NULL);
      for (unsigned i = 0; i < c->targets + 2; ++i) {
         const struct draw_image *image = i < c->targets ? &targets[i]
                                          : i == c->targets ? &resolved : &depth;
         vkDestroyImageView(device, image->view, NULL);
         vkDestroyImage(device, image->image, NULL);
         vkFreeMemory(device, image->memory, NULL);
      }
   }
   vkDestroyFence(device, fence, NULL);
   vkDestroyBuffer(device, buffer, NULL);
   vkFreeMemory(device, memory, NULL);
   return 0;
}
