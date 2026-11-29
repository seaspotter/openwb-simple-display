// Shared by gt911_auto_scale.cpp and gt911_diag.cpp — both need their own, independent
// esp_lcd_panel_io_handle_t onto the GT911's I2C bus (see gt911_auto_scale.cpp's own
// comment for why opening a second handle like this is safe).
#pragma once

#include <esp_lcd_panel_io.h>

namespace board {

esp_err_t OpenGt911Io(esp_lcd_panel_io_handle_t* out_io);

} // namespace board
