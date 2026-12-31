// The landscape layout's "Verlauf" panel — a live, rolling power-history chart (PV, Netz,
// Speicher, Ladepunkte), with a "Heute" (day) mode alongside it, mirroring the quartz web
// theme's own HistoryChart.vue live/day toggle. Real data, not a local approximation: both
// modes are fed straight from openWB's own graph/day-log MQTT topics (openwb_mqtt.cpp) via
// state::AppState — this widget only ever renders whatever GraphSample buffer it's handed.
#pragma once

#include <cstdint>

#include <lvgl.h>

#include "openwb/openwb_models.h"

namespace widgets {

// PV, Netz, Speicher, Ladepunkte, Hausverbrauch, Verbraucher — matching quartz's own
// categoryDefs (see useChartSettings.ts) except for "Zähler" (openWB's other, non-grid
// sub-meters): that one needs per-device home-consumption-flag metadata this project
// doesn't fetch for the graph, so it's left out rather than guessed at. Fixed order shared
// by every function below. Battery SoC rides on the same chart but isn't one of these —
// see soc_series.
inline constexpr uint8_t kPowerGraphSeriesCount = 6;

// The chart is created once with this many points (enough for the live feed's full
// ~800-sample window; day mode's 288-entry days fit the same chart with room to spare)
// and never resized afterward — SetPowerHistorySamples left-pads a shorter buffer with
// "no value" instead.
inline constexpr uint32_t kPowerGraphMaxPoints = 800;

// Upper bound on how many labeled ticks the X (time) axis scale shows — sizes the static
// label buffers below. The actual tick count used each refresh is chosen dynamically (see
// PickNiceTimeStepS in power_history_graph.cpp) so tick spacing lands on a "nice" round
// duration (5/10/15/30 min, 1h, ...) for however much time the current buffer spans,
// instead of a fixed count that drifts to arbitrary spacings as the live window grows.
inline constexpr uint32_t kPowerGraphMaxTimeTicks = 13;

// Everything a caller needs to keep updating the panel — opaque beyond that; treat as a
// value type, not something to reach into.
struct PowerHistoryGraphHandles {
    lv_obj_t* chart = nullptr;
    lv_chart_series_t* series[kPowerGraphSeriesCount] = {};
    // Battery SoC and vehicle SoCs are a different physical quantity (percent, not watts)
    // than every series[] entry above, and lv_chart has no per-series line style (dash
    // width/gap come from the whole chart's shared style) — so rather than fight that to
    // make just the percentage lines dashed, they live on their own fully transparent
    // chart (soc_chart) stacked exactly on top of `chart`'s plot area, with its own shared
    // style set to dashed. 0-100% is soc_chart's one (primary) axis.
    lv_obj_t* soc_chart = nullptr;
    lv_chart_series_t* soc_series = nullptr; // battery, "all" reading
    // Vehicle (EV) SoC lines — see GraphSample::kMaxVehicles/kNoVehicle. Entries with no
    // configured/reporting vehicle at that index stay hidden (series left all-NONE, legend
    // entry's LV_OBJ_FLAG_HIDDEN set) rather than cluttering the legend with lines no
    // install actually has.
    lv_chart_series_t* vehicle_series[openwb::GraphSample::kMaxVehicles] = {};
    lv_obj_t* vehicle_legend_entries[openwb::GraphSample::kMaxVehicles] = {};
    lv_obj_t* vehicle_legend_labels[openwb::GraphSample::kMaxVehicles] = {}; // for SetVehicleLegendName
    // lv_chart has no built-in axis labels (LVGL v9 convention: pair it with a plain
    // lv_scale instead — see lv_example_chart_ticks_labels.c) — y_scale shows the
    // primary Y axis's watt range numerically, kept in sync whenever that range changes;
    // x_scale shows real clock times for a handful of points, text set by
    // SetPowerHistorySamples since only it knows each point's actual timestamp.
    lv_obj_t* y_scale = nullptr;
    // Right-side axis for soc_chart's fixed 0-100% range — unlike y_scale, its range
    // never changes (soc_chart's own axis range is always 0-100, see
    // CreatePowerHistoryGraph), so it's set once at creation and never touched again.
    lv_obj_t* soc_scale = nullptr;
    lv_obj_t* x_scale = nullptr;
    lv_obj_t* mode_button = nullptr; // toggles live/day — label text is set by the caller
    lv_obj_t* mode_label = nullptr;
    lv_obj_t* prev_button = nullptr;  // day mode only
    lv_obj_t* next_button = nullptr;  // day mode only
    lv_obj_t* today_button = nullptr; // day mode, hidden while already viewing today
    lv_obj_t* loading_label = nullptr;

