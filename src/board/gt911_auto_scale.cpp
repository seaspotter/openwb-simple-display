#include "gt911_auto_scale.h"

#include <cstdint>

#include <Arduino.h>
#include <driver/i2c.h>
#include <esp_lcd_panel_io.h>
#include <esp_touch_gt911.h> // GT911_IO_I2C_CONFIG_DEV_ADDRESS_5D, pulled in by the board's own -D GT911_IO_I2C_CONFIG_DEV_ADDR

#include "board_pins.h"
#include "touch_driver.h"
#include "util/logging.h"

namespace board {
namespace {

constexpr char kTag[] = "gt911_auto_scale";
// GT911_PRODUCT_ID_REG (0x8140) + 6: productId[4] (0x8140-0x8143) + fwId (0x8144-0x8145)
// precede the resolution fields, per esp_touch_gt911.c's gt911_info struct layout.
constexpr uint16_t kResolutionReg = 0x8146;

// Mirrors lvgl_touch_gt911_i2c.c's own esp_lcd_new_panel_io_i2c() call exactly (same I2C
// device address/timing config) — esp_lcd_new_panel_io_i2c() doesn't install its own I2C
// driver (it takes an already-initialized bus/port and only creates a lightweight
// addressing/framing wrapper around it), so this safely reuses the I2C peripheral that
// driver already installed via i2c_driver_install() instead of creating a competing one.
esp_err_t OpenIo(esp_lcd_panel_io_handle_t* out_io) {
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
    return esp_lcd_new_panel_io_i2c(reinterpret_cast<esp_lcd_i2c_bus_handle_t>(GT911_I2C_HOST), &io_config, out_io);
}

} // namespace

Gt911AutoScale DetectGt911AutoScale() {
    Gt911AutoScale result;

    esp_lcd_panel_io_handle_t io = nullptr;
    if (OpenIo(&io) != ESP_OK || io == nullptr) {
        util::LogWarn(kTag, "could not open a second I2C IO handle, skipping auto-scale check");
        return result;
    }

    uint8_t buf[4];
    esp_err_t read_err = esp_lcd_panel_io_rx_param(io, kResolutionReg, buf, sizeof(buf));
    esp_lcd_panel_io_del(io);
    if (read_err != ESP_OK) {
        util::LogWarn(kTag, "failed to read GT911 reported resolution, skipping auto-scale check");
        return result;
    }

    uint16_t reported_x = static_cast<uint16_t>(buf[0]) | (static_cast<uint16_t>(buf[1]) << 8);
    uint16_t reported_y = static_cast<uint16_t>(buf[2]) | (static_cast<uint16_t>(buf[3]) << 8);

    if (reported_x == 0 || reported_y == 0 || (reported_x == kLcdWidth && reported_y == kLcdHeight)) {
        return result; // nothing to correct — identity, the common case for every other unit
    }

    result.scale_x = static_cast<float>(reported_x) / static_cast<float>(kLcdWidth);
    result.scale_y = static_cast<float>(reported_y) / static_cast<float>(kLcdHeight);
    log_w("[gt911_auto_scale] reported=%ux%u panel=%dx%d -> scale_x=%.4f scale_y=%.4f", reported_x, reported_y,
          kLcdWidth, kLcdHeight, result.scale_x, result.scale_y);
    return result;
}

void ApplyCalibrationOrAutoScale(const config::AppConfig& cfg) {
    if (cfg.touch_calibrated) {
        ApplyTouchCalibration(cfg.touch_scale_x, cfg.touch_offset_x, cfg.touch_scale_y, cfg.touch_offset_y);
    } else {
        Gt911AutoScale auto_scale = DetectGt911AutoScale();
        ApplyTouchCalibration(auto_scale.scale_x, 0.0f, auto_scale.scale_y, 0.0f);
    }
}

} // namespace board
