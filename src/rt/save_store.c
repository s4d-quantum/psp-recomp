/* Host side of the save folders; see save_store.h. */

#include "save_store.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef _WIN32
#include <dirent.h>
#include <utime.h>
#endif

#define TREE_ENTRIES 128
#define TREE_DEPTH 4
#define FILE_LIMIT (64u << 20)
#define STAGING_NAME ".sr-save-staging"

typedef enum { ENTRY_NONE = 0, ENTRY_FILE, ENTRY_DIR, ENTRY_LINK } EntryKind;

typedef struct {
    char name[SR_SAVE_FOLDER_MAX];
    EntryKind kind;
    int64_t modified;
    uint64_t size;
} Entry;

typedef struct {
    Entry *entries;
    int count;
} Listing;

static int fail(const char *what, const char *path) {
    fprintf(stderr, "saves: %s %s: %s\n", what, path, strerror(errno));
    return 0;
}

static int join(char *out, size_t size, const char *left, const char *right) {
    int length = snprintf(out, size, "%s/%s", left, right);
    if (length < 0 || (size_t)length >= size) {
        fprintf(stderr, "saves: path is too long: %s/%s\n", left, right);
        return 0;
    }
    return 1;
}

#ifdef _WIN32
#define FILETIME_1970 116444736000000000ll /* 100 ns units since 1601 */

