/* Log rotation, the split of long logs, and the bug report file. */
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#include "diagnostics.h"
#include "log_file.h"
#include "test_platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int s_failures;

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);        \
            s_failures++;                                                      \
        }                                                                      \
    } while (0)

static void write_text(const char *path, const char *text) {
    FILE *file = fopen(path, "wb");
    CHECK(file != NULL);
    if (!file) return;
    fputs(text, file);
    fclose(file);
}

static char *read_all(const char *path, size_t *size) {
    FILE *file = fopen(path, "rb");
    char *data;
    long length;
    *size = 0;
    if (!file) return NULL;
    fseek(file, 0, SEEK_END);
    length = ftell(file);
    rewind(file);
    data = (char *)malloc((size_t)length + 1u);
    if (data) {
        *size = fread(data, 1, (size_t)length, file);
        data[*size] = 0;
    }
    fclose(file);
    return data;
}

static int file_has(const char *path, const char *text) {
    size_t size;
    char *data = read_all(path, &size);
    int found = data && strstr(data, text) != NULL;
    free(data);
    return found;
}

static void test_redact(void) {
    static const struct { const char *text, *home, *user, *expected; } cases[] = {
        {"open /home/ann/game/a.iso", "/home/ann", "ann", "open ~/game/a.iso"},
        {"/home/ann", "/home/ann/", "ann", "~"},
        {"/home/anna/x", "/home/ann", "ann", "/home/anna/x"},
        {"/run/media/ann/disc, annex, ann", "/home/ann", "ann",
         "/run/media/<user>/disc, annex, <user>"},
        {"nothing", NULL, NULL, "nothing"},
        {"", "/home/ann", "ann", ""},
        {"root / path", "/", "", "root / path"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char *out = sr_diagnostics_redact(
            cases[i].text, strlen(cases[i].text), cases[i].home, cases[i].user);
        CHECK(out && !strcmp(out, cases[i].expected));
        free(out);
    }
}

static void test_zip(const char *folder) {
    char path[SR_PATH_MAX + 32];
    char big[4000];
    size_t size;
    snprintf(path, sizeof(path), "%s/test.zip", folder);
    memset(big, 'x', sizeof(big));
    SrZip *zip = sr_zip_open(path);
    CHECK(zip != NULL);
    CHECK(sr_zip_add(zip, "big.txt", big, sizeof(big)));
    CHECK(sr_zip_add(zip, "tiny.txt", "a", 1));
    CHECK(sr_zip_add(zip, "empty.txt", "", 0));
    CHECK(sr_zip_close(zip));
    char *data = read_all(path, &size);
    CHECK(data && size > 22 && size < 600);   /* the big one is packed */
    if (data && size > 22) {
        const unsigned char *end = (const unsigned char *)data + size - 22;
        CHECK(!memcmp(data, "PK\3\4", 4) && !memcmp(end, "PK\5\6", 4) && end[10] == 3);
        /* CRC-32 of "a" */
        CHECK(!memcmp(data + 30 + 7 + (data[18] & 0xff) + 14, "\x43\xbe\xb7\xe8", 4));
    }
    free(data);
    remove(path);
}

static void test_log(const char *folder, const char *path) {
    char files[SR_LOG_FILES][SR_PATH_MAX];
    char chosen[SR_PATH_MAX], error[256] = "", line[SR_PATH_MAX + 32];
    size_t size;
    int count = sr_log_list(path, files, SR_LOG_FILES);
    CHECK(count == SR_LOG_FILES);   /* start, middle, this, previous, previous-2 ... */
    write_text(files[2], "run one\nlog: the game ended\n");
    for (int run = 3; run < SR_LOG_FILES; run++) {
        snprintf(line, sizeof(line), "older run %d\n", run);
        write_text(files[run], line);
    }
    write_text(files[0], "stale part");
    CHECK(sr_log_file_ended(files[2]) == 1);
    CHECK(sr_log_file_ended(files[3]) == 0);
    CHECK(sr_log_file_ended(files[0]) == 0);

    CHECK(sr_log_start(path));
    CHECK(!strcmp(sr_log_path(), path));
    CHECK(sr_log_file_ended(files[0]) == -1);
    CHECK(file_has(files[3], "run one"));
    CHECK(file_has(files[4], "older run 3"));
    CHECK(file_has(files[SR_LOG_FILES - 1], "older run 5"));

    /* 20 MB of messages: the start, the newest whole part and the rest stay. */
    memset(line, 'm', sizeof(line));
    line[1022] = '\n';
    line[1023] = 0;
    for (int i = 0; i < 20 * 1024; i++) {
        if (i % 1024 == 0) fprintf(stderr, "megabyte %d\n", i / 1024);
        fputs(line, stderr);
    }
    sr_log_flush();
    CHECK(file_has(files[0], "megabyte 0\n"));
    CHECK(file_has(files[1], "megabyte 12\n"));
    CHECK(file_has(files[2], "megabyte 19\n"));
    CHECK(!file_has(files[2], "megabyte 12\n"));

    CHECK(sr_diagnostics_write(NULL, chosen, sizeof(chosen), error, sizeof(error)));
    CHECK(strstr(chosen, folder) != NULL);
    char *zip = read_all(chosen, &size);
    CHECK(zip && size > 200 && size < 2u * 1024u * 1024u);
    free(zip);
    remove(chosen);
    snprintf(line, sizeof(line), "%s/diagnostics", folder);
    CHECK(sr_test_rmdir(line));

    sr_log_end();
    sr_log_end();
    CHECK(sr_log_file_ended(path) == 1);
    for (int i = 0; i < SR_LOG_FILES; i++) remove(files[i]);
}

int main(void) {
    char folder[SR_PATH_MAX], logs[SR_PATH_MAX + 32], path[SR_PATH_MAX + 64], saves[SR_PATH_MAX + 32];
    char root[SR_PATH_MAX - 48]; /* leaves room for the name */
    CHECK(sr_test_temp_directory(root, sizeof(root)));
    snprintf(folder, sizeof(folder), "%s/sr-diagnostics-test-%lu", root, sr_test_process_id());
    CHECK(sr_test_mkdir(folder));
    sr_test_set_env("SR_DATA_DIR", folder);
    sr_test_set_env("SR_MEMSTICK", folder);
    test_redact();
    test_zip(folder);
    snprintf(logs, sizeof(logs), "%s/logs", folder);
    snprintf(path, sizeof(path), "%s/test.log", logs);
    CHECK(sr_test_mkdir(logs));
    test_log(folder, path);
    CHECK(sr_test_rmdir(logs));
    snprintf(saves, sizeof(saves), "%s/PSP/SAVEDATA", folder);
    sr_test_rmdir(saves);
    snprintf(saves, sizeof(saves), "%s/PSP", folder);
    sr_test_rmdir(saves);
    CHECK(sr_test_rmdir(folder));
    if (s_failures) return 1;
    printf("diagnostics tests passed\n");
    return 0;
}
