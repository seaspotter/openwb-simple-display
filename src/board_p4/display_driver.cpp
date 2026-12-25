#include "display_driver.h"

#include "hw_bridge.h"

namespace board {

lv_display_t* InitDisplay() {
    // 0 = portrait, the panel's native orientation (800x1280) and this board's only
    // currently-supported rotation — see touch_driver.cpp's SetTouchRotation comment.
    return p4_hw::Begin(0);
}

void SetBacklight(uint8_t percent) {
    if (percent > 100) percent = 100;
    p4_hw::SetBacklightPercent(percent);
}

uint32_t SetBacklightFrequency(uint32_t /*hz*/) { return 0; }
uint32_t DefaultBacklightFrequencyHz() { return 0; }

} // namespace board
