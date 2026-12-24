#include "gpu_sdl3vk/shader_state.h"
#include "gpu_sdl3vk/feedback_region.h"
#include "gpu_sdl3vk/present_cache.h"
#include "gpu_sdl3vk/present_layout.h"
#include "gpu_sdl3vk/tnl_classes.h"
#include "gpu_sdl3vk/upload_scale.h"
#include "gpu_sdl3vk/uv_limits.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int s_failures;

static void fail(const char *name) {
    fprintf(stderr, "FAIL: %s\n", name);
    s_failures++;
}

static void check_u32(
    const char *name, uint32_t actual, uint32_t expected) {
    if (actual != expected) {
        fprintf(
            stderr, "FAIL: %s: got 0x%08x, expected 0x%08x\n",
            name, actual, expected);
        s_failures++;
    }
}

static uint32_t shader_flags(const GeVkShaderState *state) {
    return (uint32_t)state->config[0] >> 8;
}

static void test_direct_classification(void) {
    GeState state;
    memset(&state, 0, sizeof(state));
    state.fbfmt = 3;
    if (!ge_vk_shader_direct_compatible(&state))
        fail("basic state rejected from direct path");

    state.blend_enable = 1;
    state.blend_mode = 2u | (3u << 4);
    if (!ge_vk_shader_direct_compatible(&state))
        fail("source-alpha blend rejected from direct path");

    state.dither_enable = 1;
    if (ge_vk_shader_direct_compatible(&state))
        fail("blend-before-dither ordering admitted to direct path");
    state.dither_enable = 0;

    state.blend_mode = 6u | (3u << 4);
    if (ge_vk_shader_direct_compatible(&state))
        fail("double-source-alpha blend admitted to direct path");
    state.blend_enable = 0;

    state.logic_op_enable = 1;
    if (ge_vk_shader_direct_compatible(&state))
        fail("logic operation admitted to direct path");
    state.logic_op_enable = 0;

    state.mask_rgb = 1;
    if (ge_vk_shader_direct_compatible(&state))
        fail("native RGB mask admitted to direct path");
    state.mask_rgb = 0;

    state.clear = 1;
    if (ge_vk_shader_direct_compatible(&state))
        fail("clear admitted to direct path");
}

static void test_stencil_classification(void) {
    GeState state;
    memset(&state, 0, sizeof(state));
    state.fbfmt = 1;
    state.stencil_test_enable = 1;
    state.stencil_test = 1u | (0x66u << 8) | (0xffu << 16);
    state.stencil_op = 4u << 16;
    if (!ge_vk_shader_direct_compatible(&state))
        fail("constant 5551 stencil increment rejected");
    if (!ge_vk_shader_direct_stencil_write(&state))
        fail("direct stencil write not reported");

    state.stencil_op = 1u << 8;
    if (ge_vk_shader_direct_compatible(&state))
        fail("depth-fail stencil mutation admitted to direct path");
    state.stencil_op = 4u << 16;

    state.mask_alpha = 0xff;
    if (ge_vk_shader_direct_compatible(&state))
        fail("masked stencil write admitted to direct path");
    state.mask_alpha = 0;

    state.fbfmt = 3;
    if (ge_vk_shader_direct_compatible(&state))
        fail("destination-dependent 8888 stencil increment admitted");
}

