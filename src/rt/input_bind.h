/* Changing button bindings while the game runs, and what to call a button on the player's
 * controller. Nothing here knows about a window or SDL. */
#ifndef PSP_RECOMP_INPUT_BIND_H
#define PSP_RECOMP_INPUT_BIND_H

#include "input_config.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum SrInputDevice {
    SR_INPUT_KEYBOARD,
    SR_INPUT_MOUSE,
    SR_INPUT_GAMEPAD,
    SR_INPUT_DEVICES,
} SrInputDevice;

/* Rows of a binding table: the PSP's buttons, then the four directions of its stick, which only
 * the keyboard can be bound to. */
#define SR_INPUT_ROWS (SR_INPUT_ACTIONS + SR_INPUT_ANALOG_DIRECTIONS)

/* The binding of one row, or NULL when the device has none there. */
SrInputBinding *sr_input_bind_slot(SrInputConfig *config, SrInputDevice device, int row);

/* Binds value to row, in addition to what is there (add) or instead of it. Another row of the
 * device that had the value loses it; if that leaves the row empty, it gets the first value that
 * was replaced here, so two buttons change places. Returns that other row, -1 when there was
 * none, or -2 when nothing could be bound. */
int sr_input_bind(SrInputConfig *config, SrInputDevice device, int row, int value, int add);
void sr_input_bind_clear(SrInputConfig *config, SrInputDevice device, int row);
/* The device's bindings as the defaults have them. */
void sr_input_bind_defaults(SrInputConfig *config, SrInputDevice device);
/* Circle and cross change places on the controller. */
void sr_input_bind_swap_confirm(SrInputConfig *config);

/* Waiting for the player to press what they want to bind. Values held at the start do not
 * count, and the pressed one must be released again before the capture ends, so that it does
 * nothing else. */
typedef struct SrInputCapture {
    int active;
    SrInputDevice device;
    int row;
    int add;
    int armed;
    int value;
} SrInputCapture;

void sr_input_capture_start(SrInputCapture *capture, SrInputDevice device, int row, int add);
void sr_input_capture_cancel(SrInputCapture *capture);
/* Call once per frame. Returns the pressed value once, and 0 otherwise. */
int sr_input_capture_step(SrInputCapture *capture, SrInputDownFn down, void *context);
/* Whether anything the device can be bound to is held. */
int sr_input_any_down(SrInputDevice device, SrInputDownFn down, void *context);

/* PSP names for rows; controllers' own names for buttons. A style of AUTO is taken as Xbox. */
const char *sr_input_row_label(int row);
const char *sr_input_value_label(SrInputDevice device, int value, int style);
/* All bindings of a row, separated by commas; "-" when there are none. */
void sr_input_binding_label(
    const SrInputConfig *config, SrInputDevice device, int row, int style, char *text, size_t size);

const char *sr_input_style_name(int style);

/* What to show in prompts: the device used last and the style of the controller in use. */
void sr_input_prompt_set_device(SrInputDevice device);
void sr_input_prompt_set_detected_style(int style);
SrInputDevice sr_input_prompt_device(void);
/* The style after the player's own choice (button_names in input.ini). Never AUTO. */
int sr_input_prompt_style(void);
/* The name of the button that does a PSP button's job on that device. */
const char *sr_input_prompt(int action);

#ifdef __cplusplus
}
#endif

#endif