/* A symbolic link or a junction. Files of sync clients are reparse points too, but no links. */
static int is_link(const char *path, DWORD attributes) {
    WIN32_FIND_DATAA data;
    if (!(attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return 0;
    HANDLE find = FindFirstFileA(path, &data);
    if (find == INVALID_HANDLE_VALUE) return 0;
    FindClose(find);
    return data.dwReserved0 == IO_REPARSE_TAG_SYMLINK ||
           data.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT;
}

static EntryKind entry_kind(const char *path, int64_t *modified, uint64_t *size) {
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &data)) {
        DWORD error = GetLastError();
        errno = error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? ENOENT : EACCES;
        return ENTRY_NONE;
    }
    if (is_link(path, data.dwFileAttributes)) return ENTRY_LINK;
    if (modified) {
        int64_t written = (int64_t)((uint64_t)data.ftLastWriteTime.dwHighDateTime << 32 |
                                    data.ftLastWriteTime.dwLowDateTime);
        *modified = (written - FILETIME_1970) / 10000000;
    }
    if (size) *size = (uint64_t)data.nFileSizeHigh << 32 | data.nFileSizeLow;
    return (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? ENTRY_DIR : ENTRY_FILE;
}

/* Unlike _stat64, this takes "C:/folder/" and "C:". */
static int is_dir(const char *path) {
    DWORD attributes = GetFileAttributesA(path);
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

static void set_modified(const char *path, int64_t modified) {
    uint64_t written = (uint64_t)(modified * 10000000 + FILETIME_1970);
    FILETIME time = {(DWORD)written, (DWORD)(written >> 32)};
    HANDLE file = CreateFileA(
        path, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return;
    (void)SetFileTime(file, NULL, NULL, &time);
    CloseHandle(file);
}
#else
static EntryKind entry_kind(const char *path, int64_t *modified, uint64_t *size) {
    struct stat status;
    if (lstat(path, &status) != 0) return ENTRY_NONE;
    if (S_ISLNK(status.st_mode)) return ENTRY_LINK;
    if (modified) *modified = (int64_t)status.st_mtime;
    if (size) *size = (uint64_t)status.st_size;
    return S_ISDIR(status.st_mode) ? ENTRY_DIR : ENTRY_FILE;
}

static int is_dir(const char *path) {
    struct stat status;
    return stat(path, &status) == 0 && S_ISDIR(status.st_mode);
}

static void set_modified(const char *path, int64_t modified) {
    struct utimbuf times = {(time_t)modified, (time_t)modified};
    (void)utime(path, &times);
}
#endif

static int make_dirs(const char *path) {
    char work[SR_PATH_MAX];
    if (snprintf(work, sizeof(work), "%s", path) >= (int)sizeof(work)) return 0;
    for (char *p = work + 1; *p; p++) {
        if (*p != '/' && *p != '\\') continue;
        char separator = *p;
        *p = 0;
        (void)_mkdir(work);
        *p = separator;
    }
    (void)_mkdir(work);
    return is_dir(path) ? 1 : fail("cannot make", path);
}

static int by_name(const void *left, const void *right) {
    return strcmp(((const Entry *)left)->name, ((const Entry *)right)->name);
}

static int listing_add(Listing *list, const char *dir, const char *name) {
    char path[SR_PATH_MAX];
    if (!strcmp(name, ".") || !strcmp(name, "..")) return 1;
    if (list->count == TREE_ENTRIES || strlen(name) >= sizeof(list->entries[0].name)) {
        fprintf(stderr, "saves: too many files or too long a name in %s\n", dir);
        return 0;
    }
    if (!join(path, sizeof(path), dir, name)) return 0;
    Entry *entry = &list->entries[list->count];
    snprintf(entry->name, sizeof(entry->name), "%s", name);
    entry->kind = entry_kind(path, &entry->modified, &entry->size);
    if (entry->kind == ENTRY_NONE) return errno == ENOENT || fail("cannot read", path);
    list->count++;
    return 1;
}

/* The entries of a folder, sorted by name. A folder that is not there lists as empty. */
static int list_dir(const char *dir, Listing *list) {
    int ok = 1;
    list->count = 0;
    list->entries = (Entry *)calloc(TREE_ENTRIES, sizeof(Entry));
    if (!list->entries) return 0;
#ifdef _WIN32
    char pattern[SR_PATH_MAX];
    struct _finddata_t data;
    ok = join(pattern, sizeof(pattern), dir, "*");
    intptr_t find = ok ? _findfirst(pattern, &data) : -1;
    if (find != -1) {
        do {
            ok = listing_add(list, dir, data.name);
        } while (ok && _findnext(find, &data) == 0);
        if (ok && errno != ENOENT) ok = fail("cannot list", dir); /* not the end of the folder */
        _findclose(find);
    } else if (ok && errno != ENOENT) {
        ok = fail("cannot list", dir);
    }
#else
    DIR *stream = opendir(dir);
    if (stream) {
        const struct dirent *item;
        while (ok && (errno = 0, item = readdir(stream)) != NULL)
            ok = listing_add(list, dir, item->d_name);
        if (ok && errno) ok = fail("cannot list", dir);
        closedir(stream);
    } else if (errno != ENOENT) {
        ok = fail("cannot list", dir);
    }
#endif
    if (!ok) {
        free(list->entries);
        list->entries = NULL;
        list->count = 0;
        return 0;
    }
    qsort(list->entries, (size_t)list->count, sizeof(Entry), by_name);
    return 1;
}

static int remove_tree(const char *path, int depth) {
    EntryKind kind = entry_kind(path, NULL, NULL);
    if (kind == ENTRY_NONE) return 1;
    /* Windows removes a link to a folder like a folder; what it points to stays. */
    if (kind == ENTRY_LINK && is_dir(path) && sr_dir_remove(path)) return 1;
    if (kind != ENTRY_DIR) return sr_file_remove(path) ? 1 : fail("cannot remove", path);
    Listing list;
    int ok = depth < TREE_DEPTH && list_dir(path, &list);
    if (!ok) return 0;
    for (int i = 0; i < list.count && ok; i++) {
        char child[SR_PATH_MAX];
        ok = join(child, sizeof(child), path, list.entries[i].name) &&
             remove_tree(child, depth + 1);
    }
    free(list.entries);
    return ok && (sr_dir_remove(path) || fail("cannot remove", path));
}

uint8_t *sr_save_read_file(const char *path, size_t limit, size_t *size) {
    FILE *file = fopen(path, "rb");
    uint8_t *data = NULL;
    if (!file) return NULL;
    if (fseek(file, 0, SEEK_END) == 0) {
        long length = ftell(file);
        if (length >= 0 && (size_t)length <= limit && fseek(file, 0, SEEK_SET) == 0) {
            data = (uint8_t *)malloc(length ? (size_t)length : 1u);
            if (data && fread(data, 1, (size_t)length, file) != (size_t)length) {
                free(data);
                data = NULL;
            }
            if (data) *size = (size_t)length;
        }
    }
    fclose(file);
    return data;
}

static int copy_file(const char *from, const char *to, int64_t modified, int commit) {
    size_t size = 0;
    uint8_t *data = sr_save_read_file(from, FILE_LIMIT, &size);
    if (!data) return fail("cannot read", from);
    FILE *file = fopen(to, "wb");
    int ok = file && fwrite(data, 1, size, file) == size && (!commit || sr_file_commit(file));
    if (file && fclose(file) != 0) ok = 0;
    free(data);
    if (!ok) return fail("cannot write", to);
    set_modified(to, modified); /* the date of a save is the date of its files */
    return 1;
}

static int copy_tree(const char *from, const char *to, int commit, int depth) {
    Listing list;
    if (depth >= TREE_DEPTH || !make_dirs(to) || !list_dir(from, &list)) return 0;
    int ok = 1;
    for (int i = 0; i < list.count && ok; i++) {
        const Entry *entry = &list.entries[i];
        char source[SR_PATH_MAX], target[SR_PATH_MAX];
        ok = join(source, sizeof(source), from, entry->name) &&
             join(target, sizeof(target), to, entry->name);
        if (!ok) break;
        if (entry->kind == ENTRY_DIR)
            ok = copy_tree(source, target, commit, depth + 1);
        else if (entry->kind == ENTRY_FILE)
            ok = copy_file(source, target, entry->modified, commit);
        else if (!is_dir(source)) /* a link to a file: copy what it points to */
            ok = copy_file(source, target, (int64_t)time(NULL), commit);
    }
    free(list.entries);
    return ok;
}

static int same_file(const char *left, const char *right) {
    size_t left_size = 0, right_size = 0;
    uint8_t *left_data = sr_save_read_file(left, FILE_LIMIT, &left_size);
    uint8_t *right_data = sr_save_read_file(right, FILE_LIMIT, &right_size);
    int same = left_data && right_data && left_size == right_size &&
               memcmp(left_data, right_data, left_size) == 0;
    free(left_data);
    free(right_data);
    return same;
}

static int same_tree(const char *left, const char *right, int depth) {
    Listing left_list, right_list;
    if (depth >= TREE_DEPTH || !list_dir(left, &left_list)) return 0;
    if (!list_dir(right, &right_list)) {
        free(left_list.entries);
        return 0;
    }
    int same = left_list.count == right_list.count;
    for (int i = 0; i < left_list.count && same; i++) {
        const char *name = left_list.entries[i].name;
        char left_path[SR_PATH_MAX], right_path[SR_PATH_MAX];
        same = !strcmp(name, right_list.entries[i].name) &&
               join(left_path, sizeof(left_path), left, name) &&
               join(right_path, sizeof(right_path), right, name);
        if (!same) break;
        same = is_dir(left_path) ? same_tree(left_path, right_path, depth + 1)
                                 : same_file(left_path, right_path);
    }
    free(left_list.entries);
    free(right_list.entries);
    return same;
}

/* ---- PARAM.SFO ---------------------------------------------------------------------------- */

static uint32_t read_u32(const uint8_t *data) {
    return (uint32_t)data[0] | (uint32_t)data[1] << 8 | (uint32_t)data[2] << 16 |
           (uint32_t)data[3] << 24;
}

int sr_sfo_find(
    const uint8_t *sfo, size_t size, const char *key,
    const uint8_t **value, uint32_t *length) {
    if (!sfo || size < 20u || size > UINT32_MAX || memcmp(sfo, "\0PSF", 4) != 0) return 0;
    uint32_t keys = read_u32(sfo + 8), data = read_u32(sfo + 12), count = read_u32(sfo + 16);
    if (keys > size || data > size || count > (size - 20u) / 16u) return 0;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *index = sfo + 20u + 16u * i;
        uint32_t key_offset = (uint32_t)index[0] | (uint32_t)index[1] << 8;
        uint32_t value_length = read_u32(index + 4), value_offset = read_u32(index + 12);
        if (key_offset >= size - keys || value_offset > size - data ||
            value_length > size - data - value_offset)
            continue;
        const char *name = (const char *)sfo + keys + key_offset;
        if (!memchr(name, 0, size - keys - key_offset) || strcmp(name, key) != 0) continue;
        *value = sfo + data + value_offset;
        *length = value_length;
        return 1;
    }
    return 0;
}

static void sfo_text(
    const uint8_t *sfo, size_t size, const char *key, char *out, size_t out_size) {
    const uint8_t *value;
    uint32_t length;
    out[0] = 0;
    if (!sr_sfo_find(sfo, size, key, &value, &length)) return;
    size_t used = 0;
    while (used < length && value[used] && used + 1u < out_size) {
        out[used] = (char)value[used];
        used++;
    }
    /* Do not leave part of a UTF-8 character at a cut. */
    if (used < length && value[used])
        while (used && ((unsigned char)value[used] & 0xc0u) == 0x80u) used--;
    out[used] = 0;
}

/* ---- the store ---------------------------------------------------------------------------- */

int sr_save_folder_valid(const char *folder) {
    size_t length = folder ? strlen(folder) : 0u;
    if (!length || length >= SR_SAVE_FOLDER_MAX || folder[0] == '.') return 0;
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)folder[i];
        if (c < 0x20u || c == 0x7fu || strchr("/\\:*?\"<>|", c)) return 0;
    }
    return 1;
}