static void test_state_packing(void) {
    GeState source;
    GeVkShaderState state;
    uint32_t expected_flags =
        GE_VK_SHADER_TEXTURE |
        GE_VK_SHADER_TEXTURE_RGBA |
        GE_VK_SHADER_COLOR_DOUBLE |
        GE_VK_SHADER_FOG |
        GE_VK_SHADER_DEPTH_RANGE |
        GE_VK_SHADER_NEAREST |
        GE_VK_SHADER_COLOR_TEST |
        GE_VK_SHADER_DITHER |
        GE_VK_SHADER_STENCIL |
        GE_VK_SHADER_CLAMP_U |
        GE_VK_SHADER_CLAMP_V;
    memset(&source, 0, sizeof(source));
    source.fbfmt = 2;
    source.tex_enable = 1;
    source.tex_addr = 0x04010000u;
    source.tex_func = 3u | 0x100u | 0x10000u;
    source.tex_filter = 0;
    source.tex_wrap = 1u | (1u << 8);
    source.tex_w = 64;
    source.tex_h = 128;
    source.tex_env = 0x00112233u;
    source.fog_enable = 1;
    source.fog_color = 0x00445566u;
    source.atest_enable = 1;
    source.atest = 6u | (0x77u << 8) | (0xf0u << 16);
    source.minz = 0x1234;
    source.maxz = 0xabcd;
    source.color_test_enable = 1;
    source.color_test = 3;
    source.color_ref = 0x00778899u;
    source.color_test_mask = 0x00aabbccu;
    source.clut_fmt = 0x01234567u;
    source.stencil_test_enable = 1;
    source.stencil_test = 5u | (0x66u << 8) | (0xf0u << 16);
    source.stencil_op = 1u | (2u << 8) | (3u << 16);
    source.mask_alpha = 0x78;
    source.dither_enable = 1;
    source.dith[0][0] = -4;
    source.dith[0][1] = -3;
    source.dith[0][2] = -2;
    source.dith[0][3] = -1;
    source.blend_enable = 1;
    source.blend_mode = 6u | (9u << 4) | (2u << 8);
    source.blend_fixa = 0x00123456u;
    source.blend_fixb = 0x00654321u;
    source.mask_rgb = 0x00abcdefu;
    source.logic_op_enable = 1;
    source.logic_op = 6;
    source.ztest_enable = 1;
    source.ztest = 7;
    source.zwrite_disable = 0;

    ge_vk_shader_state_build(&source, 1, 0, 4, &state);
    check_u32("push constant size", sizeof(state), 128);
    check_u32("shader flags", shader_flags(&state), expected_flags);
    check_u32("texture function", (uint32_t)state.config[0] & 7u, 3);
    check_u32("alpha test", (uint32_t)state.config[1], source.atest);
    check_u32("minimum depth", (uint32_t)state.config[2], source.minz);
    check_u32("maximum depth", (uint32_t)state.config[3], source.maxz);
    check_u32("texture environment", state.texture[0], 0x00112233u);
    check_u32("fog color", state.texture[1], 0x00445566u);
    check_u32("texture dimensions", state.texture[2], 64u | (128u << 16));
    check_u32("color-test function", (uint32_t)state.color_test[0], 3);
    check_u32("color-test reference", (uint32_t)state.color_test[1], 0x00778899u);
    check_u32("color-test mask", (uint32_t)state.color_test[2], 0x00aabbccu);
    check_u32(
        "CLUT and wrap state", (uint32_t)state.color_test[3],
        source.clut_fmt | (1u << 30) | (1u << 31));
    check_u32("stencil test", (uint32_t)state.stencil[0], source.stencil_test);
    check_u32("stencil operations", (uint32_t)state.stencil[1], source.stencil_op);
    check_u32("stencil write mask", (uint32_t)state.stencil[2], 0x78);
    check_u32("framebuffer format", (uint32_t)state.stencil[3], 2);
    check_u32("signed dither row", (uint32_t)state.dither[0], 0xfedcu);
    check_u32("blend enabled", (uint32_t)state.blend[0], 1);
    check_u32("blend mode", (uint32_t)state.blend[1], source.blend_mode);
    check_u32("fixed source", (uint32_t)state.blend[2], 0x00123456u);
    check_u32("fixed destination", (uint32_t)state.blend[3], 0x00654321u);
    check_u32(
        "native write mask", (uint32_t)state.fragment[0], 0x78abcdefu);
    check_u32("logic state", (uint32_t)state.fragment[1], 1u | (6u << 8));
    check_u32(
        "depth state", (uint32_t)state.fragment[3],
        1u | (7u << 8) | (1u << 16) | (4u << 24));
}

