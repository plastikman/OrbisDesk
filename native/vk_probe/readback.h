// SPDX-License-Identifier: MIT
// OrbisDesk: GPU results read back by the CPU (Virtua Fighter 3 Recomp's start-up check found its render
// "empty" through vkd3d-proton and through Vulkan: render to an off-screen image, copy to a host-visible
// buffer, fence, map, read). One small case per host-visible memory type:
//   fill  - vkCmdFillBuffer straight into the buffer (what the probes checked until now, one type only);
//   clear - vkCmdClearColorImage of an optimal RGBA8 image, then vkCmdCopyImageToBuffer;
//   draw  - a render pass (clear to black, the probe's triangle in its colours), then the copy.
// Each twice: "cold" (the CPU has not touched the buffer since vkMapMemory) and "dirty" (the CPU wrote it
// just before the submit, as a program that reuses a download buffer does). A wrong first read is read
// again after vkInvalidateMappedMemoryRanges, then after clflush of the range: which one fixes it says
// whether the GPU didn't write (or wrote too late), or the CPU still sees its own cached lines.
// Shared by native/vk_probe/main.c (RADV in the ELF, at every start) and fixtures/win32/vkprobe64.c
// (the same through vulkan-1.dll and winevulkan, as a Windows program). Needs triangle_vert/triangle_frag.
#pragma once
#include <stdint.h>
#include <string.h>
#include <emmintrin.h>
#include <vulkan/vulkan_core.h>

typedef void (*RbLogFn)(const char* fmt, ...);

enum { RB_W = 64, RB_H = 64 };

struct RbDevice {
  VkDevice device;
  VkQueue queue;
  uint32_t family;
  VkPhysicalDeviceMemoryProperties mem;
  RbLogFn log;
#define RB_FN(name) PFN_##name name;
  RB_FN(vkCreateBuffer) RB_FN(vkDestroyBuffer) RB_FN(vkGetBufferMemoryRequirements)
  RB_FN(vkAllocateMemory) RB_FN(vkFreeMemory) RB_FN(vkBindBufferMemory) RB_FN(vkMapMemory)
  RB_FN(vkUnmapMemory) RB_FN(vkInvalidateMappedMemoryRanges) RB_FN(vkCreateImage)
  RB_FN(vkDestroyImage) RB_FN(vkGetImageMemoryRequirements) RB_FN(vkBindImageMemory)
  RB_FN(vkCreateImageView) RB_FN(vkDestroyImageView) RB_FN(vkCreateRenderPass)
  RB_FN(vkDestroyRenderPass) RB_FN(vkCreateFramebuffer) RB_FN(vkDestroyFramebuffer)
  RB_FN(vkCreateShaderModule) RB_FN(vkDestroyShaderModule) RB_FN(vkCreatePipelineLayout)
  RB_FN(vkDestroyPipelineLayout) RB_FN(vkCreateGraphicsPipelines) RB_FN(vkDestroyPipeline)
  RB_FN(vkCreateCommandPool) RB_FN(vkDestroyCommandPool) RB_FN(vkAllocateCommandBuffers)
  RB_FN(vkBeginCommandBuffer) RB_FN(vkEndCommandBuffer) RB_FN(vkResetCommandBuffer)
  RB_FN(vkCmdFillBuffer) RB_FN(vkCmdClearColorImage) RB_FN(vkCmdCopyImageToBuffer)
  RB_FN(vkCmdPipelineBarrier) RB_FN(vkCmdBeginRenderPass) RB_FN(vkCmdEndRenderPass)
  RB_FN(vkCmdBindPipeline) RB_FN(vkCmdPushConstants) RB_FN(vkCmdSetViewport)
  RB_FN(vkCmdSetScissor) RB_FN(vkCmdDraw) RB_FN(vkCreateFence) RB_FN(vkDestroyFence)
  RB_FN(vkResetFences) RB_FN(vkWaitForFences) RB_FN(vkQueueSubmit)
#undef RB_FN
  VkCommandPool pool;
  VkCommandBuffer cmd;
  VkFence fence;
  VkRenderPass pass;
  VkPipelineLayout layout;
  VkPipeline pipeline;
};

