// Thin strip at the top of screen_status: brand label, centered clock, connectivity
// icon, and update/fault icons (shown only when relevant).
#pragma once

#include <lvgl.h>

namespace widgets {

lv_obj_t* CreateStatusBar(lv_obj_t* parent);

// Wires a tap on the WiFi/connectivity icon to cb — used for the WiFi-reset gesture (see
// screen_status.cpp's OnConnectionIconTapped).
void SetConnectionIconTapCallback(lv_obj_t* status_bar, lv_event_cb_t cb, void* user_data);

} // namespace widgets
