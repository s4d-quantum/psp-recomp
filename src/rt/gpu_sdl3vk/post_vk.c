#ifdef __APPLE__
#define VK_ENABLE_BETA_EXTENSIONS
#endif

#include "pipeline_cache_vk.h"
#include "post_vk.h"
#include "smaa_vk.h"
#include "../settings_path.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const uint32_t k_post_vert_spv[] =
#include "post_vert.inc"
;
static const uint32_t k_post_cas_frag_spv[] =
#include "post_cas_frag.inc"
;
static const uint32_t k_post_bloom_extract_frag_spv[] =
#include "post_bloom_extract_frag.inc"
;
static const uint32_t k_post_bloom_blur_frag_spv[] =
#include "post_bloom_blur_frag.inc"
;
static const uint32_t k_post_bloom_combine_frag_spv[] =
#include "post_bloom_combine_frag.inc"
;
static const uint32_t k_post_crt_frag_spv[] =
#include "post_crt_frag.inc"
;
static const uint32_t k_post_lcd_frag_spv[] =
#include "post_lcd_frag.inc"
;

typedef struct SrVkPostPush {
    float texel_size[4];
    float source_size[4];
    float params[4];
} SrVkPostPush;

_Static_assert(sizeof(SrVkPostPush) == 48, "unexpected post push size");

typedef struct SrVkPostImage {
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
    VkFramebuffer framebuffer;
    VkImageLayout layout;
} SrVkPostImage;

static VkPhysicalDevice s_physical_device;
static VkDevice s_device;
static VkQueue s_queue;
static uint32_t s_queue_family;
static VkPipelineCache s_pipeline_cache;

static SrPostChainPlan s_plan;
static int s_plan_valid;
static int s_static_ready;
static int s_custom_ready;
static uint32_t s_width;
static uint32_t s_height;
static uint32_t s_bloom_width;
static uint32_t s_bloom_height;
static int s_has_bloom_images;

static VkRenderPass s_render_pass;
static VkDescriptorSetLayout s_descriptor_layout;
static VkPipelineLayout s_pipeline_layout;
static VkSampler s_sampler;

static VkShaderModule s_vert_shader;
static VkShaderModule s_cas_shader;
static VkShaderModule s_bloom_extract_shader;
static VkShaderModule s_bloom_blur_shader;
static VkShaderModule s_bloom_combine_shader;
static VkShaderModule s_crt_shader;
static VkShaderModule s_lcd_shader;

static VkPipeline s_cas_pipeline;
static VkPipeline s_bloom_extract_pipeline;
static VkPipeline s_bloom_blur_pipeline;
static VkPipeline s_bloom_combine_pipeline;
static VkPipeline s_crt_pipeline;
static VkPipeline s_lcd_pipeline;

static VkShaderModule s_custom_shaders[SR_POST_MAX_PASSES];
static VkPipeline s_custom_pipelines[SR_POST_MAX_PASSES];

static SrVkPostImage s_ping[2];
static SrVkPostImage s_bloom[2];
static VkDescriptorPool s_descriptor_pool;
static VkDescriptorSet s_ds_ping[2];
static VkDescriptorSet s_ds_bloom_h;
static VkDescriptorSet s_ds_bloom_v;
static VkDescriptorSet s_ds_bloom_combine[2];

#define POST_VK_CHECK(expression) do { \
    VkResult result_ = (expression); \
    if (result_ != VK_SUCCESS) { \
        fprintf( \
            stderr, "sdl3vk: post %s failed: %d\n", \
            #expression, (int)result_); \
        return 0; \
    } \
} while (0)

uint64_t sr_vk_post_shader_hash(uint64_t hash) {
    hash = sr_vk_pipeline_cache_hash(
        hash, k_post_vert_spv, sizeof(k_post_vert_spv));
    hash = sr_vk_pipeline_cache_hash(
        hash, k_post_cas_frag_spv, sizeof(k_post_cas_frag_spv));
    hash = sr_vk_pipeline_cache_hash(
        hash, k_post_bloom_extract_frag_spv,
        sizeof(k_post_bloom_extract_frag_spv));
    hash = sr_vk_pipeline_cache_hash(
        hash, k_post_bloom_blur_frag_spv,
        sizeof(k_post_bloom_blur_frag_spv));
    hash = sr_vk_pipeline_cache_hash(
        hash, k_post_bloom_combine_frag_spv,
        sizeof(k_post_bloom_combine_frag_spv));
    hash = sr_vk_pipeline_cache_hash(
        hash, k_post_crt_frag_spv, sizeof(k_post_crt_frag_spv));
    return sr_vk_pipeline_cache_hash(
        hash, k_post_lcd_frag_spv, sizeof(k_post_lcd_frag_spv));
}

