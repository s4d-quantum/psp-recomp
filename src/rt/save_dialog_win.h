#ifndef PSP_RECOMP_SAVE_DIALOG_WIN_H
#define PSP_RECOMP_SAVE_DIALOG_WIN_H

#include "save_picker.h"

#define SR_SAVE_DIALOG_CANCELLED (-1)
#define SR_SAVE_DIALOG_UNAVAILABLE (-2)

/* Shows the slots in a Windows dialog, for windows that cannot draw the list themselves, and
 * asks before a save is replaced or deleted. Returns the index of the chosen entry. */
int sr_save_dialog_show(const SrSavePicker *picker);

#endif