static int store_set(SrSaveStore *store, const char *savedata, const char *backups) {
    char parent[SR_PATH_MAX];
    int length = snprintf(store->savedata, sizeof(store->savedata), "%s", savedata);
#ifndef _WIN32
    /* SAVEDATA may be a link to another emulator's; the staging folder has to be on the
     * same file system as the real one. */
    char *resolved = realpath(savedata, NULL);
    if (resolved) length = snprintf(store->savedata, sizeof(store->savedata), "%s", resolved);
    free(resolved);
#endif
    if (length <= 0 || (size_t)length >= sizeof(store->savedata)) return 0;
    snprintf(parent, sizeof(parent), "%s", store->savedata);
    size_t end = strlen(parent);
    while (end > 1u && (parent[end - 1u] == '/' || parent[end - 1u] == '\\')) parent[--end] = 0;
    while (end && parent[end - 1u] != '/' && parent[end - 1u] != '\\') end--;
    if (end > 1u) end--;
    parent[end] = 0;
    if (!join(store->staging, sizeof(store->staging), parent[0] ? parent : ".", STAGING_NAME))
        return 0;
    length = snprintf(store->backups, sizeof(store->backups), "%s", backups ? backups : "");
    return length >= 0 && (size_t)length < sizeof(store->backups);
}

