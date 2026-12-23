#pragma once
#include <stdint.h>

// Makes sure this process ends. A stuck shutdown, a crash or a forgotten
// unattended test copy must never stay running with nothing on screen.
//
// One thread, made at startup, waits for a time limit and then ends the
// process. It never takes a lock another thread could hold (heap, loader, C
// runtime), so it still works when the rest of the program is stuck.

// Starts the thread and the crash handler. Call once, first thing.
void ProcessGuardStart();

// Where to note a forced end or a crash (the events log)
void ProcessGuardSetLog(const char * Path);

// The window asked to close by ProcessGuardCloseWithin
void ProcessGuardSetMainWindow(void * Window);

// Ends the process after this many seconds unless it has exited by itself.
// An earlier limit already set stays. Reason must be a string literal.
void ProcessGuardEndWithin(uint32_t Seconds, const char * Reason);

// Closes the main window after this many seconds, as a player would; if the
// process still runs 30 seconds later, it is ended.
void ProcessGuardCloseWithin(uint32_t Seconds, const char * Reason);

#ifdef _WIN32
// Notes a crash (EXCEPTION_POINTERS) in the log and ends the process. For
// the __except filter of a thread whose crashes would otherwise be swallowed.
long ProcessGuardCrash(void * ExceptionPointers);
#endif

// Ends the process now, skipping what Windows runs in every DLL at exit
// (which can get stuck). Everything must be saved already.
void ProcessGuardExit(uint32_t ExitCode);
