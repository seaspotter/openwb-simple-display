// On-device 2-point touch calibration wizard — corrects a linear per-axis offset/scale
// between the touch controller's raw coordinates and the panel's actual pixels (typically
// a small mechanical misalignment between the digitizer glass and the LCD underneath it).
// Triggered from the web UI (POST /api/touch/calibrate/start) — see board/touch_driver.h
// for how the result is applied.
#pragma once

namespace screens {

// Returns false (and does nothing) if the wizard is already up or an OTA install owns
// the screen instead. lvgl_port.cpp's caller ignores this (nothing else replaces the
// status screen on its own schedule mid-request, see IsTouchCalibrationActive() below),
// but a future caller that deletes its own screen unconditionally right after calling
// this would need to check it first, or it'd free its screen even when nothing replaced
// it.
bool ShowTouchCalibrationScreen();

// True from the moment ShowTouchCalibrationScreen() is called until it returns to the
// status screen (finished, invalid measurement, or timed out). Lets anything else that
// might replace the active screen on its own schedule (lvgl_port.cpp's dark-mode-schedule
// check, specifically) skip doing so while the wizard owns the screen — deleting it out
// from under its own still-running timer is the same use-after-free class of bug
// StopRefreshTimer (screen_status.h) exists to prevent in the other direction.
bool IsTouchCalibrationActive();

} // namespace screens