int sr_save_store_init(SrSaveStore *store, const char *memstick, const char *backups) {
    char savedata[SR_PATH_MAX];
    memset(store, 0, sizeof(*store));
    return memstick && memstick[0] &&
           join(savedata, sizeof(savedata), memstick, "PSP/SAVEDATA") &&
           store_set(store, savedata, backups);
}

int sr_save_store_open(SrSaveStore *store, const char *path) {
    char savedata[SR_PATH_MAX];
    memset(store, 0, sizeof(*store));
    if (!path || !path[0] || !join(savedata, sizeof(savedata), path, "PSP/SAVEDATA")) return 0;
    if (is_dir(savedata)) return store_set(store, savedata, NULL);
    if (!is_dir(path)) return 0;
    return store_set(store, path, NULL);
}

static int stage_path(
    const SrSaveStore *store, const char *part, const char *folder, char *out, size_t size) {
    char parent[SR_PATH_MAX];
    return sr_save_folder_valid(folder) &&
           join(parent, sizeof(parent), store->staging, part) && join(out, size, parent, folder);
}

/* The staging folder has these parts, each with one folder per save:
 *   new   what the game writes now
 *   old   the save that was renamed out of the way; not needed once the new one is in place
 *   back  a full copy of a save that is being written over in place; it counts until it is gone
 *   tmp   unfinished copies and what is being deleted; never needed */
