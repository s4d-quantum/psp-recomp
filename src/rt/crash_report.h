/* What the log says when the program itself crashes. */
#ifndef PSP_RECOMP_CRASH_REPORT_H
#define PSP_RECOMP_CRASH_REPORT_H

/* Catches fatal signals (Linux) or exceptions (Windows) once, writes where it happened to stderr
 * and the log, and lets the system finish the crash. */
void sr_crash_report_install(void);

#endif
