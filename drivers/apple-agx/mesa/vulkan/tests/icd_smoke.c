/* Loads the driver DLL the way the Vulkan loader does and walks the first
 * calls, with no loader, SDK import library or GPU.
 *
 *   icd_smoke.exe DRIVER.dll [stub|wddm [check [DRAW]|compute JOBS|
 *                                        render ROUNDS [DRAW]]]
 *
 * The second argument is the value of AGX_VK_DEVICE. Without it the driver must
 * return an empty list. With it the one device is created, memory is mapped, a
 * compute pipeline is compiled and host fences and timelines are checked.
 *
 * The third is the value of AGX_VK_SUBMIT. Without it, and with check, a submit
 * must fail; whoever runs check looks for the last message of the layer, because
 * -4 has many causes. With compute the GPU runs one dispatch that writes one word; with
 * JOBS above 1 fills, copies and timestamps follow, JOBS rounds of them. Every
 * byte of every buffer is compared. The stub runs nothing, so there only the
 * calls are checked. With render every draw of icd_smoke_draw.h runs ROUNDS
 * times instead, or only number DRAW; check DRAW asks about the first command of
 * that one. Exit code 0 = all passed. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <vulkan/vulkan_core.h>
#include <vulkan/vk_icd.h>

#define CHECK(condition)                                                       \
   do {                                                                        \
      if (!(condition)) {                                                      \
         printf("FAIL line %d: %s\n", __LINE__, #condition);                   \
         return 1;                                                             \
      }                                                                        \
   } while (0)
#define INSTANCE(name) PFN_##name name = (PFN_##name)gipa(instance, #name); CHECK(name)
#define DEVICE(name) PFN_##name name = (PFN_##name)vkGetDeviceProcAddr(device, #name); CHECK(name)

/* GLSL: layout(local_size_x=1) in; layout(set=0,binding=0) buffer B { uint v; };
 *       void main() { v = 0x12345678u; } */
static const uint32_t shader[] = {
   0x07230203, 0x00010000, 0, 16, 0,
   0x00020011, 1,                                  /* Capability Shader */
   0x0003000e, 0, 1,                               /* Logical GLSL450 */
   0x0005000f, 5, 1, 0x6e69616d, 0,                /* EntryPoint "main" */
   0x00060010, 1, 17, 1, 1, 1,                     /* LocalSize 1 1 1 */
   0x00050048, 6, 0, 35, 0,                        /* member 0 Offset 0 */
   0x00030047, 6, 3,                               /* BufferBlock */
   0x00040047, 8, 34, 0,                           /* DescriptorSet 0 */
   0x00040047, 8, 33, 0,                           /* Binding 0 */
   0x00020013, 2,                                  /* void */
   0x00030021, 3, 2,                               /* void() */
   0x00040015, 5, 32, 0,                           /* uint */
   0x0003001e, 6, 5,                               /* struct */
   0x00040020, 7, 2, 6,                            /* ptr Uniform struct */
   0x0004003b, 7, 8, 2,                            /* variable */
   0x0004002b, 5, 9, 0,                            /* 0 */
   0x0004002b, 5, 10, 0x12345678,
   0x00040020, 11, 2, 5,                           /* ptr Uniform uint */
   0x00050036, 2, 1, 0, 3,                         /* function */
   0x000200f8, 4,
   0x00050041, 11, 12, 8, 9,                       /* access chain */
   0x0003003e, 12, 10,                             /* store */
   0x000100fd, 0x00010038,
};

#define PATTERN(i) (0xa5000000u + (uint32_t)(i))
#define WAIT_NS    30000000000ull /* above the 2 s after which Windows resets */

struct memory_buffer {
   VkBuffer buffer;
   VkDeviceMemory memory;
   uint32_t *map;
   uint32_t words;
};

/* The words outside [first, first + count) still have the pattern, the ones
 * inside have `value`, or source[i] when there is a source. */
