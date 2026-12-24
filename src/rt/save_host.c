/* The player's Memory Stick, its save backups and the commands on them; see save_host.h. */

#include "save_host.h"

#include "settings_path.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The disc ID the save folders start with; "" takes every folder. */
#ifndef SR_SAVE_GAME_ID
#define SR_SAVE_GAME_ID ""
#endif

int sr_save_host_memstick(char *out, size_t out_size) {
    const char *root = getenv("SR_MEMSTICK");
    char error[256];
    int length;

    if (root && root[0]) {
        length = snprintf(out, out_size, "%s", root);
    } else {
        root = getenv("SR_FSDIR");
        if (!root || !root[0]) {
            /* The player's data folder keeps the memory stick in memstick/. */
            if (sr_data_path(
                    sr_data_dir() ? "memstick" : "ms0", out, out_size, error, sizeof(error)))
                return 1;
            fprintf(stderr, "savedata: %s\n", error);
            return 0;
        }
        char last = root[strlen(root) - 1u];
        length = snprintf(out, out_size, "%s%sms0", root, last == '/' || last == '\\' ? "" : "/");
    }
    if (length < 0 || (size_t)length >= out_size) {
        fprintf(stderr, "savedata: memory stick path is too long\n");
        return 0;
    }
    return 1;
}

static int backup_root(char *out, size_t out_size) {
    const char *value = getenv("SR_SAVE_BACKUPS");
    char error[256];
    int length = -1;
    out[0] = 0;
    if (value && !strcmp(value, "0")) return 1;
    if (value && value[0]) {
        length = snprintf(out, out_size, "%s", value);
    } else if (!sr_data_dir() && (value = getenv("SR_FSDIR")) != NULL && value[0]) {
        length = snprintf(out, out_size, "%s/save-backups", value);
    } else {
        if (sr_data_path("save-backups", out, out_size, error, sizeof(error))) return 1;
        fprintf(stderr, "saves: %s\n", error);
    }
    if (length >= 0 && (size_t)length < out_size) return 1;
    fprintf(stderr, "saves: no backup folder, so no backups are kept\n");
    out[0] = 0;
    return 0;
}

int sr_save_host_store(SrSaveStore *store) {
    static char recovered[SR_PATH_MAX];
    char memstick[SR_PATH_MAX], backups[SR_PATH_MAX];
    if (!sr_save_host_memstick(memstick, sizeof(memstick))) return 0;
    (void)backup_root(backups, sizeof(backups));
    if (!sr_save_store_init(store, memstick, backups)) return 0;
    if (strcmp(recovered, store->savedata) != 0) {
        snprintf(recovered, sizeof(recovered), "%s", store->savedata);
        sr_save_store_recover(store);
    }
    return 1;
}

void sr_save_host_date(int64_t seconds, char *out, size_t out_size) {
    time_t value = (time_t)seconds;
    const struct tm *local = value > 0 ? localtime(&value) : NULL;
    if (!local || !strftime(out, out_size, "%Y-%m-%d %H:%M", local)) snprintf(out, out_size, "-");
}

/* ---- F1 panel ------------------------------------------------------------------------------ */

static SrSaveView s_view = {.selected = -1};
static int s_view_fresh;

static void view_status(int is_error, const char *text) {
    s_view.status_is_error = is_error;
    snprintf(s_view.status, sizeof(s_view.status), "%s", text);
}

static void view_backups(const SrSaveStore *store) {
    s_view.backup_count = 0;
    if (s_view.selected >= 0 && s_view.selected < s_view.count)
        s_view.backup_count = sr_save_store_backups(
            store, s_view.saves[s_view.selected].folder, s_view.backups, SR_SAVE_BACKUP_KEEP);
    else
        s_view.selected = -1;
}

SrSaveView *sr_save_host_view(void) {
    SrSaveStore store;
    if (s_view_fresh) return &s_view;
    s_view_fresh = 1;
    s_view.count = 0;
    if (sr_save_host_store(&store)) {
        s_view.count = sr_save_store_list(&store, SR_SAVE_GAME_ID, s_view.saves, SR_SAVE_VIEW_MAX);
        view_backups(&store);
    }
    return &s_view;
}

void sr_save_host_view_select(int index) {
    s_view.selected = s_view.selected == index ? -1 : index;
    s_view.status[0] = 0;
    s_view_fresh = 0;
}

void sr_save_host_view_restore(int backup) {
    SrSaveStore store;
    if (s_view.selected < 0 || backup < 0 || backup >= s_view.backup_count) return;
    if (sr_save_host_store(&store) &&
        sr_save_store_restore(
            &store, s_view.saves[s_view.selected].folder, s_view.backups[backup].name))
        view_status(0, "Restored. Load it from the game's own menu.");
    else
        view_status(1, "The save could not be restored; see the log.");
    s_view_fresh = 0;
}

void sr_save_host_changed(void) {
    s_view_fresh = 0;
    s_view.status[0] = 0;
}

/* ---- command line -------------------------------------------------------------------------- */

static int usage(void) {
    fprintf(
        stderr,
        "usage: --saves list\n"
        "       --saves backups <slot>\n"
        "       --saves restore <slot> [backup]\n"
        "       --saves export <folder> [slot...] [--overwrite]\n"
        "       --saves import <folder> [slot...] [--overwrite]\n"
        "A slot is a save folder's name or its end, such as 001. <folder> is a Memory Stick\n"
        "root (one with PSP/SAVEDATA), such as PPSSPP's, or a folder of save folders.\n");
    return 2;
}