    // Pinch-zoom/pan window into whatever buffer SetPowerHistorySamples is next given —
    // P4 landscape board only (see screens::GestureTick, the only writer of these). 0/0
    // is the sentinel "no zoom yet": show the full buffer, right-anchored at the newest
    // sample, exactly as before this feature existed. Once nonzero, zoom_window_count is
    // how many of the most recent `count` samples to show, and zoom_window_end_offset is
    // how many samples further back from the newest the shown window's right edge sits.
    uint16_t zoom_window_count = 0;
    uint16_t zoom_window_end_offset = 0;
};

// Builds the header (mode badge + day-nav buttons), legend, and chart inside one panel
// under `parent`. Tap callbacks follow this project's usual lv_event_cb_t/user_data
// convention (see e.g. SetConnectionIconTapCallback) — `user_data` is passed to all four
// identically, since the caller's own handlers read shared screen-level state rather than
// needing per-button data. `soc_color` styles the battery-SoC line (see
// PowerHistoryGraphHandles::soc_series) — not part of `colors`/`labels` since it isn't one
// of the kPowerGraphSeriesCount power flows and uses the chart's secondary Y axis.
PowerHistoryGraphHandles CreatePowerHistoryGraph(lv_obj_t* parent, const lv_color_t* colors,
                                                  const char* const* labels, uint8_t count, lv_color_t soc_color,
                                                  uint32_t max_point_count, lv_event_cb_t on_mode_tap,
                                                  lv_event_cb_t on_prev_day_tap, lv_event_cb_t on_next_day_tap,
                                                  lv_event_cb_t on_today_tap, void* user_data);

// Updates the header/chart visibility for the current mode. `mode_text` is the badge's
// full label ("Live · 15 Min", "Heute", "24.12.") — only the caller knows the live range
// or the selected date, so it's handed in fully formatted rather than built here.
// `show_nav`/`show_today_button` are day-mode-only controls; `is_loading` swaps the chart
// out for a plain text placeholder (no request/response id to show real progress for).
void UpdatePowerHistoryGraphHeader(const PowerHistoryGraphHandles& handles, const char* mode_text, bool show_nav,
                                   bool show_today_button, bool is_loading);

// Renders `count` samples (oldest first) as the chart's entire content, replacing
// whatever was there before — call whenever the underlying buffer changes (live: every
// refresh tick; day: once per fetch). 0 samples clears the chart rather than leaving
// stale data on screen. Autoscales the Y axis to fit. Also fills the area under each
// power-flow line, and — per config::AppConfig::graph_consumption_below_zero — flips
// consumption-side series below the zero line; see this function's own definition.
void SetPowerHistorySamples(const PowerHistoryGraphHandles& handles, const openwb::GraphSample* samples,
                            uint16_t count);

// Updates one vehicle SoC legend entry's label to its real name, once known — `name` ""
// falls back to the generic "Fahrzeug N" placeholder. Separate from
// SetPowerHistorySamples since names arrive from a different, much less frequent source
// (a retained MQTT topic, not the rolling sample buffer) and index doesn't depend on it.
void SetVehicleLegendName(const PowerHistoryGraphHandles& handles, uint8_t index, const char* name);

} // namespace widgets
