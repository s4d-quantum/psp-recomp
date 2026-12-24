/* Log file.
 *
 * stderr is redirected into a pipe; a thread copies what arrives to the log file and to the
 * original console, so a crash report has the same text the console showed. stdout is left
 * alone because tools parse it.
 */

#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "log_file.h"
#include "platform.h"
#include "settings_path.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

/* Where a run is split, so that a message repeated forever cannot fill the disk: the start of the
 * run and the newest part always stay. */
#define LOG_PART_BYTES (8u * 1024u * 1024u)
#define LOG_END "log: the game ended"

static char s_path[SR_PATH_MAX];
static size_t s_written;
static int s_parts;

/* <stem>.<label>.log beside path; label NULL gives path itself. */
static int sibling_path(const char *path, const char *label, char *out, size_t out_size) {
    const char *dot = strrchr(path, '.');
    const char *slash = strrchr(path, '/');
    const char *back = strrchr(path, '\\');
    int length, stem;
    if (back && (!slash || back > slash)) slash = back;
    stem = dot && (!slash || dot > slash) ? (int)(dot - path) : (int)strlen(path);
    length = label ? snprintf(out, out_size, "%.*s.%s.log", stem, path, label)
                   : snprintf(out, out_size, "%s", path);
    return length > 0 && (size_t)length < out_size;
}

/* The runs before this one, newest first: previous, previous-2 and so on. */
static void previous_label(int run, char *label, size_t size) {
    if (run == 1) snprintf(label, size, "previous");
    else snprintf(label, size, "previous-%d", run);
}

static void keep_previous(const char *path) {
    static const char *const parts[] = {"start", "middle"};
    char from[SR_PATH_MAX], to[SR_PATH_MAX], label[32];
    for (int run = SR_LOG_RUNS - 1; run > 0; run--) {
        previous_label(run, label, sizeof(label));
        if (!sibling_path(path, label, to, sizeof(to))) return;
        if (run > 1) previous_label(run - 1, label, sizeof(label));
        if (!sibling_path(path, run > 1 ? label : NULL, from, sizeof(from))) return;
        sr_file_replace(from, to);
    }
    for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++)
        if (sibling_path(path, parts[i], to, sizeof(to))) sr_file_remove(to);
}

void sr_log_program_name(char *name, size_t size) {
    char path[SR_PATH_MAX];
    const char *base = path, *slash, *back;
    char *dot;
    snprintf(name, size, "game");
    if (!sr_executable_path(path, sizeof(path))) return;
    slash = strrchr(path, '/');
    back = strrchr(path, '\\');
    if (slash) base = slash + 1;
    if (back && back + 1 > base) base = back + 1;
    snprintf(name, size, "%s", base);
    dot = strrchr(name, '.');
    if (dot && dot != name) *dot = 0;
}

const char *sr_log_path(void) {
    return s_path;
}

int sr_log_file_ended(const char *path) {
    char tail[512];
    FILE *file = fopen(path, "rb");
    size_t count;
    if (!file) return -1;
    if (fseek(file, -(long)(sizeof(tail) - 1u), SEEK_END) != 0) rewind(file);
    count = fread(tail, 1, sizeof(tail) - 1u, file);
    fclose(file);
    tail[count] = 0;
    for (size_t i = 0; i < count; i++)
        if (!tail[i]) tail[i] = ' ';
    return strstr(tail, LOG_END) != NULL;
}

int sr_log_list(const char *path, char (*paths)[SR_PATH_MAX], int max) {
    static const char *const parts[] = {"start", "middle"};
    char label[32];
    int count = 0;
    for (int i = 0; i < 2 && count < max; i++)
        if (sibling_path(path, parts[i], paths[count], SR_PATH_MAX)) count++;
    if (count < max && sibling_path(path, NULL, paths[count], SR_PATH_MAX)) count++;
    for (int run = 1; run < SR_LOG_RUNS && count < max; run++) {
        previous_label(run, label, sizeof(label));
        if (sibling_path(path, label, paths[count], SR_PATH_MAX)) count++;
    }
    return count;
}

const char *sr_log_default_path(const char *name, int player_run) {
    static char path[SR_PATH_MAX];
    const char *setting = getenv("SR_LOG");
    const char *file = getenv("SR_LOG_FILE");
    char relative[128];
    char error[256];
    if (setting && strcmp(setting, "0") == 0) return NULL;
    if (file && file[0]) return file;
    if (!sr_data_dir() && !player_run) return NULL;
    snprintf(relative, sizeof(relative), "logs/%s.log", name ? name : "game");
    return sr_data_path(relative, path, sizeof(path), error, sizeof(error)) ? path : NULL;
}

