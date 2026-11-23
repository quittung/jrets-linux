/* The mod's log: TrainSimMovieMF_mod.log next to the DLL. One file, sessions
 * appended, the last few kept. Quiet by default; a file named
 * TrainSimMovieMF_mod.verbose next to the DLL (or JREAST_MOD_VERBOSE=1) turns
 * on the detail lines. */
#ifndef MOD_LOG_H
#define MOD_LOG_H
#include <windows.h>

/* Call once from DllMain(DLL_PROCESS_ATTACH). Opens nothing yet. */
void mod_log_init(HMODULE self);
int mod_log_verbose(void);

/* Always written. */
void mod_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* Written in verbose mode only. */
void mod_log_detail(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* A provisional last line, for figures that keep changing: in quiet mode the
 * next status or closing line replaces it, so the file holds the latest one
 * even if the game is killed. In verbose mode every one is kept. */
void mod_log_status(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* Like mod_log, but replaces a pending status line. */
void mod_log_close(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* Seconds since the game process started. */
double mod_log_uptime(void);

#endif