static void test_clear_packing(void) {
    GeState source;
    GeVkShaderState state;
    memset(&source, 0, sizeof(source));
    source.clear = 1;
    source.clear_mode = 0x500;
    source.tex_enable = 1;
    source.tex_addr = 0x04010000u;
    source.atest_enable = 1;
    source.color_test_enable = 1;
    source.stencil_test_enable = 1;
    source.blend_enable = 1;
    source.logic_op_enable = 1;

    ge_vk_shader_state_build(&source, 1, 1, 8, &state);
    check_u32(
        "clear flags", shader_flags(&state), GE_VK_SHADER_CLEAR);
    check_u32("clear alpha test", (uint32_t)state.config[1], 1);
    check_u32("clear color test", (uint32_t)state.color_test[0], 1);
    check_u32("clear stencil test", (uint32_t)state.stencil[0], 1);
    check_u32("clear blend", (uint32_t)state.blend[0], 0);
    check_u32("clear logic", (uint32_t)state.fragment[1] & 1u, 0);
    check_u32("clear mode", (uint32_t)state.fragment[2], 0x500);
    check_u32(
        "clear render scale", (uint32_t)state.fragment[3] >> 24, 8);
}

static void test_invalid_render_scale(void) {
    GeState source;
    GeVkShaderState state;
    memset(&source, 0, sizeof(source));
    ge_vk_shader_state_build(&source, 0, 0, 0, &state);
    check_u32(
        "invalid render scale defaults to one",
        (uint32_t)state.fragment[3] >> 24, 1);
}

static void test_indexed_framebuffer(void) {
    GeState state;
    memset(&state, 0, sizeof(state));
    state.tex_fmt = 7;
    state.tex_bufw = 512;
    if (!ge_vk_indexed_framebuffer_compatible(&state, 3, 512, 16))
        fail("compatible indexed framebuffer rejected");
    if (!ge_vk_indexed_framebuffer_compatible(&state, 3, 512, 0))
        fail("indexed framebuffer base rejected");
    if (ge_vk_indexed_framebuffer_compatible(&state, 1, 512, 0))
        fail("16-bit framebuffer admitted for 32-bit indices");
    if (ge_vk_indexed_framebuffer_compatible(&state, 3, 256, 0))
        fail("mismatched framebuffer stride admitted");
    if (ge_vk_indexed_framebuffer_compatible(&state, 3, 512, 2))
        fail("unaligned framebuffer offset admitted");
    state.tex_swizzle = 1;
    if (ge_vk_indexed_framebuffer_compatible(&state, 3, 512, 0))
        fail("swizzled indexed framebuffer admitted");
    state.tex_swizzle = 0;
    state.tex_fmt = 6;
    if (ge_vk_indexed_framebuffer_compatible(&state, 3, 512, 0))
        fail("16-bit indices admitted");
    state.tex_fmt = 7;
    state.tex_bufw = 0;
    if (ge_vk_indexed_framebuffer_compatible(&state, 3, 512, 0))
        fail("mismatched default indexed stride admitted");
    if (!ge_vk_indexed_framebuffer_compatible(&state, 3, 4, 0))
        fail("matching default indexed stride rejected");
}

static void test_indexed_palette_keys(void) {
    GeState state;
    memset(&state, 0, sizeof(state));
    for (uint32_t format = 4; format <= 7; format++) {
        state.tex_fmt = format;
        uint64_t original = ge_vk_texture_palette_key(&state);
        state.clutram[0] ^= 0x80u;
        if (ge_vk_texture_palette_key(&state) == original)
            fail("indexed palette data omitted from texture key");
        state.clutram[0] ^= 0x80u;
        state.clut_fmt ^= 0x100u;
        if (ge_vk_texture_palette_key(&state) == original)
            fail("indexed palette format omitted from texture key");
        state.clut_fmt ^= 0x100u;
        if (ge_vk_texture_palette_key(&state) != original)
            fail("unchanged indexed palette key not stable");
    }
    uint64_t blank = ge_vk_texture_palette_key(&state);
    for (size_t i = 0; i < sizeof(state.clutram); i++) {
        state.clutram[i] ^= 1u;
        if (ge_vk_texture_palette_key(&state) == blank)
            fail("palette byte omitted from texture key");
        state.clutram[i] ^= 1u;
    }
    state.tex_fmt = 3;
    if (ge_vk_texture_palette_key(&state) != 0)
        fail("direct-color texture depends on palette");
    state.tex_fmt = 8;
    if (ge_vk_texture_palette_key(&state) != 0)
        fail("compressed texture depends on palette");
}

