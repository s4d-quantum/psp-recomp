/* SDL3 + Vulkan window, input, device, and presentation backend.
 *
 * Software frames use a persistently mapped upload buffer. The Vulkan GE backend can
 * instead present its persistent target directly. Both paths blit the visible 480x272
 * region into an aspect-correct swapchain rectangle. Input (keyboard + gamepads) comes
 * from SDL3 and maps to the same PSP sceCtrl bits as the other presenters.
 *
 * Deliberately single-frame-in-flight (fence after submit): presentation cost is trivial
 * and it keeps swapchain recreation and shutdown simple while the architecture settles.
 *
 * AI disclosure: this renderer is an original implementation (it does not reuse PPSSPP's
 * GPU) written with substantial assistance from an LLM (Anthropic Claude). See CREDITS.md.
 * GPLv2+: it consumes ge.c, whose GE semantics are derived from PPSSPP. */

#ifdef __APPLE__
#define VK_ENABLE_BETA_EXTENSIONS
#endif

#include "sdl3vk.h"
#include "ge_gpu.h"
#include "imgui_vk.h"
#include "pipeline_cache_vk.h"
#include "post_vk.h"
#include "present_cache.h"
#include "present_layout.h"
#include "../audio.h"
#include "../button_icons.h"
#include "../diagnostics.h"
#include "../host_lifecycle.h"
#include "../input_config.h"
#include "../input_sdl.h"
#include "../graphics_config.h"
#include "../platform.h"
#include "../recomp.h"
#include "../pointer_input.h"
#include "../save_host.h"
#include "../savedata.h"
#include "../settings_overlay_state.h"
#include "../widescreen.h"
#include "../settings_path.h"
#include "../window_mode.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <vulkan/vulkan.h>

/* vulkan_beta.h is only included on Apple; the name is still needed for the
 * availability check, which simply never matches elsewhere. */
#ifndef VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME
#define VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME "VK_KHR_portability_subset"
#endif

#include "smaa_vk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PSP_W 480
#define PSP_H 272
#define VULKAN_PIPELINE_CACHE_SCHEMA 1u

static SDL_Window      *s_win;
#define MAX_GAMEPADS 8
static SDL_Gamepad     *s_pads[MAX_GAMEPADS];   /* every connected one */
static SDL_Gamepad     *s_pad;                  /* the one used last */
static VkInstance       s_inst;
static VkSurfaceKHR     s_surf;
static VkPhysicalDevice s_pdev;
static VkDevice         s_dev;
static uint32_t         s_qfam;
static int              s_bc_supported;
static VkQueue          s_queue;
static VkCommandPool    s_pool;
static VkCommandBuffer  s_cmd;
static VkFence          s_fence;
static VkSemaphore      s_sem_acq, s_sem_done[8];
static VkDebugUtilsMessengerEXT s_debug_messenger;
static SrVkPipelineCache s_pipeline_cache;

static VkSwapchainKHR s_swap;
static VkFormat       s_swap_fmt;
static VkExtent2D     s_swap_ext;
static uint32_t       s_swap_n;
static VkImage        s_swap_img[8];

static VkBuffer        s_staging;
static VkDeviceMemory  s_staging_mem;
static void           *s_staging_map;
static VkImage         s_fbimg;
static VkDeviceMemory  s_fbimg_mem;
static VkQueryPool     s_timestamp_pool;
static uint32_t        s_timestamp_bits;
static float           s_timestamp_period;
static uint64_t        s_gpu_flip;
static uint64_t        s_last_gpu_flip;
static double          s_last_gpu_ms = -1.0;

enum { CAPTURE_PATH_COUNT = 2 };
static char             s_capture_path[CAPTURE_PATH_COUNT][SR_PATH_MAX];
static int              s_capture_count;
static VkBuffer         s_capture_buffer;
static VkDeviceMemory   s_capture_memory;
static void            *s_capture_map;
static VkDeviceSize     s_capture_size;
static uint64_t         s_host_upload_bytes;
static uint64_t         s_host_readback_bytes;

static uint32_t s_buttons;
static uint8_t  s_lx = 128, s_ly = 128;
static int      s_pad_present;
static int      s_pad_muted;       /* the settings had the pad: hidden from the game until let go */
static SrInputCapture s_rebind;
static SrVkPresentCache s_present_cache;
static uint64_t s_present_reused;
static int s_present_repeats;
static int s_save_picker_shown;
static int s_capture_window;   /* SR_CAPTURE_WINDOW=1: captures show the window, with the overlays */
static SrPostChainPlan s_post_plan;
static int s_post_enabled;
static uint32_t s_post_width;
static uint32_t s_post_height;
static SrSettingsOverlayState s_overlay;
static int s_smaa_supported;
static int s_post_supported;
static int s_overlay_start_open;
static SrHostLifecycle s_lifecycle;
static SDL_AtomicInt s_system_suspended;
static SDL_AtomicInt s_system_suspend_requested;
static SDL_AtomicInt s_system_resume_requested;
static SDL_AtomicInt s_terminate_requested;
static SDL_AtomicInt s_low_memory_requested;
static int s_event_watch_installed;

