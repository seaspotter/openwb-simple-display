// Thin strip at the top of screen_status: brand label, centered clock, connectivity
// icon, and update/fault icons (shown only when relevant).
#pragma once

#include <lvgl.h>

namespace widgets {

lv_obj_t* CreateStatusBar(lv_obj_t* parent);

} // namespace widgets
