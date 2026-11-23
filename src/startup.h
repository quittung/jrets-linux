/* Fixes for two startup problems of the game under Wine that have nothing to
 * do with video, applied from inside the game process. */
#ifndef STARTUP_H
#define STARTUP_H
#include <windows.h>

/* Install the hooks. Safe to call from DllMain(DLL_PROCESS_ATTACH). */
void startup_install(HMODULE self);
/* Counters for the log. */
void startup_stats(int *kept_loaded, int *frees_skipped, int *windows_fixed, int *hooks);

void startup_loading_stats(int *ticks, int *draws, int *expected);

/* DLLs released because the game asked for a different file of the same name,
 * and DLLs released after 30 s without use. */
void startup_release_stats(int *early, int *idle);
/* The most DLLs kept at one time, and the most address space they took. */
void startup_kept_peak(int *dlls, double *megabytes);
/* Write the line saying which optional parts are on (once per session). */
void startup_report(void);
/* How often the game asked for a DLL by bare file name. */
int startup_bare_requests(void);

#endif
