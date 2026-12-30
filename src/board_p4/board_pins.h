// Reference pin map for the Guition JC8012P4A1C-I-W-Y (10.1", ESP32-P4 + ESP32-C6). Not
// consumed directly by code — chipguy_JC8012P4A1C_board/_display hardcode these
// internally; this is documentation for hardware-level debugging. Values confirmed on real
// hardware during bring-up (chip revision v3.2 / "eco7", "New Panel" LCD cell).
#pragma once

#include <cstdint>

namespace board {

// --- MIPI-DSI panel (JD9365, 2-lane) ---
inline constexpr int kLcdWidth = 800;
inline constexpr int kLcdHeight = 1280;
inline constexpr int kLcdResetPin = 27;
inline constexpr int kLcdBacklightPin = 23; // MP3202 boost converter, not bare PWM
inline constexpr int kDsiPhyLdoChannel = 3;
inline constexpr uint32_t kDsiLaneBitRateMbps = 1500;
// chipguy_JC8012P4A1C_display only supports DPI pixel clocks that evenly divide one of its
// two PLL sources (PLL_F240M=240MHz, PLL_F160M=160MHz) — see initHardware()'s comment.
// Kept at this (Old Panel-derived) 60MHz rather than New Panel's documented 70MHz, which
// isn't an integer divisor of either; see lib/chipguy_JC8012P4A1C_display's
// README-OPENWB-PATCH.md.
inline constexpr uint32_t kLcdPclkHz = 60000000;

// --- GSL3680 capacitive touch (I2C) ---
inline constexpr int kTouchSdaPin = 7;
inline constexpr int kTouchSclPin = 8;
inline constexpr int kTouchRstPin = 22;
inline constexpr int kTouchIntPin = 21;

// --- Gotchas ---
// No native WiFi on the P4 — networking goes over SDIO (CLK 18, CMD 19, D0-D3 14-17,
// reset 54) to an ESP32-C6 co-processor running ESP-Hosted firmware, confirmed working
// end-to-end (WiFi STA + MQTT against a real broker). The C6 on at least one unit shipped
// with an older ESP-Hosted version than this Arduino core expects — scanning still worked,
// but every secured STA connection attempt failed right after associating — see
// tools/p4_firmware_installer/README.md.
// GSL3680 touch firmware (~18KB) lives in NVS (namespace "jc8012", key "gsl3680fw"), not
// in flash — see tools/p4_firmware_installer/README.md if it's ever missing.

} // namespace board
