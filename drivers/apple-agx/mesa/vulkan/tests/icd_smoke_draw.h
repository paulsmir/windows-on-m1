/* The draws of icd_smoke.c: small targets, one triangle over half of them, and
 * blits and resolves of several layers. With a GPU every pixel is compared; the
 * stub only judges the commands. */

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

#define SIZE    256 /* pixels of a target, both ways */
#define OUTSIDE 0x44332211u

/* The render area is width x height from the corner, and the depth buffer has
 * exactly that size. */
struct draw_case {
   const char *name;
   unsigned targets, samples;
   VkFormat depth;
   int only_stencil; /* no depth attachment, whatever the image has */
   unsigned width, height;
};

static const struct draw_case draw_cases[] = {
   {"one target", 1, 1, VK_FORMAT_UNDEFINED, 0, SIZE, SIZE},
   {"depth and stencil", 1, 1, VK_FORMAT_D32_SFLOAT_S8_UINT, 0, SIZE, SIZE},
   {"four targets", 4, 1, VK_FORMAT_UNDEFINED, 0, SIZE, SIZE},
   {"four samples and a resolve", 1, 4, VK_FORMAT_D16_UNORM, 0, SIZE, SIZE},
   {"depth only", 0, 1, VK_FORMAT_D32_SFLOAT, 0, SIZE, SIZE},
   {"no target", 0, 1, VK_FORMAT_UNDEFINED, 0, SIZE, SIZE},
   {"stencil only", 0, 1, VK_FORMAT_S8_UINT, 1, SIZE, SIZE},
   {"stencil only, depth in the image", 0, 1, VK_FORMAT_D32_SFLOAT_S8_UINT, 1, SIZE, SIZE},
   {"depth smaller than the target", 1, 1, VK_FORMAT_D32_SFLOAT_S8_UINT, 0, 150, 90},
   {"part of a target", 1, 1, VK_FORMAT_UNDEFINED, 0, 100, 70},
};
#define DRAWS (sizeof(draw_cases) / sizeof(draw_cases[0]))

/* Images of several layers, which the driver has to handle one by one. */
enum layer_case { BLIT_ARRAY, BLIT_3D, RESOLVE_ARRAY, LAYER_CASES };
static const char *const layer_names[] = {
   "blit of three layers", "mirrored blit of three slices", "resolve of three layers"};
/* Then two smaller forms of draw 1: its copy alone, from an image the CPU fills,
 * and its render and copy in a submission of one command buffer. */
enum { COPY_ALONE = DRAWS + LAYER_CASES, SINGLE, CASES };

static int
has_stencil(VkFormat format)
{
   return format == VK_FORMAT_D32_SFLOAT_S8_UINT || format == VK_FORMAT_S8_UINT;
}

struct draw_image {
   VkImage image;
   VkDeviceMemory memory;
   VkImageView view;
};

