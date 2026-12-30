// Light/dark palettes, matching the quartz web theme.
#pragma once

#include <lvgl.h>

namespace theme {

struct Palette {
    lv_color_t bg;
    lv_color_t panel;
    lv_color_t border;
    lv_color_t text;
    lv_color_t muted;
    lv_color_t accent;
    lv_color_t warning;
    lv_color_t error;

    // Semantic energy-flow colors.
    lv_color_t pv;
    lv_color_t grid;
    lv_color_t chargepoint;
    lv_color_t battery;
    lv_color_t car;
    lv_color_t consumer; // "Verbraucher" — other household consumers
};

// lv_color_make() isn't constexpr, so these are runtime-initialized const globals.
//
// bg is 0xe0e4e0, not quartz's web hex 0xf1f2f4: the real panel is RGB565 (LV_COLOR_DEPTH
// 16, see lv_conf.h), which truncates to 5/6/5 bits per channel. 0xf1f2f4's R and B both
// truncate into the same 5-bit bucket while G doesn't, so it renders back as (246,242,246)
// — a visible magenta cast on real hardware despite being correct in the source. 0xe0e4e0
// round-trips through that same truncation to an exactly neutral (230,230,230) — confirmed
// on real hardware to have too little contrast against the white panel at 0xf0f4f0's
// (246,246,246); 230 reads clearly as "gray" next to panel white (255).
inline const Palette kLightPalette = {
    .bg = lv_color_make(0xe0, 0xe4, 0xe0),
    .panel = lv_color_make(0xff, 0xff, 0xff),
    .border = lv_color_make(0xe3, 0xe5, 0xe9),
    .text = lv_color_make(0x1a, 0x1d, 0x24),
    .muted = lv_color_make(0x6b, 0x72, 0x80),
    .accent = lv_color_make(0x25, 0x63, 0xeb),
    .warning = lv_color_make(0xea, 0x58, 0x0c),
    .error = lv_color_make(0xe1, 0x1d, 0x48),
    .pv = lv_color_make(0x1f, 0x9d, 0x55),
    .grid = lv_color_make(0xdc, 0x26, 0x26),
    .chargepoint = lv_color_make(0x25, 0x63, 0xeb),
    .battery = lv_color_make(0xea, 0xb3, 0x08),
    .car = lv_color_make(0x0d, 0x94, 0x88),
    .consumer = lv_color_make(0x7c, 0x3a, 0xed),
};

inline const Palette kDarkPalette = {
    .bg = lv_color_make(0x0a, 0x0b, 0x0d),
    .panel = lv_color_make(0x1f, 0x23, 0x2b),
    .border = lv_color_make(0x34, 0x3a, 0x46),
    .text = lv_color_make(0xe7, 0xe9, 0xee),
    .muted = lv_color_make(0x9a, 0xa0, 0xac),
    .accent = lv_color_make(0x25, 0x63, 0xeb), // stays the same in dark mode
    .warning = lv_color_make(0xfb, 0x92, 0x3c),
    .error = lv_color_make(0xfb, 0x71, 0x85),
    .pv = lv_color_make(0x3e, 0xc7, 0x76),
    .grid = lv_color_make(0xf8, 0x71, 0x71),
    .chargepoint = lv_color_make(0x5b, 0x9b, 0xff),
    .battery = lv_color_make(0xfa, 0xcc, 0x15),
    .car = lv_color_make(0x2d, 0xd4, 0xbf),
    .consumer = lv_color_make(0xa7, 0x8b, 0xfa),
};

// The JC8012P4A1C's "New Panel" LCD cell renders visibly cooler/bluer than the
// 4848S040C's ST7701S panel for the exact same RGB565 values (confirmed side-by-side on
// real hardware, same values, same lighting) — this is the panel's own white point, not a
// color bug, so it's compensated here with a P4-only warmed light palette (semantic
// energy-flow colors untouched; only the neutral bg/panel/border/text/muted tones that
// read as "white"/"gray" are shifted). Starting values, tuned by eye without a color
// meter — expect another pass or two on real hardware to dial in.
//
// Gated separately from ARDUINO_ESP32P4_DEV (which this file still uses below, same as
// every other P4-only feature) because this correction is specific to one physical
// panel's optical properties, not to the chip/layout — a desktop-rendered screenshot of
// this board (sim_screenshot_p4) has no blue cast to compensate for, so applying it there
// just looks like an unexplained amber tint (confirmed: it does). Only the real P4
// firmware env defines OPENWB_P4_WARM_PALETTE.
#ifdef OPENWB_P4_WARM_PALETTE
inline const Palette kLightPaletteP4 = {
    .bg = lv_color_make(0xeb, 0xd3, 0x9e),
    .panel = lv_color_make(0xff, 0xe2, 0xaa),
    .border = lv_color_make(0xed, 0xd6, 0xa4),
    .text = lv_color_make(0x1d, 0x16, 0x08),
    .muted = lv_color_make(0x7f, 0x65, 0x40),
    // Darkened and shifted further toward cyan-blue (hue ~214° vs the shared 0x2563eb's
    // ~221°) — still too bright/vivid on this panel even after the first dimming pass, and
    // at the old hue it also read as near-indistinguishable from consumer's violet below.
    // Lower luminance here plus a lighter, more magenta-shifted consumer gives both a hue
    // *and* a brightness cue apart, instead of relying on hue alone.
    .accent = lv_color_make(0x1e, 0x50, 0x91),
    .warning = lv_color_make(0xea, 0x58, 0x0c),
    .error = lv_color_make(0xe1, 0x1d, 0x48),
    .pv = lv_color_make(0x1f, 0x9d, 0x55),
    .grid = lv_color_make(0xdc, 0x26, 0x26),
    .chargepoint = lv_color_make(0x1e, 0x50, 0x91),
    .battery = lv_color_make(0xea, 0xb3, 0x08),
    .car = lv_color_make(0x0d, 0x94, 0x88),
    // Shifted toward magenta (hue ~281° vs the shared 0x7c3aed's ~262°) and lightened, so
    // it's clearly apart from accent/chargepoint above in both hue and brightness.
    .consumer = lv_color_make(0x96, 0x28, 0xc8),
};
#endif

inline const Palette& Colors(bool dark_mode) {
#ifdef OPENWB_P4_WARM_PALETTE
    if (!dark_mode) return kLightPaletteP4;
#endif
    return dark_mode ? kDarkPalette : kLightPalette;
}

inline constexpr lv_coord_t kRadiusSmall = 8;
inline constexpr lv_coord_t kRadiusLarge = 14;

} // namespace theme
