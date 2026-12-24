// TCA8418 keyboard via evdev (kernel resolves base/sym/fn layers)
#pragma once
#include <stdint.h>
struct KeyEv { int code; int value; long long tMs; };
bool keysOpen(const char* devPath);
bool keysRead(KeyEv& ev);   // returns false if queue empty
const char* keysDevName();