static int slot_folder(const char *slot, char *folder, size_t size) {
    size_t id = strlen(SR_SAVE_GAME_ID);
    int length = snprintf(
        folder, size, "%s%s", strncmp(slot, SR_SAVE_GAME_ID, id) == 0 ? "" : SR_SAVE_GAME_ID, slot);
    if (length > 0 && (size_t)length < size && sr_save_folder_valid(folder)) return 1;
    fprintf(stderr, "saves: %s is not a save slot\n", slot);
    return 0;
}

/* A save's text on one line. */
static void print_save(const char *lead, const SrSaveInfo *info, const char *note) {
    char date[32], text[160];
    size_t used = 0;
    for (const char *c = info->title; *c && used + 1u < sizeof(text); c++)
        text[used++] = (unsigned char)*c < 0x20u ? ' ' : *c;
    text[used] = 0;
    sr_save_host_date(info->modified, date, sizeof(date));
    printf("%s  %s  %4llu KB  %s%s\n", lead, date, (unsigned long long)(info->bytes + 1023u) / 1024u,
           text, note);
}

static int command_list(const SrSaveStore *store) {
    SrSaveInfo *saves = (SrSaveInfo *)calloc(256, sizeof(*saves));
    int count = saves ? sr_save_store_list(store, SR_SAVE_GAME_ID, saves, 256) : 0;
    printf("Saves in %s\n", store->savedata);
    for (int i = 0; i < count; i++) print_save(saves[i].folder, &saves[i], "");
    if (!count) printf("(none)\n");
    if (store->backups[0]) printf("Backups in %s\n", store->backups);
    free(saves);
    return 0;
}

static int command_backups(const SrSaveStore *store, const char *slot) {
    char folder[SR_SAVE_FOLDER_MAX];
    if (!slot_folder(slot, folder, sizeof(folder))) return 2;
    SrSaveBackup *backups = (SrSaveBackup *)calloc(SR_SAVE_BACKUP_KEEP, sizeof(*backups));
    int count = backups ? sr_save_store_backups(store, folder, backups, SR_SAVE_BACKUP_KEEP) : 0;
    for (int i = 0; i < count; i++)
        print_save(backups[i].name, &backups[i].info, backups[i].current ? "  (the save now)" : "");
    if (!count) printf("No backups of %s\n", folder);
    free(backups);
    return 0;
}

static int copy_saves(const SrSaveStore *from, const SrSaveStore *to, int argc, char **argv) {
    int overwrite = 0, named = 0, failed = 0;
    int max = argc > 256 ? argc : 256, count = 0;
    SrSaveInfo *saves = (SrSaveInfo *)calloc((size_t)max, sizeof(*saves));
    if (!saves) return 1;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--overwrite")) {
            overwrite = 1;
        } else {
            named = 1;
            if (argv[i][0] == '-' ||
                !slot_folder(argv[i], saves[count].folder, sizeof(saves[count].folder))) {
                free(saves);
                return usage();
            }
            count++;
        }
    }
    if (!named) count = sr_save_store_list(from, SR_SAVE_GAME_ID, saves, max);
    if (!count) {
        fprintf(stderr, "saves: no saves of this game in %s\n", from->savedata);
        failed = 1;
    }
    for (int i = 0; i < count; i++) {
        const char *folder = saves[i].folder;
        switch (sr_save_store_copy(from, to, folder, overwrite)) {
        case SR_SAVE_COPY_DONE: printf("%s  copied\n", folder); break;
        case SR_SAVE_COPY_SAME: printf("%s  already there\n", folder); break;
        case SR_SAVE_COPY_EXISTS:
            printf("%s  not copied: a different save is there (--overwrite replaces it)\n", folder);
            failed = 1;
            break;
        case SR_SAVE_COPY_ERROR:
        default:
            printf("%s  not copied\n", folder);
            failed = 1;
            break;
        }
    }
    printf("To %s\n", to->savedata);
    free(saves);
    return failed;
}

int sr_save_host_command(int argc, char **argv) {
    SrSaveStore store, other;
    if (argc < 1) return usage();
    const char *command = argv[0];
    int list = !strcmp(command, "list") && argc == 1;
    int backups = !strcmp(command, "backups") && argc == 2;
    int restore = !strcmp(command, "restore") && (argc == 2 || argc == 3);
    int export_saves = !strcmp(command, "export") && argc >= 2;
    int import_saves = !strcmp(command, "import") && argc >= 2;
    if (!list && !backups && !restore && !export_saves && !import_saves) return usage();
    if (!sr_save_host_store(&store)) return 1;
    if (list) return command_list(&store);
    if (backups) return command_backups(&store, argv[1]);
    if (restore) {
        char folder[SR_SAVE_FOLDER_MAX];
        if (!slot_folder(argv[1], folder, sizeof(folder))) return 2;
        if (!sr_save_store_restore(&store, folder, argc == 3 ? argv[2] : NULL)) {
            fprintf(stderr, "saves: %s has no such backup\n", folder);
            return 1;
        }
        printf("%s  restored; the save it replaced is in the backups\n", folder);
        return 0;
    }
    if (import_saves) {
        if (!sr_save_store_open(&other, argv[1])) {
            fprintf(stderr, "saves: %s is not a folder\n", argv[1]);
            return 1;
        }
        return copy_saves(&other, &store, argc - 2, argv + 2);
    }
    /* Given SAVEDATA itself, use it; anything else gets the Memory Stick layout. */
    size_t length = strlen(argv[1]);
    int savedata = length >= 8u && !strcmp(argv[1] + length - 8u, "SAVEDATA");
    if (!(savedata ? sr_save_store_open(&other, argv[1])
                   : sr_save_store_init(&other, argv[1], NULL))) {
        fprintf(stderr, "saves: cannot export to %s\n", argv[1]);
        return 1;
    }
    return copy_saves(&store, &other, argc - 2, argv + 2);
}
