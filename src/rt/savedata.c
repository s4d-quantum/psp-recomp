/* sceUtilitySavedata: a persistent virtual memory stick.
 *
 * Save operations write real files under the application's ms0/PSP/SAVEDATA tree (override the
 * root with SR_MEMSTICK; a --data-dir / SR_DATA_DIR folder keeps it in memstick/), the same
 * layout PPSSPP and a real PSP use. Secure operations use
 * PPSSPP's Chnnlsv/libkirk path and SFO/file hashes, so encrypted
 * saves round-trip with PPSSPP and real PSP saves. Field offsets and result codes
 * follow PPSSPP's SceUtilitySavedataParam (Core/Dialog/SavedataParam.h); the earlier no-op
 * implementation was also missing the abortStatus word, putting msFree/idList/fileList four
 * bytes too low.
 *
 * Implemented modes: AUTOLOAD/LOAD/LISTLOAD read the data file back into dataBuf;
 * AUTOSAVE/SAVE/LISTSAVE write dataBuf plus PARAM.SFO and the icon/pic/snd blobs;
 * LIST enumerates this game's save directories; FILES lists a save's files; SIZES /
 * GETSIZE report a roomy fake memory stick; the DELETE family removes a save directory.
 *
 * The LIST modes ask the player for the slot (sr_savedata_dialog_*, save_picker.h) when there is
 * a window to ask in; unattended runs take the first slot that has a save.
 *
 * A save is built in a staging folder and swapped in whole, and the folder's contents before and
 * after go into the backup ring (save_store.h).
 */

#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#include "recomp.h"
#include "platform.h"
#include "save_host.h"
#ifdef _WIN32
#include "save_dialog_win.h"
#endif
#include "savedata.h"
#include "savedata_crypto.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

/* SceUtilitySavedataParam offsets. The request grew with the SDK: the first version ends at 0x5c8,
 * and what a game keeps behind it is not part of the request (see has_field). */
enum {
    SDP_size      = 0x00,
    SDP_buttonSwap = 0x08,  /* 0: circle confirms, 1: cross does */
    SDP_result    = 0x1c,
    SDP_mode      = 0x30,
    SDP_gameName  = 0x3c,   /* char[13] */
    SDP_saveName  = 0x4c,   /* char[20] */
    SDP_saveNameList = 0x60,
    SDP_fileName  = 0x64,   /* char[13] */
    SDP_dataBuf   = 0x74,
    SDP_dataBufSize = 0x78,
    SDP_dataSize  = 0x7c,
    SDP_sfoTitle  = 0x80,   /* char[0x80] */
    SDP_sfoSaveTitle = 0x100, /* char[0x80] */
    SDP_sfoDetail = 0x180,  /* char[0x400] */
    SDP_sfoParental = 0x580,
    SDP_icon0     = 0x584,  /* PspUtilitySavedataFileData: buf,bufSize,size,unk */
    SDP_icon1     = 0x594,
    SDP_pic1      = 0x5a4,
    SDP_snd0      = 0x5b4,
    SDP_msFree    = 0x5d0,
    SDP_msData    = 0x5d4,
    SDP_usedData  = 0x5d8,
    SDP_key       = 0x5dc,
    SDP_secureVersion = 0x5ec,
    SDP_idList    = 0x5f4,
    SDP_fileList  = 0x5f8,
    SDP_sizeInfo  = 0x5fc,
};

/* SceUtilitySavedataType (PPSSPP SavedataParam.h). The MAKEDATA/READDATA/WRITEDATA/ERASE
 * family (13-21) is the no-dialog "secure" API many games use for the actual save IO after
 * presenting their own UI; PPSSPP routes them to the same Save/Load/Delete actions. */
enum { SD_AUTOLOAD=0, SD_AUTOSAVE=1, SD_LOAD=2, SD_SAVE=3, SD_LISTLOAD=4, SD_LISTSAVE=5,
       SD_LISTDELETE=6, SD_LISTALLDELETE=7, SD_SIZES=8, SD_AUTODELETE=9, SD_DELETE=10,
       SD_LIST=11, SD_FILES=12, SD_MAKEDATASECURE=13, SD_MAKEDATA=14, SD_READDATASECURE=15,
       SD_READDATA=16, SD_WRITEDATASECURE=17, SD_WRITEDATA=18, SD_ERASESECURE=19,
       SD_ERASE=20, SD_DELETEDATA=21, SD_GETSIZE=22 };

#define ERR_LOAD_NO_DATA    0x80110307u
#define ERR_LOAD_BROKEN     0x80110306u
#define ERR_LOAD_NOT_FOUND  0x80110309u
#define ERR_DELETE_NO_DATA  0x80110347u
#define ERR_RW_NO_DATA      0x80110327u
#define ERR_RW_NOT_FOUND    0x80110329u
#define ERR_RW_MS_FULL      0x80110323u
#define ERR_SIZES_NO_DATA   0x801103C7u   /* SIZES on a save that doesn't exist yet (PPSSPP) */
#define ERR_SAVE_PARAM      0x80110388u

/* SceUtilitySavedataParam: bind result (offset 0x34, after mode). PPSSPP sets 1021 on every
 * successful load -- "PSP always responds this and this unlocks some games". */
#define SDP_bind 0x34

#define CLUSTER 0x8000u          /* 32 KB "memory stick" cluster */
#define FREE_CLUSTERS 0x4000u    /* pretend 512 MB free */

static void rd_cstr(uint32_t addr, char *out, int max) {
    int i = 0;
    if (addr) for (; i < max - 1; i++) {
        uint8_t c = MEM_R8(addr + (uint32_t)i);
        if (!c) break;
        out[i] = (char)c;
    }
    out[i] = 0;
}

/* ms0/PSP/SAVEDATA/<gameName><saveName> */
static int save_dir(char *out, int cap, const char *game, const char *save) {
    char root[SR_PATH_MAX];
    int length;
    if (!sr_save_host_memstick(root, sizeof(root))) return 0;
    length = snprintf(
        out, (size_t)cap, "%s/PSP/SAVEDATA/%s%s",
        root, game, save);
    if (length < 0 || length >= cap) {
        fprintf(stderr, "savedata: save directory path is too long\n");
        return 0;
    }
    return 1;
}

static int sdlog(void) { static int v = -1; if (v < 0) v = getenv("SR_DLGLOG") ? 1 : 0; return v; }

