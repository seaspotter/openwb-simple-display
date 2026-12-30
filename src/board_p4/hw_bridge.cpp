#include "hw_bridge.h"

#include <Arduino.h>
#include <lv_setup_JC8012P4A1C.hpp>

#include "util/logging.h"

namespace p4_hw {

namespace {
// The GSL3680 controller occasionally doesn't answer on its very first begin() right
// after a cold boot (status() NO_RESPONSE/NOT_RUNNING) — reproduced after a browser
// "Erase device" + install cycle even though NVS's touch firmware was intact (confirmed
// separately with the standalone installer tool), and fixed on that same boot by nothing
// more than a later reflash-and-reboot. The vendor library's own retryMightHelp()/
// restartTouch() exist for exactly this transient case, but nothing called them before —
// so a single bad first attempt left touch dead for the entire session, with no
// self-healing. Bounded so a genuinely unavailable controller (NO_FIRMWARE/BAD_FIRMWARE,
// retryMightHelp() false) doesn't retry forever.
constexpr int kTouchRetryAttempts = 4;
constexpr uint32_t kTouchRetryDelayMs = 250;
} // namespace

lv_display_t* Begin(uint16_t rotation) {
    lv_setup.begin(rotation);

    for (int attempt = 0; !display.touchAvailable() && display.getTouchDriver().retryMightHelp() &&
                           attempt < kTouchRetryAttempts;
         ++attempt) {
        util::LogWarn("p4_touch", gsl3680_touch::statusText(display.getTouchDriver().status()));
        delay(kTouchRetryDelayMs);
        display.restartTouch();
    }
    if (!display.touchAvailable()) {
        util::LogError("p4_touch", gsl3680_touch::statusText(display.getTouchDriver().status()));
    }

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
