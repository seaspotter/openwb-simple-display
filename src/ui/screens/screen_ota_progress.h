// On-device firmware-update progress screen — shown automatically once an install
// actually starts (web UI or an automatic background install), so the device doesn't just
// sit on the normal status screen while it's mid-flash. Returns to the status screen on
// its own once the install finishes; on failure, shows the reason and waits for a tap.
#pragma once

namespace screens {

// Shows the screen if an install is running and it isn't already up. Safe to call
// repeatedly (e.g. every UI tick) — a no-op once it's already showing.
void ShowOtaProgressScreenIfInstalling();

// True from the moment the progress screen is shown until it returns to the status
// screen. Same purpose as screens::IsTouchCalibrationActive() — lets anything else that
// might replace the active screen on its own schedule (lvgl_port.cpp's dark-mode-schedule
// check) skip doing so while this owns the screen.
bool IsOtaProgressActive();

} // namespace screens