static void test_present_cache(void) {
    SrVkPresentCache cache = {0};
    if (sr_vk_present_can_reuse(&cache, 1, 0))
        fail("uninitialized presentation cache reused a frame");
    sr_vk_present_record(&cache, 1);
    if (!sr_vk_present_can_reuse(&cache, 1, 0))
        fail("unchanged presentation not reused");
    if (sr_vk_present_can_reuse(&cache, 2, 0) ||
        sr_vk_present_can_reuse(&cache, 1, 1) ||
        sr_vk_present_can_reuse(&cache, 0, 0))
        fail("changed, exposed, or software presentation reused");
    for (unsigned i = 0; i < SR_VK_PRESENT_MAX_REUSES; i++) {
        if (!sr_vk_present_can_reuse(&cache, 1, 0))
            fail("presentation revalidation triggered too early");
        sr_vk_present_reused(&cache);
    }
    if (sr_vk_present_can_reuse(&cache, 1, 0))
        fail("unchanged presentation not periodically revalidated");
    sr_vk_present_record(&cache, 1);
    if (!sr_vk_present_can_reuse(&cache, 1, 0))
        fail("presentation reuse not restored after revalidation");
    sr_vk_present_invalidate(&cache);
    if (sr_vk_present_can_reuse(&cache, 1, 0))
        fail("invalidated presentation reused");
    sr_vk_present_record(&cache, 0);
    if (sr_vk_present_can_reuse(&cache, 0, 0))
        fail("software frame entered presentation cache");
}

static void test_feedback_regions(void) {
    GeVkRegion whole = {0, 0, 16, 16};
    GeVkRegion copy, left = {0, 0, 4, 4}, right = {12, 12, 16, 16};
    GeVkFeedbackRegion snapshot = {0};
    if (!ge_vk_feedback_copy_region(&snapshot, whole, left, &copy) ||
        memcmp(&copy, &whole, sizeof(copy)) != 0)
        fail("initial feedback snapshot must copy the full image");
    ge_vk_feedback_record(&snapshot, left);
    if (ge_vk_feedback_copy_region(&snapshot, whole, right, &copy))
        fail("disjoint feedback read unnecessarily copied");
    ge_vk_feedback_record(&snapshot, right);
    if (!ge_vk_feedback_copy_region(&snapshot, whole, right, &copy) ||
        memcmp(&copy, &whole, sizeof(copy)) != 0)
        fail("feedback copy did not preserve all pending damage");
    if (ge_vk_feedback_copy_region(&snapshot, whole, left, &copy))
        fail("unchanged feedback snapshot was not reused");

    GeVkRegion scissor = {5, 6, 40, 45};
    GeVkRegion bounds = ge_vk_draw_damage(2.5f, 3.5f, 7.25f, 8.25f, 4, 4, scissor);
    GeVkRegion expected = {9, 13, 31, 35};
    if (memcmp(&bounds, &expected, sizeof(bounds)) != 0)
        fail("scaled feedback damage bounds");
    bounds = ge_vk_draw_damage(NAN, 1.0f, 2.0f, 3.0f, 4, 4, scissor);
    if (memcmp(&bounds, &scissor, sizeof(bounds)) != 0)
        fail("non-finite feedback bounds must use the scissor");

    uint32_t target[16][16] = {{0}}, image[16][16] = {{0}};
    uint32_t random = 0x12345678u;
    memset(&snapshot, 0, sizeof(snapshot));
    for (uint32_t iteration = 1; iteration <= 1000; iteration++) {
        GeVkRegion damage, sample;
        random = random * 1664525u + 1013904223u;
        damage.x0 = (int32_t)(random % 16u);
        random = random * 1664525u + 1013904223u;
        damage.y0 = (int32_t)(random % 16u);
        random = random * 1664525u + 1013904223u;
        damage.x1 = damage.x0 + 1 + (int32_t)(random % (uint32_t)(16 - damage.x0));
        random = random * 1664525u + 1013904223u;
        damage.y1 = damage.y0 + 1 + (int32_t)(random % (uint32_t)(16 - damage.y0));
        for (int y = damage.y0; y < damage.y1; y++)
            for (int x = damage.x0; x < damage.x1; x++)
                target[y][x] = iteration;
        ge_vk_feedback_record(&snapshot, damage);

        random = random * 1664525u + 1013904223u;
        sample.x0 = (int32_t)(random % 16u);
        random = random * 1664525u + 1013904223u;
        sample.y0 = (int32_t)(random % 16u);
        random = random * 1664525u + 1013904223u;
        sample.x1 = sample.x0 + 1 + (int32_t)(random % (uint32_t)(16 - sample.x0));
        random = random * 1664525u + 1013904223u;
        sample.y1 = sample.y0 + 1 + (int32_t)(random % (uint32_t)(16 - sample.y0));
        if (ge_vk_feedback_copy_region(&snapshot, whole, sample, &copy)) {
            for (int y = copy.y0; y < copy.y1; y++)
                for (int x = copy.x0; x < copy.x1; x++)
                    image[y][x] = target[y][x];
        }
        for (int y = sample.y0; y < sample.y1; y++)
            for (int x = sample.x0; x < sample.x1; x++)
                if (image[y][x] != target[y][x]) {
                    fail("feedback snapshot differs from full-copy reference");
                    return;
                }
    }
}