#define VK_TRY(expr) do { VkResult vr_ = (expr); if (vr_ != VK_SUCCESS) { \
    fprintf(stderr, "sdl3vk: %s failed: %d\n", #expr, (int)vr_); return 0; } } while (0)

static VKAPI_ATTR VkBool32 VKAPI_CALL validation_message(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT type,
    const VkDebugUtilsMessengerCallbackDataEXT *data,
    void *user) {
    const char *level =
        severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? "error" :
        severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT ? "warning" :
        "info";
    (void)type;
    (void)user;
    fprintf(
        stderr, "sdl3vk validation %s: %s\n",
        level, data && data->pMessage ? data->pMessage : "(no message)");
    return VK_FALSE;
}

static int validation_layer_available(void) {
    uint32_t count = 0;
    if (vkEnumerateInstanceLayerProperties(&count, NULL) != VK_SUCCESS)
        return 0;
    VkLayerProperties *properties =
        (VkLayerProperties *)malloc(count * sizeof(*properties));
    if (!properties) return 0;
    int found = 0;
    if (vkEnumerateInstanceLayerProperties(&count, properties) ==
        VK_SUCCESS) {
        for (uint32_t i = 0; i < count; i++) {
            if (strcmp(
                    properties[i].layerName,
                    "VK_LAYER_KHRONOS_validation") == 0) {
                found = 1;
                break;
            }
        }
    }
    free(properties);
    return found;
}

static int instance_extension_available(const char *name) {
    uint32_t count = 0;
    if (vkEnumerateInstanceExtensionProperties(NULL, &count, NULL) !=
        VK_SUCCESS) {
        return 0;
    }
    VkExtensionProperties *properties =
        (VkExtensionProperties *)malloc(count * sizeof(*properties));
    if (!properties) return 0;
    int found = 0;
    if (vkEnumerateInstanceExtensionProperties(
            NULL, &count, properties) == VK_SUCCESS) {
        for (uint32_t i = 0; i < count; i++) {
            if (strcmp(properties[i].extensionName, name) == 0) {
                found = 1;
                break;
            }
        }
    }
    free(properties);
    return found;
}

static int device_extension_available(
    VkPhysicalDevice device, const char *name) {
    uint32_t count = 0;
    if (vkEnumerateDeviceExtensionProperties(
            device, NULL, &count, NULL) != VK_SUCCESS) {
        return 0;
    }
    VkExtensionProperties *properties =
        (VkExtensionProperties *)malloc(count * sizeof(*properties));
    if (!properties) return 0;
    int found = 0;
    if (vkEnumerateDeviceExtensionProperties(
            device, NULL, &count, properties) == VK_SUCCESS) {
        for (uint32_t i = 0; i < count; i++) {
            if (strcmp(properties[i].extensionName, name) == 0) {
                found = 1;
                break;
            }
        }
    }
    free(properties);
    return found;
}

static VkDebugUtilsMessengerCreateInfoEXT validation_create_info(void) {
    VkDebugUtilsMessengerCreateInfoEXT info = {
        VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT
    };
    info.messageSeverity =
        VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
        VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    info.messageType =
        VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
        VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
        VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    info.pfnUserCallback = validation_message;
    return info;
}

static uint32_t find_mem_type(uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(s_pdev, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want)
            return i;
    return UINT32_MAX;
}

static void destroy_capture_buffer(void) {
    if (s_capture_map)
        vkUnmapMemory(s_dev, s_capture_memory);
    s_capture_map = NULL;
    if (s_capture_buffer)
        vkDestroyBuffer(s_dev, s_capture_buffer, NULL);
    s_capture_buffer = VK_NULL_HANDLE;
    if (s_capture_memory)
        vkFreeMemory(s_dev, s_capture_memory, NULL);
    s_capture_memory = VK_NULL_HANDLE;
    s_capture_size = 0;
}

static int ensure_capture_buffer(VkDeviceSize size) {
    if (s_capture_buffer && s_capture_size >= size)
        return 1;

    destroy_capture_buffer();
    VkBufferCreateInfo buffer_info = {
        VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO
    };
    buffer_info.size = size;
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkResult result = vkCreateBuffer(
        s_dev, &buffer_info, NULL, &s_capture_buffer);
    if (result != VK_SUCCESS) {
        fprintf(
            stderr, "sdl3vk: vkCreateBuffer(capture) failed: %d\n",
            (int)result);
        return 0;
    }

    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(
        s_dev, s_capture_buffer, &requirements);
    uint32_t memory_type = find_mem_type(
        requirements.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (memory_type == UINT32_MAX) {
        fprintf(stderr, "sdl3vk: no host-visible capture memory type\n");
        destroy_capture_buffer();
        return 0;
    }

    VkMemoryAllocateInfo allocation = {
        VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO
    };
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = memory_type;
    result = vkAllocateMemory(
        s_dev, &allocation, NULL, &s_capture_memory);
    if (result == VK_SUCCESS)
        result = vkBindBufferMemory(
            s_dev, s_capture_buffer, s_capture_memory, 0);
    if (result == VK_SUCCESS)
        result = vkMapMemory(
            s_dev, s_capture_memory, 0, VK_WHOLE_SIZE, 0,
            &s_capture_map);
    if (result != VK_SUCCESS) {
        fprintf(
            stderr, "sdl3vk: preparing capture buffer failed: %d\n",
            (int)result);
        destroy_capture_buffer();
        return 0;
    }
    s_capture_size = requirements.size;
    return 1;
}

static int write_capture(
    const char *path, uint32_t source_width,
    const SrVkCaptureLayout *layout, int bgra) {
    FILE *file = fopen(path, "wb");
    if (!file) {
        fprintf(stderr, "sdl3vk: cannot open capture %s\n", path);
        return 0;
    }
    if (fprintf(
            file, "P6\n%u %u\n255\n",
            layout->width, layout->height) < 0) {
        fprintf(stderr, "sdl3vk: cannot write capture header %s\n", path);
        fclose(file);
        return 0;
    }

    size_t row_size = (size_t)layout->width * 3u;
    uint8_t *row = (uint8_t *)malloc(row_size);
    if (!row) {
        fprintf(stderr, "sdl3vk: cannot allocate capture row\n");
        fclose(file);
        return 0;
    }
    const uint8_t *pixels = (const uint8_t *)s_capture_map;
    int ok = 1;
    for (uint32_t y = 0; y < layout->height; y++) {
        uint32_t source_y = layout->source_step
            ? (y * layout->source_step + layout->sample_offset)
            : (uint32_t)(((uint64_t)y * layout->sample_offset +
                          layout->sample_offset / 2u) / layout->height);
        const uint8_t *source =
            pixels + (size_t)source_y * source_width * 4u;
        for (uint32_t x = 0; x < layout->width; x++) {
            uint32_t source_x = layout->source_step
                ? (x * layout->source_step + layout->sample_offset)
                : (uint32_t)(((uint64_t)x * source_width +
                              source_width / 2u) / layout->width);
            row[x * 3u] =
                source[source_x * 4u + (bgra ? 2u : 0u)];
            row[x * 3u + 1u] = source[source_x * 4u + 1u];
            row[x * 3u + 2u] =
                source[source_x * 4u + (bgra ? 0u : 2u)];
        }
        if (fwrite(row, 1, row_size, file) != row_size) {
            ok = 0;
            break;
        }
    }
    free(row);
    if (fclose(file) != 0)
        ok = 0;
    if (!ok)
        fprintf(stderr, "sdl3vk: cannot write capture %s\n", path);
    return ok;
}

/* ---- swapchain ---------------------------------------------------------------------- */

static void destroy_swapchain(void) {
    sr_vk_imgui_release_swapchain();
    if (s_swap) { vkDestroySwapchainKHR(s_dev, s_swap, NULL); s_swap = VK_NULL_HANDLE; }
}

static int create_swapchain(void) {
    VkSurfaceCapabilitiesKHR caps;
    VK_TRY(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(s_pdev, s_surf, &caps));

    /* Prefer BGRA8 UNORM (matches the framebuffer byte order); fall back to whatever the
     * surface offers first. */
    uint32_t nf = 0;
    VK_TRY(vkGetPhysicalDeviceSurfaceFormatsKHR(
        s_pdev, s_surf, &nf, NULL));
    if (!nf) {
        fprintf(stderr, "sdl3vk: surface exposes no formats\n");
        return 0;
    }
    VkSurfaceFormatKHR *fmts =
        (VkSurfaceFormatKHR *)malloc(nf * sizeof(*fmts));
    if (!fmts) {
        fprintf(stderr, "sdl3vk: cannot allocate surface formats\n");
        return 0;
    }
    VkResult format_result =
        vkGetPhysicalDeviceSurfaceFormatsKHR(
            s_pdev, s_surf, &nf, fmts);
    if (format_result != VK_SUCCESS) {
        fprintf(
            stderr,
            "sdl3vk: vkGetPhysicalDeviceSurfaceFormatsKHR failed: %d\n",
            (int)format_result);
        free(fmts);
        return 0;
    }
    VkSurfaceFormatKHR pick = fmts[0];
    for (uint32_t i = 0; i < nf; i++)
        if (fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM) { pick = fmts[i]; break; }
    free(fmts);
    s_swap_fmt = pick.format;

    VkExtent2D ext = caps.currentExtent;
    if (ext.width == UINT32_MAX) {   /* surface lets us choose: use the window pixel size */
        int w = 0, h = 0;
        SDL_GetWindowSizeInPixels(s_win, &w, &h);
        ext.width  = (uint32_t)w;  ext.height = (uint32_t)h;
    }
    if (ext.width  < caps.minImageExtent.width)  ext.width  = caps.minImageExtent.width;
    if (ext.width  > caps.maxImageExtent.width)  ext.width  = caps.maxImageExtent.width;
    if (ext.height < caps.minImageExtent.height) ext.height = caps.minImageExtent.height;
    if (ext.height > caps.maxImageExtent.height) ext.height = caps.maxImageExtent.height;
    if (ext.width == 0 || ext.height == 0) return 0;   /* minimized: keep old swapchain */
    s_swap_ext = ext;

    uint32_t n = caps.minImageCount + 1;
    if (caps.maxImageCount && n > caps.maxImageCount) n = caps.maxImageCount;

    VkSwapchainKHR old = s_swap;
    VkSwapchainCreateInfoKHR sci = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
    sci.surface          = s_surf;
    sci.minImageCount    = n;
    sci.imageFormat      = pick.format;
    sci.imageColorSpace  = pick.colorSpace;
    sci.imageExtent      = ext;
    sci.imageArrayLayers = 1;
    sci.imageUsage       = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (s_capture_window) {
        if (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) {
            sci.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        } else {
            fprintf(stderr, "sdl3vk: this surface has no window captures\n");
            s_capture_window = 0;
        }
    }
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform     = caps.currentTransform;
    sci.compositeAlpha   = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    /* Game speed is paced by the scheduler's vblank clock (sched.c vblank_pace), not by
     * presentation. MAILBOX (no tearing, never blocks) avoids beating against the monitor
     * refresh; FIFO is the mandated fallback. */
    sci.presentMode      = VK_PRESENT_MODE_FIFO_KHR;
    {
        VkPresentModeKHR pm[8]; uint32_t npm = 8;
        if (vkGetPhysicalDeviceSurfacePresentModesKHR(s_pdev, s_surf, &npm, pm) >= VK_SUCCESS)
            for (uint32_t i = 0; i < npm; i++)
                if (pm[i] == VK_PRESENT_MODE_MAILBOX_KHR) { sci.presentMode = pm[i]; break; }
    }
    sci.clipped          = VK_TRUE;
    sci.oldSwapchain     = old;
    VK_TRY(vkCreateSwapchainKHR(s_dev, &sci, NULL, &s_swap));
    sr_vk_imgui_release_swapchain();
    if (old) vkDestroySwapchainKHR(s_dev, old, NULL);

    s_swap_n = 8;
    VK_TRY(vkGetSwapchainImagesKHR(s_dev, s_swap, &s_swap_n, s_swap_img));
    sr_widescreen_set_output_extent(s_swap_ext.width, s_swap_ext.height);
    if (sr_vk_imgui_is_initialized()) {
        if (!sr_vk_imgui_rebuild_swapchain(
                s_swap_fmt, s_swap_ext, s_swap_img, s_swap_n)) {
            fprintf(stderr, "sdl3vk: imgui swapchain rebuild failed\n");
        }
    }
    return 1;
}

/* Dear ImGui starts when something is first shown with it. */
static int ensure_imgui(void) {
    if (!s_dev) return 0;
    if (sr_vk_imgui_is_initialized()) return 1;
    SrVkImguiInitInfo info = {0};
    info.window = s_win;
    info.instance = s_inst;
    info.physical_device = s_pdev;
    info.device = s_dev;
    info.queue_family = s_qfam;
    info.queue = s_queue;
    info.pipeline_cache = s_pipeline_cache.handle;
    info.swap_format = s_swap_fmt;
    info.swap_extent = s_swap_ext;
    info.swap_images = s_swap_img;
    info.swap_image_count = s_swap_n;
    return sr_vk_imgui_init(&info);
}

int sdl3vk_draws_overlay(void) {
    return ensure_imgui();
}

static void log_window_metrics(const char *reason) {
    int logical_width = 0;
    int logical_height = 0;
    int pixel_width = 0;
    int pixel_height = 0;
    SDL_GetWindowSize(s_win, &logical_width, &logical_height);
    SDL_GetWindowSizeInPixels(s_win, &pixel_width, &pixel_height);
    fprintf(
        stderr,
        "sdl3vk: window %s logical=%dx%d drawable=%dx%d density=%.2f\n",
        reason, logical_width, logical_height, pixel_width, pixel_height,
        (double)SDL_GetWindowPixelDensity(s_win));
}

static bool SDLCALL lifecycle_event_watch(
    void *userdata, SDL_Event *event) {
    (void)userdata;
    if (!event) return true;
    switch (event->type) {
    case SDL_EVENT_TERMINATING:
        SDL_SetAtomicInt(&s_terminate_requested, 1);
        break;
    case SDL_EVENT_LOW_MEMORY:
        SDL_SetAtomicInt(&s_low_memory_requested, 1);
        break;
    case SDL_EVENT_WILL_ENTER_BACKGROUND:
    case SDL_EVENT_DID_ENTER_BACKGROUND:
        sdl3vk_set_system_suspended(1);
        break;
    case SDL_EVENT_WILL_ENTER_FOREGROUND:
    case SDL_EVENT_DID_ENTER_FOREGROUND:
        sdl3vk_set_system_suspended(0);
        break;
    default:
        break;
    }
    return true;
}

void sdl3vk_set_system_suspended(int suspended) {
    suspended = suspended != 0;
    SDL_SetAtomicInt(
        &s_system_suspended, suspended);
    SDL_SetAtomicInt(
        suspended
            ? &s_system_suspend_requested
            : &s_system_resume_requested,
        1);
}

static void clear_input_state(void) {
    s_buttons = 0;
    sr_pointer_host_clear();
    s_lx = 128;
    s_ly = 128;
    sr_input_gamepad_disconnected();
}

static void apply_lifecycle_actions(
    uint32_t actions, int *redraw) {
    if (actions & SR_HOST_ACTION_CLEAR_INPUT)
        clear_input_state();
    if (actions & SR_HOST_ACTION_AUDIO_SUSPEND) {
        fprintf(stderr, "sdl3vk: host lifecycle suspended\n");
        sr_audio_set_suspended(1);
    }
    if (actions & SR_HOST_ACTION_REBASE_CLOCK)
        sched_host_resumed();
    if (actions & SR_HOST_ACTION_AUDIO_RESUME) {
        sr_audio_set_suspended(0);
        fprintf(stderr, "sdl3vk: host lifecycle resumed\n");
    }
    if ((actions & SR_HOST_ACTION_REDRAW) && redraw)
        *redraw = 1;
}

static void apply_lifecycle_event(
    SrHostLifecycleEvent event, int *redraw) {
    apply_lifecycle_actions(
        sr_host_lifecycle_apply(&s_lifecycle, event),
        redraw);
}

static void use_gamepad(SDL_Gamepad *pad) {
    if (pad == s_pad) return;
    s_pad = pad;
    clear_input_state();
    if (pad) sr_input_prompt_set_detected_style(sr_input_sdl_style(pad));
    sr_input_prompt_set_device(pad ? SR_INPUT_GAMEPAD : SR_INPUT_KEYBOARD);
    if (sr_vk_imgui_is_initialized()) sr_vk_imgui_set_gamepad(pad);
}

static void open_gamepad(SDL_JoystickID id) {
    int slot = -1;
    for (int i = MAX_GAMEPADS - 1; i >= 0; i--) {
        if (!s_pads[i]) slot = i;
        else if (SDL_GetGamepadID(s_pads[i]) == id) return;
    }
    if (slot < 0) return;
    SDL_Gamepad *pad = SDL_OpenGamepad(id);
    if (!pad) {
        fprintf(
            stderr, "sdl3vk: cannot open gamepad %u: %s\n",
            (unsigned)id, SDL_GetError());
        return;
    }
    s_pads[slot] = pad;
    const char *name = SDL_GetGamepadName(pad);
    fprintf(
        stderr, "sdl3vk: gamepad connected: %s (usb %04x:%04x, %s buttons)\n",
        name ? name : "unnamed gamepad",
        SDL_GetGamepadVendor(pad), SDL_GetGamepadProduct(pad),
        sr_input_style_name(sr_input_sdl_style(pad)));
    if (!s_pad) use_gamepad(pad);
}

static void open_gamepads(void) {
    int count = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&count);
    if (!ids) return;
    for (int i = 0; i < count; i++)
        open_gamepad(ids[i]);
    SDL_free(ids);
}

static void close_gamepad(SDL_JoystickID id) {
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        if (!s_pads[i] || SDL_GetGamepadID(s_pads[i]) != id) continue;
        SDL_Gamepad *pad = s_pads[i];
        s_pads[i] = NULL;
        fprintf(stderr, "sdl3vk: gamepad disconnected\n");
        if (pad == s_pad) {
            SDL_Gamepad *next = NULL;
            for (int other = 0; other < MAX_GAMEPADS && !next; other++) next = s_pads[other];
            use_gamepad(next);
        }
        SDL_CloseGamepad(pad);
    }
}

