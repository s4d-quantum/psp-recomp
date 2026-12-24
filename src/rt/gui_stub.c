/* Headless / software-only GUI stub for builds without a hardware presenter. */

#include "recomp.h"
#include "savedata.h"

#include <stdint.h>
#include <stdio.h>

static int s_on;

int gui_init(const char *title) {
    (void)title;
    s_on = 1;
    fprintf(stderr, "gui_init: headless software stub (no window backend)\n");
    return 1;
}

void gui_shutdown(void) {
    s_on = 0;
}

int gui_on(void) {
    return s_on;
}

uint32_t gui_buttons(void) {
    return 0;
}

void gui_analog(uint8_t *lx, uint8_t *ly) {
    if (lx) *lx = 128;
    if (ly) *ly = 128;
}

int gui_pad_present(void) {
    return 0;
}

int gui_draws_save_dialog(void) {
    return 0;
}

int gui_message(const char *text, int yes_no, int allow_cancel, int default_no) {
    (void)allow_cancel;
    if (text && text[0]) fprintf(stderr, "gui_message: %s\n", text);
    return yes_no && default_no ? 2 : 1;
}

int gui_capture_next(const char *path) {
    (void)path;
    return 0;
}

double gui_last_gpu_ms(void) {
    return -1.0;
}

int gui_last_gpu_sample(uint64_t *flip, double *milliseconds) {
    (void)flip;
    (void)milliseconds;
    return 0;
}

int gui_thermal_state(void) {
    return -1;
}

int gui_last_backend_timing(SrBackendTiming *timing) {
    (void)timing;
    return 0;
}

int gui_framebuffer_stats(SrFramebufferStats *stats) {
    (void)stats;
    return 0;
}

void gui_present(uint32_t address, int format, uint32_t stride) {
    (void)address;
    (void)format;
    (void)stride;
}