static int
compare(const char *what, const struct memory_buffer *b, uint32_t first, uint32_t count,
        uint32_t value, const uint32_t *source)
{
   uint32_t wrong = 0;
   for (uint32_t i = 0; i < b->words; ++i) {
      const uint32_t want =
         i - first >= count ? PATTERN(i) : source ? source[i - first] : value;
      if (b->map[i] != want && !wrong++)
         printf("%s: word %u is 0x%08x, not 0x%08x\n", what, i, b->map[i], want);
   }
   if (wrong)
      printf("%s: %u of %u words are wrong\n", what, wrong, b->words);
   return wrong != 0;
}

static int
compute_test(PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr, VkDevice device, VkQueue queue,
             VkCommandPool pool, VkDescriptorSetLayout set_layout, VkPipelineLayout layout,
             VkPipeline pipeline, unsigned jobs, int executed)
{
   DEVICE(vkCreateBuffer);
   DEVICE(vkDestroyBuffer);
   DEVICE(vkGetBufferMemoryRequirements);
   DEVICE(vkBindBufferMemory);
   DEVICE(vkAllocateMemory);
   DEVICE(vkFreeMemory);
   DEVICE(vkMapMemory);
   DEVICE(vkCreateDescriptorPool);
   DEVICE(vkDestroyDescriptorPool);
   DEVICE(vkAllocateDescriptorSets);
   DEVICE(vkUpdateDescriptorSets);
   DEVICE(vkAllocateCommandBuffers);
   DEVICE(vkBeginCommandBuffer);
   DEVICE(vkEndCommandBuffer);
   DEVICE(vkCmdBindPipeline);
   DEVICE(vkCmdBindDescriptorSets);
   DEVICE(vkCmdDispatch);
   DEVICE(vkCmdPipelineBarrier);
   DEVICE(vkCmdFillBuffer);
   DEVICE(vkCmdCopyBuffer);
   DEVICE(vkCmdWriteTimestamp);
   DEVICE(vkCreateQueryPool);
   DEVICE(vkDestroyQueryPool);
   DEVICE(vkResetQueryPool);
   DEVICE(vkGetQueryPoolResults);
   DEVICE(vkCreateFence);
   DEVICE(vkDestroyFence);
   DEVICE(vkResetFences);
   DEVICE(vkWaitForFences);
   DEVICE(vkQueueSubmit);

   /* 0 and 1: 64 KiB in each memory type; 2: 16 MiB */
   struct memory_buffer buffers[3];
   for (unsigned i = 0; i < 3; ++i) {
      struct memory_buffer *b = &buffers[i];
      b->words = i == 2 ? 4u << 20 : 16384;
      VkBufferCreateInfo info = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
      info.size = b->words * 4ull;
      info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                   VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
      CHECK(!vkCreateBuffer(device, &info, NULL, &b->buffer));
      VkMemoryRequirements needs;
      vkGetBufferMemoryRequirements(device, b->buffer, &needs);
      CHECK((needs.memoryTypeBits & 3) == 3);
      VkMemoryAllocateInfo allocate = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL,
                                       needs.size, i % 2};
      CHECK(!vkAllocateMemory(device, &allocate, NULL, &b->memory));
      CHECK(!vkBindBufferMemory(device, b->buffer, b->memory, 0));
      CHECK(!vkMapMemory(device, b->memory, 0, VK_WHOLE_SIZE, 0, (void **)&b->map));
      for (uint32_t w = 0; w < b->words; ++w)
         b->map[w] = PATTERN(w);
   }

   VkDescriptorPoolSize pool_size = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2};
   VkDescriptorPoolCreateInfo set_pool_info = {
      VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 2, 1, &pool_size};
   VkDescriptorPool set_pool;
   CHECK(!vkCreateDescriptorPool(device, &set_pool_info, NULL, &set_pool));
   VkDescriptorSet sets[2];
   for (unsigned i = 0; i < 2; ++i) {
      VkDescriptorSetAllocateInfo info = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                          NULL, set_pool, 1, &set_layout};
      CHECK(!vkAllocateDescriptorSets(device, &info, &sets[i]));
      /* the shader writes word 64 */
      VkDescriptorBufferInfo range = {buffers[i].buffer, 256, 256};
      VkWriteDescriptorSet write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, sets[i], 0, 0,
                                    1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &range};
      vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
   }

   VkFenceCreateInfo fence_info = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
   VkFence fence;
   CHECK(!vkCreateFence(device, &fence_info, NULL, &fence));
   VkQueryPoolCreateInfo query_info = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0,
                                       VK_QUERY_TYPE_TIMESTAMP, 1};
   VkQueryPool queries;
   CHECK(!vkCreateQueryPool(device, &query_info, NULL, &queries));

   VkCommandBuffer commands[4]; /* two dispatches, a fill, a copy */
   VkCommandBufferAllocateInfo buffer_info = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                              NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 4};
   CHECK(!vkAllocateCommandBuffers(device, &buffer_info, commands));
   VkMemoryBarrier barrier = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL,
                              VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                              VK_ACCESS_HOST_READ_BIT};
   for (unsigned i = 0; i < 4; ++i) {
      VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
      begin.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
      CHECK(!vkBeginCommandBuffer(commands[i], &begin));
      if (i < 2) {
         vkCmdBindPipeline(commands[i], VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
         vkCmdBindDescriptorSets(commands[i], VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1,
                                 &sets[i], 0, NULL);
         vkCmdDispatch(commands[i], 1, 1, 1);
      } else if (i == 2) {
         vkCmdFillBuffer(commands[i], buffers[0].buffer, 1024, 4, 0x11111111);
         vkCmdFillBuffer(commands[i], buffers[1].buffer, 0, VK_WHOLE_SIZE, 0x22222222);
         vkCmdFillBuffer(commands[i], buffers[2].buffer, 0, 12u << 20, 0x33333333);
         vkCmdWriteTimestamp(commands[i], VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, 0);
      } else {
         VkBufferCopy region = {1024, 65536, 32768};
         vkCmdCopyBuffer(commands[i], buffers[0].buffer, buffers[2].buffer, 1, &region);
      }
      vkCmdPipelineBarrier(commands[i],
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
      CHECK(!vkEndCommandBuffer(commands[i]));
   }

#define SUBMIT(index)                                                          \
   do {                                                                        \
      VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO};                   \
      submit.commandBufferCount = 1;                                           \
      submit.pCommandBuffers = &commands[index];                               \
      VkResult result = vkQueueSubmit(queue, 1, &submit, fence);               \
      if (!result)                                                             \
         result = vkWaitForFences(device, 1, &fence, VK_TRUE, WAIT_NS);        \
      if (result)                                                              \
         printf("job %d: result %d\n", index, result);                         \
      CHECK(!result);                                                          \
      CHECK(!vkResetFences(device, 1, &fence));                                \
   } while (0)

   LARGE_INTEGER start, end, frequency;
   QueryPerformanceFrequency(&frequency);
   QueryPerformanceCounter(&start);
   SUBMIT(0);
   QueryPerformanceCounter(&end);
   printf("first job: finished after %lld us\n",
          (end.QuadPart - start.QuadPart) * 1000000 / frequency.QuadPart);
   if (executed) {
      CHECK(!compare("one dispatch", &buffers[0], 64, 1, 0x12345678, NULL));
      CHECK(!compare("untouched", &buffers[1], 0, 0, 0, NULL));
      CHECK(!compare("untouched", &buffers[2], 0, 0, 0, NULL));
      printf("first job: one word written, all others kept\n");
   }

   uint64_t last = 0;
   QueryPerformanceCounter(&start);
   for (unsigned job = 1; job < jobs; ++job) {
      for (unsigned i = 0; i < 3; ++i)
         for (uint32_t w = 0; w < buffers[i].words; ++w)
            buffers[i].map[w] = PATTERN(w);
      SUBMIT(1);
      if (executed)
         CHECK(!compare("dispatch", &buffers[1], 64, 1, 0x12345678, NULL));
      vkResetQueryPool(device, queries, 0, 1);
      SUBMIT(2);
      uint64_t time = 0;
      if (executed) {
         CHECK(!compare("fill of 4 bytes", &buffers[0], 256, 1, 0x11111111, NULL));
         CHECK(!compare("fill of 64 KiB", &buffers[1], 0, 16384, 0x22222222, NULL));
         CHECK(!compare("fill of 12 MiB", &buffers[2], 0, 3u << 20, 0x33333333, NULL));
         const VkResult result = vkGetQueryPoolResults(device, queries, 0, 1, sizeof(time),
                                                       &time, sizeof(time),
                                                       VK_QUERY_RESULT_64_BIT);
         if (result || time <= last)
            printf("timestamp: result %d, %llu after %llu\n", result, time, last);
         CHECK(!result && time > last);
         last = time;
      }
      for (uint32_t w = 0; w < buffers[2].words; ++w)
         buffers[2].map[w] = PATTERN(w);
      SUBMIT(3);
      if (executed)
         CHECK(!compare("copy of 32 KiB", &buffers[2], 16384, 8192, 0, buffers[0].map + 256));
   }
   /* and without a wait between them: more than the driver has slots */
   for (unsigned job = 1; job < jobs * 8 && jobs > 1; ++job) {
      VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
      submit.commandBufferCount = 1;
      submit.pCommandBuffers = &commands[job % 2];
      CHECK(!vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
   }
   if (jobs > 1) {
      buffers[0].map[64] = 0;
      SUBMIT(0);
      CHECK(!executed || buffers[0].map[64] == 0x12345678);
      QueryPerformanceCounter(&end);
      printf("%u rounds: ok, %lld ms\n", jobs - 1,
             (end.QuadPart - start.QuadPart) * 1000 / frequency.QuadPart);
   }

   vkDestroyQueryPool(device, queries, NULL);
   vkDestroyFence(device, fence, NULL);
   vkDestroyDescriptorPool(device, set_pool, NULL);
   for (unsigned i = 0; i < 3; ++i) {
      vkDestroyBuffer(device, buffers[i].buffer, NULL);
      vkFreeMemory(device, buffers[i].memory, NULL);
   }
   return 0;
}

#include "icd_smoke_draw.h"

static int
device_test(PFN_vk_icdGetInstanceProcAddr gipa, VkInstance instance,
            VkPhysicalDevice physical, unsigned jobs, int draws, unsigned draw,
            int check, int executed)
{
   INSTANCE(vkGetPhysicalDeviceProperties2);
   INSTANCE(vkGetPhysicalDeviceQueueFamilyProperties);
   INSTANCE(vkEnumerateDeviceExtensionProperties);
   INSTANCE(vkCreateDevice);
   INSTANCE(vkGetDeviceProcAddr);

   VkPhysicalDeviceDriverProperties driver = {
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
   VkPhysicalDeviceProperties2 properties = {
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &driver};
   vkGetPhysicalDeviceProperties2(physical, &properties);
   printf("device: %s, api %u.%u, driver %s, conformance %u.%u\n",
          properties.properties.deviceName,
          VK_API_VERSION_MAJOR(properties.properties.apiVersion),
          VK_API_VERSION_MINOR(properties.properties.apiVersion),
          driver.driverName, driver.conformanceVersion.major,
          driver.conformanceVersion.minor);
   CHECK(driver.conformanceVersion.major == 0);
   /* what the kernel driver can do, although Vulkan asks for more */
   CHECK(properties.properties.limits.maxFramebufferLayers == 1);

   uint32_t count = 0;
   CHECK(!vkEnumerateDeviceExtensionProperties(physical, NULL, &count, NULL));
   VkExtensionProperties *extensions = calloc(count, sizeof(*extensions));
   CHECK(!vkEnumerateDeviceExtensionProperties(physical, NULL, &count, extensions));
   printf("device extensions: %u\n", count);
   for (uint32_t i = 0; i < count; ++i) {
      CHECK(!strstr(extensions[i].extensionName, "_fd"));
      CHECK(!strstr(extensions[i].extensionName, "drm"));
      CHECK(!strstr(extensions[i].extensionName, "dma_buf"));
   }
   free(extensions);

   count = 1;
   VkQueueFamilyProperties family;
   vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, &family);
   CHECK(count == 1 && (family.queueFlags & VK_QUEUE_GRAPHICS_BIT));

   float priority = 1.0f;
   VkDeviceQueueCreateInfo queue_info = {
      VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &priority};
   VkPhysicalDeviceVulkan13Features features13 = {
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
   features13.dynamicRendering = VK_TRUE;
   VkPhysicalDeviceVulkan12Features features = {
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &features13};
   features.timelineSemaphore = VK_TRUE;
   features.hostQueryReset = VK_TRUE;
   VkDeviceCreateInfo device_info = {
      VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &features, 0, 1, &queue_info};
   VkDevice device;
   VkResult result = vkCreateDevice(physical, &device_info, NULL, &device);
   printf("vkCreateDevice: %d\n", result);
   CHECK(!result);

   /* One GPU address space per process: a second device is refused. */
   VkDevice second = VK_NULL_HANDLE;
   result = vkCreateDevice(physical, &device_info, NULL, &second);
   printf("second vkCreateDevice: %d (must be %d)\n", result,
          VK_ERROR_INITIALIZATION_FAILED);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED);

   DEVICE(vkAllocateMemory);
   DEVICE(vkMapMemory);
   DEVICE(vkUnmapMemory);
   DEVICE(vkFreeMemory);
   DEVICE(vkCreateDescriptorSetLayout);
   DEVICE(vkDestroyDescriptorSetLayout);
   DEVICE(vkCreatePipelineLayout);
   DEVICE(vkDestroyPipelineLayout);
   DEVICE(vkCreateShaderModule);
   DEVICE(vkDestroyShaderModule);
   DEVICE(vkCreateComputePipelines);
   DEVICE(vkDestroyPipeline);
   DEVICE(vkCreateFence);
   DEVICE(vkGetFenceStatus);
   DEVICE(vkResetFences);
   DEVICE(vkWaitForFences);
   DEVICE(vkDestroyFence);
   DEVICE(vkCreateSemaphore);
   DEVICE(vkSignalSemaphore);
   DEVICE(vkGetSemaphoreCounterValue);
   DEVICE(vkWaitSemaphores);
   DEVICE(vkDestroySemaphore);
   DEVICE(vkGetDeviceQueue);
   DEVICE(vkQueueSubmit);
   DEVICE(vkCreateCommandPool);
   DEVICE(vkDestroyCommandPool);
   DEVICE(vkAllocateCommandBuffers);
   DEVICE(vkBeginCommandBuffer);
   DEVICE(vkCmdBindPipeline);
   DEVICE(vkCmdDispatch);
   DEVICE(vkEndCommandBuffer);
   DEVICE(vkDestroyDevice);

   for (unsigned i = 0; i < 1000; ++i) {
      VkMemoryAllocateInfo info = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL,
                                   65536, i % 2};
      VkDeviceMemory memory;
      uint32_t *map;
      CHECK(!vkAllocateMemory(device, &info, NULL, &memory));
      CHECK(!vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, (void **)&map));
      map[0] = i;
      map[16383] = ~i;
      CHECK(map[0] == i && map[16383] == ~i);
      vkUnmapMemory(device, memory);
      vkFreeMemory(device, memory, NULL);
   }
   printf("memory: 1000 cycles\n");

   VkDescriptorSetLayoutBinding binding = {
      0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT};
   VkDescriptorSetLayoutCreateInfo set_info = {
      VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &binding};
   VkDescriptorSetLayout set_layout;
   CHECK(!vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout));
   VkPipelineLayoutCreateInfo layout_info = {
      VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &set_layout};
   VkPipelineLayout layout;
   CHECK(!vkCreatePipelineLayout(device, &layout_info, NULL, &layout));
   VkShaderModuleCreateInfo module_info = {
      VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(shader), shader};
   VkShaderModule module;
   CHECK(!vkCreateShaderModule(device, &module_info, NULL, &module));
   VkComputePipelineCreateInfo pipeline_info = {
      VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0,
      {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0,
       VK_SHADER_STAGE_COMPUTE_BIT, module, "main"}, layout};
   VkPipeline pipeline;
   result = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline_info,
                                     NULL, &pipeline);
   printf("compute pipeline: %d\n", result);
   CHECK(!result);

   VkFenceCreateInfo fence_info = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL,
                                   VK_FENCE_CREATE_SIGNALED_BIT};
   VkFence fence;
   CHECK(!vkCreateFence(device, &fence_info, NULL, &fence));
   CHECK(vkGetFenceStatus(device, fence) == VK_SUCCESS);
   CHECK(!vkResetFences(device, 1, &fence));
   CHECK(vkGetFenceStatus(device, fence) == VK_NOT_READY);
   CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, 2000000) == VK_TIMEOUT);

   VkSemaphoreTypeCreateInfo type_info = {
      VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, NULL,
      VK_SEMAPHORE_TYPE_TIMELINE, 5};
   VkSemaphoreCreateInfo semaphore_info = {
      VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type_info};
   VkSemaphore semaphore;
   uint64_t value = 0, target = 9;
   CHECK(!vkCreateSemaphore(device, &semaphore_info, NULL, &semaphore));
   CHECK(!vkGetSemaphoreCounterValue(device, semaphore, &value) && value == 5);
   VkSemaphoreWaitInfo wait = {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, NULL, 0, 1,
                               &semaphore, &target};
   CHECK(vkWaitSemaphores(device, &wait, 2000000) == VK_TIMEOUT);
   VkSemaphoreSignalInfo signal = {VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, NULL,
                                   semaphore, 9};
   CHECK(!vkSignalSemaphore(device, &signal));
   CHECK(!vkWaitSemaphores(device, &wait, 2000000));
   printf("fences and timeline: ok\n");

   VkQueue queue;
   vkGetDeviceQueue(device, 0, 0, &queue);
   CHECK(!vkQueueSubmit(queue, 0, NULL, fence)); /* empty submit signals */
   CHECK(!vkWaitForFences(device, 1, &fence, VK_TRUE, 1000000000));

   VkCommandPoolCreateInfo pool_info = {
      VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
   VkCommandPool pool;
   CHECK(!vkCreateCommandPool(device, &pool_info, NULL, &pool));
   if (draws) {
      CHECK(!draw_test(vkGetDeviceProcAddr, device, queue, pool, layout, jobs, draw,
                       executed, check));
      goto done;
   }
   if (jobs) {
      CHECK(!compute_test(vkGetDeviceProcAddr, device, queue, pool, set_layout, layout,
                          pipeline, jobs, executed));
      goto done;
   }
   VkCommandBufferAllocateInfo buffer_info = {
      VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool,
      VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
   VkCommandBuffer commands;
   CHECK(!vkAllocateCommandBuffers(device, &buffer_info, &commands));
   VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
   CHECK(!vkBeginCommandBuffer(commands, &begin));
   vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
   vkCmdDispatch(commands, 1, 1, 1);
   CHECK(!vkEndCommandBuffer(commands));
   VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
   submit.commandBufferCount = 1;
   submit.pCommandBuffers = &commands;
   result = vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE);
   printf("submit: %d (must be %d)\n", result, VK_ERROR_DEVICE_LOST);
   CHECK(result == VK_ERROR_DEVICE_LOST);

done:
   vkDestroyCommandPool(device, pool, NULL);
   vkDestroySemaphore(device, semaphore, NULL);
   vkDestroyFence(device, fence, NULL);
   vkDestroyPipeline(device, pipeline, NULL);
   vkDestroyShaderModule(device, module, NULL);
   vkDestroyPipelineLayout(device, layout, NULL);
   vkDestroyDescriptorSetLayout(device, set_layout, NULL);
   vkDestroyDevice(device, NULL);
   return 0;
}

