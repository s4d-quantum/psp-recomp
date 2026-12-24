/* Changing bindings and naming buttons; see input_bind.h. */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "input_bind.h"

#include <stdio.h>
#include <string.h>

SrInputBinding *sr_input_bind_slot(SrInputConfig *config, SrInputDevice device, int row) {
    if (!config || row < 0 || row >= SR_INPUT_ROWS) return NULL;
    if (row >= SR_INPUT_ACTIONS)
        return device == SR_INPUT_KEYBOARD ? &config->analog_keyboard[row - SR_INPUT_ACTIONS] : NULL;
    switch (device) {
    case SR_INPUT_KEYBOARD: return &config->keyboard[row];
    case SR_INPUT_MOUSE: return &config->mouse[row];
    case SR_INPUT_GAMEPAD: return &config->gamepad[row];
    default: return NULL;
    }
}

static int binding_index(const SrInputBinding *binding, int value) {
    for (int i = 0; i < binding->count; i++)
        if (binding->values[i] == value) return i;
    return -1;
}

static void binding_remove(SrInputBinding *binding, int index) {
    for (int i = index; i + 1 < binding->count; i++) binding->values[i] = binding->values[i + 1];
    binding->values[--binding->count] = 0;
}

int sr_input_bind(SrInputConfig *config, SrInputDevice device, int row, int value, int add) {
    SrInputBinding *binding = sr_input_bind_slot(config, device, row);
    int other = -1, replaced = 0;
    if (!binding || value <= 0) return -2;
    if (add && binding_index(binding, value) >= 0) return -1;
    if (add && binding->count >= SR_INPUT_MAX_BINDINGS) return -2;
    if (!add) {
        if (binding->count && binding_index(binding, value) < 0) replaced = binding->values[0];
        memset(binding, 0, sizeof(*binding));
    }
    for (int i = 0; i < SR_INPUT_ROWS; i++) {
        SrInputBinding *from = i == row ? NULL : sr_input_bind_slot(config, device, i);
        int index = from ? binding_index(from, value) : -1;
        if (index < 0) continue;
        binding_remove(from, index);
        if (!from->count && replaced) {
            from->values[from->count++] = replaced;
            replaced = 0;
        }
        other = i;
    }
    binding->values[binding->count++] = value;
    return other;
}

void sr_input_bind_clear(SrInputConfig *config, SrInputDevice device, int row) {
    SrInputBinding *binding = sr_input_bind_slot(config, device, row);
    if (binding) memset(binding, 0, sizeof(*binding));
}

void sr_input_bind_defaults(SrInputConfig *config, SrInputDevice device) {
    SrInputConfig defaults;
    sr_input_config_defaults(&defaults);
    for (int row = 0; row < SR_INPUT_ROWS; row++) {
        SrInputBinding *to = sr_input_bind_slot(config, device, row);
        if (to) *to = *sr_input_bind_slot(&defaults, device, row);
    }
}

void sr_input_bind_swap_confirm(SrInputConfig *config) {
    SrInputBinding circle = config->gamepad[SR_INPUT_CIRCLE];
    config->gamepad[SR_INPUT_CIRCLE] = config->gamepad[SR_INPUT_CROSS];
    config->gamepad[SR_INPUT_CROSS] = circle;
}

/* ---- capture ------------------------------------------------------------------------ */

/* Every value of a device, in turn; 0 after the last. */
static int device_value(SrInputDevice device, int index) {
    if (device == SR_INPUT_GAMEPAD)
        return index < SR_PAD_RIGHT_STICK ? SR_PAD_SOUTH + index : 0;
    if (device == SR_INPUT_MOUSE) return index < SR_MOUSE_X2 ? SR_MOUSE_LEFT + index : 0;
    if (index < 26) return 'A' + index;
    if (index < 36) return '0' + index - 26;
    index += SR_KEY_ENTER - 36;
    return index <= SR_KEY_RIGHT_CTRL ? index : 0;
}

static int first_down(SrInputDevice device, SrInputDownFn down, void *context) {
    if (!down) return 0;
    for (int i = 0, value; (value = device_value(device, i)) != 0; i++)
        if (down(context, value)) return value;
    return 0;
}

int sr_input_any_down(SrInputDevice device, SrInputDownFn down, void *context) {
    return first_down(device, down, context) != 0;
}

void sr_input_capture_start(SrInputCapture *capture, SrInputDevice device, int row, int add) {
    memset(capture, 0, sizeof(*capture));
    capture->active = 1;
    capture->device = device;
    capture->row = row;
    capture->add = add;
}

void sr_input_capture_cancel(SrInputCapture *capture) {
    memset(capture, 0, sizeof(*capture));
}

int sr_input_capture_step(SrInputCapture *capture, SrInputDownFn down, void *context) {
    int value;
    if (!capture->active) return 0;
    value = first_down(capture->device, down, context);
    if (capture->value) {
        if (!value) sr_input_capture_cancel(capture);
        return 0;
    }
    if (!capture->armed) {
        capture->armed = !value;
        return 0;
    }
    capture->value = value;
    return value;
}

/* ---- names -------------------------------------------------------------------------- */