static void test_present_layout(void) {
    SrVkPresentRect rect;
    if (!sr_vk_present_rect(1920, 1088, &rect) ||
        rect.x != 0 || rect.y != 0 ||
        rect.width != 1920 || rect.height != 1088) {
        fail("native-aspect Retina presentation rectangle");
    }
    if (!sr_vk_present_rect(1920, 1200, &rect) ||
        rect.x != 0 || rect.y != 56 ||
        rect.width != 1920 || rect.height != 1088) {
        fail("letterboxed presentation rectangle");
    }
    if (!sr_vk_present_rect(1000, 300, &rect) ||
        rect.x != 235 || rect.y != 0 ||
        rect.width != 529 || rect.height != 300) {
        fail("pillarboxed presentation rectangle");
    }
    if (!sr_vk_present_rect(1, 1, &rect) ||
        rect.width != 1 || rect.height != 1) {
        fail("minimum presentation rectangle");
    }
    if (sr_vk_present_rect(0, 1088, &rect))
        fail("zero-width presentation rectangle accepted");

    SrVkCaptureLayout capture;
    if (!sr_vk_capture_layout(960, 544, 0, &capture) ||
        capture.width != 480 || capture.height != 272 ||
        capture.source_step != 2 || capture.sample_offset != 1) {
        fail("logical-resolution Vulkan capture layout");
    }
    if (!sr_vk_capture_layout(960, 544, 1, &capture) ||
        capture.width != 960 || capture.height != 544 ||
        capture.source_step != 1 || capture.sample_offset != 0) {
        fail("internal-resolution Vulkan capture layout");
    }
    if (sr_vk_capture_layout(960, 545, 0, &capture))
        fail("non-integral Vulkan capture layout accepted");

    SrVkExtent extent;
    if (!sr_vk_internal_extent(2, &extent) ||
        extent.width != 960 || extent.height != 544) {
        fail("2x Vulkan internal extent");
    }
    if (!sr_vk_internal_extent(8, &extent) ||
        extent.width != 3840 || extent.height != 2176) {
        fail("8x Vulkan internal extent");
    }
    if (sr_vk_internal_extent(0, &extent))
        fail("zero Vulkan internal resolution accepted");
}

