/* Rebinding, capture and button names (src/rt/input_bind.c). */
#include "input_bind.h"

#include <stdio.h>
#include <string.h>

static int s_failures;

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            s_failures++;                                                      \
        }                                                                      \
    } while (0)

static int down_value(void *context, int value) {
    return *(int *)context == value;
}

static int has(const SrInputBinding *binding, int count, int first) {
    return binding->count == count && (!count || binding->values[0] == first);
}

static void test_bind(void) {
    SrInputConfig config;
    sr_input_config_defaults(&config);

    /* Two buttons change places. */
    CHECK(sr_input_bind(&config, SR_INPUT_GAMEPAD, SR_INPUT_CIRCLE, SR_PAD_SOUTH, 0) ==
          SR_INPUT_CROSS);
    CHECK(has(&config.gamepad[SR_INPUT_CIRCLE], 1, SR_PAD_SOUTH));
    CHECK(has(&config.gamepad[SR_INPUT_CROSS], 1, SR_PAD_EAST));

    /* A row that keeps another binding does not get one back. */
    CHECK(sr_input_bind(&config, SR_INPUT_GAMEPAD, SR_INPUT_SQUARE, SR_PAD_LEFT_TRIGGER, 0) ==
          SR_INPUT_L);
    CHECK(has(&config.gamepad[SR_INPUT_L], 1, SR_PAD_LEFT_SHOULDER));
    CHECK(has(&config.gamepad[SR_INPUT_SQUARE], 1, SR_PAD_LEFT_TRIGGER));

    /* An unused button. */
    CHECK(sr_input_bind(&config, SR_INPUT_GAMEPAD, SR_INPUT_START, SR_PAD_LEFT_STICK, 1) == -1);
    CHECK(has(&config.gamepad[SR_INPUT_START], 2, SR_PAD_START));
    CHECK(config.gamepad[SR_INPUT_START].values[1] == SR_PAD_LEFT_STICK);

    /* Binding what is there already: adding changes nothing, replacing drops the others. */
    CHECK(sr_input_bind(&config, SR_INPUT_GAMEPAD, SR_INPUT_START, SR_PAD_LEFT_STICK, 1) == -1);
    CHECK(config.gamepad[SR_INPUT_START].count == 2);
    CHECK(sr_input_bind(&config, SR_INPUT_GAMEPAD, SR_INPUT_START, SR_PAD_LEFT_STICK, 0) == -1);
    CHECK(has(&config.gamepad[SR_INPUT_START], 1, SR_PAD_LEFT_STICK));

    /* Adding takes the value away from its old row, and that may leave it empty. */
    CHECK(sr_input_bind(&config, SR_INPUT_KEYBOARD, SR_INPUT_CIRCLE, SR_KEY_ENTER, 1) ==
          SR_INPUT_START);
    CHECK(has(&config.keyboard[SR_INPUT_START], 0, 0));
    CHECK(config.keyboard[SR_INPUT_CIRCLE].count == 2);

    /* Keyboard buttons and stick directions share the keys. */
    CHECK(sr_input_bind(&config, SR_INPUT_KEYBOARD, SR_INPUT_L, 'W', 0) ==
          SR_INPUT_ACTIONS + SR_INPUT_ANALOG_UP);
    CHECK(has(&config.analog_keyboard[SR_INPUT_ANALOG_UP], 1, 'Q'));
    CHECK(has(&config.keyboard[SR_INPUT_L], 1, 'W'));

    /* Refused: no such slot, no value, full. */
    CHECK(sr_input_bind(&config, SR_INPUT_GAMEPAD, SR_INPUT_ACTIONS, SR_PAD_SOUTH, 0) == -2);
    CHECK(sr_input_bind(&config, SR_INPUT_GAMEPAD, SR_INPUT_ROWS, SR_PAD_SOUTH, 0) == -2);
    CHECK(sr_input_bind(&config, SR_INPUT_GAMEPAD, SR_INPUT_L, 0, 0) == -2);
    sr_input_bind_clear(&config, SR_INPUT_KEYBOARD, SR_INPUT_R);
    for (int key = '1'; key <= '4'; key++)
        CHECK(sr_input_bind(&config, SR_INPUT_KEYBOARD, SR_INPUT_R, key, 1) == -1);
    CHECK(sr_input_bind(&config, SR_INPUT_KEYBOARD, SR_INPUT_R, SR_KEY_ENTER, 1) == -2);
    CHECK(config.keyboard[SR_INPUT_CIRCLE].count == 2);   /* a refusal takes nothing away */

    sr_input_bind_defaults(&config, SR_INPUT_GAMEPAD);
    CHECK(has(&config.gamepad[SR_INPUT_CIRCLE], 1, SR_PAD_EAST));
    CHECK(config.keyboard[SR_INPUT_R].count == 4);
    sr_input_bind_swap_confirm(&config);
    CHECK(has(&config.gamepad[SR_INPUT_CIRCLE], 1, SR_PAD_SOUTH));
    CHECK(has(&config.gamepad[SR_INPUT_CROSS], 1, SR_PAD_EAST));
}

