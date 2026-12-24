#include "platform.h"
#include "save_host.h"
#include "save_picker.h"
#include "save_store.h"
#include "test_platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
static char root[SR_TEST_PATH_MAX];
static SrSaveStore store;

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            fprintf(stderr, "save_store_test:%d: %s\n", __LINE__, #condition); \
            failures++; \
        } \
    } while (0)

#define UP 0x0010u
#define RIGHT 0x0020u
#define DOWN 0x0040u
#define CIRCLE 0x2000u
#define CROSS 0x4000u

static void path_of(char *out, size_t size, const char *base, const char *rest) {
    if (snprintf(out, size, "%s/%s", base, rest) >= (int)size) abort();
}

static void put_file(const char *base, const char *name, const char *text) {
    char path[SR_PATH_MAX];
    path_of(path, sizeof(path), base, name);
    for (char *p = path + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        (void)_mkdir(path);
        *p = '/';
    }
    FILE *file = fopen(path, "wb");
    if (!file || fwrite(text, 1, strlen(text), file) != strlen(text) || fclose(file) != 0) {
        fprintf(stderr, "cannot write %s\n", path);
        exit(2);
    }
}

static int file_is(const char *base, const char *name, const char *text) {
    char path[SR_PATH_MAX];
    size_t size = 0;
    path_of(path, sizeof(path), base, name);
    uint8_t *data = sr_save_read_file(path, 1u << 20, &size);
    int same = data && size == strlen(text) && memcmp(data, text, size) == 0;
    free(data);
    return same;
}

static int exists(const char *base, const char *name) {
    char path[SR_PATH_MAX];
    struct _stat64 status;
    path_of(path, sizeof(path), base, name);
    return _stat64(path, &status) == 0;
}

/* One save by the game: the new text of its data file. */
static int save(const char *folder, const char *text) {
    char stage[SR_PATH_MAX];
    if (!sr_save_store_backup(&store, folder) ||
        !sr_save_store_begin(&store, folder, stage, sizeof(stage)))
        return 0;
    put_file(stage, "DATA.BIN", text);
    return sr_save_store_commit(&store, folder) && sr_save_store_backup(&store, folder);
}

static void put_u32(uint8_t *at, uint32_t value) {
    for (int i = 0; i < 4; i++) at[i] = (uint8_t)(value >> (8 * i));
}

static void test_sfo(void) {
    /* One entry: key "K", value "abc". */
    uint8_t sfo[44] = {0, 'P', 'S', 'F', 1, 1};
    const uint8_t *value = NULL;
    uint32_t length = 0;
    put_u32(sfo + 8, 36);
    put_u32(sfo + 12, 40);
    put_u32(sfo + 16, 1);
    put_u32(sfo + 24, 3);
    sfo[36] = 'K';
    memcpy(sfo + 40, "abc", 3);
    CHECK(sr_sfo_find(sfo, sizeof(sfo), "K", &value, &length));
    CHECK(length == 3 && value == sfo + 40);
    CHECK(!sr_sfo_find(sfo, sizeof(sfo), "L", &value, &length));
    CHECK(!sr_sfo_find(sfo, 19, "K", &value, &length));
    /* Sizes and offsets that point outside, also when their sum wraps. */
    put_u32(sfo + 24, 5);
    CHECK(!sr_sfo_find(sfo, sizeof(sfo), "K", &value, &length));
    put_u32(sfo + 24, 3);
    put_u32(sfo + 32, UINT32_MAX - 1u);
    CHECK(!sr_sfo_find(sfo, sizeof(sfo), "K", &value, &length));
    put_u32(sfo + 32, 0);
    put_u32(sfo + 16, UINT32_MAX);
    CHECK(!sr_sfo_find(sfo, sizeof(sfo), "K", &value, &length));
    put_u32(sfo + 16, 1);
    put_u32(sfo + 8, UINT32_MAX);
    CHECK(!sr_sfo_find(sfo, sizeof(sfo), "K", &value, &length));
}

