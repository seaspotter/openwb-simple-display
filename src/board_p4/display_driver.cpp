#include "display_driver.h"

#include "hw_bridge.h"

namespace board {

lv_display_t* InitDisplay() {
    // 1 = landscape (1280x800, panel turned 90 deg clockwise from its native portrait
    // orientation) — the UI's landscape layout (screen_status.cpp's IsLandscapeWide()
    // path) expects this. Fixed at boot; see touch_driver.cpp's SetTouchRotation comment.
    return p4_hw::Begin(1);
}

void SetBacklight(uint8_t percent) {
    if (percent > 100) percent = 100;
    p4_hw::SetBacklightPercent(percent);
}

uint32_t SetBacklightFrequency(uint32_t /*hz*/) { return 0; }
uint32_t DefaultBacklightFrequencyHz() { return 0; }

} // namespace board
