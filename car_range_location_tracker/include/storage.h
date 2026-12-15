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

// Owner settings changed by cmd messages (E7, E8)
struct OwnerSettings {
    bool armed;          // theft alerts on (E7)
    float lowRangeMi;    // low range threshold, miles (E8)
};

// Saves the owner settings so they last through a restart. False if not saved.
bool ownerSave(const OwnerSettings& settings);

// Reads the saved owner settings. False if none were ever saved.
bool ownerLoad(OwnerSettings& settings);