/* Whoever presses a button plays. */
static void gamepad_pressed(SDL_JoystickID id) {
    for (int i = 0; i < MAX_GAMEPADS; i++)
        if (s_pads[i] && SDL_GetGamepadID(s_pads[i]) == id) use_gamepad(s_pads[i]);
    sr_input_prompt_set_device(SR_INPUT_GAMEPAD);
}

/* SDL knows most controllers. A gamecontrollerdb.txt in the data folder, or beside the program,
 * adds others or corrects them. */
static void load_gamepad_mappings(void) {
    static const char name[] = "gamecontrollerdb.txt";
    char path[SR_PATH_MAX], error[256];
    for (int own = 0; own < 2; own++) {
        SDL_PathInfo info;
        if (!(own ? sr_data_path(name, path, sizeof(path), error, sizeof(error))
                  : sr_resource_path(name, path, sizeof(path), error, sizeof(error))) ||
            !SDL_GetPathInfo(path, &info))
            continue;
        int added = SDL_AddGamepadMappingsFromFile(path);
        if (added < 0)
            fprintf(stderr, "sdl3vk: cannot read %s: %s\n", path, SDL_GetError());
        else
            fprintf(stderr, "sdl3vk: %d controller mapping(s) from %s\n", added, path);
    }
}

/* ---- init --------------------------------------------------------------------------- */

