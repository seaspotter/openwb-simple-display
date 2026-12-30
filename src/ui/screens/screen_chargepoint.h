// Per-chargepoint card: status, vehicle/SoC, mode switch, current stepper, lock toggle.
#pragma once

#include <cstdint>

#include <lvgl.h>

#include "openwb/openwb_models.h"

namespace screens {

// compact: card is only as tall as its own content (for the landscape layout's
// side-by-side row) instead of lv_pct(100) tall (for the portrait layout's single full
// card/pager tile, which fills its parent and relies on the caller's own flex_grow).
lv_obj_t* CreateChargepointCard(lv_obj_t* parent, uint8_t chargepoint_id, bool compact = false);
void RefreshChargepointCard(lv_obj_t* card, const openwb::ChargepointStatus& status);

// Attaches `cb` (LV_EVENT_CLICKED) to a tap on `card`'s name/icon — the multi-chargepoint
// pager's tap-to-advance, as an alternative to swiping. Relies on the header row being
// `card`'s first child.
void SetNameTapCallback(lv_obj_t* card, lv_event_cb_t cb, void* user_data);

// Screenshot/documentation tool only (see src/sim/screenshot_main.cpp) — opens the
// per-mode settings popup for `card` without needing a simulated touch event.
void DebugOpenSettingsPopup(lv_obj_t* card);

} // namespace screens