int sr_vk_post_supported(VkPhysicalDevice physical_device) {
    const VkFormatFeatureFlags required =
        VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
        VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
        VK_FORMAT_FEATURE_TRANSFER_DST_BIT |
        VK_FORMAT_FEATURE_BLIT_SRC_BIT |
        VK_FORMAT_FEATURE_BLIT_DST_BIT;
    VkFormatProperties properties;
    if (!physical_device) return 0;
    vkGetPhysicalDeviceFormatProperties(
        physical_device, VK_FORMAT_R8G8B8A8_UNORM, &properties);
    return (properties.optimalTilingFeatures & required) == required;
}

static uint32_t find_memory_type(
    uint32_t bits, VkMemoryPropertyFlags properties) {
    VkPhysicalDeviceMemoryProperties memory;
    vkGetPhysicalDeviceMemoryProperties(s_physical_device, &memory);
    for (uint32_t i = 0; i < memory.memoryTypeCount; i++) {
        if ((bits & (1u << i)) &&
            (memory.memoryTypes[i].propertyFlags & properties) == properties) {
            return i;
        }
    }
    return UINT32_MAX;
}

static void layout_access_stage(
    VkImageLayout layout,
    VkAccessFlags *access, VkPipelineStageFlags *stage) {
    switch (layout) {
        case VK_IMAGE_LAYOUT_UNDEFINED:
            *access = 0;
            *stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
            break;
        case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
            *access = VK_ACCESS_SHADER_READ_BIT;
            *stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
            break;
        case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
            *access = VK_ACCESS_TRANSFER_READ_BIT;
            *stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
            break;
        case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
            *access = VK_ACCESS_TRANSFER_WRITE_BIT;
            *stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
            break;
        case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
            *access = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            *stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            break;
        default:
            *access = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
            *stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            break;
    }
}

static void transition_image(
    VkCommandBuffer cmd, SrVkPostImage *img, VkImageLayout after) {
    VkAccessFlags src_access = 0, dst_access = 0;
    VkPipelineStageFlags src_stage = 0, dst_stage = 0;
    if (img->layout == after) return;
    layout_access_stage(img->layout, &src_access, &src_stage);
    layout_access_stage(after, &dst_access, &dst_stage);
    VkImageMemoryBarrier barrier = {
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER
    };
    barrier.srcAccessMask = src_access;
    barrier.dstAccessMask = dst_access;
    barrier.oldLayout = img->layout;
    barrier.newLayout = after;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = img->image;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.levelCount = 1;
    barrier.subresourceRange.layerCount = 1;
    vkCmdPipelineBarrier(
        cmd, src_stage, dst_stage, 0, 0, NULL, 0, NULL, 1, &barrier);
    img->layout = after;
}

static int create_image(
    uint32_t width, uint32_t height, VkImageUsageFlags usage,
    SrVkPostImage *img) {
    VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_R8G8B8A8_UNORM;
    info.extent.width = width;
    info.extent.height = height;
    info.extent.depth = 1;
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    POST_VK_CHECK(vkCreateImage(s_device, &info, NULL, &img->image));

    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(s_device, img->image, &req);
    uint32_t mem_type = find_memory_type(
        req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mem_type == UINT32_MAX) {
        fprintf(stderr, "sdl3vk: post has no device-local memory\n");
        return 0;
    }
    VkMemoryAllocateInfo alloc = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = mem_type;
    POST_VK_CHECK(vkAllocateMemory(s_device, &alloc, NULL, &img->memory));
    POST_VK_CHECK(vkBindImageMemory(s_device, img->image, img->memory, 0));

    VkImageViewCreateInfo view_info = {
        VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO
    };
    view_info.image = img->image;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = VK_FORMAT_R8G8B8A8_UNORM;
    view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    view_info.subresourceRange.levelCount = 1;
    view_info.subresourceRange.layerCount = 1;
    POST_VK_CHECK(vkCreateImageView(s_device, &view_info, NULL, &img->view));

    VkFramebufferCreateInfo fb_info = {
        VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO
    };
    fb_info.renderPass = s_render_pass;
    fb_info.attachmentCount = 1;
    fb_info.pAttachments = &img->view;
    fb_info.width = width;
    fb_info.height = height;
    fb_info.layers = 1;
    POST_VK_CHECK(vkCreateFramebuffer(
        s_device, &fb_info, NULL, &img->framebuffer));

    img->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    return 1;
}

static void destroy_image(SrVkPostImage *img) {
    if (img->framebuffer)
        vkDestroyFramebuffer(s_device, img->framebuffer, NULL);
    if (img->view)
        vkDestroyImageView(s_device, img->view, NULL);
    if (img->image)
        vkDestroyImage(s_device, img->image, NULL);
    if (img->memory)
        vkFreeMemory(s_device, img->memory, NULL);
    memset(img, 0, sizeof(*img));
}

static int create_shader_module(
    const uint32_t *code, size_t size, VkShaderModule *out) {
    VkShaderModuleCreateInfo info = {
        VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO
    };
    info.codeSize = size;
    info.pCode = code;
    POST_VK_CHECK(vkCreateShaderModule(s_device, &info, NULL, out));
    return 1;
}

