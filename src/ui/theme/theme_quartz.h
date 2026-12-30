// Quartz theme: LVGL default theme recolored to the quartz palette, plus shared styles
// screens/widgets apply explicitly via lv_obj_add_style(obj, theme::XStyle(), ...).
#pragma once

#include <lvgl.h>

namespace theme {

// (Re)initializes the theme and all styles below from the current palette. Safe to call
// again, e.g. on a dark-mode toggle.
void ApplyQuartzTheme(lv_display_t* display, bool dark_mode);

// Screen root background + default text color, no border.
const lv_style_t* ScreenStyle();

// Card/panel look: quartz panel bg + border, 14px radius, no shadow.
const lv_style_t* PanelStyle();

// Flat button/buttonmatrix look: 8px radius, no shadow, no border.
const lv_style_t* FlatButtonStyle();

// lv_msgbox's title/text/button labels don't inherit the theme's default font, so
// German umlauts render as tofu unless this is applied to each part explicitly.
void ApplyMsgboxFont(lv_obj_t* obj);

// lv_msgbox's own container, and its separately-themed header/content/footer children,
// aren't touched by ApplyQuartzTheme's styles above — left to LVGL's stock default theme,
// whose neutral grey "card" background covers the whole box regardless of what the outer
// container is styled to. Call once per popup, after its header/footer exist (i.e. after
// add_title()/add_close_button()/add_footer_button(), which create them lazily) — calling
// it right after lv_msgbox_create() misses whichever of those haven't been added yet.
void StyleMsgbox(lv_obj_t* mbox);

} // namespace theme
