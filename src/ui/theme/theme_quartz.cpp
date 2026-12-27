#include "theme_quartz.h"

#include "fonts/fonts.h"
#include "theme_colors.h"

namespace theme {
namespace {
lv_style_t g_screen_style;
lv_style_t g_panel_style;
lv_style_t g_flat_button_style;
bool g_dark_mode = false; // StyleMsgbox() needs this to look up the current Palette
} // namespace

void ApplyQuartzTheme(lv_display_t* display, bool dark_mode) {
    g_dark_mode = dark_mode;
    const Palette& colors = Colors(dark_mode);

    // font_sans_14 (Public Sans, generated with Latin-1 Supplement glyphs) rather than
    // LVGL's built-in Montserrat fallback, which has no German umlaut glyphs at all.
    lv_theme_default_init(display, colors.accent, colors.muted, dark_mode, &font_sans_14);

    lv_style_init(&g_screen_style);
    lv_style_set_bg_color(&g_screen_style, colors.bg);
    lv_style_set_bg_opa(&g_screen_style, LV_OPA_COVER);
    lv_style_set_text_color(&g_screen_style, colors.text);
    lv_style_set_border_width(&g_screen_style, 0);

    lv_style_init(&g_panel_style);
    lv_style_set_radius(&g_panel_style, kRadiusLarge);
    lv_style_set_shadow_width(&g_panel_style, 0);
    lv_style_set_border_width(&g_panel_style, 1);
    lv_style_set_border_color(&g_panel_style, colors.border);
    lv_style_set_bg_color(&g_panel_style, colors.panel);
    lv_style_set_bg_opa(&g_panel_style, LV_OPA_COVER);
    lv_style_set_text_color(&g_panel_style, colors.text);

    lv_style_init(&g_flat_button_style);
    lv_style_set_radius(&g_flat_button_style, kRadiusSmall);
    lv_style_set_shadow_width(&g_flat_button_style, 0);
    lv_style_set_border_width(&g_flat_button_style, 0);
}

const lv_style_t* ScreenStyle() { return &g_screen_style; }
const lv_style_t* PanelStyle() { return &g_panel_style; }
const lv_style_t* FlatButtonStyle() { return &g_flat_button_style; }

void ApplyMsgboxFont(lv_obj_t* obj) { lv_obj_set_style_text_font(obj, &font_sans_14, LV_PART_MAIN); }

void StyleMsgbox(lv_obj_t* mbox) {
    lv_obj_add_style(mbox, &g_panel_style, LV_PART_MAIN);

    // The outer mbox's bg only shows at its border/corners — lv_msgbox's header/content/
    // footer are separate child lv_objs that fully cover that area with their own stock
    // theme background (a neutral grey), which is what actually reads as "grey, not
    // white". Recolor each of those directly; they skip the border/radius since the outer
    // mbox already draws those around all of them.
    const Palette& colors = Colors(g_dark_mode);
    lv_obj_t* parts[] = {lv_msgbox_get_header(mbox), lv_msgbox_get_content(mbox), lv_msgbox_get_footer(mbox)};
    for (lv_obj_t* part : parts) {
        if (part == nullptr) continue;
        lv_obj_set_style_bg_color(part, colors.panel, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(part, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_text_color(part, colors.text, LV_PART_MAIN);
        lv_obj_set_style_border_width(part, 0, LV_PART_MAIN);
    }
}

} // namespace theme