static void clean_staging(const SrSaveStore *store) {
    static const char *const kParts[] = {"new", "old", "back", "tmp"};
    char path[SR_PATH_MAX];
    /* Only removes empty folders, so anything left over stays for the next recovery. */
    for (int i = 0; i < 4; i++)
        if (join(path, sizeof(path), store->staging, kParts[i])) (void)_rmdir(path);
    (void)_rmdir(store->staging);
}

/* An empty place for a save in one of the parts. */
static int stage_make(
    const SrSaveStore *store, const char *part, const char *folder, char *out, size_t size) {
    char parent[SR_PATH_MAX];
    return stage_path(store, part, folder, out, size) &&
           join(parent, sizeof(parent), store->staging, part) && make_dirs(parent) &&
           remove_tree(out, 0);
}

/* Moves the folder away before deleting it, so that half of it is never taken for a save. */
static void discard(const SrSaveStore *store, const char *folder, const char *path) {
    char trash[SR_PATH_MAX];
    if (entry_kind(path, NULL, NULL) == ENTRY_NONE) return;
    int moved = stage_make(store, "tmp", folder, trash, sizeof(trash)) && sr_dir_move(path, trash);
    (void)remove_tree(moved ? trash : path, 0);
}

/* After a commit that failed half-way or was cut short: brings the save back if it is not whole.
 * Fails if that is not possible; the save must not be written then. */
static int put_back(const SrSaveStore *store, const char *folder) {
    char old[SR_PATH_MAX], back[SR_PATH_MAX], current[SR_PATH_MAX];
    if (!stage_path(store, "old", folder, old, sizeof(old)) ||
        !stage_path(store, "back", folder, back, sizeof(back)) ||
        !join(current, sizeof(current), store->savedata, folder))
        return 0;
    if (entry_kind(back, NULL, NULL) != ENTRY_NONE) {
        if (!copy_tree(back, current, 1, 0)) return fail("cannot put back", current);
        discard(store, folder, back);
    } else if (entry_kind(old, NULL, NULL) == ENTRY_NONE) {
        return 1;
    } else if (entry_kind(current, NULL, NULL) != ENTRY_NONE) {
        discard(store, folder, old); /* the new save was already in place */
        return 1;
    } else if (!sr_dir_move(old, current)) {
        return fail("cannot put back", current);
    }
    fprintf(stderr, "saves: put back %s after an unfinished save\n", folder);
    return 1;
}

void sr_save_store_recover(const SrSaveStore *store) {
    static const char *const kKept[] = {"back", "old"}, *const kUnfinished[] = {"new", "tmp"};
    char part[SR_PATH_MAX];
    Listing list;
    if (!is_dir(store->staging)) return;
    for (int k = 0; k < 2; k++) {
        if (!join(part, sizeof(part), store->staging, kKept[k]) || !list_dir(part, &list)) continue;
        for (int i = 0; i < list.count; i++) (void)put_back(store, list.entries[i].name);
        free(list.entries);
    }
    for (int k = 0; k < 2; k++)
        if (join(part, sizeof(part), store->staging, kUnfinished[k])) (void)remove_tree(part, 0);
    clean_staging(store);
}

int sr_save_store_begin(
    const SrSaveStore *store, const char *folder, char *stage, size_t stage_size) {
    char current[SR_PATH_MAX];
    if (!stage_path(store, "new", folder, stage, stage_size) ||
        !join(current, sizeof(current), store->savedata, folder))
        return 0;
    if (!put_back(store, folder) || !remove_tree(stage, 0)) return 0;
    if (is_dir(current) ? copy_tree(current, stage, 1, 0) : make_dirs(stage)) return 1;
    sr_save_store_abort(store, folder);
    return 0;
}

void sr_save_store_abort(const SrSaveStore *store, const char *folder) {
    char stage[SR_PATH_MAX];
    if (stage_path(store, "new", folder, stage, sizeof(stage))) (void)remove_tree(stage, 0);
    (void)put_back(store, folder);
    clean_staging(store);
}

