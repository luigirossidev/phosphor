#pragma once

// Short sound clips from the asset pack (tools/sfx.py: mono 8 kHz IMA ADPCM, "SFX1"), played through the speaker in a
// task of their own so the page keeps drawing. Clips are optional: a game asks Sfx_Has() and plays its beeps otherwise.

#include <Arduino.h>

bool Sfx_Has(const char *name);          // the clip is in the asset pack
uint32_t Sfx_Ms(const char *name);       // its length, 0 when missing
bool Sfx_Play(const char *name);         // false when missing or one is already playing
bool Sfx_Playing();
void Sfx_Stop();                         // cut it short and wait until the speaker is free again
