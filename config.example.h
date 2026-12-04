#pragma once

constexpr char WIFI_SSID[] = "your-wifi";
constexpr char WIFI_PASSWORD[] = "your-password";
constexpr char ASR_HOST[] = "192.168.1.100";
constexpr unsigned short ASR_PORT = 8000;

// Wiring for the ESP32-S3 DevKitC-1 N16R8 build in README.md.
constexpr int MIC_SCK = 4;
constexpr int MIC_WS = 5;
constexpr int MIC_SD = 6;
constexpr unsigned MIC_SLOT = 0;  // L/R to GND = 0 (left), to 3V3 = 1 (right).
static_assert(MIC_SLOT <= 1, "MIC_SLOT must be 0 or 1");

// MAX98357A I2S amplifier for spoken replies.
constexpr int SPEAKER_BCLK = 15;
constexpr int SPEAKER_LRC = 16;
constexpr int SPEAKER_DIN = 7;
constexpr unsigned SPEAKER_VOLUME = 60;  // Percent of the server's level, 0 to 100.
static_assert(SPEAKER_VOLUME <= 100, "SPEAKER_VOLUME must be 0 to 100");
