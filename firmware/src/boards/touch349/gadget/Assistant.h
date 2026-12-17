#pragma once

// Voice assistant over the xiaozhi protocol (xiaozhi.me by default, or an open-source server set in the settings):
// the OTA address hands out the WebSocket and its token, or a 6-digit code that links the device to an account first.
// Half duplex: the mic records 16 kHz Opus frames to the server, then the speaker plays the answer (Opus, decoded at
// 48 kHz) and the page shows what was heard and what is said. press= picks how a turn starts (hold the page, or a
// tap); talk= what follows: single = one question (with hold, letting go sends; with a tap the server hears the
// pause), chat = the mic opens again after every answer until a tap, a goodbye or 20 s of silence ends it.
// Everything slow runs in the assistant's own task; these calls only set flags and read the state.

#include <Arduino.h>

enum class AssistState : uint8_t {
  Off,         // not started yet (no page visit since boot)
  Checking,    // asking the OTA address for the connection
  Activate,    // waiting for the code to be entered at the server
  Ready,       // hold to talk
  Listening,   // finger down: recording
  Thinking,    // finger up: waiting for the answer
  Speaking,    // playing the answer
  Error,       // see Assistant_Error(); a tap retries
};

void Assistant_Begin();  // main thread, once: the device's client id
// The page is shown / left: the first visit starts the work; leaving stops the mic and the voice.
void Assistant_Enter();
void Assistant_Leave();
// Push to talk (long press on the page, then release) and a tap (stops the answer, or retries after an error).
void Assistant_PressStart();
void Assistant_PressEnd();
void Assistant_Tap();
void Assistant_Wake();  // the wake word: start listening as a tap does, once the page is up and connected

AssistState Assistant_State();
uint32_t Assistant_StateMs();  // millis() when the state began
float Assistant_Level();       // 0..1, loudness of the mic while listening, of the voice while speaking
bool Assistant_Connecting();   // listening, but the server has not answered yet
bool Assistant_Chat();            // talk=chat and the conversation is open (the mic opens again after every answer)
void Assistant_SetClean(bool on);  // noise suppression and the voice detector on the mic (on by default)
void Assistant_SetAec(bool on);  // the echo canceller on the duplex (on by default)
void Assistant_SetBargeIn(bool on);  // a voice over the answer stops it and is heard (on by default; needs the canceller)
void Assistant_SetBargeDebug(bool on);  // one serial line per 32 ms of the answer: levels the barge-in judges
void Assistant_SetDuplex(bool on);  // speaker and mics at once on I2S0 (on by default); off: they take turns
String Assistant_Heard();      // what the server understood (stt)
String Assistant_Said();       // the sentence being spoken
uint32_t Assistant_TextMs();   // millis() when the heard or said text last changed
String Assistant_Code();       // the activation code
String Assistant_Error();
String Assistant_Json();       // state for HTTP /cmd assistant

// Device commands asked by the server (MCP tools): the UI loop takes them, runs Gadget_Command and hands the answer
// back, so they run on the UI thread like the HTTP /cmd ones.
bool Assistant_TakeCommand(String &name, String &arg);
void Assistant_CommandDone(const String &result);
