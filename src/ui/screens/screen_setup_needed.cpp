#include "screen_setup_needed.h"

#include <lvgl.h>

#include "ui/theme/theme_quartz.h"

namespace screens {

void ShowSetupNeededScreen(const char* device_name, const char* ip_address) {
    lv_obj_t* screen = lv_obj_create(nullptr);
    lv_obj_add_style(screen, theme::ScreenStyle(), LV_PART_MAIN);
    lv_obj_set_flex_flow(screen, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(screen, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(screen, 10, LV_PART_MAIN);
    lv_obj_set_style_pad_all(screen, 16, LV_PART_MAIN);

    lv_obj_t* title = lv_label_create(screen);
    lv_label_set_text(title, "WLAN verbunden");

    lv_obj_t* instructions = lv_label_create(screen);
    lv_label_set_long_mode(instructions, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(instructions, lv_pct(90));
    lv_label_set_text(instructions, "Einrichtung im Browser abschließen, auf einem Gerät im selben WLAN:");
    lv_obj_set_style_text_align(instructions, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    lv_obj_t* url = lv_label_create(screen);
    lv_label_set_long_mode(url, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(url, lv_pct(90));
    lv_label_set_text_fmt(url, "http://%s.local\noder: http://%s", device_name, ip_address);
    lv_obj_set_style_text_align(url, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    lv_obj_t* followup = lv_label_create(screen);
    lv_label_set_long_mode(followup, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(followup, lv_pct(90));
    lv_label_set_text(followup, "Dort den openWB-MQTT-Broker einrichten und Ladepunkte auswählen.");
    lv_obj_set_style_text_align(followup, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);

    lv_screen_load(screen);
}

} // namespace screens
