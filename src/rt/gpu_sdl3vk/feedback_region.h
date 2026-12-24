#ifndef GE_SDL3VK_FEEDBACK_REGION_H
#define GE_SDL3VK_FEEDBACK_REGION_H

#include <math.h>
#include <stdint.h>

typedef struct GeVkRegion {
    int32_t x0, y0, x1, y1;
} GeVkRegion;

typedef struct GeVkFeedbackRegion {
    GeVkRegion dirty;
    int valid;
} GeVkFeedbackRegion;

static inline int ge_vk_region_empty(GeVkRegion region) {
    return region.x0 >= region.x1 || region.y0 >= region.y1;
}

static inline int ge_vk_region_overlaps(GeVkRegion a, GeVkRegion b) {
    return !ge_vk_region_empty(a) && !ge_vk_region_empty(b) &&
           a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1;
}

static inline int ge_vk_region_contains(GeVkRegion outer, GeVkRegion inner) {
    return ge_vk_region_empty(inner) ||
           (!ge_vk_region_empty(outer) && outer.x0 <= inner.x0 &&
            outer.y0 <= inner.y0 && outer.x1 >= inner.x1 && outer.y1 >= inner.y1);
}

static inline float ge_vk_region_clamp(float value, int32_t low, int32_t high) {
    return value < (float)low ? (float)low :
           value > (float)high ? (float)high : value;
}

static inline GeVkRegion ge_vk_draw_damage(
    float min_x, float min_y, float max_x, float max_y,
    float scale_x, float scale_y, GeVkRegion scissor) {
    float x0 = min_x * scale_x, y0 = min_y * scale_y;
    float x1 = max_x * scale_x, y1 = max_y * scale_y;
    if (!isfinite(x0) || !isfinite(y0) || !isfinite(x1) || !isfinite(y1))
        return scissor;
    GeVkRegion result = {
        (int32_t)ge_vk_region_clamp(x0 - 1.0f, scissor.x0, scissor.x1),
        (int32_t)ge_vk_region_clamp(y0 - 1.0f, scissor.y0, scissor.y1),
        (int32_t)ge_vk_region_clamp(x1 + 2.0f, scissor.x0, scissor.x1),
        (int32_t)ge_vk_region_clamp(y1 + 2.0f, scissor.y0, scissor.y1),
    };
    return result;
}

static inline void ge_vk_feedback_record(
    GeVkFeedbackRegion *snapshot, GeVkRegion damage) {
    if (!snapshot->valid || ge_vk_region_empty(damage)) return;
    if (ge_vk_region_empty(snapshot->dirty)) {
        snapshot->dirty = damage;
        return;
    }
    if (damage.x0 < snapshot->dirty.x0) snapshot->dirty.x0 = damage.x0;
    if (damage.y0 < snapshot->dirty.y0) snapshot->dirty.y0 = damage.y0;
    if (damage.x1 > snapshot->dirty.x1) snapshot->dirty.x1 = damage.x1;
    if (damage.y1 > snapshot->dirty.y1) snapshot->dirty.y1 = damage.y1;
}

static inline int ge_vk_feedback_copy_region(
    GeVkFeedbackRegion *snapshot, GeVkRegion whole, GeVkRegion sampled,
    GeVkRegion *copy) {
    if (!snapshot->valid) {
        *copy = whole;
        snapshot->valid = 1;
    } else {
        if (!ge_vk_region_overlaps(snapshot->dirty, sampled)) return 0;
        *copy = snapshot->dirty;
    }
    snapshot->dirty = (GeVkRegion){0, 0, 0, 0};
    return 1;
}

static inline GeVkRegion ge_vk_region_intersect(GeVkRegion a, GeVkRegion b) {
    if (a.x0 < b.x0) a.x0 = b.x0;
    if (a.y0 < b.y0) a.y0 = b.y0;
    if (a.x1 > b.x1) a.x1 = b.x1;
    if (a.y1 > b.y1) a.y1 = b.y1;
    return a;
}

/* A destination-aware draw reads the target only where it writes, from a copy made before it. Draws
 * that do not touch each other can share one copy: a group collects them until one would read what an
 * earlier draw of the group has written. */
enum { GE_VK_GROUP_DRAWS = 64 };

typedef struct GeVkDestinationGroup {
    GeVkRegion written[GE_VK_GROUP_DRAWS];
    GeVkRegion copies[GE_VK_GROUP_DRAWS]; /* what the destination-aware draws read */
    uint32_t draws, copy_count;
} GeVkDestinationGroup;

/* Adds the next draw. Returns 0, without adding it, when the group must end before it. */
static inline int ge_vk_destination_group_add(
    GeVkDestinationGroup *group, GeVkRegion area, int reads_destination) {
    if (group->draws == GE_VK_GROUP_DRAWS) return 0;
    if (reads_destination) {
        for (uint32_t i = 0; i < group->draws; i++)
            if (ge_vk_region_overlaps(group->written[i], area)) return 0;
        if (!ge_vk_region_empty(area)) group->copies[group->copy_count++] = area;
    }
    group->written[group->draws++] = area;
    return 1;
}

#endif