int sdl3vk_init(const char *title) {
    const SrGraphicsConfig *graphics;
    const char *repeats = getenv("SR_GPU_PRESENT_REPEATS");
    s_present_repeats = repeats && repeats[0] && strcmp(repeats, "0") != 0;
    s_present_reused = 0;
    s_save_picker_shown = 0;
    {
        const char *window = getenv("SR_CAPTURE_WINDOW");
        s_capture_window = window && window[0] && strcmp(window, "0") != 0;
    }
    s_capture_count = 0;
    s_gpu_flip = 0;
    s_last_gpu_flip = 0;
    s_last_gpu_ms = -1.0;
    s_host_upload_bytes = 0;
    s_host_readback_bytes = 0;
    s_timestamp_bits = 0;
    s_timestamp_period = 0.0f;
    s_bc_supported = 0;
    memset(&s_post_plan, 0, sizeof(s_post_plan));
    s_post_enabled = 0;
    s_post_width = 0;
    s_post_height = 0;
    s_smaa_supported = 0;
    s_post_supported = 0;
    {
        const char *open_env = getenv("SR_OVERLAY_OPEN");
        s_overlay_start_open =
            open_env && open_env[0] && strcmp(open_env, "0") != 0;
    }
    sr_overlay_state_init(&s_overlay, NULL);
    memset(&s_pipeline_cache, 0, sizeof(s_pipeline_cache));
    sr_vk_present_invalidate(&s_present_cache);
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        fprintf(stderr, "sdl3vk: SDL_Init failed: %s\n", SDL_GetError());
        return 0;
    }
    load_gamepad_mappings();
    s_win = SDL_CreateWindow(title ? title : "PSP Recomp",
                             PSP_W * 2, PSP_H * 2,
                             SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE |
                                 SDL_WINDOW_HIGH_PIXEL_DENSITY |
                                 (sr_start_fullscreen() ? SDL_WINDOW_FULLSCREEN : 0));
    if (!s_win) {
        fprintf(stderr, "sdl3vk: SDL_CreateWindow failed: %s\n", SDL_GetError());
        return 0;
    }
    log_window_metrics("created");

    Uint32 next = 0;
    const char * const *sdl_ext = SDL_Vulkan_GetInstanceExtensions(&next);
    const char *instance_extensions[32];
    const char *validation_layers[] = {
        "VK_LAYER_KHRONOS_validation"
    };
    int validation =
        getenv("SR_VK_VALIDATION") &&
        getenv("SR_VK_VALIDATION")[0] &&
        strcmp(getenv("SR_VK_VALIDATION"), "0") != 0;
    if (next > 31) {
        fprintf(stderr, "sdl3vk: too many required instance extensions\n");
        return 0;
    }
    for (Uint32 i = 0; i < next; i++)
        instance_extensions[i] = sdl_ext[i];
    int portability =
        instance_extension_available(
            VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
    if (portability) {
        int included = 0;
        for (Uint32 i = 0; i < next; i++)
            if (strcmp(
                    instance_extensions[i],
                    VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME) == 0)
                included = 1;
        if (!included)
            instance_extensions[next++] =
                VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME;
    }
    if (validation) {
        if (!validation_layer_available()) {
            fprintf(
                stderr,
                "sdl3vk: SR_VK_VALIDATION requested but "
                "VK_LAYER_KHRONOS_validation is unavailable\n");
            return 0;
        }
        int has_debug_utils = 0;
        for (Uint32 i = 0; i < next; i++)
            if (strcmp(
                    instance_extensions[i],
                    VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == 0)
                has_debug_utils = 1;
        if (!has_debug_utils)
            instance_extensions[next++] =
                VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    }
    VkApplicationInfo ai = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    ai.pApplicationName = "psp_recomp";
    ai.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    VkDebugUtilsMessengerCreateInfoEXT debug_info =
        validation_create_info();
    ici.pApplicationInfo = &ai;
    if (portability)
        ici.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    ici.enabledExtensionCount = next;
    ici.ppEnabledExtensionNames = instance_extensions;
    if (validation) {
        ici.enabledLayerCount = 1;
        ici.ppEnabledLayerNames = validation_layers;
        ici.pNext = &debug_info;
    }
    VK_TRY(vkCreateInstance(&ici, NULL, &s_inst));
    if (validation) {
        PFN_vkCreateDebugUtilsMessengerEXT create_debug =
            (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(
                s_inst, "vkCreateDebugUtilsMessengerEXT");
        if (!create_debug ||
            create_debug(
                s_inst, &debug_info, NULL,
                &s_debug_messenger) != VK_SUCCESS) {
            fprintf(
                stderr,
                "sdl3vk: failed to create Vulkan validation messenger\n");
            return 0;
        }
        fprintf(stderr, "sdl3vk: Vulkan validation enabled\n");
    }

    if (!SDL_Vulkan_CreateSurface(s_win, s_inst, NULL, &s_surf)) {
        fprintf(stderr, "sdl3vk: SDL_Vulkan_CreateSurface failed: %s\n", SDL_GetError());
        return 0;
    }

    /* Physical device: first one with a graphics queue that can present to our surface. */
    VkPhysicalDevice devs[16]; uint32_t nd = 16;
    VK_TRY(vkEnumeratePhysicalDevices(s_inst, &nd, devs));
    s_pdev = VK_NULL_HANDLE;
    s_timestamp_bits = 0;
    for (uint32_t d = 0; d < nd && !s_pdev; d++) {
        VkQueueFamilyProperties qf[16]; uint32_t nq = 16;
        vkGetPhysicalDeviceQueueFamilyProperties(devs[d], &nq, qf);
        for (uint32_t q = 0; q < nq; q++) {
            VkBool32 can_present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(devs[d], q, s_surf, &can_present);
            if ((qf[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) && can_present) {
                s_pdev = devs[d];
                s_qfam = q;
                s_timestamp_bits = qf[q].timestampValidBits;
                break;
            }
        }
    }
    if (!s_pdev) { fprintf(stderr, "sdl3vk: no usable Vulkan device\n"); return 0; }
    {
        VkPhysicalDeviceProperties pp;
        SrGraphicsAutoCaps caps;
        SrGraphicsAutoSelection selection;
        char quality_error[256];
        int drawable_width = 0;
        int drawable_height = 0;
        vkGetPhysicalDeviceProperties(s_pdev, &pp);
        fprintf(stderr, "sdl3vk: using %s\n", pp.deviceName);
        s_timestamp_period = pp.limits.timestampPeriod;
        if (!SDL_GetWindowSizeInPixels(
                s_win, &drawable_width, &drawable_height)) {
            drawable_width = 0;
            drawable_height = 0;
        }
        graphics = sr_graphics_config_get();
        memset(&caps, 0, sizeof(caps));
        caps.device_name = pp.deviceName;
        caps.drawable_width =
            drawable_width > 0 ? (uint32_t)drawable_width : 0u;
        caps.drawable_height =
            drawable_height > 0 ? (uint32_t)drawable_height : 0u;
        caps.max_image_dimension_2d =
            pp.limits.maxImageDimension2D;
        caps.hardware_renderer =
            graphics &&
            graphics->renderer != SR_GRAPHICS_RENDERER_SOFTWARE;
        caps.smaa_supported = sr_vk_smaa_supported(s_pdev);
        if (!sr_graphics_config_resolve_auto(
                &caps, &selection,
                quality_error, sizeof(quality_error))) {
            fprintf(
                stderr, "sdl3vk: automatic quality failed: %s\n",
                quality_error);
            return 0;
        }
        graphics = sr_graphics_config_get();
        {
            char post_error[256];
            if (!sr_graphics_post_plan(
                    graphics, &s_post_plan, post_error, sizeof(post_error))) {
                fprintf(
                    stderr, "sdl3vk: invalid post_chain: %s\n", post_error);
                return 0;
            }
        }
        s_smaa_supported = caps.smaa_supported;
        s_post_supported = sr_vk_post_supported(s_pdev);
        if (s_post_plan.uses_smaa && !s_smaa_supported) {
            fprintf(
                stderr,
                "sdl3vk: SMAA required Vulkan image formats are "
                "unsupported\n");
            return 0;
        }
        if (s_post_plan.has_non_smaa && !s_post_supported) {
            fprintf(
                stderr,
                "sdl3vk: post-processing required Vulkan image formats are "
                "unsupported\n");
            return 0;
        }
        s_post_enabled = (s_post_plan.count > 0);
        sr_overlay_state_init(&s_overlay, graphics);
        {
            const char *env_post = getenv("SR_POST_CHAIN");
            if (env_post && env_post[0]) {
                if (strcmp(env_post, "off") == 0 ||
                    strcmp(env_post, "none") == 0) {
                    s_overlay.draft.post_chain[0] = '\0';
                    s_overlay.draft.anti_aliasing =
                        SR_GRAPHICS_ANTI_ALIASING_OFF;
                } else {
                    snprintf(
                        s_overlay.draft.post_chain,
                        sizeof(s_overlay.draft.post_chain),
                        "%s", env_post);
                    s_overlay.draft.anti_aliasing = s_post_plan.uses_smaa
                        ? SR_GRAPHICS_ANTI_ALIASING_SMAA
                        : SR_GRAPHICS_ANTI_ALIASING_OFF;
                }
                sr_overlay_state_sync_passes_from_config(&s_overlay);
            }
        }
        fprintf(
            stderr,
            "graphics: %s quality -> %ux internal, %ux textures, "
            "%s (%s)\n",
            sr_graphics_auto_profile_name(selection.profile),
            selection.internal_resolution,
            selection.texture_scale,
            sr_graphics_anti_aliasing_name(
                selection.anti_aliasing),
            selection.reason);
    }

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    qci.queueFamilyIndex = s_qfam;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    const char *dev_ext[2] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
    uint32_t dev_ext_count = 1;
    if (device_extension_available(
            s_pdev, VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME)) {
        dev_ext[dev_ext_count++] =
            VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME;
    }
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = dev_ext_count;
    dci.ppEnabledExtensionNames = dev_ext;
    VkPhysicalDeviceFeatures available_features;
    vkGetPhysicalDeviceFeatures(s_pdev, &available_features);
    VkPhysicalDeviceFeatures enabled_features = {0};
    int has_enabled_features = 0;
    if (available_features.textureCompressionBC) {
        enabled_features.textureCompressionBC = VK_TRUE;
        s_bc_supported = 1;
        has_enabled_features = 1;
    }
    const char *tnl_validation =
        getenv("SR_GPU_TNL_VALIDATE");
    if (tnl_validation && tnl_validation[0] &&
        strcmp(tnl_validation, "0") != 0) {
        const char *gpu_tnl = getenv("SR_GPU_TNL");
        if (!gpu_tnl || !gpu_tnl[0] ||
            strcmp(gpu_tnl, "0") == 0) {
            fprintf(
                stderr,
                "sdl3vk: SR_GPU_TNL_VALIDATE requires "
                "SR_GPU_TNL=1\n");
            return 0;
        }
        if (!available_features.vertexPipelineStoresAndAtomics) {
            fprintf(
                stderr,
                "sdl3vk: SR_GPU_TNL_VALIDATE requires "
                "vertexPipelineStoresAndAtomics\n");
            return 0;
        }
        enabled_features.vertexPipelineStoresAndAtomics = VK_TRUE;
        has_enabled_features = 1;
    }
    dci.pEnabledFeatures = has_enabled_features ? &enabled_features : NULL;
    VK_TRY(vkCreateDevice(s_pdev, &dci, NULL, &s_dev));
    vkGetDeviceQueue(s_dev, s_qfam, 0, &s_queue);
    {
        uint64_t shader_hash = SR_VK_PIPELINE_HASH_INIT;
        shader_hash = gegpu_shader_hash(shader_hash);
        shader_hash = sr_vk_smaa_shader_hash(shader_hash);
        shader_hash = sr_vk_post_shader_hash(shader_hash);
        if (!sr_vk_pipeline_cache_init(
                &s_pipeline_cache, s_pdev, s_dev,
                "cache/vulkan-pipelines.bin",
                VULKAN_PIPELINE_CACHE_SCHEMA, shader_hash)) {
            fprintf(
                stderr,
                "sdl3vk: continuing without a Vulkan pipeline cache\n");
        }
    }

    VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpi.queueFamilyIndex = s_qfam;
    VK_TRY(vkCreateCommandPool(s_dev, &cpi, NULL, &s_pool));
    VkCommandBufferAllocateInfo cbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    cbi.commandPool = s_pool;
    cbi.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbi.commandBufferCount = 1;
    VK_TRY(vkAllocateCommandBuffers(s_dev, &cbi, &s_cmd));

    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VK_TRY(vkCreateFence(s_dev, &fci, NULL, &s_fence));
    VkSemaphoreCreateInfo sci2 = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    VK_TRY(vkCreateSemaphore(s_dev, &sci2, NULL, &s_sem_acq));
    for (uint32_t i = 0; i < 8; i++)
        VK_TRY(vkCreateSemaphore(
            s_dev, &sci2, NULL, &s_sem_done[i]));
    if (s_timestamp_bits && s_timestamp_period > 0.0f) {
        VkQueryPoolCreateInfo query_info = {
            VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO
        };
        query_info.queryType = VK_QUERY_TYPE_TIMESTAMP;
        query_info.queryCount = 2;
        VkResult query_result = vkCreateQueryPool(
            s_dev, &query_info, NULL, &s_timestamp_pool);
        if (query_result != VK_SUCCESS) {
            fprintf(
                stderr,
                "sdl3vk: GPU timestamp queries unavailable: %d\n",
                (int)query_result);
            s_timestamp_pool = VK_NULL_HANDLE;
        }
    }

    /* Persistently-mapped upload buffer + the device-local blit source image. */
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bci.size = PSP_W * PSP_H * 4;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VK_TRY(vkCreateBuffer(s_dev, &bci, NULL, &s_staging));
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(s_dev, s_staging, &mr);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = find_mem_type(mr.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VK_TRY(vkAllocateMemory(s_dev, &mai, NULL, &s_staging_mem));
    VK_TRY(vkBindBufferMemory(s_dev, s_staging, s_staging_mem, 0));
    VK_TRY(vkMapMemory(s_dev, s_staging_mem, 0, VK_WHOLE_SIZE, 0, &s_staging_map));

    VkImageCreateInfo imi = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    imi.imageType = VK_IMAGE_TYPE_2D;
    imi.format = VK_FORMAT_B8G8R8A8_UNORM;
    imi.extent.width = PSP_W; imi.extent.height = PSP_H; imi.extent.depth = 1;
    imi.mipLevels = 1; imi.arrayLayers = 1;
    imi.samples = VK_SAMPLE_COUNT_1_BIT;
    imi.tiling = VK_IMAGE_TILING_OPTIMAL;
    imi.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    imi.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VK_TRY(vkCreateImage(s_dev, &imi, NULL, &s_fbimg));
    vkGetImageMemoryRequirements(s_dev, s_fbimg, &mr);
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = find_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VK_TRY(vkAllocateMemory(s_dev, &mai, NULL, &s_fbimg_mem));
    VK_TRY(vkBindImageMemory(s_dev, s_fbimg, s_fbimg_mem, 0));

    if (!create_swapchain()) return 0;

    open_gamepads();
    Uint32 window_flags = SDL_GetWindowFlags(s_win);
    sr_host_lifecycle_init(
        &s_lifecycle,
        SDL_GetAtomicInt(&s_system_suspended),
        (window_flags & SDL_WINDOW_INPUT_FOCUS) != 0,
        (window_flags & SDL_WINDOW_MINIMIZED) != 0);
    SDL_SetAtomicInt(&s_terminate_requested, 0);
    SDL_SetAtomicInt(&s_low_memory_requested, 0);
    if (!SDL_AddEventWatch(lifecycle_event_watch, NULL)) {
        fprintf(
            stderr, "sdl3vk: cannot install lifecycle event watch: %s\n",
            SDL_GetError());
        sdl3vk_shutdown();
        return 0;
    }
    s_event_watch_installed = 1;
    fprintf(
        stderr,
        "sdl3vk: init ok (%ux%u swapchain, fmt %d, gamepad=%s, "
        "gpu_timing=%s, smaa=%s, post_passes=%zu)\n",
        s_swap_ext.width, s_swap_ext.height, (int)s_swap_fmt,
        s_pad ? "yes" : "no", s_timestamp_pool ? "yes" : "no",
        s_post_plan.uses_smaa ? "enabled" : "off",
        s_post_plan.count);
    if (s_overlay_start_open) {
        if (ensure_imgui()) {
            sr_overlay_state_set_visible(&s_overlay, 1);
        } else {
            fprintf(stderr, "sdl3vk: --overlay requested but Dear ImGui init failed\n");
        }
    }
    return 1;
}

void sdl3vk_set_title(const char *title) {
    if (s_win && title) SDL_SetWindowTitle(s_win, title);
}

/* ---- input -------------------------------------------------------------------------- */

static void toggle_fullscreen(void) {
    int fullscreen =
        (SDL_GetWindowFlags(s_win) & SDL_WINDOW_FULLSCREEN) != 0;
    if (!SDL_SetWindowFullscreen(s_win, !fullscreen)) {
        fprintf(
            stderr, "sdl3vk: fullscreen toggle failed: %s\n",
            SDL_GetError());
    }
}

static void toggle_settings_overlay(void) {
    if (!s_overlay.visible && !ensure_imgui()) {
        fprintf(stderr, "sdl3vk: Dear ImGui overlay unavailable in this build\n");
        return;
    }
    sr_overlay_state_toggle(&s_overlay);
}

static int apply_overlay_live_changes(uint32_t displayw, uint32_t displayh) {
    SrPostChainPlan new_plan;
    SrPostChainPlan prev_plan = s_post_plan;
    int prev_enabled = s_post_enabled;
    int post_changed = 0;
    char error[256];

    if (!sr_overlay_state_apply_live(
            &s_overlay, &new_plan, &post_changed, error, sizeof(error))) {
        sr_overlay_state_set_status(&s_overlay, 1, error);
        return 0;
    }

    if (new_plan.uses_smaa && !s_smaa_supported) {
        s_post_plan = prev_plan;
        s_post_enabled = prev_enabled;
        sr_overlay_state_set_status(
            &s_overlay, 1, "SMAA is not supported by this Vulkan device");
        return 0;
    }
    if (new_plan.has_non_smaa && !s_post_supported) {
        s_post_plan = prev_plan;
        s_post_enabled = prev_enabled;
        sr_overlay_state_set_status(
            &s_overlay, 1, "Post-processing formats are not supported by this GPU");
        return 0;
    }

    if (post_changed) {
        if (new_plan.count > 0) {
            if (!sr_vk_post_prepare(
                    s_pdev, s_dev, s_queue, s_qfam,
                    s_pipeline_cache.handle,
                    &new_plan, displayw, displayh)) {
                s_post_plan = prev_plan;
                s_post_enabled = prev_enabled;
                if (prev_enabled && prev_plan.count > 0) {
                    (void)sr_vk_post_prepare(
                        s_pdev, s_dev, s_queue, s_qfam,
                        s_pipeline_cache.handle,
                        &prev_plan, displayw, displayh);
                }
                sr_overlay_state_set_status(
                    &s_overlay, 1,
                    "Failed to apply post chain (check stderr / .spv path)");
                return 0;
            }
            s_post_plan = new_plan;
            s_post_enabled = 1;
            s_post_width = displayw;
            s_post_height = displayh;
        } else {
            s_post_plan = new_plan;
            s_post_enabled = 0;
        }
    }

    if (!sr_graphics_config_set_live(&s_overlay.draft, error, sizeof(error))) {
        sr_overlay_state_set_status(&s_overlay, 1, error);
        return 0;
    }
    sr_overlay_state_set_status(
        &s_overlay, 0,
        s_overlay.restart_required
            ? "Applied live changes (restart needed for graphics changes)"
            : "Applied live changes");
    return 1;
}

/* The part of the swapchain that shows the game (the rest is letterbox). */
static int present_rect(SrVkPresentRect *rect) {
    int effective;
    if (!s_swap_ext.width || !s_swap_ext.height) return 0;
    effective = sr_widescreen_effective_present_aspect(
        sr_graphics_effective_aspect(), s_swap_ext.width, s_swap_ext.height);
    return sr_vk_present_rect_aspect(
        s_swap_ext.width, s_swap_ext.height, effective, rect);
}

static void pointer_motion(float window_x, float window_y) {
    SrVkPresentRect rect;
    int window_w = 0, window_h = 0;
    float u, v;
    if (!present_rect(&rect) || !SDL_GetWindowSize(s_win, &window_w, &window_h) ||
        window_w <= 0 || window_h <= 0)
        return;
    u = (window_x * (float)s_swap_ext.width / (float)window_w - (float)rect.x) /
        (float)rect.width;
    v = (window_y * (float)s_swap_ext.height / (float)window_h - (float)rect.y) /
        (float)rect.height;
    sr_pointer_host_motion(
        u >= 0.0f && u < 1.0f && v >= 0.0f && v < 1.0f, u, v, rect.width, rect.height);
}

/* The right stick's click opens the settings from a controller, unless the player bound it. */
static int opens_settings(const SDL_GamepadButtonEvent *event) {
    const SrInputConfig *config = sr_input_config_get();
    if (event->button != SDL_GAMEPAD_BUTTON_RIGHT_STICK || !config) return 0;
    for (int row = 0; row < SR_INPUT_ACTIONS; row++)
        for (int i = 0; i < config->gamepad[row].count; i++)
            if (config->gamepad[row].values[i] == SR_PAD_RIGHT_STICK) return 0;
    return 1;
}

/* The press that ends a capture becomes the new binding, in use and saved at once. */
static void step_rebind(const bool *keys, Uint32 *mouse) {
    SrInputConfig config;
    char error[256], message[160];
    int row = s_rebind.row, other, value;
    SrInputDevice device = s_rebind.device;
    if (device == SR_INPUT_GAMEPAD)
        value = sr_input_capture_step(&s_rebind, s_pad ? sr_input_sdl_pad_down : NULL, s_pad);
    else if (device == SR_INPUT_MOUSE)
        value = sr_input_capture_step(&s_rebind, sr_input_sdl_mouse_down, mouse);
    else
        value = sr_input_capture_step(&s_rebind, sr_input_sdl_key_down, (void *)keys);
    if (!value || !sr_input_config_get()) return;
    config = *sr_input_config_get();
    other = sr_input_bind(&config, device, row, value, s_rebind.add);
    if (other == -2) {
        sr_overlay_state_set_status(&s_overlay, 1, "This has as many bindings as it can hold");
        return;
    }
    if (!sr_input_config_save(&config, error, sizeof(error))) {
        sr_overlay_state_set_status(&s_overlay, 1, error);
        return;
    }
    snprintf(message, sizeof(message), "%s is now %s%s%s", sr_input_row_label(row),
             sr_input_value_label(device, value, sr_input_prompt_style()),
             other >= 0 ? "; check " : "", other >= 0 ? sr_input_row_label(other) : "");
    sr_overlay_state_set_status(&s_overlay, 0, message);
}

/* While the pointer drives the game, its two buttons must not also press bound pad buttons. */
static int mouse_binding_down(void *context, int button) {
    if ((button == SR_MOUSE_LEFT || button == SR_MOUSE_RIGHT) && sr_pointer_active())
        return 0;
    return sr_input_sdl_mouse_down(context, button);
}

/* Runs without a player show the game as it is, unless SR_GAME_PROMPTS=1. */
static int game_prompts_enabled(void) {
    static int setting = -2;
    if (setting == -2) {
        const char *value = getenv("SR_GAME_PROMPTS");
        setting = value && *value ? atoi(value) != 0 : getenv("SR_HEADLESS") ? 0 : -1;
    }
    const SrInputConfig *config = sr_input_config_get();
    return setting >= 0 ? setting : config && config->game_prompts;
}

static void poll_input(int *quit, int *redraw) {
    SDL_Event ev;
    if (SDL_GetAtomicInt(&s_terminate_requested))
        *quit = 1;
    if (SDL_SetAtomicInt(&s_low_memory_requested, 0))
        fprintf(stderr, "sdl3vk: host reported low memory\n");
    if (SDL_SetAtomicInt(
            &s_system_suspend_requested, 0)) {
        apply_lifecycle_event(
            SR_HOST_SYSTEM_SUSPEND, redraw);
    }
    if (SDL_SetAtomicInt(
            &s_system_resume_requested, 0)) {
        apply_lifecycle_event(
            SR_HOST_SYSTEM_RESUME, redraw);
    }
    apply_lifecycle_event(
        SDL_GetAtomicInt(&s_system_suspended)
            ? SR_HOST_SYSTEM_SUSPEND
            : SR_HOST_SYSTEM_RESUME,
        redraw);
    while (SDL_PollEvent(&ev)) {
        if (sr_vk_imgui_is_initialized() && (s_overlay.visible || sr_savedata_dialog()) &&
            !s_rebind.active) {
            sr_vk_imgui_process_event(&ev);
        }
        if ((ev.type >= SDL_EVENT_WINDOW_FIRST && ev.type <= SDL_EVENT_WINDOW_LAST) ||
            (ev.type >= SDL_EVENT_DISPLAY_FIRST && ev.type <= SDL_EVENT_DISPLAY_LAST))
            *redraw = 1;
        switch (ev.type) {
        case SDL_EVENT_QUIT: *quit = 1; break;
        case SDL_EVENT_TERMINATING:
            *quit = 1;
            break;
        case SDL_EVENT_WILL_ENTER_BACKGROUND:
        case SDL_EVENT_DID_ENTER_BACKGROUND:
            apply_lifecycle_event(
                SR_HOST_SYSTEM_SUSPEND, redraw);
            break;
        case SDL_EVENT_WILL_ENTER_FOREGROUND:
        case SDL_EVENT_DID_ENTER_FOREGROUND:
            apply_lifecycle_event(
                SR_HOST_SYSTEM_RESUME, redraw);
            break;
        case SDL_EVENT_KEY_DOWN:
            if (s_rebind.active) {
                if (ev.key.key == SDLK_ESCAPE) sr_input_capture_cancel(&s_rebind);
                break;
            }
            sr_input_prompt_set_device(SR_INPUT_KEYBOARD);
            if (!ev.key.repeat && ev.key.key == SDLK_F1) {
                toggle_settings_overlay();
                *redraw = 1;
                break;
            }
            if (ev.key.key == SDLK_ESCAPE) {
                if (s_overlay.visible) {
                    sr_overlay_state_set_visible(&s_overlay, 0);
                    *redraw = 1;
                    break;
                }
                if (sr_savedata_dialog()) {
                    if (!ev.key.repeat) sr_savedata_dialog_cancel();
                    break;
                }
                *quit = 1;
            }
            if (!ev.key.repeat &&
                (ev.key.key == SDLK_F11 ||
                 (ev.key.key == SDLK_F &&
                  (ev.key.mod & SDL_KMOD_CTRL) &&
                  (ev.key.mod & SDL_KMOD_GUI)))) {
                toggle_fullscreen();
                *redraw = 1;
            }
            break;
        case SDL_EVENT_MOUSE_MOTION:
            pointer_motion(ev.motion.x, ev.motion.y);
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            pointer_motion(ev.button.x, ev.button.y);
            sr_input_prompt_set_device(SR_INPUT_MOUSE);
            if (ev.button.button == SDL_BUTTON_LEFT)
                sr_pointer_host_press(SR_POINTER_LEFT);
            else if (ev.button.button == SDL_BUTTON_RIGHT)
                sr_pointer_host_press(SR_POINTER_RIGHT);
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            sr_pointer_host_wheel(
                ev.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -ev.wheel.y : ev.wheel.y);
            break;
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
            log_window_metrics("drawable changed");
            break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            fprintf(stderr, "sdl3vk: window focus lost\n");
            apply_lifecycle_event(
                SR_HOST_FOCUS_LOST, redraw);
            break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            fprintf(stderr, "sdl3vk: window focus gained\n");
            apply_lifecycle_event(
                SR_HOST_FOCUS_GAINED, redraw);
            break;
        case SDL_EVENT_WINDOW_MINIMIZED:
            fprintf(stderr, "sdl3vk: window minimized\n");
            apply_lifecycle_event(
                SR_HOST_WINDOW_MINIMIZED, redraw);
            break;
        case SDL_EVENT_WINDOW_RESTORED:
            fprintf(stderr, "sdl3vk: window restored\n");
            apply_lifecycle_event(
                SR_HOST_WINDOW_RESTORED, redraw);
            break;
        case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
        case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
            log_window_metrics("display changed");
            break;
        case SDL_EVENT_GAMEPAD_ADDED:
            open_gamepad(ev.gdevice.which);
            break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            close_gamepad(ev.gdevice.which);
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            gamepad_pressed(ev.gbutton.which);
            if (!s_rebind.active && !sr_savedata_dialog() && opens_settings(&ev.gbutton)) {
                toggle_settings_overlay();
                *redraw = 1;
            }
            break;
        case SDL_EVENT_AUDIO_DEVICE_REMOVED:
        case SDL_EVENT_AUDIO_DEVICE_FORMAT_CHANGED:
            if (getenv("SR_AUDIO_LOG"))
                fprintf(
                    stderr,
                    "audio: SDL device event type=0x%x id=%u\n",
                    (unsigned)ev.type,
                    (unsigned)ev.adevice.which);
            break;
        default: break;
        }
    }

    s_pad_present = s_pad != NULL;
    sr_button_icons_update(game_prompts_enabled());
    if (s_rebind.active && !s_overlay.visible) sr_input_capture_cancel(&s_rebind);
    if (!sr_host_lifecycle_input_active(&s_lifecycle)) {
        clear_input_state();
        return;
    }
    const bool *k = SDL_GetKeyboardState(NULL);
    Uint32 mouse = SDL_GetMouseState(NULL, NULL);
    int block_kb = sr_overlay_state_blocks_keyboard(
        &s_overlay, sr_vk_imgui_want_capture_keyboard());
    int block_mouse = sr_overlay_state_blocks_mouse(
        &s_overlay, sr_vk_imgui_want_capture_mouse()) ||
        sr_savedata_dialog() != NULL; /* the slot list takes its clicks through ImGui */
    if (block_mouse) sr_pointer_host_clear();
    if (s_overlay.visible) s_pad_muted = 1;
    else if (s_pad_muted && !sr_input_any_down(
                 SR_INPUT_GAMEPAD, s_pad ? sr_input_sdl_pad_down : NULL, s_pad))
        s_pad_muted = 0;
    if (s_rebind.active) step_rebind(k, &mouse);
    if (sr_vk_imgui_is_initialized())
        sr_vk_imgui_set_gamepad(s_overlay.visible && !s_rebind.active ? s_pad : NULL);
    SDL_Gamepad *pad = s_pad_muted ? NULL : s_pad;
    s_buttons = sr_input_buttons(
        block_kb ? NULL : sr_input_sdl_key_down, (void *)k,
        block_mouse ? NULL : mouse_binding_down, &mouse,
        pad ? sr_input_sdl_pad_down : NULL, pad);
    int key_x = 0, key_y = 0;
    if (!block_kb) {
        sr_input_keyboard_axis(
            sr_input_sdl_key_down, (void *)k, &key_x, &key_y);
    }
    int pad_x =
        pad ? SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX) : 0;
    int pad_y =
        pad ? SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY) : 0;
    if (pad) {
        SrInputSticks sticks = {
            key_x || key_y ? key_x : pad_x,
            key_x || key_y ? key_y : pad_y,
            SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX),
            SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY),
        };
        s_buttons =
            sr_input_gamepad_sticks(s_buttons, &sticks, &s_lx, &s_ly);
    } else {
        sr_input_gamepad_disconnected();
        sr_input_analog(key_x, key_y, &s_lx, &s_ly);
    }
}

