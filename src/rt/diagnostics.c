/* The bug report file; see diagnostics.h. */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "diagnostics.h"
#include "log_file.h"
#include "platform.h"
#include "save_host.h"
#include "settings_path.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef _WIN32
#include <sys/utsname.h>
extern char **environ;
#endif

#ifndef SR_GAME_TITLE
#define SR_GAME_TITLE "PSP Recomp"
#endif
#ifndef SR_SAVE_GAME_ID
#define SR_SAVE_GAME_ID ""
#endif
#ifndef SR_BUILD_VERSION
#define SR_BUILD_VERSION "unknown"
#endif

/* Part of stb_image_write.h, but not declared there; texrep_loader.c compiles it. */
unsigned char *stbi_zlib_compress(unsigned char *data, int size, int *packed_size, int quality);

/* Of a longer log, this much of its start and end goes into the file. */
#define LOG_START_BYTES (1024u * 1024u)
#define LOG_END_BYTES (3u * 1024u * 1024u)

/* ---- zip ---------------------------------------------------------------------------- */

typedef struct ZipEntry {
    char name[128];
    uint32_t crc, packed, size, offset;
    uint16_t method;
} ZipEntry;

struct SrZip {
    FILE *file;
    int ok, count;
    uint16_t date, time;
    uint32_t offset;
    ZipEntry entries[32];
};

