/* One zip file for a bug report: the logs, the settings and a description of this computer.
 *
 * It never holds game data: no saves, screenshots, textures or disc contents, only the names, sizes
 * and dates of the save folders. The home folder and the user name are taken out of every text. */
#ifndef PSP_RECOMP_DIAGNOSTICS_H
#define PSP_RECOMP_DIAGNOSTICS_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Writes the file and returns 1. path NULL or "" chooses
 * <data folder>/diagnostics/<program>-diagnostics-<UTC time>.zip; chosen gets the path used. */
int sr_diagnostics_write(
    const char *path, char *chosen, size_t chosen_size, char *error, size_t error_size);

/* --diagnostics [file]; returns the exit code. */
int sr_diagnostics_command(int argc, char **argv);

/* text with home replaced by "~" and user by "<user>" where it stands alone; free() it. */
char *sr_diagnostics_redact(const char *text, size_t length, const char *home, const char *user);

/* A zip file being written. */
typedef struct SrZip SrZip;
SrZip *sr_zip_open(const char *path);
int sr_zip_add(SrZip *zip, const char *name, const void *data, size_t size);
/* Writes the directory of the zip and closes it. Returns 0 if anything went wrong. */
int sr_zip_close(SrZip *zip);

#ifdef __cplusplus
}
#endif

#endif
