#ifndef PSP_RECOMP_SAVE_HOST_H
#define PSP_RECOMP_SAVE_HOST_H

#include "save_store.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Where this player's Memory Stick and save backups are, and what a player can do with them
 * outside the game: `--saves` on the command line and the Saves section of the F1 panel. */

/* The Memory Stick root: SR_MEMSTICK, SR_FSDIR/ms0, the data folder's memstick/, or ms0/ in
 * the per-user data folder. */
int sr_save_host_memstick(char *out, size_t out_size);
/* The store on that root. The first call for a root repairs an unfinished save. Backups go
 * to SR_SAVE_BACKUPS ("0" keeps none), else to save-backups/ in the data folder. */
int sr_save_host_store(SrSaveStore *store);

/* `--saves <command> ...`; returns the process exit code. */
int sr_save_host_command(int argc, char **argv);

#define SR_SAVE_VIEW_MAX 32

typedef struct SrSaveView {
    int count;
    SrSaveInfo saves[SR_SAVE_VIEW_MAX];
    int selected; /* -1: none */
    int backup_count;
    SrSaveBackup backups[SR_SAVE_BACKUP_KEEP];
    int status_is_error;
    char status[160];
} SrSaveView;

/* The list for the F1 panel; reads the folders again only after a change. */
SrSaveView *sr_save_host_view(void);
void sr_save_host_view_select(int index);
void sr_save_host_view_restore(int backup);
/* The game wrote or deleted a save. */
void sr_save_host_changed(void);

/* "2026-12-24 10:15" in local time. */
void sr_save_host_date(int64_t seconds, char *out, size_t out_size);

#ifdef __cplusplus
}
#endif

#endif
