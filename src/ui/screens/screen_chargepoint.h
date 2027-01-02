// Per-chargepoint card: status, vehicle/SoC, mode switch, current stepper, lock toggle.
#pragma once

#include <cstdint>

#include <lvgl.h>

#include "openwb/openwb_models.h"

namespace screens {

lv_obj_t* CreateChargepointCard(lv_obj_t* parent, uint8_t chargepoint_id);
void RefreshChargepointCard(lv_obj_t* card, const openwb::ChargepointStatus& status);

// Attaches `cb` (LV_EVENT_CLICKED) to a tap on `card`'s name/icon — the multi-chargepoint
// pager's tap-to-advance, as an alternative to swiping. Relies on the header row being
// `card`'s first child.
void SetNameTapCallback(lv_obj_t* card, lv_event_cb_t cb, void* user_data);

// Screenshot/documentation tool only (see src/sim/screenshot_main.cpp) — opens the
// per-mode settings popup for `card` without needing a simulated touch event.
void DebugOpenSettingsPopup(lv_obj_t* card);

// Screenshot/documentation tool only — opens the vehicle-reassignment picker for `card`,
// same reasoning as DebugOpenSettingsPopup.
void DebugOpenVehiclePicker(lv_obj_t* card);

// Screenshot/documentation tool only — opens the manual-SoC editor for `card` as if its
// connected vehicle's soc_module were "manual" (see RefreshChargepointCard), same
// reasoning as DebugOpenSettingsPopup.
void DebugOpenManualSocEditor(lv_obj_t* card);

} // namespace screens
