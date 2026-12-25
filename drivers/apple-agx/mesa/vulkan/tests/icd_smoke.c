/* Loads the driver DLL the way the Vulkan loader does and walks the first
 * calls, with no loader, SDK import library or GPU.
 *
 *   icd_smoke.exe DRIVER.dll [stub|wddm]
 *
 * The second argument is the value of AGX_VK_DEVICE. Without it the driver must
 * return an empty list. With it the one device is created, memory is mapped, a
 * compute pipeline is compiled, host fences and timelines are checked and a
 * submit must fail, on the real adapter too. Exit code 0 = all passed. */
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

static int
device_test(PFN_vk_icdGetInstanceProcAddr gipa, VkInstance instance,
            VkPhysicalDevice physical, int exclusive)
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
   VkPhysicalDeviceVulkan12Features features = {
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
   features.timelineSemaphore = VK_TRUE;
   VkDeviceCreateInfo device_info = {
      VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &features, 0, 1, &queue_info};
   VkDevice device;
   VkResult result = vkCreateDevice(physical, &device_info, NULL, &device);
   printf("vkCreateDevice: %d\n", result);
   CHECK(!result);

   /* One GPU address space per process: a second device is refused. */
   VkDevice second = VK_NULL_HANDLE;
   if (exclusive) {
      result = vkCreateDevice(physical, &device_info, NULL, &second);
      printf("second vkCreateDevice: %d (must be %d)\n", result,
             VK_ERROR_INITIALIZATION_FAILED);
      CHECK(result == VK_ERROR_INITIALIZATION_FAILED);
   }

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
   setvbuf(stdout, NULL, _IONBF, 0);
   CHECK(argc > 1);
   /* Before the DLL loads: the driver reads the process environment. */
   SetEnvironmentVariableA("AGX_VK_DEVICE", with_device ? argv[2] : NULL);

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
      if (device_test(gipa, instance, physical, !strcmp(argv[2], "wddm")))
         return 1;
   }
   vkDestroyInstance(instance, NULL);
   printf("PASS\n");
   return 0;
}
