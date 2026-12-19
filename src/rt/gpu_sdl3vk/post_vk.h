#ifndef SR_SDL3VK_POST_VK_H
#define SR_SDL3VK_POST_VK_H

#include "../post_chain.h"

#include <stdint.h>
#include <vulkan/vulkan.h>

int sr_vk_post_supported(VkPhysicalDevice physical_device);
uint64_t sr_vk_post_shader_hash(uint64_t hash);
int sr_vk_post_prepare(
    VkPhysicalDevice physical_device, VkDevice device,
    VkQueue queue, uint32_t queue_family,
    VkPipelineCache pipeline_cache,
    const SrPostChainPlan *plan,
    uint32_t width, uint32_t height);
VkImage sr_vk_post_record(
    VkCommandBuffer command_buffer, VkImage source,
    uint32_t source_width, uint32_t source_height,
    uint32_t frame_index);
void sr_vk_post_shutdown(void);

#endif
