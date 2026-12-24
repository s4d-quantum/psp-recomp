/* The slot list of the save dialog; see save_picker.h. */

#include "save_picker.h"

#include <stddef.h>

#define PAD_UP 0x0010u
#define PAD_RIGHT 0x0020u
#define PAD_DOWN 0x0040u
#define PAD_LEFT 0x0080u
#define PAD_CIRCLE 0x2000u
#define PAD_CROSS 0x4000u

/* In looks at the pad; the game's dialog loop makes one per frame it shows. */
#define REPEAT_DELAY 16
#define REPEAT_EVERY 4

int sr_save_picker_newest(const SrSavePicker *picker) {
    int newest = -1;
    for (int i = 0; i < picker->count; i++)
        if (picker->entries[i].exists &&
            (newest < 0 || picker->entries[i].modified > picker->entries[newest].modified))
            newest = i;
    return newest;
}

void sr_save_picker_open(
    SrSavePicker *picker, SrSavePickerKind kind, int cross_confirms, int focus) {
    picker->kind = kind;
    picker->state = SR_SAVE_PICKER_LIST;
    picker->confirm_yes = 0;
    picker->confirm_button = cross_confirms ? PAD_CROSS : PAD_CIRCLE;
    picker->cancel_button = cross_confirms ? PAD_CIRCLE : PAD_CROSS;
    picker->held = UINT32_MAX;
    picker->repeat = 0;
    if (focus < 0 || focus >= picker->count) focus = sr_save_picker_newest(picker);
    picker->cursor = focus < 0 ? 0 : focus;
}

int sr_save_picker_is_open(const SrSavePicker *picker) {
    return picker->state == SR_SAVE_PICKER_LIST || picker->state == SR_SAVE_PICKER_CONFIRM;
}

int sr_save_picker_can_choose(const SrSavePicker *picker, int index) {
    return index >= 0 && index < picker->count &&
           (picker->kind == SR_SAVE_PICKER_SAVE || picker->entries[index].exists);
}

void sr_save_picker_choose(SrSavePicker *picker, int index) {
    if (picker->state != SR_SAVE_PICKER_LIST || !sr_save_picker_can_choose(picker, index)) return;
    picker->cursor = index;
    if (picker->kind == SR_SAVE_PICKER_LOAD || !picker->entries[index].exists) {
        picker->state = SR_SAVE_PICKER_CHOSEN;
        return;
    }
    picker->state = SR_SAVE_PICKER_CONFIRM;
    picker->confirm_yes = 0;
}

void sr_save_picker_answer(SrSavePicker *picker, int yes) {
    if (picker->state != SR_SAVE_PICKER_CONFIRM) return;
    picker->state = yes ? SR_SAVE_PICKER_CHOSEN : SR_SAVE_PICKER_LIST;
}

void sr_save_picker_cancel(SrSavePicker *picker) {
    if (picker->state == SR_SAVE_PICKER_CONFIRM)
        picker->state = SR_SAVE_PICKER_LIST;
    else if (picker->state == SR_SAVE_PICKER_LIST)
        picker->state = SR_SAVE_PICKER_CANCELLED;
}

/* Nothing to choose from: any button closes the dialog. */
static int nothing_to_choose(const SrSavePicker *picker) {
    for (int i = 0; i < picker->count; i++)
        if (sr_save_picker_can_choose(picker, i)) return 0;
    return 1;
}

void sr_save_picker_input(SrSavePicker *picker, uint32_t buttons) {
    const uint32_t directions = PAD_UP | PAD_DOWN;
    if (!sr_save_picker_is_open(picker)) return;
    uint32_t pressed = buttons & ~picker->held;
    if ((buttons & directions) && (buttons & directions) == (picker->held & directions) &&
        picker->repeat > 0) {
        if (--picker->repeat == 0) {
            pressed |= buttons & directions;
            picker->repeat = REPEAT_EVERY;
        }
    } else {
        picker->repeat = (pressed & directions) ? REPEAT_DELAY : 0;
    }
    picker->held = buttons;

    if (picker->state == SR_SAVE_PICKER_CONFIRM) {
        if (pressed & (PAD_LEFT | PAD_RIGHT)) picker->confirm_yes = !picker->confirm_yes;
        if (pressed & picker->cancel_button)
            sr_save_picker_answer(picker, 0);
        else if (pressed & picker->confirm_button)
            sr_save_picker_answer(picker, picker->confirm_yes);
        return;
    }
    if (picker->count > 0) {
        if (pressed & PAD_UP) picker->cursor = (picker->cursor + picker->count - 1) % picker->count;
        if (pressed & PAD_DOWN) picker->cursor = (picker->cursor + 1) % picker->count;
    }
    if (pressed & picker->cancel_button)
        sr_save_picker_cancel(picker);
    else if (pressed & picker->confirm_button) {
        if (nothing_to_choose(picker))
            sr_save_picker_cancel(picker);
        else
            sr_save_picker_choose(picker, picker->cursor);
    }
}
