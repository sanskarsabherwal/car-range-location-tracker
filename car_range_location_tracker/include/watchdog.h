// watchdog.h: task watchdog and recording why the board last restarted (E14).

#pragma once

// Starts the task watchdog. Call first in setup(). False if it failed (logged).
bool watchdogBegin();

// Watches the calling task, which must then feed it. False if it failed (logged).
bool watchdogWatchThisTask();

// Feeds the watchdog. Call once per loop pass.
void watchdogFeed();

// Stops watching the calling task during long modem calls. Call watchdogResume() after.
void watchdogPause();

// Watches the calling task again
void watchdogResume();

// Logs the last restart if it was a fault. Call after errorLogBegin().
void watchdogRecordResetReason();
