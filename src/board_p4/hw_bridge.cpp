#include "hw_bridge.h"

#include <lv_setup_JC8012P4A1C.hpp>

namespace p4_hw {

lv_display_t* Begin(uint16_t rotation) {
    lv_setup.begin(rotation);
    return lv_display_get_default();
}

void SetBacklightPercent(int percent) { display.setBacklight(percent); }

} // namespace p4_hw
