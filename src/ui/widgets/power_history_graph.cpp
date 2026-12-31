#include "power_history_graph.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>

#include "config/config_store.h"
#include "ui/theme/fonts/fonts.h"
#include "ui/theme/theme_colors.h"
#include "ui/theme/theme_quartz.h"
#include "ui/widgets/layout_helpers.h"

namespace widgets {
namespace {

// Never shrinks the Y axis below this span even if every series is sitting at/near
// zero (e.g. just after boot, or a quiet day) — otherwise the axis would zoom in on
// noise.
constexpr int32_t kMinAxisSpanW = 1000;
// Headroom above/below the tightest-fitting span so a line never touches the chart's
// own top/bottom edge. Kept very small — this stacks with ComputeNiceAxisRange's own
// rounding outward to a "nice" tick step (which, with only kYAxisTickCount=5 ticks, can
// itself add close to a full step's worth of padding on each side whenever the data
// doesn't already land on a nice boundary), so very little margin is needed here on top
// of that before the axis starts looking flatter than the data actually needs.
constexpr float kAxisMarginFactor = 0.02f;
// Matches y_scale's own lv_scale_set_total_tick_count below — kept as one named constant
// since ComputeNiceAxisRange's whole point is picking a step that divides evenly into
// exactly this many ticks.
constexpr int32_t kYAxisTickCount = 5;

// "Nice round number" (Heckbert, "Nice Numbers for Graph Labels", 1990): the smallest
// value of the form {1, 2, 5} x 10^n that is >= `value` (round_result = false), or the
// closest such value to `value` (round_result = true).
float NiceNum(float value, bool round_result) {
    if (value <= 0.0f) return 1.0f;
    float exponent = std::floor(std::log10(value));
    float fraction = value / std::pow(10.0f, exponent);
    float nice_fraction;
    if (round_result) {
        if (fraction < 1.5f) nice_fraction = 1.0f;
        else if (fraction < 3.0f) nice_fraction = 2.0f;
        else if (fraction < 7.0f) nice_fraction = 5.0f;
        else nice_fraction = 10.0f;
    } else {
        if (fraction <= 1.0f) nice_fraction = 1.0f;
        else if (fraction <= 2.0f) nice_fraction = 2.0f;
        else if (fraction <= 5.0f) nice_fraction = 5.0f;
        else nice_fraction = 10.0f;
    }
    return nice_fraction * std::pow(10.0f, exponent);
}

// Picks axis_min/axis_max (clean round numbers — e.g. not "1802"/"-440") and the actual
// tick count lv_scale should draw between them, each exactly `step` apart (that's all
// lv_scale does — it has no concept of "nice" values of its own). axis_min <= data_min
// and axis_max >= data_max always, via floor/ceil to the chosen step directly (the
// standard "nice axis" construction — see Heckbert, "Nice Numbers for Graph Labels",
// 1990) rather than by forcing axis_max = axis_min + step*(target_tick_count-1) and
// re-widening the step itself whenever that falls short: widening the step to cover a
// span that was only a little too big for it, instead of just drawing one extra tick at
// the existing step, was overshooting the resulting range far more than the data needed
// (e.g. a span wanting ~5 ticks at a step of 2000 could jump all the way to a step of
// 5000 rather than a 6th or 7th tick at 2000). out_tick_count is therefore a result, not
// an input — usually close to target_tick_count but not necessarily equal to it.
// A single shared step rounds data_min/data_max outward independently (floor/ceil), so
// whichever side doesn't happen to sit near one of that step's own boundaries can still
// end up overshot by nearly a full step — e.g. step 2000 rounding a data_min of -2000
// itself down to -4000, even though the other side rounds tightly. Past this much
// overshoot on either side, that side falls back to rounding to the nearest multiple of
// kMaxAxisSlackW itself instead of the shared (coarser) step — still a clean round
// number, just a finer one, so the axis never pads a side by more than this.
constexpr float kMaxAxisSlackW = 500.0f;

void ComputeNiceAxisRange(float data_min, float data_max, int32_t target_tick_count, int32_t* out_min,
                           int32_t* out_max, int32_t* out_tick_count) {
    float step = NiceNum((data_max - data_min) / static_cast<float>(target_tick_count - 1), true);
    int32_t istep = std::max<int32_t>(1, static_cast<int32_t>(step));
    int32_t axis_min = static_cast<int32_t>(std::floor(data_min / istep)) * istep;
    int32_t axis_max = static_cast<int32_t>(std::ceil(data_max / istep)) * istep;
    if (axis_max == axis_min) axis_max += istep; // data_min == data_max: still need a span

    bool slack_capped = false;
    if (data_min - static_cast<float>(axis_min) > kMaxAxisSlackW) {
        axis_min = static_cast<int32_t>(std::floor(data_min / kMaxAxisSlackW)) * static_cast<int32_t>(kMaxAxisSlackW);
        slack_capped = true;
    }
    if (static_cast<float>(axis_max) - data_max > kMaxAxisSlackW) {
        axis_max = static_cast<int32_t>(std::ceil(data_max / kMaxAxisSlackW)) * static_cast<int32_t>(kMaxAxisSlackW);
        slack_capped = true;
    }

    *out_min = axis_min;
    *out_max = axis_max;
    // Once either side falls back to the finer kMaxAxisSlackW rounding, the two bounds
    // are no longer necessarily a clean multiple of ONE shared step apart — asking
    // lv_scale for the original tick_count (an even division of the now-uneven span)
    // still lands on reasonable, if not perfectly round, intermediate labels.
    *out_tick_count = slack_capped ? target_tick_count : (axis_max - axis_min) / istep + 1;
}

// Candidate tick spacings for the X (time) axis, in seconds — clock-friendly chunks
// rather than a continuous decade scale like NiceNum above, since time doesn't subdivide
// in powers of ten. Picks the smallest that keeps the tick count at or below `max_ticks`,
// so a short live window shows a tick close to every 5-10 minutes while a longer one
// coarsens automatically instead of crowding the axis.
uint32_t PickNiceTimeStepS(float span_s, uint32_t max_ticks) {
    static constexpr uint32_t kNiceStepsS[] = {60,   300,   600,   900,   1200,  1800,
                                                3600, 7200,  10800, 21600, 43200, 86400};
    for (uint32_t step : kNiceStepsS) {
        if (span_s / static_cast<float>(step) <= static_cast<float>(max_ticks - 1)) return step;
    }
    return kNiceStepsS[(sizeof(kNiceStepsS) / sizeof(kNiceStepsS[0])) - 1];
}

// Vehicle/EV lines use 3 extra categorical hues not already claimed by this project's own
// semantic series colors (pv=green, grid=red, battery=amber, chargepoint=blue,
// house=grey, consumer=violet) — picked from Anthropic's internal dataviz skill's
// validated 8-hue categorical theme: orange/aqua/magenta are the 3 of its 8 slots that
// don't collide with any of those. Cycles if more than 3 vehicles ever report data at once
// (uncommon — most installs have far fewer configured vehicles than this project's own
// kMaxVehicles, which only exists as an upper bound matching chargepoint capacity).
lv_color_t VehicleSeriesColor(uint8_t index, bool dark_mode) {
    struct Rgb {
        uint8_t r, g, b;
    };
    static constexpr Rgb kLight[3] = {{0xf4, 0x72, 0x30}, {0x00, 0xb8, 0x94}, {0xee, 0x7f, 0xac}};
    static constexpr Rgb kDark[3] = {{0xe7, 0x66, 0x24}, {0x00, 0xa8, 0x88}, {0xe2, 0x4d, 0x8b}};
    const Rgb& c = (dark_mode ? kDark : kLight)[index % 3];
    return lv_color_make(c.r, c.g, c.b);
}

// LVGL's chart widget (LV_CHART_TYPE_LINE) only ever draws lines and point bullets —
// there is no built-in area fill under a line series (confirmed against its own
// draw_series_line in lv_chart.c: it has no concept of a baseline at all). Filling the
// area under each power-flow line, like quartz's own HistoryChart.vue, means drawing it
// by hand. g_fill_* below is the per-series data DrawSeriesFillAreasCb needs at draw
// time, written by SetPowerHistorySamples (values) and OnLegendEntryClicked (hidden) —
// file-scope rather than per-handle: this file only ever has one chart on screen at
// once (same reasoning as SetPowerHistorySamples' own "static" locals below), and a
// draw event callback's user_data would anyway have the same lifetime problem
// CreatePowerHistoryGraph's own handles have (it's still being built, not yet at its
// final, caller-owned address, when the callback is wired up).
int32_t g_fill_values[kPowerGraphSeriesCount][kPowerGraphMaxPoints];
lv_color_t g_fill_colors[kPowerGraphSeriesCount];
bool g_fill_hidden[kPowerGraphSeriesCount];
uint32_t g_fill_point_count = 0;
int32_t g_fill_axis_min = -kMinAxisSpanW / 2;
int32_t g_fill_axis_max = kMinAxisSpanW / 2;

// Opacity of the area under each line, as a fraction of that series' own line color —
// low enough that two overlapping fills (e.g. PV and Netz both sitting near zero) don't
// turn into a solid wall of color. Roughly matches quartz's own HistoryChart.vue
// (backgroundColor alpha 0.12-0.18).
constexpr lv_opa_t kFillAreaOpa = 42;

// Hooked on h.chart's LV_EVENT_DRAW_MAIN_BEGIN, which LVGL always sends before the
// chart's own class handler draws its lines on LV_EVENT_DRAW_MAIN (see lv_refr.c:
// DRAW_MAIN_BEGIN -> DRAW_MAIN -> DRAW_MAIN_END for every widget) — so this paints each
// series' fill first, and the crisp line renders on top of it afterward, not the other
// way around. Geometry (pad/border/content box, x/y mapping) mirrors lv_chart.c's own
// draw_series_line exactly, using only its public getters, so the fill lines up with the
// chart's own lines pixel-for-pixel without reaching into any private LVGL struct.
void DrawSeriesFillAreasCb(lv_event_t* e) {
    if (g_fill_point_count < 2) return;
    lv_obj_t* chart = lv_event_get_target_obj(e);
    lv_layer_t* layer = lv_event_get_layer(e);

    lv_area_t coords;
    lv_obj_get_coords(chart, &coords);
    int32_t border_width = lv_obj_get_style_border_width(chart, LV_PART_MAIN);
    int32_t pad_left = lv_obj_get_style_pad_left(chart, LV_PART_MAIN) + border_width;
    int32_t pad_top = lv_obj_get_style_pad_top(chart, LV_PART_MAIN) + border_width;
    int32_t w = lv_obj_get_content_width(chart);
    int32_t h = lv_obj_get_content_height(chart);
    int32_t x_ofs = coords.x1 + pad_left - lv_obj_get_scroll_left(chart);
    int32_t y_ofs = coords.y1 + pad_top - lv_obj_get_scroll_top(chart);

    // The area fills toward zero, not toward the chart's own floor — the natural
    // baseline for power flows that can go negative (e.g. grid export). lv_map clamps
    // its output to the given range, so if 0 sits outside the current axis range this
    // just lands on whichever edge is closer, extending the fill to that edge instead.
    int32_t baseline_y = lv_map(0, g_fill_axis_min, g_fill_axis_max, y_ofs + h, y_ofs);

    lv_draw_triangle_dsc_t tri;
    lv_draw_triangle_dsc_init(&tri);
    tri.base.layer = layer;

    for (uint8_t s = 0; s < kPowerGraphSeriesCount; ++s) {
        if (g_fill_hidden[s]) continue;
        tri.color = g_fill_colors[s];
        tri.opa = kFillAreaOpa;
        for (uint32_t i = 0; i + 1 < g_fill_point_count; ++i) {
            int32_t v0 = g_fill_values[s][i];
            int32_t v1 = g_fill_values[s][i + 1];
            if (v0 == LV_CHART_POINT_NONE || v1 == LV_CHART_POINT_NONE) continue;
            int32_t x0 = x_ofs + static_cast<int32_t>((static_cast<int64_t>(w) * i) / (g_fill_point_count - 1));
            int32_t x1 = x_ofs + static_cast<int32_t>((static_cast<int64_t>(w) * (i + 1)) / (g_fill_point_count - 1));
            int32_t y0 = lv_map(v0, g_fill_axis_min, g_fill_axis_max, y_ofs + h, y_ofs);
            int32_t y1 = lv_map(v1, g_fill_axis_min, g_fill_axis_max, y_ofs + h, y_ofs);

            // The quad between this segment's two points and the baseline, as two
            // triangles — lv_draw_triangle is the only filled-shape primitive LVGL's
            // software renderer offers here (no general polygon fill).
            tri.p[0].x = x0;
            tri.p[0].y = y0;
            tri.p[1].x = x1;
            tri.p[1].y = y1;
            tri.p[2].x = x1;
            tri.p[2].y = baseline_y;
            lv_draw_triangle(layer, &tri);

            tri.p[1].x = x1;
            tri.p[1].y = baseline_y;
            tri.p[2].x = x0;
            tri.p[2].y = baseline_y;
            lv_draw_triangle(layer, &tri);
        }
    }
}

// Per-legend-entry click state: tapping a legend dot/label shows or hides that one series
// on the chart, like most charting libraries' legends. Heap-allocated (lv_malloc) because
// the number of entries is caller-supplied and each needs its own {chart, series} pair to
// act on — freed via its own entry's LV_EVENT_DELETE, the usual LVGL self-cleanup pattern.
struct LegendToggleContext {
    lv_obj_t* chart;
    lv_chart_series_t* series;
    lv_obj_t* dot;
    lv_obj_t* label;
    lv_color_t color;
    lv_color_t muted_color;
    bool hidden;
    // Index into g_fill_hidden (see DrawSeriesFillAreasCb) for the kPowerGraphSeriesCount
    // power-flow entries this legend toggles; -1 for every other legend entry (SoC lines),
    // which don't have an area fill to hide.
    int8_t fill_index;
};

void OnLegendEntryClicked(lv_event_t* e) {
    auto* ctx = static_cast<LegendToggleContext*>(lv_event_get_user_data(e));
    ctx->hidden = !ctx->hidden;
    lv_chart_hide_series(ctx->chart, ctx->series, ctx->hidden);
    lv_obj_set_style_bg_color(ctx->dot, ctx->hidden ? ctx->muted_color : ctx->color, LV_PART_MAIN);
    lv_obj_set_style_text_opa(ctx->label, ctx->hidden ? LV_OPA_50 : LV_OPA_COVER, LV_PART_MAIN);
    if (ctx->fill_index >= 0) g_fill_hidden[ctx->fill_index] = ctx->hidden;
}

void OnLegendEntryDeleted(lv_event_t* e) {
    auto* ctx = static_cast<LegendToggleContext*>(lv_event_get_user_data(e));
    lv_free(ctx);
}

// Wires up one legend dot+label as a show/hide toggle for `series` — shared by the
// power-flow legend loop and the standalone "Akku %" entry below. `fill_index` is the
// power-flow series' slot in g_fill_hidden, or -1 for every other legend entry — see
// LegendToggleContext's own comment.
void MakeLegendEntryToggleable(lv_obj_t* entry, lv_obj_t* dot, lv_obj_t* label, lv_obj_t* chart,
                                lv_chart_series_t* series, lv_color_t color, lv_color_t muted_color,
                                int8_t fill_index = -1) {
    auto* ctx = static_cast<LegendToggleContext*>(lv_malloc(sizeof(LegendToggleContext)));
    *ctx = LegendToggleContext{chart, series, dot, label, color, muted_color, false, fill_index};
    lv_obj_add_flag(entry, LV_OBJ_FLAG_CLICKABLE);
    // A dot plus a short 11px label is a small target on its own — real padding (grows
    // the entry's own box, unlike ext_click_area's invisible margin) plus a generous extra
    // margin makes the whole entry comfortably tappable, not just its tightest pixels.
    lv_obj_set_style_pad_all(entry, 6, LV_PART_MAIN);
    lv_obj_set_ext_click_area(entry, 10);
    // Visual confirmation that a tap landed, since otherwise the only feedback is a line
    // vanishing from the chart behind it, easy to miss.
    lv_obj_set_style_radius(entry, 6, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(entry, LV_OPA_20, LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_add_event_cb(entry, OnLegendEntryClicked, LV_EVENT_CLICKED, ctx);
    lv_obj_add_event_cb(entry, OnLegendEntryDeleted, LV_EVENT_DELETE, ctx);
}

lv_obj_t* CreateLegendDot(lv_obj_t* parent, lv_color_t color) {
    lv_obj_t* dot = lv_obj_create(parent);
    lv_obj_set_size(dot, 9, 9);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(dot, color, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(dot, 0, LV_PART_MAIN);
    lv_obj_remove_flag(dot, LV_OBJ_FLAG_SCROLLABLE);
    // Plain objects are clickable by default (unlike labels) — cleared so a tap always
    // resolves to the legend entry row around it, never gets caught by the dot itself
    // (which has no handler of its own to act on it).
    lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
    return dot;
}

lv_obj_t* CreateNavButton(lv_obj_t* parent, const char* text, lv_event_cb_t on_tap, void* user_data) {
    lv_obj_t* btn = lv_button_create(parent);
    lv_obj_add_style(btn, theme::FlatButtonStyle(), LV_PART_MAIN);
    lv_obj_set_ext_click_area(btn, 10);
    lv_label_set_text(lv_label_create(btn), text);
    lv_obj_add_event_cb(btn, on_tap, LV_EVENT_CLICKED, user_data);
    return btn;
}

} // namespace

PowerHistoryGraphHandles CreatePowerHistoryGraph(lv_obj_t* parent, const lv_color_t* colors,
                                                  const char* const* labels, uint8_t count, lv_color_t soc_color,
                                                  uint32_t max_point_count, lv_event_cb_t on_mode_tap,
                                                  lv_event_cb_t on_prev_day_tap, lv_event_cb_t on_next_day_tap,
                                                  lv_event_cb_t on_today_tap, void* user_data) {
    if (count > kPowerGraphSeriesCount) count = kPowerGraphSeriesCount;
    const theme::Palette& theme_colors = theme::Colors(config::Store().Get().dark_mode);
    PowerHistoryGraphHandles h;

    lv_obj_t* panel = lv_obj_create(parent);
    lv_obj_add_style(panel, theme::PanelStyle(), LV_PART_MAIN);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(panel, 14, LV_PART_MAIN);
    lv_obj_set_style_pad_row(panel, 6, LV_PART_MAIN);
    lv_obj_set_width(panel, lv_pct(100));
    lv_obj_set_style_min_height(panel, 120, LV_PART_MAIN);
    lv_obj_set_flex_grow(panel, 1);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

    // Header row: mode badge + (currently always-hidden) day-nav buttons on the left,
    // legend on the right — one row, not two, so the legend doesn't eat its own full-width
    // line below.
    lv_obj_t* header = lv_obj_create(panel);
    lv_obj_remove_style_all(header);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_width(header, lv_pct(100));
    lv_obj_set_height(header, LV_SIZE_CONTENT);
    lv_obj_remove_flag(header, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* mode_group = CreateGroupRow(header, LV_FLEX_ALIGN_START, 10);
    // Plain label, not a button: with day mode currently disabled (see
    // OnGraphModeTapped's comment in screen_status.cpp) there's nothing left to toggle,
    // so this no longer takes taps — a button-styled "Live" badge that did nothing when
    // tapped was confusing. on_mode_tap/user_data are kept as parameters (unused here) so
    // this can go back to being a real toggle without an API change once day mode is.
    (void)on_mode_tap;
    h.mode_label = lv_label_create(mode_group);
    lv_obj_set_style_text_font(h.mode_label, &font_sans_14_bold, LV_PART_MAIN);
    lv_label_set_text(h.mode_label, "Live");

    h.prev_button = CreateNavButton(mode_group, "<", on_prev_day_tap, user_data);
    h.today_button = CreateNavButton(mode_group, "Heute", on_today_tap, user_data);
    h.next_button = CreateNavButton(mode_group, ">", on_next_day_tap, user_data);

    // Legend — built empty here (so it still sits in the header row, right of mode_group,
    // per the flex order above) and populated further down once the chart's series exist,
    // since each entry needs a series to show/hide when tapped.
    lv_obj_t* legend = CreateGroupRow(header, LV_FLEX_ALIGN_END, 16);

    // Body: either the chart+axes group, or (while a day is loading) a plain
    // placeholder — they share the same flex-grow slot and are shown/hidden together,
    // never both at once.
    lv_obj_t* body = lv_obj_create(panel);
    lv_obj_remove_style_all(body);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_width(body, lv_pct(100));
    lv_obj_set_flex_grow(body, 1);
    lv_obj_remove_flag(body, LV_OBJ_FLAG_SCROLLABLE);
    // Without this, y_scale's bottom-most tick label (inset from chart_row's own bottom
    // edge by its pad_ver below, but still close to it) and x_scale's first tick label
    // right underneath render close enough to visually collide in that corner.
    lv_obj_set_style_pad_row(body, 10, LV_PART_MAIN);

    // y_scale (fixed width) + chart (fills the rest), side by side.
    lv_obj_t* chart_row = lv_obj_create(body);
    lv_obj_remove_style_all(chart_row);
    lv_obj_set_flex_flow(chart_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_width(chart_row, lv_pct(100));
    lv_obj_set_flex_grow(chart_row, 1);
    lv_obj_remove_flag(chart_row, LV_OBJ_FLAG_SCROLLABLE);
    // Breathing room between the chart and each axis beside it — without this, y_scale/
    // soc_scale's tick labels sit right against the chart's own plot area.
    lv_obj_set_style_pad_column(chart_row, 6, LV_PART_MAIN);

    constexpr int32_t kYScaleWidth = 56;
    h.y_scale = lv_scale_create(chart_row);
    lv_obj_set_size(h.y_scale, kYScaleWidth, lv_pct(100));
    lv_scale_set_mode(h.y_scale, LV_SCALE_MODE_VERTICAL_LEFT);
    lv_scale_set_total_tick_count(h.y_scale, kYAxisTickCount);
    lv_scale_set_major_tick_every(h.y_scale, 1);
    lv_obj_set_style_text_font(h.y_scale, &font_sans_11, LV_PART_MAIN);
    lv_obj_set_style_text_color(h.y_scale, theme_colors.muted, LV_PART_MAIN);
    lv_obj_set_style_line_color(h.y_scale, theme_colors.border, LV_PART_MAIN);
    lv_obj_set_style_line_color(h.y_scale, theme_colors.border, LV_PART_INDICATOR);
    lv_obj_set_style_border_width(h.y_scale, 0, LV_PART_MAIN);
    // The top/bottom tick labels sit exactly at the scale's own edge by default, clipping
    // against the panel's edge above/below it — a few pixels of inset keeps them readable.
    lv_obj_set_style_pad_ver(h.y_scale, 8, LV_PART_MAIN);

    h.chart = lv_chart_create(chart_row);
    lv_obj_set_height(h.chart, lv_pct(100));
    lv_obj_set_flex_grow(h.chart, 1);
    lv_obj_set_style_pad_all(h.chart, 4, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(h.chart, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(h.chart, 0, LV_PART_MAIN);
    lv_obj_set_style_line_color(h.chart, theme_colors.border, LV_PART_MAIN); // div lines
    lv_obj_set_style_line_width(h.chart, 2, LV_PART_ITEMS);                 // series lines
    lv_obj_set_style_size(h.chart, 0, 0, LV_PART_INDICATOR);                // no point bullets
    lv_obj_remove_flag(h.chart, LV_OBJ_FLAG_SCROLLABLE);

    // soc_chart's own axis range (set once below, right after it's created) is a fixed
    // 0-100% — unlike y_scale, this never needs updating on refresh.
    h.soc_scale = lv_scale_create(chart_row);
    lv_obj_set_size(h.soc_scale, kYScaleWidth, lv_pct(100));
    lv_scale_set_mode(h.soc_scale, LV_SCALE_MODE_VERTICAL_RIGHT);
    lv_scale_set_total_tick_count(h.soc_scale, kYAxisTickCount);
    lv_scale_set_major_tick_every(h.soc_scale, 1);
    lv_scale_set_range(h.soc_scale, 0, 100);
    lv_obj_set_style_text_font(h.soc_scale, &font_sans_11, LV_PART_MAIN);
    lv_obj_set_style_text_color(h.soc_scale, theme_colors.muted, LV_PART_MAIN);
    lv_obj_set_style_line_color(h.soc_scale, theme_colors.border, LV_PART_MAIN);
    lv_obj_set_style_line_color(h.soc_scale, theme_colors.border, LV_PART_INDICATOR);
    lv_obj_set_style_border_width(h.soc_scale, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(h.soc_scale, 8, LV_PART_MAIN); // matches y_scale's own inset

    // Real clock-time labels, set per refresh by SetPowerHistorySamples — this scale's own
    // numeric range is meaningless (text_src overrides what's drawn), so it's left at
    // lv_scale's default. pad_left shifts its ticks to start under the chart rather than
    // under y_scale, which sits to its left in chart_row above.
    constexpr int32_t kXScaleHeight = 34;
    h.x_scale = lv_scale_create(body);
    lv_obj_set_size(h.x_scale, lv_pct(100), kXScaleHeight);
    lv_scale_set_mode(h.x_scale, LV_SCALE_MODE_HORIZONTAL_BOTTOM);
    // Overridden every refresh by SetPowerHistorySamples once real data exists (see
    // PickNiceTimeStepS) — this initial value only matters before the first sample arrives.
    lv_scale_set_total_tick_count(h.x_scale, kPowerGraphMaxTimeTicks);
    lv_scale_set_major_tick_every(h.x_scale, 1);
    // Counter-intuitively, LVGL's HORIZONTAL_BOTTOM scale mode reads pad_right (not
    // pad_left) for where its *first* tick starts — pad_left there only insets the *last*
    // tick from the right edge instead (see scale_get_tick_points in lv_scale.c: the
    // HORIZONTAL_BOTTOM branch's x_ofs uses pad_right, unlike HORIZONTAL_TOP's, which uses
    // pad_left as you'd expect). Using pad_left here left tick 0 sitting at this object's
    // own x1 — directly under y_scale's column — clipping its label against/into y_scale's
    // own bottom-most tick label.
    lv_obj_set_style_pad_right(h.x_scale, kYScaleWidth, LV_PART_MAIN);
    // Inset for the *last* tick (see comment above — pad_left is what positions it here)
    // matching soc_scale's own width on the chart's right, the same way pad_right above
    // matches y_scale's width on its left — otherwise the last tick would land under
    // soc_scale instead of under the chart's own (now narrower) right edge.
    lv_obj_set_style_pad_left(h.x_scale, kYScaleWidth, LV_PART_MAIN);
    lv_obj_set_style_text_font(h.x_scale, &font_sans_11, LV_PART_MAIN);
    lv_obj_set_style_text_color(h.x_scale, theme_colors.muted, LV_PART_MAIN);
    lv_obj_set_style_line_color(h.x_scale, theme_colors.border, LV_PART_MAIN);
    lv_obj_set_style_line_color(h.x_scale, theme_colors.border, LV_PART_INDICATOR);
    lv_obj_set_style_border_width(h.x_scale, 0, LV_PART_MAIN);

    lv_chart_set_type(h.chart, LV_CHART_TYPE_LINE);
    lv_chart_set_point_count(h.chart, max_point_count);
    lv_chart_set_div_line_count(h.chart, 3, 0); // horizontal only — there's no real x axis to grid against

    for (uint8_t i = 0; i < count; ++i) {
        lv_chart_series_t* ser = lv_chart_add_series(h.chart, colors[i], LV_CHART_AXIS_PRIMARY_Y);
        lv_chart_set_all_values(h.chart, ser, LV_CHART_POINT_NONE); // empty until real samples arrive
        h.series[i] = ser;
        g_fill_colors[i] = colors[i];
        g_fill_hidden[i] = false;
    }
    // Nothing to fill until SetPowerHistorySamples runs for the first time — matters
    // when a screen is rebuilt (e.g. dark-mode toggle) and this file-scope state still
    // holds the previous instance's last values otherwise.
    g_fill_point_count = 0;
    g_fill_axis_min = -kMinAxisSpanW / 2;
    g_fill_axis_max = kMinAxisSpanW / 2;
    lv_obj_add_event_cb(h.chart, DrawSeriesFillAreasCb, LV_EVENT_DRAW_MAIN_BEGIN, nullptr);
    lv_chart_set_axis_range(h.chart, LV_CHART_AXIS_PRIMARY_Y, -kMinAxisSpanW / 2, kMinAxisSpanW / 2);
    lv_scale_set_range(h.y_scale, -kMinAxisSpanW / 2, kMinAxisSpanW / 2);

    // Percentage lines (battery + vehicle SoC) live on their own fully transparent chart,
    // dashed, stacked on top of h.chart's own plot area — see PowerHistoryGraphHandles::
    // soc_chart's doc comment for why a second chart rather than a second series. Parented
    // to h.chart itself (not chart_row) so a plain 100%-sized child automatically lands
    // inside h.chart's own padded content box, matching its plotting frame pixel-for-pixel
    // — LVGL draws children after/on top of their parent's own drawing, so this renders
    // above h.chart's lines without any special z-order handling.
    bool dark_mode = config::Store().Get().dark_mode;
    h.soc_chart = lv_chart_create(h.chart);
    lv_obj_set_size(h.soc_chart, lv_pct(100), lv_pct(100));
    lv_obj_set_style_pad_all(h.soc_chart, 0, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(h.soc_chart, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(h.soc_chart, 0, LV_PART_MAIN);
    lv_obj_set_style_size(h.soc_chart, 0, 0, LV_PART_INDICATOR); // no point bullets
    lv_obj_set_style_line_width(h.soc_chart, 2, LV_PART_ITEMS);
    lv_obj_set_style_line_dash_width(h.soc_chart, 6, LV_PART_ITEMS);
    lv_obj_set_style_line_dash_gap(h.soc_chart, 4, LV_PART_ITEMS);
    lv_obj_remove_flag(h.soc_chart, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(h.soc_chart, LV_OBJ_FLAG_CLICKABLE);
    lv_chart_set_type(h.soc_chart, LV_CHART_TYPE_LINE);
    lv_chart_set_div_line_count(h.soc_chart, 0, 0); // h.chart already draws the shared grid
    lv_chart_set_point_count(h.soc_chart, max_point_count);
    // Fixed 0-100 range, not autoscaled with the power series above — it's a percentage,
    // a different physical quantity entirely, and always has the same natural range.
    lv_chart_set_axis_range(h.soc_chart, LV_CHART_AXIS_PRIMARY_Y, 0, 100);

    h.soc_series = lv_chart_add_series(h.soc_chart, soc_color, LV_CHART_AXIS_PRIMARY_Y);
    lv_chart_set_all_values(h.soc_chart, h.soc_series, LV_CHART_POINT_NONE);
    for (uint8_t i = 0; i < openwb::GraphSample::kMaxVehicles; ++i) {
        lv_chart_series_t* ser =
            lv_chart_add_series(h.soc_chart, VehicleSeriesColor(i, dark_mode), LV_CHART_AXIS_PRIMARY_Y);
        lv_chart_set_all_values(h.soc_chart, ser, LV_CHART_POINT_NONE);
        h.vehicle_series[i] = ser;
    }

    // Now that the series exist, fill in the legend (built empty, above) — tapping an
    // entry shows/hides that one series on the chart.
    for (uint8_t i = 0; i < count; ++i) {
        lv_obj_t* entry = CreateGroupRow(legend, LV_FLEX_ALIGN_START, 5);
        lv_obj_t* dot = CreateLegendDot(entry, colors[i]);
        lv_obj_t* label = lv_label_create(entry);
        lv_label_set_text(label, labels[i]);
        lv_obj_set_style_text_font(label, &font_sans_11, LV_PART_MAIN);
        lv_obj_set_style_text_color(label, theme_colors.muted, LV_PART_MAIN);
        MakeLegendEntryToggleable(entry, dot, label, h.chart, h.series[i], colors[i], theme_colors.muted, i);
    }
    {
        lv_obj_t* entry = CreateGroupRow(legend, LV_FLEX_ALIGN_START, 5);
        lv_obj_t* dot = CreateLegendDot(entry, soc_color);
        lv_obj_t* label = lv_label_create(entry);
        lv_label_set_text(label, "Speicher-SoC");
        lv_obj_set_style_text_font(label, &font_sans_11, LV_PART_MAIN);
        lv_obj_set_style_text_color(label, theme_colors.muted, LV_PART_MAIN);
        MakeLegendEntryToggleable(entry, dot, label, h.soc_chart, h.soc_series, soc_color, theme_colors.muted);
    }

    // Vehicle SoC legend entries start hidden — SetPowerHistorySamples only shows one once
    // that EV index actually reports real data, so installs with 0-1 vehicles don't carry
    // kMaxVehicles always-visible "no data" entries cluttering the legend.
    static const char* const kVehicleLabels[openwb::GraphSample::kMaxVehicles] = {
        "Fahrzeug 1", "Fahrzeug 2", "Fahrzeug 3", "Fahrzeug 4", "Fahrzeug 5", "Fahrzeug 6",
    };
    for (uint8_t i = 0; i < openwb::GraphSample::kMaxVehicles; ++i) {
        lv_color_t color = VehicleSeriesColor(i, dark_mode);
        lv_obj_t* entry = CreateGroupRow(legend, LV_FLEX_ALIGN_START, 5);
        lv_obj_t* dot = CreateLegendDot(entry, color);
        lv_obj_t* label = lv_label_create(entry);
        lv_label_set_text(label, kVehicleLabels[i]);
        lv_obj_set_style_text_font(label, &font_sans_11, LV_PART_MAIN);
        lv_obj_set_style_text_color(label, theme_colors.muted, LV_PART_MAIN);
        MakeLegendEntryToggleable(entry, dot, label, h.soc_chart, h.vehicle_series[i], color, theme_colors.muted);
        lv_obj_add_flag(entry, LV_OBJ_FLAG_HIDDEN);
        h.vehicle_legend_entries[i] = entry;
        h.vehicle_legend_labels[i] = label;
    }

    h.loading_label = lv_label_create(panel);
    lv_label_set_text(h.loading_label, "Lädt...");
    lv_obj_set_style_text_color(h.loading_label, theme_colors.muted, LV_PART_MAIN);
    lv_obj_set_width(h.loading_label, lv_pct(100));
    lv_obj_set_flex_grow(h.loading_label, 1);
    lv_obj_set_style_text_align(h.loading_label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_add_flag(h.loading_label, LV_OBJ_FLAG_HIDDEN);

    return h;
}

void UpdatePowerHistoryGraphHeader(const PowerHistoryGraphHandles& handles, const char* mode_text, bool show_nav,
                                   bool show_today_button, bool is_loading) {
    lv_label_set_text(handles.mode_label, mode_text);

    auto set_hidden = [](lv_obj_t* obj, bool hidden) {
        if (hidden) lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
    };
    set_hidden(handles.prev_button, !show_nav);
    set_hidden(handles.next_button, !show_nav);
    set_hidden(handles.today_button, !(show_nav && show_today_button));

    set_hidden(handles.chart, is_loading);
    set_hidden(handles.soc_chart, is_loading);
    set_hidden(handles.y_scale, is_loading);
    set_hidden(handles.soc_scale, is_loading);
    set_hidden(handles.x_scale, is_loading);
    set_hidden(handles.loading_label, !is_loading);
}

void SetPowerHistorySamples(const PowerHistoryGraphHandles& handles, const openwb::GraphSample* samples,
                            uint16_t count) {
    // The chart's point_count is resized to match exactly how much real data there is —
    // no left-padding to a fixed-width window. A short history (just connected, or a
    // young install) fills the whole visible width instead of being squeezed into a
    // sliver on the right with a mostly-empty chart to its left of it. The tradeoff: the
    // time span one screen-width represents grows over time, up to kPowerGraphMaxPoints'
    // worth, rather than being a fixed window from the start.
    uint32_t available = std::min<uint32_t>(count, kPowerGraphMaxPoints);
    // Pinch-zoom/pan window (see PowerHistoryGraphHandles) applied on top of the full
    // available range — 0 sentinel (the pre-zoom default) means "show everything".
    uint32_t capacity =
        handles.zoom_window_count != 0 ? std::min<uint32_t>(handles.zoom_window_count, available) : available;
    capacity = std::max<uint32_t>(capacity, 1);
    uint32_t end_offset = std::min<uint32_t>(handles.zoom_window_end_offset, available - capacity);
    lv_chart_set_point_count(handles.chart, capacity);
    lv_chart_set_point_count(handles.soc_chart, capacity);
    // Always set, even when count == 0 (capacity still ends up 1, see above, and that one
    // point is LV_CHART_POINT_NONE — DrawSeriesFillAreasCb's own point_count < 2 check
    // then naturally skips drawing anything, no separate "no data" case needed here).
    g_fill_point_count = capacity;

    // g_fill_values (file-scope, see its own comment) doubles as this function's "too
    // large for the stack" buffer for the values just pushed into the chart — no separate
    // copy needed since DrawSeriesFillAreasCb only ever needs to read back exactly what
    // was last written here.
    //
    // static — far too large to put on the stack, and this function is never reentrant
    // (one UI task, one chart).
    // Battery/vehicle SoC ride soc_chart's own 0-100% axis — kept in their own arrays/loop
    // rather than folded into g_fill_values[]/series_values[] above, since they must never
    // factor into the primary chart's watt-based min/max autoscaling below.
    static int32_t soc_values[kPowerGraphMaxPoints];
    static int32_t vehicle_values[openwb::GraphSample::kMaxVehicles][kPowerGraphMaxPoints];
    // Whether each vehicle index has at least one real (non-kNoVehicle) reading anywhere
    // in this sample window — drives that index's legend entry's visibility below.
    bool vehicle_has_data[openwb::GraphSample::kMaxVehicles] = {};
    // Skips samples older than kPowerGraphMaxPoints' worth when count was capped above —
    // 0 when count already fits, same as before.
    uint32_t first_sample = count > 0 ? count - capacity - end_offset : 0;

    // "Quellen oben, Verbrauch unten": chargepoint/house/consumer, plus battery (+ while
    // charging in this project's own sign convention, same as quartz's), are the
    // consumption side — flipping their sign draws them below the zero line instead of
    // above it, while pv/grid (indices 0/1, never flipped) stay the sources above it.
    // Matches quartz's own belowZero.ts BELOW_ZERO set (house, consumer, chargepoint,
    // battery) by series index into the fixed pv/grid/battery/chargepoint/house/consumer
    // order documented on kPowerGraphSeriesCount.
    bool below_zero = config::Store().Get().graph_consumption_below_zero;
    constexpr bool kFlipSeries[kPowerGraphSeriesCount] = {false, false, true, true, true, true};

    float min_w = 0;
    float max_w = 0;
    bool any = false;
    if (count == 0) {
        for (uint8_t s = 0; s < kPowerGraphSeriesCount; ++s) g_fill_values[s][0] = LV_CHART_POINT_NONE;
        soc_values[0] = LV_CHART_POINT_NONE;
        for (uint8_t v = 0; v < openwb::GraphSample::kMaxVehicles; ++v) vehicle_values[v][0] = LV_CHART_POINT_NONE;
    }
    for (uint32_t p = 0; p < capacity && count > 0; ++p) {
        const openwb::GraphSample& sample = samples[first_sample + p];
        // Order matches the colors[]/labels[] the caller passes to CreatePowerHistoryGraph.
        float series_values[kPowerGraphSeriesCount] = {sample.pv_w,          sample.grid_w,     sample.battery_w,
                                                        sample.chargepoint_w, sample.house_w,    sample.consumer_w};
        for (uint8_t s = 0; s < kPowerGraphSeriesCount; ++s) {
            if (below_zero && kFlipSeries[s]) series_values[s] = -series_values[s];
            g_fill_values[s][p] = static_cast<int32_t>(std::lround(series_values[s]));
            if (!any || series_values[s] < min_w) min_w = series_values[s];
            if (!any || series_values[s] > max_w) max_w = series_values[s];
            any = true;
        }
        soc_values[p] = static_cast<int32_t>(std::lround(sample.battery_soc_pct));
        for (uint8_t v = 0; v < openwb::GraphSample::kMaxVehicles; ++v) {
            float soc = sample.ev_soc_pct[v];
            if (soc == openwb::GraphSample::kNoVehicle) {
                vehicle_values[v][p] = LV_CHART_POINT_NONE;
            } else {
                vehicle_values[v][p] = static_cast<int32_t>(std::lround(soc));
                vehicle_has_data[v] = true;
            }
        }
    }

    for (uint8_t s = 0; s < kPowerGraphSeriesCount; ++s) {
        if (handles.series[s] == nullptr) continue;
        lv_chart_set_series_values(handles.chart, handles.series[s], g_fill_values[s], capacity);
    }
    if (handles.soc_series != nullptr) {
        lv_chart_set_series_values(handles.soc_chart, handles.soc_series, soc_values, capacity);
    }
    for (uint8_t v = 0; v < openwb::GraphSample::kMaxVehicles; ++v) {
        if (handles.vehicle_series[v] != nullptr) {
            lv_chart_set_series_values(handles.soc_chart, handles.vehicle_series[v], vehicle_values[v], capacity);
        }
        if (handles.vehicle_legend_entries[v] == nullptr) continue;
        if (vehicle_has_data[v]) lv_obj_remove_flag(handles.vehicle_legend_entries[v], LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(handles.vehicle_legend_entries[v], LV_OBJ_FLAG_HIDDEN);
    }

    // X axis tick labels: tick_count points evenly spread across the chart's full width,
    // each showing the real clock time of whichever actual sample lands there — now that
    // the chart's width always matches the real data span (no padding, see above), every
    // tick always falls on a real sample once there's any data at all. tick_count itself
    // is picked (PickNiceTimeStepS) so the time delta between ticks lands on a nice round
    // duration for however much time this buffer currently spans, rather than a fixed
    // count whose spacing drifts to arbitrary values as the live window grows.
    // lv_scale_set_text_src only stores the pointer, not a copy, so both the label text and
    // the pointer array must outlive this call — static, like g_fill_values[]/soc_values[] above,
    // for the same reason (and this function's own non-reentrancy, noted above).
    uint32_t tick_count = kPowerGraphMaxTimeTicks;
    if (count >= 2) {
        float span_s = static_cast<float>(samples[first_sample + capacity - 1].timestamp_s) -
                       static_cast<float>(samples[first_sample].timestamp_s);
        uint32_t step_s = PickNiceTimeStepS(std::max(span_s, 1.0f), kPowerGraphMaxTimeTicks);
        tick_count = std::min<uint32_t>(static_cast<uint32_t>(span_s / static_cast<float>(step_s)) + 1,
                                         kPowerGraphMaxTimeTicks);
        tick_count = std::max<uint32_t>(tick_count, 2);
    }
    lv_scale_set_total_tick_count(handles.x_scale, tick_count);
    static char tick_label_bufs[kPowerGraphMaxTimeTicks][6]; // "HH:MM\0"
    static const char* tick_label_ptrs[kPowerGraphMaxTimeTicks + 1];
    for (uint32_t t = 0; t < tick_count; ++t) {
        if (count == 0) {
            tick_label_bufs[t][0] = '\0';
        } else {
            uint32_t pos = capacity <= 1 ? 0 : (t * (capacity - 1)) / (tick_count - 1);
            const openwb::GraphSample& sample = samples[first_sample + pos];
            time_t ts = static_cast<time_t>(sample.timestamp_s);
            struct tm local_tm;
            localtime_r(&ts, &local_tm);
            snprintf(tick_label_bufs[t], sizeof(tick_label_bufs[t]), "%02d:%02d", local_tm.tm_hour, local_tm.tm_min);
        }
        tick_label_ptrs[t] = tick_label_bufs[t];
    }
    tick_label_ptrs[tick_count] = nullptr;
    lv_scale_set_text_src(handles.x_scale, tick_label_ptrs);

    if (!any) return;
    float margin = std::max((max_w - min_w) * kAxisMarginFactor, kMinAxisSpanW * 0.015f);
    float wanted_min = min_w - margin;
    float wanted_max = max_w + margin;
    if (wanted_max - wanted_min < kMinAxisSpanW) {
        float center = (wanted_min + wanted_max) / 2.0f;
        wanted_min = center - kMinAxisSpanW / 2.0f;
        wanted_max = center + kMinAxisSpanW / 2.0f;
    }
    int32_t axis_min, axis_max;
    int32_t y_tick_count;
    ComputeNiceAxisRange(wanted_min, wanted_max, kYAxisTickCount, &axis_min, &axis_max, &y_tick_count);
    g_fill_axis_min = axis_min;
    g_fill_axis_max = axis_max;
    lv_chart_set_axis_range(handles.chart, LV_CHART_AXIS_PRIMARY_Y, axis_min, axis_max);
    lv_scale_set_range(handles.y_scale, axis_min, axis_max);
    lv_scale_set_total_tick_count(handles.y_scale, y_tick_count);
    // Horizontal grid lines are internal dividers only (the chart's own top/bottom edges
    // aren't counted as one) — see this chart's own kYAxisTickCount comment for why this
    // tracks y_scale's tick count instead of staying fixed; soc_chart's dashed lines ride
    // the same shared grid (see its own "h.chart already draws the shared grid" comment)
    // without needing to match tick-for-tick, since its axis is a fixed, unrelated 0-100%.
    lv_chart_set_div_line_count(handles.chart, std::max<int32_t>(0, y_tick_count - 2), 0);
}

void SetVehicleLegendName(const PowerHistoryGraphHandles& handles, uint8_t index, const char* name) {
    if (index >= openwb::GraphSample::kMaxVehicles || handles.vehicle_legend_labels[index] == nullptr) return;
    if (name != nullptr && name[0] != '\0') {
        lv_label_set_text(handles.vehicle_legend_labels[index], name);
    } else {
        lv_label_set_text_fmt(handles.vehicle_legend_labels[index], "Fahrzeug %u", index + 1);
    }
}

} // namespace widgets
