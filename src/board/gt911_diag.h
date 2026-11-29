// Read-only GT911 diagnostics for the web UI's debug log (api_routes.cpp) — lets a user
// send in their unit's actual touch-chip config without needing serial/USB access, so
// units can be compared (e.g. Touch_Level, the sensitivity threshold) without guessing.
#pragma once

#include <cstdint>

namespace board {

struct Gt911Diag {
    bool read_ok = false;
    char product_id[5] = "";
    uint16_t firmware_id = 0;
    uint16_t reported_resolution_x = 0;
    uint16_t reported_resolution_y = 0;
    uint8_t vendor_id = 0;
    uint8_t config_version = 0;
    uint16_t x_output_max = 0;
    uint16_t y_output_max = 0;
    uint8_t touch_level = 0;
    uint8_t screen_leave_level = 0;
    uint8_t i2c_address = 0;
};

Gt911Diag ReadGt911Diag();

} // namespace board
