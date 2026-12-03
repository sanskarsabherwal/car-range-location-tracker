// storage.h: stores unsent messages in a LittleFS flash queue and uploads them oldest first.

#pragma once

#include <Arduino.h>

// Mounts flash and finds messages left from before a restart. Returns false if flash failed.
bool storageBegin();

// Saves one message (no newlines in it) at the end of the queue. Returns false if not saved.
bool queueAdd(const String& message);

// Copies the oldest unsent message into `message`. Returns false if there is none.
bool queuePeek(String& message);

// Removes the message that queuePeek() returned. Call only after it was sent.
void queueMarkSent();

// Returns how many messages are waiting.
size_t queueCount();