static void test_replace(void) {
    char stage[SR_PATH_MAX];
    const char *folder = "TEST00001001";
    CHECK(save(folder, "one"));
    CHECK(file_is(store.savedata, "TEST00001001/DATA.BIN", "one"));
    /* A file the game does not write this time stays. */
    put_file(store.savedata, "TEST00001001/ICON0.PNG", "icon");
    CHECK(save(folder, "two"));
    CHECK(file_is(store.savedata, "TEST00001001/DATA.BIN", "two"));
    CHECK(file_is(store.savedata, "TEST00001001/ICON0.PNG", "icon"));
    CHECK(!exists(root, "ms0/PSP/.sr-save-staging"));

    /* Given up half way: the save is as it was. */
    CHECK(sr_save_store_begin(&store, folder, stage, sizeof(stage)));
    put_file(stage, "DATA.BIN", "half");
    sr_save_store_abort(&store, folder);
    CHECK(file_is(store.savedata, "TEST00001001/DATA.BIN", "two"));
    CHECK(!exists(root, "ms0/PSP/.sr-save-staging"));

    /* Stopped before the swap, and between its two steps. */
    CHECK(sr_save_store_begin(&store, folder, stage, sizeof(stage)));
    sr_save_store_recover(&store);
    CHECK(file_is(store.savedata, "TEST00001001/DATA.BIN", "two"));
    put_file(root, "ms0/PSP/.sr-save-staging/old/TEST00001009/DATA.BIN", "kept");
    put_file(root, "ms0/PSP/.sr-save-staging/old/TEST00001001/DATA.BIN", "replaced");
    sr_save_store_recover(&store);
    CHECK(file_is(store.savedata, "TEST00001009/DATA.BIN", "kept"));
    CHECK(file_is(store.savedata, "TEST00001001/DATA.BIN", "two"));
    CHECK(!exists(root, "ms0/PSP/.sr-save-staging"));

    /* The same without a restart: the only copy must not be deleted. */
    put_file(root, "ms0/PSP/.sr-save-staging/old/TEST00001008/DATA.BIN", "kept");
    CHECK(sr_save_store_begin(&store, "TEST00001008", stage, sizeof(stage)));
    CHECK(file_is(stage, "DATA.BIN", "kept"));
    sr_save_store_abort(&store, "TEST00001008");
    CHECK(file_is(store.savedata, "TEST00001008/DATA.BIN", "kept"));
    CHECK(sr_save_store_begin(&store, "TEST00001007", stage, sizeof(stage)));
    put_file(stage, "DATA.BIN", "new");
    put_file(root, "ms0/PSP/.sr-save-staging/old/TEST00001007/DATA.BIN", "kept");
    CHECK(sr_save_store_commit(&store, "TEST00001007"));
    CHECK(file_is(store.savedata, "TEST00001007/DATA.BIN", "new"));
    CHECK(!exists(root, "ms0/PSP/.sr-save-staging"));

    /* Stopped while a save was written in place; an unfinished copy does not count. */
    put_file(root, "ms0/PSP/.sr-save-staging/back/TEST00001001/DATA.BIN", "whole");
    put_file(root, "ms0/PSP/.sr-save-staging/tmp/TEST00001008/DATA.BIN", "ha");
    sr_save_store_recover(&store);
    CHECK(file_is(store.savedata, "TEST00001001/DATA.BIN", "whole"));
    CHECK(file_is(store.savedata, "TEST00001008/DATA.BIN", "kept"));
    CHECK(!exists(root, "ms0/PSP/.sr-save-staging"));
    CHECK(save(folder, "two"));

    CHECK(!sr_save_store_begin(&store, "../x", stage, sizeof(stage)));
    CHECK(!sr_save_folder_valid(""));
    CHECK(!sr_save_folder_valid("."));
    CHECK(!sr_save_folder_valid("a/b"));
    CHECK(!sr_save_folder_valid("a\\b"));
    CHECK(sr_save_folder_valid("TEST00001001"));
}

#ifndef _WIN32
/* Folders in SAVEDATA cannot be renamed or added, but the files in them can be written. */
static void test_in_place(void) {
    char stage[SR_PATH_MAX];
    if (geteuid() == 0) return; /* root may do everything */
    CHECK(save("TEST00001006", "one"));
    CHECK(chmod(store.savedata, 0500) == 0);
    CHECK(save("TEST00001006", "two"));
    CHECK(file_is(store.savedata, "TEST00001006/DATA.BIN", "two"));
    CHECK(!exists(root, "ms0/PSP/.sr-save-staging"));
    CHECK(!save("TEST00001010", "new"));

    /* It cannot be written either: the old save stays, and the way back too. */
    path_of(stage, sizeof(stage), store.savedata, "TEST00001006/DATA.BIN");
    CHECK(chmod(stage, 0400) == 0);
    CHECK(!save("TEST00001006", "three"));
    CHECK(file_is(store.savedata, "TEST00001006/DATA.BIN", "two"));
    CHECK(chmod(stage, 0600) == 0 && chmod(store.savedata, 0700) == 0);
    sr_save_store_recover(&store);
    CHECK(file_is(store.savedata, "TEST00001006/DATA.BIN", "two"));
    CHECK(!exists(root, "ms0/PSP/.sr-save-staging"));
}
#endif