static uint32_t crc32_of(const uint8_t *data, size_t size) {
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < size; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static uint8_t *put16(uint8_t *at, unsigned value) {
    at[0] = (uint8_t)value;
    at[1] = (uint8_t)(value >> 8);
    return at + 2;
}

static uint8_t *put32(uint8_t *at, uint32_t value) {
    return put16(put16(at, value & 0xffffu), value >> 16);
}

static void zip_write(SrZip *zip, const void *data, size_t size) {
    if (size && fwrite(data, 1, size, zip->file) != size) zip->ok = 0;
    zip->offset += (uint32_t)size;
}

/* What the local header and the directory have in common. */
static uint8_t *put_entry(const SrZip *zip, uint8_t *at, const ZipEntry *entry) {
    at = put16(at, 20);
    at = put16(at, 0x800);   /* names are UTF-8 */
    at = put16(at, entry->method);
    at = put16(at, zip->time);
    at = put16(at, zip->date);
    at = put32(at, entry->crc);
    at = put32(at, entry->packed);
    at = put32(at, entry->size);
    at = put16(at, (unsigned)strlen(entry->name));
    return put16(at, 0);
}

SrZip *sr_zip_open(const char *path) {
    SrZip *zip = (SrZip *)calloc(1, sizeof(*zip));
    time_t now = time(NULL);
    const struct tm *utc = gmtime(&now);
    if (!zip) return NULL;
    zip->file = fopen(path, "wb");
    if (!zip->file) {
        free(zip);
        return NULL;
    }
    zip->ok = 1;
    if (utc) {
        zip->date = (uint16_t)((utc->tm_year - 80) << 9 | (utc->tm_mon + 1) << 5 | utc->tm_mday);
        zip->time = (uint16_t)(utc->tm_hour << 11 | utc->tm_min << 5 | utc->tm_sec / 2);
    }
    return zip;
}

int sr_zip_add(SrZip *zip, const char *name, const void *data, size_t size) {
    uint8_t header[30], *packed = NULL, *at = header;
    int packed_size = 0;
    if (!zip || !zip->ok || size > 0x7fffffffu || strlen(name) >= sizeof(zip->entries[0].name) ||
        zip->count >= (int)(sizeof(zip->entries) / sizeof(zip->entries[0])))
        return 0;
    ZipEntry *entry = &zip->entries[zip->count++];
    strcpy(entry->name, name);
    entry->crc = crc32_of((const uint8_t *)data, size);
    entry->size = entry->packed = (uint32_t)size;
    entry->offset = zip->offset;
    if (size) packed = stbi_zlib_compress((unsigned char *)data, (int)size, &packed_size, 8);
    /* zlib's 2-byte header and 4-byte checksum are not part of a zip's deflate data. */
    if (packed && packed_size > 6 && (uint32_t)packed_size - 6u < size) {
        entry->method = 8;
        entry->packed = (uint32_t)packed_size - 6u;
    }
    at = put32(at, 0x04034b50u);
    put_entry(zip, at, entry);
    zip_write(zip, header, sizeof(header));
    zip_write(zip, name, strlen(name));
    zip_write(zip, entry->method ? packed + 2 : (const uint8_t *)data, entry->packed);
    free(packed);
    return zip->ok;
}

int sr_zip_close(SrZip *zip) {
    uint8_t record[46], *at;
    uint32_t start;
    int ok;
    if (!zip) return 0;
    start = zip->offset;
    for (int i = 0; i < zip->count; i++) {
        const ZipEntry *entry = &zip->entries[i];
        at = put32(record, 0x02014b50u);
        at = put16(at, 20);
        at = put_entry(zip, at, entry);
        at = put16(at, 0);   /* comment, disk, attributes */
        at = put16(at, 0);
        at = put16(at, 0);
        at = put32(at, 0);
        put32(at, entry->offset);
        zip_write(zip, record, sizeof(record));
        zip_write(zip, entry->name, strlen(entry->name));
    }
    at = put32(record, 0x06054b50u);
    at = put32(at, 0);
    at = put16(at, (unsigned)zip->count);
    at = put16(at, (unsigned)zip->count);
    at = put32(at, zip->offset - start);
    at = put32(at, start);
    put16(at, 0);
    zip_write(zip, record, 22);
    if (fclose(zip->file) != 0) zip->ok = 0;
    ok = zip->ok;
    free(zip);
    return ok;
}

/* ---- texts -------------------------------------------------------------------------- */

typedef struct Text {
    char *data;
    size_t length, room;
    int failed;
} Text;

static void text_add(Text *text, const char *data, size_t length) {
    if (text->failed) return;
    if (length >= text->room - text->length) {
        size_t room = (text->length + length + 1u) * 2u;
        char *data_new = (char *)realloc(text->data, room);
        if (!data_new) {
            text->failed = 1;
            return;
        }
        text->data = data_new;
        text->room = room;
    }
    memcpy(text->data + text->length, data, length);
    text->length += length;
    text->data[text->length] = 0;
}

static void text_printf(Text *text, const char *format, ...) {
    char line[2048];
    va_list arguments;
    int length;
    va_start(arguments, format);
    length = vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    if (length < 0) return;
    text_add(text, line, (size_t)length < sizeof(line) ? (size_t)length : sizeof(line) - 1u);
}

static int name_character(char c) {
    return isalnum((unsigned char)c) || c == '_';
}

static int same_path(const char *left, const char *right, size_t length) {
#ifdef _WIN32
    for (size_t i = 0; i < length; i++) {
        char a = (char)tolower((unsigned char)left[i]), b = (char)tolower((unsigned char)right[i]);
        if (a != b && !((a == '/' || a == '\\') && (b == '/' || b == '\\'))) return 0;
    }
    return 1;
#else
    return memcmp(left, right, length) == 0;
#endif
}

char *sr_diagnostics_redact(const char *text, size_t length, const char *home, const char *user) {
    Text out = {0};
    size_t home_length = home ? strlen(home) : 0, user_length = user ? strlen(user) : 0;
    size_t i = 0, kept = 0;
    while (home_length > 1 && (home[home_length - 1] == '/' || home[home_length - 1] == '\\'))
        home_length--;
    if (home_length < 3) home_length = 0;
    text_add(&out, "", 0);
    while (i < length) {
        size_t skip = 0;
        const char *instead = "";
        if (home_length && length - i >= home_length && same_path(text + i, home, home_length) &&
            (length - i == home_length || !name_character(text[i + home_length]))) {
            skip = home_length;
            instead = "~";
        } else if (user_length && length - i >= user_length &&
                   same_path(text + i, user, user_length) &&
                   (!i || !name_character(text[i - 1])) &&
                   (length - i == user_length || !name_character(text[i + user_length]))) {
            skip = user_length;
            instead = "<user>";
        }
        if (!skip) {
            i++;
            continue;
        }
        text_add(&out, text + kept, i - kept);
        text_add(&out, instead, strlen(instead));
        i += skip;
        kept = i;
    }
    text_add(&out, text + kept, length - kept);
    if (out.failed) {
        free(out.data);
        return NULL;
    }
    return out.data;
}

static const char *home_folder(void) {
#ifdef _WIN32
    return getenv("USERPROFILE");
#else
    return getenv("HOME");
#endif
}

static const char *user_name(void) {
#ifdef _WIN32
    return getenv("USERNAME");
#else
    const char *name = getenv("USER");
    return name && name[0] ? name : getenv("LOGNAME");
#endif
}

static int add_text(SrZip *zip, const char *name, const char *data, size_t length) {
    char *clean = sr_diagnostics_redact(data, length, home_folder(), user_name());
    int ok = clean && sr_zip_add(zip, name, clean, strlen(clean));
    free(clean);
    return ok;
}

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/'), *back = strrchr(path, '\\');
    if (back && (!slash || back > slash)) slash = back;
    return slash ? slash + 1 : path;
}