static int RbLoad(struct RbDevice* d, PFN_vkGetDeviceProcAddr gdpa) {
#define RB_GET(name)                                                     \
  if (!(d->name = (PFN_##name)gdpa(d->device, #name))) {                 \
    d->log("readback: no %s\n", #name);                                  \
    return -1;                                                           \
  }
  RB_GET(vkCreateBuffer) RB_GET(vkDestroyBuffer) RB_GET(vkGetBufferMemoryRequirements)
  RB_GET(vkAllocateMemory) RB_GET(vkFreeMemory) RB_GET(vkBindBufferMemory) RB_GET(vkMapMemory)
  RB_GET(vkUnmapMemory) RB_GET(vkInvalidateMappedMemoryRanges) RB_GET(vkCreateImage)
  RB_GET(vkDestroyImage) RB_GET(vkGetImageMemoryRequirements) RB_GET(vkBindImageMemory)
  RB_GET(vkCreateImageView) RB_GET(vkDestroyImageView) RB_GET(vkCreateRenderPass)
  RB_GET(vkDestroyRenderPass) RB_GET(vkCreateFramebuffer) RB_GET(vkDestroyFramebuffer)
  RB_GET(vkCreateShaderModule) RB_GET(vkDestroyShaderModule) RB_GET(vkCreatePipelineLayout)
  RB_GET(vkDestroyPipelineLayout) RB_GET(vkCreateGraphicsPipelines) RB_GET(vkDestroyPipeline)
  RB_GET(vkCreateCommandPool) RB_GET(vkDestroyCommandPool) RB_GET(vkAllocateCommandBuffers)
  RB_GET(vkBeginCommandBuffer) RB_GET(vkEndCommandBuffer) RB_GET(vkResetCommandBuffer)
  RB_GET(vkCmdFillBuffer) RB_GET(vkCmdClearColorImage) RB_GET(vkCmdCopyImageToBuffer)
  RB_GET(vkCmdPipelineBarrier) RB_GET(vkCmdBeginRenderPass) RB_GET(vkCmdEndRenderPass)
  RB_GET(vkCmdBindPipeline) RB_GET(vkCmdPushConstants) RB_GET(vkCmdSetViewport)
  RB_GET(vkCmdSetScissor) RB_GET(vkCmdDraw) RB_GET(vkCreateFence) RB_GET(vkDestroyFence)
  RB_GET(vkResetFences) RB_GET(vkWaitForFences) RB_GET(vkQueueSubmit)
#undef RB_GET
  return 0;
}

#define RB_CHECK(call)                                       \
  do {                                                       \
    VkResult r_ = (call);                                    \
    if (r_ != VK_SUCCESS) {                                  \
      d->log("readback: %s = %d\n", #call, (int)r_);         \
      return -1;                                             \
    }                                                        \
  } while (0)

static uint32_t RbType(const struct RbDevice* d, uint32_t bits, VkMemoryPropertyFlags want) {
  for (uint32_t t = 0; t < d->mem.memoryTypeCount; t++)
    if ((bits & (1u << t)) && (d->mem.memoryTypes[t].propertyFlags & want) == want)
      return t;
  return UINT32_MAX;
}

// The pipeline, render pass and command buffer the cases share.
static int RbSetUp(struct RbDevice* d) {
  VkCommandPoolCreateInfo pinfo = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                   .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                   .queueFamilyIndex = d->family};
  RB_CHECK(d->vkCreateCommandPool(d->device, &pinfo, NULL, &d->pool));
  VkCommandBufferAllocateInfo cinfo = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                       .commandPool = d->pool,
                                       .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                       .commandBufferCount = 1};
  RB_CHECK(d->vkAllocateCommandBuffers(d->device, &cinfo, &d->cmd));
  VkFenceCreateInfo finfo = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  RB_CHECK(d->vkCreateFence(d->device, &finfo, NULL, &d->fence));

  VkAttachmentDescription color = {.format = VK_FORMAT_R8G8B8A8_UNORM,
                                   .samples = VK_SAMPLE_COUNT_1_BIT,
                                   .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                   .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                   .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                   .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                   .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                   .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
  VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  VkSubpassDescription sub = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
                              .colorAttachmentCount = 1,
                              .pColorAttachments = &ref};
  // the render pass's writes done before the copy reads the image (as SDL's and vkd3d's barriers)
  VkSubpassDependency dep = {.srcSubpass = 0,
                             .dstSubpass = VK_SUBPASS_EXTERNAL,
                             .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             .dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT,
                             .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                             .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT};
  VkRenderPassCreateInfo rinfo = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
                                  .attachmentCount = 1,
                                  .pAttachments = &color,
                                  .subpassCount = 1,
                                  .pSubpasses = &sub,
                                  .dependencyCount = 1,
                                  .pDependencies = &dep};
  RB_CHECK(d->vkCreateRenderPass(d->device, &rinfo, NULL, &d->pass));

  VkShaderModule vs, fs;
  VkShaderModuleCreateInfo sinfo = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                    .codeSize = sizeof(triangle_vert),
                                    .pCode = triangle_vert};
  RB_CHECK(d->vkCreateShaderModule(d->device, &sinfo, NULL, &vs));
  sinfo.codeSize = sizeof(triangle_frag);
  sinfo.pCode = triangle_frag;
  RB_CHECK(d->vkCreateShaderModule(d->device, &sinfo, NULL, &fs));
  VkPushConstantRange range = {VK_SHADER_STAGE_VERTEX_BIT, 0, 8};
  VkPipelineLayoutCreateInfo linfo = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                      .pushConstantRangeCount = 1,
                                      .pPushConstantRanges = &range};
  RB_CHECK(d->vkCreatePipelineLayout(d->device, &linfo, NULL, &d->layout));
  VkPipelineShaderStageCreateInfo stages[2] = {
      {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
       .stage = VK_SHADER_STAGE_VERTEX_BIT,
       .module = vs,
       .pName = "main"},
      {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
       .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
       .module = fs,
       .pName = "main"}};
  VkPipelineVertexInputStateCreateInfo vi = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  VkPipelineInputAssemblyStateCreateInfo ia = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
  VkPipelineViewportStateCreateInfo vp = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
      .viewportCount = 1,
      .scissorCount = 1};
  VkPipelineRasterizationStateCreateInfo rs = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
      .polygonMode = VK_POLYGON_MODE_FILL,
      .cullMode = VK_CULL_MODE_NONE,
      .lineWidth = 1.0f};
  VkPipelineMultisampleStateCreateInfo ms = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
      .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
  VkPipelineColorBlendAttachmentState blend = {.colorWriteMask = 0xF};
  VkPipelineColorBlendStateCreateInfo cb = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &blend};
  VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo ds = {
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
      .dynamicStateCount = 2,
      .pDynamicStates = dyn};
  VkGraphicsPipelineCreateInfo info = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                       .stageCount = 2,
                                       .pStages = stages,
                                       .pVertexInputState = &vi,
                                       .pInputAssemblyState = &ia,
                                       .pViewportState = &vp,
                                       .pRasterizationState = &rs,
                                       .pMultisampleState = &ms,
                                       .pColorBlendState = &cb,
                                       .pDynamicState = &ds,
                                       .layout = d->layout,
                                       .renderPass = d->pass};
  RB_CHECK(d->vkCreateGraphicsPipelines(d->device, VK_NULL_HANDLE, 1, &info, NULL, &d->pipeline));
  d->vkDestroyShaderModule(d->device, vs, NULL);
  d->vkDestroyShaderModule(d->device, fs, NULL);
  return 0;
}

