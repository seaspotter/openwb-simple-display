// Boot sequence: bring up the display/touch/LVGL stack, then hand off to the net task
// for WiFi provisioning, the MQTT client, the web settings server, and OTA checks — see
// /home/seaspotter/.claude/plans/clever-sprouting-cray.md for the full architecture.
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
    // Logged here, not just read on-demand by /api/debug's own esp_reset_reason() call,
    // so it lands in the ring buffer for every boot — including one nobody happens to
    // inspect right after it happens. Without this, a report of "it kept rebooting" could
    // only ever show *that* a boot happened, never *why* that particular one did,
    // defeating exactly the kind of diagnosis this was meant to enable (confirmed missing
    // on a real user's debug log showing a reboot loop with no way to tell a crash from a
    // deliberate restart apart, boot by boot).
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