/* A text file, shortened in the middle when it is long. Returns 0 when there is none. */
static int add_file(SrZip *zip, const char *folder, const char *path) {
    char name[128];
    Text text = {0};
    char *buffer;
    size_t count;
    long size;
    FILE *file = fopen(path, "rb");
    if (!file) return 0;
    buffer = (char *)malloc(LOG_END_BYTES);
    if (!buffer || fseek(file, 0, SEEK_END) != 0 || (size = ftell(file)) < 0) {
        free(buffer);
        fclose(file);
        return 0;
    }
    rewind(file);
    text_add(&text, "", 0);
    if ((size_t)size > LOG_START_BYTES + LOG_END_BYTES) {
        count = fread(buffer, 1, LOG_START_BYTES, file);
        text_add(&text, buffer, count);
        text_printf(&text, "\n[... %ld bytes left out ...]\n",
                    size - (long)(LOG_START_BYTES + LOG_END_BYTES));
        fseek(file, -(long)LOG_END_BYTES, SEEK_END);
    }
    while ((count = fread(buffer, 1, LOG_END_BYTES, file)) > 0) text_add(&text, buffer, count);
    fclose(file);
    free(buffer);
    /* A zero byte would end the text early. */
    for (size_t i = 0; i < text.length; i++)
        if (!text.data[i]) text.data[i] = ' ';
    snprintf(name, sizeof(name), "%s%s", folder, base_name(path));
    count = !text.failed && add_text(zip, name, text.data, text.length);
    free(text.data);
    return (int)count;
}

static void add_setting(SrZip *zip, const char *variable, const char *filename) {
    char path[SR_PATH_MAX], error[256];
    const char *setting = getenv(variable);
    if (setting && setting[0] && strcmp(setting, "0") != 0)
        (void)add_file(zip, "", setting);
    else if (sr_settings_path(filename, path, sizeof(path), error, sizeof(error)))
        (void)add_file(zip, "", path);
}

/* ---- this computer ------------------------------------------------------------------ */

#ifndef _WIN32
/* The rest of the first line of a file that starts with key. */
static void describe_line(Text *report, const char *label, const char *path, const char *key) {
    char line[512];
    FILE *file = fopen(path, "r");
    if (!file) return;
    while (fgets(line, sizeof(line), file)) {
        char *value = line + strlen(key);
        if (strncmp(line, key, strlen(key)) != 0) continue;
        value += strspn(value, " \t:=\"");
        value[strcspn(value, "\"\r\n")] = 0;
        text_printf(report, "%s: %s\n", label, value);
        break;
    }
    fclose(file);
}
#endif

static void describe_computer(Text *report) {
#ifdef _WIN32
    MEMORYSTATUSEX memory = {0};
    HKEY key;
    memory.dwLength = sizeof(memory);
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", 0,
                      KEY_READ, &key) == ERROR_SUCCESS) {
        static const char *const names[] = {"ProductName", "DisplayVersion", "CurrentBuild"};
        text_printf(report, "System:");
        for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
            char value[128] = "";
            DWORD size = sizeof(value) - 1u;
            if (RegQueryValueExA(key, names[i], NULL, NULL, (BYTE *)value, &size) == ERROR_SUCCESS)
                text_printf(report, " %s", value);
        }
        text_printf(report, "\n");
        RegCloseKey(key);
    }
    if (getenv("PROCESSOR_IDENTIFIER"))
        text_printf(report, "Processor: %s\n", getenv("PROCESSOR_IDENTIFIER"));
    if (GlobalMemoryStatusEx(&memory))
        text_printf(report, "Memory: %llu MB\n",
                    (unsigned long long)(memory.ullTotalPhys / (1024u * 1024u)));
#else
    struct utsname kernel;
    describe_line(report, "System", "/etc/os-release", "PRETTY_NAME");
    if (uname(&kernel) == 0)   /* not nodename: that is the computer's own name */
        text_printf(report, "Kernel: %s %s %s\n", kernel.sysname, kernel.release, kernel.machine);
    describe_line(report, "Processor", "/proc/cpuinfo", "model name");
    describe_line(report, "Memory", "/proc/meminfo", "MemTotal");
    text_printf(report, "Desktop: %s, %s\n",
                getenv("XDG_CURRENT_DESKTOP") ? getenv("XDG_CURRENT_DESKTOP") : "unknown",
                getenv("XDG_SESSION_TYPE") ? getenv("XDG_SESSION_TYPE") : "unknown session");
#endif
}

static void describe_environment(Text *report) {
    static const char *const prefixes[] = {"SR_", "SDL_", "VK_", "PSP_ISO", "MESA_", "RADV_"};
#ifdef _WIN32
    char **variables = _environ;
#else
    char **variables = environ;
#endif
    text_printf(report, "\nEnvironment\n");
    for (; variables && *variables; variables++)
        for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++)
            if (strncmp(*variables, prefixes[i], strlen(prefixes[i])) == 0)
                text_printf(report, "  %s\n", *variables);
}