int sdl3vk_get_vk(Sdl3VkInfo *out) {
    if (!s_dev || !out) return 0;
    out->instance = (void *)s_inst;
    out->physical = (void *)s_pdev;
    out->device   = (void *)s_dev;
    out->queue    = (void *)s_queue;
    out->pipeline_cache =
        (void *)s_pipeline_cache.handle;
    out->queue_family = s_qfam;
    out->texture_compression_bc = (uint32_t)s_bc_supported;
    return 1;
}

uint32_t sdl3vk_buttons(void) { return s_buttons; }
void sdl3vk_analog(uint8_t *lx, uint8_t *ly) { if (lx) *lx = s_lx; if (ly) *ly = s_ly; }
int  sdl3vk_pad_present(void) { return s_pad_present; }

/* ---- present ------------------------------------------------------------------------ */

static void barrier(VkCommandBuffer cmd, VkImage img,
                    VkImageLayout from, VkImageLayout to,
                    VkAccessFlags src_acc, VkAccessFlags dst_acc,
                    VkPipelineStageFlags src_st, VkPipelineStageFlags dst_st) {
    VkImageMemoryBarrier mb = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    mb.srcAccessMask = src_acc;
    mb.dstAccessMask = dst_acc;
    mb.oldLayout = from;
    mb.newLayout = to;
    mb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    mb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    mb.image = img;
    mb.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    mb.subresourceRange.levelCount = 1;
    mb.subresourceRange.layerCount = 1;
    vkCmdPipelineBarrier(cmd, src_st, dst_st, 0, 0, NULL, 0, NULL, 1, &mb);
}

