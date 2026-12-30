#include "display_driver.h"

#include "config/config_store.h"
#include "hw_bridge.h"

namespace board {

lv_display_t* InitDisplay() {
    // 1 = landscape (1280x800, panel turned 90 deg clockwise from its native portrait
    // orientation); 3 = the same landscape layout physically flipped 180 deg, for units
    // mounted with the cable coming out the other side. The UI's landscape layout
    // (screen_status.cpp's IsLandscapeWide() path) expects one of these two — true
    // portrait (what cfg.rotation's 90/270 options mean on the GT911/S3 board) would need
    // a whole different UI layout, so only cfg.rotation == 180 is treated specially here.
    // Chosen once at boot, not live: this library's begin(rotation) sets up the DSI/DPI
    // framebuffer layout and hardware PPA rotation once and exposes no way to re-rotate
    // afterward (see touch_driver.cpp's SetTouchRotation comment) — same as every other
    // "requires restart" setting.
    const uint16_t rotation_degrees = config::Store().Get().rotation;
    return p4_hw::Begin(rotation_degrees == 180 ? 3 : 1);
}

void SetBacklight(uint8_t percent) {
    if (percent > 100) percent = 100;
    p4_hw::SetBacklightPercent(percent);
}

uint32_t SetBacklightFrequency(uint32_t /*hz*/) { return 0; }
uint32_t DefaultBacklightFrequencyHz() { return 0; }

} // namespace board
