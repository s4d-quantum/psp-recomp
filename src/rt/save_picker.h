#ifndef PSP_RECOMP_SAVE_PICKER_H
#define PSP_RECOMP_SAVE_PICKER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The slot list of the PSP's save dialog: which slot the player is on, the overwrite
 * question, and the answer. It draws nothing and reads no files; savedata.c fills it, the
 * window front-end shows it. */

#define SR_SAVE_PICKER_MAX 64

typedef enum SrSavePickerKind {
    SR_SAVE_PICKER_LOAD = 0,
    SR_SAVE_PICKER_SAVE,
    SR_SAVE_PICKER_DELETE
} SrSavePickerKind;

typedef enum SrSavePickerState {
    SR_SAVE_PICKER_CLOSED = 0,
    SR_SAVE_PICKER_LIST,
    SR_SAVE_PICKER_CONFIRM,  /* overwrite or delete this one? */
    SR_SAVE_PICKER_CHOSEN,
    SR_SAVE_PICKER_CANCELLED
} SrSavePickerState;

typedef struct SrSavePickerEntry {
    char name[24];           /* the saveName the game listed */
    char title[129];
    char detail[513];
    int64_t modified;        /* seconds since 1970 */
    int exists;
} SrSavePickerEntry;

typedef struct SrSavePicker {
    SrSavePickerKind kind;
    SrSavePickerState state;
    int count;
    int cursor;
    int confirm_yes;
    uint32_t confirm_button, cancel_button;
    uint32_t held;
    int repeat;
    SrSavePickerEntry entries[SR_SAVE_PICKER_MAX];
} SrSavePicker;

/* cross_confirms: the request's button setting. focus: the entry to start on, or -1 for the
 * newest save (the first empty slot when there is none). The entries are filled before. */
void sr_save_picker_open(
    SrSavePicker *picker, SrSavePickerKind kind, int cross_confirms, int focus);
int sr_save_picker_is_open(const SrSavePicker *picker);
int sr_save_picker_newest(const SrSavePicker *picker);
/* Whether the entry can be chosen: an empty slot can only be saved to. */
int sr_save_picker_can_choose(const SrSavePicker *picker, int index);

/* One look at the pad (PSP button bits). A button held since before the dialog opened does
 * nothing until it is let go. */
void sr_save_picker_input(SrSavePicker *picker, uint32_t buttons);

/* The same steps for a mouse. */
void sr_save_picker_choose(SrSavePicker *picker, int index);
void sr_save_picker_answer(SrSavePicker *picker, int yes);
void sr_save_picker_cancel(SrSavePicker *picker);

#ifdef __cplusplus
}
#endif

#endif