static int create_pipeline(VkShaderModule frag, VkPipeline *out) {
    VkPipelineShaderStageCreateInfo stages[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO },
    };
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = s_vert_shader;
    stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    stages[1].pName = "main";

    VkPipelineVertexInputStateCreateInfo vertex_input = {
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO
    };
    VkPipelineInputAssemblyStateCreateInfo input_assembly = {
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO
    };
    input_assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport = {
        VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO
    };
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster = {
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO
    };
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisample = {
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO
    };
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blend_att = {0};
    blend_att.colorWriteMask =
        VK_COLOR_COMPONENT_R_BIT |
        VK_COLOR_COMPONENT_G_BIT |
        VK_COLOR_COMPONENT_B_BIT |
        VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo blend = {
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO
    };
    blend.attachmentCount = 1;
    blend.pAttachments = &blend_att;
    const VkDynamicState dynamic_states[] = {
        VK_DYNAMIC_STATE_VIEWPORT,
        VK_DYNAMIC_STATE_SCISSOR,
    };
    VkPipelineDynamicStateCreateInfo dynamic = {
        VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO
    };
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamic_states;

    VkGraphicsPipelineCreateInfo info = {
        VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO
    };
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vertex_input;
    info.pInputAssemblyState = &input_assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = s_pipeline_layout;
    info.renderPass = s_render_pass;
    info.subpass = 0;
    POST_VK_CHECK(vkCreateGraphicsPipelines(
        s_device, s_pipeline_cache, 1, &info, NULL, out));
    return 1;
}

static void destroy_custom_resources(void) {
    if (!s_device) return;
    for (size_t i = 0; i < SR_POST_MAX_PASSES; i++) {
        if (s_custom_pipelines[i]) {
            vkDestroyPipeline(s_device, s_custom_pipelines[i], NULL);
            s_custom_pipelines[i] = VK_NULL_HANDLE;
        }
        if (s_custom_shaders[i]) {
            vkDestroyShaderModule(s_device, s_custom_shaders[i], NULL);
            s_custom_shaders[i] = VK_NULL_HANDLE;
        }
    }
    s_custom_ready = 0;
}

static void destroy_size_resources(void) {
    if (!s_device) return;
    if (s_descriptor_pool) {
        vkDestroyDescriptorPool(s_device, s_descriptor_pool, NULL);
        s_descriptor_pool = VK_NULL_HANDLE;
    }
    s_ds_ping[0] = VK_NULL_HANDLE;
    s_ds_ping[1] = VK_NULL_HANDLE;
    s_ds_bloom_h = VK_NULL_HANDLE;
    s_ds_bloom_v = VK_NULL_HANDLE;
    s_ds_bloom_combine[0] = VK_NULL_HANDLE;
    s_ds_bloom_combine[1] = VK_NULL_HANDLE;
    destroy_image(&s_ping[0]);
    destroy_image(&s_ping[1]);
    destroy_image(&s_bloom[0]);
    destroy_image(&s_bloom[1]);
    s_width = 0;
    s_height = 0;
    s_bloom_width = 0;
    s_bloom_height = 0;
    s_has_bloom_images = 0;
}

