#include "gt911_i2c_io.h"

#include <driver/i2c.h>
#include <esp_touch_gt911.h> // GT911_IO_I2C_CONFIG_DEV_ADDRESS_5D, pulled in by the board's own -D GT911_IO_I2C_CONFIG_DEV_ADDR

#include "board_pins.h"

namespace board {

// Mirrors lvgl_touch_gt911_i2c.c's own esp_lcd_new_panel_io_i2c() call exactly (same I2C
// device address/timing config) — esp_lcd_new_panel_io_i2c() doesn't install its own I2C
// driver (it takes an already-initialized bus/port and only creates a lightweight
// addressing/framing wrapper around it), so this safely reuses the I2C peripheral that
// driver already installed via i2c_driver_install() instead of creating a competing one.
esp_err_t OpenGt911Io(esp_lcd_panel_io_handle_t* out_io) {
    const esp_lcd_panel_io_i2c_config_t io_config = {
        .dev_addr = GT911_IO_I2C_CONFIG_DEV_ADDR,
        .control_phase_bytes = GT911_IO_I2C_CONFIG_CONTROL_PHASE_BYTES,
        .dc_bit_offset = GT911_IO_I2C_CONFIG_DC_BIT_OFFSET,
        .lcd_cmd_bits = GT911_IO_I2C_CONFIG_LCD_CMD_BITS,
        .lcd_param_bits = GT911_IO_I2C_CONFIG_LCD_PARAM_BITS,
        .flags =
            {
                .dc_low_on_data = GT911_IO_I2C_CONFIG_FLAGS_DC_LOW_ON_DATA,
                .disable_control_phase = GT911_IO_I2C_CONFIG_FLAGS_DISABLE_CONTROL_PHASE,
            },
    };
    return esp_lcd_new_panel_io_i2c(static_cast<esp_lcd_i2c_bus_handle_t>(GT911_I2C_HOST), &io_config, out_io);
}

} // namespace board
