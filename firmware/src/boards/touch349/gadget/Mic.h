#pragma once

// The board's microphones: an ES7210 ADC on the main I2C bus, its data on GPIO6, its clocks shared with the speaker
// (MCLK 7, BCLK 15, WS 46). While the mic runs it borrows those clock pins on I2S1 (master, 16 kHz, 16 bit stereo:
// MIC1 left, MIC2 right); Mic_Stop gives them back to the radio's I2S0. So the mic and the speaker take turns, and
// the radio must be off while the mic is on.

#include <Arduino.h>
#include "../../../hw/i2c_bsp.h"

constexpr int MIC_RATE = 16000;

void Mic_Begin(I2cMasterBus *bus);
// The ADC's I2C address (0x40..0x43), -1 if none answered. Probes the bus the first time.
int Mic_Address();
// Starts the ADC and the I2S1 channel. gain_db: 0..37 (rounded to the ADC's steps). note gets the chip id and a register
// dump (for /diag). False if the radio is on, there is no ADC or I2S fails.
bool Mic_Start(int gain_db = 30, String *note = nullptr, bool small_dma = false);  // small: 4 x 10 ms of DMA (2.5 KB internal)
bool Mic_Running();
// Reads up to frames stereo frames (L, R interleaved); returns how many came within timeout_ms.
int Mic_ReadStereo(int16_t *lr, int frames, uint32_t timeout_ms);
// Reads exactly n mono samples (MIC1), times gain; false on a timeout.
bool Mic_ReadMono(int16_t *out, int n, int gain = 1, uint32_t timeout_ms = 200);
// Stops the channel, puts the ADC to sleep and hands the clock pins back to the speaker.
void Mic_Stop();

// Full duplex (the assistant's echo canceller needs the speaker and the mics at once): I2S0 taken from the radio, the
// speaker fed at MIC_RATE, the ES7210 in TDM (MIC1, MIC2, MIC3, MIC4 in a frame; MIC3 is the speaker's own signal,
// wired from the ES8311's output: the echo reference). A pump task keeps both directions in step. ref_gain_db: MIC3's
// gain (line level: low). Stop gives I2S0 back to the radio; the radio also stops the duplex itself when it must play.
bool Mic_DuplexStart(int gain_db, int ref_gain_db, String *note = nullptr);
bool Mic_DuplexRunning();
void Mic_DuplexStop();
// mono at MIC_RATE to the speaker; waits for room up to timeout_ms; returns the samples queued
int Mic_PlayPush(const int16_t *mono, int n, int volume_pct, uint32_t timeout_ms = 200);
int Mic_PlayPending();  // samples still to play
void Mic_PlayFlush();   // drops what is queued (an answer cut short)
// MIC1 and the reference (may be null), n samples each, in step; false on timeout or when the duplex stops
bool Mic_CapRead(int16_t *mic, int16_t *ref, int n, uint32_t timeout_ms);
void Mic_CapFlush();  // forget what was heard so far
uint32_t Mic_CapLost();
int Mic_CapAvail();
bool Mic_SetGain(int db);  // MIC1 and MIC2's gain while running  // samples waiting to be read