static void test_ring(void) {
    static SrSaveBackup backups[32];
    const char *folder = "TEST00001002";
    char text[16];
    for (int i = 0; i < 14; i++) {
        snprintf(text, sizeof(text), "save %02d", i);
        CHECK(save(folder, text));
    }
    int count = sr_save_store_backups(&store, folder, backups, 32);
    CHECK(count == SR_SAVE_BACKUP_KEEP);
    CHECK(backups[0].current && !backups[1].current);
    char dir[SR_PATH_MAX], name[SR_PATH_MAX];
    path_of(dir, sizeof(dir), store.backups, folder);
    path_of(name, sizeof(name), backups[count - 1].name, "DATA.BIN");
    CHECK(file_is(dir, name, "save 04"));

    /* The same contents again add nothing. */
    CHECK(sr_save_store_backup(&store, folder));
    CHECK(sr_save_store_backups(&store, folder, backups, 32) == count);

    /* The oldest one can be restored although the ring is full. */
    CHECK(sr_save_store_restore(&store, folder, backups[count - 1].name));
    CHECK(file_is(store.savedata, "TEST00001002/DATA.BIN", "save 04"));
    CHECK(sr_save_store_backups(&store, folder, backups, 32) == SR_SAVE_BACKUP_KEEP);
    CHECK(backups[0].current);
    /* No name: the newest that is not the save now. */
    CHECK(sr_save_store_restore(&store, folder, NULL));
    CHECK(file_is(store.savedata, "TEST00001002/DATA.BIN", "save 13"));
    CHECK(!sr_save_store_restore(&store, folder, "../TEST00001001/x"));
    CHECK(!sr_save_store_restore(&store, folder, "20000101T000000Z"));
    CHECK(!sr_save_store_restore(&store, "TEST00001077", NULL));

    /* A save changed from outside is kept before the game overwrites it. */
    put_file(store.savedata, "TEST00001002/DATA.BIN", "outside");
    CHECK(save(folder, "inside"));
    CHECK(sr_save_store_restore(&store, folder, NULL));
    CHECK(file_is(store.savedata, "TEST00001002/DATA.BIN", "outside"));

    /* The clock went back: the new backup is still the newest. */
    put_file(store.backups, "TEST00001003/29991231T235959Z/DATA.BIN", "later");
    CHECK(save("TEST00001003", "now"));
    count = sr_save_store_backups(&store, "TEST00001003", backups, 32);
    CHECK(count == 2 && backups[0].current);
    CHECK(strcmp(backups[0].name, "29991231T235959Z-0001") == 0);

    SrSaveStore bare = store;
    bare.backups[0] = 0;
    CHECK(sr_save_store_backup(&bare, folder));
    CHECK(!sr_save_store_restore(&bare, folder, NULL));
}

static void test_copy(void) {
    static SrSaveInfo infos[8];
    SrSaveStore other;
    char path[SR_PATH_MAX];
    put_file(root, "stick/PSP/SAVEDATA/TEST00001001/DATA.BIN", "theirs");
    put_file(root, "stick/PSP/SAVEDATA/TEST00001005/DATA.BIN", "five");
    put_file(root, "stick/PSP/SAVEDATA/OTHER0001000/DATA.BIN", "no");
    path_of(path, sizeof(path), root, "stick");
    CHECK(sr_save_store_open(&other, path));
    int count = sr_save_store_list(&other, "TEST00001", infos, 8);
    CHECK(count == 2 && !strcmp(infos[0].folder, "TEST00001001") &&
          !strcmp(infos[1].folder, "TEST00001005"));
    CHECK(infos[1].files == 1 && infos[1].bytes == 4 && infos[1].modified > 0);
    CHECK(sr_save_store_list(&other, "", infos, 2) == 2);
    CHECK(!strcmp(infos[0].folder, "OTHER0001000"));

    CHECK(sr_save_store_copy(&other, &store, "TEST00001005", 0) == SR_SAVE_COPY_DONE);
    CHECK(sr_save_store_copy(&other, &store, "TEST00001005", 0) == SR_SAVE_COPY_SAME);
    CHECK(sr_save_store_copy(&other, &store, "TEST00001001", 0) == SR_SAVE_COPY_EXISTS);
    CHECK(file_is(store.savedata, "TEST00001001/DATA.BIN", "two"));
    CHECK(sr_save_store_copy(&other, &store, "TEST00001001", 1) == SR_SAVE_COPY_DONE);
    CHECK(file_is(store.savedata, "TEST00001001/DATA.BIN", "theirs"));
    CHECK(sr_save_store_restore(&store, "TEST00001001", NULL));
    CHECK(file_is(store.savedata, "TEST00001001/DATA.BIN", "two"));
    CHECK(sr_save_store_copy(&other, &store, "TEST00001099", 1) == SR_SAVE_COPY_ERROR);

    path_of(path, sizeof(path), root, "stick/PSP/SAVEDATA");
    CHECK(sr_save_store_open(&other, path));
    CHECK(sr_save_store_list(&other, "TEST00001", infos, 8) == 2);
    path_of(path, sizeof(path), root, "missing");
    CHECK(!sr_save_store_open(&other, path));
}