/* For a save folder that is a link or cannot be renamed. */
static int write_over(
    const SrSaveStore *store, const char *folder, const char *stage, const char *current) {
    char copy[SR_PATH_MAX], back[SR_PATH_MAX];
    if (!stage_make(store, "tmp", folder, copy, sizeof(copy)) ||
        !stage_make(store, "back", folder, back, sizeof(back)) || !copy_tree(current, copy, 1, 0))
        return 0;
    if (!sr_dir_move(copy, back)) return fail("cannot keep a copy of", current);
    if (!copy_tree(stage, current, 1, 0)) {
        (void)put_back(store, folder);
        return 0;
    }
    discard(store, folder, back);
    return 1;
}

/* For a new save when the staging folder cannot be renamed into place. */
static int write_new(const char *stage, const char *current) {
    if (_mkdir(current) != 0) return fail("cannot make", current);
    if (copy_tree(stage, current, 1, 0)) return 1;
    (void)remove_tree(current, 0);
    return 0;
}

int sr_save_store_commit(const SrSaveStore *store, const char *folder) {
    char stage[SR_PATH_MAX], old[SR_PATH_MAX], current[SR_PATH_MAX];
    if (!stage_path(store, "new", folder, stage, sizeof(stage)) ||
        !join(current, sizeof(current), store->savedata, folder) ||
        !make_dirs(store->savedata) || !put_back(store, folder) ||
        !stage_make(store, "old", folder, old, sizeof(old)))
        return 0;
    int ok;
    EntryKind kind = entry_kind(current, NULL, NULL);
    if (kind == ENTRY_NONE) {
        ok = sr_dir_move(stage, current) || write_new(stage, current);
    } else if (kind == ENTRY_DIR && sr_dir_move(current, old)) {
        ok = sr_dir_move(stage, current) || fail("cannot move the save to", current);
        (void)put_back(store, folder); /* or deletes the old one */
    } else {
        ok = write_over(store, folder, stage, current);
    }
    if (ok) (void)remove_tree(stage, 0);
    clean_staging(store);
    return ok;
}

static int read_info(const char *dir, const char *folder, SrSaveInfo *info) {
    Listing list;
    char path[SR_PATH_MAX];
    memset(info, 0, sizeof(*info));
    snprintf(info->folder, sizeof(info->folder), "%s", folder);
    if (!is_dir(dir) || !list_dir(dir, &list)) return 0;
    for (int i = 0; i < list.count; i++) {
        if (list.entries[i].kind != ENTRY_FILE) continue;
        info->files++;
        info->bytes += list.entries[i].size;
        if (list.entries[i].modified > info->modified) info->modified = list.entries[i].modified;
    }
    free(list.entries);
    size_t size = 0;
    uint8_t *sfo = join(path, sizeof(path), dir, "PARAM.SFO")
                       ? sr_save_read_file(path, 1u << 20, &size) : NULL;
    if (sfo) {
        sfo_text(sfo, size, "SAVEDATA_TITLE", info->title, sizeof(info->title));
        sfo_text(sfo, size, "SAVEDATA_DETAIL", info->detail, sizeof(info->detail));
    }
    free(sfo);
    return info->files > 0;
}

int sr_save_store_info(const SrSaveStore *store, const char *folder, SrSaveInfo *info) {
    char path[SR_PATH_MAX];
    memset(info, 0, sizeof(*info));
    return sr_save_folder_valid(folder) &&
           join(path, sizeof(path), store->savedata, folder) && read_info(path, folder, info);
}

/* SAVEDATA can hold more folders than a save has files, so this does not use list_dir. */
typedef struct {
    const SrSaveStore *store;
    const char *prefix;
    SrSaveInfo *infos;
    int count, max;
} SaveList;

static void save_list_add(SaveList *list, const char *name) {
    SrSaveInfo info;
    if (strncmp(name, list->prefix, strlen(list->prefix)) != 0 ||
        !sr_save_store_info(list->store, name, &info))
        return;
    int at = list->count;
    while (at > 0 && strcmp(list->infos[at - 1].folder, name) > 0) at--;
    if (at >= list->max) return;
    int moved = list->count - at;
    if (list->count == list->max) moved--;
    else list->count++;
    memmove(&list->infos[at + 1], &list->infos[at], (size_t)moved * sizeof(info));
    list->infos[at] = info;
}