static void describe_saves(Text *report) {
    SrSaveStore store;
    SrSaveInfo *saves = (SrSaveInfo *)calloc(32, sizeof(*saves));
    int count = saves && sr_save_host_store(&store)
        ? sr_save_store_list(&store, SR_SAVE_GAME_ID, saves, 32) : 0;
    text_printf(report, "\nSaves (contents are not included)\n");
    if (!count) text_printf(report, "  none\n");
    for (int i = 0; i < count; i++) {
        char date[32];
        sr_save_host_date(saves[i].modified, date, sizeof(date));
        text_printf(report, "  %s  %s  %llu bytes, %d file(s)\n", saves[i].folder, date,
                    (unsigned long long)saves[i].bytes, saves[i].files);
    }
    free(saves);
}

/* ---- the whole ---------------------------------------------------------------------- */

static void utc_stamp(const char *format, char *out, size_t size) {
    time_t now = time(NULL);
    const struct tm *utc = gmtime(&now);
    if (!utc || !strftime(out, size, format, utc)) snprintf(out, size, "unknown");
}

int sr_diagnostics_write(
    const char *path, char *chosen, size_t chosen_size, char *error, size_t error_size) {
    char target[SR_PATH_MAX], partial[SR_PATH_MAX + 8], program[64], stamp[32], relative[160];
    char logs[SR_LOG_FILES][SR_PATH_MAX];
    const char *log_path;
    Text report = {0};
    SrZip *zip;
    int count, ok;

    sr_log_flush();
    sr_log_program_name(program, sizeof(program));
    if (path && path[0]) {
        snprintf(target, sizeof(target), "%s", path);
    } else {
        utc_stamp("%Y%m%dT%H%M%SZ", stamp, sizeof(stamp));
        snprintf(relative, sizeof(relative), "diagnostics/%s-diagnostics-%s.zip", program, stamp);
        if (!sr_data_path(relative, target, sizeof(target), error, error_size)) return 0;
    }
    if (chosen && chosen_size) snprintf(chosen, chosen_size, "%s", target);
    snprintf(partial, sizeof(partial), "%s.part", target);
    zip = sr_zip_open(partial);
    if (!zip) {
        snprintf(error, error_size, "The file cannot be created");
        return 0;
    }

    text_add(&report, "", 0);
    utc_stamp("%Y-%m-%d %H:%M:%S UTC", stamp, sizeof(stamp));
    text_printf(&report, "%s, version %s\n%s\n\n", SR_GAME_TITLE, SR_BUILD_VERSION, stamp);
    describe_computer(&report);
    describe_environment(&report);
    describe_saves(&report);

    log_path = sr_log_path();
    if (!log_path[0]) log_path = sr_log_default_path(program, 1);
    count = log_path ? sr_log_list(log_path, logs, SR_LOG_FILES) : 0;
    text_printf(&report, "\nLogs\n");
    for (int i = 0; i < count; i++) {
        int ended = strcmp(logs[i], sr_log_path()) == 0 ? 2 : sr_log_file_ended(logs[i]);
        if (ended < 0 || !add_file(zip, "logs/", logs[i])) continue;
        text_printf(&report, "  %s: %s\n", base_name(logs[i]),
                    ended == 2 ? "this run" : ended ? "ended normally" : "did not end normally");
    }
    add_setting(zip, "SR_GRAPHICS_CONFIG", "graphics.ini");
    add_setting(zip, "SR_INPUT_CONFIG", "input.ini");
    ok = !report.failed && add_text(zip, "report.txt", report.data, report.length);
    free(report.data);
    if (!sr_zip_close(zip) || !ok || !sr_file_replace(partial, target)) {
        sr_file_remove(partial);
        snprintf(error, error_size, "The file cannot be written");
        return 0;
    }
    fprintf(stderr, "diagnostics: wrote %s\n", target);
    return 1;
}

int sr_diagnostics_command(int argc, char **argv) {
    char chosen[SR_PATH_MAX], error[256] = "";
    if (argc > 1 || (argc == 1 && argv[0][0] == '-')) {
        fprintf(stderr, "usage: --diagnostics [file.zip]\n");
        return 2;
    }
    if (!sr_diagnostics_write(argc ? argv[0] : NULL, chosen, sizeof(chosen), error, sizeof(error))) {
        fprintf(stderr, "diagnostics: %s\n", error);
        return 1;
    }
    printf("%s\n", chosen);
    return 0;
}
