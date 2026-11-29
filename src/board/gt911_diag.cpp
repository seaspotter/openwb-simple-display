#include "gt911_diag.h"

#include <cstring>

#include <esp_lcd_panel_io.h>
#include <esp_touch_gt911.h>

#include "gt911_i2c_io.h"

namespace board {
namespace {

uint16_t ReadU16Le(const uint8_t* buf) { return static_cast<uint16_t>(buf[0]) | (static_cast<uint16_t>(buf[1]) << 8); }

} // namespace

Gt911Diag ReadGt911Diag() {
    Gt911Diag result;
    // Known at compile time — set regardless of whether anything below actually succeeds,
    // so a failed read still reports the address it failed to read from instead of 0x00.
    result.i2c_address = GT911_IO_I2C_CONFIG_DEV_ADDR;

    esp_lcd_panel_io_handle_t io = nullptr;
    if (OpenGt911Io(&io) != ESP_OK || io == nullptr) return result;

    // GT911_PRODUCT_ID_REG (0x8140): productId[4], fwId[2], resolution.x[2],
    // resolution.y[2], vendorId[1] — 11 bytes, per the official Goodix programming guide.
    uint8_t id_block[11];
    esp_err_t id_err = esp_lcd_panel_io_rx_param(io, 0x8140, id_block, sizeof(id_block));

    // Config_Version(1) .. X/Y_Output_Max(4) .. Touch_Level/Screen_Leave_Level at the end.
    uint8_t cfg_block[0x8054 - 0x8047 + 1];
    esp_err_t cfg_err = esp_lcd_panel_io_rx_param(io, 0x8047, cfg_block, sizeof(cfg_block));

    esp_lcd_panel_io_del(io);

    if (id_err == ESP_OK) {
        memcpy(result.product_id, id_block, 4);
        result.product_id[4] = '\0';
        result.firmware_id = ReadU16Le(&id_block[4]);
        result.reported_resolution_x = ReadU16Le(&id_block[6]);
        result.reported_resolution_y = ReadU16Le(&id_block[8]);
        result.vendor_id = id_block[10];
        result.resolution_read_ok = true;
    }

    if (cfg_err == ESP_OK) {
        result.config_version = cfg_block[0];
        result.x_output_max = ReadU16Le(&cfg_block[1]);
        result.y_output_max = ReadU16Le(&cfg_block[3]);
        result.touch_level = cfg_block[0x8053 - 0x8047];
        result.screen_leave_level = cfg_block[0x8054 - 0x8047];
        result.config_read_ok = true;
    }

    result.read_ok = id_err == ESP_OK && cfg_err == ESP_OK;
    return result;
}

} // namespace board
