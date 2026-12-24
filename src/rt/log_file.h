/* Log file: a copy of everything the runtime prints to stderr (src/rt/log_file.c). */
#ifndef PSP_RECOMP_LOG_FILE_H
#define PSP_RECOMP_LOG_FILE_H

#include "platform.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* How many runs have a log: the present one and those before it. */
#define SR_LOG_RUNS 5
/* The most files sr_log_list can name. */
#define SR_LOG_FILES (SR_LOG_RUNS + 2)

/* Starts copying stderr to path while still showing it on the console. The logs of the runs
 * before are kept as <name>.previous.log, <name>.previous-2.log and so on. A run that prints
 * more than 8 MB is split: <name>.start.log, <name>.middle.log and the newest part in path.
 * Returns 1 on success. */
int sr_log_start(const char *path);

/* The program's file name without folder and extension; names the log. */
void sr_log_program_name(char *name, size_t size);

/* The file chosen by sr_log_start, or "". */
const char *sr_log_path(void);

/* Every file that sr_log_start(path) would write or keep, whether it exists or not. */
int sr_log_list(const char *path, char (*paths)[SR_PATH_MAX], int max);

/* 1: that run ended in an orderly way, 0: it crashed or was killed, -1: no such file. */
int sr_log_file_ended(const char *path);

/* The log path from SR_LOG_FILE or the data folder (<data>/logs/<name>.log). NULL when SR_LOG=0,
 * and when neither SR_DATA_DIR nor player_run (someone is playing, not a tool) asks for one. */
const char *sr_log_default_path(const char *name, int player_run);

/* Waits briefly until everything printed so far is in the log file. */
void sr_log_flush(void);
/* The same without touching stdio, for a signal handler. */
void sr_log_drain(void);
/* Notes that the run ended in an orderly way. Runs by itself at exit(). */
void sr_log_end(void);
/* _Exit with the last messages in the log. */
void sr_log_exit(int code);

#ifdef __cplusplus
}
#endif

#endif