static void test_capture(void) {
    SrInputCapture capture;
    int held = SR_PAD_SOUTH;
    sr_input_capture_start(&capture, SR_INPUT_GAMEPAD, SR_INPUT_CIRCLE, 0);
    CHECK(sr_input_capture_step(&capture, down_value, &held) == 0);   /* held since before */
    held = 0;
    CHECK(sr_input_capture_step(&capture, down_value, &held) == 0);
    CHECK(sr_input_capture_step(&capture, down_value, &held) == 0);
    held = SR_PAD_RIGHT_STICK;
    CHECK(sr_input_capture_step(&capture, down_value, &held) == SR_PAD_RIGHT_STICK);
    CHECK(sr_input_capture_step(&capture, down_value, &held) == 0);
    CHECK(capture.active);                                            /* until it is let go */
    held = 0;
    CHECK(sr_input_capture_step(&capture, down_value, &held) == 0);
    CHECK(!capture.active);

    static const int keys[] = {'A', 'Z', '0', '9', SR_KEY_ENTER, SR_KEY_RIGHT_CTRL};
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        held = 0;
        sr_input_capture_start(&capture, SR_INPUT_KEYBOARD, 0, 1);
        sr_input_capture_step(&capture, down_value, &held);
        held = keys[i];
        CHECK(sr_input_capture_step(&capture, down_value, &held) == keys[i]);
        CHECK(sr_input_any_down(SR_INPUT_KEYBOARD, down_value, &held));
    }
    held = SR_MOUSE_X2;
    CHECK(sr_input_any_down(SR_INPUT_MOUSE, down_value, &held));
    CHECK(!sr_input_any_down(SR_INPUT_MOUSE, NULL, NULL));
}

static void test_names(void) {
    SrInputConfig config;
    char text[64], error[128];
    sr_input_config_defaults(&config);
    CHECK(!strcmp(sr_input_value_label(SR_INPUT_KEYBOARD, 'A', 0), "A"));
    CHECK(!strcmp(sr_input_value_label(SR_INPUT_KEYBOARD, 'Z', 0), "Z"));
    CHECK(!strcmp(sr_input_value_label(SR_INPUT_KEYBOARD, '0', 0), "0"));
    CHECK(!strcmp(sr_input_value_label(SR_INPUT_KEYBOARD, '9', 0), "9"));
    CHECK(!strcmp(sr_input_value_label(SR_INPUT_KEYBOARD, SR_KEY_RIGHT_CTRL, 0), "Right Ctrl"));
    CHECK(!strcmp(sr_input_value_label(SR_INPUT_GAMEPAD, SR_PAD_SOUTH, SR_INPUT_STYLE_XBOX), "A"));
    CHECK(!strcmp(sr_input_value_label(SR_INPUT_GAMEPAD, SR_PAD_SOUTH, SR_INPUT_STYLE_NINTENDO),
                  "B"));
    CHECK(!strcmp(sr_input_value_label(SR_INPUT_GAMEPAD, SR_PAD_RIGHT_STICK,
                                       SR_INPUT_STYLE_PLAYSTATION), "R3"));
    CHECK(!strcmp(sr_input_value_label(SR_INPUT_GAMEPAD, 99, 0), "?"));
    sr_input_binding_label(&config, SR_INPUT_GAMEPAD, SR_INPUT_L, SR_INPUT_STYLE_XBOX, text,
                           sizeof(text));
    CHECK(!strcmp(text, "LB, LT"));
    sr_input_binding_label(&config, SR_INPUT_MOUSE, SR_INPUT_START, 0, text, sizeof(text));
    CHECK(!strcmp(text, "-"));
    CHECK(!strcmp(sr_input_row_label(SR_INPUT_ACTIONS), "Stick Up"));

    CHECK(config.button_style == SR_INPUT_STYLE_AUTO);
    CHECK(sr_input_config_parse(&config, "button_names = Nintendo\n", error, sizeof(error)));
    CHECK(config.button_style == SR_INPUT_STYLE_NINTENDO);
    CHECK(!sr_input_config_parse(&config, "button_names = sega\n", error, sizeof(error)));
}

int main(void) {
    test_bind();
    test_capture();
    test_names();
    if (s_failures) return 1;
    printf("input bind tests passed\n");
    return 0;
}
