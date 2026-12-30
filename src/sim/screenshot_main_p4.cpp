// Headless LVGL screenshot tool for the JC8012P4A1C's landscape layout — same technique as
// screenshot_main.cpp (off-screen framebuffer dumped to .bmp), but at this board's logical
// 1280x800 resolution and built with ARDUINO_ESP32P4_DEV so the landscape-only widgets
// (power-history graph, 3-wide chargepoint row) actually render instead of staying in
// their "not this board" stub state. See sim_screenshot_p4's own platformio.ini comment.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <lvgl.h>

#include "config/config_store.h"
#include "fake_state.h"
#include "openwb/openwb_models.h"
#include "state/app_state.h"
#include "ui/screens/screen_status.h"
#include "ui/theme/theme_quartz.h"

namespace {

constexpr int32_t kWidth = 1280;
constexpr int32_t kHeight = 800;

uint16_t g_framebuffer[kWidth * kHeight]; // RGB565, matches lv_conf.h's LV_COLOR_DEPTH

void FlushCb(lv_display_t* disp, const lv_area_t* /*area*/, uint8_t* /*px_map*/) {
    lv_display_flush_ready(disp);
}

// Identical to screenshot_main.cpp's WriteBmp, just parameterized on this file's own
// kWidth/kHeight — not shared, since splitting it out isn't worth a header for two
// ~25-line copies that would otherwise need to agree on a width/height parameter anyway.
void WriteBmp(const char* path) {
    const int row_size = ((kWidth * 3 + 3) / 4) * 4;
    const int pixel_data_size = row_size * kHeight;
    const int file_size = 54 + pixel_data_size;

    FILE* f = std::fopen(path, "wb");
    if (f == nullptr) {
        std::fprintf(stderr, "failed to open %s for writing\n", path);
        return;
    }

    uint8_t header[54] = {0};
    header[0] = 'B';
    header[1] = 'M';
    *reinterpret_cast<uint32_t*>(&header[2]) = file_size;
    *reinterpret_cast<uint32_t*>(&header[10]) = 54;
    *reinterpret_cast<uint32_t*>(&header[14]) = 40;
    *reinterpret_cast<int32_t*>(&header[18]) = kWidth;
    *reinterpret_cast<int32_t*>(&header[22]) = kHeight;
    *reinterpret_cast<uint16_t*>(&header[26]) = 1;
    *reinterpret_cast<uint16_t*>(&header[28]) = 24;
    *reinterpret_cast<uint32_t*>(&header[34]) = pixel_data_size;
    std::fwrite(header, 1, 54, f);

    std::vector<uint8_t> row(row_size, 0);
    for (int y = kHeight - 1; y >= 0; --y) {
        for (int x = 0; x < kWidth; ++x) {
            uint16_t px = g_framebuffer[y * kWidth + x];
            uint8_t r = ((px >> 11) & 0x1F) * 255 / 31;
            uint8_t g = ((px >> 5) & 0x3F) * 255 / 63;
            uint8_t b = (px & 0x1F) * 255 / 31;
            row[x * 3 + 0] = b;
            row[x * 3 + 1] = g;
            row[x * 3 + 2] = r;
        }
        std::fwrite(row.data(), 1, row_size, f);
    }
    std::fclose(f);
    std::printf("wrote %s\n", path);
}

void Settle(int ticks = 40) {
    for (int i = 0; i < ticks; ++i) {
        lv_tick_inc(16);
        lv_timer_handler();
    }
}

// A plausible last-2-hours power curve (one point per simulated 5-minute openWB graph
// tick, two chunks' worth — see AppState::kLiveGraphChunkSize) rather than flat/empty
// data, so the screenshot actually shows what the graph looks like in normal use: PV
// rising through the morning, the battery soaking up the surplus, one chargepoint
// drawing a steady load, and both the home battery and two vehicles' SoC climbing.
void SeedFakeGraph() {
    constexpr uint16_t kChunkSize = 50; // matches AppState::kLiveGraphChunkSize
    for (uint8_t chunk = 0; chunk < 2; ++chunk) {
        openwb::GraphSample samples[kChunkSize];
        for (uint16_t i = 0; i < kChunkSize; ++i) {
            uint16_t t = chunk * kChunkSize + i; // 0..99, oldest first
            float progress = static_cast<float>(t) / 99.0f;
            float pv = std::sin(progress * 3.14159f) * 6500.0f;
            if (pv < 0) pv = 0;
            float house = 650.0f + 150.0f * std::sin(progress * 9.0f);
            float chargepoint = 4200.0f + 800.0f * std::sin(progress * 5.0f + 1.0f);
            // Battery soaks up whatever PV leaves over once house/chargepoint are fed,
            // clamped so it doesn't also imply discharging into them when PV is low —
            // grid separately covers any remaining shortfall. Not a real energy-balance
            // simulation, just independent plausible-looking curves for a screenshot.
            float battery = std::max(0.0f, pv - house - chargepoint) * 0.6f;
            float grid = (house + chargepoint) - pv + battery;

            openwb::GraphSample& s = samples[i];
            s.timestamp_s = 1735000000u + t * 300u;
            s.pv_w = pv;
            s.grid_w = grid;
            s.battery_w = battery;
            s.chargepoint_w = chargepoint;
            s.house_w = house;
            s.consumer_w = 180.0f + 60.0f * std::sin(progress * 7.0f);
            s.battery_soc_pct = 35.0f + progress * 40.0f;
            s.ev_soc_pct[0] = 42.0f + progress * 35.0f;
            s.ev_soc_pct[1] = 78.0f + progress * 12.0f;
        }
        state::State().SetLiveGraphChunk(chunk, samples, kChunkSize);
    }
    state::State().SetVehicleName(0, "Standardfahrzeug");
    state::State().SetVehicleName(1, "Model 3");
}

} // namespace