enum RbCase { RB_FILL, RB_CLEAR, RB_DRAW };
static const char* const rb_case_names[] = {"fill", "clear", "draw"};

// What the CPU sees: words equal to what the GPU wrote. Draw: the triangle's middle is coloured (not
// black) and a corner is the clear's black; the count is of non-black pixels (about a third on a
// correct draw).
static uint32_t RbScore(enum RbCase c, const volatile uint32_t* px, uint32_t* first, uint32_t* centre) {
  uint32_t n = 0;
  *first = px[0];
  *centre = px[(RB_H / 2) * RB_W + RB_W / 2];
  for (uint32_t i = 0; i < RB_W * RB_H; i++) {
    const uint32_t v = px[i];
    n += c == RB_FILL ? v == 0x5a5aa5a5u : c == RB_CLEAR ? v == 0xffffffffu : (v & 0xffffff) != 0;
  }
  return n;
}

static int RbOk(enum RbCase c, uint32_t n, uint32_t first, uint32_t centre) {
  if (c != RB_DRAW)
    return n == RB_W * RB_H;
  return (centre & 0xffffff) != 0 && (first & 0xffffff) == 0 && n > RB_W * RB_H / 8;
}

static int RbCaseRun(struct RbDevice* d, uint32_t type, enum RbCase c, int dirty, int* failed) {
  const VkDeviceSize size = RB_W * RB_H * 4;
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE, image_memory = VK_NULL_HANDLE;
  VkImage image = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
  VkFramebuffer fb = VK_NULL_HANDLE;
  VkBufferCreateInfo binfo = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                              .size = size,
                              .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
  RB_CHECK(d->vkCreateBuffer(d->device, &binfo, NULL, &buffer));
  VkMemoryRequirements req;
  d->vkGetBufferMemoryRequirements(d->device, buffer, &req);
  if (!(req.memoryTypeBits & (1u << type))) {
    d->log("readback type=%u case=%s: not for buffers (bits %#x)\n", type, rb_case_names[c],
           req.memoryTypeBits);
    d->vkDestroyBuffer(d->device, buffer, NULL);
    return 0;
  }
  VkMemoryAllocateInfo ainfo = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                .allocationSize = req.size,
                                .memoryTypeIndex = type};
  RB_CHECK(d->vkAllocateMemory(d->device, &ainfo, NULL, &memory));
  RB_CHECK(d->vkBindBufferMemory(d->device, buffer, memory, 0));
  void* mapped = NULL;
  RB_CHECK(d->vkMapMemory(d->device, memory, 0, VK_WHOLE_SIZE, 0, &mapped));
  volatile uint32_t* data = (volatile uint32_t*)mapped;

  if (c != RB_FILL) {
    VkImageCreateInfo iinfo = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .imageType = VK_IMAGE_TYPE_2D,
                               .format = VK_FORMAT_R8G8B8A8_UNORM,
                               .extent = {RB_W, RB_H, 1},
                               .mipLevels = 1,
                               .arrayLayers = 1,
                               .samples = VK_SAMPLE_COUNT_1_BIT,
                               .tiling = VK_IMAGE_TILING_OPTIMAL,
                               .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                        VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                        VK_IMAGE_USAGE_SAMPLED_BIT,
                               .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    RB_CHECK(d->vkCreateImage(d->device, &iinfo, NULL, &image));
    VkMemoryRequirements ireq;
    d->vkGetImageMemoryRequirements(d->device, image, &ireq);
    VkMemoryAllocateInfo iainfo = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = ireq.size,
        .memoryTypeIndex = RbType(d, ireq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    RB_CHECK(d->vkAllocateMemory(d->device, &iainfo, NULL, &image_memory));
    RB_CHECK(d->vkBindImageMemory(d->device, image, image_memory, 0));
    if (c == RB_DRAW) {
      VkImageViewCreateInfo vinfo = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                     .image = image,
                                     .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                     .format = VK_FORMAT_R8G8B8A8_UNORM,
                                     .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
      RB_CHECK(d->vkCreateImageView(d->device, &vinfo, NULL, &view));
      VkFramebufferCreateInfo finfo = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
                                       .renderPass = d->pass,
                                       .attachmentCount = 1,
                                       .pAttachments = &view,
                                       .width = RB_W,
                                       .height = RB_H,
                                       .layers = 1};
      RB_CHECK(d->vkCreateFramebuffer(d->device, &finfo, NULL, &fb));
    }
  }

  // "dirty": the CPU's own lines of the buffer, just written, when the GPU writes it
  if (dirty)
    for (uint32_t i = 0; i < RB_W * RB_H; i++)
      data[i] = 0x01010101u * (i & 1);

  RB_CHECK(d->vkResetCommandBuffer(d->cmd, 0));
  VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                    .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
  RB_CHECK(d->vkBeginCommandBuffer(d->cmd, &begin));
  const VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  if (c == RB_FILL) {
    d->vkCmdFillBuffer(d->cmd, buffer, 0, size, 0x5a5aa5a5u);
  } else {
    if (c == RB_CLEAR) {
      VkImageMemoryBarrier to_dst = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                     .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                     .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                     .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                     .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .image = image,
                                     .subresourceRange = all};
      d->vkCmdPipelineBarrier(d->cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &to_dst);
      VkClearColorValue white = {.float32 = {1, 1, 1, 1}};
      d->vkCmdClearColorImage(d->cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &white, 1, &all);
      VkImageMemoryBarrier to_src = to_dst;
      to_src.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      to_src.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
      to_src.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      to_src.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
      d->vkCmdPipelineBarrier(d->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &to_src);
    } else {
      VkClearValue black = {.color = {.float32 = {0, 0, 0, 0}}};
      VkRenderPassBeginInfo rp = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
                                  .renderPass = d->pass,
                                  .framebuffer = fb,
                                  .renderArea = {{0, 0}, {RB_W, RB_H}},
                                  .clearValueCount = 1,
                                  .pClearValues = &black};
      d->vkCmdBeginRenderPass(d->cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
      d->vkCmdBindPipeline(d->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, d->pipeline);
      VkViewport viewport = {0, 0, RB_W, RB_H, 0, 1};
      VkRect2D scissor = {{0, 0}, {RB_W, RB_H}};
      d->vkCmdSetViewport(d->cmd, 0, 1, &viewport);
      d->vkCmdSetScissor(d->cmd, 0, 1, &scissor);
      const float push[2] = {0.0f, 1.0f};
      d->vkCmdPushConstants(d->cmd, d->layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(push), push);
      d->vkCmdDraw(d->cmd, 3, 1, 0, 0);
      d->vkCmdEndRenderPass(d->cmd);
    }
    VkBufferImageCopy region = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                .imageExtent = {RB_W, RB_H, 1}};
    d->vkCmdCopyImageToBuffer(d->cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1,
                              &region);
  }
  // the copy's (or fill's) writes made visible to the host, as the spec asks before the CPU reads
  VkBufferMemoryBarrier to_host = {.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
                                   .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                   .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
                                   .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                   .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                   .buffer = buffer,
                                   .size = VK_WHOLE_SIZE};
  d->vkCmdPipelineBarrier(d->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0,
                          NULL, 1, &to_host, 0, NULL);
  RB_CHECK(d->vkEndCommandBuffer(d->cmd));
  VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                         .commandBufferCount = 1,
                         .pCommandBuffers = &d->cmd};
  RB_CHECK(d->vkResetFences(d->device, 1, &d->fence));
  RB_CHECK(d->vkQueueSubmit(d->queue, 1, &submit, d->fence));
  RB_CHECK(d->vkWaitForFences(d->device, 1, &d->fence, VK_TRUE, 5000000000ull));

  uint32_t first, centre;
  const uint32_t n = RbScore(c, data, &first, &centre);
  const int ok = RbOk(c, n, first, centre);
  uint32_t n_inv = n, n_flush = n, first2 = first, centre2 = centre;
  int ok_inv = ok, ok_flush = ok;
  if (!ok) {
    VkMappedMemoryRange range = {.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
                                 .memory = memory,
                                 .size = VK_WHOLE_SIZE};
    d->vkInvalidateMappedMemoryRanges(d->device, 1, &range);
    n_inv = RbScore(c, data, &first2, &centre2);
    ok_inv = RbOk(c, n_inv, first2, centre2);
    for (uintptr_t p = (uintptr_t)data & ~(uintptr_t)63; p < (uintptr_t)data + size; p += 64)
      _mm_clflush((const void*)p);
    _mm_mfence();
    n_flush = RbScore(c, data, &first2, &centre2);
    ok_flush = RbOk(c, n_flush, first2, centre2);
  }
  d->log("readback type=%u flags=%#x case=%s cpu=%s %s matching=%u/%u first=%08x centre=%08x"
         " after_invalidate=%u%s after_clflush=%u%s\n",
         type, (unsigned)d->mem.memoryTypes[type].propertyFlags, rb_case_names[c],
         dirty ? "dirty" : "cold", ok ? "ok" : "WRONG", n, RB_W * RB_H, first, centre, n_inv,
         ok_inv ? "(ok)" : "", n_flush, ok_flush ? "(ok)" : "");
  if (!ok)
    (*failed)++;

  d->vkUnmapMemory(d->device, memory);
  if (fb)
    d->vkDestroyFramebuffer(d->device, fb, NULL);
  if (view)
    d->vkDestroyImageView(d->device, view, NULL);
  if (image)
    d->vkDestroyImage(d->device, image, NULL);
  if (image_memory)
    d->vkFreeMemory(d->device, image_memory, NULL);
  d->vkDestroyBuffer(d->device, buffer, NULL);
  d->vkFreeMemory(d->device, memory, NULL);
  return 0;
}