static int create_static_resources(void) {
    if (s_static_ready) return 1;

    VkAttachmentDescription attachment = {0};
    attachment.format = VK_FORMAT_R8G8B8A8_UNORM;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachment.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    VkAttachmentReference color_ref = {
        0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL
    };
    VkSubpassDescription subpass = {0};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color_ref;

    VkSubpassDependency deps[2] = {0};
    deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    deps[0].dstSubpass = 0;
    deps[0].srcStageMask =
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
        VK_PIPELINE_STAGE_TRANSFER_BIT;
    deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[0].srcAccessMask =
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

    deps[1].srcSubpass = 0;
    deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[1].dstStageMask =
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
        VK_PIPELINE_STAGE_TRANSFER_BIT;
    deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[1].dstAccessMask =
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;

    VkRenderPassCreateInfo rp = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
    rp.attachmentCount = 1;
    rp.pAttachments = &attachment;
    rp.subpassCount = 1;
    rp.pSubpasses = &subpass;
    rp.dependencyCount = 2;
    rp.pDependencies = deps;
    POST_VK_CHECK(vkCreateRenderPass(s_device, &rp, NULL, &s_render_pass));

    VkDescriptorSetLayoutBinding bindings[2] = {0};
    for (uint32_t i = 0; i < 2; i++) {
        bindings[i].binding = i;
        bindings[i].descriptorType =
            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    VkDescriptorSetLayoutCreateInfo dsl = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO
    };
    dsl.bindingCount = 2;
    dsl.pBindings = bindings;
    POST_VK_CHECK(vkCreateDescriptorSetLayout(
        s_device, &dsl, NULL, &s_descriptor_layout));

    VkPushConstantRange push_range = {0};
    push_range.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    push_range.offset = 0;
    push_range.size = sizeof(SrVkPostPush);
    VkPipelineLayoutCreateInfo pl = {
        VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO
    };
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &s_descriptor_layout;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &push_range;
    POST_VK_CHECK(vkCreatePipelineLayout(
        s_device, &pl, NULL, &s_pipeline_layout));

    VkSamplerCreateInfo samp = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    samp.magFilter = VK_FILTER_LINEAR;
    samp.minFilter = VK_FILTER_LINEAR;
    samp.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samp.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samp.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samp.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    POST_VK_CHECK(vkCreateSampler(s_device, &samp, NULL, &s_sampler));

    if (!create_shader_module(
            k_post_vert_spv, sizeof(k_post_vert_spv), &s_vert_shader) ||
        !create_shader_module(
            k_post_cas_frag_spv, sizeof(k_post_cas_frag_spv), &s_cas_shader) ||
        !create_shader_module(
            k_post_bloom_extract_frag_spv,
            sizeof(k_post_bloom_extract_frag_spv),
            &s_bloom_extract_shader) ||
        !create_shader_module(
            k_post_bloom_blur_frag_spv,
            sizeof(k_post_bloom_blur_frag_spv),
            &s_bloom_blur_shader) ||
        !create_shader_module(
            k_post_bloom_combine_frag_spv,
            sizeof(k_post_bloom_combine_frag_spv),
            &s_bloom_combine_shader) ||
        !create_shader_module(
            k_post_crt_frag_spv, sizeof(k_post_crt_frag_spv), &s_crt_shader) ||
        !create_shader_module(
            k_post_lcd_frag_spv, sizeof(k_post_lcd_frag_spv), &s_lcd_shader) ||
        !create_pipeline(s_cas_shader, &s_cas_pipeline) ||
        !create_pipeline(s_bloom_extract_shader, &s_bloom_extract_pipeline) ||
        !create_pipeline(s_bloom_blur_shader, &s_bloom_blur_pipeline) ||
        !create_pipeline(s_bloom_combine_shader, &s_bloom_combine_pipeline) ||
        !create_pipeline(s_crt_shader, &s_crt_pipeline) ||
        !create_pipeline(s_lcd_shader, &s_lcd_pipeline)) {
        return 0;
    }

    s_static_ready = 1;
    return 1;
}

static uint8_t *read_spv_file(const char *path, size_t *out_size) {
    FILE *file = fopen(path, "rb");
    long file_size;
    uint8_t *bytes;
    if (!file) return NULL;
    if (fseek(file, 0, SEEK_END) != 0 ||
        (file_size = ftell(file)) < 0 ||
        (size_t)file_size > SR_POST_SPV_MAX_BYTES ||
        fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }
    bytes = (uint8_t *)malloc(file_size > 0 ? (size_t)file_size : 1u);
    if (!bytes) {
        fclose(file);
        return NULL;
    }
    if (file_size > 0 &&
        fread(bytes, 1, (size_t)file_size, file) != (size_t)file_size) {
        free(bytes);
        fclose(file);
        return NULL;
    }
    fclose(file);
    *out_size = (size_t)file_size;
    return bytes;
}

static int find_and_read_custom_spv(
    const char *name, uint8_t **out_bytes, size_t *out_size,
    char *found_path, size_t found_path_size) {
    char candidate[SR_PATH_MAX];
    char rel[SR_POST_NAME_MAX + 32];
    const char *env_dir = getenv("SR_POST_SHADER_DIR");

    snprintf(rel, sizeof(rel), "shaders/post/%s.spv", name);

    /* 1. $SR_POST_SHADER_DIR/<name>.spv */
    if (env_dir && env_dir[0]) {
        int n = snprintf(candidate, sizeof(candidate), "%s/%s.spv", env_dir, name);
        if (n > 0 && (size_t)n < sizeof(candidate)) {
            uint8_t *data = read_spv_file(candidate, out_size);
            if (data) {
                *out_bytes = data;
                snprintf(found_path, found_path_size, "%s", candidate);
                return 1;
            }
        }
    }

    /* 2. <sr_data_root>/shaders/post/<name>.spv */
    {
        char data_root[SR_PATH_MAX];
        if (sr_data_root(data_root, sizeof(data_root), NULL, 0)) {
            int n = snprintf(candidate, sizeof(candidate), "%s/%s", data_root, rel);
            if (n > 0 && (size_t)n < sizeof(candidate)) {
                uint8_t *data = read_spv_file(candidate, out_size);
                if (data) {
                    *out_bytes = data;
                    snprintf(found_path, found_path_size, "%s", candidate);
                    return 1;
                }
            }
        }
    }

    /* 3. <sr_resource_path("shaders/post/<name>.spv")> */
    if (sr_resource_path(rel, candidate, sizeof(candidate), NULL, 0)) {
        uint8_t *data = read_spv_file(candidate, out_size);
        if (data) {
            *out_bytes = data;
            snprintf(found_path, found_path_size, "%s", candidate);
            return 1;
        }
    }

    /* 4. cwd/shaders/post/<name>.spv */
    {
        uint8_t *data = read_spv_file(rel, out_size);
        if (data) {
            *out_bytes = data;
            snprintf(found_path, found_path_size, "%s", rel);
            return 1;
        }
    }

    return 0;
}

