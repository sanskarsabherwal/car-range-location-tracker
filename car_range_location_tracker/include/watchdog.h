// watchdog.h: task watchdog, modem watchdog and reset reason recording.

#pragma once

// Sets the task watchdog to WATCHDOG_TIMEOUT_S, with a restart when it runs out (E14).
// Call once in setup(), before any task is added.
// Returns false (and logs why) if the watchdog could not be set.
bool watchdogBegin();

// Makes the watchdog watch the task that calls this. That task must then call watchdogFeed()
// at least every WATCHDOG_TIMEOUT_S, or the board restarts.
// Returns false (and logs why) on failure.
bool watchdogWatchThisTask();

// Tells the watchdog the calling task is still running. Call once per pass of its loop.
void watchdogFeed();

// Stops watching the calling task, for calls that are allowed to take longer than
// WATCHDOG_TIMEOUT_S (joining the network can take minutes). Call watchdogResume() after.
void watchdogPause();

// Watches the calling task again after watchdogPause().
void watchdogResume();

// Prints why the board last restarted, and saves it to the error log if it was a fault
// (crash, watchdog, brownout) (E14, E15). Call once in setup(), after errorLogBegin().
void watchdogRecordResetReason();
