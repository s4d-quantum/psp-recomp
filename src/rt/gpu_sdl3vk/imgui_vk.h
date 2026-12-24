#ifndef SR_SDL3VK_IMGUI_VK_H
#define SR_SDL3VK_IMGUI_VK_H

#include "../input_bind.h"
#include "../save_host.h"
#include "../save_picker.h"
#include "../settings_overlay_state.h"

#include <SDL3/SDL.h>
#include <stdint.h>
#include <string.h>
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
    const char *gamepad_name;
    const SrInputConfig *input;     /* the bindings in use */
    const SrInputCapture *rebind;   /* active while waiting for a press */
    int is_fullscreen;
    int can_save_config;
    uint32_t swap_width;
    uint32_t swap_height;
    uint32_t source_width;
    uint32_t source_height;
    double last_gpu_ms;
    const char *graphics_config_path;
    const char *input_config_path;
    const SrSavePicker *save_picker; /* the open slot list, or NULL */
    const SrSaveView *saves;         /* for the settings panel, or NULL */
} SrVkImguiFrameInfo;

typedef struct SrVkImguiActions {
    int live_changed;
    int save_requested;
    int reset_requested;
    int toggle_fullscreen;
    int close_requested;
    int input_changed;      /* use and save input */
    SrInputConfig input;
    SrInputCapture rebind;  /* active: start this capture */
    int collect_diagnostics;
    int saves_select;   /* index + 1 */
    int saves_restore;  /* backup index + 1 */
    int picker_choose;  /* index + 1 */
    int picker_answer;  /* 1 yes, 2 no */
    int picker_cancel;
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
/* The controller that moves through the settings, or NULL. */
void sr_vk_imgui_set_gamepad(SDL_Gamepad *pad);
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
static inline void sr_vk_imgui_set_gamepad(SDL_Gamepad *pad) { (void)pad; }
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
        memset(actions, 0, sizeof(*actions));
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
