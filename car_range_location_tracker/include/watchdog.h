// watchdog.h: task watchdog, modem watchdog and reset reason recording.

#pragma once

// Starts the task watchdog (E14). Call first in setup(). False if it failed (logged).
bool watchdogBegin();

// Watches the calling task, which must then feed it. False if it failed (logged).
bool watchdogWatchThisTask();

// Feeds the watchdog. Call once per loop pass.
void watchdogFeed();

// Stops watching the calling task during long modem calls. Call watchdogResume() after.
void watchdogPause();

// Watches the calling task again
void watchdogResume();

// Logs the last restart if it was a fault (E14). Call after errorLogBegin().
void watchdogRecordResetReason();