int
main(int argc, char **argv)
{
   const int with_device = argc > 2;
   const unsigned jobs = argc > 4 ? (unsigned)atoi(argv[4]) : 0;
   const int check = argc > 3 && !strcmp(argv[3], "check");
   const int draws = jobs && (check || !strcmp(argv[3], "render"));
   const unsigned draw = check ? jobs : argc > 5 ? (unsigned)atoi(argv[5]) : 0;
   setvbuf(stdout, NULL, _IONBF, 0);
   CHECK(argc > 1 && (argc <= 3 || draws || check || (jobs && !strcmp(argv[3], "compute"))));
   /* Before the DLL loads: the driver reads the process environment. */
   SetEnvironmentVariableA("AGX_VK_DEVICE", with_device ? argv[2] : NULL);
   SetEnvironmentVariableA("AGX_VK_SUBMIT", argc > 3 ? argv[3] : NULL);

   HMODULE driver = LoadLibraryA(argv[1]);
   CHECK(driver);
   PFN_vkNegotiateLoaderICDInterfaceVersion negotiate =
      (PFN_vkNegotiateLoaderICDInterfaceVersion)GetProcAddress(
         driver, "vk_icdNegotiateLoaderICDInterfaceVersion");
   PFN_vk_icdGetInstanceProcAddr gipa =
      (PFN_vk_icdGetInstanceProcAddr)GetProcAddress(driver, "vk_icdGetInstanceProcAddr");
   CHECK(negotiate && gipa && GetProcAddress(driver, "vk_icdGetPhysicalDeviceProcAddr"));

   uint32_t version = 7;
   CHECK(!negotiate(&version));
   printf("interface version: %u\n", version);

   VkInstance instance = VK_NULL_HANDLE;
   INSTANCE(vkEnumerateInstanceExtensionProperties);
   INSTANCE(vkCreateInstance);
   uint32_t count = 0, win32 = 0;
   CHECK(!vkEnumerateInstanceExtensionProperties(NULL, &count, NULL));
   VkExtensionProperties *extensions = calloc(count, sizeof(*extensions));
   CHECK(!vkEnumerateInstanceExtensionProperties(NULL, &count, extensions));
   for (uint32_t i = 0; i < count; ++i)
      win32 |= !strcmp(extensions[i].extensionName, "VK_KHR_win32_surface");
   free(extensions);
   printf("instance extensions: %u, win32 surface %u\n", count, win32);
   CHECK(win32);

   VkApplicationInfo application = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
   application.pApplicationName = "icd_smoke";
   application.apiVersion = VK_API_VERSION_1_3;
   VkInstanceCreateInfo info = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
   info.pApplicationInfo = &application;
   VkResult result = vkCreateInstance(&info, NULL, &instance);
   printf("vkCreateInstance: %d\n", result);
   CHECK(!result);

   INSTANCE(vkEnumeratePhysicalDevices);
   INSTANCE(vkDestroyInstance);
   count = 0;
   CHECK(!vkEnumeratePhysicalDevices(instance, &count, NULL));
   printf("physical devices: %u\n", count);
   CHECK(count == (with_device ? 1u : 0u));

   if (with_device) {
      VkPhysicalDevice physical;
      CHECK(!vkEnumeratePhysicalDevices(instance, &count, &physical));
      if (device_test(gipa, instance, physical, jobs, draws, draw, check,
                      !strcmp(argv[2], "wddm")))
         return 1;
   }
   vkDestroyInstance(instance, NULL);
   printf("PASS\n");
   return 0;
}