/* CRC-32 as zlib computes it: lets a test compare what was saved and loaded without the data. */
static uint32_t log_crc(uint32_t address, uint32_t size) {
    uint32_t crc = UINT32_MAX;
    for (uint32_t i = 0; i < size; i++) {
        crc ^= MEM_R8(address + i);
        for (int bit = 0; bit < 8; bit++) crc = crc >> 1 ^ (crc & 1u ? 0xedb88320u : 0u);
    }
    return ~crc;
}

/* Whether the request is new enough to have the four-byte (or longer) field at offset. PPSSPP copies
 * only `size` bytes of the request and reads the rest as zero. */
static int has_field(uint32_t param, uint32_t offset, uint32_t length) {
    uint32_t size = MEM_R32(param + SDP_size);
    return size >= length && offset <= size - length;
}

static uint32_t late_field(uint32_t param, uint32_t offset) {
    return has_field(param, offset, 4) ? MEM_R32(param + offset) : 0;
}

static int savedata_key(uint32_t param, uint8_t key[16]) {
    int nonzero = 0;
    memset(key, 0, 16);
    if (!has_field(param, SDP_key, 16)) return 0;
    for (uint32_t i = 0; i < 16; i++) {
        key[i] = MEM_R8(param + SDP_key + i);
        nonzero |= key[i] != 0;
    }
    return nonzero;
}

/* Older builds of this runtime took the key from behind a first-version request, so what the game
 * keeps there went into the encryption. SR_SAVE_LEGACY_KEY is that text, to load those saves; the
 * next save of the slot writes it the way a PSP does. */
static int legacy_key(uint32_t param, uint8_t key[16]) {
#ifdef SR_SAVE_LEGACY_KEY
    static const char kLegacy[] = SR_SAVE_LEGACY_KEY;
    if (has_field(param, SDP_key, 16)) return 0;
    memset(key, 0, 16);
    memcpy(key, kLegacy, sizeof(kLegacy) - 1u < 16u ? sizeof(kLegacy) - 1u : 16u);
    return 1;
#else
    (void)param;
    (void)key;
    return 0;
#endif
}

static int savedata_crypto_mode(uint32_t param, int has_key) {
    uint32_t version = late_field(param, SDP_secureVersion);
    if (version == 1) return 1;
    if (version == 2) return 3;
    if (version == 3) return g_sdk_version > 0x0206ffffu ? 5 : 1;
    if (has_key) return g_sdk_version > 0x0206ffffu ? 5 : 3;
    return 1;
}

