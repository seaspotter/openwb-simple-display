#include "web_server.h"

#include <ESPAsyncWebServer.h>
#include <ESPmDNS.h>
#include <LittleFS.h>

#include "api_routes.h"
#include "config/config_store.h"
#include "util/logging.h"

namespace web {
namespace {
constexpr char kTag[] = "web_server";
AsyncWebServer g_server(80);
} // namespace

void InitServer() {
    // Default partition label is "spiffs"; partitions.csv names ours "littlefs".
    if (!LittleFS.begin(false, "/littlefs", 10, "littlefs")) {
        util::LogError(kTag, "LittleFS mount failed — static web assets unavailable");
    }

    const config::AppConfig& cfg = config::Store().Get();
    if (MDNS.begin(cfg.device_name)) {
        MDNS.addService("http", "tcp", 80);
    } else {
        util::LogWarn(kTag, "mDNS init failed");
    }

    RegisterApiRoutes(g_server);

    // src/web/www/ is mirrored into data/ at build time. no-cache (not no-store): still
    // lets the browser keep a copy, but forces a conditional revalidation every load
    // instead of trusting it blindly — without this, a browser tab left open across an
    // OTA update can keep running old app.js against a newer firmware's API responses
    // (reproduced live: the old app.js's /api/ota/check response shape no longer matched
    // 0.1.28's async version, rendering "Prüfung fehlgeschlagen: undefined").
    g_server.serveStatic("/", LittleFS, "/").setDefaultFile("index.html").setCacheControl("no-cache");

    g_server.begin();
    util::LogInfo(kTag, "web server started");
}

} // namespace web