static int load_custom_passes(const SrPostChainPlan *plan) {
    destroy_custom_resources();
    for (size_t i = 0; i < plan->count; i++) {
        const SrPostPassSpec *pass = &plan->passes[i];
        uint8_t *bytes = NULL;
        size_t size = 0;
        char path[SR_PATH_MAX];
        char err[256];

        if (pass->kind != SR_POST_PASS_CUSTOM) continue;
        if (!find_and_read_custom_spv(
                pass->name, &bytes, &size, path, sizeof(path))) {
            fprintf(
                stderr,
                "sdl3vk: custom post shader '%s' not found; searched "
                "$SR_POST_SHADER_DIR, <data_root>/shaders/post, "
                "<exe_dir>/shaders/post, and ./shaders/post. Compile with: "
                "glslangValidator -V --target-env vulkan1.0 -S frag "
                "-o %s.spv %s.glsl\n",
                pass->name, pass->name, pass->name);
            destroy_custom_resources();
            return 0;
        }
        if (!sr_post_validate_spirv(bytes, size, err, sizeof(err))) {
            fprintf(
                stderr,
                "sdl3vk: custom post shader '%s' (%s) is invalid: %s. "
                "Compile with: glslangValidator -V --target-env vulkan1.0 "
                "-S frag -o %s.spv %s.glsl\n",
                pass->name, path, err, pass->name, pass->name);
            free(bytes);
            destroy_custom_resources();
            return 0;
        }
        uint32_t *aligned = (uint32_t *)malloc(size);
        if (!aligned) {
            free(bytes);
            destroy_custom_resources();
            return 0;
        }
        memcpy(aligned, bytes, size);
        free(bytes);
        if (!create_shader_module(aligned, size, &s_custom_shaders[i]) ||
            !create_pipeline(s_custom_shaders[i], &s_custom_pipelines[i])) {
            free(aligned);
            destroy_custom_resources();
            return 0;
        }
        free(aligned);
        fprintf(stderr, "sdl3vk: loaded custom post shader '%s' (%s)\n",
                pass->name, path);
    }
    s_custom_ready = 1;
    return 1;
}

static void update_set(
    VkDescriptorSet set, VkImageView view0, VkImageView view1) {
    VkDescriptorImageInfo imgs[2] = {
        { s_sampler, view0, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
        { s_sampler, view1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
    };
    VkWriteDescriptorSet writes[2] = {
        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET },
        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET },
    };
    for (uint32_t i = 0; i < 2; i++) {
        writes[i].dstSet = set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[i].pImageInfo = &imgs[i];
    }
    vkUpdateDescriptorSets(s_device, 2, writes, 0, NULL);
}

static int create_size_resources(
    uint32_t width, uint32_t height, int need_bloom) {
    const VkImageUsageFlags ping_usage =
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
        VK_IMAGE_USAGE_SAMPLED_BIT |
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
        VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    const VkImageUsageFlags bloom_usage =
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
        VK_IMAGE_USAGE_SAMPLED_BIT;

    if (!create_image(width, height, ping_usage, &s_ping[0]) ||
        !create_image(width, height, ping_usage, &s_ping[1])) {
        return 0;
    }

    s_bloom_width = width > 1u ? width / 2u : 1u;
    s_bloom_height = height > 1u ? height / 2u : 1u;
    if (need_bloom) {
        if (!create_image(
                s_bloom_width, s_bloom_height, bloom_usage, &s_bloom[0]) ||
            !create_image(
                s_bloom_width, s_bloom_height, bloom_usage, &s_bloom[1])) {
            return 0;
        }
    }

    VkDescriptorPoolSize pool_size = {
        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 12
    };
    VkDescriptorPoolCreateInfo pool_info = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO
    };
    pool_info.maxSets = 6;
    pool_info.poolSizeCount = 1;
    pool_info.pPoolSizes = &pool_size;
    POST_VK_CHECK(vkCreateDescriptorPool(
        s_device, &pool_info, NULL, &s_descriptor_pool));

    VkDescriptorSetLayout layouts[6];
    VkDescriptorSet sets[6];
    for (int i = 0; i < 6; i++) layouts[i] = s_descriptor_layout;
    VkDescriptorSetAllocateInfo alloc = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO
    };
    alloc.descriptorPool = s_descriptor_pool;
    alloc.descriptorSetCount = need_bloom ? 6u : 2u;
    alloc.pSetLayouts = layouts;
    POST_VK_CHECK(vkAllocateDescriptorSets(s_device, &alloc, sets));

    s_ds_ping[0] = sets[0];
    s_ds_ping[1] = sets[1];
    update_set(s_ds_ping[0], s_ping[0].view, s_ping[0].view);
    update_set(s_ds_ping[1], s_ping[1].view, s_ping[1].view);

    if (need_bloom) {
        s_ds_bloom_h = sets[2];
        s_ds_bloom_v = sets[3];
        s_ds_bloom_combine[0] = sets[4];
        s_ds_bloom_combine[1] = sets[5];
        update_set(s_ds_bloom_h, s_bloom[0].view, s_bloom[0].view);
        update_set(s_ds_bloom_v, s_bloom[1].view, s_bloom[1].view);
        update_set(s_ds_bloom_combine[0], s_ping[0].view, s_bloom[0].view);
        update_set(s_ds_bloom_combine[1], s_ping[1].view, s_bloom[0].view);
    }

    s_width = width;
    s_height = height;
    s_has_bloom_images = need_bloom;
    return 1;
}

