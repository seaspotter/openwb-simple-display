// Isolates chipguy_JC8012P4A1C_display's globals (a global named `board`, among others)
// from this project's own `namespace board` — including both in one translation unit is a
// hard compile error (a namespace and a variable can't share a name at the same scope).
// Only hw_bridge.cpp includes lv_setup_JC8012P4A1C.hpp; everything else in board_p4/ goes
// through this instead.
#pragma once

#include <lvgl.h>

namespace p4_hw {

lv_display_t* Begin(uint16_t rotation);
void SetBacklightPercent(int percent);

// Raw, untracked touch contacts (not the single tracked finger LVGL's own indev sees),
// already mapped to the active rotation the same way normal touch is — see
// gsl3680_touch::getTouches() for why this is independent of the single-finger path.
// Returns how many of out_x/out_y (each sized max_points) were filled.
uint8_t GetTouchPoints(int32_t* out_x, int32_t* out_y, uint8_t max_points);

} // namespace p4_hw