static int write_file(const char *dir, const char *name, const uint8_t *data, uint32_t n) {
    char path[SR_PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    int ok = (!n || fwrite(data, 1, n, f) == n) && sr_file_commit(f);
    if (fclose(f) != 0) ok = 0;
    return ok;
}

/* Write a guest FileData blob (icon0/icon1/pic1/snd0) if present. */
static int write_filedata(const char *dir, const char *name, uint32_t fd) {
    uint32_t buf = MEM_R32(fd + 0), size = MEM_R32(fd + 8);
    if (buf && size && size < 0x400000)
        return write_file(dir, name, (const uint8_t *)SR_HOST(buf), size);
    return 1;
}

/* ---- minimal PARAM.SFO writer (PSF v1.1) -------------------------------------------------- */
typedef struct { const char *key; uint16_t fmt; uint32_t len, maxlen; const void *val; } SfoEnt;

static int sfo_write(const char *dir, const char *title, const char *saveTitle,
                     const char *detail, const char *saveDir, uint32_t parental,
                     const char *fileName, int crypto_mode,
                     const uint8_t file_hash[16]) {
    static uint8_t params[128], filelist[3168];   /* zeroed secure blocks */
    /* FILE_LIST entry 0: {char name[13]; u8 hash[16]; u8 pad[3]}. */
    memset(params, 0, sizeof(params));
    memset(filelist, 0, sizeof(filelist));
    if (fileName && fileName[0]) {
        size_t fl = strlen(fileName); if (fl > 12) fl = 12;
        memcpy(filelist, fileName, fl);
        if (crypto_mode && file_hash)
            memcpy(filelist + 13, file_hash, 16);
    }
    char cat[4] = "MS";
    uint32_t pl = parental;
    SfoEnt e[8];
    int n = 0;
    /* keys must be sorted alphabetically */
    e[n++] = (SfoEnt){"CATEGORY",           0x0204, 3, 4, cat};
    e[n++] = (SfoEnt){"PARENTAL_LEVEL",     0x0404, 4, 4, &pl};
    e[n++] = (SfoEnt){"SAVEDATA_DETAIL",    0x0204, (uint32_t)strlen(detail) + 1, 1024, detail};
    e[n++] = (SfoEnt){"SAVEDATA_DIRECTORY", 0x0204, (uint32_t)strlen(saveDir) + 1, 64, saveDir};
    e[n++] = (SfoEnt){"SAVEDATA_FILE_LIST", 0x0004, sizeof(filelist), sizeof(filelist), filelist};
    e[n++] = (SfoEnt){"SAVEDATA_PARAMS",    0x0004, sizeof(params), sizeof(params), params};
    e[n++] = (SfoEnt){"SAVEDATA_TITLE",     0x0204, (uint32_t)strlen(saveTitle) + 1, 128, saveTitle};
    e[n++] = (SfoEnt){"TITLE",              0x0204, (uint32_t)strlen(title) + 1, 128, title};

    uint32_t keyOff[8], keySize = 0, dataOff[8], dataSize = 0;
    for (int i = 0; i < n; i++) {
        keyOff[i] = keySize; keySize += (uint32_t)strlen(e[i].key) + 1;
        dataOff[i] = dataSize; dataSize += (e[i].maxlen + 3) & ~3u;
    }
    uint32_t keyStart = 20 + 16u * (uint32_t)n;
    uint32_t dataStart = (keyStart + keySize + 3) & ~3u;

    uint32_t output_size = dataStart + dataSize;
    uint32_t capacity = (output_size + 15u) & ~15u;
    uint8_t *buf = (uint8_t *)calloc(1, capacity);
    if (!buf) return 0;
    memcpy(buf, "\0PSF", 4);
    *(uint32_t *)(buf + 4) = 0x0101;
    *(uint32_t *)(buf + 8) = keyStart;
    *(uint32_t *)(buf + 12) = dataStart;
    *(uint32_t *)(buf + 16) = (uint32_t)n;
    for (int i = 0; i < n; i++) {
        uint8_t *ix = buf + 20 + 16 * i;
        *(uint16_t *)(ix + 0) = (uint16_t)keyOff[i];
        *(uint16_t *)(ix + 2) = e[i].fmt;
        *(uint32_t *)(ix + 4) = e[i].len;
        *(uint32_t *)(ix + 8) = e[i].maxlen;
        *(uint32_t *)(ix + 12) = dataOff[i];
        strcpy((char *)(buf + keyStart + keyOff[i]), e[i].key);
        memcpy(buf + dataStart + dataOff[i], e[i].val, e[i].len);
    }
    if (crypto_mode &&
        sr_savedata_update_sfo_hash(
            buf, output_size, capacity, dataStart + dataOff[5], crypto_mode) != 0) {
        free(buf);
        return 0;
    }
    int ok = write_file(dir, "PARAM.SFO", buf, output_size);
    free(buf);
    return ok;
}

/* ---- ScePspDateTime (16 bytes) ------------------------------------------------------------- */
static void put_psp_time(uint32_t addr, time_t value) {
    struct tm *time = value ? localtime(&value) : NULL;
    MEM_W16(addr + 0, time ? (uint16_t)(time->tm_year + 1900) : 0);
    MEM_W16(addr + 2, time ? (uint16_t)(time->tm_mon + 1) : 0);
    MEM_W16(addr + 4, time ? (uint16_t)time->tm_mday : 0);
    MEM_W16(addr + 6, time ? (uint16_t)time->tm_hour : 0);
    MEM_W16(addr + 8, time ? (uint16_t)time->tm_min : 0);
    MEM_W16(addr + 10, time ? (uint16_t)time->tm_sec : 0);
    MEM_W32(addr + 12, 0);
}

static void wr_fixed(uint32_t addr, const char *s, int n) {
    for (int i = 0; i < n; i++) MEM_W8(addr + (uint32_t)i, i < (int)strlen(s) ? (uint8_t)s[i] : 0);
}

/* ---- minimal PARAM.SFO reader --------------------------------------------------------------
 * Load must hand the SFO strings BACK to the game (PPSSPP SavedataParam::LoadSFO): games keep
 * their profile/pilot name in SAVEDATA_TITLE and read sfoParam after a load -- without this
 * the name they saved comes back empty. */
static void wr_guest_bytes(uint32_t addr, const uint8_t *v, uint32_t len, uint32_t cap) {
    if (len > cap) len = cap;
    for (uint32_t i = 0; i < len; i++) MEM_W8(addr + i, v[i]);
    for (uint32_t i = len; i < cap; i++) MEM_W8(addr + i, 0);
}

static uint8_t *read_sfo(const char *dir, size_t *size) {
    char path[SR_PATH_MAX];
    snprintf(path, sizeof(path), "%s/PARAM.SFO", dir);
    return sr_save_read_file(path, 1u << 20, size);
}

static void load_sfo_param(uint32_t param, const char *dir) {
    size_t size = 0;
    const uint8_t *value;
    uint32_t length;
    uint8_t *sfo = read_sfo(dir, &size);
    if (!sfo) return;
    if (sr_sfo_find(sfo, size, "TITLE", &value, &length))
        wr_guest_bytes(param + SDP_sfoTitle, value, length, 128);
    if (sr_sfo_find(sfo, size, "SAVEDATA_TITLE", &value, &length))
        wr_guest_bytes(param + SDP_sfoSaveTitle, value, length, 128);
    if (sr_sfo_find(sfo, size, "SAVEDATA_DETAIL", &value, &length))
        wr_guest_bytes(param + SDP_sfoDetail, value, length, 1024);
    if (sr_sfo_find(sfo, size, "PARENTAL_LEVEL", &value, &length) && length >= 4) {
        uint32_t parental;
        memcpy(&parental, value, 4);
        MEM_W32(param + SDP_sfoParental, parental);
    }
    free(sfo);
}

static int load_sfo_crypto(
    const char *dir, const char *file_name,
    uint8_t expected_hash[16], int *has_hash) {
    size_t size = 0;
    const uint8_t *value;
    uint32_t length;
    int crypto_mode = 0;
    *has_hash = 0;
    uint8_t *sfo = read_sfo(dir, &size);
    if (!sfo) return 0;
    if (sr_sfo_find(sfo, size, "SAVEDATA_PARAMS", &value, &length) && length >= 1) {
        switch (value[0]) {
            case 0x01: crypto_mode = 1; break;
            case 0x21: crypto_mode = 3; break;
            case 0x41: crypto_mode = 5; break;
            default: break;
        }
    }
    if (sr_sfo_find(sfo, size, "SAVEDATA_FILE_LIST", &value, &length)) {
        for (uint32_t entry = 0; entry < length / 32u; entry++) {
            const uint8_t *item = value + entry * 32u;
            if (strncmp((const char *)item, file_name, 13) == 0) {
                memcpy(expected_hash, item + 13, 16);
                *has_hash = 1;
                break;
            }
        }
    }
    free(sfo);
    return crypto_mode;
}

/* ---- modes -------------------------------------------------------------------------------- */

#define ERR_SAVE_NO_MS 0x80110381u   /* couldn't write */

/* Writes the request's files into dir, which holds a copy of the save so far. */
static uint32_t write_save(
    uint32_t param, const char *dir, const char *saveDir, int secure) {
    char fileName[16], title[129], saveTitle[129], detail[1025];
    rd_cstr(param + SDP_fileName, fileName, sizeof(fileName));
    uint32_t dataBuf = MEM_R32(param + SDP_dataBuf);
    uint32_t dataSize = MEM_R32(param + SDP_dataSize);
    int crypto_mode = 0;
    uint8_t file_hash[16] = {0};
    if (fileName[0] && dataBuf && dataSize && dataSize < 0x04000000) {
        const uint8_t *file_data = (const uint8_t *)SR_HOST(dataBuf);
        uint8_t *encrypted = NULL;
        uint32_t file_size = dataSize;
        if (secure) {
            uint8_t key[16];
            int has_key = savedata_key(param, key);
            crypto_mode = savedata_crypto_mode(param, has_key);
            if (crypto_mode > 1 && !has_key) return ERR_SAVE_PARAM;
            uint32_t capacity = ((dataSize + 15u) & ~15u) + 16u;
            encrypted = (uint8_t *)calloc(1, capacity);
            if (!encrypted) return ERR_SAVE_PARAM;
            memcpy(encrypted, file_data, dataSize);
            if (sr_savedata_encrypt(
                    crypto_mode, encrypted, &file_size, capacity,
                    file_hash, key) != 0) {
                free(encrypted);
                return ERR_SAVE_PARAM;
            }
            file_data = encrypted;
        }
        int wrote = write_file(dir, fileName, file_data, file_size);
        free(encrypted);
        if (!wrote) return ERR_SAVE_NO_MS;
    }
    rd_cstr(param + SDP_sfoTitle, title, sizeof(title));
    rd_cstr(param + SDP_sfoSaveTitle, saveTitle, sizeof(saveTitle));
    rd_cstr(param + SDP_sfoDetail, detail, sizeof(detail));
    if (!sfo_write(
            dir, title, saveTitle, detail, saveDir,
            MEM_R8(param + SDP_sfoParental), fileName,
            crypto_mode, file_hash) ||
        !write_filedata(dir, "ICON0.PNG", param + SDP_icon0) ||
        !write_filedata(dir, "ICON1.PMF", param + SDP_icon1) ||
        !write_filedata(dir, "PIC1.PNG", param + SDP_pic1) ||
        !write_filedata(dir, "SND0.AT3", param + SDP_snd0))
        return ERR_SAVE_NO_MS;
    return 0;
}

/* A missing backup is worth a message, never a failed save. */
static void back_up(const SrSaveStore *store, const char *folder) {
    if (!sr_save_store_backup(store, folder))
        fprintf(stderr, "savedata: no backup of %s\n", folder);
}

static int save_folder(char *out, size_t size, const char *game, const char *save) {
    int length = snprintf(out, size, "%s%s", game, save);
    return length > 0 && (size_t)length < size && sr_save_folder_valid(out);
}

static uint32_t do_save(
    uint32_t param, const char *game, const char *save, int secure) {
    char stage[SR_PATH_MAX], folder[SR_SAVE_FOLDER_MAX];
    SrSaveStore store;
    if (!save_folder(folder, sizeof(folder), game, save) || !sr_save_host_store(&store))
        return ERR_SAVE_PARAM;
    back_up(&store, folder);
    if (!sr_save_store_begin(&store, folder, stage, sizeof(stage))) return ERR_SAVE_NO_MS;
    uint32_t result = write_save(param, stage, folder, secure);
    if (result == 0 && !sr_save_store_commit(&store, folder)) result = ERR_SAVE_NO_MS;
    if (result != 0) {
        sr_save_store_abort(&store, folder);
        fprintf(stderr, "savedata: %s was not saved (0x%08x)\n", folder, result);
        return result;
    }
    back_up(&store, folder);
    sr_save_host_changed();
    wr_fixed(param + SDP_saveName, save, 20);   /* the slot the save went to (PPSSPP) */
    if (sdlog())
        fprintf(stderr, "savedata: SAVE %s/%s (%u bytes, crc %08x)\n",
                store.savedata, folder, MEM_R32(param + SDP_dataSize),
                log_crc(MEM_R32(param + SDP_dataBuf), MEM_R32(param + SDP_dataSize)));
    return 0;
}

/* Keeps a save the game is about to delete. */
static void back_up_before_delete(const char *game, const char *save) {
    char folder[SR_SAVE_FOLDER_MAX];
    SrSaveStore store;
    if (save_folder(folder, sizeof(folder), game, save) && sr_save_host_store(&store))
        back_up(&store, folder);
    sr_save_host_changed();
}

static int dir_exists(const char *dir) {
    struct _stat64 status;
    return _stat64(dir, &status) == 0 &&
           (status.st_mode & _S_IFDIR) != 0;
}

/* Read a host file into a guest PspUtilitySavedataFileData block {buf, bufSize, size, unk}.
 * PPSSPP loads ICON0/ICON1/PIC1/SND0 back on every Load; some games require it. */
static void load_filedata(const char *dir, const char *name, uint32_t fd) {
    uint32_t buf = MEM_R32(fd + 0), cap = MEM_R32(fd + 4);
    if (!buf || !cap) return;
    char path[SR_PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) return;
    size_t rd = fread(SR_HOST(buf), 1, cap, f);
    fclose(f);
    MEM_W32(fd + 8, (uint32_t)rd);
}

static uint32_t do_load(
    uint32_t param, const char *game, const char *save, int secure) {
    char dir[SR_PATH_MAX], fileName[16], path[SR_PATH_MAX];
    if (!save_dir(dir, sizeof(dir), game, save)) return ERR_SAVE_PARAM;
    rd_cstr(param + SDP_fileName, fileName, sizeof(fileName));
    if (!dir_exists(dir)) {
        if (sdlog()) fprintf(stderr, "savedata: LOAD %s -> no data\n", dir);
        return ERR_LOAD_NO_DATA;
    }
    MEM_W32(param + SDP_dataSize, 0);      /* forced to zero before loading (PPSSPP) */
    /* Blank fileName means success without reading data (PPSSPP LoadSaveData); the SFO and
     * icon blobs are still handed back. */
    if (fileName[0]) {
        snprintf(path, sizeof(path), "%s/%s", dir, fileName);
        FILE *f = fopen(path, "rb");
        if (!f) {
            if (sdlog()) fprintf(stderr, "savedata: LOAD %s -> file not found\n", path);
            return ERR_LOAD_NOT_FOUND;
        }
        uint32_t dataBuf = MEM_R32(param + SDP_dataBuf);
        uint32_t cap = MEM_R32(param + SDP_dataBufSize);
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (n < 0 || n >= 0x04000000) {
            fclose(f);
            return ERR_LOAD_BROKEN;
        }
        uint32_t host_capacity = ((uint32_t)n + 15u) & ~15u;
        uint8_t *host_data = (uint8_t *)calloc(1, host_capacity ? host_capacity : 1);
        if (!host_data) {
            fclose(f);
            return ERR_LOAD_BROKEN;
        }
        size_t rd = fread(host_data, 1, (size_t)n, f);
        fclose(f);
        if (rd != (size_t)n) {
            free(host_data);
            return ERR_LOAD_BROKEN;
        }
        uint32_t loaded_size = (uint32_t)n;
        int legacy_plaintext = 0;
        if (secure) {
            uint8_t expected_hash[16], key[16];
            int has_hash;
            int crypto_mode = load_sfo_crypto(
                dir, fileName, expected_hash, &has_hash);
            if (crypto_mode) {
                int has_key = savedata_key(param, key);
                if (crypto_mode > 1 && !has_key) has_key = legacy_key(param, key);
                if (crypto_mode > 1 && !has_key) {
                    free(host_data);
                    return ERR_LOAD_BROKEN;
                }
                if (sr_savedata_decrypt(
                        crypto_mode, host_data, &loaded_size, host_capacity,
                        key, has_hash ? expected_hash : NULL) != 0) {
                    free(host_data);
                    return ERR_LOAD_BROKEN;
                }
            } else {
                legacy_plaintext = 1;
            }
        }
        if (!dataBuf || loaded_size > cap) {
            free(host_data);
            return ERR_LOAD_BROKEN;
        }
        memcpy(SR_HOST(dataBuf), host_data, loaded_size);
        free(host_data);
        MEM_W32(param + SDP_dataSize, loaded_size);
        if (sdlog())
            fprintf(stderr, "savedata: LOAD %s (%u bytes, crc %08x) -> buf=0x%08x cap=%u\n",
                    path, loaded_size, log_crc(dataBuf, loaded_size), dataBuf, cap);
        if (legacy_plaintext && getenv("SR_SAVEDATA_MIGRATE")) {
            /* Files produced before secure savedata support were plaintext. Re-save only
             * behind an explicit migration request, using the game's live key. */
            load_sfo_param(param, dir);
            load_filedata(dir, "ICON0.PNG", param + SDP_icon0);
            load_filedata(dir, "ICON1.PMF", param + SDP_icon1);
            load_filedata(dir, "PIC1.PNG", param + SDP_pic1);
            load_filedata(dir, "SND0.AT3", param + SDP_snd0);
            uint32_t result = do_save(param, game, save, 1);
            if (result != 0) return ERR_LOAD_BROKEN;
            if (sdlog()) fprintf(stderr, "savedata: migrated plaintext save to PSP secure format\n");
        }
    } else if (sdlog()) {
        fprintf(stderr, "savedata: LOAD %s (blank fileName: SFO/icons only)\n", dir);
    }
    /* copy the resolved save dir name back into the request (PPSSPP) */
    wr_fixed(param + SDP_saveName, save, 20);
    load_sfo_param(param, dir);            /* hand TITLE/SAVEDATA_TITLE/... back (LoadSFO) */
    load_filedata(dir, "ICON0.PNG", param + SDP_icon0);
    load_filedata(dir, "ICON1.PMF", param + SDP_icon1);
    load_filedata(dir, "PIC1.PNG", param + SDP_pic1);
    load_filedata(dir, "SND0.AT3", param + SDP_snd0);
    MEM_W32(param + SDP_bind, 1021);       /* PSP always responds this; unlocks some games */
    return 0;
}

static uint32_t do_delete(const char *game, const char *save) {
    char dir[SR_PATH_MAX], path[SR_PATH_MAX];
    if (!save_dir(dir, sizeof(dir), game, save)) return ERR_SAVE_PARAM;
    back_up_before_delete(game, save);
    struct _finddata_t data;
    snprintf(path, sizeof(path), "%s/*", dir);
    intptr_t find = _findfirst(path, &data);
    if (find == -1) return ERR_DELETE_NO_DATA;
    do {
        if (!(data.attrib & _A_SUBDIR)) {
            snprintf(path, sizeof(path), "%s/%s", dir, data.name);
            remove(path);
        }
    } while (_findnext(find, &data) == 0);
    _findclose(find);
    _rmdir(dir);
    return 0;
}

/* ERASE/ERASESECURE: remove just the named data file inside the save dir (PPSSPP DeleteData). */
static uint32_t do_erase(uint32_t param, const char *game, const char *save) {
    char dir[SR_PATH_MAX], fileName[16], path[SR_PATH_MAX];
    if (!save_dir(dir, sizeof(dir), game, save)) return ERR_SAVE_PARAM;
    rd_cstr(param + SDP_fileName, fileName, sizeof(fileName));
    if (!fileName[0]) return ERR_RW_NO_DATA;
    back_up_before_delete(game, save);
    snprintf(path, sizeof(path), "%s/%s", dir, fileName);
    if (sdlog()) fprintf(stderr, "savedata: ERASE %s\n", path);
    return remove(path) == 0 ? 0 : ERR_RW_NO_DATA;
}

/* LIST (11): fill idList with this game's save directories. */
static uint32_t do_list(uint32_t param, const char *game) {
    uint32_t idList = late_field(param, SDP_idList);
    if (!idList) return 0;
    uint32_t maxCount = MEM_R32(idList + 0);
    uint32_t entries = MEM_R32(idList + 8);
    uint32_t count = 0;
    char pattern[SR_PATH_MAX], root[SR_PATH_MAX];
    if (!sr_save_host_memstick(root, sizeof(root))) return ERR_SAVE_PARAM;
    snprintf(
        pattern, sizeof(pattern), "%s/PSP/SAVEDATA/%s*",
        root, game);
    struct _finddata_t data;
    intptr_t find = _findfirst(pattern, &data);
    if (find != -1) {
        size_t gl = strlen(game);
        do {
            if (!(data.attrib & _A_SUBDIR)) continue;
            if (data.name[0] == '.') continue;
            if (entries && count < maxCount) {
                uint32_t e = entries + count * 72u;       /* SceUtilitySavedataIdListEntry */
                MEM_W32(e + 0, 0x11FF);                   /* st_mode (directory) */
                put_psp_time(e + 4, data.time_create);
                put_psp_time(e + 20, data.time_access);
                put_psp_time(e + 36, data.time_write);
                wr_fixed(e + 52, data.name + gl, 20);  /* saveName part only */
            }
            count++;
        } while (_findnext(find, &data) == 0);
        _findclose(find);
    }
    if (count > maxCount) count = maxCount;
    MEM_W32(idList + 4, count);                           /* resultCount */
    if (sdlog()) fprintf(stderr, "savedata: LIST %s* -> %u saves\n", game, count);
    return 0;
}

static int is_system_file(const char *n) {
    return !_stricmp(n, "PARAM.SFO") || !_stricmp(n, "ICON0.PNG") || !_stricmp(n, "ICON1.PMF") ||
           !_stricmp(n, "PIC1.PNG") || !_stricmp(n, "SND0.AT3");
}

/* FILES (12): list the files inside one save directory. */
static uint32_t do_files(uint32_t param, const char *game, const char *save) {
    uint32_t fl = late_field(param, SDP_fileList);
    if (!fl) return 0;
    uint32_t maxSec = MEM_R32(fl + 0), maxNorm = MEM_R32(fl + 4), maxSys = MEM_R32(fl + 8);
    uint32_t pSec = MEM_R32(fl + 24), pNorm = MEM_R32(fl + 28), pSys = MEM_R32(fl + 32);
    uint32_t nSec = 0, nNorm = 0, nSys = 0;
    char pattern[SR_PATH_MAX], dir[SR_PATH_MAX];
    if (!save_dir(dir, sizeof(dir), game, save)) return ERR_SAVE_PARAM;
    snprintf(pattern, sizeof(pattern), "%s/*", dir);
    struct _finddata_t data;
    intptr_t find = _findfirst(pattern, &data);
    if (find == -1) {
        MEM_W32(fl + 12, 0); MEM_W32(fl + 16, 0); MEM_W32(fl + 20, 0);
        return ERR_LOAD_NO_DATA;                  /* no such save: FILES_NO_DATA semantics */
    }
    do {
        if (data.attrib & _A_SUBDIR) continue;
        int sys = is_system_file(data.name);
        uint32_t *cnt = sys ? &nSys : &nNorm;
        uint32_t base = sys ? pSys : pNorm, cap = sys ? maxSys : maxNorm;
        for (int pass = 0; pass < (sys ? 1 : 2); pass++) {
            if (pass == 1) { cnt = &nSec; base = pSec; cap = maxSec; }   /* data files also "secure" */
            if (base && *cnt < cap) {
                uint32_t e = base + *cnt * 80u;            /* SceUtilitySavedataFileListEntry */
                MEM_W32(e + 0, 0x21FF);                    /* st_mode (file) */
                MEM_W32(e + 4, 0);
                MEM_W32(e + 8, (uint32_t)data.size);
                MEM_W32(e + 12, 0);
                put_psp_time(e + 16, data.time_create);
                put_psp_time(e + 32, data.time_access);
                put_psp_time(e + 48, data.time_write);
                wr_fixed(e + 64, data.name, 16);
            }
            (*cnt)++;
        }
    } while (_findnext(find, &data) == 0);
    _findclose(find);
    if (nSec > maxSec) nSec = maxSec;
    if (nNorm > maxNorm) nNorm = maxNorm;
    if (nSys > maxSys) nSys = maxSys;
    MEM_W32(fl + 12, nSec); MEM_W32(fl + 16, nNorm); MEM_W32(fl + 20, nSys);
    return 0;
}

static uint32_t do_sizes(uint32_t param, const char *game) {
    uint32_t msFree = late_field(param, SDP_msFree);
    if (msFree) {
        MEM_W32(msFree + 0, CLUSTER);
        MEM_W32(msFree + 4, FREE_CLUSTERS);
        MEM_W32(msFree + 8, FREE_CLUSTERS * (CLUSTER / 0x400));
        wr_fixed(msFree + 12, "512 MB", 8);
    }
    int sizes_no_data = 0;
    uint32_t msData = late_field(param, SDP_msData);
    if (msData) {
        /* info block at +36: used clusters/KB of the named save (0 if absent) */
        char game2[16], save2[24], dir[SR_PATH_MAX], pattern[SR_PATH_MAX];
        rd_cstr(msData + 0, game2, 14);
        rd_cstr(msData + 16, save2, 21);
        if (!save_dir(
                dir, sizeof(dir),
                game2[0] ? game2 : game, save2)) {
            return ERR_SAVE_PARAM;
        }
        if (dir_exists(dir)) {
            uint64_t used = 0;
            snprintf(pattern, sizeof(pattern), "%s/*", dir);
            struct _finddata_t data;
            intptr_t find = _findfirst(pattern, &data);
            if (find != -1) {
                do {
                    if (!(data.attrib & _A_SUBDIR))
                        used +=
                            ((uint64_t)data.size + CLUSTER - 1) /
                            CLUSTER * CLUSTER;
                } while (_findnext(find, &data) == 0);
                _findclose(find);
            }
            MEM_W32(msData + 36, (uint32_t)(used / CLUSTER));
            MEM_W32(msData + 40, (uint32_t)(used / 0x400));
            wr_fixed(msData + 44, "", 8);
            MEM_W32(msData + 52, (uint32_t)(used / 0x400));
            wr_fixed(msData + 56, "", 8);
        } else {
            /* PPSSPP SavedataParam::GetSizes: a SIZES query for a save that does NOT exist
             * zeroes the used-space block and returns SIZES_NO_DATA — that's how the game
             * learns "this is a brand-new save". Our old code always returned 0 ("it exists"),
             * so the game treated a freshly-created pilot as an overwrite of existing data and
             * skipped registering it into a profile slot (menu stayed USER:UNKNOWN). */
            MEM_W32(msData + 36, 0);
            MEM_W32(msData + 40, 0);
            wr_fixed(msData + 44, "", 8);
            MEM_W32(msData + 52, 0);
            wr_fixed(msData + 56, "", 8);
            sizes_no_data = 1;
        }
    }
    uint32_t ud = late_field(param, SDP_usedData);
    if (ud) {
        uint32_t total = CLUSTER + CLUSTER;                 /* directory record + SFO */
        if (MEM_R8(param + SDP_fileName) != 0) {
            uint32_t ds = MEM_R32(param + SDP_dataSize);
            total += ((ds + CLUSTER - 1) / CLUSTER) * CLUSTER;
        }
        uint32_t sizes[4] = { MEM_R32(param + SDP_icon0 + 8), MEM_R32(param + SDP_icon1 + 8),
                              MEM_R32(param + SDP_pic1 + 8), MEM_R32(param + SDP_snd0 + 8) };
        for (int i = 0; i < 4; i++) total += ((sizes[i] + CLUSTER - 1) / CLUSTER) * CLUSTER;
        MEM_W32(ud + 0, total / CLUSTER);
        MEM_W32(ud + 4, total / 0x400);
        wr_fixed(ud + 8, "", 8);
        MEM_W32(ud + 16, total / 0x400);
        wr_fixed(ud + 20, "", 8);
    }
    return sizes_no_data ? ERR_SIZES_NO_DATA : 0;
}

/* GETSIZE (22): free/needed space for the sizeInfo block. */
static uint32_t do_getsize(uint32_t param) {
    uint32_t si = late_field(param, SDP_sizeInfo);
    if (!si) return 0;
    uint32_t nSec = MEM_R32(si + 0), nNorm = MEM_R32(si + 4);
    uint32_t pSec = MEM_R32(si + 8), pNorm = MEM_R32(si + 12);
    uint64_t needed = CLUSTER + CLUSTER;                    /* dir record + SFO */
    for (uint32_t i = 0; i < nSec && pSec; i++) {
        uint64_t sz = MEM_R32(pSec + i * 24u) | ((uint64_t)MEM_R32(pSec + i * 24u + 4) << 32);
        needed += (sz + CLUSTER - 1) / CLUSTER * CLUSTER;
    }
    for (uint32_t i = 0; i < nNorm && pNorm; i++) {
        uint64_t sz = MEM_R32(pNorm + i * 24u) | ((uint64_t)MEM_R32(pNorm + i * 24u + 4) << 32);
        needed += (sz + CLUSTER - 1) / CLUSTER * CLUSTER;
    }
    MEM_W32(si + 16, CLUSTER);                              /* sectorSize */
    MEM_W32(si + 20, FREE_CLUSTERS);                        /* freeSectors */
    MEM_W32(si + 24, FREE_CLUSTERS * (CLUSTER / 0x400));    /* freeKB */
    wr_fixed(si + 28, "512 MB", 8);
    MEM_W32(si + 36, (uint32_t)(needed / 0x400));           /* neededKB */
    wr_fixed(si + 40, "", 8);
    MEM_W32(si + 48, (uint32_t)(needed / 0x400));           /* overwriteKB */
    wr_fixed(si + 52, "", 8);
    return 0;
}

/* Resolve the effective saveName (PPSSPP GetSaveDirName): "<>" is a wildcard meaning "any
 * existing save"; the LIST modes carry a saveNameList the user would normally pick from in
 * the system UI -- headless, auto-select the first entry whose directory exists (falling
 * back to the first entry for a fresh LISTSAVE). */
static int resolve_save(
    uint32_t param, uint32_t mode, const char *game,
    char *save, int cap) {
    rd_cstr(param + SDP_saveName, save, cap);
    int wild = !strcmp(save, "<>");
    int isList = (mode == SD_LISTLOAD || mode == SD_LISTSAVE || mode == SD_LISTDELETE);
    uint32_t list = MEM_R32(param + SDP_saveNameList);
    if ((isList || wild) && list) {
        char ent[24], first[24] = "", dir[SR_PATH_MAX];
        for (int i = 0; i < 99; i++) {
            rd_cstr(list + (uint32_t)i * 20, ent, 21);
            if (!ent[0]) break;
            if (!strcmp(ent, "<>")) continue;
            if (!first[0]) snprintf(first, sizeof(first), "%s", ent);
            if (!save_dir(dir, sizeof(dir), game, ent)) return 0;
            if (dir_exists(dir)) {
                snprintf(save, (size_t)cap, "%s", ent);
                return 1;
            }
        }
        if (mode == SD_LISTSAVE && first[0]) {
            snprintf(save, (size_t)cap, "%s", first);
            return 1;
        }
    }
    if (wild) {
        /* no list (or none existed): first existing dir matching <game>* */
        char pattern[SR_PATH_MAX], root[SR_PATH_MAX];
        struct _finddata_t data;
        if (!sr_save_host_memstick(root, sizeof(root))) return 0;
        snprintf(
            pattern, sizeof(pattern), "%s/PSP/SAVEDATA/%s*",
            root, game);
        intptr_t find = _findfirst(pattern, &data);
        save[0] = 0;
        if (find != -1) {
            do {
                if (data.attrib & _A_SUBDIR) {
                    snprintf(
                        save, (size_t)cap, "%s",
                        data.name + strlen(game));
                    break;
                }
            } while (_findnext(find, &data) == 0);
            _findclose(find);
        }
    }
    return 1;
}

static uint32_t execute(uint32_t param, const char *game, const char *save) {
    uint32_t mode = MEM_R32(param + SDP_mode);
    if (sdlog()) fprintf(stderr, "savedata: mode=%u game='%s' save='%s'\n", mode, game, save);
    switch (mode) {
        case SD_AUTOSAVE: case SD_SAVE: case SD_LISTSAVE:
        case SD_MAKEDATASECURE: case SD_WRITEDATASECURE: {
            uint32_t r = do_save(param, game, save, 1);
            /* PPSSPP: MAKEDATA reports a full stick with the RW error code */
            if (r == 0x80110381u && (mode == SD_MAKEDATA || mode == SD_MAKEDATASECURE))
                r = ERR_RW_MS_FULL;
            return r;
        }
        case SD_MAKEDATA: case SD_WRITEDATA: {
            uint32_t r = do_save(param, game, save, 0);
            if (r == 0x80110381u && mode == SD_MAKEDATA)
                r = ERR_RW_MS_FULL;
            return r;
        }
        case SD_AUTOLOAD: case SD_LOAD: case SD_LISTLOAD:
            return do_load(param, game, save, 1);
        case SD_READDATASECURE: {
            uint32_t r = do_load(param, game, save, 1);
            if (r == ERR_LOAD_NO_DATA) r = ERR_RW_NO_DATA;
            if (r == ERR_LOAD_NOT_FOUND) r = ERR_RW_NOT_FOUND;
            return r;
        }
        case SD_READDATA: {
            uint32_t r = do_load(param, game, save, 0);             /* PPSSPP error remap */
            if (r == ERR_LOAD_NO_DATA) r = ERR_RW_NO_DATA;
            if (r == ERR_LOAD_NOT_FOUND) r = ERR_RW_NOT_FOUND;
            return r;
        }
        case SD_LISTDELETE: case SD_DELETE: case SD_AUTODELETE:
            return do_delete(game, save);
        case SD_DELETEDATA: {
            uint32_t r = do_delete(game, save);
            return r == ERR_DELETE_NO_DATA ? ERR_RW_NO_DATA : r;
        }
        case SD_ERASE: case SD_ERASESECURE:
            return do_erase(param, game, save);
        case SD_LIST:
            return do_list(param, game);
        case SD_FILES:
            return do_files(param, game, save);
        case SD_SIZES:
            return do_sizes(param, game);
        case SD_GETSIZE:
            return do_getsize(param);
        default:
            if (sdlog()) fprintf(stderr, "savedata: UNHANDLED mode=%u\n", mode);
            return 0;
    }
}

uint32_t sr_savedata_execute(uint32_t param) {
    if (!param) return 0;
    char game[16], save[24];
    rd_cstr(param + SDP_gameName, game, 14);
    if (!resolve_save(param, MEM_R32(param + SDP_mode), game, save, 21))
        return ERR_SAVE_PARAM;
    return execute(param, game, save);
}

/* ---- the slot list ------------------------------------------------------------------------ */

#define DIALOG_CANCELLED 1u          /* SCE_UTILITY_DIALOG_RESULT_CANCEL */

static SrSavePicker s_picker;
static uint32_t s_picker_param;

/* SR_SAVE_DIALOG=1 asks in unattended runs too, 0 never asks. */
static int dialog_wanted(void) {
    const char *value = getenv("SR_SAVE_DIALOG");
    if (value && value[0]) return strcmp(value, "0") != 0;
    return gui_on() && !getenv("SR_NO_DIALOGS");
}

int sr_savedata_dialog_open(uint32_t param) {
    char game[16], folder[SR_SAVE_FOLDER_MAX], wanted[24];
    SrSaveStore store;
    int focus = -1;
    if (!param || !dialog_wanted()) return 0;
    uint32_t mode = MEM_R32(param + SDP_mode), list = MEM_R32(param + SDP_saveNameList);
    if ((mode != SD_LISTLOAD && mode != SD_LISTSAVE && mode != SD_LISTDELETE) || !list ||
        !sr_save_host_store(&store))
        return 0;
    rd_cstr(param + SDP_gameName, game, 14);
    rd_cstr(param + SDP_saveName, wanted, 21);
    memset(&s_picker, 0, sizeof(s_picker));
    for (uint32_t i = 0; i < SR_SAVE_PICKER_MAX; i++) {
        SrSavePickerEntry *entry = &s_picker.entries[s_picker.count];
        SrSaveInfo info;
        rd_cstr(list + i * 20u, entry->name, 21);
        if (!entry->name[0]) break;
        if (!strcmp(entry->name, "<>") ||
            !save_folder(folder, sizeof(folder), game, entry->name)) {
            entry->name[0] = 0;
            continue;
        }
        if (sr_save_store_info(&store, folder, &info)) {
            entry->exists = 1;
            entry->modified = info.modified;
            snprintf(entry->title, sizeof(entry->title), "%s", info.title);
            snprintf(entry->detail, sizeof(entry->detail), "%s", info.detail);
        }
        if (mode == SD_LISTSAVE && !strcmp(entry->name, wanted)) focus = s_picker.count;
        s_picker.count++;
    }
    if (!s_picker.count) return 0;
    s_picker_param = param;
    sr_save_picker_open(
        &s_picker,
        mode == SD_LISTSAVE ? SR_SAVE_PICKER_SAVE
                            : mode == SD_LISTDELETE ? SR_SAVE_PICKER_DELETE : SR_SAVE_PICKER_LOAD,
        MEM_R32(param + SDP_buttonSwap) == 1, focus);
    if (sdlog())
        fprintf(stderr, "savedata: asking for a slot: %d listed, on '%s'\n",
                s_picker.count, s_picker.entries[s_picker.cursor].name);
    return 1;
}

const SrSavePicker *sr_savedata_dialog(void) {
    return sr_save_picker_is_open(&s_picker) ? &s_picker : NULL;
}
void sr_savedata_dialog_choose(int index) { sr_save_picker_choose(&s_picker, index); }
void sr_savedata_dialog_answer(int yes) { sr_save_picker_answer(&s_picker, yes); }
void sr_savedata_dialog_cancel(void) { sr_save_picker_cancel(&s_picker); }

void sr_savedata_dialog_close(void) { s_picker.state = SR_SAVE_PICKER_CLOSED; }

#ifdef _WIN32
/* The D3D12 and GDI windows cannot draw the list. */
static int ask_with_window(void) {
    int index;
    if (!gui_on() || getenv("SR_NO_DIALOGS")) return 0;
    index = sr_save_dialog_show(&s_picker);
    if (index == SR_SAVE_DIALOG_UNAVAILABLE) return 0;
    if (index >= 0) {
        sr_save_picker_choose(&s_picker, index);
        sr_save_picker_answer(&s_picker, 1);
    } else {
        sr_save_picker_cancel(&s_picker);
    }
    return 1;
}
#endif

/* A front-end that cannot draw the list asks about one slot after the other. */
static void ask_with_messages(void) {
    int saving = s_picker.kind == SR_SAVE_PICKER_SAVE;
    int attended = gui_on() && !getenv("SR_NO_DIALOGS");
    int asked = 0;
    for (int i = 0; i < s_picker.count; i++) {
        int index = (s_picker.cursor + i) % s_picker.count;
        const SrSavePickerEntry *entry = &s_picker.entries[index];
        char text[1024], date[32];
        if (!sr_save_picker_can_choose(&s_picker, index)) continue;
        asked = 1;
        sr_save_host_date(entry->modified, date, sizeof(date));
        const char *verb = saving ? (entry->exists ? "Overwrite" : "Save to")
                                  : s_picker.kind == SR_SAVE_PICKER_DELETE ? "Delete" : "Load";
        if (entry->exists)
            snprintf(text, sizeof(text), "%s slot %s?\n\n%s\n%s\n%s\n\nNo shows the next slot.",
                     verb, entry->name, entry->title, entry->detail, date);
        else
            snprintf(text, sizeof(text), "%s slot %s?\n\n(empty)\n\nNo shows the next slot.",
                     verb, entry->name);
        /* What destroys a save is not the default answer, unless nobody is there to answer. */
        int destroys = entry->exists && s_picker.kind != SR_SAVE_PICKER_LOAD;
        int answer = gui_message(text, 1, 1, destroys && attended);
        if (answer == 1) {
            sr_save_picker_choose(&s_picker, index);
            sr_save_picker_answer(&s_picker, 1);
            return;
        }
        if (answer == 3) break;
    }
    if (!asked) (void)gui_message("There are no saved games.", 0, 0, 0);
    sr_save_picker_cancel(&s_picker);
}

int sr_savedata_dialog_update(uint32_t buttons, uint32_t *result) {
    if (gui_draws_save_dialog())
        sr_save_picker_input(&s_picker, buttons);
#ifdef _WIN32
    else if (ask_with_window())
        ; /* answered */
#endif
    else
        ask_with_messages();
    if (sr_save_picker_is_open(&s_picker)) return 0;
    if (s_picker.state == SR_SAVE_PICKER_CHOSEN) {
        char game[16];
        rd_cstr(s_picker_param + SDP_gameName, game, 14);
        *result = execute(s_picker_param, game, s_picker.entries[s_picker.cursor].name);
    } else {
        *result = s_picker.kind != SR_SAVE_PICKER_SAVE && sr_save_picker_newest(&s_picker) < 0
            ? (s_picker.kind == SR_SAVE_PICKER_LOAD ? ERR_LOAD_NO_DATA : ERR_DELETE_NO_DATA)
            : DIALOG_CANCELLED;
    }
    if (sdlog())
        fprintf(stderr, "savedata: slot dialog closed: '%s', result=0x%08x\n",
                s_picker.state == SR_SAVE_PICKER_CHOSEN
                    ? s_picker.entries[s_picker.cursor].name : "", *result);
    sr_savedata_dialog_close();
    return 1;
}