int sr_save_store_list(
    const SrSaveStore *store, const char *prefix, SrSaveInfo *infos, int max) {
    SaveList list = {store, prefix ? prefix : "", infos, 0, max};
#ifdef _WIN32
    char pattern[SR_PATH_MAX];
    struct _finddata_t data;
    if (!join(pattern, sizeof(pattern), store->savedata, "*")) return 0;
    intptr_t find = _findfirst(pattern, &data);
    if (find == -1) return 0;
    do {
        save_list_add(&list, data.name);
    } while (_findnext(find, &data) == 0);
    _findclose(find);
#else
    DIR *stream = opendir(store->savedata);
    if (!stream) return 0;
    const struct dirent *item;
    while ((item = readdir(stream)) != NULL) save_list_add(&list, item->d_name);
    closedir(stream);
#endif
    return list.count;
}

/* ---- backups ------------------------------------------------------------------------------ */

static int backup_dir(const SrSaveStore *store, const char *folder, char *out, size_t size) {
    return store->backups[0] && sr_save_folder_valid(folder) &&
           join(out, size, store->backups, folder);
}

static int backup_name_valid(const char *name) {
    size_t length = name ? strlen(name) : 0u;
    if (length < 16u || length >= SR_SAVE_BACKUP_NAME_MAX) return 0;
    return strspn(name, "0123456789TZ-") == length;
}

/* The ring's entries, oldest first (the names sort by time). */
static int list_ring(const char *ring, Listing *list) {
    if (!list_dir(ring, list)) return 0;
    int kept = 0;
    for (int i = 0; i < list->count; i++)
        if (list->entries[i].kind == ENTRY_DIR && backup_name_valid(list->entries[i].name))
            list->entries[kept++] = list->entries[i];
    list->count = kept;
    return 1;
}

/* A name for now that sorts after `newest`, also when the clock went back. */
static int next_backup_name(const char *newest, char *out, size_t size) {
    char stamp[24];
    time_t now = time(NULL);
    const struct tm *utc = gmtime(&now);
    if (!utc || !strftime(stamp, sizeof(stamp), "%Y%m%dT%H%M%SZ", utc)) return 0;
    if (!newest || strcmp(stamp, newest) > 0)
        return snprintf(out, size, "%s", stamp) < (int)size;
    char base[SR_SAVE_BACKUP_NAME_MAX];
    snprintf(base, sizeof(base), "%.*s", (int)sizeof(base) - 1, newest);
    char *suffix = strchr(base, '-');
    long number = 1;
    if (suffix) {
        number = strtol(suffix + 1, NULL, 10) + 1;
        *suffix = 0;
    }
    if (number > 9999) return 0;
    return snprintf(out, size, "%s-%04ld", base, number) < (int)size;
}

int sr_save_store_backup(const SrSaveStore *store, const char *folder) {
    char current[SR_PATH_MAX], ring[SR_PATH_MAX], path[SR_PATH_MAX], work[SR_PATH_MAX];
    char name[SR_SAVE_BACKUP_NAME_MAX];
    Listing list;
    if (!store->backups[0]) return 1;
    if (!backup_dir(store, folder, ring, sizeof(ring)) ||
        !join(current, sizeof(current), store->savedata, folder))
        return 0;
    if (!is_dir(current)) return 1;
    if (!make_dirs(ring) || !list_ring(ring, &list)) return 0;
    const char *newest = list.count ? list.entries[list.count - 1].name : NULL;
    int ok = 1;
    if (newest && join(path, sizeof(path), ring, newest) && same_tree(current, path, 0))
        goto done;
    /* Copied under another name first: a backup that is there is complete. */
    ok = next_backup_name(newest, name, sizeof(name)) &&
         join(path, sizeof(path), ring, name) && join(work, sizeof(work), ring, ".partial") &&
         remove_tree(work, 0) && copy_tree(current, work, 0, 0) &&
         (sr_dir_move(work, path) || fail("cannot make the backup", path));
    for (int i = 0; ok && i < list.count + 1 - SR_SAVE_BACKUP_KEEP; i++)
        if (join(path, sizeof(path), ring, list.entries[i].name)) (void)remove_tree(path, 0);
done:
    free(list.entries);
    return ok;
}