int main() {
    lv_init();

    lv_display_t* display = lv_display_create(kWidth, kHeight);
    lv_display_set_buffers(display, g_framebuffer, nullptr, sizeof(g_framebuffer),
                            LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(display, FlushCb);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);

    sim::SeedFakeState();
    SeedFakeGraph();

    // A third chargepoint, beyond fake_state.h's two, so the screenshot shows this
    // board's flagship "3 cards side by side" layout rather than the 2-card case the
    // portrait screenshots already cover.
    openwb::ChargepointStatus cp2{};
    cp2.id = 3;
    cp2.valid = true;
    cp2.plugged = true;
    cp2.charging = false;
    std::strncpy(cp2.chargemode, "pv_charging", sizeof(cp2.chargemode) - 1);
    std::strncpy(cp2.connected_vehicle_name, "Model 3", sizeof(cp2.connected_vehicle_name) - 1);
    std::strncpy(cp2.name, "MQTT-Ladepunkt 5", sizeof(cp2.name) - 1);
    std::strncpy(cp2.state_str, "Wartet auf PV-Überschuss.", sizeof(cp2.state_str) - 1);
    state::State().SetChargepointStatus(2, cp2);

    const std::string out_dir = "src/sim/out";
    std::string cmd = "mkdir -p " + out_dir;
    std::system(cmd.c_str());

    // 150 ticks (2.4s), not the usual 40 — the power-history graph only redraws every
    // kPowerGraphRefreshIntervalMs (2000ms, rate-limited against the live feed's own ~10s
    // update cadence), which the shorter default settle time never reaches.
    constexpr int kGraphSettleTicks = 150;

    theme::ApplyQuartzTheme(display, /*dark_mode=*/false);
    screens::ShowStatusScreen(3);
    Settle(kGraphSettleTicks);
    WriteBmp((out_dir + "/p4_status_light.bmp").c_str());

    config::Store().Update([](config::AppConfig& c) { c.dark_mode = true; });
    theme::ApplyQuartzTheme(display, /*dark_mode=*/true);
    screens::ShowStatusScreen(3);
    Settle(kGraphSettleTicks);
    WriteBmp((out_dir + "/p4_status_dark.bmp").c_str());

    return 0;
}