static int
make_image(PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr, VkDevice device, VkFormat format,
           unsigned samples, VkExtent3D extent, unsigned layers, VkImageUsageFlags usage,
           VkImageAspectFlags aspects, struct draw_image *out)
{
   DEVICE(vkCreateImage);
   DEVICE(vkGetImageMemoryRequirements);
   DEVICE(vkAllocateMemory);
   DEVICE(vkBindImageMemory);
   DEVICE(vkCreateImageView);
   VkImageCreateInfo info = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
   info.imageType = extent.depth > 1 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
   info.format = format;
   info.extent = extent;
   info.mipLevels = 1;
   info.arrayLayers = layers;
   info.samples = samples;
   info.usage = usage;
   CHECK(!vkCreateImage(device, &info, NULL, &out->image));
   VkMemoryRequirements needs;
   vkGetImageMemoryRequirements(device, out->image, &needs);
   VkMemoryAllocateInfo allocate = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, needs.size, 0};
   CHECK(needs.memoryTypeBits & 1);
   CHECK(!vkAllocateMemory(device, &allocate, NULL, &out->memory));
   CHECK(!vkBindImageMemory(device, out->image, out->memory, 0));
   if (!aspects)
      return 0;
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
   if (c->only_stencil)
      rendering.depthAttachmentFormat = VK_FORMAT_UNDEFINED;
   if (has_stencil(c->depth))
      rendering.stencilAttachmentFormat = c->depth;
   VkPipelineVertexInputStateCreateInfo input = {
      VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
   VkPipelineInputAssemblyStateCreateInfo assembly = {
      VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0,
      VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
   VkViewport viewport = {0, 0, (float)c->width, (float)c->height, 0, 1};
   VkRect2D scissor = {{0, 0}, {c->width, c->height}};
   VkPipelineViewportStateCreateInfo view = {
      VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, &viewport, 1, &scissor};
   VkPipelineRasterizationStateCreateInfo raster = {
      VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
   raster.lineWidth = 1;
   VkPipelineMultisampleStateCreateInfo samples = {
      VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, c->samples};
   VkPipelineDepthStencilStateCreateInfo depth = {
      VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
   depth.depthTestEnable = depth.depthWriteEnable = !c->only_stencil;
   depth.depthCompareOp = VK_COMPARE_OP_LESS;
   depth.stencilTestEnable = has_stencil(c->depth);
   depth.front = (VkStencilOpState){VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE,
                                    VK_STENCIL_OP_KEEP, VK_COMPARE_OP_ALWAYS, 0xff, 0xff, 0x5a};
   depth.back = depth.front;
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

/* The value of a pixel of w x h: `drawn` when its center is inside the triangle,
 * else `clear`. On the edge both are right; *either says so. */
static uint32_t
drawn_or_clear(unsigned x, unsigned y, unsigned w, unsigned h, uint32_t drawn, uint32_t clear,
               int *either)
{
   const unsigned at = (2 * x + 1) * h + (2 * y + 1) * w;
   *either = at == 2 * w * h;
   return at < 2 * w * h ? drawn : clear;
}

/* A target: the triangle over its clear colour, and around the render area what
 * was there before. */
static uint32_t
compare_target(const struct draw_case *c, unsigned target, const uint32_t *pixels, int report)
{
   uint32_t wrong = 0;
   for (unsigned y = 0; y < SIZE; ++y)
      for (unsigned x = 0; x < SIZE; ++x) {
         int either = 0;
         const uint32_t want =
            x < c->width && y < c->height
               ? drawn_or_clear(x, y, c->width, c->height, 0xff996633, 0xffu << 8 * target,
                                &either)
               : OUTSIDE;
         if (!either && pixels[y * SIZE + x] != want && !wrong++ && report)
            printf("%s: target %u, pixel %u,%u is 0x%08x, not 0x%08x\n", c->name, target, x, y,
                   pixels[y * SIZE + x], want);
      }
   if (wrong && report)
      printf("%s: target %u, %u of %u pixels are wrong\n", c->name, target, wrong, SIZE * SIZE);
   return wrong;
}

/* The depth buffer as floats, or the stencil buffer as bytes. */
static uint32_t
compare_depth(const struct draw_case *c, int stencil, const void *values, int report)
{
   uint32_t wrong = 0;
   for (unsigned y = 0; y < c->height; ++y)
      for (unsigned x = 0; x < c->width; ++x) {
         const unsigned i = y * c->width + x;
         int either;
         const uint32_t got = stencil ? ((const uint8_t *)values)[i] : ((const uint32_t *)values)[i];
         const uint32_t want =
            drawn_or_clear(x, y, c->width, c->height, stencil ? 0x5a : 0x3f000000,
                           stencil ? 0x11 : 0x3f800000, &either);
         if (!either && got != want && !wrong++ && report)
            printf("%s: %s at %u,%u is 0x%x, not 0x%x\n", c->name, stencil ? "stencil" : "depth",
                   x, y, got, want);
      }
   if (wrong && report)
      printf("%s: %s, %u of %u values are wrong\n", c->name, stencil ? "stencil" : "depth",
             wrong, c->width * c->height);
   return wrong;
}

struct draw_context {
   PFN_vkGetDeviceProcAddr get;
   VkDevice device;
   VkQueue queue;
   VkCommandPool pool;
   VkPipelineLayout layout;
   VkBuffer buffer; /* what the CPU compares; 2 MiB */
   uint32_t *map;
   VkBuffer source; /* 1 MiB with pattern() */
   VkFence fence;
   unsigned rounds;
   int executed, check;
   int single; /* one command buffer in a submission */
};

/* Submits `commands` once, with two of it in the submission unless `single`: a command
 * then follows another one, and with "no target" a render is also the last. 1: failed; 2: only
 * asked, as AGX_VK_SUBMIT=check wants it; 0: done. */
static int
draw_submit(struct draw_context *t, const char *name, VkCommandBuffer commands)
{
   PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr = t->get;
   VkDevice device = t->device;
   DEVICE(vkQueueSubmit);
   DEVICE(vkWaitForFences);
   DEVICE(vkResetFences);
   const VkCommandBuffer twice[2] = {commands, commands};
   VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
   submit.commandBufferCount = t->single ? 1 : 2;
   submit.pCommandBuffers = twice;
   memset(t->map, 0xa5, 2 << 20);
   VkResult result = vkQueueSubmit(t->queue, 1, &submit, t->fence);
   if (t->check) {
      printf("%s: submit %d (must be %d)\n", name, result, VK_ERROR_DEVICE_LOST);
      CHECK(result == VK_ERROR_DEVICE_LOST);
      return 2;
   }
   if (!result)
      result = vkWaitForFences(device, 1, &t->fence, VK_TRUE, WAIT_NS);
   if (result)
      printf("%s: result %d\n", name, result);
   CHECK(!result);
   CHECK(!vkResetFences(device, 1, &t->fence));
   return 0;
}

static VkCommandBuffer
draw_begin(struct draw_context *t, const VkImage *images, const VkImageAspectFlags *aspects,
           unsigned count)
{
   VkCommandBufferAllocateInfo info = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL,
                                       t->pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
   VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
   VkImageMemoryBarrier barriers[8];
   VkCommandBuffer commands;
   begin.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
   if (((PFN_vkAllocateCommandBuffers)t->get(t->device, "vkAllocateCommandBuffers"))(
          t->device, &info, &commands) ||
       ((PFN_vkBeginCommandBuffer)t->get(t->device, "vkBeginCommandBuffer"))(commands, &begin))
      return NULL;
   for (unsigned i = 0; i < count; ++i)
      barriers[i] = (VkImageMemoryBarrier){
         VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_MEMORY_WRITE_BIT,
         VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED,
         VK_QUEUE_FAMILY_IGNORED, images[i],
         {aspects[i], 0, 1, 0, VK_REMAINING_ARRAY_LAYERS}};
   ((PFN_vkCmdPipelineBarrier)t->get(t->device, "vkCmdPipelineBarrier"))(
      commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0,
      NULL, 0, NULL, count, barriers);
   return commands;
}

/* Everything before is visible to everything after, and to the CPU. */
static void
draw_barrier(struct draw_context *t, VkCommandBuffer commands)
{
   VkMemoryBarrier barrier = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT,
                              VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT |
                                 VK_ACCESS_HOST_READ_BIT};
   ((PFN_vkCmdPipelineBarrier)t->get(t->device, "vkCmdPipelineBarrier"))(
      commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
      VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, NULL,
      0, NULL);
}

static int
draw_run(struct draw_context *t, const struct draw_case *c)
{
   PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr = t->get;
   VkDevice device = t->device;
   DEVICE(vkDestroyImage);
   DEVICE(vkDestroyImageView);
   DEVICE(vkFreeMemory);
   DEVICE(vkDestroyPipeline);
   DEVICE(vkFreeCommandBuffers);
   DEVICE(vkEndCommandBuffer);
   DEVICE(vkCmdBindPipeline);
   DEVICE(vkCmdClearColorImage);
   DEVICE(vkCmdBeginRendering);
   DEVICE(vkCmdDraw);
   DEVICE(vkCmdEndRendering);
   DEVICE(vkCmdCopyImageToBuffer);

   const int stencil = has_stencil(c->depth);
   const int depth_plane = c->depth && c->depth != VK_FORMAT_S8_UINT;
   const VkImageAspectFlags aspects = (depth_plane ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) |
                                      (stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
   const VkImageUsageFlags usage =
      VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
   const VkExtent3D size = {SIZE, SIZE, 1};
   const VkExtent3D depth_size = {c->width, c->height, 1};
   /* the targets, then the resolved one, then depth */
   struct draw_image images[6] = {0}, *resolved = NULL, *depth = NULL;
   VkImage names[6];
   VkImageAspectFlags parts[6];
   unsigned count = 0;
   for (; count < c->targets; ++count)
      CHECK(!make_image(t->get, device, VK_FORMAT_R8G8B8A8_UNORM, c->samples, size, 1,
                        usage | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT,
                        &images[count]));
   if (c->samples > 1) {
      resolved = &images[count++];
      CHECK(!make_image(t->get, device, VK_FORMAT_R8G8B8A8_UNORM, 1, size, 1,
                        usage | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT,
                        resolved));
   }
   for (unsigned i = 0; i < count; ++i)
      parts[i] = VK_IMAGE_ASPECT_COLOR_BIT;
   if (c->depth) {
      depth = &images[count];
      parts[count++] = aspects;
      CHECK(!make_image(t->get, device, c->depth, c->samples, depth_size, 1,
                        usage | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, aspects, depth));
   }
   for (unsigned i = 0; i < count; ++i)
      names[i] = images[i].image;
   VkPipeline pipeline;
   CHECK(!draw_pipeline(t->get, device, c, t->layout, &pipeline));
   VkCommandBuffer commands = draw_begin(t, names, parts, count);
   CHECK(commands);

   /* With check, the first command has to be the render: nothing after it is asked. */
   const int part = c->width < SIZE || c->height < SIZE;
   for (unsigned i = 0; i < c->targets && part && !t->check; ++i) {
      const VkClearColorValue before = {{0x11 / 255.0f, 0x22 / 255.0f, 0x33 / 255.0f,
                                         0x44 / 255.0f}};
      const VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      vkCmdClearColorImage(commands, images[i].image, VK_IMAGE_LAYOUT_GENERAL, &before, 1,
                           &range);
   }
   draw_barrier(t, commands);

   VkRenderingAttachmentInfo colors[4], zs = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
   for (unsigned i = 0; i < c->targets; ++i) {
      colors[i] = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
      colors[i].imageView = images[i].view;
      colors[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
      colors[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
      colors[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
      colors[i].clearValue.color.float32[i] = 1.0f; /* another one for each target */
      if (resolved) {
         colors[i].resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
         colors[i].resolveImageView = resolved->view;
         colors[i].resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
      }
   }
   zs.imageView = depth ? depth->view : VK_NULL_HANDLE;
   zs.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
   zs.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
   zs.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
   zs.clearValue.depthStencil = (VkClearDepthStencilValue){1.0f, 0x11};
   VkRenderingInfo rendering = {VK_STRUCTURE_TYPE_RENDERING_INFO};
   rendering.renderArea.extent = (VkExtent2D){c->width, c->height};
   rendering.layerCount = 1;
   rendering.colorAttachmentCount = c->targets;
   rendering.pColorAttachments = colors;
   rendering.pDepthAttachment = depth_plane && !c->only_stencil ? &zs : NULL;
   rendering.pStencilAttachment = stencil ? &zs : NULL;
   vkCmdBeginRendering(commands, &rendering);
   vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
   vkCmdDraw(commands, 3, 1, 0, 0);
   vkCmdEndRendering(commands);
   draw_barrier(t, commands);

   const unsigned step = SIZE * SIZE; /* words between two results */
   VkBufferImageCopy copy = {0};
   copy.imageExtent = size;
   copy.imageSubresource = (VkImageSubresourceLayers){VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
   for (unsigned i = 0; i < c->targets; ++i) {
      copy.bufferOffset = i * step * 4;
      vkCmdCopyImageToBuffer(commands, resolved ? resolved->image : images[i].image,
                             VK_IMAGE_LAYOUT_GENERAL, t->buffer, 1, &copy);
   }
   copy.imageExtent = (VkExtent3D){c->width, c->height, 1};
   const int read_depth = c->samples == 1 && depth_plane && !c->only_stencil;
   const int read_stencil = c->samples == 1 && stencil;
   if (read_depth) {
      copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
      copy.bufferOffset = 4 * step * 4;
      vkCmdCopyImageToBuffer(commands, depth->image, VK_IMAGE_LAYOUT_GENERAL, t->buffer, 1, &copy);
   }
   if (read_stencil) {
      copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
      copy.bufferOffset = 5 * step * 4;
      vkCmdCopyImageToBuffer(commands, depth->image, VK_IMAGE_LAYOUT_GENERAL, t->buffer, 1, &copy);
   }
   draw_barrier(t, commands);
   CHECK(!vkEndCommandBuffer(commands));

   int state = 0;
   for (unsigned round = 0; round < t->rounds && !state; ++round) {
      state = draw_submit(t, c->name, commands);
      if (state == 1)
         return 1;
      if (state)
         break;
      /* The stub writes nothing, and that has to be found as wrong. */
      for (unsigned i = 0; i < c->targets; ++i)
         CHECK((compare_target(c, i, t->map + i * step, t->executed) == 0) == t->executed);
      if (read_depth)
         CHECK((compare_depth(c, 0, t->map + 4 * step, t->executed) == 0) == t->executed);
      if (read_stencil)
         CHECK((compare_depth(c, 1, t->map + 5 * step, t->executed) == 0) == t->executed);
   }

   vkFreeCommandBuffers(device, t->pool, 1, &commands);
   vkDestroyPipeline(device, pipeline, NULL);
   for (unsigned i = 0; i < count; ++i) {
      vkDestroyImageView(device, images[i].view, NULL);
      vkDestroyImage(device, images[i].image, NULL);
      vkFreeMemory(device, images[i].memory, NULL);
   }
   return state;
}

#define LAYER 128 /* pixels, both ways, of the images with layers */

static uint32_t
pattern(unsigned layer, unsigned x, unsigned y)
{
   return 0x80000000u | layer << 24 | y << 12 | x;
}

/* Source and destination have four layers or slices, and three are written: the
 * array blit brings layers 0..2 to 1..3, the 3D blit slices 0..2 mirrored to
 * 1..3, the resolve layers 1..3 to 0..2. The other one keeps OUTSIDE. */
static int
layer_run(struct draw_context *t, enum layer_case which)
{
   PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr = t->get;
   VkDevice device = t->device;
   DEVICE(vkDestroyImage);
   DEVICE(vkFreeMemory);
   DEVICE(vkFreeCommandBuffers);
   DEVICE(vkEndCommandBuffer);
   DEVICE(vkCmdClearColorImage);
   DEVICE(vkCmdCopyBufferToImage);
   DEVICE(vkCmdCopyImageToBuffer);
   DEVICE(vkCmdBlitImage);
   DEVICE(vkCmdResolveImage);

   const VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
   const VkExtent3D size = {LAYER, LAYER, which == BLIT_3D ? 4 : 1};
   const unsigned layers = which == BLIT_3D ? 1 : 4;
   const VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                   VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
   struct draw_image from = {0}, to = {0};
   CHECK(!make_image(t->get, device, format, which == RESOLVE_ARRAY ? 4 : 1, size, layers, usage,
                     0, &from));
   CHECK(!make_image(t->get, device, format, 1, size, layers, usage, 0, &to));
   const VkImage names[2] = {from.image, to.image};
   const VkImageAspectFlags parts[2] = {VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_ASPECT_COLOR_BIT};
   VkCommandBuffer commands = draw_begin(t, names, parts, 2);
   CHECK(commands);

   const VkImageLayout general = VK_IMAGE_LAYOUT_GENERAL;
   VkBufferImageCopy all = {0};
   all.imageSubresource = (VkImageSubresourceLayers){VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, layers};
   all.imageExtent = size;
   if (!t->check) { /* else the first command has to be a render */
      const VkClearColorValue before = {{0x11 / 255.0f, 0x22 / 255.0f, 0x33 / 255.0f,
                                         0x44 / 255.0f}};
      const VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers};
      vkCmdClearColorImage(commands, to.image, general, &before, 1, &range);
      if (which == RESOLVE_ARRAY) {
         for (unsigned i = 0; i < 4; ++i) { /* red is the layer */
            const VkClearColorValue color = {{i / 255.0f, 0, 0, 1}};
            const VkImageSubresourceRange one = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, i, 1};
            vkCmdClearColorImage(commands, from.image, general, &color, 1, &one);
         }
      } else {
         vkCmdCopyBufferToImage(commands, t->source, from.image, general, 1, &all);
      }
   }
   draw_barrier(t, commands);
   const VkImageSubresourceLayers low = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 3};
   const VkImageSubresourceLayers high = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 3};
   if (which == BLIT_ARRAY) {
      const VkImageBlit blit = {low, {{0, 0, 0}, {LAYER, LAYER, 1}},
                                high, {{0, 0, 0}, {LAYER, LAYER, 1}}};
      vkCmdBlitImage(commands, from.image, general, to.image, general, 1, &blit,
                     VK_FILTER_NEAREST);
   } else if (which == BLIT_3D) {
      const VkImageBlit blit = {all.imageSubresource, {{0, 0, 3}, {LAYER, LAYER, 0}},
                                all.imageSubresource, {{0, 0, 1}, {LAYER, LAYER, 4}}};
      vkCmdBlitImage(commands, from.image, general, to.image, general, 1, &blit,
                     VK_FILTER_NEAREST);
   } else {
      const VkImageResolve resolve = {high, {0, 0, 0}, low, {0, 0, 0}, size};
      vkCmdResolveImage(commands, from.image, general, to.image, general, 1, &resolve);
   }
   draw_barrier(t, commands);
   vkCmdCopyImageToBuffer(commands, to.image, general, t->buffer, 1, &all);
   draw_barrier(t, commands);
   CHECK(!vkEndCommandBuffer(commands));

   int state = 0;
   for (unsigned round = 0; round < t->rounds && !state; ++round) {
      state = draw_submit(t, layer_names[which], commands);
      if (state == 1)
         return 1;
      if (state)
         break;
      unsigned wrong = 0;
      for (unsigned i = 0; i < 4 * LAYER * LAYER; ++i) {
         const unsigned l = i / (LAYER * LAYER), x = i % LAYER, y = i / LAYER % LAYER;
         const uint32_t want = l == (which == RESOLVE_ARRAY ? 3 : 0) ? OUTSIDE
                               : which == RESOLVE_ARRAY              ? 0xff000001 + l
                               : which == BLIT_3D                    ? pattern(3 - l, x, y)
                                                                     : pattern(l - 1, x, y);
         if (t->map[i] != want && !wrong++ && t->executed)
            printf("%s: layer %u, pixel %u,%u is 0x%08x, not 0x%08x\n", layer_names[which], l, x,
                   y, t->map[i], want);
      }
      if (wrong && t->executed)
         printf("%s: %u pixels are wrong\n", layer_names[which], wrong);
      CHECK((wrong == 0) == t->executed);
   }
   vkFreeCommandBuffers(device, t->pool, 1, &commands);
   vkDestroyImage(device, from.image, NULL);
   vkFreeMemory(device, from.memory, NULL);
   vkDestroyImage(device, to.image, NULL);
   vkFreeMemory(device, to.memory, NULL);
   return state;
}

/* One image-to-buffer copy and nothing else: no render, no clear, no second command
 * buffer. The image is linear, in memory the CPU sees and fills. */
static int
copy_run(struct draw_context *t, const char *name)
{
   PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr = t->get;
   VkDevice device = t->device;
   DEVICE(vkCreateImage);
   DEVICE(vkDestroyImage);
   DEVICE(vkGetImageMemoryRequirements);
   DEVICE(vkGetImageSubresourceLayout);
   DEVICE(vkAllocateMemory);
   DEVICE(vkFreeMemory);
   DEVICE(vkBindImageMemory);
   DEVICE(vkMapMemory);
   DEVICE(vkAllocateCommandBuffers);
   DEVICE(vkFreeCommandBuffers);
   DEVICE(vkBeginCommandBuffer);
   DEVICE(vkEndCommandBuffer);
   DEVICE(vkCmdPipelineBarrier);
   DEVICE(vkCmdCopyImageToBuffer);

   VkImageCreateInfo info = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
   info.imageType = VK_IMAGE_TYPE_2D;
   info.format = VK_FORMAT_R8G8B8A8_UNORM;
   info.extent = (VkExtent3D){SIZE, SIZE, 1};
   info.mipLevels = info.arrayLayers = 1;
   info.samples = VK_SAMPLE_COUNT_1_BIT;
   info.tiling = VK_IMAGE_TILING_LINEAR;
   info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
   info.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
   VkImage image;
   VkDeviceMemory memory;
   uint8_t *map;
   CHECK(!vkCreateImage(device, &info, NULL, &image));
   VkMemoryRequirements needs;
   vkGetImageMemoryRequirements(device, image, &needs);
   CHECK(needs.memoryTypeBits & 2);
   VkMemoryAllocateInfo allocate = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, needs.size, 1};
   CHECK(!vkAllocateMemory(device, &allocate, NULL, &memory));
   CHECK(!vkBindImageMemory(device, image, memory, 0));
   CHECK(!vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, (void **)&map));
   const VkImageSubresource part = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
   VkSubresourceLayout at;
   vkGetImageSubresourceLayout(device, image, &part, &at);
   CHECK(at.rowPitch >= 4 * SIZE && at.offset + at.rowPitch * SIZE <= needs.size);
   memset(map, 0x3c, needs.size);
   for (unsigned y = 0; y < SIZE; ++y)
      for (unsigned x = 0; x < SIZE; ++x)
         ((uint32_t *)(map + at.offset + y * at.rowPitch))[x] = pattern(1, x, y);

   VkCommandBufferAllocateInfo buffer_info = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                              NULL, t->pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
   VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
   VkCommandBuffer commands;
   CHECK(!vkAllocateCommandBuffers(device, &buffer_info, &commands));
   CHECK(!vkBeginCommandBuffer(commands, &begin));
   const VkImageMemoryBarrier filled = {
      VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_HOST_WRITE_BIT,
      VK_ACCESS_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_PREINITIALIZED, VK_IMAGE_LAYOUT_GENERAL,
      VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, image,
      {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
   vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                        0, NULL, 0, NULL, 1, &filled);
   VkBufferImageCopy copy = {0};
   copy.imageSubresource = (VkImageSubresourceLayers){VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
   copy.imageExtent = info.extent;
   vkCmdCopyImageToBuffer(commands, image, VK_IMAGE_LAYOUT_GENERAL, t->buffer, 1, &copy);
   draw_barrier(t, commands);
   CHECK(!vkEndCommandBuffer(commands));

   int state = 0;
   for (unsigned round = 0; round < t->rounds && !state; ++round) {
      state = draw_submit(t, name, commands);
      if (state == 1)
         return 1;
      if (state)
         break;
      /* behind the copy the buffer keeps what draw_submit put there */
      unsigned wrong = 0;
      for (unsigned i = 0; i < 2 * SIZE * SIZE; ++i) {
         const uint32_t want =
            i < SIZE * SIZE ? pattern(1, i % SIZE, i / SIZE) : 0xa5a5a5a5u;
         if (t->map[i] != want && !wrong++ && t->executed)
            printf("%s: word %u is 0x%08x, not 0x%08x\n", name, i, t->map[i], want);
      }
      if (wrong && t->executed)
         printf("%s: %u words are wrong\n", name, wrong);
      CHECK((wrong == 0) == t->executed);
   }
   vkFreeCommandBuffers(device, t->pool, 1, &commands);
   vkDestroyImage(device, image, NULL);
   vkFreeMemory(device, memory, NULL);
   return state;
}

/* Case `only`, counted from 1, or all with 0. */
static int
draw_test(PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr, VkDevice device, VkQueue queue,
          VkCommandPool pool, VkPipelineLayout layout, unsigned rounds, unsigned only,
          int executed, int check)
{
   DEVICE(vkCreateBuffer);
   DEVICE(vkDestroyBuffer);
   DEVICE(vkGetBufferMemoryRequirements);
   DEVICE(vkBindBufferMemory);
   DEVICE(vkAllocateMemory);
   DEVICE(vkFreeMemory);
   DEVICE(vkMapMemory);
   DEVICE(vkCreateFence);
   DEVICE(vkDestroyFence);
   struct draw_context t = {vkGetDeviceProcAddr, device, queue, pool, layout};
   t.rounds = rounds;
   t.executed = executed;
   t.check = check;
   CHECK(only <= CASES);

   VkBuffer buffers[2];
   VkDeviceMemory memory[2];
   uint32_t *maps[2];
   for (unsigned i = 0; i < 2; ++i) {
      VkBufferCreateInfo info = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
      info.size = i ? 1 << 20 : 2 << 20;
      info.usage = i ? VK_BUFFER_USAGE_TRANSFER_SRC_BIT : VK_BUFFER_USAGE_TRANSFER_DST_BIT;
      CHECK(!vkCreateBuffer(device, &info, NULL, &buffers[i]));
      VkMemoryRequirements needs;
      vkGetBufferMemoryRequirements(device, buffers[i], &needs);
      VkMemoryAllocateInfo allocate = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, needs.size,
                                       1};
      CHECK(!vkAllocateMemory(device, &allocate, NULL, &memory[i]));
      CHECK(!vkBindBufferMemory(device, buffers[i], memory[i], 0));
      CHECK(!vkMapMemory(device, memory[i], 0, VK_WHOLE_SIZE, 0, (void **)&maps[i]));
   }
   t.buffer = buffers[0];
   t.map = maps[0];
   t.source = buffers[1];
   for (unsigned i = 0; i < 4 * LAYER * LAYER; ++i)
      maps[1][i] = pattern(i / (LAYER * LAYER), i % LAYER, i / LAYER % LAYER);
   VkFenceCreateInfo fence_info = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
   CHECK(!vkCreateFence(device, &fence_info, NULL, &t.fence));

   for (unsigned n = 0; n < CASES; ++n) {
      if (only && n + 1 != only)
         continue;
      const char *name = n < DRAWS        ? draw_cases[n].name
                         : n < COPY_ALONE  ? layer_names[n - DRAWS]
                         : n == COPY_ALONE ? "copy alone"
                                           : "one target, one command buffer";
      t.single = n >= COPY_ALONE;
      const int state = n < DRAWS        ? draw_run(&t, &draw_cases[n])
                        : n < COPY_ALONE  ? layer_run(&t, (enum layer_case)(n - DRAWS))
                        : n == COPY_ALONE ? copy_run(&t, name)
                                          : draw_run(&t, &draw_cases[0]);
      CHECK(state != 1);
      if (state == 2)
         break; /* the device is lost */
      printf("draw %u, %s: %u times, %s\n", n + 1, name, rounds,
             executed ? "every pixel right" : "accepted");
   }
   vkDestroyFence(device, t.fence, NULL);
   for (unsigned i = 0; i < 2; ++i) {
      vkDestroyBuffer(device, buffers[i], NULL);
      vkFreeMemory(device, memory[i], NULL);
   }
   return 0;
}
