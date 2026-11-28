// Shown once WiFi is connected but no MQTT broker has been configured yet — a fresh
// device, or one where the captive portal's WiFi-only setup hasn't been followed up in
// the web UI. Points at the web UI instead of silently sitting on an empty status screen.
#pragma once

namespace screens {

void ShowSetupNeededScreen(const char* device_name, const char* ip_address);

} // namespace screens
