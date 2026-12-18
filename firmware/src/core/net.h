#pragma once

#include <Arduino.h>

// Joins the saved Wi-Fi, then starts mDNS, NTP and the HTTP API. On a setup boot (BleSetup) it runs the Bluetooth
// setup instead and does not return; with no saved network it restarts into one.
void Net_Begin();
void Net_Loop();
bool Net_Connected();
String Net_Ip();
int Net_Rssi();
// The saved network's name, "" if none.
String Net_SavedSsid();
// Forgets Wi-Fi credentials and restarts into the Bluetooth setup.
void Net_ResetWifi();
// POSIX TZ string, e.g. "<+03>-3"; kept in NVS for the next boot, the RTC is resynced.
void Net_SetTimezone(const char *posix_tz);
