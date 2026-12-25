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

} // namespace p4_hw