int sr_save_store_backups(
    const SrSaveStore *store, const char *folder, SrSaveBackup *backups, int max) {
    char ring[SR_PATH_MAX], path[SR_PATH_MAX], current[SR_PATH_MAX];
    Listing list;
    if (!backup_dir(store, folder, ring, sizeof(ring)) ||
        !join(current, sizeof(current), store->savedata, folder) || !list_ring(ring, &list))
        return 0;
    int count = 0;
    for (int i = list.count; i-- > 0 && count < max;) {
        SrSaveBackup *backup = &backups[count];
        if (!join(path, sizeof(path), ring, list.entries[i].name) ||
            !read_info(path, folder, &backup->info))
            continue;
        snprintf(backup->name, sizeof(backup->name), "%.*s",
                 (int)sizeof(backup->name) - 1, list.entries[i].name);
        backup->current = is_dir(current) && same_tree(current, path, 0);
        count++;
    }
    free(list.entries);
    return count;
}

/* Replaces to/folder with the tree at source. */
static int replace_with(const SrSaveStore *to, const char *folder, const char *source) {
    char stage[SR_PATH_MAX];
    if (!stage_path(to, "new", folder, stage, sizeof(stage)) || !remove_tree(stage, 0)) return 0;
    if (copy_tree(source, stage, 1, 0) && sr_save_store_commit(to, folder)) return 1;
    sr_save_store_abort(to, folder);
    return 0;
}

int sr_save_store_restore(const SrSaveStore *store, const char *folder, const char *name) {
    char ring[SR_PATH_MAX], path[SR_PATH_MAX], kept[SR_PATH_MAX];
    char chosen[SR_SAVE_BACKUP_NAME_MAX] = "";
    if (!backup_dir(store, folder, ring, sizeof(ring))) return 0;
    if (name) {
        if (!backup_name_valid(name)) return 0;
        snprintf(chosen, sizeof(chosen), "%s", name);
    } else {
        SrSaveBackup *all = (SrSaveBackup *)calloc(TREE_ENTRIES, sizeof(SrSaveBackup));
        int count = all ? sr_save_store_backups(store, folder, all, TREE_ENTRIES) : 0;
        for (int i = 0; i < count && !chosen[0]; i++)
            if (!all[i].current) snprintf(chosen, sizeof(chosen), "%s", all[i].name);
        free(all);
        if (!chosen[0]) return 0;
    }
    if (!join(path, sizeof(path), ring, chosen) || !is_dir(path) ||
        !join(kept, sizeof(kept), ring, ".restore") || !remove_tree(kept, 0))
        return 0;
    /* Backing up the present save can push the chosen backup out of a full ring. */
    int ok = copy_tree(path, kept, 0, 0) && sr_save_store_backup(store, folder) &&
             replace_with(store, folder, kept) && sr_save_store_backup(store, folder);
    (void)remove_tree(kept, 0);
    return ok;
}

SrSaveCopyResult sr_save_store_copy(
    const SrSaveStore *from, const SrSaveStore *to, const char *folder, int overwrite) {
    char source[SR_PATH_MAX], target[SR_PATH_MAX];
    if (!sr_save_folder_valid(folder) ||
        !join(source, sizeof(source), from->savedata, folder) ||
        !join(target, sizeof(target), to->savedata, folder) || !is_dir(source))
        return SR_SAVE_COPY_ERROR;
    if (is_dir(target)) {
        if (same_tree(source, target, 0)) return SR_SAVE_COPY_SAME;
        if (!overwrite) return SR_SAVE_COPY_EXISTS;
    }
    if (!sr_save_store_backup(to, folder) || !replace_with(to, folder, source))
        return SR_SAVE_COPY_ERROR;
    if (!sr_save_store_backup(to, folder)) fprintf(stderr, "saves: no backup of %s\n", folder);
    return SR_SAVE_COPY_DONE;
}
