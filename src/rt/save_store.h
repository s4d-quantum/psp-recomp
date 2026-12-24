#ifndef PSP_RECOMP_SAVE_STORE_H
#define PSP_RECOMP_SAVE_STORE_H

#include "platform.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The host side of the save folders: whole-folder replacement, a ring of backups, and
 * copies to and from another Memory Stick. It knows folders and PARAM.SFO, not the guest.
 *
 * Nothing but the PSP's own layout is ever left in SAVEDATA. Work in progress lives in
 * `.sr-save-staging` beside SAVEDATA (same file system, so a finished save is renamed into
 * place), and the backups live under their own root as `<backups>/<save folder>/<time>/`. */

#define SR_SAVE_FOLDER_MAX 64
#define SR_SAVE_BACKUP_KEEP 10
#define SR_SAVE_BACKUP_NAME_MAX 32

typedef struct SrSaveStore {
    char savedata[SR_PATH_MAX]; /* <Memory Stick>/PSP/SAVEDATA */
    char staging[SR_PATH_MAX];
    char backups[SR_PATH_MAX]; /* "" keeps no backups */
} SrSaveStore;

typedef struct SrSaveInfo {
    char folder[SR_SAVE_FOLDER_MAX];
    char title[129];      /* SFO SAVEDATA_TITLE */
    char detail[513];     /* SFO SAVEDATA_DETAIL, shortened to fit */
    int64_t modified;     /* newest file, seconds since 1970 */
    uint64_t bytes;
    int files;
} SrSaveInfo;

typedef struct SrSaveBackup {
    char name[SR_SAVE_BACKUP_NAME_MAX];
    SrSaveInfo info;
    int current;          /* same contents as the save folder now */
} SrSaveBackup;

typedef enum SrSaveCopyResult {
    SR_SAVE_COPY_ERROR = 0,
    SR_SAVE_COPY_DONE,
    SR_SAVE_COPY_SAME,    /* the target already has these files */
    SR_SAVE_COPY_EXISTS   /* the target has a different save; nothing was changed */
} SrSaveCopyResult;

/* One entry of a PARAM.SFO; *value points into sfo. Bounds are checked. */
int sr_sfo_find(
    const uint8_t *sfo, size_t size, const char *key,
    const uint8_t **value, uint32_t *length);
/* A whole file of at most limit bytes, or NULL. Free the result. */
uint8_t *sr_save_read_file(const char *path, size_t limit, size_t *size);

int sr_save_folder_valid(const char *folder);

/* The store of a Memory Stick root. backups may be NULL. */
int sr_save_store_init(SrSaveStore *store, const char *memstick, const char *backups);
/* A store for whatever `path` is: a Memory Stick root, or a folder of save folders. */
int sr_save_store_open(SrSaveStore *store, const char *path);
/* Puts back a save whose replacement was cut short, and clears the staging folder. */
void sr_save_store_recover(const SrSaveStore *store);

/* Replacing a save: begin copies the present folder (if any) to a staging folder and
 * returns its path; the caller changes files there; commit swaps it in. */
int sr_save_store_begin(
    const SrSaveStore *store, const char *folder, char *stage, size_t stage_size);
int sr_save_store_commit(const SrSaveStore *store, const char *folder);
void sr_save_store_abort(const SrSaveStore *store, const char *folder);

/* Adds the folder's present contents to its ring, unless they are its newest entry. */
int sr_save_store_backup(const SrSaveStore *store, const char *folder);

int sr_save_store_info(const SrSaveStore *store, const char *folder, SrSaveInfo *info);
/* Save folders whose names start with prefix, sorted by name; returns the count written. */
int sr_save_store_list(
    const SrSaveStore *store, const char *prefix, SrSaveInfo *infos, int max);
/* Newest first. */
int sr_save_store_backups(
    const SrSaveStore *store, const char *folder, SrSaveBackup *backups, int max);
/* name NULL takes the newest backup that differs from the present save. The present save
 * goes into the ring first. */
int sr_save_store_restore(const SrSaveStore *store, const char *folder, const char *name);

SrSaveCopyResult sr_save_store_copy(
    const SrSaveStore *from, const SrSaveStore *to, const char *folder, int overwrite);

#ifdef __cplusplus
}
#endif

#endif