const char *sr_input_row_label(int row) {
    static const char *const labels[SR_INPUT_ROWS] = {
        "Select", "Start", "D-Pad Up", "D-Pad Right", "D-Pad Down", "D-Pad Left", "L", "R",
        "Triangle", "Circle", "Cross", "Square",
        "Stick Up", "Stick Right", "Stick Down", "Stick Left",
    };
    return row >= 0 && row < SR_INPUT_ROWS ? labels[row] : "?";
}

const char *sr_input_style_name(int style) {
    static const char *const names[] = {"Automatic", "Xbox", "PlayStation", "Nintendo"};
    return names[style > 0 && style <= SR_INPUT_STYLE_NINTENDO ? style : 0];
}

static const char *pad_label(int value, int style) {
    static const char *const labels[SR_PAD_RIGHT_STICK + 1][3] = {
        /* Xbox, PlayStation, Nintendo */
        {"?", "?", "?"},
        {"A", "Cross", "B"},
        {"B", "Circle", "A"},
        {"X", "Square", "Y"},
        {"Y", "Triangle", "X"},
        {"Menu", "Options", "+"},
        {"View", "Share", "-"},
        {"LB", "L1", "L"},
        {"RB", "R1", "R"},
        {"LT", "L2", "ZL"},
        {"RT", "R2", "ZR"},
        {"D-Pad Up", "D-Pad Up", "D-Pad Up"},
        {"D-Pad Right", "D-Pad Right", "D-Pad Right"},
        {"D-Pad Down", "D-Pad Down", "D-Pad Down"},
        {"D-Pad Left", "D-Pad Left", "D-Pad Left"},
        {"Left Stick Click", "L3", "Left Stick Click"},
        {"Right Stick Click", "R3", "Right Stick Click"},
    };
    int column = style == SR_INPUT_STYLE_PLAYSTATION ? 1 : style == SR_INPUT_STYLE_NINTENDO ? 2 : 0;
    return labels[value > 0 && value <= SR_PAD_RIGHT_STICK ? value : 0][column];
}

static const char *key_label(int value) {
    static const char letters[] =
        "A\0B\0C\0D\0E\0F\0G\0H\0I\0J\0K\0L\0M\0N\0O\0P\0Q\0R\0S\0T\0U\0V\0W\0X\0Y\0Z\0"
        "0\0" "1\0" "2\0" "3\0" "4\0" "5\0" "6\0" "7\0" "8\0" "9";
    static const char *const names[] = {
        "Enter", "Left Shift", "Right Shift", "Up", "Right", "Down", "Left",
        "Space", "Tab", "Backspace", "Left Ctrl", "Right Ctrl",
    };
    if (value >= 'A' && value <= 'Z') return &letters[(value - 'A') * 2];
    if (value >= '0' && value <= '9') return &letters[(value - '0' + 26) * 2];
    return value >= SR_KEY_ENTER && value <= SR_KEY_RIGHT_CTRL ? names[value - SR_KEY_ENTER] : "?";
}

const char *sr_input_value_label(SrInputDevice device, int value, int style) {
    static const char *const mouse[] = {
        "?", "Left", "Right", "Middle", "Side 1", "Side 2",
    };
    switch (device) {
    case SR_INPUT_GAMEPAD: return pad_label(value, style);
    case SR_INPUT_MOUSE: return mouse[value > 0 && value <= SR_MOUSE_X2 ? value : 0];
    default: return key_label(value);
    }
}

void sr_input_binding_label(
    const SrInputConfig *config, SrInputDevice device, int row, int style, char *text, size_t size) {
    const SrInputBinding *binding = sr_input_bind_slot((SrInputConfig *)config, device, row);
    size_t used = 0;
    if (!text || !size) return;
    snprintf(text, size, "-");
    for (int i = 0; binding && i < binding->count; i++) {
        int length = snprintf(
            text + used, size - used, "%s%s", i ? ", " : "",
            sr_input_value_label(device, binding->values[i], style));
        if (length < 0 || (size_t)length >= size - used) return;
        used += (size_t)length;
    }
}

/* ---- prompts ------------------------------------------------------------------------ */

static SrInputDevice s_prompt_device = SR_INPUT_KEYBOARD;
static int s_detected_style = SR_INPUT_STYLE_XBOX;

void sr_input_prompt_set_device(SrInputDevice device) {
    /* Someone who clicks still reads the keyboard's names: few buttons are on a mouse. */
    s_prompt_device = device == SR_INPUT_GAMEPAD ? SR_INPUT_GAMEPAD : SR_INPUT_KEYBOARD;
}

void sr_input_prompt_set_detected_style(int style) {
    s_detected_style = style == SR_INPUT_STYLE_AUTO ? SR_INPUT_STYLE_XBOX : style;
}

SrInputDevice sr_input_prompt_device(void) {
    return s_prompt_device;
}

int sr_input_prompt_style(void) {
    const SrInputConfig *config = sr_input_config_get();
    return config && config->button_style != SR_INPUT_STYLE_AUTO ? config->button_style
                                                                 : s_detected_style;
}

const char *sr_input_prompt(int action) {
    const SrInputConfig *config = sr_input_config_get();
    const SrInputBinding *binding =
        sr_input_bind_slot((SrInputConfig *)config, s_prompt_device, action);
    if (!binding || !binding->count) return sr_input_row_label(action);
    return sr_input_value_label(s_prompt_device, binding->values[0], sr_input_prompt_style());
}
