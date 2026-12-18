#pragma once

#include <Arduino.h>

// Bluetooth setup mode, for the Matese Makers FreeClock app: the board advertises as "fcWave-XXXX" (deviceType "fcWave")
// with the FreeClock service, shows a PIN, and the app sends the Wi-Fi, the time zone and the language. Same protocol as
// FreeClock (service FC000001-…, one JSON characteristic per area, PIN checked by the AUTH characteristic).
//
// Only on a setup boot: the first boot without a saved network, or after "forget Wi-Fi". On every other boot the core
// gives the Bluetooth controller's memory back (bleInUse() false), so BLE costs no RAM in normal use.

// This boot is a setup boot (decided before setup() runs).
bool BleSetup_Active();
// First thing in setup(): on a setup boot, starts Bluetooth while the internal RAM is still free. Nothing otherwise.
void BleSetup_Begin();
// The next boot is a setup boot; forget_wifi also erases the saved network. Restarts.
void BleSetup_Restart(bool forget_wifi);
// On a setup boot, called from the setup loop: serves the app (Wi-Fi join and scan, status). True once the setup is over
// (online, and the app gone or never come), then the caller restarts into the normal mode.
bool BleSetup_Loop();
// "fcWave-8BD0": the Bluetooth name, from the last two bytes of the Wi-Fi MAC (as the mDNS name).
String BleSetup_Name();