static void test_upload_scale(void) {
    SrVkUploadScalePlan plan;
    if (!sr_vk_upload_scale_plan(512, 512, 4, 1, 0, &plan))
        fail("4x GPU upload plan rejected");
    if (!plan.use_gpu || plan.fallback ||
        plan.physical_width != 2048 || plan.physical_height != 2048 ||
        plan.logical_bytes != 512u * 512u * 4u ||
        plan.host_bytes != 512u * 512u * 4u ||
        plan.expanded_pixels != 2048u * 2048u) {
        fail("4x GPU upload plan mismatch");
    }

    if (!sr_vk_upload_scale_plan(512, 512, 4, 1, 1, &plan) ||
        plan.use_gpu || !plan.fallback ||
        plan.host_bytes != 2048u * 2048u * 4u) {
        fail("forced CPU upload plan mismatch");
    }
    if (!sr_vk_upload_scale_plan(512, 512, 2, 0, 0, &plan) ||
        plan.use_gpu || !plan.fallback ||
        plan.physical_width != 1024 || plan.physical_height != 1024 ||
        plan.host_bytes != 1024u * 1024u * 4u) {
        fail("capability fallback upload plan mismatch");
    }
    if (!sr_vk_upload_scale_plan(512, 512, 1, 1, 0, &plan) ||
        plan.use_gpu || plan.fallback ||
        plan.logical_bytes != plan.host_bytes ||
        plan.expanded_pixels != 512u * 512u) {
        fail("native-resolution upload plan mismatch");
    }
    if (sr_vk_upload_scale_plan(UINT32_MAX, 1, 2, 1, 0, &plan))
        fail("overflowing upload width accepted");
    if (sr_vk_upload_scale_plan(UINT32_MAX, UINT32_MAX, 1, 1, 0, &plan))
        fail("overflowing upload byte count accepted");
    if (sr_vk_upload_scale_plan(512, 512, 0, 1, 0, &plan))
        fail("zero upload scale accepted");
}

static void test_tnl_classes(void) {
    uint32_t mask = 0;
    if (!ge_vk_tnl_class_mask(NULL, &mask) ||
        mask != GE_VK_TNL_CLASS_ALL) {
        fail("default GPU T&L classes");
    }
    if (!ge_vk_tnl_class_mask(
            "direct,sprites", &mask) ||
        mask !=
            (GE_VK_TNL_CLASS_DIRECT |
             GE_VK_TNL_CLASS_SPRITES)) {
        fail("selected GPU T&L classes");
    }
    if (!ge_vk_tnl_class_mask(
            "preprocess,points,preprocess", &mask) ||
        mask !=
            (GE_VK_TNL_CLASS_PREPROCESS |
             GE_VK_TNL_CLASS_POINTS)) {
        fail("duplicate GPU T&L classes");
    }
    if (ge_vk_tnl_class_mask("triangles", &mask))
        fail("unknown GPU T&L class accepted");
    if (ge_vk_tnl_class_mask("direct,", &mask))
        fail("trailing GPU T&L class delimiter accepted");
    if (ge_vk_tnl_class_mask("direct", NULL))
        fail("null GPU T&L class output accepted");
}

/* Runs random draws, some of which read the target through a copy, once with a full copy before each
 * of those and once with the grouped partial copies. Both must read and write the same values. */