static int command(int argc, const char *a, const char *b, const char *c, const char *d) {
    char words[4][SR_PATH_MAX];
    const char *given[4] = {a, b, c, d};
    char *argv[4];
    for (int i = 0; i < 4; i++) {
        snprintf(words[i], sizeof(words[i]), "%s", given[i] ? given[i] : "");
        argv[i] = words[i];
    }
    return sr_save_host_command(argc, argv);
}

static void test_command(void) {
    char stick[SR_PATH_MAX], data[SR_PATH_MAX], out[SR_PATH_MAX];
    path_of(stick, sizeof(stick), root, "host/memstick");
    path_of(data, sizeof(data), root, "host");
    path_of(out, sizeof(out), root, "out");
    put_file(stick, "PSP/SAVEDATA/TEST00001001/DATA.BIN", "mine");
    CHECK(sr_test_set_env("SR_MEMSTICK", NULL) && sr_test_set_env("SR_FSDIR", NULL) &&
          sr_test_set_env("SR_SAVE_BACKUPS", NULL) && sr_test_set_env("SR_DATA_DIR", data));
    CHECK(command(1, "list", 0, 0, 0) == 0);
    CHECK(command(2, "export", out, 0, 0) == 0);
    CHECK(file_is(out, "PSP/SAVEDATA/TEST00001001/DATA.BIN", "mine"));
    put_file(out, "PSP/SAVEDATA/TEST00001001/DATA.BIN", "played on");
    CHECK(command(2, "export", out, 0, 0) == 1);
    CHECK(command(2, "import", out, 0, 0) == 1);
    CHECK(file_is(stick, "PSP/SAVEDATA/TEST00001001/DATA.BIN", "mine"));
    CHECK(command(4, "import", out, "001", "--overwrite") == 0);
    CHECK(file_is(stick, "PSP/SAVEDATA/TEST00001001/DATA.BIN", "played on"));
    CHECK(exists(data, "save-backups/TEST00001001"));
    CHECK(command(2, "backups", "001", 0, 0) == 0);

    /* The F1 panel's view of the same folders. */
    SrSaveView *view = sr_save_host_view();
    CHECK(view->count == 1 && view->selected == -1);
    sr_save_host_view_select(0);
    view = sr_save_host_view();
    CHECK(view->selected == 0 && view->backup_count == 2 && view->backups[0].current);
    sr_save_host_view_restore(1);
    CHECK(file_is(stick, "PSP/SAVEDATA/TEST00001001/DATA.BIN", "mine"));
    view = sr_save_host_view();
    CHECK(!view->status_is_error && view->backups[0].current);

    CHECK(command(2, "restore", "001", 0, 0) == 0);
    CHECK(file_is(stick, "PSP/SAVEDATA/TEST00001001/DATA.BIN", "played on"));
    CHECK(command(2, "restore", "../x", 0, 0) == 2);
    CHECK(command(1, "restore", 0, 0, 0) == 2);
    CHECK(command(0, 0, 0, 0, 0) == 2);
    CHECK(command(3, "import", out, "--force", 0) == 2);
}

static void press(SrSavePicker *picker, uint32_t button) {
    sr_save_picker_input(picker, button);
    sr_save_picker_input(picker, 0);
}

static void fill(SrSavePicker *picker) {
    memset(picker, 0, sizeof(*picker));
    picker->count = 4;
    picker->entries[1].exists = picker->entries[2].exists = 1;
    picker->entries[1].modified = 200;
    picker->entries[2].modified = 100;
}

