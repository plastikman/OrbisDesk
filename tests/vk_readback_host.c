/* SPDX-License-Identifier: MIT
 * Host check of native/vk_probe/readback.h (the cases the boot probe and vkprobe64.exe run on the PS4):
 * on a working Vulkan driver (Lavapipe in tests/test_vk_readback_host.py) every case reads back right,
 * so a WRONG line on the console is the console's, not the test's. */
#include <stdarg.h>
#include <stdio.h>
#include <vulkan/vulkan.h>
#include "../native/vk_probe/shaders/triangle_frag.h"
#include "../native/vk_probe/shaders/triangle_vert.h"
#include "../native/vk_probe/readback.h"

static void say(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  vprintf(fmt, args);
  va_end(args);
}

int main(void) {
  VkInstance instance;
  VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1};
  VkInstanceCreateInfo info = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
  if (vkCreateInstance(&info, NULL, &instance)) return 2;
  VkPhysicalDevice gpu;
  uint32_t count = 1;
  if (vkEnumeratePhysicalDevices(instance, &count, &gpu) < 0 || !count) return 3;
  float priority = 1;
  VkDeviceQueueCreateInfo queue = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1,
                                   .pQueuePriorities = &priority};
  VkDeviceCreateInfo dinfo = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
                              .pQueueCreateInfos = &queue};
  struct RbDevice rb = {.log = say};
  if (vkCreateDevice(gpu, &dinfo, NULL, &rb.device)) return 4;
  vkGetDeviceQueue(rb.device, 0, 0, &rb.queue);
  vkGetPhysicalDeviceMemoryProperties(gpu, &rb.mem);
  int wrong = RbLoad(&rb, vkGetDeviceProcAddr) ? -1 : RbRunAll(&rb);
  printf("readback: %d wrong\n", wrong);
  vkDestroyDevice(rb.device, NULL);
  vkDestroyInstance(instance, NULL);
  return wrong != 0;
}
