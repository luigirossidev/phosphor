#pragma once

// Updates from the FreeClock portal, like the other FreeClocks: GET /api/fw/ver?device=fcWave answers with the number of
// the newest published release, GET /api/fw/dl?device=fcWave with its file. The board looks once a day and only tells;
// installing starts on the board (Settings > About) or from the app (POST /cmd name=update arg=install).
//
// The file holds the app and the asset pack (tools/pack_ota.py, build/fcwave-ota.bin). The app goes to the spare slot and
// is made bootable only after the pack is written and checked too, so a failure leaves the running version in place. The
// pack is left alone when the board already has the same one.
//
// Little endian: "FCWO", u16 format (1), u16 0, u32 release, u32 app bytes, u32 pack bytes, char device[16],
// sha256 of the app, digest of the pack (assets::digest), then the app and the pack.

#include <Arduino.h>

// The release number on the portal this firmware is published as: one more for every release (the portal's numbers are
// shared by all the FreeClocks). The board installs only higher ones.
#ifndef FW_CODE
#define FW_CODE 17
#endif
#define OTA_DEVICE "fcWave"

enum class OtaState : uint8_t { Idle, Checking, Installing, Failed };

// The UI loop, every round. busy = now is a bad moment for the daily look (radio, assistant); alarm_soon = nor to install.
void Ota_Tick(bool busy, bool alarm_soon);
void Ota_Check();
void Ota_Install();     // looks for the newest release first; restarts the board when done
OtaState Ota_State();
bool Ota_Installing();  // the pages must not run: the asset pack is being replaced
int Ota_Latest();       // newest release on the portal, 0 = none or not known yet
bool Ota_Available();
int Ota_Percent();
uint32_t Ota_CheckedMs();   // millis() of the last answer or failure, 0 = none yet
const char *Ota_Error();    // "" or why the last try failed: net, battery, alarm, file, release, flash, memory
String Ota_Json();
