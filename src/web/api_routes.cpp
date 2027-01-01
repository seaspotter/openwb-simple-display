#include "api_routes.h"

#include <algorithm>
#include <cctype>

#include <ArduinoJson.h>
#include <AsyncJson.h>
#include <LittleFS.h>
#include <WiFi.h>

#include <esp_heap_caps.h>
#include <esp_system.h>

#include "app_config_build.h"
#include "board/display_driver.h"
#include "board/gt911_diag.h"
#include "board/touch_driver.h"
#include "config/config_store.h"
#include "net/broker_discovery.h"
#include "net/wifi_manager.h"
#include "openwb/openwb_mqtt.h"
#include "ota/ota_manager.h"
#include "state/app_state.h"
#include "util/debug_log_ring.h"
#include "util/logging.h"
#include "util/reset_reason.h"

namespace web {
namespace {

constexpr const char* kMasked = "********";
constexpr char kTag[] = "api_routes";

// MQTT-sourced strings (vehicle name, chargemode, state/fault text) end up interpolated
// directly into the plain-text diagnose log — an embedded newline in one of those would
// let it masquerade as a separate, fabricated log line to whoever reads the download.
// Replaces newlines/carriage-returns with a space and drops other non-printable bytes;
// truncates to out_size - 1 like any bounded copy.
void SanitizeForLogLine(const char* in, char* out, size_t out_size) {
    size_t out_i = 0;
    for (size_t in_i = 0; in[in_i] != '\0' && out_i + 1 < out_size; ++in_i) {
        char c = in[in_i];
        if (c == '\n' || c == '\r') {
            out[out_i++] = ' ';
        } else if (static_cast<unsigned char>(c) >= 0x20) {
            out[out_i++] = c;
        }
        // other control characters (< 0x20, not \n/\r) are dropped entirely
    }
    out[out_i] = '\0';
}

// Global, not per-IP: this device has one legitimate user at a time, so the simplicity
// of a single shared counter outweighs tracking individual source addresses. Not a
// hardened enterprise control, just enough to turn "guess PINs all day over WiFi" into
// a real cost instead of a free, instant, unlimited loop.
constexpr uint8_t kMaxFailedAuthAttempts = 5;
constexpr uint32_t kAuthLockoutMs = 5 * 60 * 1000;

uint8_t g_failed_auth_attempts = 0;
uint32_t g_auth_lockout_until_ms = 0;

// HTTP Basic Auth gate; disabled while AppConfig::web_ui_pin is empty.
bool CheckAuth(AsyncWebServerRequest* request) {
    const config::AppConfig& cfg = config::Store().Get();
    if (cfg.web_ui_pin[0] == '\0') return true;

    uint32_t now = millis();
    // Signed-subtraction comparison, not now < g_auth_lockout_until_ms: millis() wraps
    // every ~49.7 days, and a plain < comparison breaks right at that wraparound (the
    // lockout deadline, computed just before the wrap, reads as already in the past to
    // a `now` that hasn't wrapped yet) — this form stays correct across the wrap.
    if (g_auth_lockout_until_ms != 0 && static_cast<int32_t>(g_auth_lockout_until_ms - now) > 0) {
        request->send(429, "application/json",
                      "{\"error\":\"Zu viele Fehlversuche — bitte in ein paar Minuten erneut versuchen\"}");
        return false;
    }

    if (request->authenticate("user", cfg.web_ui_pin)) {
        g_failed_auth_attempts = 0;
        g_auth_lockout_until_ms = 0;
        return true;
    }

    // A browser's very first request to a protected endpoint has no Authorization
    // header at all yet (it hasn't been prompted for credentials), which would
    // otherwise count as a "failed attempt" on every single page load.
    if (request->hasHeader("Authorization")) {
        ++g_failed_auth_attempts;
        if (g_failed_auth_attempts >= kMaxFailedAuthAttempts) {
            g_auth_lockout_until_ms = now + kAuthLockoutMs;
            util::LogWarn(kTag, "too many failed web UI logins, locking out");
        }
    }

    // requestAuthentication()'s default is Digest auth, not Basic (despite its name) —
    // force Basic explicitly, matching what authenticate() checks above and what the
    // comment on this function always intended.
    request->requestAuthentication(/*realm=*/nullptr, /*isDigest=*/false);
    return false;
}

void SendJson(AsyncWebServerRequest* request, JsonDocument& doc) {
    String body;
    serializeJson(doc, body);
    request->send(200, "application/json", body);
}

void WriteChargepointJson(JsonObject obj, const openwb::ChargepointStatus& cp) {
    // The char[]-typed fields below are cast to const char* on purpose: ArduinoJson picks
    // a different StringAdapter for a named char[N] array than for a const char*, and the
    // array overload stores a non-owning "linked" pointer instead of copying. Both call
    // sites of this function pass a ChargepointStatus temporary/loop-local that doesn't
    // outlive the eventual serializeJson() — without the cast, the JSON ends up holding
    // dangling pointers, which surfaced as wrong/duplicated chargepoint names.
    obj["id"] = cp.id;
    obj["name"] = static_cast<const char*>(cp.name);
    obj["valid"] = cp.valid;
    obj["power_w"] = cp.power_w;
    obj["plugged"] = cp.plugged;
    obj["charging"] = cp.charging;
    obj["state_str"] = static_cast<const char*>(cp.state_str);
    obj["fault_str"] = static_cast<const char*>(cp.fault_str);
    obj["chargemode"] = static_cast<const char*>(cp.chargemode);
    obj["soc_percent"] = cp.soc_percent;
    obj["connected_vehicle_name"] = static_cast<const char*>(cp.connected_vehicle_name);
    obj["phases_in_use"] = cp.phases_in_use;
    obj["evse_current_a"] = cp.evse_current_a;
    obj["energy_charged_wh"] = cp.energy_charged_wh;
    obj["locked"] = cp.locked;
    obj["last_update_ms"] = cp.last_update_ms;
}

void HandleGetDiscoveredChargepoints(AsyncWebServerRequest* request) {
    if (!CheckAuth(request)) return;
    openwb::DiscoveredChargepoint discovered[state::AppState::kMaxDiscoveredChargepoints];
    uint8_t count = state::State().GetDiscoveredChargepoints(discovered, state::AppState::kMaxDiscoveredChargepoints);

    JsonDocument doc;
    JsonArray arr = doc["chargepoints"].to<JsonArray>();
    for (uint8_t i = 0; i < count; ++i) {
        JsonObject obj = arr.add<JsonObject>();
        obj["id"] = discovered[i].id;
        obj["name"] = discovered[i].name;
    }
    SendJson(request, doc);
}

void HandleGetStatus(AsyncWebServerRequest* request) {
    if (!CheckAuth(request)) return;
    const config::AppConfig& cfg = config::Store().Get();

    JsonDocument doc;
    JsonArray cps = doc["chargepoints"].to<JsonArray>();
    for (uint8_t i = 0; i < cfg.chargepoint_count && i < config::AppConfig::kMaxChargepoints; ++i) {
        WriteChargepointJson(cps.add<JsonObject>(), state::State().GetChargepointStatus(i));
    }

    openwb::GlobalStatus global = state::State().GetGlobalStatus();
    JsonObject g = doc["global"].to<JsonObject>();
    g["valid"] = global.valid;
    g["pv_power_w"] = global.pv_power_w;
    g["grid_power_w"] = global.grid_power_w;
    g["battery_power_w"] = global.battery_power_w;
    g["battery_soc_percent"] = global.battery_soc_percent;
    g["consumer_power_w"] = global.consumer_power_w;
    g["home_consumption_w"] = global.home_consumption_w;
    g["meter_power_w"] = global.meter_power_w;
    g["openwb_user_management_active"] = global.openwb_user_management_active;
    g["openwb_allow_unencrypted_access"] = global.openwb_allow_unencrypted_access;

    SendJson(request, doc);
}

void HandleGetConfig(AsyncWebServerRequest* request) {
    if (!CheckAuth(request)) return;
    // One atomic read of config+revision, not two separate calls — see
    // ConfigStore::GetWithRevision's own comment for why a Save() landing between two
    // separate Get()/Revision() calls would otherwise pair a stale config with the new
    // revision.
    config::ConfigStore::Snapshot snapshot = config::Store().GetWithRevision();
    const config::AppConfig& cfg = snapshot.config;

    JsonDocument doc;
    // Echoed back by POST /api/config to detect a save racing some other change (another
    // open tab, or an unrelated write like the on-device brightness slider) that landed
    // in between this GET and that POST — see ConfigStore::UpdateIfRevisionMatches's own
    // comment for why that can't just be caught by comparing individual fields.
    doc["revision"] = snapshot.revision;
    doc["device_name"] = cfg.device_name;
    doc["has_web_ui_pin"] = cfg.web_ui_pin[0] != '\0';
    doc["mqtt_host"] = cfg.mqtt_host;
    doc["mqtt_port"] = cfg.mqtt_port;
    doc["mqtt_username"] = cfg.mqtt_username;
    doc["has_mqtt_password"] = cfg.mqtt_password[0] != '\0';
    doc["mqtt_password"] = cfg.mqtt_password[0] != '\0' ? kMasked : "";
    doc["mqtt_use_tls"] = cfg.mqtt_use_tls;
    doc["mqtt_validate_cert"] = cfg.mqtt_validate_cert;
    doc["chargepoint_count"] = cfg.chargepoint_count;
    JsonArray ids = doc["chargepoint_ids"].to<JsonArray>();
    for (uint8_t i = 0; i < cfg.chargepoint_count && i < config::AppConfig::kMaxChargepoints; ++i)
        ids.add(config::GetChargepointId(cfg, i));
    doc["brightness_pct"] = cfg.brightness_pct;
    doc["screen_timeout_s"] = cfg.screen_timeout_s;
    doc["rotation"] = cfg.rotation;
    // The web UI's orientation dropdown offers true portrait (90/270) too, which only
    // makes sense on a board whose UI layout can actually go portrait — the P4 board's
    // landscape-only layout can't, so its rotation setting only distinguishes normal vs.
    // 180-degree-flipped (see board_p4/display_driver.cpp's InitDisplay()). This tells the
    // page to hide the two meaningless options rather than offering settings that compile
    // and save fine but have no visible effect.
#ifdef ARDUINO_ESP32P4_DEV
    doc["board_landscape_only"] = true;
#else
    doc["board_landscape_only"] = false;
#endif
    doc["dark_mode"] = cfg.dark_mode;
    doc["dark_mode_schedule"] = cfg.dark_mode_schedule;
    doc["schedule_dark_start_hour"] = cfg.schedule_dark_start_hour;
    doc["schedule_dark_start_min"] = cfg.schedule_dark_start_min;
    doc["schedule_light_start_hour"] = cfg.schedule_light_start_hour;
    doc["schedule_light_start_min"] = cfg.schedule_light_start_min;
    doc["sleep_schedule_enabled"] = cfg.sleep_schedule_enabled;
    doc["sleep_start_hour"] = cfg.sleep_start_hour;
    doc["sleep_start_min"] = cfg.sleep_start_min;
    doc["wake_start_hour"] = cfg.wake_start_hour;
    doc["wake_start_min"] = cfg.wake_start_min;
    doc["ota_auto_check"] = cfg.ota_auto_check;
    doc["ota_auto_install"] = cfg.ota_auto_install;
    doc["ota_manifest_url"] = cfg.ota_manifest_url;
    doc["seasonal_decorations_enabled"] = cfg.seasonal_decorations_enabled;
    doc["graph_consumption_below_zero"] = cfg.graph_consumption_below_zero;

    SendJson(request, doc);
}

bool HandlePostConfig(AsyncWebServerRequest* request, JsonVariant& json) {
    if (!CheckAuth(request)) return false;
    JsonObject body = json.as<JsonObject>();
    if (body.isNull()) {
        request->send(400, "application/json", "{\"success\":false,\"error\":\"invalid body\"}");
        return false;
    }
    // Required, not just read-if-present like every field below: a request with no
    // revision at all can't be distinguished from a stale page that was simply never
    // updated to send one, which is exactly the bug this field exists to catch — see
    // ConfigStore::UpdateIfRevisionMatches's own comment.
    if (!body["revision"].is<uint32_t>()) {
        request->send(400, "application/json", "{\"success\":false,\"error\":\"missing revision\"}");
        return false;
    }
    uint32_t expected_revision = body["revision"];

    // Feeds the mDNS hostname (web_server.cpp's MDNS.begin) and the captive-portal AP SSID
    // (wifi_manager.cpp: device_name + AP_SSID_SUFFIX) directly, so validated the same way
    // a DNS label/SSID needs to be — unlike every other string field here, an invalid
    // value wouldn't just be a cosmetic mismatch, it could make the device unreachable by
    // name (an SSID over 32 bytes is silently truncated by the WiFi stack when broadcast,
    // while the on-device provisioning screen would still show the full, untruncated
    // name — so the person can't find the AP they're told to look for).
    if (body["device_name"].is<const char*>()) {
        const char* name = body["device_name"];
        size_t len = strlen(name);
        constexpr size_t kMaxSsidBytes = 32;
        constexpr size_t kMaxDeviceNameLen = kMaxSsidBytes - (sizeof(AP_SSID_SUFFIX) - 1);
        bool valid = len > 0 && len <= kMaxDeviceNameLen && name[0] != '-' && name[len - 1] != '-';
        for (size_t i = 0; valid && i < len; ++i) {
            char ch = name[i];
            valid = std::isalnum(static_cast<unsigned char>(ch)) || ch == '-';
        }
        if (!valid) {
            char msg[160];
            snprintf(msg, sizeof(msg),
                     "{\"success\":false,\"error\":\"Gerätename: 1-%u Zeichen, nur Buchstaben, Ziffern und "
                     "Bindestriche (nicht am Anfang/Ende)\"}",
                     static_cast<unsigned>(kMaxDeviceNameLen));
            request->send(400, "application/json", msg);
            return false;
        }
    }

    // The save itself and, on success, cancelling any pending on-device brightness
    // debounce both happen inside one RunLocked call — not two separate statements —
    // so NetTask's own take-then-apply sequence for that same debounce (net_task.cpp)
    // can't land in the gap between them. See ConfigStore::RunLocked's own comment for
    // what that gap used to let happen: whichever side's cancel/take lost the race would
    // go on to apply a value the other side had already superseded.
    config::ConfigStore::UpdateResult result = config::ConfigStore::UpdateResult::kRevisionMismatch;
    config::Store().RunLocked([&] {
        result = config::Store().UpdateIfRevisionMatches(expected_revision, [&](config::AppConfig& c) {
        if (body["device_name"].is<const char*>())
            strlcpy(c.device_name, body["device_name"], sizeof(c.device_name));
        if (body["mqtt_host"].is<const char*>())
            strlcpy(c.mqtt_host, body["mqtt_host"], sizeof(c.mqtt_host));
        if (body["mqtt_port"].is<int>())
            c.mqtt_port = static_cast<uint16_t>(std::clamp<int>(body["mqtt_port"], 1, 65535));
        if (body["mqtt_username"].is<const char*>())
            strlcpy(c.mqtt_username, body["mqtt_username"], sizeof(c.mqtt_username));
        // Empty/absent = leave unchanged; the GET side never echoes the real secret.
        if (body["mqtt_password"].is<const char*>() && strlen(body["mqtt_password"]) > 0)
            strlcpy(c.mqtt_password, body["mqtt_password"], sizeof(c.mqtt_password));
        if (body["mqtt_use_tls"].is<bool>()) c.mqtt_use_tls = body["mqtt_use_tls"];
        if (body["mqtt_validate_cert"].is<bool>()) c.mqtt_validate_cert = body["mqtt_validate_cert"];
        if (body["brightness_pct"].is<int>())
            c.brightness_pct = static_cast<uint8_t>(std::clamp<int>(body["brightness_pct"], 0, 100));
        if (body["screen_timeout_s"].is<int>()) c.screen_timeout_s = body["screen_timeout_s"];
        if (body["rotation"].is<int>()) c.rotation = body["rotation"];
        if (body["dark_mode"].is<bool>()) c.dark_mode = body["dark_mode"];
        if (body["dark_mode_schedule"].is<int>()) c.dark_mode_schedule = body["dark_mode_schedule"];
        if (body["schedule_dark_start_hour"].is<int>())
            c.schedule_dark_start_hour = body["schedule_dark_start_hour"];
        if (body["schedule_dark_start_min"].is<int>())
            c.schedule_dark_start_min = body["schedule_dark_start_min"];
        if (body["schedule_light_start_hour"].is<int>())
            c.schedule_light_start_hour = body["schedule_light_start_hour"];
        if (body["schedule_light_start_min"].is<int>())
            c.schedule_light_start_min = body["schedule_light_start_min"];
        if (body["seasonal_decorations_enabled"].is<bool>())
            c.seasonal_decorations_enabled = body["seasonal_decorations_enabled"];
        if (body["graph_consumption_below_zero"].is<bool>())
            c.graph_consumption_below_zero = body["graph_consumption_below_zero"];
        if (body["sleep_schedule_enabled"].is<bool>()) c.sleep_schedule_enabled = body["sleep_schedule_enabled"];
        // Clamped (unlike the pre-existing dark-mode schedule's hour/min fields above,
        // which this project otherwise mirrors): an out-of-range value here doesn't just
        // misdraw a clock, it feeds straight into IsDarkByTimeRange's minute-of-day
        // arithmetic and can produce a nonsensical sleep window with no validation error
        // ever surfaced.
        if (body["sleep_start_hour"].is<int>())
            c.sleep_start_hour = static_cast<uint8_t>(std::clamp<int>(body["sleep_start_hour"], 0, 23));
        if (body["sleep_start_min"].is<int>())
            c.sleep_start_min = static_cast<uint8_t>(std::clamp<int>(body["sleep_start_min"], 0, 59));
        if (body["wake_start_hour"].is<int>())
            c.wake_start_hour = static_cast<uint8_t>(std::clamp<int>(body["wake_start_hour"], 0, 23));
        if (body["wake_start_min"].is<int>())
            c.wake_start_min = static_cast<uint8_t>(std::clamp<int>(body["wake_start_min"], 0, 59));
        if (body["ota_auto_check"].is<bool>()) c.ota_auto_check = body["ota_auto_check"];
        if (body["ota_auto_install"].is<bool>()) c.ota_auto_install = body["ota_auto_install"];
        if (body["ota_manifest_url"].is<const char*>())
            strlcpy(c.ota_manifest_url, body["ota_manifest_url"], sizeof(c.ota_manifest_url));
        if (body["chargepoint_ids"].is<JsonArray>()) {
            JsonArray ids = body["chargepoint_ids"];
            uint8_t count = std::min<size_t>(ids.size(), config::AppConfig::kMaxChargepoints);
            for (uint8_t i = 0; i < count; ++i) config::SetChargepointId(c, i, ids[i]);
            c.chargepoint_count = count;
        }
        });

        if (result != config::ConfigStore::UpdateResult::kRevisionMismatch &&
            body["brightness_pct"].is<int>()) {
            state::State().CancelPendingBrightnessSave();
        }
    });

    if (result == config::ConfigStore::UpdateResult::kRevisionMismatch) {
        // Nothing above was ever applied — UpdateIfRevisionMatches refuses before calling
        // its mutator at all on a mismatch (see its own comment) — so bail out before the
        // brightness/backlight block below, which would otherwise apply a value that was
        // never actually accepted into the stored config: hardware and cached_ would then
        // disagree with each other the same way a failed NVS write risks (see the
        // kPersistFailed branch's own comment), just caused by a stale submission instead
        // of a flash error.
        util::LogWarn(kTag, "config save rejected: revision mismatch");
        request->send(409, "application/json",
                      "{\"success\":false,\"error\":\"Einstellungen wurden zwischenzeitlich an anderer "
                      "Stelle geändert — bitte Seite neu laden und erneut speichern\"}");
        return false;
    }

    if (body["brightness_pct"].is<int>()) {
        // The pending on-device debounce was already cancelled above, inside the same
        // RunLocked call as the save itself — see its own comment for why that has to
        // be one atomic step rather than two.
        //
        // AppState updated BEFORE the hardware call, not after: ApplyScreenTimeout
        // (lvgl_port.cpp) runs on an independent 200ms timer and reads both of these —
        // doing it first means that tick never has a chance to observe "still the old
        // idle time, still marked dimmed" in between this call and board::SetBacklight()
        // actually lighting it up.
        //
        // Both matter, not just the dimmed flag: without NoteTouch, idle_ms is still
        // however long the screen had already been idle-dimmed for, so the very next
        // ApplyScreenTimeout tick sees that same expired idle time and immediately dims
        // it straight back off again — this request is not a touch, so lvgl_port.cpp's
        // own idle-timeout check would otherwise never learn the backlight is lit again.
        state::State().NoteTouch(millis());
        state::State().SetBacklightDimmed(false);
        board::SetBacklight(static_cast<uint8_t>(std::clamp<int>(body["brightness_pct"], 0, 100)));
    }

    if (result == config::ConfigStore::UpdateResult::kPersistFailed) {
        // The in-memory cache already holds the new values either way (Save()'s own
        // comment: nothing safer to roll back to), so the brightness/backlight block
        // above still ran — only the NVS write itself failed. Reporting success here
        // anyway would send the person into a restart that throws all of this away:
        // they'd see "Gespeichert — Neustart" and come back to the device's *old*
        // config, with nothing telling them why.
        request->send(500, "application/json",
                      "{\"success\":false,\"error\":\"Einstellungen konnten nicht dauerhaft gespeichert "
                      "werden (Flash-Fehler) — kein Neustart ausgeführt\"}");
        return false;
    }
    // Caller sends the response; CheckAuth() already did on failure.
    return true;
}

// Separate from /api/config since an empty value here means "clear the PIN", unlike
// /api/config's "empty means leave unchanged" for mqtt_password.
bool HandleSetWebUiPin(AsyncWebServerRequest* request, JsonVariant& json) {
    if (!CheckAuth(request)) return false;
    JsonObject body = json.as<JsonObject>();
    const char* new_pin = body["pin"] | "";
    // Server-side enforcement of the same digits-only constraint the web form's
    // pattern="[0-9]*" already suggests, since that's only a client-side hint.
    for (const char* p = new_pin; *p != '\0'; ++p) {
        if (!std::isdigit(static_cast<unsigned char>(*p))) {
            request->send(400, "application/json", "{\"error\":\"PIN darf nur aus Ziffern bestehen\"}");
            return false;
        }
    }
    config::Store().Update(
        [&](config::AppConfig& c) { strlcpy(c.web_ui_pin, new_pin, sizeof(c.web_ui_pin)); });
    return true;
}

void HandleMqttDiscoverStart(AsyncWebServerRequest* request) {
    if (!CheckAuth(request)) return;
    net::StartBrokerDiscovery();
    request->send(200, "application/json", "{\"started\":true}");
}

void HandleMqttDiscoverProgress(AsyncWebServerRequest* request) {
    if (!CheckAuth(request)) return;
    JsonDocument doc;
    doc["running"] = net::IsBrokerDiscoveryRunning();
    doc["progress_percent"] = net::BrokerDiscoveryProgressPercent();
    doc["error"] = net::BrokerDiscoveryError();
    JsonArray found = doc["brokers"].to<JsonArray>();
    uint8_t count = net::DiscoveredBrokerCount();
    for (uint8_t i = 0; i < count; ++i) {
        net::DiscoveredBroker broker = net::GetDiscoveredBroker(i);
        JsonObject obj = found.add<JsonObject>();
        // Cast needed for the same reason as WriteChargepointJson's own comment: `broker`
        // is loop-local and gone before this function's final SendJson() runs, so the
        // char[]-array overload's non-owning "linked" pointer would otherwise dangle.
        obj["host"] = static_cast<const char*>(broker.host);
        obj["port"] = broker.port;
    }
    SendJson(request, doc);
}

void HandleWifiReset(AsyncWebServerRequest* request) {
    if (!CheckAuth(request)) return;
    // Must respond before ResetAndReprovision(), which reboots the device.
    request->send(200, "application/json", "{\"success\":true}");
    net::ResetAndReprovision();
}

void HandleTouchCalibrateStart(AsyncWebServerRequest* request) {
    if (!CheckAuth(request)) return;
    // Consumed by the UI task (lvgl_port.cpp), which shows the on-device wizard — this
    // request doesn't itself touch LVGL at all, since it runs on the net task.
    state::State().RequestTouchCalibration();
    request->send(200, "application/json", "{\"success\":true}");
}

// Support-only: see AppConfig::backlight_pwm_hz's comment and README.md's
// troubleshooting section. Not surfaced in the normal settings UI — a unit whose
// backlight driver can't handle the compiled-in default needs this to try others
// without a firmware reflash, which is the whole point of it existing.
bool HandleBacklightFreq(AsyncWebServerRequest* request, JsonVariant& json) {
    if (!CheckAuth(request)) return false;
    JsonObject body = json.as<JsonObject>();
    uint32_t hz = body["hz"] | 0;
    // hz: 0 means "clear a saved override and go back to the compiled-in default" — the
    // only way to undo a save:true call, short of a reflash. Anything else goes through
    // LEDC's own achievable range for any 8-bit-resolution channel on this chip; wider
    // requests are rejected outright rather than silently clamped, so a typo doesn't
    // quietly apply some other frequency than the one actually asked for.
    bool clearing = hz == 0;
    if (!clearing && (hz < 100 || hz > 40000)) {
        request->send(400, "application/json", "{\"success\":false,\"message\":\"hz must be 0 or 100-40000\"}");
        return false;
    }
    uint32_t requested_hz = clearing ? board::DefaultBacklightFrequencyHz() : hz;
    bool save = body["save"] | false;

    // Applying the hardware change and persisting it happen under the SAME
    // config::Store() lock when both are requested — otherwise two overlapping
    // save:true requests could apply their hardware changes in one order but persist
    // their config writes in the other, leaving the live frequency and the one that'll
    // reload at next boot disagreeing with each other.
    uint32_t actual = 0;
    bool persisted = false;
    if (save) {
        persisted = config::Store().Update([&actual, requested_hz, clearing](config::AppConfig& c) {
            actual = board::SetBacklightFrequency(requested_hz);
            // clearing stores 0 (not whatever DefaultBacklightFrequencyHz() happened to
            // be right now) so a later firmware update that changes the compiled-in
            // default still applies to this device — "clear" means "stop overriding",
            // not "pin to today's default forever". A non-clearing save always stores
            // the literal value actually applied, even on the rare chance it happens to
            // match today's default, for the same reason in reverse: that was an
            // explicit choice, not something to silently start tracking the default.
            if (actual != 0) c.backlight_pwm_hz = clearing ? 0 : actual;
        });
    } else {
        actual = board::SetBacklightFrequency(requested_hz);
    }
    if (actual == 0) {
        request->send(400, "application/json",
                       "{\"success\":false,\"message\":\"hardware rejected this frequency\"}");
        return false;
    }

    JsonDocument doc;
    doc["success"] = true;
    doc["applied_hz"] = actual;
    // Only true if the NVS write actually succeeded — Store().Update() reports this
    // rather than assuming it, so a flash-write failure doesn't get reported as if the
    // override will actually survive the next reboot.
    doc["saved"] = save && persisted;
    SendJson(request, doc);
    return true;
}

void HandleResetSettings(AsyncWebServerRequest* request) {
    if (!CheckAuth(request)) return;
    config::Store().ResetSettingsPreservingConnection();
    // Doesn't restart itself — the frontend follows up with /api/restart, same as a
    // normal save, so this behaves identically to "reset the form, then save & restart".
    request->send(200, "application/json", "{\"success\":true}");
}

void HandleRestart(AsyncWebServerRequest* request) {
    if (!CheckAuth(request)) return;
    util::LogInfo(kTag, "restart requested via web UI");
    // Must respond before restarting — unlike /api/wifi/reset, this keeps WiFi/MQTT
    // config as-is; it's just how config changes (e.g. chargepoint_ids) take effect
    // without a physical power-cycle.
    request->send(200, "application/json", "{\"success\":true}");
    delay(300);
    ESP.restart();
}

// Shared by /api/info and /api/debug.
void PopulateBasicInfo(JsonDocument& doc) {
    doc["project_name"] = PROJECT_NAME;
    doc["firmware_version"] = FW_VERSION;
    doc["uptime_s"] = millis() / 1000;
    doc["free_heap"] = ESP.getFreeHeap();
    doc["heap_size"] = ESP.getHeapSize();
    doc["free_psram"] = ESP.getPsramSize() > 0 ? ESP.getFreePsram() : 0;
    doc["psram_size"] = ESP.getPsramSize();
    doc["chip_model"] = ESP.getChipModel();
    doc["chip_temp_c"] = temperatureRead(); // the chip's own die temperature, not ambient
    doc["flash_size"] = ESP.getFlashChipSize();
    doc["wifi_rssi_dbm"] = WiFi.RSSI();
}

void HandleGetInfo(AsyncWebServerRequest* request) {
    if (!CheckAuth(request)) return;
    JsonDocument doc;
    PopulateBasicInfo(doc);
    doc["fs_used_bytes"] = LittleFS.usedBytes();
    doc["fs_total_bytes"] = LittleFS.totalBytes();
    doc["wifi_ssid"] = WiFi.SSID();
    doc["ip_address"] = WiFi.localIP().toString();
    doc["mqtt_connected"] = state::State().IsMqttConnected();

    SendJson(request, doc);
}

// Everything a user would otherwise have to read off serial/USB to report a hardware
// issue (touch sensitivity, unexpected restarts) — meant to be pasted/attached to a bug
// report, not used by the device itself.
void HandleGetDebug(AsyncWebServerRequest* request) {
    if (!CheckAuth(request)) return;
    JsonDocument doc;
    PopulateBasicInfo(doc);
    doc["reset_reason"] = util::ResetReasonToString(esp_reset_reason());
    doc["min_free_heap"] = ESP.getMinFreeHeap();
    doc["largest_free_block"] = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    doc["idf_version"] = ESP.getSdkVersion();
    doc["arduino_core_version"] = ESP_ARDUINO_VERSION_STR;
    doc["wifi_disconnect_count"] = state::State().GetWifiDisconnectCount();
    doc["wifi_channel"] = WiFi.channel();

    ota::OtaPartitionDiag ota_diag = ota::GetOtaPartitionDiag();
    doc["ota_running_label"] = ota_diag.running_label;
    doc["ota_running_state"] = ota_diag.running_state;
    doc["ota_running_build"] = ota_diag.running_build_date;
    doc["ota_other_present"] = ota_diag.other_present;
    doc["ota_other_label"] = ota_diag.other_label;
    doc["ota_other_inspected"] = ota_diag.other_inspected;
    doc["ota_other_image_valid"] = ota_diag.other_image_valid;
    doc["ota_other_build"] = ota_diag.other_build_date;
    doc["ota_other_state"] = ota_diag.other_state;

    const config::AppConfig& cfg = config::Store().Get();
    doc["rotation"] = cfg.rotation;
    doc["brightness_pct"] = cfg.brightness_pct;
    doc["backlight_dimmed"] = state::State().IsBacklightDimmed();
    // 0 means no override saved (using the compiled-in default) — see
    // AppConfig::backlight_pwm_hz's comment.
    doc["backlight_pwm_hz_override"] = cfg.backlight_pwm_hz;
    doc["screen_timeout_s"] = cfg.screen_timeout_s;
    doc["dark_mode"] = cfg.dark_mode;
    doc["dark_mode_schedule"] = cfg.dark_mode_schedule;
    doc["sleep_schedule_enabled"] = cfg.sleep_schedule_enabled;
    doc["web_ui_pin_set"] = cfg.web_ui_pin[0] != '\0';
    doc["mqtt_host_set"] = cfg.mqtt_host[0] != '\0';
    doc["mqtt_port"] = cfg.mqtt_port;
    doc["mqtt_use_tls"] = cfg.mqtt_use_tls;
    doc["chargepoint_count"] = cfg.chargepoint_count;
    doc["ota_auto_check"] = cfg.ota_auto_check;
    doc["ota_auto_install"] = cfg.ota_auto_install;
    doc["touch_calibrated"] = cfg.touch_calibrated;
    doc["touch_scale_x"] = cfg.touch_scale_x;
    doc["touch_offset_x"] = cfg.touch_offset_x;
    doc["touch_scale_y"] = cfg.touch_scale_y;
    doc["touch_offset_y"] = cfg.touch_offset_y;

    board::Gt911Diag gt911 = board::ReadGt911Diag();
    doc["gt911_read_ok"] = gt911.read_ok;
    doc["gt911_resolution_read_ok"] = gt911.resolution_read_ok;
    doc["gt911_config_read_ok"] = gt911.config_read_ok;
    // The actual, live decision touch_driver.cpp made at boot (see
    // WasGt911RescaleDisabled()'s comment) — not re-derived from the diag fields above,
    // which are a fresh read right now and could differ from what boot-time saw on a
    // flaky I2C bus; this is what's actually in effect.
    doc["gt911_rescale_disabled"] = board::WasGt911RescaleDisabled();
    doc["gt911_product_id"] = gt911.product_id;
    doc["gt911_firmware_id"] = gt911.firmware_id;
    doc["gt911_vendor_id"] = gt911.vendor_id;
    doc["gt911_reported_resolution_x"] = gt911.reported_resolution_x;
    doc["gt911_reported_resolution_y"] = gt911.reported_resolution_y;
    doc["gt911_config_version"] = gt911.config_version;
    doc["gt911_x_output_max"] = gt911.x_output_max;
    doc["gt911_y_output_max"] = gt911.y_output_max;
    doc["gt911_touch_level"] = gt911.touch_level;
    doc["gt911_screen_leave_level"] = gt911.screen_leave_level;
    doc["gt911_i2c_address"] = gt911.i2c_address;

    // Same live openWB snapshot the downloaded log includes — a caller using only this
    // JSON endpoint (not the log download) was otherwise missing it entirely.
    doc["mqtt_connected"] = state::State().IsMqttConnected();
    openwb::GlobalStatus global = state::State().GetGlobalStatus();
    doc["global_valid"] = global.valid;
    if (global.valid) {
        doc["global_age_s"] = (millis() - global.last_update_ms) / 1000;
        doc["pv_power_w"] = global.pv_power_w;
        doc["grid_power_w"] = global.grid_power_w;
        doc["battery_power_w"] = global.battery_power_w;
        doc["battery_soc_percent"] = global.battery_soc_percent;
        doc["consumer_power_w"] = global.consumer_power_w;
        doc["home_consumption_w"] = global.home_consumption_w;
        doc["meter_power_w"] = global.meter_power_w;
    }
    // Every counter/consumer openWB reports beyond the grid root — at any nesting depth,
    // not just direct children of it (see openwb_mqtt.cpp's kHierarchyChildPrefix comment)
    // — and whether each one is excluded from home_consumption_w above — if excluded, a
    // counter is folded into meter_power_w and a consumer into consumer_power_w instead
    // (see ExtraComponentDiag's own comment) — added after a user report of
    // consumer_power_w looking wrong, to make that distinction checkable without the
    // user's raw MQTT traffic.
    auto flag_to_str = [](openwb::mqtt::HcFlag f) {
        switch (f) {
            case openwb::mqtt::HcFlag::kHome: return "home";
            case openwb::mqtt::HcFlag::kNotHome: return "not_home";
            default: return "auto";
        }
    };
    // Shown for context even though it's no longer used directly for the exclusion calc
    // below (that's now resolved per-node against its actual parent, not always the root —
    // see ResolveEffectiveFlag) — still the one flag every "auto" node ultimately bottoms
    // out at.
    doc["root_home_consumption_flag"] = flag_to_str(openwb::mqtt::GetRootHomeConsumptionFlag());
    JsonArray components = doc["home_consumption_components"].to<JsonArray>();
    // null, not 0, until the component's first get/power message arrives — otherwise a
    // genuinely-unread value would be indistinguishable from a confirmed 0 W reading.
    auto write_component = [&](const char* type, const openwb::mqtt::ExtraComponentDiag& c) {
        JsonObject obj = components.add<JsonObject>();
        obj["type"] = type;
        obj["id"] = c.id;
        if (c.power_valid) {
            obj["power_w"] = c.power_w;
        } else {
            obj["power_w"] = nullptr;
        }
        obj["flag"] = flag_to_str(c.flag);
        obj["excluded_from_home_consumption"] = c.excluded_from_home_consumption;
        // See ExtraComponentDiag's own comment: power_w may still be inflated by an
        // unaccounted child's contribution when true — a known, now-visible limitation
        // rather than a silently wrong number.
        obj["local_power_uncertain"] = c.local_power_uncertain;
    };
    for (uint8_t i = 0; i < openwb::mqtt::GetExtraCounterCount(); ++i) {
        write_component("counter", openwb::mqtt::GetExtraCounter(i));
    }
    for (uint8_t i = 0; i < openwb::mqtt::GetExtraConsumerCount(); ++i) {
        write_component("consumer", openwb::mqtt::GetExtraConsumer(i));
    }
    JsonArray chargepoints = doc["chargepoints"].to<JsonArray>();
    // Every configured chargepoint gets an entry, not just the ones with data so far —
    // same as /api/status's own loop (WriteChargepointJson's own "valid" field is what
    // tells a reader apart "no data yet/lost" from "confirmed idle at 0 W").
    for (uint8_t i = 0; i < cfg.chargepoint_count && i < config::AppConfig::kMaxChargepoints; ++i) {
        openwb::ChargepointStatus cp = state::State().GetChargepointStatus(i);
        // A slot with no data yet defaults to id == 0, which isn't a real openWB
        // chargepoint id — without this, a reader can't tell which configured chargepoint
        // is the missing one.
        if (!cp.valid) cp.id = config::GetChargepointId(cfg, i);
        JsonObject obj = chargepoints.add<JsonObject>();
        WriteChargepointJson(obj, cp); // includes state_str/fault_str — see its own fields
        if (cp.valid) obj["age_s"] = (millis() - cp.last_update_ms) / 1000;
    }

    SendJson(request, doc);
}

// Plain text, not JSON — meant to be downloaded and pasted/attached to a bug report as-is,
// so it carries every fact /api/debug does (plus a live openWB snapshot the JSON endpoint
// doesn't bother with) up front, rather than making whoever reads it fetch that separately.
// No secrets: broker host/credentials/WiFi SSID are deliberately left out, same bar as
// /api/debug's own fields.
void HandleGetDebugLog(AsyncWebServerRequest* request) {
    if (!CheckAuth(request)) return;

    const config::AppConfig& cfg = config::Store().Get();
    board::Gt911Diag gt911 = board::ReadGt911Diag();
    ota::OtaPartitionDiag ota_diag = ota::GetOtaPartitionDiag();

    String body;
    // Header is ~900 bytes worst case, up to kMaxChargepoints lines of ~120 bytes each,
    // plus the full 4096-byte log tail appended at the end — sized for all of it at once
    // so this doesn't repeatedly grow/copy on a memory-constrained web-server task.
    body.reserve(1100 + config::AppConfig::kMaxChargepoints * 500 + 4096);
    char line[384];

    snprintf(line, sizeof(line), "%s %s\n", PROJECT_NAME, FW_VERSION);
    body += line;
    snprintf(line, sizeof(line), "Gebaut: %s, ESP-IDF %s, Arduino %s\n", ota_diag.running_build_date,
             ESP.getSdkVersion(), ESP_ARDUINO_VERSION_STR);
    body += line;
    snprintf(line, sizeof(line), "Laufzeit %lus, Neustartgrund %s, Trennungen %u\n",
             static_cast<unsigned long>(millis() / 1000), util::ResetReasonToString(esp_reset_reason()),
             static_cast<unsigned>(state::State().GetWifiDisconnectCount()));
    body += line;
    snprintf(line, sizeof(line), "WLAN %d dBm, Kanal %d\n", WiFi.RSSI(), WiFi.channel());
    body += line;
    snprintf(line, sizeof(line), "RAM frei %u/%u, minimal %u, größter Block %u; PSRAM frei %u/%u\n",
             ESP.getFreeHeap(), ESP.getHeapSize(), ESP.getMinFreeHeap(),
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
             ESP.getPsramSize() > 0 ? ESP.getFreePsram() : 0, ESP.getPsramSize());
    body += line;
    snprintf(line, sizeof(line), "Chip %s, %.1f °C, Flash %u Byte\n", ESP.getChipModel(), temperatureRead(),
             ESP.getFlashChipSize());
    body += line;
    body += "\n";

    snprintf(line, sizeof(line), "Laufende Firmware (%s): Zustand %s, gebaut %s\n", ota_diag.running_label,
             ota_diag.running_state, ota_diag.running_build_date);
    body += line;
    if (ota_diag.other_present) {
        const char* image_status = !ota_diag.other_inspected
                                        ? "nicht geprüft (Installation läuft oder Lesefehler)"
                                        : (ota_diag.other_image_valid ? "startfähiges Image" : "kein gültiges Image");
        snprintf(line, sizeof(line), "Anderer Firmware-Platz (%s): %s, Zustand %s, gebaut %s\n", ota_diag.other_label,
                 image_status, ota_diag.other_state, ota_diag.other_build_date);
        body += line;
    }
    body += "\n";

    char pwm_override[16];
    if (cfg.backlight_pwm_hz != 0) {
        snprintf(pwm_override, sizeof(pwm_override), "%u Hz", cfg.backlight_pwm_hz);
    } else {
        strlcpy(pwm_override, "keiner", sizeof(pwm_override));
    }
    snprintf(line, sizeof(line),
             "Bildschirm: Helligkeit %u%%, %s, Drehung %u°, Timeout %us, Dark Mode %s, PWM-Takt-Override %s\n",
             cfg.brightness_pct, state::State().IsBacklightDimmed() ? "abgedunkelt" : "an", cfg.rotation,
             cfg.screen_timeout_s, cfg.dark_mode ? "an" : "aus", pwm_override);
    body += line;
    snprintf(line, sizeof(line), "Touch: kalibriert %s, scale=%.4f,%.4f offset=%.4f,%.4f\n",
             cfg.touch_calibrated ? "ja" : "nein", cfg.touch_scale_x, cfg.touch_scale_y, cfg.touch_offset_x,
             cfg.touch_offset_y);
    body += line;
    snprintf(line, sizeof(line),
             "GT911: lesbar %s, Adresse 0x%02X, Produkt %s, Firmware 0x%04x, Hersteller 0x%02x, Konfiguration "
             "0x%02x\n",
             gt911.read_ok ? "ja" : "nein", gt911.i2c_address, gt911.product_id, gt911.firmware_id, gt911.vendor_id,
             gt911.config_version);
    body += line;
    snprintf(line, sizeof(line), "  eingestellte Auflösung %ux%u\n", gt911.reported_resolution_x,
             gt911.reported_resolution_y);
    body += line;
    snprintf(line, sizeof(line), "  Output-Max %ux%u, Touch-Level %u, Screen-Leave-Level %u\n", gt911.x_output_max,
             gt911.y_output_max, gt911.touch_level, gt911.screen_leave_level);
    body += line;
    snprintf(line, sizeof(line), "  Auflösung lesbar %s, Konfiguration lesbar %s, Rescale deaktiviert %s\n",
             gt911.resolution_read_ok ? "ja" : "nein", gt911.config_read_ok ? "ja" : "nein",
             board::WasGt911RescaleDisabled() ? "ja" : "nein");
    body += line;
    body += "\n";

    snprintf(line, sizeof(line), "Einstellungen: Broker %s, Port %u, TLS %s, Ladepunkte %u, Auto-Update %s/%s\n",
             cfg.mqtt_host[0] != '\0' ? "gesetzt" : "nicht gesetzt", cfg.mqtt_port, cfg.mqtt_use_tls ? "an" : "aus",
             cfg.chargepoint_count, cfg.ota_auto_check ? "prüfen" : "aus",
             cfg.ota_auto_install ? "installieren" : "nur benachrichtigen");
    body += line;
    snprintf(line, sizeof(line), "  Web-UI-PIN %s, Dark-Mode-Zeitplan %u, Sleep-Zeitplan %s\n",
             cfg.web_ui_pin[0] != '\0' ? "gesetzt" : "nicht gesetzt", cfg.dark_mode_schedule,
             cfg.sleep_schedule_enabled ? "an" : "aus");
    body += line;
    body += "\n";

    // A value here is the last one ever received, not necessarily a current one — MQTT
    // disconnecting after a while leaves `valid` true forever, so the age alongside each
    // value is what actually tells a reader whether to trust it as "now" or treat it as
    // stale history.
    snprintf(line, sizeof(line), "openWB: MQTT %s\n", state::State().IsMqttConnected() ? "verbunden" : "getrennt");
    body += line;
    openwb::GlobalStatus global = state::State().GetGlobalStatus();
    if (global.valid) {
        snprintf(line, sizeof(line),
                 "  (vor %lus) PV %.0f W, Netz %.0f W, Batterie %.0f W (%.0f%%), Verbraucher %.0f W, "
                 "Hausverbrauch %.0f W, Zähler %.0f W\n",
                 static_cast<unsigned long>((millis() - global.last_update_ms) / 1000), global.pv_power_w,
                 global.grid_power_w, global.battery_power_w, global.battery_soc_percent, global.consumer_power_w,
                 global.home_consumption_w, global.meter_power_w);
        body += line;
    } else {
        body += "  keine Daten empfangen\n";
    }
    // Every configured chargepoint gets an entry, even with no data yet/lost — otherwise
    // a reader can't tell "nothing wrong, just idle" apart from "this one's missing".
    for (uint8_t i = 0; i < cfg.chargepoint_count && i < config::AppConfig::kMaxChargepoints; ++i) {
        openwb::ChargepointStatus cp = state::State().GetChargepointStatus(i);
        if (!cp.valid) {
            snprintf(line, sizeof(line), "  Ladepunkt %u: keine Daten empfangen\n", config::GetChargepointId(cfg, i));
            body += line;
            continue;
        }
        // name/chargemode/connected_vehicle_name/state_str/fault_str all ultimately come
        // from openWB over MQTT, not from this device — sanitized before going into the
        // log so an embedded newline in one can't masquerade as a separate, fabricated
        // log line.
        char name[sizeof(cp.name)];
        SanitizeForLogLine(cp.name, name, sizeof(name));
        char vehicle[sizeof(cp.connected_vehicle_name)];
        SanitizeForLogLine(cp.connected_vehicle_name, vehicle, sizeof(vehicle));
        char chargemode[sizeof(cp.chargemode)];
        SanitizeForLogLine(cp.chargemode, chargemode, sizeof(chargemode));
        snprintf(line, sizeof(line),
                 "  Ladepunkt %u \"%s\" (vor %lus): angesteckt %s, lädt %s, gesperrt %s, %.0f W (%u Phasen, %.0f A), "
                 "geladen %.0f Wh, Modus %s, Fahrzeug \"%s\" (%.0f%%)\n",
                 cp.id, name, static_cast<unsigned long>((millis() - cp.last_update_ms) / 1000),
                 cp.plugged ? "ja" : "nein", cp.charging ? "ja" : "nein", cp.locked ? "ja" : "nein", cp.power_w,
                 cp.phases_in_use, cp.evse_current_a, cp.energy_charged_wh, chargemode, vehicle, cp.soc_percent);
        body += line;

        if (cp.fault_state != 0) {
            char fault[sizeof(cp.fault_str)];
            SanitizeForLogLine(cp.fault_str, fault, sizeof(fault));
            snprintf(line, sizeof(line), "    Fehler %u: %s\n", cp.fault_state, fault);
            body += line;
        }
        char state_str[sizeof(cp.state_str)];
        SanitizeForLogLine(cp.state_str, state_str, sizeof(state_str));
        snprintf(line, sizeof(line), "    %s\n", state_str);
        body += line;
    }
    body += "\n----\n";

    char log_buf[4096];
    util::ReadDebugLog(log_buf, sizeof(log_buf));
    body += log_buf;

    AsyncWebServerResponse* response = request->beginResponse(200, "text/plain", body);
    response->addHeader("Content-Disposition", "attachment; filename=\"openwb-display-debug-log.txt\"");
    request->send(response);
}

void HandleOtaCheck(AsyncWebServerRequest* request) {
    if (!CheckAuth(request)) return;
    ota::StartUpdateCheck();

    JsonDocument doc;
    doc["started"] = true;
    SendJson(request, doc);
}

void HandleOtaCheckProgress(AsyncWebServerRequest* request) {
    if (!CheckAuth(request)) return;
    JsonDocument doc;
    doc["in_progress"] = ota::IsUpdateCheckInProgress();
    if (!doc["in_progress"].as<bool>()) {
        ota::UpdateCheckResult result = ota::GetLastCheckResult();
        doc["success"] = result.success;
        doc["update_available"] = result.update_available;
        // Cast to const char*, not the named char[N] fields directly — see
        // WriteChargepointJson's own comment on this exact pitfall. result goes out of
        // scope at this block's closing brace, before SendJson() below ever serializes
        // it, so the array overload's non-owning "linked" pointer would already be
        // dangling by then (reproduced live: the web UI showed "...: undefined").
        doc["current_version"] = static_cast<const char*>(result.current_version);
        doc["latest_version"] = static_cast<const char*>(result.latest_version);
        doc["message"] = static_cast<const char*>(result.message);
    }
    SendJson(request, doc);
}

void HandleOtaStart(AsyncWebServerRequest* request) {
    if (!CheckAuth(request)) return;
    bool force = request->hasParam("force", true) && request->getParam("force", true)->value() == "1";
    ota::InstallResult result = ota::StartInstall(force);

    JsonDocument doc;
    doc["started"] = result.started;
    // Cast, not the named char[] field directly — see HandleOtaCheckProgress's own
    // comment. result happens to still be alive here (not nested in a narrower scope),
    // so this isn't a live bug, but it's the same fragile pattern and one refactor away
    // from being one.
    doc["reason"] = static_cast<const char*>(result.reason);

    SendJson(request, doc);
}

void HandleOtaProgress(AsyncWebServerRequest* request) {
    if (!CheckAuth(request)) return;
    JsonDocument doc;
    doc["progress_percent"] = ota::InstallProgressPercent();
    doc["failure_reason"] = ota::InstallFailureReason();

    SendJson(request, doc);
}

} // namespace

void RegisterApiRoutes(AsyncWebServer& server) {
    server.on("/api/status", HTTP_GET, HandleGetStatus);
    server.on("/api/chargepoints/discovered", HTTP_GET, HandleGetDiscoveredChargepoints);
    server.on("/api/config", HTTP_GET, HandleGetConfig);
    server.on("/api/info", HTTP_GET, HandleGetInfo);
    // Exact, not the default "backward compatible" matcher (which also matches
    // anything nested under it, e.g. /api/debug/log) — that was shadowing the more
    // specific route below since this one's registered first.
    server.on(AsyncURIMatcher::exact("/api/debug"), HTTP_GET, HandleGetDebug);
    server.on("/api/debug/log", HTTP_GET, HandleGetDebugLog);
    server.on("/api/ota/check", HTTP_POST, HandleOtaCheck);
    server.on("/api/ota/check/progress", HTTP_GET, HandleOtaCheckProgress);
    server.on("/api/ota/start", HTTP_POST, HandleOtaStart);
    server.on("/api/ota/progress", HTTP_GET, HandleOtaProgress);
    server.on("/api/mqtt/discover", HTTP_POST, HandleMqttDiscoverStart);
    server.on("/api/mqtt/discover/progress", HTTP_GET, HandleMqttDiscoverProgress);
    server.on("/api/wifi/reset", HTTP_POST, HandleWifiReset);
    server.on("/api/touch/calibrate/start", HTTP_POST, HandleTouchCalibrateStart);
    server.on("/api/config/reset", HTTP_POST, HandleResetSettings);
    server.on("/api/restart", HTTP_POST, HandleRestart);

    auto* config_post_handler = new AsyncCallbackJsonWebHandler(
        "/api/config",
        [](AsyncWebServerRequest* request, JsonVariant json) {
            if (HandlePostConfig(request, json)) request->send(200, "application/json", "{\"success\":true}");
        });
    server.addHandler(config_post_handler);

    auto* pin_post_handler = new AsyncCallbackJsonWebHandler(
        "/api/webui/pin",
        [](AsyncWebServerRequest* request, JsonVariant json) {
            if (HandleSetWebUiPin(request, json)) request->send(200, "application/json", "{\"success\":true}");
        });
    server.addHandler(pin_post_handler);

    auto* backlight_freq_handler = new AsyncCallbackJsonWebHandler(
        "/api/debug/backlight-freq",
        [](AsyncWebServerRequest* request, JsonVariant json) { HandleBacklightFreq(request, json); });
    server.addHandler(backlight_freq_handler);
}

} // namespace web