static void log_header(const char *path, const char *command_line) {
    char previous[SR_PATH_MAX];
    time_t now = time(NULL);
    char stamp[64];
    strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", localtime(&now));
    fprintf(stderr, "log: %s, %s\n", stamp, path);
    if (command_line) fprintf(stderr, "log: command line: %s\n", command_line);
    if (sibling_path(path, "previous", previous, sizeof(previous)) &&
        sr_log_file_ended(previous) == 0)
        fprintf(stderr, "log: the run before did not end normally, see %s\n", previous);
}

void sr_log_exit(int code) {
    if (code) {
        fprintf(stderr, "log: stopped by an error (exit code %d)\n", code);
        sr_log_flush();
    } else {
        sr_log_end();
    }
    _Exit(code);
}

/* The next part of this run's log takes the path over; the caller has closed the file. */
static void keep_part(void) {
    char part[SR_PATH_MAX];
    if (sibling_path(s_path, s_parts++ ? "middle" : "start", part, sizeof(part)))
        sr_file_replace(s_path, part);
    s_written = 0;
}

#ifdef _WIN32

static HANDLE s_file = INVALID_HANDLE_VALUE;
static HANDLE s_console = INVALID_HANDLE_VALUE;
static HANDLE s_read = NULL;
static volatile LONG s_busy;

static HANDLE create_log(const char *path) {
    return CreateFileA(
        path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
}

static void log_write(const char *buffer, DWORD count) {
    DWORD written;
    if (s_written >= LOG_PART_BYTES) {
        CloseHandle(s_file);
        keep_part();
        s_file = create_log(s_path);
    }
    WriteFile(s_file, buffer, count, &written, NULL);
    s_written += count;
}

/* The pump peeks before it reads, so it is never blocked inside ReadFile: Windows serializes
 * synchronous I/O on a handle, and a blocked read would also block sr_log_flush's
 * PeekNamedPipe until more output arrived, hanging the process at exit. */
static DWORD WINAPI log_pump(LPVOID unused) {
    char buffer[4096];
    (void)unused;
    for (;;) {
        DWORD available = 0, count = 0, written;
        if (!PeekNamedPipe(s_read, NULL, 0, NULL, &available, NULL)) break;
        if (!available) {
            Sleep(5);
            continue;
        }
        if (available > sizeof(buffer)) available = sizeof(buffer);
        InterlockedExchange(&s_busy, 1);   /* before the read empties the pipe */
        if (!ReadFile(s_read, buffer, available, &count, NULL) || !count) {
            InterlockedExchange(&s_busy, 0);
            break;
        }
        log_write(buffer, count);
        if (s_console != INVALID_HANDLE_VALUE)
            WriteFile(s_console, buffer, count, &written, NULL);
        InterlockedExchange(&s_busy, 0);
    }
    return 0;
}

int sr_log_start(const char *path) {
    HANDLE write_end = NULL;
    HANDLE thread;
    HANDLE console;
    int descriptor;
    char error[256];

    if (!path || !path[0] || s_file != INVALID_HANDLE_VALUE) return 0;
    snprintf(s_path, sizeof(s_path), "%s", path);
    s_written = 0;
    s_parts = 0;
    if (!sr_make_parent_directories(path, error, sizeof(error)))
        fprintf(stderr, "log: %s\n", error);
    keep_previous(path);
    s_file = create_log(path);
    if (s_file == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "log: cannot create %s (error %lu)\n",
                path, (unsigned long)GetLastError());
        return 0;
    }

    fflush(stderr);
    console = (HANDLE)_get_osfhandle(_fileno(stderr));
    if (console != INVALID_HANDLE_VALUE && console != NULL &&
        !DuplicateHandle(GetCurrentProcess(), console, GetCurrentProcess(),
                         &s_console, 0, FALSE, DUPLICATE_SAME_ACCESS))
        s_console = INVALID_HANDLE_VALUE;

    if (!CreatePipe(&s_read, &write_end, NULL, 0)) goto failed;
    descriptor = _open_osfhandle((intptr_t)write_end, _O_WRONLY | _O_TEXT);
    if (descriptor < 0) goto failed;
    write_end = NULL;   /* owned by descriptor now */
    if (_dup2(descriptor, _fileno(stderr)) != 0) {
        _close(descriptor);
        goto failed;
    }
    _close(descriptor);
    setvbuf(stderr, NULL, _IONBF, 0);
    SetStdHandle(STD_ERROR_HANDLE, (HANDLE)_get_osfhandle(_fileno(stderr)));

    thread = CreateThread(NULL, 0, log_pump, NULL, 0, NULL);
    if (!thread) {
        fprintf(stderr, "log: cannot start the log thread\n");
        return 0;
    }
    CloseHandle(thread);
    atexit(sr_log_end);
    log_header(path, GetCommandLineA());
    return 1;

failed:
    fprintf(stderr, "log: cannot redirect stderr to %s (error %lu)\n",
            path, (unsigned long)GetLastError());
    if (write_end) CloseHandle(write_end);
    if (s_read) CloseHandle(s_read);
    s_read = NULL;
    CloseHandle(s_file);
    s_file = INVALID_HANDLE_VALUE;
    return 0;
}