// Every case on every host-visible memory type with flags of its own (the first of each set).
// Returns the number of wrong reads, or -1 when a Vulkan call failed.
static int RbRunAll(struct RbDevice* d) {
  int failed = 0;
  VkMemoryPropertyFlags seen[VK_MAX_MEMORY_TYPES];
  uint32_t nseen = 0;
  if (RbSetUp(d))
    return -1;
  for (uint32_t t = 0; t < d->mem.memoryTypeCount; t++) {
    const VkMemoryPropertyFlags f = d->mem.memoryTypes[t].propertyFlags;
    if (!(f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
      continue;
    int dup = 0;
    for (uint32_t i = 0; i < nseen; i++)
      dup |= seen[i] == f;
    if (dup)
      continue;
    seen[nseen++] = f;
    for (int c = RB_FILL; c <= RB_DRAW; c++)
      for (int dirty = 0; dirty < 2; dirty++)
        if (RbCaseRun(d, t, (enum RbCase)c, dirty, &failed))
          return -1;
  }
  d->vkDestroyPipeline(d->device, d->pipeline, NULL);
  d->vkDestroyPipelineLayout(d->device, d->layout, NULL);
  d->vkDestroyRenderPass(d->device, d->pass, NULL);
  d->vkDestroyFence(d->device, d->fence, NULL);
  d->vkDestroyCommandPool(d->device, d->pool, NULL);
  d->log("readback: %d wrong of %u memory types x 6 cases\n", failed, nseen);
  return failed;
}
