#include "imgui_vk.h"

#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_vulkan.h"

#include <stdio.h>
#include <string.h>

namespace {

constexpr uint32_t kMaxSwapImages = 8;

struct ImguiVkState {
    bool initialized = false;
    bool sdl3_initialized = false;
    bool vulkan_initialized = false;
    bool context_created = false;
    VkDevice device = VK_NULL_HANDLE;
    VkFormat swap_format = VK_FORMAT_UNDEFINED;
    VkExtent2D swap_extent = {0, 0};
    VkRenderPass render_pass = VK_NULL_HANDLE;
    VkImageView views[kMaxSwapImages] = {};
    VkFramebuffer framebuffers[kMaxSwapImages] = {};
    uint32_t image_count = 0;
    SDL_Gamepad *gamepad = nullptr;
    SrVkImguiStats stats = {};
};

ImguiVkState g_state;

void check_vk_result(VkResult err) {
    if (err != VK_SUCCESS) {
        fprintf(stderr, "sdl3vk: imgui Vulkan error: %d\n", static_cast<int>(err));
    }
}

void apply_tactical_theme() {
    ImGui::StyleColorsDark();
    ImGuiStyle &style = ImGui::GetStyle();
    style.WindowRounding = 4.0f;
    style.FrameRounding = 2.0f;
    style.PopupRounding = 2.0f;
    style.ScrollbarRounding = 2.0f;
    style.GrabRounding = 2.0f;
    style.WindowBorderSize = 1.0f;
    style.FrameBorderSize = 1.0f;
    style.WindowPadding = ImVec2(10.0f, 10.0f);
    style.FramePadding = ImVec2(6.0f, 3.0f);
    style.ItemSpacing = ImVec2(8.0f, 5.0f);

    ImVec4 *colors = style.Colors;
    colors[ImGuiCol_WindowBg] = ImVec4(0.08f, 0.10f, 0.09f, 0.88f);
    colors[ImGuiCol_Border] = ImVec4(0.32f, 0.42f, 0.35f, 0.70f);
    colors[ImGuiCol_TitleBg] = ImVec4(0.11f, 0.16f, 0.13f, 0.96f);
    colors[ImGuiCol_TitleBgActive] = ImVec4(0.16f, 0.26f, 0.20f, 0.98f);
    colors[ImGuiCol_FrameBg] = ImVec4(0.14f, 0.18f, 0.16f, 0.90f);
    colors[ImGuiCol_FrameBgHovered] = ImVec4(0.20f, 0.29f, 0.24f, 0.95f);
    colors[ImGuiCol_FrameBgActive] = ImVec4(0.24f, 0.37f, 0.29f, 1.00f);
    colors[ImGuiCol_Button] = ImVec4(0.18f, 0.28f, 0.22f, 0.95f);
    colors[ImGuiCol_ButtonHovered] = ImVec4(0.26f, 0.40f, 0.31f, 1.00f);
    colors[ImGuiCol_ButtonActive] = ImVec4(0.31f, 0.49f, 0.38f, 1.00f);
    colors[ImGuiCol_Header] = ImVec4(0.16f, 0.25f, 0.20f, 0.85f);
    colors[ImGuiCol_HeaderHovered] = ImVec4(0.23f, 0.36f, 0.28f, 0.95f);
    colors[ImGuiCol_HeaderActive] = ImVec4(0.27f, 0.44f, 0.34f, 1.00f);
    colors[ImGuiCol_CheckMark] = ImVec4(0.54f, 0.88f, 0.64f, 1.00f);
    colors[ImGuiCol_SliderGrab] = ImVec4(0.42f, 0.72f, 0.52f, 1.00f);
    colors[ImGuiCol_SliderGrabActive] = ImVec4(0.58f, 0.90f, 0.68f, 1.00f);
}

bool create_render_pass(VkFormat format) {
    VkAttachmentDescription attachment = {};
    attachment.format = format;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    VkAttachmentReference color_ref = {};
    color_ref.attachment = 0;
    color_ref.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    VkSubpassDescription subpass = {};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color_ref;

    VkSubpassDependency dep = {};
    dep.srcSubpass = VK_SUBPASS_EXTERNAL;
    dep.dstSubpass = 0;
    dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dep.dstAccessMask =
        VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

    VkRenderPassCreateInfo info = {};
    info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    info.attachmentCount = 1;
    info.pAttachments = &attachment;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.dependencyCount = 1;
    info.pDependencies = &dep;

    VkResult res = vkCreateRenderPass(g_state.device, &info, nullptr, &g_state.render_pass);
    if (res != VK_SUCCESS) {
        fprintf(stderr, "sdl3vk: imgui vkCreateRenderPass failed: %d\n", static_cast<int>(res));
        return false;
    }
    return true;
}

void destroy_swap_views() {
    if (!g_state.device) {
        g_state.image_count = 0;
        return;
    }
    for (uint32_t i = 0; i < kMaxSwapImages; i++) {
        if (g_state.framebuffers[i]) {
            vkDestroyFramebuffer(g_state.device, g_state.framebuffers[i], nullptr);
            g_state.framebuffers[i] = VK_NULL_HANDLE;
        }
        if (g_state.views[i]) {
            vkDestroyImageView(g_state.device, g_state.views[i], nullptr);
            g_state.views[i] = VK_NULL_HANDLE;
        }
    }
    g_state.image_count = 0;
}

bool create_swap_views(
    VkFormat format, VkExtent2D extent, const VkImage *images, uint32_t count) {
    if (!images || count == 0 || count > kMaxSwapImages) {
        fprintf(stderr, "sdl3vk: imgui invalid swapchain image count %u\n", count);
        return false;
    }
    for (uint32_t i = 0; i < count; i++) {
        VkImageViewCreateInfo view_info = {};
        view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view_info.image = images[i];
        view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view_info.format = format;
        view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        view_info.subresourceRange.baseMipLevel = 0;
        view_info.subresourceRange.levelCount = 1;
        view_info.subresourceRange.baseArrayLayer = 0;
        view_info.subresourceRange.layerCount = 1;

        VkResult res = vkCreateImageView(
            g_state.device, &view_info, nullptr, &g_state.views[i]);
        if (res != VK_SUCCESS) {
            fprintf(
                stderr, "sdl3vk: imgui vkCreateImageView[%u] failed: %d\n",
                i, static_cast<int>(res));
            destroy_swap_views();
            return false;
        }

        VkFramebufferCreateInfo fb_info = {};
        fb_info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fb_info.renderPass = g_state.render_pass;
        fb_info.attachmentCount = 1;
        fb_info.pAttachments = &g_state.views[i];
        fb_info.width = extent.width;
        fb_info.height = extent.height;
        fb_info.layers = 1;

        res = vkCreateFramebuffer(
            g_state.device, &fb_info, nullptr, &g_state.framebuffers[i]);
        if (res != VK_SUCCESS) {
            fprintf(
                stderr, "sdl3vk: imgui vkCreateFramebuffer[%u] failed: %d\n",
                i, static_cast<int>(res));
            destroy_swap_views();
            return false;
        }
    }
    g_state.image_count = count;
    g_state.swap_format = format;
    g_state.swap_extent = extent;
    return true;
}

float clamp_font_scale(float ui_scale) {
    if (ui_scale < 0.75f) return 0.75f;
    if (ui_scale > 2.50f) return 2.50f;
    return ui_scale;
}

int renderer_to_combo(int renderer) {
    switch (renderer) {
    case SR_GRAPHICS_RENDERER_VULKAN: return 0;
    case SR_GRAPHICS_RENDERER_SOFTWARE: return 1;
    case SR_GRAPHICS_RENDERER_AUTO: return 2;
    default: return 0;
    }
}

int combo_to_renderer(int idx) {
    switch (idx) {
    case 0: return SR_GRAPHICS_RENDERER_VULKAN;
    case 1: return SR_GRAPHICS_RENDERER_SOFTWARE;
    case 2: return SR_GRAPHICS_RENDERER_AUTO;
    default: return SR_GRAPHICS_RENDERER_VULKAN;
    }
}

// The backup ring of each save folder, newest first.
void build_saves(const SrSaveView &view, SrVkImguiActions *actions) {
    char date[32];
    if (view.count == 0) ImGui::TextDisabled("No saves yet.");
    for (int i = 0; i < view.count; i++) {
        const SrSaveInfo &save = view.saves[i];
        ImGui::PushID(i);
        sr_save_host_date(save.modified, date, sizeof(date));
        char label[SR_SAVE_FOLDER_MAX + 48];
        snprintf(label, sizeof(label), "%s  %s", save.folder, date);
        if (ImGui::Selectable(label, view.selected == i)) actions->saves_select = i + 1;
        if (view.selected == i) {
            ImGui::Indent();
            if (save.title[0]) ImGui::TextUnformatted(save.title);
            if (view.backup_count == 0) ImGui::TextDisabled("No backups yet.");
            for (int b = 0; b < view.backup_count; b++) {
                const SrSaveBackup &backup = view.backups[b];
                ImGui::PushID(b);
                ImGui::BeginDisabled(backup.current != 0);
                if (ImGui::SmallButton("Restore")) actions->saves_restore = b + 1;
                ImGui::EndDisabled();
                ImGui::SameLine();
                sr_save_host_date(backup.info.modified, date, sizeof(date));
                ImGui::Text("%s%s", date, backup.current ? "  (the save now)" : "");
                if (backup.info.detail[0] && ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", backup.info.detail);
                ImGui::PopID();
            }
            ImGui::Unindent();
        }
        ImGui::PopID();
    }
    if (view.status[0])
        ImGui::TextColored(
            view.status_is_error ? ImVec4(0.95f, 0.35f, 0.35f, 1.0f)
                                 : ImVec4(0.45f, 0.90f, 0.55f, 1.0f),
            "%s", view.status);
}

// One cell of the button table. A click offers to replace, add to or clear the binding.
void build_binding(
    const SrVkImguiFrameInfo *info, SrInputDevice device, int row, SrVkImguiActions *actions) {
    const bool waiting = info->rebind->active && info->rebind->device == device &&
        info->rebind->row == row;
    char label[96];
    ImGui::PushID(device * SR_INPUT_ROWS + row);
    sr_input_binding_label(
        info->input, device, row, sr_input_prompt_style(), label, sizeof(label));
    if (waiting) snprintf(label, sizeof(label), "%s", "Press...");
    strncat(label, "##binding", sizeof(label) - strlen(label) - 1);
    if (waiting)
        ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
    if (ImGui::Button(label, ImVec2(-1.0f, 0.0f))) ImGui::OpenPopup("change");
    if (ImGui::CalcTextSize(label, nullptr, true).x > ImGui::GetItemRectSize().x &&
        ImGui::IsItemHovered())
        ImGui::SetTooltip("%.*s", static_cast<int>(strcspn(label, "#")), label);
    if (waiting) ImGui::PopStyleColor();
    if (ImGui::BeginPopup("change")) {
        const bool replace = ImGui::Selectable("Replace");
        const bool add = ImGui::Selectable("Add another");
        if (replace || add) sr_input_capture_start(&actions->rebind, device, row, add);
        if (ImGui::Selectable("Clear")) {
            actions->input = *info->input;
            sr_input_bind_clear(&actions->input, device, row);
            actions->input_changed = 1;
        }
        ImGui::EndPopup();
    }
    ImGui::PopID();
}

void build_controls(const SrVkImguiFrameInfo *info, SrVkImguiActions *actions) {
    SrInputConfig edit = *info->input;
    bool changed = false;

    if (info->gamepad_connected)
        ImGui::Text("Controller: %s", info->gamepad_name ? info->gamepad_name : "connected");
    else
        ImGui::TextUnformatted("Controller: none");
    static const char *const kStyles[] = {"Automatic", "Xbox", "PlayStation", "Nintendo"};
    changed |= ImGui::Combo("Button Names", &edit.button_style, kStyles, IM_ARRAYSIZE(kStyles));
    bool prompts = edit.game_prompts != 0;
    if (ImGui::Checkbox("Show my buttons in the game's prompts", &prompts)) {
        edit.game_prompts = prompts ? 1 : 0;
        changed = true;
    }
    bool pointer = edit.pointer_enabled != 0;
    if (ImGui::Checkbox("Mouse moves the game's cursor", &pointer)) {
        edit.pointer_enabled = pointer ? 1 : 0;
        changed = true;
    }
    float deadzone = static_cast<float>(edit.deadzone);
    ImGui::SliderFloat("Stick Dead Zone", &deadzone, 0.0f, 0.95f, "%.2f",
                       ImGuiSliderFlags_AlwaysClamp);
    static float moved_deadzone;
    if (ImGui::IsItemActive()) moved_deadzone = deadzone;
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        edit.deadzone = moved_deadzone;
        changed = true;
    }

    if (ImGui::TreeNode("Buttons")) {
        if (info->rebind->active)
            ImGui::TextUnformatted(
                info->rebind->value ? "Let go of the button."
                : info->rebind->device == SR_INPUT_GAMEPAD ? "Press a controller button. Esc: cancel."
                : info->rebind->device == SR_INPUT_MOUSE ? "Press a mouse button. Esc: cancel."
                                                         : "Press a key. Esc: cancel.");
        else
            ImGui::TextDisabled("Choose a button to change it.");
        ImGui::BeginDisabled(info->rebind->active != 0);
        if (ImGui::BeginTable(
                "##bindings", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchSame)) {
            /* Plain text: TableHeadersRow makes headers the D-pad would stop at. */
            ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
            static const char *const kTitles[] = {"PSP", "Controller", "Keyboard", "Mouse"};
            for (const char *title : kTitles) {
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(title);
            }
            static const SrInputDevice kColumns[] = {
                SR_INPUT_GAMEPAD, SR_INPUT_KEYBOARD, SR_INPUT_MOUSE,
            };
            for (int row = 0; row < SR_INPUT_ROWS; row++) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(sr_input_row_label(row));
                for (SrInputDevice device : kColumns) {
                    ImGui::TableNextColumn();
                    if (row < SR_INPUT_ACTIONS || device == SR_INPUT_KEYBOARD)
                        build_binding(info, device, row, actions);
                    else if (device == SR_INPUT_GAMEPAD)
                        ImGui::TextDisabled("Left Stick");
                }
            }
            ImGui::EndTable();
        }
        if (ImGui::Button("Swap Circle and Cross")) {
            sr_input_bind_swap_confirm(&edit);
            changed = true;
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("For the controller. The game confirms with Circle.");
        ImGui::SameLine();
        if (ImGui::Button("Reset Buttons")) {
            for (int device = 0; device < SR_INPUT_DEVICES; device++)
                sr_input_bind_defaults(&edit, static_cast<SrInputDevice>(device));
            changed = true;
        }
        ImGui::EndDisabled();
        ImGui::TreePop();
    }
    if (changed) {
        actions->input = edit;
        actions->input_changed = 1;
    }
    if (info->input_config_path && info->input_config_path[0])
        ImGui::TextDisabled("%s", info->input_config_path);
}

void build_settings(
    SrSettingsOverlayState *state, const SrVkImguiFrameInfo *info, SrVkImguiActions *actions) {
    ImGui::SetNextWindowPos(ImVec2(16.0f, 16.0f), ImGuiCond_FirstUseEver);
    float max_w = info->swap_width > 40 ? static_cast<float>(info->swap_width - 32) : 440.0f;
    float max_h = info->swap_height > 40 ? static_cast<float>(info->swap_height - 32) : 520.0f;
    if (max_w > 460.0f) max_w = 460.0f;
    ImGui::SetNextWindowSizeConstraints(ImVec2(320.0f, 180.0f), ImVec2(max_w, max_h));

    bool open = state->visible != 0;
    if (ImGui::Begin(
            "Remaster Settings [F1]", &open,
            ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse)) {
        // 1. Status header
        if (info->last_gpu_ms >= 0.0) {
            ImGui::Text(
                "Swap: %ux%u | Src: %ux%u | GPU: %.2f ms",
                info->swap_width, info->swap_height,
                info->source_width, info->source_height,
                info->last_gpu_ms);
        } else {
            ImGui::Text(
                "Swap: %ux%u | Src: %ux%u | GPU: n/a",
                info->swap_width, info->swap_height,
                info->source_width, info->source_height);
        }
        ImGui::Separator();

        // 2. Display & Aspect
        if (ImGui::CollapsingHeader("Display & Aspect", ImGuiTreeNodeFlags_DefaultOpen)) {
            static const char *kAspectLabels[] = {
                "Native (480x272)", "16:9", "16:10", "21:9", "4:3", "Stretch"
            };
            if (ImGui::Combo(
                    "Aspect Ratio", &state->draft.aspect_mode,
                    kAspectLabels, IM_ARRAYSIZE(kAspectLabels))) {
                actions->live_changed = 1;
            }
            if (ImGui::SliderFloat(
                    "UI Scale", &state->draft.ui_scale,
                    SR_GRAPHICS_UI_SCALE_MIN, SR_GRAPHICS_UI_SCALE_MAX, "%.2f")) {
                actions->live_changed = 1;
            }
            static const char *kUiScaleModeLabels[] = {
                "Auto", "Integer", "Sharp Bilinear"
            };
            if (ImGui::Combo(
                    "UI Scale Mode", &state->draft.ui_scale_mode,
                    kUiScaleModeLabels, IM_ARRAYSIZE(kUiScaleModeLabels))) {
                actions->live_changed = 1;
            }
            int turn_speed = static_cast<int>(state->draft.turn_speed);
            if (ImGui::SliderInt(
                    "Turn Speed-Up", &turn_speed, 1,
                    static_cast<int>(SR_GRAPHICS_TURN_SPEED_MAX), "%dx",
                    ImGuiSliderFlags_AlwaysClamp)) {
                state->draft.turn_speed = static_cast<uint32_t>(turn_speed);
                actions->live_changed = 1;
            }
            static const char *const kPaceLabels[SR_PACE_COUNT] = {
                "Walking Speed", "Card Cut-In Speed", "Camera Speed", "Shorter Pauses"
            };
            for (int group = 0; group < SR_PACE_COUNT; group++) {
                int pace = static_cast<int>(state->draft.pace[group]);
                if (ImGui::SliderInt(
                        kPaceLabels[group], &pace, 1,
                        static_cast<int>(SR_GRAPHICS_PACE_MAX), "%dx",
                        ImGuiSliderFlags_AlwaysClamp)) {
                    state->draft.pace[group] = static_cast<uint32_t>(pace);
                    actions->live_changed = 1;
                }
            }
            bool fs = info->is_fullscreen != 0;
            if (ImGui::Checkbox("Fullscreen (F11)", &fs)) {
                actions->toggle_fullscreen = 1;
            }
        }

        if (ImGui::CollapsingHeader("Graphics (Restart Required)")) {
            static const char *kRendererLabels[] = { "Vulkan", "Software", "Auto" };
            int ridx = renderer_to_combo(state->draft.renderer);
            if (ImGui::Combo("Renderer", &ridx, kRendererLabels, IM_ARRAYSIZE(kRendererLabels))) {
                state->draft.renderer = combo_to_renderer(ridx);
                state->restart_required = sr_overlay_state_needs_restart(state);
                state->dirty = 1;
            }
            static const char *kQualityLabels[] = { "Auto", "Manual" };
            if (ImGui::Combo(
                    "Quality Mode", &state->draft.quality_mode,
                    kQualityLabels, IM_ARRAYSIZE(kQualityLabels))) {
                state->restart_required = sr_overlay_state_needs_restart(state);
                state->dirty = 1;
            }
            int internal_res = static_cast<int>(state->draft.internal_resolution);
            if (ImGui::SliderInt("Internal Resolution", &internal_res, 1, 8, "%dx")) {
                state->draft.internal_resolution = static_cast<uint32_t>(internal_res);
                state->restart_required = sr_overlay_state_needs_restart(state);
                state->dirty = 1;
            }
            int tex_scale = static_cast<int>(state->draft.texture_scale);
            if (ImGui::SliderInt("Texture Scale", &tex_scale, 1, 5, "%dx")) {
                state->draft.texture_scale = static_cast<uint32_t>(tex_scale);
                state->restart_required = sr_overlay_state_needs_restart(state);
                state->dirty = 1;
            }
            bool skip_startup = state->draft.skip_startup != 0;
            if (ImGui::Checkbox("Skip Startup", &skip_startup)) {
                state->draft.skip_startup = skip_startup ? 1u : 0u;
                state->restart_required = sr_overlay_state_needs_restart(state);
                state->dirty = 1;
            }
        }

        // 3. Post-Processing
        if (ImGui::CollapsingHeader("Post-Processing (Live)", ImGuiTreeNodeFlags_DefaultOpen)) {
            bool raw = state->use_raw_post_chain != 0;
            if (ImGui::Checkbox("Advanced: Raw post_chain", &raw)) {
                state->use_raw_post_chain = raw ? 1 : 0;
                if (!raw) sr_overlay_state_sync_passes_from_config(state);
            }

            if (!raw) {
                ImGui::BeginDisabled(!info->smaa_supported);
                bool smaa = state->pass_smaa != 0;
                if (ImGui::Checkbox("SMAA", &smaa)) {
                    state->pass_smaa = smaa ? 1 : 0;
                    actions->live_changed = 1;
                }
                ImGui::EndDisabled();

                ImGui::BeginDisabled(!info->post_supported);
                ImGui::SameLine();
                bool cas = state->pass_cas != 0;
                if (ImGui::Checkbox("CAS", &cas)) {
                    state->pass_cas = cas ? 1 : 0;
                    actions->live_changed = 1;
                }
                ImGui::SameLine();
                bool bloom = state->pass_bloom != 0;
                if (ImGui::Checkbox("Bloom", &bloom)) {
                    state->pass_bloom = bloom ? 1 : 0;
                    actions->live_changed = 1;
                }
                bool crt = state->pass_crt != 0;
                if (ImGui::Checkbox("CRT Scanlines", &crt)) {
                    state->pass_crt = crt ? 1 : 0;
                    actions->live_changed = 1;
                }
                ImGui::SameLine();
                bool lcd = state->pass_lcd != 0;
                if (ImGui::Checkbox("PSP LCD Grid", &lcd)) {
                    state->pass_lcd = lcd ? 1 : 0;
                    actions->live_changed = 1;
                }

                if (ImGui::SliderFloat(
                        "CAS Sharpness", &state->draft.post_cas_sharpness,
                        0.0f, 1.0f, "%.2f")) {
                    actions->live_changed = 1;
                }
                if (ImGui::SliderFloat(
                        "Bloom Threshold", &state->draft.post_bloom_threshold,
                        0.0f, 2.0f, "%.2f")) {
                    actions->live_changed = 1;
                }
                if (ImGui::SliderFloat(
                        "Bloom Strength", &state->draft.post_bloom_strength,
                        0.0f, 2.0f, "%.2f")) {
                    actions->live_changed = 1;
                }
                if (ImGui::SliderFloat(
                        "CRT Strength", &state->draft.post_crt_strength,
                        0.0f, 1.0f, "%.2f")) {
                    actions->live_changed = 1;
                }
                if (ImGui::SliderFloat(
                        "LCD Strength", &state->draft.post_lcd_strength,
                        0.0f, 1.0f, "%.2f")) {
                    actions->live_changed = 1;
                }

                ImGui::InputText(
                    "Custom (.spv)", state->custom_passes,
                    sizeof(state->custom_passes));
                ImGui::SameLine();
                if (ImGui::Button("Apply Custom")) {
                    actions->live_changed = 1;
                }
                ImGui::TextDisabled("shaders/post/<name>.spv (comma-separated)");
                ImGui::EndDisabled();
            } else {
                ImGui::InputText(
                    "post_chain", state->draft.post_chain,
                    sizeof(state->draft.post_chain));
                ImGui::SameLine();
                if (ImGui::Button("Apply Chain")) {
                    actions->live_changed = 1;
                }
                ImGui::TextDisabled("Active: %s", state->draft.post_chain[0] ? state->draft.post_chain : "off");
            }
        }

        // 4. Input
        if (ImGui::CollapsingHeader("Input", ImGuiTreeNodeFlags_DefaultOpen)) {
            static const char *kInputModeLabels[] = {
                "Auto", "Gamepad", "Keyboard", "Mouse + Keyboard"
            };
            if (ImGui::Combo(
                    "Input Mode", &state->draft.input_mode,
                    kInputModeLabels, IM_ARRAYSIZE(kInputModeLabels))) {
                actions->live_changed = 1;
            }
            if (info->input && info->rebind) build_controls(info, actions);
        }

        // 5. Saves
        if (info->saves && ImGui::CollapsingHeader("Saves")) build_saves(*info->saves, actions);

        // 6. Help
        if (ImGui::CollapsingHeader("Problems?")) {
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 26.0f);
            ImGui::TextUnformatted(
                "Collects the logs, your settings and a description of this computer in one zip "
                "file for a bug report. It has no saves, pictures or game files in it.");
            ImGui::PopTextWrapPos();
            static int collected;   /* frames since; the footer may be out of view */
            if (ImGui::Button("Collect Diagnostics")) actions->collect_diagnostics = collected = 1;
            if (collected && state->status_message[0]) {
                ImGui::TextWrapped("%s", state->status_message);
                if (++collected == 3) ImGui::SetScrollHereY(1.0f);
            }
        }

        ImGui::Separator();

        // 7. Footer
        if (state->restart_required) {
            ImGui::TextColored(
                ImVec4(0.95f, 0.80f, 0.25f, 1.0f),
                "Restart required for Renderer / Resolution / Texture Scale.");
        }
        if (state->status_message[0]) {
            ImVec4 color = state->status_is_error
                ? ImVec4(0.95f, 0.35f, 0.35f, 1.0f)
                : ImVec4(0.45f, 0.90f, 0.55f, 1.0f);
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 26.0f);
            ImGui::TextColored(color, "%s", state->status_message);
            ImGui::PopTextWrapPos();
        }

