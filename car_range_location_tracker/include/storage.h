// storage.h: stores unsent messages in a LittleFS flash queue and uploads them oldest first.

#pragma once

#include <Arduino.h>
#include "messages.h"

// Mounts flash and finds messages left from before a restart. False if flash failed.
bool storageBegin();

// Adds a message (no newlines) to the end of the queue. False if not saved.
bool queueAdd(const String& message);

// Copies the oldest unsent message. False if none.
bool queuePeek(String& message);

// Removes the message queuePeek() returned, once it was sent
void queueMarkSent();

// Number of messages waiting
size_t queueCount();

// Saves the latest cfg so range uses it after a restart (E5). False if not saved.
bool cfgSave(const CfgData& cfg);

// Reads the saved cfg. False if none was ever saved.
bool cfgLoad(CfgData& cfg);
