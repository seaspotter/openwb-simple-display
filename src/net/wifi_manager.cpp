#include "wifi_manager.h"

#include <cstdio>

#include <WiFiManager.h>

#include "app_config_build.h"
#include "config/config_store.h"
#include "state/app_state.h"
#include "util/logging.h"

namespace net {
namespace {
constexpr char kTag[] = "wifi_manager";
} // namespace

void GetApPassword(char* out, size_t out_size) {
    snprintf(out, out_size, "%08u", static_cast<unsigned>(ESP.getEfuseMac() % 100000000ULL));
}

void Provision() {
    const config::AppConfig& cfg = config::Store().Get();

    WiFiManager wm;

    // MQTT broker setup used to be collected here as custom portal fields, but that
    // meant typing a host/port/username/password blind, on a phone's on-screen keyboard,
    // inside a captive portal with no validation — and a device that never got those
    // filled in (e.g. just the WiFi step completed) had no further indication anything
    // was missing. It now lives entirely in the web UI (which can auto-discover the
    // broker instead of asking), reached via screen_setup_needed.cpp once WiFi is up;
    // this portal only ever collects WiFi credentials.
    wm.setAPCallback([](WiFiManager*) { state::State().SetProvisioningActive(true); });

    // autoConnect() below normally reconnects using credentials the underlying ESP-IDF
    // wifi driver persisted to flash on its own — but that persistence doesn't survive a
    // reboot when WiFi runs over ESP-Hosted (confirmed on the JC8012P4A1C/ESP32-P4 board:
    // esp_wifi_get_config() comes back empty on every fresh boot, even right after a
    // successful connect). Pre-seeding the current config from our own saved copy here
    // gets autoConnect() to try it first regardless of whether native persistence actually
    // worked — redundant but harmless where it did.
    if (cfg.wifi_ssid[0] != '\0') {
        WiFi.begin(cfg.wifi_ssid, cfg.wifi_password);
    }

    String ap_ssid = String(cfg.device_name) + AP_SSID_SUFFIX;
    char ap_password[9];
    GetApPassword(ap_password, sizeof(ap_password));
    bool connected = wm.autoConnect(ap_ssid.c_str(), ap_password);

    if (!connected) {
        util::LogError(kTag, "WiFi provisioning timed out without a connection, restarting");
        delay(1000);
        ESP.restart();
        return;
    }

    // Only the AP/portal path needs anything done here: wifi_ssid can only have actually
    // changed if the portal just ran, and only that path needs a fresh reboot afterward
    // (it leaves WiFiManager's own captive-portal web server and DNS redirect running,
    // which would otherwise fight the real web server — web/web_server.cpp — for port
    // 80). A plain reconnect using already-saved credentials changed nothing and never
    // opened either, so it's important this NOT fall into an NVS write on every single
    // boot — an unconditional config::Store().Update() here previously did exactly that,
    // turning an occasional write into one on every power-cycle for the device's whole
    // life (an NVS commit briefly halts both CPU cores — see app_state.h's own comment
    // on this exact cost elsewhere).
    if (state::State().IsProvisioningActive()) {
        config::Store().Update([](config::AppConfig& c) {
            strlcpy(c.wifi_ssid, WiFi.SSID().c_str(), sizeof(c.wifi_ssid));
            strlcpy(c.wifi_password, WiFi.psk().c_str(), sizeof(c.wifi_password));
        });
        util::LogInfo(kTag, "WiFi provisioned via the captive portal, rebooting into normal operation");
        delay(500);
        ESP.restart();
    }
}

void ResetAndReprovision() {
    WiFiManager wm;
    wm.resetSettings();
    // Also clear our own saved copy (see Provision()'s pre-seed) — otherwise the next
    // boot would immediately re-apply the credentials this reset is meant to drop.
    config::Store().Update([](config::AppConfig& c) {
        c.wifi_ssid[0] = '\0';
        c.wifi_password[0] = '\0';
    });
    delay(500);
    ESP.restart();
}

} // namespace net