        ImGui::BeginDisabled(!info->can_save_config);
        if (ImGui::Button("Save to graphics.ini")) {
            actions->save_requested = 1;
        }
        ImGui::EndDisabled();
        if (!info->can_save_config && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("Config persistence disabled (SR_GRAPHICS_CONFIG=0)");
        }
        ImGui::SameLine();
        if (ImGui::Button("Reset Defaults")) {
            actions->reset_requested = 1;
        }
        ImGui::SameLine();
        if (ImGui::Button("Close (F1)")) {
            actions->close_requested = 1;
        }
    }
    ImGui::End();

    if (!open) {
        actions->close_requested = 1;
    }
}

void centered_text(const char *text) {
    float width = ImGui::CalcTextSize(text).x, room = ImGui::GetContentRegionAvail().x;
    if (width < room) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (room - width) * 0.5f);
    ImGui::TextUnformatted(text);
}

// The PSP's own save dialog, in this window's words. The pad moves the cursor (save_picker.c);
// a mouse clicks a row.
void build_save_picker(const SrSavePicker &picker, SrVkImguiActions *actions) {
    static int shown_cursor = -1;
    const ImGuiIO &io = ImGui::GetIO();
    const ImVec2 screen = io.DisplaySize;
    float scale = screen.y / 350.0f;
    if (screen.x / 560.0f < scale) scale = screen.x / 560.0f;
    if (scale < 1.0f) scale = 1.0f;

    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), screen, IM_COL32(0, 0, 0, 150));
    ImGui::SetNextWindowPos(
        ImVec2(screen.x * 0.5f, screen.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(screen.x * 0.86f, screen.y * 0.86f), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f * scale, 10.0f * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f * scale, 4.0f * scale));
    if (ImGui::Begin(
            "##save-slots", nullptr,
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoNav |
                ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::SetWindowFontScale(scale / io.FontGlobalScale);
        const float line = ImGui::GetTextLineHeightWithSpacing();
        const char *const verb = picker.kind == SR_SAVE_PICKER_SAVE ? "Save"
            : picker.kind == SR_SAVE_PICKER_DELETE ? "Delete" : "Load";
        const bool circle = picker.confirm_button == 0x2000u;
        const char *const confirm = sr_input_prompt(circle ? SR_INPUT_CIRCLE : SR_INPUT_CROSS);
        const char *const cancel = sr_input_prompt(circle ? SR_INPUT_CROSS : SR_INPUT_CIRCLE);
        ImGui::Text("%s Game", verb);
        ImGui::Separator();

        bool any = false;
        for (int i = 0; i < picker.count; i++) any = any || sr_save_picker_can_choose(&picker, i);
        if (picker.state == SR_SAVE_PICKER_CONFIRM) {
            const SrSavePickerEntry &entry = picker.entries[picker.cursor];
            char date[32];
            sr_save_host_date(entry.modified, date, sizeof(date));
            ImGui::Dummy(ImVec2(0.0f, line * 2.0f));
            centered_text(
                picker.kind == SR_SAVE_PICKER_SAVE ? "Overwrite this saved game?"
                                                   : "Delete this saved game?");
            ImGui::Dummy(ImVec2(0.0f, line * 0.5f));
            char head[64];
            snprintf(head, sizeof(head), "%s   %s", entry.name, date);
            centered_text(head);
            centered_text(entry.title);
            ImGui::Dummy(ImVec2(0.0f, line));
            const ImVec2 size(80.0f * scale, line * 1.4f);
            ImGui::SetCursorPosX(
                (ImGui::GetWindowWidth() - 2.0f * size.x - ImGui::GetStyle().ItemSpacing.x) * 0.5f);
            for (int yes = 1; yes >= 0; yes--) {
                const bool on = (picker.confirm_yes != 0) == (yes != 0);
                ImGui::PushStyleColor(
                    ImGuiCol_Button,
                    ImGui::GetStyleColorVec4(on ? ImGuiCol_ButtonActive : ImGuiCol_FrameBg));
                if (ImGui::Button(yes ? "Yes" : "No", size)) actions->picker_answer = yes ? 1 : 2;
                ImGui::PopStyleColor();
                if (yes) ImGui::SameLine();
            }
        } else if (!any) {
            ImGui::Dummy(ImVec2(0.0f, line * 3.0f));
            centered_text("There are no saved games.");
        } else {
            const float detail_height = line * 4.0f;
            ImGui::BeginChild(
                "##slots", ImVec2(0.0f, -(detail_height + line * 1.6f)), 0,
                ImGuiWindowFlags_NoNav);
            for (int i = 0; i < picker.count; i++) {
                const SrSavePickerEntry &entry = picker.entries[i];
                char date[32] = "";
                ImGui::PushID(i);
                if (entry.exists) sr_save_host_date(entry.modified, date, sizeof(date));
                ImGui::BeginDisabled(!sr_save_picker_can_choose(&picker, i));
                const float x = ImGui::GetCursorPosX();
                if (ImGui::Selectable("##slot", picker.cursor == i)) actions->picker_choose = i + 1;
                if (picker.cursor == i && shown_cursor != i) ImGui::SetScrollHereY();
                ImGui::SameLine(x);
                ImGui::TextUnformatted(entry.name);
                ImGui::SameLine(x + 60.0f * scale);
                ImGui::TextUnformatted(entry.exists ? entry.title : "(empty)");
                if (entry.exists) {
                    ImGui::SameLine(
                        ImGui::GetContentRegionMax().x - ImGui::CalcTextSize(date).x);
                    ImGui::TextUnformatted(date);
                }
                ImGui::EndDisabled();
                ImGui::PopID();
            }
            shown_cursor = picker.cursor;
            ImGui::EndChild();
            ImGui::Separator();
            ImGui::BeginChild(
                "##detail", ImVec2(0.0f, detail_height), 0,
                ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollbar);
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextUnformatted(picker.entries[picker.cursor].detail);
            ImGui::PopTextWrapPos();
            ImGui::EndChild();
        }
        ImGui::SetCursorPosY(ImGui::GetWindowHeight() - line * 1.5f);
        ImGui::TextDisabled("%s: %s   %s: Back", confirm,
            any && picker.state == SR_SAVE_PICKER_LIST ? verb : "OK", cancel);
        ImGui::SameLine(ImGui::GetContentRegionMax().x - ImGui::CalcTextSize("Back").x);
        if (ImGui::Selectable("Back", false, 0, ImGui::CalcTextSize("Back")))
            actions->picker_cancel = 1;
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
}

}  // namespace

