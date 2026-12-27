#include "hw_bridge.h"

#include <lv_setup_JC8012P4A1C.hpp>

namespace p4_hw {

lv_display_t* Begin(uint16_t rotation) {
    lv_setup.begin(rotation);
    return lv_display_get_default();
}

void SetBacklightPercent(int percent) { display.setBacklight(percent); }

uint8_t GetTouchPoints(int32_t* out_x, int32_t* out_y, uint8_t max_points) {
    uint16_t raw_x[2], raw_y[2];
    if (max_points > 2) max_points = 2; // gsl3680_touch::getTouches itself has no such cap
    uint8_t n = display.getTouchDriver().getTouches(raw_x, raw_y, max_points);
    uint8_t mapped = 0;
    for (uint8_t i = 0; i < n; ++i) {
        int32_t lx, ly;
        if (display.mapTouch(raw_x[i], raw_y[i], lx, ly)) {
            out_x[mapped] = lx;
            out_y[mapped] = ly;
            ++mapped;
        }
    }
    return mapped;
}

} // namespace p4_hw