void sr_log_drain(void) {
    if (s_file == INVALID_HANDLE_VALUE) return;
    for (int waited = 0; waited < 1000; waited += 5) {
        DWORD pending = 0;
        if (!PeekNamedPipe(s_read, NULL, 0, NULL, &pending, NULL)) break;
        if (!pending && !InterlockedCompareExchange(&s_busy, 0, 0)) break;
        Sleep(5);
    }
    FlushFileBuffers(s_file);
}

void sr_log_flush(void) {
    fflush(stderr);
    sr_log_drain();
}

#else

static int s_file = -1;
static int s_console = -1;
static int s_read = -1;
static volatile int s_busy;

static void write_all(int descriptor, const char *buffer, size_t count) {
    while (count) {
        ssize_t written = write(descriptor, buffer, count);
        if (written < 0) {
            if (errno == EINTR) continue;
            return;
        }
        buffer += written;
        count -= (size_t)written;
    }
}

static int create_log(const char *path) {
    return open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
}

static void log_write(const char *buffer, size_t count) {
    if (s_written >= LOG_PART_BYTES) {
        close(s_file);
        keep_part();
        s_file = create_log(s_path);
    }
    if (s_file >= 0) write_all(s_file, buffer, count);
    s_written += count;
}

static void *log_pump(void *unused) {
    char buffer[4096];
    (void)unused;
    for (;;) {
        struct pollfd ready = {s_read, POLLIN, 0};
        ssize_t count;
        if (poll(&ready, 1, -1) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        __atomic_store_n(&s_busy, 1, __ATOMIC_SEQ_CST);   /* before the read empties the pipe */
        count = read(s_read, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR) {
            __atomic_store_n(&s_busy, 0, __ATOMIC_SEQ_CST);
            continue;
        }
        if (count <= 0) {
            __atomic_store_n(&s_busy, 0, __ATOMIC_SEQ_CST);
            break;
        }
        log_write(buffer, (size_t)count);
        if (s_console >= 0) write_all(s_console, buffer, (size_t)count);
        __atomic_store_n(&s_busy, 0, __ATOMIC_SEQ_CST);
    }
    return NULL;
}

int sr_log_start(const char *path) {
    int pipe_ends[2] = {-1, -1};
    pthread_t thread;
    char error[256];

    if (!path || !path[0] || s_file >= 0) return 0;
    snprintf(s_path, sizeof(s_path), "%s", path);
    s_written = 0;
    s_parts = 0;
    if (!sr_make_parent_directories(path, error, sizeof(error)))
        fprintf(stderr, "log: %s\n", error);
    keep_previous(path);
    s_file = create_log(path);
    if (s_file < 0) {
        fprintf(stderr, "log: cannot create %s: %s\n", path, strerror(errno));
        return 0;
    }

    fflush(stderr);
    s_console = dup(STDERR_FILENO);
    if (pipe(pipe_ends) != 0) goto failed;
    if (dup2(pipe_ends[1], STDERR_FILENO) < 0) goto failed;
    close(pipe_ends[1]);
    pipe_ends[1] = -1;
    s_read = pipe_ends[0];
    setvbuf(stderr, NULL, _IONBF, 0);

    if (pthread_create(&thread, NULL, log_pump, NULL) != 0) {
        fprintf(stderr, "log: cannot start the log thread\n");
        return 0;
    }
    pthread_detach(thread);
    atexit(sr_log_end);
    log_header(path, NULL);
    return 1;

failed:
    fprintf(stderr, "log: cannot redirect stderr to %s: %s\n", path, strerror(errno));
    if (pipe_ends[0] >= 0) close(pipe_ends[0]);
    if (pipe_ends[1] >= 0) close(pipe_ends[1]);
    if (s_console >= 0) close(s_console);
    s_console = -1;
    close(s_file);
    s_file = -1;
    return 0;
}

void sr_log_flush(void) {
    fflush(stderr);
    sr_log_drain();
}

void sr_log_drain(void) {
    if (s_file < 0) return;
    for (int waited = 0; waited < 1000; waited += 5) {
        int pending = 0;
        if (ioctl(s_read, FIONREAD, &pending) != 0) break;
        if (!pending && !__atomic_load_n(&s_busy, __ATOMIC_SEQ_CST)) break;
        sr_sleep_ms(5);
    }
    fsync(s_file);
}

#endif

void sr_log_end(void) {
    static int ended;
    if (s_path[0] && !ended) fprintf(stderr, LOG_END "\n");
    ended = 1;
    sr_log_flush();
}
