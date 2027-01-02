// Boot sequence: bring up the display/touch/LVGL stack, then hand off to the net task
// for WiFi provisioning, the MQTT client, the web settings server, and OTA checks.
#include <Arduino.h>

#include <esp_system.h>

#include "net/net_task.h"
#include "ui/lvgl_port.h"
#include "ui/ui_events.h"
#include "util/logging.h"
#include "util/reset_reason.h"

namespace {
constexpr char kTag[] = "main";
}

void setup() {
    Serial.begin(115200);
    util::LogInfo(kTag, "booting");
    // Logged here, not just read on-demand by /api/debug, so it lands in the ring buffer
    // for every boot — without this, a "kept rebooting" report could only show that a
    // boot happened, never why, boot by boot.
    char reset_msg[48];
    snprintf(reset_msg, sizeof(reset_msg), "reset reason: %s",
              util::ResetReasonToString(esp_reset_reason()));
    util::LogInfo(kTag, reset_msg);

    ui::Init();
    ui::InitEvents();
    net::Init();
}

void loop() {
    // Intentionally empty: the LVGL task (core 1) and, from M2 on, the net task (core 0)
    // do all real work. Nothing belongs in Arduino's default loop task for this project.
    vTaskDelay(pdMS_TO_TICKS(1000));
}