/* Copies the finished swapchain image, which is in PRESENT_SRC, to the capture buffer. */
static int record_window_capture(uint32_t index, int drawn) {
    if (!ensure_capture_buffer(
            (VkDeviceSize)s_swap_ext.width * (VkDeviceSize)s_swap_ext.height * 4u))
        return 0;
    barrier(s_cmd, s_swap_img[index],
            VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            drawn ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT : VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT,
            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy copy = {0};
    copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copy.imageSubresource.layerCount = 1;
    copy.imageExtent.width = s_swap_ext.width;
    copy.imageExtent.height = s_swap_ext.height;
    copy.imageExtent.depth = 1;
    vkCmdCopyImageToBuffer(
        s_cmd, s_swap_img[index], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        s_capture_buffer, 1, &copy);
    VkBufferMemoryBarrier host = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    host.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    host.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    host.buffer = s_capture_buffer;
    host.size = VK_WHOLE_SIZE;
    vkCmdPipelineBarrier(
        s_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 0, NULL, 1, &host, 0, NULL);
    barrier(s_cmd, s_swap_img[index],
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            VK_ACCESS_TRANSFER_READ_BIT, 0,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    return 1;
}

/* Blit the source region to the swapchain; the CPU path uploads it first. */
static int present_common(
    VkImage src, int srcw, int srch, int do_upload, uint64_t generation,
    VkImageLayout source_layout, int *transitioned) {
    int quit = 0;
    int displayw = srcw;
    int displayh = srch;
    int capture_requested = s_capture_count > 0;
    int redraw = s_present_repeats || capture_requested;
    SrVkCaptureLayout capture_layout = {0};
    if (s_post_enabled) {
        displayw = srcw;
        displayh = srch;
        if (s_post_width != (uint32_t)displayw ||
            s_post_height != (uint32_t)displayh) {
            redraw = 1;
        }
    }
    poll_input(&quit, &redraw);
    if (quit) return 0;
    int overlay_render = 0;
    if (s_overlay.visible || s_overlay.was_visible) {
        redraw = 1;
    }
    s_overlay.was_visible = s_overlay.visible;
    const SrSavePicker *save_picker = sr_savedata_dialog();
    if (save_picker || s_save_picker_shown) redraw = 1;
    s_save_picker_shown = save_picker != NULL;
    if ((s_overlay.visible || save_picker) && sr_vk_imgui_is_initialized()) {
        const char *cfg_path = sr_graphics_config_path();
        SrVkImguiFrameInfo frame_info = {0};
        SrVkImguiActions actions = {0};
        frame_info.smaa_supported = s_smaa_supported;
        frame_info.post_supported = s_post_supported;
        frame_info.gamepad_name = s_pad ? SDL_GetGamepadName(s_pad) : NULL;
        frame_info.gamepad_connected = s_pad != NULL;
        frame_info.input = sr_input_config_get();
        frame_info.rebind = &s_rebind;
        frame_info.is_fullscreen =
            s_win && (SDL_GetWindowFlags(s_win) & SDL_WINDOW_FULLSCREEN) != 0;
        frame_info.can_save_config = cfg_path && cfg_path[0] != '\0';
        frame_info.swap_width = s_swap_ext.width;
        frame_info.swap_height = s_swap_ext.height;
        frame_info.source_width = (uint32_t)displayw;
        frame_info.source_height = (uint32_t)displayh;
        frame_info.last_gpu_ms = s_last_gpu_ms;
        frame_info.graphics_config_path = cfg_path;
        frame_info.input_config_path = sr_input_config_path();
        frame_info.save_picker = save_picker;
        if (s_overlay.visible) frame_info.saves = sr_save_host_view();
        if (sr_vk_imgui_build_frame(&s_overlay, &frame_info, &actions)) {
            if (actions.toggle_fullscreen) {
                toggle_fullscreen();
            }
            if (actions.reset_requested) {
                sr_overlay_state_reset_defaults(&s_overlay);
                actions.live_changed = 1;
            }
            if (actions.live_changed) {
                (void)apply_overlay_live_changes(
                    (uint32_t)displayw, (uint32_t)displayh);
            }
            if (actions.save_requested) {
                char save_error[256];
                if (apply_overlay_live_changes(
                        (uint32_t)displayw, (uint32_t)displayh)) {
                    if (sr_graphics_config_save(
                            &s_overlay.draft, save_error,
                            sizeof(save_error))) {
                        s_overlay.dirty = 0;
                        sr_overlay_state_set_status(
                            &s_overlay, 0, "Saved to graphics.ini");
                    } else {
                        sr_overlay_state_set_status(
                            &s_overlay, 1, save_error);
                    }
                }
            }
            if (actions.input_changed) {
                char input_error[256];
                if (sr_input_config_save(&actions.input, input_error, sizeof(input_error)))
                    sr_overlay_state_set_status(&s_overlay, 0, "Saved to input.ini");
                else
                    sr_overlay_state_set_status(&s_overlay, 1, input_error);
            }
            if (actions.rebind.active) s_rebind = actions.rebind;
            if (actions.close_requested) {
                sr_overlay_state_set_visible(&s_overlay, 0);
            }
            if (actions.collect_diagnostics) {
                char file[SR_PATH_MAX], text[SR_PATH_MAX + 32], problem[256] = "";
                int written = sr_diagnostics_write(
                    NULL, file, sizeof(file), problem, sizeof(problem));
                snprintf(text, sizeof(text), "%s%s", written ? "Wrote " : "", written ? file : problem);
                sr_overlay_state_set_status(&s_overlay, !written, text);
            }
            if (actions.saves_select) sr_save_host_view_select(actions.saves_select - 1);
            if (actions.saves_restore) sr_save_host_view_restore(actions.saves_restore - 1);
            if (actions.picker_choose) sr_savedata_dialog_choose(actions.picker_choose - 1);
            if (actions.picker_answer) sr_savedata_dialog_answer(actions.picker_answer == 1);
            if (actions.picker_cancel) sr_savedata_dialog_cancel();
            overlay_render = s_overlay.visible != 0 || save_picker;
        }
    }
    if (s_post_enabled &&
        !sr_vk_post_prepare(
            s_pdev, s_dev, s_queue, s_qfam,
            s_pipeline_cache.handle,
            &s_post_plan,
            (uint32_t)displayw, (uint32_t)displayh)) {
        return -2;
    }
    if (s_post_enabled) {
        s_post_width = (uint32_t)displayw;
        s_post_height = (uint32_t)displayh;
    }
    if (sr_vk_present_can_reuse(&s_present_cache, generation, redraw)) {
        sr_vk_present_reused(&s_present_cache);
        s_present_reused++;
        return 1;
    }
    sr_vk_present_invalidate(&s_present_cache);
    int window_capture = capture_requested && s_capture_window;
    if (capture_requested && !window_capture) {
        const char *internal_setting =
            getenv("SR_VULKAN_CAPTURE_INTERNAL");
        int internal_resolution =
            internal_setting && internal_setting[0] &&
            strcmp(internal_setting, "0") != 0;
        if (!sr_vk_capture_layout(
                (uint32_t)displayw, (uint32_t)displayh,
                internal_resolution, &capture_layout)) {
            if (displayw <= 0 || displayh <= 0) {
                fprintf(
                    stderr,
                    "sdl3vk: unsupported capture source size %dx%d\n",
                    displayw, displayh);
                return -2;
            }
            capture_layout.width = internal_resolution ? (uint32_t)displayw : PSP_W;
            capture_layout.height = internal_resolution ? (uint32_t)displayh : PSP_H;
            capture_layout.source_step = 0u;
            capture_layout.sample_offset = (uint32_t)displayh;
        }
    }
    if (capture_requested && !window_capture &&
        !ensure_capture_buffer(
            (VkDeviceSize)(uint32_t)displayw *
            (VkDeviceSize)(uint32_t)displayh * 4u)) {
        return -2;
    }

    for (int attempt = 0; attempt < 2; attempt++) {
        uint32_t idx = 0;
        VkResult ar = vkAcquireNextImageKHR(s_dev, s_swap, UINT64_MAX, s_sem_acq,
                                            VK_NULL_HANDLE, &idx);
        if (ar == VK_ERROR_OUT_OF_DATE_KHR) {
            VkResult idle = vkDeviceWaitIdle(s_dev);
            if (idle != VK_SUCCESS) {
                fprintf(stderr, "sdl3vk: vkDeviceWaitIdle failed: %d\n", (int)idle);
                return -2;
            }
            if (!create_swapchain()) return 1;   /* minimized: drop the frame, stay alive */
            continue;
        }
        if (ar != VK_SUCCESS && ar != VK_SUBOPTIMAL_KHR) {
            fprintf(stderr, "sdl3vk: vkAcquireNextImageKHR failed: %d\n", (int)ar);
            return -2;
        }

        VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        VkResult result = vkResetCommandBuffer(s_cmd, 0);
        if (result != VK_SUCCESS) {
            fprintf(stderr, "sdl3vk: vkResetCommandBuffer failed: %d\n", (int)result);
            return -2;
        }
        result = vkBeginCommandBuffer(s_cmd, &bi);
        if (result != VK_SUCCESS) {
            fprintf(stderr, "sdl3vk: vkBeginCommandBuffer failed: %d\n", (int)result);
            return -2;
        }
        if (s_timestamp_pool) {
            vkCmdResetQueryPool(s_cmd, s_timestamp_pool, 0, 2);
            vkCmdWriteTimestamp(
                s_cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                s_timestamp_pool, 0);
        }

        if (do_upload) {
            /* staging buffer -> fb image */
            barrier(s_cmd, s_fbimg, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    0, VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkBufferImageCopy bic = {0};
            bic.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            bic.imageSubresource.layerCount = 1;
            bic.imageExtent.width = PSP_W; bic.imageExtent.height = PSP_H; bic.imageExtent.depth = 1;
            vkCmdCopyBufferToImage(s_cmd, s_staging, s_fbimg,
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
            barrier(s_cmd, s_fbimg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        } else if (source_layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) {
            barrier(s_cmd, src, source_layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                    VK_ACCESS_TRANSFER_READ_BIT,
                    VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        }
        VkImage display_source = src;
        int capture_bgra = do_upload;
        uint32_t capture_width = (uint32_t)displayw, capture_height = (uint32_t)displayh;
        if (s_post_enabled) {
            display_source = sr_vk_post_record(
                s_cmd, src, (uint32_t)srcw, (uint32_t)srch,
                (uint32_t)s_gpu_flip);
            if (!display_source) {
                fprintf(stderr, "sdl3vk: post-processing recording failed\n");
                return -2;
            }
            capture_bgra = 0;
        }
        if (capture_requested && !window_capture) {
            VkBufferImageCopy copy = {0};
            copy.imageSubresource.aspectMask =
                VK_IMAGE_ASPECT_COLOR_BIT;
            copy.imageSubresource.layerCount = 1;
            copy.imageExtent.width = (uint32_t)displayw;
            copy.imageExtent.height = (uint32_t)displayh;
            copy.imageExtent.depth = 1;
            vkCmdCopyImageToBuffer(
                s_cmd, display_source,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                s_capture_buffer, 1, &copy);

            VkBufferMemoryBarrier capture_barrier = {
                VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER
            };
            capture_barrier.srcAccessMask =
                VK_ACCESS_TRANSFER_WRITE_BIT;
            capture_barrier.dstAccessMask =
                VK_ACCESS_HOST_READ_BIT;
            capture_barrier.srcQueueFamilyIndex =
                VK_QUEUE_FAMILY_IGNORED;
            capture_barrier.dstQueueFamilyIndex =
                VK_QUEUE_FAMILY_IGNORED;
            capture_barrier.buffer = s_capture_buffer;
            capture_barrier.size = VK_WHOLE_SIZE;
            vkCmdPipelineBarrier(
                s_cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_HOST_BIT, 0, 0, NULL, 1,
                &capture_barrier, 0, NULL);
        }

        /* fb image -> swapchain, aspect-correct letterbox blit */
        barrier(s_cmd, s_swap_img[idx], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                0, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        {
            VkClearColorValue black = {{0, 0, 0, 1}};
            VkImageSubresourceRange rng = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            vkCmdClearColorImage(s_cmd, s_swap_img[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                 &black, 1, &rng);
        }
        barrier(s_cmd, s_swap_img[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        SrVkPresentRect rect;
        sr_widescreen_set_output_extent(s_swap_ext.width, s_swap_ext.height);
        int requested_aspect = sr_graphics_effective_aspect();
        int aspect_mode = sr_widescreen_effective_present_aspect(
            requested_aspect, s_swap_ext.width, s_swap_ext.height);
        if (!sr_vk_present_rect_aspect(
                s_swap_ext.width, s_swap_ext.height, aspect_mode, &rect)) {
            fprintf(stderr, "sdl3vk: invalid swapchain extent\n");
            return -2;
        }
        VkImageBlit blt = {0};
        blt.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        blt.srcSubresource.layerCount = 1;
        blt.srcOffsets[1].x = displayw;
        blt.srcOffsets[1].y = displayh;
        blt.srcOffsets[1].z = 1;
        blt.dstSubresource = blt.srcSubresource;
        blt.dstOffsets[0].x = (int32_t)rect.x;
        blt.dstOffsets[0].y = (int32_t)rect.y;
        blt.dstOffsets[1].x = (int32_t)(rect.x + rect.width);
        blt.dstOffsets[1].y = (int32_t)(rect.y + rect.height);
        blt.dstOffsets[1].z = 1;
        blt.dstOffsets[0].z = 0;
        vkCmdBlitImage(
                       s_cmd, display_source,
                       VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       s_swap_img[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       1, &blt, VK_FILTER_LINEAR);
        if (overlay_render) {
            barrier(s_cmd, s_swap_img[idx],
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
            if (!sr_vk_imgui_record(s_cmd, idx)) {
                fprintf(stderr, "sdl3vk: imgui overlay record failed\n");
                return -2;
            }
        } else {
            barrier(s_cmd, s_swap_img[idx],
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                    VK_ACCESS_TRANSFER_WRITE_BIT, 0,
                    VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
        }
        if (window_capture) {
            if (!record_window_capture(idx, overlay_render)) return -2;
            capture_width = s_swap_ext.width;
            capture_height = s_swap_ext.height;
            capture_layout.width = capture_width;
            capture_layout.height = capture_height;
            capture_layout.source_step = 1u;
            capture_layout.sample_offset = 0u;
            capture_bgra = s_swap_fmt == VK_FORMAT_B8G8R8A8_UNORM ||
                           s_swap_fmt == VK_FORMAT_B8G8R8A8_SRGB;
        }
        if (s_timestamp_pool) {
            vkCmdWriteTimestamp(
                s_cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                s_timestamp_pool, 1);
        }
        result = vkEndCommandBuffer(s_cmd);
        if (result != VK_SUCCESS) {
            fprintf(stderr, "sdl3vk: vkEndCommandBuffer failed: %d\n", (int)result);
            return -2;
        }

        VkPipelineStageFlags wait_st = overlay_render
            ? (VK_PIPELINE_STAGE_TRANSFER_BIT |
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT)
            : VK_PIPELINE_STAGE_TRANSFER_BIT;
        VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
        si.waitSemaphoreCount = 1;
        si.pWaitSemaphores = &s_sem_acq;
        si.pWaitDstStageMask = &wait_st;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &s_cmd;
        si.signalSemaphoreCount = 1;
        si.pSignalSemaphores = &s_sem_done[idx];
        result = vkQueueSubmit(s_queue, 1, &si, s_fence);
        if (result != VK_SUCCESS) {
            fprintf(stderr, "sdl3vk: vkQueueSubmit failed: %d\n", (int)result);
            return -2;
        }
        if (transitioned && source_layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
            *transitioned = 1;

        VkPresentInfoKHR pi = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &s_sem_done[idx];
        pi.swapchainCount = 1;
        pi.pSwapchains = &s_swap;
        pi.pImageIndices = &idx;
        VkResult pr = vkQueuePresentKHR(s_queue, &pi);

        result = vkWaitForFences(s_dev, 1, &s_fence, VK_TRUE, UINT64_MAX);
        if (result != VK_SUCCESS) {
            fprintf(stderr, "sdl3vk: vkWaitForFences failed: %d\n", (int)result);
            return -2;
        }
        uint64_t submitted_flip = ++s_gpu_flip;
        if (do_upload)
            s_host_upload_bytes +=
                (uint64_t)PSP_W * PSP_H * 4u;
        if (capture_requested)
            s_host_readback_bytes +=
                (uint64_t)capture_width *
                (uint64_t)capture_height * 4u;
        if (s_timestamp_pool) {
            uint64_t timestamps[2] = {0, 0};
            VkResult query_result = vkGetQueryPoolResults(
                s_dev, s_timestamp_pool, 0, 2,
                sizeof(timestamps), timestamps, sizeof(uint64_t),
                VK_QUERY_RESULT_64_BIT);
            if (query_result == VK_SUCCESS) {
                uint64_t mask =
                    s_timestamp_bits >= 64
                        ? UINT64_MAX
                        : ((UINT64_C(1) << s_timestamp_bits) - 1u);
                uint64_t delta =
                    (timestamps[1] - timestamps[0]) & mask;
                s_last_gpu_ms =
                    (double)delta * (double)s_timestamp_period /
                    1000000.0;
                s_last_gpu_flip = submitted_flip;
            } else if (query_result != VK_NOT_READY) {
                fprintf(
                    stderr,
                    "sdl3vk: vkGetQueryPoolResults failed: %d\n",
                    (int)query_result);
            }
        }
        if (capture_requested) {
            int capture_ok = 1;
            int count = s_capture_count;
            s_capture_count = 0;
            for (int i = 0; i < count; i++) {
                if (!write_capture(
                        s_capture_path[i], capture_width,
                        &capture_layout, capture_bgra)) {
                    capture_ok = 0;
                } else {
                    fprintf(
                        stderr,
                        "sdl3vk: captured %ux%u GPU frame -> %s\n",
                        capture_layout.width, capture_layout.height,
                        s_capture_path[i]);
                }
                s_capture_path[i][0] = '\0';
            }
            if (!capture_ok)
                return -2;
        }
        result = vkResetFences(s_dev, 1, &s_fence);
        if (result != VK_SUCCESS) {
            fprintf(stderr, "sdl3vk: vkResetFences failed: %d\n", (int)result);
            return -2;
        }

        if (pr == VK_ERROR_OUT_OF_DATE_KHR || pr == VK_SUBOPTIMAL_KHR ||
            (pr == VK_SUCCESS && ar == VK_SUBOPTIMAL_KHR)) {
            result = vkDeviceWaitIdle(s_dev);
            if (result != VK_SUCCESS) {
                fprintf(stderr, "sdl3vk: vkDeviceWaitIdle failed: %d\n", (int)result);
                return -2;
            }
            create_swapchain();
        } else if (pr == VK_SUCCESS) {
            sr_vk_present_record(&s_present_cache, generation);
        } else {
            fprintf(stderr, "sdl3vk: vkQueuePresentKHR failed: %d\n", (int)pr);
            return -2;
        }
        break;
    }
    return 1;
}

int sdl3vk_present_rgba(const uint32_t *px) {
    memcpy(s_staging_map, px, PSP_W * PSP_H * 4);
    return present_common(
        s_fbimg, PSP_W, PSP_H, 1, 0, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, NULL);
}

int sdl3vk_present_image(
    void *vk_image, uint32_t source_width, uint32_t source_height,
    uint64_t generation, uint32_t source_layout, int *transitioned) {
    *transitioned = 0;
    return present_common(
        (VkImage)vk_image, (int)source_width, (int)source_height, 0, generation,
        (VkImageLayout)source_layout, transitioned);
}

void sdl3vk_present_extent(uint32_t *out_w, uint32_t *out_h) {
    if (out_w) *out_w = 0u;
    if (out_h) *out_h = 0u;
    if (!s_swap_ext.width || !s_swap_ext.height) return;
    SrVkPresentRect rect;
    if (!present_rect(&rect)) return;
    if (out_w) *out_w = rect.width;
    if (out_h) *out_h = rect.height;
}

int sdl3vk_capture_next(const char *path) {
    if (!s_dev || !path || !path[0])
        return 0;
    size_t length = strlen(path);
    if (length >= sizeof(s_capture_path[0])) {
        fprintf(stderr, "sdl3vk: capture path is too long\n");
        return 0;
    }
    if (s_capture_count == CAPTURE_PATH_COUNT) {
        fprintf(
            stderr,
            "sdl3vk: too many captures requested for one frame\n");
        return 0;
    }
    memcpy(
        s_capture_path[s_capture_count], path, length + 1u);
    s_capture_count++;
    return 1;
}

double sdl3vk_last_gpu_ms(void) {
    return s_last_gpu_ms;
}

int sdl3vk_last_gpu_sample(
    uint64_t *flip, double *milliseconds) {
    if (!s_last_gpu_flip || s_last_gpu_ms < 0.0)
        return 0;
    if (flip)
        *flip = s_last_gpu_flip;
    if (milliseconds)
        *milliseconds = s_last_gpu_ms;
    return 1;
}

int sdl3vk_transfer_stats(Sdl3VkTransferStats *stats) {
    if (!s_dev || !stats)
        return 0;
    stats->host_upload_bytes = s_host_upload_bytes;
    stats->host_readback_bytes = s_host_readback_bytes;
    return 1;
}

void sdl3vk_shutdown(void) {
    if (s_event_watch_installed) {
        SDL_RemoveEventWatch(lifecycle_event_watch, NULL);
        s_event_watch_installed = 0;
    }
    if (s_present_reused)
        fprintf(stderr, "sdl3vk: reused %llu unchanged presentations\n",
                (unsigned long long)s_present_reused);
    s_present_reused = 0;
    sr_vk_present_invalidate(&s_present_cache);
    if (s_dev) vkDeviceWaitIdle(s_dev);
    if (sr_vk_imgui_is_initialized()) {
        SrVkImguiStats imgui_stats;
        sr_vk_imgui_get_stats(&imgui_stats);
        if (imgui_stats.frames_rendered > 0) {
            fprintf(
                stderr,
                "sdl3vk: imgui rendered %llu frame(s) "
                "(last draw: %u verts, %u indices)\n",
                (unsigned long long)imgui_stats.frames_rendered,
                imgui_stats.last_draw_verts,
                imgui_stats.last_draw_indices);
        }
        sr_vk_imgui_shutdown();
    }
    destroy_swapchain();
    sr_vk_post_shutdown();
    sr_vk_smaa_shutdown();
    sr_vk_pipeline_cache_shutdown(&s_pipeline_cache);
    memset(&s_post_plan, 0, sizeof(s_post_plan));
    s_post_enabled = 0;
    s_post_width = 0;
    s_post_height = 0;
    destroy_capture_buffer();
    if (s_timestamp_pool)
        vkDestroyQueryPool(s_dev, s_timestamp_pool, NULL);
    s_timestamp_pool = VK_NULL_HANDLE;
    if (s_fbimg)       vkDestroyImage(s_dev, s_fbimg, NULL);
    if (s_fbimg_mem)   vkFreeMemory(s_dev, s_fbimg_mem, NULL);
    if (s_staging_map) vkUnmapMemory(s_dev, s_staging_mem);
    s_staging_map = NULL;
    if (s_staging)     vkDestroyBuffer(s_dev, s_staging, NULL);
    if (s_staging_mem) vkFreeMemory(s_dev, s_staging_mem, NULL);
    if (s_sem_acq)     vkDestroySemaphore(s_dev, s_sem_acq, NULL);
    for (uint32_t i = 0; i < 8; i++)
        if (s_sem_done[i])
            vkDestroySemaphore(s_dev, s_sem_done[i], NULL);
    if (s_fence)       vkDestroyFence(s_dev, s_fence, NULL);
    if (s_pool)        vkDestroyCommandPool(s_dev, s_pool, NULL);
    if (s_dev)         vkDestroyDevice(s_dev, NULL);
    if (s_surf)        vkDestroySurfaceKHR(s_inst, s_surf, NULL);
    if (s_debug_messenger) {
        PFN_vkDestroyDebugUtilsMessengerEXT destroy_debug =
            (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(
                s_inst, "vkDestroyDebugUtilsMessengerEXT");
        if (destroy_debug)
            destroy_debug(s_inst, s_debug_messenger, NULL);
    }
    if (s_inst)        vkDestroyInstance(s_inst, NULL);
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        if (s_pads[i]) SDL_CloseGamepad(s_pads[i]);
        s_pads[i] = NULL;
    }
    if (s_win)         SDL_DestroyWindow(s_win);
    s_pad = NULL;
    s_win = NULL;
    s_inst = VK_NULL_HANDLE;
    s_surf = VK_NULL_HANDLE;
    s_pdev = VK_NULL_HANDLE;
    s_dev = VK_NULL_HANDLE;
    s_queue = VK_NULL_HANDLE;
    s_pool = VK_NULL_HANDLE;
    s_cmd = VK_NULL_HANDLE;
    s_fence = VK_NULL_HANDLE;
    s_sem_acq = VK_NULL_HANDLE;
    memset(s_sem_done, 0, sizeof(s_sem_done));
    s_debug_messenger = VK_NULL_HANDLE;
    s_timestamp_pool = VK_NULL_HANDLE;
    s_fbimg = VK_NULL_HANDLE;
    s_fbimg_mem = VK_NULL_HANDLE;
    s_staging = VK_NULL_HANDLE;
    s_staging_mem = VK_NULL_HANDLE;
    s_bc_supported = 0;
    s_pad_present = 0;
    clear_input_state();
    SDL_Quit();
}
