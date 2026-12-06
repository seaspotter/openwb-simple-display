#include "christmas_decor.h"

#include <cmath>
#include <ctime>

#include "config/config_store.h"
#include "ui/theme/images/images.h"
#include "ui/theme/theme_colors.h"
#include "ui/widgets/layout_helpers.h"
#include "util/advent.h"

namespace widgets {
namespace {

// A8 (alpha-only) image, recolored to `color` the same way CreateIconLabel recolors an
// icon-font glyph via its label's text color — see images.h.
lv_obj_t* CreateRecoloredImage(lv_obj_t* parent, const lv_image_dsc_t* src, lv_color_t color) {
    lv_obj_t* img = lv_image_create(parent);
    lv_image_set_src(img, src);
    lv_obj_set_style_image_recolor(img, color, LV_PART_MAIN);
    lv_obj_set_style_image_recolor_opa(img, LV_OPA_COVER, LV_PART_MAIN);
    return img;
}

// Same "don't act on a bogus ~1970 clock before SNTP has synced" guard
// ui/lvgl_port.cpp's dark-mode/sleep schedules use.
util::AdventInfo TodaysAdventInfo() {
    time_t now = time(nullptr);
    struct tm local_tm;
    localtime_r(&now, &local_tm);
    if (local_tm.tm_year < 120) return util::AdventInfo{};
    return util::GetAdventInfo(local_tm.tm_year + 1900, local_tm.tm_mon + 1, local_tm.tm_mday);
}

int CurrentAdventCandleCount() {
    util::AdventInfo info = TodaysAdventInfo();
    return info.active ? info.candle_count : 0;
}

constexpr int kLichterketteBulbCount = 10;
constexpr int kLichterkettePointsPerSegment = 6; // samples per scallop, for a smooth curve

void OnDotOpacityAnim(void* obj, int32_t value) {
    lv_obj_set_style_opa(static_cast<lv_obj_t*>(obj), static_cast<lv_opa_t>(value), LV_PART_MAIN);
}

// img_sleigh_flyover's own width (240px, see images.h) plus slack, used as the off-screen
// parking distance on both ends of the flyover so it's fully clear of the screen — not
// just its left edge — before/after the animated move.
constexpr lv_coord_t kFlyoverParkOffset = 260;
constexpr uint32_t kFlyoverStartDelayMs = 1500; // "a few seconds after charging starts"
constexpr uint32_t kFlyoverDurationMs = 5200; // slower, easier-to-watch crossing
bool g_flyover_in_flight = false;

// Faint: a watermark behind the card's real content, not another illustration competing
// with it — image_opa dims the whole image, separate from recolor_opa (which only
// controls how fully the tint replaces the source's own color).
constexpr lv_opa_t kBackgroundDecorOpa = 40;

void OnFlyoverMove(void* obj, int32_t x) { lv_obj_set_x(static_cast<lv_obj_t*>(obj), x); }

void OnFlyoverDone(lv_anim_t* a) {
    lv_obj_del(static_cast<lv_obj_t*>(a->var));
    g_flyover_in_flight = false;
}

} // namespace

bool IsSeasonalDecorActive() {
    if (!config::Store().Get().seasonal_decorations_enabled) return false;
    return TodaysAdventInfo().active;
}

lv_obj_t* AddCardBackgroundDecor(lv_obj_t* card, lv_obj_t* vertical_anchor) {
    if (!IsSeasonalDecorActive()) return nullptr;
    const theme::Palette& colors = theme::Colors(config::Store().Get().dark_mode);

    lv_obj_t* tree = CreateRecoloredImage(card, &img_pine_tree_bg, colors.pv);
    lv_obj_add_flag(tree, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_remove_flag(tree, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_image_opa(tree, kBackgroundDecorOpa, LV_PART_MAIN);
    // vertical_anchor is already lv_pct(100) wide, so centering on it lands the tree at
    // the card's horizontal center too — same as lv_obj_center(card) would, but without
    // the vertical position drifting between single- and multi-chargepoint layouts (the
    // card's own height isn't fixed; a specific content row's position within it is).
    lv_obj_align_to(tree, vertical_anchor, LV_ALIGN_CENTER, 0, 0);

    // A candle wreath flanking the tree, 2 per side — like a real Adventskranz — one
    // more lit per completed Advent week (1-4). Each side chains outward from the tree
    // (first candle aligned to the tree, second aligned to the first), alternating sides
    // so a partial count (e.g. week 1 or 3) still looks symmetric-ish rather than
    // lopsided.
    lv_obj_t* chain_end[2] = {tree, tree};
    lv_align_t out_align[2] = {LV_ALIGN_OUT_LEFT_MID, LV_ALIGN_OUT_RIGHT_MID};
    constexpr lv_coord_t kCandleGap = 6; // visually separates each candle from its neighbor
    lv_coord_t x_ofs[2] = {-kCandleGap, kCandleGap};
    lv_obj_t* candles_created[4] = {};
    int candles = CurrentAdventCandleCount();
    for (int i = 0; i < candles; ++i) {
        int side = i % 2; // 0=left, 1=right, 2=left, 3=right
        lv_obj_t* candle = CreateRecoloredImage(card, &img_candle_bg, colors.battery);
        lv_obj_add_flag(candle, LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_obj_remove_flag(candle, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_image_opa(candle, kBackgroundDecorOpa, LV_PART_MAIN);
        lv_obj_align_to(candle, chain_end[side], out_align[side], x_ofs[side], 0);
        chain_end[side] = candle;
        candles_created[i] = candle;
    }

    // Drawn first (behind): every other card child (header, status box, stats row...)
    // already exists by the time this runs. Move the cluster to the front of the
    // z-order in reverse creation order, so it ends up as (tree, candle0, candle1, ...)
    // at indices 0..N — all behind the real content, in their original relative order.
    for (int i = candles - 1; i >= 0; --i) lv_obj_move_to_index(candles_created[i], 0);
    lv_obj_move_to_index(tree, 0);

    return tree;
}

void AddLichterketteBackground(lv_obj_t* status_bar) {
    if (!IsSeasonalDecorActive()) return;
    const theme::Palette& colors = theme::Colors(config::Store().Get().dark_mode);
    lv_color_t palette[] = {colors.error, colors.pv, colors.battery, colors.accent};

    // Forces an immediate layout pass so the sizes read below are the bar's real
    // resolved pixel box (status_bar.cpp sizes it lv_pct(100) wide / LV_SIZE_CONTENT
    // tall, both unresolved until a layout pass), now that it's done creating its own
    // brand label/clock/icons.
    lv_obj_update_layout(status_bar);
    lv_coord_t width = lv_obj_get_width(status_bar);
    lv_coord_t height = lv_obj_get_height(status_bar);
    if (width <= 0 || height <= 0) return;

    lv_coord_t sag = height / 3;       // how far each wire scallop dips, scaled to fit
    lv_coord_t bulb_size = height / 3; // inside the bar's existing height — no added row
    // Nudged a few pixels below dead-center — a perfectly centered wire clipped into the
    // status bar's own top-row icons/labels (confirmed against a real device screenshot).
    constexpr lv_coord_t kVerticalNudgeDown = 9;
    lv_coord_t baseline_y = (height - sag) / 2 + kVerticalNudgeDown;

    // Same size as the bar itself, not a new row: drawn *into* the status bar's own
    // background rather than pushing the flow panel/chargepoint card down below it, per
    // the user's call — a background strip, not another box in the layout.
    lv_obj_t* decor = lv_obj_create(status_bar);
    lv_obj_set_style_bg_opa(decor, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(decor, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(decor, 0, LV_PART_MAIN);
    lv_obj_set_size(decor, width, height);
    lv_obj_set_pos(decor, 0, 0);
    lv_obj_remove_flag(decor, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(decor, LV_OBJ_FLAG_IGNORE_LAYOUT);
    // First in z-order (drawn first = behind): the bar's brand label/clock/icons, already
    // created by the time this runs, render on top of it instead of this covering them.
    lv_obj_move_to_index(decor, 0);

    lv_coord_t segment_w = width / kLichterketteBulbCount;

    // Hand-drawn "flat" lichterkette, not an icon/image: a wavy wire sagging between
    // bulbs, like a string of lights draped loosely behind the status bar — matches the
    // user's chosen reference style (flat, no gloss/glow, same no-shadow theme as the
    // rest of the UI). lv_line only draws straight segments, so each scallop is
    // point-sampled from a half-sine to read as a smooth dip.
    static lv_point_precise_t points[kLichterketteBulbCount * kLichterkettePointsPerSegment + 1];
    int point_count = 0;
    for (int seg = 0; seg < kLichterketteBulbCount; ++seg) {
        for (int p = 0; p < kLichterkettePointsPerSegment; ++p) {
            float t = static_cast<float>(p) / kLichterkettePointsPerSegment;
            lv_coord_t x = seg * segment_w + static_cast<lv_coord_t>(t * static_cast<float>(segment_w));
            lv_coord_t y = baseline_y + static_cast<lv_coord_t>(static_cast<float>(sag) * sinf(3.14159265f * t));
            points[point_count++] = {static_cast<lv_value_precise_t>(x), static_cast<lv_value_precise_t>(y)};
        }
    }
    points[point_count++] = {static_cast<lv_value_precise_t>(width), static_cast<lv_value_precise_t>(baseline_y)};

    lv_obj_t* wire = lv_line_create(decor);
    lv_line_set_points(wire, points, point_count);
    lv_obj_set_style_line_width(wire, 2, LV_PART_MAIN);
    lv_obj_set_style_line_color(wire, colors.muted, LV_PART_MAIN);
    // Faint: this sits behind the bar's own clock/icons/brand label, so it reads as a
    // backdrop texture rather than competing with them for attention.
    lv_obj_set_style_line_opa(wire, static_cast<lv_opa_t>(90), LV_PART_MAIN);
    lv_obj_set_style_line_rounded(wire, true, LV_PART_MAIN);
    lv_obj_remove_flag(wire, LV_OBJ_FLAG_CLICKABLE);

    // One bulb per scallop, hung at its lowest point — not evenly spread across the full
    // width independent of the wire, so each light visually belongs to the wire it hangs
    // from rather than floating over it.
    for (int i = 0; i < kLichterketteBulbCount; ++i) {
        lv_coord_t bulb_x = i * segment_w + segment_w / 2 - bulb_size / 2;
        lv_coord_t bulb_y = baseline_y + sag - bulb_size / 2;

        lv_obj_t* bulb = lv_obj_create(decor);
        lv_obj_set_pos(bulb, bulb_x, bulb_y);
        lv_obj_set_size(bulb, bulb_size, bulb_size);
        lv_obj_set_style_radius(bulb, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_set_style_border_width(bulb, 0, LV_PART_MAIN);
        lv_obj_set_style_bg_color(bulb, palette[i % 4], LV_PART_MAIN);
        lv_obj_set_style_bg_opa(bulb, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_remove_flag(bulb, LV_OBJ_FLAG_SCROLLABLE);

        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, bulb);
        // Lower ceiling than the corner decor's candle glow (255) — these sit behind
        // real content (clock/icons/brand label), so even at its brightest a bulb stays
        // translucent rather than fully opaque.
        lv_anim_set_values(&a, 90, 220);
        lv_anim_set_duration(&a, 900);
        lv_anim_set_playback_duration(&a, 900);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
        lv_anim_set_delay(&a, (i * 173) % 1200); // desyncs each bulb's phase
        lv_anim_set_exec_cb(&a, OnDotOpacityAnim);
        lv_anim_start(&a);
    }
}

void TriggerReindeerFlyover() {
    if (!IsSeasonalDecorActive() || g_flyover_in_flight) return;
    g_flyover_in_flight = true;

    const theme::Palette& colors = theme::Colors(config::Store().Get().dark_mode);
    lv_obj_t* group = CreateRecoloredImage(lv_layer_top(), &img_sleigh_flyover, colors.text);
    lv_obj_add_flag(group, LV_OBJ_FLAG_IGNORE_LAYOUT);
    // A fixed band lined up with the chargepoint card's status box (its tinted message
    // box sits at roughly y=210-295 whether it's the single-card layout or a pager tile
    // — confirmed by sampling both), so the sleigh visibly crosses over it instead of
    // the status bar above the card.
    lv_obj_set_y(group, 220);
    // Parked off-screen immediately, rather than left at its default (0,0) — the anim
    // below's exec_cb won't move it until kFlyoverStartDelayMs elapses, and (0,0) would
    // otherwise flash the group at the screen's top-left corner for that whole delay.
    lv_obj_set_x(group, -kFlyoverParkOffset);

    lv_coord_t screen_w = lv_display_get_horizontal_resolution(lv_display_get_default());

    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, group);
    lv_anim_set_values(&anim, -kFlyoverParkOffset, screen_w + kFlyoverParkOffset);
    lv_anim_set_delay(&anim, kFlyoverStartDelayMs);
    lv_anim_set_duration(&anim, kFlyoverDurationMs);
    lv_anim_set_exec_cb(&anim, OnFlyoverMove);
    lv_anim_set_completed_cb(&anim, OnFlyoverDone);
    lv_anim_start(&anim);
}

} // namespace widgets