static void test_destination_groups(void) {
    enum { W = 16, H = 12, DRAWS = 200 };
    static struct { GeVkRegion area; int reads; } draws[DRAWS];
    uint32_t reference[W * H], target[W * H], copy[W * H];
    uint32_t seed = 0x2468ace1u, copies = 0, readers = 0;
    GeVkDestinationGroup group;
    GeVkRegion left = {0, 0, 4, 4}, right = {4, 0, 8, 4}, overlap = {3, 3, 5, 5};

    group.draws = group.copy_count = 0;
    if (!ge_vk_destination_group_add(&group, left, 1) ||
        !ge_vk_destination_group_add(&group, right, 1) || group.copy_count != 2)
        fail("separate draws must share a destination copy");
    if (ge_vk_destination_group_add(&group, overlap, 1))
        fail("a draw read what its own group had written");
    if (!ge_vk_destination_group_add(&group, overlap, 0) || group.copy_count != 2)
        fail("a draw that does not read the target must not end the group");

    memset(reference, 0, sizeof reference);
    memset(target, 0, sizeof target);
    memset(copy, 0xff, sizeof copy);
    for (int i = 0; i < DRAWS; i++) {
        seed = seed * 1664525u + 1013904223u;
        draws[i].area.x0 = (int32_t)(seed >> 8) % W;
        draws[i].area.y0 = (int32_t)(seed >> 16) % H;
        draws[i].area.x1 = draws[i].area.x0 + (int32_t)(seed >> 24) % 5;
        draws[i].area.y1 = draws[i].area.y0 + (int32_t)(seed >> 28) % 5;
        draws[i].area = ge_vk_region_intersect(draws[i].area, (GeVkRegion){0, 0, W, H});
        draws[i].reads = (seed >> 5 & 3u) != 0;
        readers += (uint32_t)draws[i].reads;
    }
    for (int i = 0, ready = 0; i < DRAWS; i++) {
        if (draws[i].reads && i >= ready) {
            group.draws = group.copy_count = 0;
            for (ready = i; ready < DRAWS; ready++)
                if (!ge_vk_destination_group_add(&group, draws[ready].area, draws[ready].reads))
                    break;
            for (uint32_t c = 0; c < group.copy_count; c++)
                for (int y = group.copies[c].y0; y < group.copies[c].y1; y++)
                    for (int x = group.copies[c].x0; x < group.copies[c].x1; x++)
                        copy[y * W + x] = target[y * W + x];
            copies++;
        }
        for (int y = draws[i].area.y0; y < draws[i].area.y1; y++)
            for (int x = draws[i].area.x0; x < draws[i].area.x1; x++) {
                int at = y * W + x;
                reference[at] = (draws[i].reads ? reference[at] * 31u : 0u) + (uint32_t)i + 1u;
                target[at] = (draws[i].reads ? copy[at] * 31u : 0u) + (uint32_t)i + 1u;
            }
        if (memcmp(reference, target, sizeof target)) {
            fail("grouped destination copies differ from full copies");
            return;
        }
    }
    if (copies >= readers) fail("grouping saved no destination copies");
}

/* psp.frag's filter on one axis: the first texel and the weight, of 256, of the one after it. */
static void filter_axis(float coordinate, int *base, int *weight) {
    float position = coordinate - 0.5f;
    *base = (int)floorf(position);
    *weight = (int)((position - floorf(position)) * 256.0f);
}

/* Draws `pixels` PSP pixels, u from u0 to u1, `scale` samples each. Returns how many samples
 * mix in a texel outside [first, last]. */
static int stray_samples(
    float u0, float u1, int pixels, int scale, int first, int last,
    const GeVkUvLimits *limits) {
    int stray = 0;
    for (int i = 0; i < pixels * scale; i++) {
        float u = u0 + (u1 - u0) * ((float)i + 0.5f) / (float)(pixels * scale);
        int base, weight;
        if (limits) u = fminf(fmaxf(u, limits->u0), limits->u1);
        filter_axis(u, &base, &weight);
        if (base < first || base + (weight != 0) > last) stray++;
    }
    return stray;
}

static void check_limits(
    const char *name, GeVkUvLimits got, float u0, float v0, float u1, float v1) {
    if (got.u0 != u0 || got.v0 != v0 || got.u1 != u1 || got.v1 != v1) {
        fprintf(
            stderr, "FAIL: %s: got (%g,%g)-(%g,%g), expected (%g,%g)-(%g,%g)\n",
            name, got.u0, got.v0, got.u1, got.v1, u0, v0, u1, v1);
        s_failures++;
    }
}

/* A line of text drawn 1:1: 224 texels of a texture 256 wide whose rows are 224 long, so that
 * texel 224 is not part of the picture. */