extern "C" {

int sr_vk_imgui_init(const SrVkImguiInitInfo *info) {
    if (g_state.initialized) return 1;
    if (!info || !info->window || !info->instance || !info->physical_device ||
        !info->device || !info->queue || !info->swap_images ||
        info->swap_image_count < 2 || info->swap_image_count > kMaxSwapImages) {
        fprintf(
            stderr,
            "sdl3vk: imgui init skipped (invalid device or swapchain count %u)\n",
            info ? info->swap_image_count : 0u);
        return 0;
    }

    g_state.device = info->device;
    memset(&g_state.stats, 0, sizeof(g_state.stats));

    if (!create_render_pass(info->swap_format) ||
        !create_swap_views(
            info->swap_format, info->swap_extent,
            info->swap_images, info->swap_image_count)) {
        sr_vk_imgui_shutdown();
        return 0;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    g_state.context_created = true;

    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    apply_tactical_theme();

    if (!ImGui_ImplSDL3_InitForVulkan(info->window)) {
        fprintf(stderr, "sdl3vk: ImGui_ImplSDL3_InitForVulkan failed\n");
        sr_vk_imgui_shutdown();
        return 0;
    }
    g_state.sdl3_initialized = true;
    ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_Manual, nullptr, 0);

    ImGui_ImplVulkan_InitInfo vk_info = {};
    vk_info.ApiVersion = VK_API_VERSION_1_1;
    vk_info.Instance = info->instance;
    vk_info.PhysicalDevice = info->physical_device;
    vk_info.Device = info->device;
    vk_info.QueueFamily = info->queue_family;
    vk_info.Queue = info->queue;
    vk_info.PipelineCache = info->pipeline_cache;
    vk_info.RenderPass = g_state.render_pass;
    vk_info.MinImageCount = 2;
    vk_info.ImageCount = info->swap_image_count;
    vk_info.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    vk_info.DescriptorPoolSize = 16;
    vk_info.CheckVkResultFn = check_vk_result;

    if (!ImGui_ImplVulkan_Init(&vk_info)) {
        fprintf(stderr, "sdl3vk: ImGui_ImplVulkan_Init failed\n");
        sr_vk_imgui_shutdown();
        return 0;
    }
    g_state.vulkan_initialized = true;
    g_state.initialized = true;
    fprintf(
        stderr, "sdl3vk: Dear ImGui %s overlay initialized (%u swap images)\n",
        IMGUI_VERSION, info->swap_image_count);
    return 1;
}

int sr_vk_imgui_is_initialized(void) {
    return g_state.initialized ? 1 : 0;
}

void sr_vk_imgui_process_event(const SDL_Event *event) {
    if (!g_state.initialized || !event) return;
    ImGui_ImplSDL3_ProcessEvent(event);
}

int sr_vk_imgui_want_capture_keyboard(void) {
    if (!g_state.initialized) return 0;
    return ImGui::GetIO().WantCaptureKeyboard ? 1 : 0;
}

int sr_vk_imgui_want_capture_mouse(void) {
    if (!g_state.initialized) return 0;
    return ImGui::GetIO().WantCaptureMouse ? 1 : 0;
}

void sr_vk_imgui_set_gamepad(SDL_Gamepad *pad) {
    if (!g_state.sdl3_initialized || pad == g_state.gamepad) return;
    g_state.gamepad = pad;
    ImGui_ImplSDL3_SetGamepadMode(
        ImGui_ImplSDL3_GamepadMode_Manual, &g_state.gamepad, pad ? 1 : 0);
    // Without a controller the backend reports no releases, and a held button would stay down.
    if (!pad) ImGui::GetIO().ClearInputKeys();
}

void sr_vk_imgui_release_swapchain(void) {
    if (!g_state.device) return;
    destroy_swap_views();
}

int sr_vk_imgui_rebuild_swapchain(
    VkFormat swap_format, VkExtent2D swap_extent,
    const VkImage *swap_images, uint32_t swap_image_count) {
    if (!g_state.initialized) return 1;
    destroy_swap_views();
    if (swap_image_count < 2 || swap_image_count > kMaxSwapImages) {
        fprintf(
            stderr, "sdl3vk: imgui rebuild skipped (invalid image count %u)\n",
            swap_image_count);
        return 0;
    }
    if (swap_format != g_state.swap_format) {
        if (g_state.render_pass) {
            vkDestroyRenderPass(g_state.device, g_state.render_pass, nullptr);
            g_state.render_pass = VK_NULL_HANDLE;
        }
        if (!create_render_pass(swap_format))
            return 0;
    }
    if (!create_swap_views(swap_format, swap_extent, swap_images, swap_image_count))
        return 0;
    ImGui_ImplVulkan_SetMinImageCount(2);
    return 1;
}

int sr_vk_imgui_build_frame(
    SrSettingsOverlayState *state, const SrVkImguiFrameInfo *info,
    SrVkImguiActions *actions) {
    if (actions) memset(actions, 0, sizeof(*actions));
    if (!g_state.initialized || !state || !info || !actions) return 0;

    ImGuiIO &io = ImGui::GetIO();
    io.FontGlobalScale = clamp_font_scale(state->draft.ui_scale);

    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    if (info->save_picker) build_save_picker(*info->save_picker, actions);
    if (state->visible) build_settings(state, info, actions);
    ImGui::Render();
    ImDrawData *draw_data = ImGui::GetDrawData();
    if (draw_data) {
        g_state.stats.last_draw_verts = static_cast<uint32_t>(draw_data->TotalVtxCount);
        g_state.stats.last_draw_indices = static_cast<uint32_t>(draw_data->TotalIdxCount);
    }
    return 1;
}


int sr_vk_imgui_record(VkCommandBuffer cmd, uint32_t swap_image_index) {
    if (!g_state.initialized || !cmd || swap_image_index >= g_state.image_count)
        return 0;
    ImDrawData *draw_data = ImGui::GetDrawData();
    if (!draw_data) return 0;

    VkRenderPassBeginInfo begin = {};
    begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    begin.renderPass = g_state.render_pass;
    begin.framebuffer = g_state.framebuffers[swap_image_index];
    begin.renderArea.offset = {0, 0};
    begin.renderArea.extent = g_state.swap_extent;

    vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    ImGui_ImplVulkan_RenderDrawData(draw_data, cmd);
    vkCmdEndRenderPass(cmd);
    g_state.stats.frames_rendered++;
    return 1;
}

void sr_vk_imgui_get_stats(SrVkImguiStats *out) {
    if (out) *out = g_state.stats;
}

void sr_vk_imgui_shutdown(void) {
    if (g_state.vulkan_initialized) {
        ImGui_ImplVulkan_Shutdown();
        g_state.vulkan_initialized = false;
    }
    if (g_state.sdl3_initialized) {
        ImGui_ImplSDL3_Shutdown();
        g_state.sdl3_initialized = false;
        g_state.gamepad = nullptr;
    }
    if (g_state.context_created) {
        ImGui::DestroyContext();
        g_state.context_created = false;
    }
    destroy_swap_views();
    if (g_state.device && g_state.render_pass) {
        vkDestroyRenderPass(g_state.device, g_state.render_pass, nullptr);
        g_state.render_pass = VK_NULL_HANDLE;
    }
    g_state.device = VK_NULL_HANDLE;
    g_state.swap_format = VK_FORMAT_UNDEFINED;
    g_state.swap_extent = {0, 0};
    g_state.initialized = false;
}

}  // extern "C"
