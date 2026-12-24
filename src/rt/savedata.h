#ifndef PSP_RECOMP_SAVEDATA_H
#define PSP_RECOMP_SAVEDATA_H

#include "save_picker.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Runs a sceUtilitySavedata request and returns its result code. */
uint32_t sr_savedata_execute(uint32_t param);

/* The LIST modes when there is a player to ask: open returns 1 when the slot list is up and the
 * request has to wait for it. update takes one look at the pad; once the player has decided it
 * runs the request (or not), sets *result and returns 1. */
int sr_savedata_dialog_open(uint32_t param);
int sr_savedata_dialog_update(uint32_t buttons, uint32_t *result);
void sr_savedata_dialog_close(void);

/* For the window: the open list or NULL, and what a mouse can do with it. */
const SrSavePicker *sr_savedata_dialog(void);
void sr_savedata_dialog_choose(int index);
void sr_savedata_dialog_answer(int yes);
void sr_savedata_dialog_cancel(void);
/* Whether the window front-end draws that list; otherwise it is asked with messages. */
int gui_draws_save_dialog(void);

#ifdef __cplusplus
}
#endif

#endif
