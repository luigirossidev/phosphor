#pragma once

// Wake word (settings: wake=on): a microWakeWord model (WakeModel.h, TensorFlow Lite Micro) listens to MIC1 on any page
// and starts the assistant. It borrows the mic's I2S1 like the other users (Mic_Start), so it steps aside for anything
// that needs the speaker or the mics: the radio, beeps, the assistant's page, the duplex. Those callers (Radio, Mic,
// Assistant, Diag) call Wake_Release() first; it returns once the mic is free and keeps the wake word off for a moment
// after, and the radio being on keeps it off all along.

#include <Arduino.h>

void Wake_Begin();
// Stops listening (waits until the mic is given back) and stays off for at least the next 2 s. Any task but the
// wake word's own.
void Wake_Release();
// The UI loop: the assistant's page is shown (it owns the mic there), and the wake word was heard since the last call.
void Wake_SetBusy(bool busy);
bool Wake_TakeHit();
bool Wake_Listening();
bool Wake_Toggle();  // the BOOT key: wake word on <-> off, saved in the settings; returns the new state
bool Wake_Chiming();  // the chime after a hit is playing (the assistant waits for it before opening the mic)
// For HTTP /cmd wake: "" = state; "sim" = act as if heard; "log1"/"log0" = probabilities on the serial port;
// "chime" = play the chime (when not listening); "gain<1..8>" = mic gain; "cut<50..99>" = detection threshold in percent (until restart).
String Wake_Command(const String &arg);