static void test_picker(void) {
    static SrSavePicker picker;
    fill(&picker);
    sr_save_picker_open(&picker, SR_SAVE_PICKER_LOAD, 0, -1);
    CHECK(picker.cursor == 1);
    /* The press that opened the dialog does not count. */
    sr_save_picker_input(&picker, CIRCLE);
    sr_save_picker_input(&picker, CIRCLE);
    CHECK(sr_save_picker_is_open(&picker));
    sr_save_picker_input(&picker, 0);
    press(&picker, UP);
    CHECK(picker.cursor == 0);
    press(&picker, CIRCLE); /* empty */
    CHECK(picker.state == SR_SAVE_PICKER_LIST);
    press(&picker, UP);
    CHECK(picker.cursor == 3);
    press(&picker, UP);
    press(&picker, CIRCLE);
    CHECK(picker.state == SR_SAVE_PICKER_CHOSEN && picker.cursor == 2);

    /* Saving over a save asks, and No is the default. */
    fill(&picker);
    sr_save_picker_open(&picker, SR_SAVE_PICKER_SAVE, 0, 2);
    CHECK(picker.cursor == 2);
    press(&picker, 0);
    press(&picker, CIRCLE);
    CHECK(picker.state == SR_SAVE_PICKER_CONFIRM);
    press(&picker, CIRCLE);
    CHECK(picker.state == SR_SAVE_PICKER_LIST);
    press(&picker, CIRCLE);
    press(&picker, RIGHT);
    press(&picker, CIRCLE);
    CHECK(picker.state == SR_SAVE_PICKER_CHOSEN);
    fill(&picker);
    sr_save_picker_open(&picker, SR_SAVE_PICKER_SAVE, 0, -1);
    sr_save_picker_choose(&picker, 0);
    CHECK(picker.state == SR_SAVE_PICKER_CHOSEN && picker.cursor == 0);

    /* Cancel leaves the question first, then the list; cross confirms when asked to. */
    fill(&picker);
    sr_save_picker_open(&picker, SR_SAVE_PICKER_DELETE, 1, 1);
    press(&picker, 0);
    press(&picker, CROSS);
    CHECK(picker.state == SR_SAVE_PICKER_CONFIRM);
    press(&picker, CIRCLE);
    CHECK(picker.state == SR_SAVE_PICKER_LIST);
    press(&picker, CIRCLE);
    CHECK(picker.state == SR_SAVE_PICKER_CANCELLED);

    /* Held down, the cursor waits and then runs. */
    fill(&picker);
    picker.count = SR_SAVE_PICKER_MAX;
    sr_save_picker_open(&picker, SR_SAVE_PICKER_SAVE, 0, 0);
    sr_save_picker_input(&picker, 0);
    for (int i = 0; i < 16; i++) sr_save_picker_input(&picker, DOWN);
    CHECK(picker.cursor == 1);
    for (int i = 0; i < 9; i++) sr_save_picker_input(&picker, DOWN);
    CHECK(picker.cursor == 4);

    /* Nothing to load. */
    memset(&picker, 0, sizeof(picker));
    picker.count = 3;
    sr_save_picker_open(&picker, SR_SAVE_PICKER_LOAD, 0, -1);
    CHECK(sr_save_picker_newest(&picker) == -1);
    press(&picker, 0);
    press(&picker, CIRCLE);
    CHECK(picker.state == SR_SAVE_PICKER_CANCELLED);
}

static void remove_all(const char *dir) {
    char path[SR_PATH_MAX];
    struct _finddata_t data;
    path_of(path, sizeof(path), dir, "*");
    intptr_t find = _findfirst(path, &data);
    if (find != -1) {
        do {
            if (!strcmp(data.name, ".") || !strcmp(data.name, "..")) continue;
            path_of(path, sizeof(path), dir, data.name);
            if (data.attrib & _A_SUBDIR)
                remove_all(path);
            else
                (void)sr_file_remove(path);
        } while (_findnext(find, &data) == 0);
        _findclose(find);
    }
    (void)_rmdir(dir);
}

int main(void) {
    char memstick[SR_PATH_MAX], backups[SR_PATH_MAX];
    if (!sr_test_temp_path(root, sizeof(root), "save-store", "") || !sr_test_mkdir(root)) return 2;
    path_of(memstick, sizeof(memstick), root, "ms0");
    path_of(backups, sizeof(backups), root, "backups");
    put_file(root, "ms0/PSP/SAVEDATA/OTHER0001000/DATA.BIN", "other game");
    if (!sr_save_store_init(&store, memstick, backups)) return 2;
    test_sfo();
    test_replace();
#ifndef _WIN32
    test_in_place();
#endif
    test_ring();
    test_copy();
    test_command();
    test_picker();
    CHECK(file_is(store.savedata, "OTHER0001000/DATA.BIN", "other game"));
    if (failures) {
        fprintf(stderr, "%d failure(s); files in %s\n", failures, root);
        return 1;
    }
    remove_all(root);
    puts("save store tests passed");
    return 0;
}