static void test_uv_limits(void) {
    const float x[4] = {183, 407, 407, 183}, y[4] = {85, 85, 101, 101};
    const float u[4] = {0, 224, 224, 0}, v[4] = {0, 0, 16, 16};
    GeVkUvLimits first = ge_vk_uv_limits_triangle(x, y, u, v, 1.0f, 1.0f);
    const float x2[3] = {x[0], x[2], x[3]}, y2[3] = {y[0], y[2], y[3]};
    const float u2[3] = {u[0], u[2], u[3]}, v2[3] = {v[0], v[2], v[3]};
    check_limits("first triangle of a 1:1 quad", first, 0.5f, 0.5f, 223.5f, 15.5f);
    check_limits(
        "second triangle of a 1:1 quad",
        ge_vk_uv_limits_triangle(x2, y2, u2, v2, 1.0f, 1.0f), 0.5f, 0.5f, 223.5f, 15.5f);
    check_u32("strays at 1x", (uint32_t)stray_samples(0, 224, 224, 1, 0, 223, NULL), 0);
    for (int scale = 2; scale <= 8; scale++) {
        if (!stray_samples(0, 224, 224, scale, 0, 223, NULL))
            fail("the unlimited draw should read outside its texels above 1x");
        check_u32(
            "strays with limits",
            (uint32_t)stray_samples(0, 224, 224, scale, 0, 223, &first), 0);
    }

    check_limits(
        "flipped sprite", ge_vk_uv_limits_rect(32, 16, 0, 0, -1, -1, 1, 1),
        0.5f, 0.5f, 31.5f, 15.5f);
    /* Enlarged: the outermost PSP pixel already samples nearer to the edge than half a texel. */
    check_limits(
        "enlarged sprite", ge_vk_uv_limits_rect(8, 8, 24, 24, 0.5f, 0.25f, 1, 1),
        8.25f, 8.125f, 23.75f, 23.875f);
    /* Reduced: half a texel is enough to stay inside; the picture is not cropped further. */
    check_limits(
        "reduced sprite", ge_vk_uv_limits_rect(0, 0, 64, 64, 4, 2, 1, 1),
        0.5f, 0.5f, 63.5f, 63.5f);
    /* A replacement four times as large keeps the detail of its own outer texels. */
    check_limits(
        "replaced texture", ge_vk_uv_limits_rect(0, 0, 128, 64, 1, 1, 0.25f, 0.5f),
        0.125f, 0.25f, 127.875f, 63.75f);
    /* One texel stretched over the draw: nothing to limit. */
    check_limits(
        "single texel", ge_vk_uv_limits_rect(3.5f, 3.5f, 3.5f, 3.5f, 0, 0, 1, 1),
        3.5f, 3.5f, 3.5f, 3.5f);
    check_limits(
        "part of a texel", ge_vk_uv_limits_rect(3, 0, 3.5f, 8, 2, 1, 1, 1),
        3.25f, 0.5f, 3.25f, 7.5f);
    const float rx[3] = {0, 16, 0}, ry[3] = {0, 0, 32};
    const float ru[3] = {0, 0, 32}, rv[3] = {16, 0, 16};
    check_limits(
        "quarter turn", ge_vk_uv_limits_triangle(rx, ry, ru, rv, 1, 1),
        0.5f, 0.5f, 31.5f, 15.5f);
    const float dx[3] = {4, 4, 4}, dy[3] = {0, 8, 16};
    check_limits(
        "degenerate triangle", ge_vk_uv_limits_triangle(dx, dy, ru, rv, 1, 1),
        0.0f, 0.0f, 32.0f, 16.0f);
}

int main(void) {
    test_direct_classification();
    test_stencil_classification();
    test_state_packing();
    test_clear_packing();
    test_invalid_render_scale();
    test_indexed_framebuffer();
    test_indexed_palette_keys();
    test_present_cache();
    test_feedback_regions();
    test_destination_groups();
    test_present_layout();
    test_upload_scale();
    test_tnl_classes();
    test_uv_limits();
    if (s_failures) {
        fprintf(stderr, "%d Vulkan shader-state test(s) failed\n", s_failures);
        return 1;
    }
    printf("Vulkan shader-state tests passed\n");
    return 0;
}