static int plans_match_passes(
    const SrPostChainPlan *a, const SrPostChainPlan *b) {
    if (a->count != b->count) return 0;
    for (size_t i = 0; i < a->count; i++) {
        if (a->passes[i].kind != b->passes[i].kind) return 0;
        if (strcmp(a->passes[i].name, b->passes[i].name) != 0) return 0;
    }
    return 1;
}

int sr_vk_post_prepare(
    VkPhysicalDevice physical_device, VkDevice device,
    VkQueue queue, uint32_t queue_family,
    VkPipelineCache pipeline_cache,
    const SrPostChainPlan *plan,
    uint32_t width, uint32_t height) {
    if (!plan || plan->count == 0) return 1;
    if (!physical_device || !device || !queue || !width || !height) {
        fprintf(stderr, "sdl3vk: invalid post-processing configuration\n");
        return 0;
    }

    if (plan->uses_smaa &&
        !sr_vk_smaa_prepare(
            physical_device, device, queue, queue_family,
            pipeline_cache, width, height)) {
        return 0;
    }

    if (!plan->has_non_smaa) {
        s_plan = *plan;
        s_plan_valid = 1;
        return 1;
    }

    if (s_device && s_device != device)
        sr_vk_post_shutdown();

    if (!s_device) {
        if (!sr_vk_post_supported(physical_device)) {
            fprintf(
                stderr,
                "sdl3vk: post-processing required Vulkan image formats are "
                "unsupported\n");
            return 0;
        }
        s_physical_device = physical_device;
        s_device = device;
        s_queue = queue;
        s_queue_family = queue_family;
        s_pipeline_cache = pipeline_cache;
    }

    if (!create_static_resources()) {
        sr_vk_post_shutdown();
        return 0;
    }

    if (!s_custom_ready || !s_plan_valid || !plans_match_passes(&s_plan, plan)) {
        if (s_width || s_height) {
            VkResult idle = vkDeviceWaitIdle(s_device);
            if (idle != VK_SUCCESS) {
                fprintf(stderr, "sdl3vk: post wait idle failed: %d\n", (int)idle);
                return 0;
            }
        }
        if (!load_custom_passes(plan))
            return 0;
    }

    s_plan = *plan;
    s_plan_valid = 1;

    if (s_width == width && s_height == height &&
        s_has_bloom_images == plan->uses_bloom) {
        return 1;
    }

    if (s_width || s_height) {
        VkResult idle = vkDeviceWaitIdle(s_device);
        if (idle != VK_SUCCESS) {
            fprintf(stderr, "sdl3vk: post resize wait failed: %d\n", (int)idle);
            return 0;
        }
        destroy_size_resources();
    }

    if (!create_size_resources(width, height, plan->uses_bloom)) {
        fprintf(
            stderr, "sdl3vk: cannot create %ux%u post-processing targets\n",
            width, height);
        destroy_size_resources();
        return 0;
    }

    fprintf(stderr, "sdl3vk: post-processing chain active at %ux%u (%zu pass(es))\n",
            width, height, plan->count);
    return 1;
}

static void record_fullscreen_pass(
    VkCommandBuffer cmd, SrVkPostImage *dst, uint32_t w, uint32_t h,
    VkPipeline pipeline, VkDescriptorSet descriptor,
    const SrVkPostPush *push) {
    VkRenderPassBeginInfo begin = {
        VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO
    };
    begin.renderPass = s_render_pass;
    begin.framebuffer = dst->framebuffer;
    begin.renderArea.extent.width = w;
    begin.renderArea.extent.height = h;
    vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);

    VkViewport viewport = { 0.0f, 0.0f, (float)w, (float)h, 0.0f, 1.0f };
    VkRect2D scissor = { {0, 0}, {w, h} };
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(
        cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
        s_pipeline_layout, 0, 1, &descriptor, 0, NULL);
    vkCmdPushConstants(
        cmd, s_pipeline_layout, VK_SHADER_STAGE_FRAGMENT_BIT,
        0, sizeof(*push), push);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRenderPass(cmd);
    dst->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

