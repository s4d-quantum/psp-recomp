#ifndef SR_SDL3VK_IMGUI_VK_H
#define SR_SDL3VK_IMGUI_VK_H

#include "../settings_overlay_state.h"

#include <SDL3/SDL.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SrVkImguiInitInfo {
    SDL_Window *window;
    VkInstance instance;
    VkPhysicalDevice physical_device;
    VkDevice device;
    uint32_t queue_family;
    VkQueue queue;
    VkPipelineCache pipeline_cache;
    VkFormat swap_format;
    VkExtent2D swap_extent;
    const VkImage *swap_images;
    uint32_t swap_image_count;
} SrVkImguiInitInfo;

typedef struct SrVkImguiFrameInfo {
    int smaa_supported;
    int post_supported;
    int gamepad_connected;
    int is_fullscreen;
    int can_save_config;
    uint32_t swap_width;
    uint32_t swap_height;
    uint32_t source_width;
    uint32_t source_height;
    double last_gpu_ms;
    const char *graphics_config_path;
    const char *input_config_path;
} SrVkImguiFrameInfo;

typedef struct SrVkImguiActions {
    int live_changed;
    int save_requested;
    int reset_requested;
    int toggle_fullscreen;
    int close_requested;
} SrVkImguiActions;

typedef struct SrVkImguiStats {
    uint64_t frames_rendered;
    uint32_t last_draw_verts;
    uint32_t last_draw_indices;
} SrVkImguiStats;

#ifdef SR_SDL3VK_IMGUI
int sr_vk_imgui_init(const SrVkImguiInitInfo *info);
int sr_vk_imgui_is_initialized(void);
void sr_vk_imgui_process_event(const SDL_Event *event);
int sr_vk_imgui_want_capture_keyboard(void);
int sr_vk_imgui_want_capture_mouse(void);
void sr_vk_imgui_release_swapchain(void);
int sr_vk_imgui_rebuild_swapchain(
    VkFormat swap_format, VkExtent2D swap_extent,
    const VkImage *swap_images, uint32_t swap_image_count);
int sr_vk_imgui_build_frame(
    SrSettingsOverlayState *state, const SrVkImguiFrameInfo *info,
    SrVkImguiActions *actions);
int sr_vk_imgui_record(VkCommandBuffer cmd, uint32_t swap_image_index);
void sr_vk_imgui_get_stats(SrVkImguiStats *out);
void sr_vk_imgui_shutdown(void);
#else
static inline int sr_vk_imgui_init(const SrVkImguiInitInfo *info) {
    (void)info;
    return 0;
}
static inline int sr_vk_imgui_is_initialized(void) { return 0; }
static inline void sr_vk_imgui_process_event(const SDL_Event *event) { (void)event; }
static inline int sr_vk_imgui_want_capture_keyboard(void) { return 0; }
static inline int sr_vk_imgui_want_capture_mouse(void) { return 0; }
static inline void sr_vk_imgui_release_swapchain(void) {}
static inline int sr_vk_imgui_rebuild_swapchain(
    VkFormat swap_format, VkExtent2D swap_extent,
    const VkImage *swap_images, uint32_t swap_image_count) {
    (void)swap_format;
    (void)swap_extent;
    (void)swap_images;
    (void)swap_image_count;
    return 1;
}
static inline int sr_vk_imgui_build_frame(
    SrSettingsOverlayState *state, const SrVkImguiFrameInfo *info,
    SrVkImguiActions *actions) {
    (void)state;
    (void)info;
    if (actions) {
        actions->live_changed = 0;
        actions->save_requested = 0;
        actions->reset_requested = 0;
        actions->toggle_fullscreen = 0;
        actions->close_requested = 0;
    }
    return 0;
}
static inline int sr_vk_imgui_record(
    VkCommandBuffer cmd, uint32_t swap_image_index) {
    (void)cmd;
    (void)swap_image_index;
    return 0;
}
static inline void sr_vk_imgui_get_stats(SrVkImguiStats *out) {
    if (out) {
        out->frames_rendered = 0;
        out->last_draw_verts = 0;
        out->last_draw_indices = 0;
    }
}
static inline void sr_vk_imgui_shutdown(void) {}
#endif

#ifdef __cplusplus
}
#endif

#endif