static void blit_to_ping0(
    VkCommandBuffer cmd, VkImage src, uint32_t src_w, uint32_t src_h) {
    transition_image(cmd, &s_ping[0], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit blit = {0};
    blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    blit.srcSubresource.layerCount = 1;
    blit.srcOffsets[1].x = (int32_t)src_w;
    blit.srcOffsets[1].y = (int32_t)src_h;
    blit.srcOffsets[1].z = 1;
    blit.dstSubresource = blit.srcSubresource;
    blit.dstOffsets[1].x = (int32_t)s_width;
    blit.dstOffsets[1].y = (int32_t)s_height;
    blit.dstOffsets[1].z = 1;
    vkCmdBlitImage(
        cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        s_ping[0].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        1, &blit, VK_FILTER_NEAREST);
    transition_image(cmd, &s_ping[0], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

static SrVkPostPush make_push(
    uint32_t w, uint32_t h, float p0, float p1, float p2, uint32_t frame) {
    SrVkPostPush push;
    push.texel_size[0] = 1.0f / (float)w;
    push.texel_size[1] = 1.0f / (float)h;
    push.texel_size[2] = (float)w;
    push.texel_size[3] = (float)h;
    push.source_size[0] = 1.0f / 480.0f;
    push.source_size[1] = 1.0f / 272.0f;
    push.source_size[2] = 480.0f;
    push.source_size[3] = 272.0f;
    push.params[0] = p0;
    push.params[1] = p1;
    push.params[2] = p2;
    push.params[3] = (float)frame;
    return push;
}

VkImage sr_vk_post_record(
    VkCommandBuffer cmd, VkImage source,
    uint32_t source_width, uint32_t source_height,
    uint32_t frame_index) {
    if (!cmd || !source || !source_width || !source_height || !s_plan_valid)
        return VK_NULL_HANDLE;

    if (!s_plan.has_non_smaa) {
        if (!s_plan.uses_smaa) return source;
        return sr_vk_smaa_record(cmd, source, source_width, source_height);
    }

    if (!s_width || !s_height) return VK_NULL_HANDLE;

    VkImage current_img = source;
    uint32_t current_w = source_width;
    uint32_t current_h = source_height;
    int in_ping = -1;

    for (size_t i = 0; i < s_plan.count; i++) {
        const SrPostPassSpec *pass = &s_plan.passes[i];
        if (pass->kind == SR_POST_PASS_SMAA) {
            if (in_ping >= 0) {
                transition_image(
                    cmd, &s_ping[in_ping],
                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
                current_img = s_ping[in_ping].image;
                current_w = s_width;
                current_h = s_height;
                in_ping = -1;
            }
            current_img = sr_vk_smaa_record(
                cmd, current_img, current_w, current_h);
            if (!current_img) return VK_NULL_HANDLE;
            current_w = s_width;
            current_h = s_height;
            continue;
        }

        if (in_ping < 0) {
            blit_to_ping0(cmd, current_img, current_w, current_h);
            in_ping = 0;
        }

        int dst_idx = 1 - in_ping;
        if (pass->kind == SR_POST_PASS_BLOOM) {
            SrVkPostPush ext_push = make_push(
                s_bloom_width, s_bloom_height,
                s_plan.bloom_strength, s_plan.bloom_threshold,
                0.0f, frame_index);
            record_fullscreen_pass(
                cmd, &s_bloom[0], s_bloom_width, s_bloom_height,
                s_bloom_extract_pipeline, s_ds_ping[in_ping], &ext_push);

            SrVkPostPush h_push = make_push(
                s_bloom_width, s_bloom_height, 1.0f, 0.0f, 0.0f, frame_index);
            record_fullscreen_pass(
                cmd, &s_bloom[1], s_bloom_width, s_bloom_height,
                s_bloom_blur_pipeline, s_ds_bloom_h, &h_push);

            SrVkPostPush v_push = make_push(
                s_bloom_width, s_bloom_height, 0.0f, 1.0f, 0.0f, frame_index);
            record_fullscreen_pass(
                cmd, &s_bloom[0], s_bloom_width, s_bloom_height,
                s_bloom_blur_pipeline, s_ds_bloom_v, &v_push);

            SrVkPostPush comb_push = make_push(
                s_width, s_height,
                s_plan.bloom_strength, s_plan.bloom_threshold,
                0.0f, frame_index);
            record_fullscreen_pass(
                cmd, &s_ping[dst_idx], s_width, s_height,
                s_bloom_combine_pipeline,
                s_ds_bloom_combine[in_ping], &comb_push);
        } else {
            VkPipeline pipe = VK_NULL_HANDLE;
            float primary = 0.0f;
            float secondary = 0.0f;
            switch (pass->kind) {
                case SR_POST_PASS_CAS:
                    pipe = s_cas_pipeline;
                    primary = s_plan.cas_sharpness;
                    break;
                case SR_POST_PASS_CRT:
                    pipe = s_crt_pipeline;
                    primary = s_plan.crt_strength;
                    break;
                case SR_POST_PASS_LCD:
                    pipe = s_lcd_pipeline;
                    primary = s_plan.lcd_strength;
                    break;
                case SR_POST_PASS_CUSTOM:
                    pipe = s_custom_pipelines[i];
                    primary = 1.0f;
                    break;
                default:
                    return VK_NULL_HANDLE;
            }
            if (!pipe) return VK_NULL_HANDLE;
            SrVkPostPush push = make_push(
                s_width, s_height, primary, secondary, 0.0f, frame_index);
            record_fullscreen_pass(
                cmd, &s_ping[dst_idx], s_width, s_height,
                pipe, s_ds_ping[in_ping], &push);
        }
        in_ping = dst_idx;
        current_img = s_ping[in_ping].image;
        current_w = s_width;
        current_h = s_height;
    }

    if (in_ping >= 0) {
        transition_image(
            cmd, &s_ping[in_ping], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        current_img = s_ping[in_ping].image;
    }
    return current_img;
}

void sr_vk_post_shutdown(void) {
    if (!s_device) return;
    destroy_size_resources();
    destroy_custom_resources();
    if (s_cas_pipeline)
        vkDestroyPipeline(s_device, s_cas_pipeline, NULL);
    if (s_bloom_extract_pipeline)
        vkDestroyPipeline(s_device, s_bloom_extract_pipeline, NULL);
    if (s_bloom_blur_pipeline)
        vkDestroyPipeline(s_device, s_bloom_blur_pipeline, NULL);
    if (s_bloom_combine_pipeline)
        vkDestroyPipeline(s_device, s_bloom_combine_pipeline, NULL);
    if (s_crt_pipeline)
        vkDestroyPipeline(s_device, s_crt_pipeline, NULL);
    if (s_lcd_pipeline)
        vkDestroyPipeline(s_device, s_lcd_pipeline, NULL);
    if (s_vert_shader)
        vkDestroyShaderModule(s_device, s_vert_shader, NULL);
    if (s_cas_shader)
        vkDestroyShaderModule(s_device, s_cas_shader, NULL);
    if (s_bloom_extract_shader)
        vkDestroyShaderModule(s_device, s_bloom_extract_shader, NULL);
    if (s_bloom_blur_shader)
        vkDestroyShaderModule(s_device, s_bloom_blur_shader, NULL);
    if (s_bloom_combine_shader)
        vkDestroyShaderModule(s_device, s_bloom_combine_shader, NULL);
    if (s_crt_shader)
        vkDestroyShaderModule(s_device, s_crt_shader, NULL);
    if (s_lcd_shader)
        vkDestroyShaderModule(s_device, s_lcd_shader, NULL);
    if (s_sampler)
        vkDestroySampler(s_device, s_sampler, NULL);
    if (s_pipeline_layout)
        vkDestroyPipelineLayout(s_device, s_pipeline_layout, NULL);
    if (s_descriptor_layout)
        vkDestroyDescriptorSetLayout(s_device, s_descriptor_layout, NULL);
    if (s_render_pass)
        vkDestroyRenderPass(s_device, s_render_pass, NULL);

    s_physical_device = VK_NULL_HANDLE;
    s_device = VK_NULL_HANDLE;
    s_queue = VK_NULL_HANDLE;
    s_queue_family = 0;
    s_pipeline_cache = VK_NULL_HANDLE;
    memset(&s_plan, 0, sizeof(s_plan));
    s_plan_valid = 0;
    s_static_ready = 0;
    s_custom_ready = 0;
    s_width = 0;
    s_height = 0;
    s_bloom_width = 0;
    s_bloom_height = 0;
    s_has_bloom_images = 0;
    s_render_pass = VK_NULL_HANDLE;
    s_descriptor_layout = VK_NULL_HANDLE;
    s_pipeline_layout = VK_NULL_HANDLE;
    s_sampler = VK_NULL_HANDLE;
    s_vert_shader = VK_NULL_HANDLE;
    s_cas_shader = VK_NULL_HANDLE;
    s_bloom_extract_shader = VK_NULL_HANDLE;
    s_bloom_blur_shader = VK_NULL_HANDLE;
    s_bloom_combine_shader = VK_NULL_HANDLE;
    s_crt_shader = VK_NULL_HANDLE;
    s_lcd_shader = VK_NULL_HANDLE;
    s_cas_pipeline = VK_NULL_HANDLE;
    s_bloom_extract_pipeline = VK_NULL_HANDLE;
    s_bloom_blur_pipeline = VK_NULL_HANDLE;
    s_bloom_combine_pipeline = VK_NULL_HANDLE;
    s_crt_pipeline = VK_NULL_HANDLE;
    s_lcd_pipeline = VK_NULL_HANDLE;
}
