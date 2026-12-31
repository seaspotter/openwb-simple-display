#include "screen_status.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <vector>

#include "board/touch_driver.h"
#include "config/config_store.h"
#include "net/net_task.h"
#include "net/wifi_manager.h"
#include "ui/pin_prompt.h"
#include "screen_chargepoint.h"
#include "state/app_state.h"
#include "ui/theme/fonts/fonts.h"
#include "ui/theme/theme_colors.h"
#include "ui/theme/theme_quartz.h"
#include "ui/widgets/christmas_decor.h"
#include "ui/widgets/flow_bar.h"
#include "ui/widgets/format_power.h"
#include "ui/widgets/gesture_pager.h"
#include "ui/widgets/power_history_graph.h"
#include "ui/widgets/status_bar.h"
#include "util/logging.h"

namespace screens {
namespace {

constexpr uint32_t kRefreshIntervalMs = 500;
// Max pool of legend/bar slots each bar can show; how many are actually visible each
// tick depends on how many categories are currently non-zero (see FilterNonZero).
constexpr uint8_t kSupplySlots = 3; // PV, grid import, battery discharge
constexpr uint8_t kDemandSlots = 6; // chargepoints, battery charge, grid export,
                                     // Verbraucher, Hausverbrauch, Zähler

std::vector<lv_obj_t*> g_chargepoint_cards;
// Re-created every time ShowStatusScreen runs (initial boot transition, plus every
// automatic dark/light schedule flip); tracked so the previous instance can be stopped
// instead of leaking a duplicate RefreshTick running forever against an orphaned screen.
lv_timer_t* g_refresh_timer = nullptr;

// A fresh device defaults to chargepoint_ids={1,0,0,0} (see app_config.h), which almost
// never matches a real install — the cards just sit empty ("Kein Fahrzeug bekannt")
// with no indication why. If MQTT is connected but none of the configured IDs have ever
// produced valid data after a grace period, this shows a one-time hint pointing at the
// web UI instead of leaving the person to guess. Both reset in ShowStatusScreen so a
// reboot after fixing the IDs gets a fresh grace period and can hint again if still wrong.
// The P4's hosted-over-SDIO WiFi link (weaker RSSI, slower connect/subscribe-ack
// round-trips than the S3's onboard radio — see this board's own well-documented
// reconnect instability) routinely takes longer than 10s to get a configured
// chargepoint's first valid reading after a (re)connect, which made this hint fire on
// essentially every P4 restart even though data was genuinely just still on its way.
#ifdef ARDUINO_ESP32P4_DEV
constexpr uint32_t kNoDataHintGraceMs = 30000;
#else
constexpr uint32_t kNoDataHintGraceMs = 10000;
#endif
uint32_t g_status_screen_shown_at_ms = 0;
bool g_shown_no_data_hint = false;
// Handle to the hint's msgbox while it's up, so RefreshTick can close it automatically
// once data actually arrives — rather than leaving someone who's already seen it stuck
// confirming a warning that's no longer true. Cleared by the msgbox's own LV_EVENT_DELETE
// (see ShowNoChargepointDataHint), so this is never a dangling pointer regardless of
// whether it closed itself or the person tapped its own close button.
lv_obj_t* g_no_data_hint_mbox = nullptr;

// nullptr when only one chargepoint is configured (no pager to jump between).
lv_obj_t* g_pager = nullptr;

// Landscape layout, > kLandscapeCardsPerPage chargepoints only: the horizontally
// scrolling card row (see BuildLandscapeStatusScreen) instead of a tileview pager.
// nullptr whenever g_pager is set, or neither is used (<= kLandscapeCardsPerPage cards).
lv_obj_t* g_chargepoint_scroll_row = nullptr;

// How many chargepoint cards share one pager page/tile: 1 in portrait (one card per
// swipe), kLandscapeCardsPerPage in landscape (a row of cards per swipe) — needed to
// convert a chargepoint index into a page index for the auto-jump below.
uint8_t g_cards_per_page = 1;

// Auto-jumps the pager to whichever configured chargepoint just got activity (plugged
// in, or started/stopped charging), so a swipe isn't needed to notice it — unless the
// pager was just navigated manually (see kAutoJumpNavGuardMs), so it doesn't yank the
// view away from someone mid-navigation. Needs one tick of real (cp.valid) data per
// chargepoint to seed g_prev_plugged/g_prev_charging before it can tell a real transition
// from "this chargepoint's first MQTT message just hasn't arrived yet" — seeded
// per-chargepoint, not globally, since different chargepoints' first messages can arrive
// on different ticks; a single shared flag would let an early arrival seed the check for
// a chargepoint whose own first (possibly already-charging) data hasn't landed yet.
constexpr uint32_t kAutoJumpNavGuardMs = 60000;
bool g_seeded[config::AppConfig::kMaxChargepoints] = {};
bool g_prev_plugged[config::AppConfig::kMaxChargepoints] = {};
bool g_prev_charging[config::AppConfig::kMaxChargepoints] = {};

// Two bars: where power comes from (PV/grid import), where it's going (chargepoints/
// battery/grid export/Verbraucher). Each bar is a fixed set of *slots*, not fixed
// categories — every tick, categories are sorted by magnitude (smallest left) and
// rebound to whichever slot they land in, rather than each slot owning one category.
lv_obj_t* g_supply_bar = nullptr;
lv_obj_t* g_supply_icon_labels[kSupplySlots] = {};
lv_obj_t* g_supply_value_labels[kSupplySlots] = {};

lv_obj_t* g_demand_bar = nullptr;
lv_obj_t* g_demand_icon_labels[kDemandSlots] = {};
lv_obj_t* g_demand_value_labels[kDemandSlots] = {};

// Landscape layout only (see IsLandscapeWide below) — the live/day power-history graph.
// Default-constructed (chart == nullptr) on the portrait layout, which has no graph at
// all; RefreshGraph below is a no-op whenever that's the case.
widgets::PowerHistoryGraphHandles g_power_graph;
constexpr uint32_t kPowerGraphRefreshIntervalMs = 2000; // live mode re-renders this often; day mode only on a fetch

enum class GraphMode : uint8_t { kLive, kDay };
GraphMode g_graph_mode = GraphMode::kLive;

// Pinch-zoom/pan gesture polling for the landscape graph (see GestureTick) — a separate,
// much faster timer than RefreshTick's below, since a gesture needs to feel responsive;
// nullptr whenever the landscape graph doesn't exist (portrait layout, or the P4-only
// two-finger touch read isn't available — see board::PollTwoFingerContacts).
lv_timer_t* g_gesture_timer = nullptr;
constexpr uint32_t kGestureTimerIntervalMs = 40;

// Gesture-tracking state between GestureTick polls, reset whenever fewer than 2 contacts
// are down — so a fresh pinch starts clean instead of computing a delta against a stale
// previous gesture (see GestureTick).
bool g_pinch_active = false;
float g_pinch_prev_distance = 0;
float g_pinch_prev_mid_x = 0;

// Floor on how few samples a pinch can zoom the graph's window down to — without this,
// zooming in far enough would shrink the window to 0 or 1 samples, a meaningless (and,
// at 0, divide-by-zero-adjacent) chart.
constexpr uint16_t kMinZoomWindowSamples = 12;

// Plain civil-date math (year/month/day, no time-of-day) for the day-mode nav buttons —
// mktime/localtime_r at noon to safely dodge DST-transition edge cases when stepping a
// calendar day forward/back, rather than naively adding/subtracting 86400 seconds to a
// local-midnight time_t.
struct SimpleDate {
    int year = 1970;
    int month = 1; // 1-12
    int day = 1;
};
SimpleDate g_graph_selected_date;

SimpleDate TodayLocal() {
    time_t now = time(nullptr);
    struct tm local_tm {};
    localtime_r(&now, &local_tm);
    return {local_tm.tm_year + 1900, local_tm.tm_mon + 1, local_tm.tm_mday};
}

struct tm ToTmAtNoon(SimpleDate date) {
    struct tm t {};
    t.tm_year = date.year - 1900;
    t.tm_mon = date.month - 1;
    t.tm_mday = date.day;
    t.tm_hour = 12;
    return t;
}

SimpleDate StepDate(SimpleDate date, int delta_days) {
    struct tm t = ToTmAtNoon(date);
    time_t epoch = mktime(&t);
    epoch += static_cast<time_t>(delta_days) * 86400;
    struct tm result {};
    localtime_r(&epoch, &result);
    return {result.tm_year + 1900, result.tm_mon + 1, result.tm_mday};
}

bool SameDate(SimpleDate a, SimpleDate b) { return a.year == b.year && a.month == b.month && a.day == b.day; }

// Noon-anchored epoch comparison (see StepDate) — simpler and less error-prone than
// hand-rolled year/month/day comparison logic.
bool DateAfter(SimpleDate a, SimpleDate b) {
    struct tm ta = ToTmAtNoon(a);
    struct tm tb = ToTmAtNoon(b);
    return mktime(&ta) > mktime(&tb);
}

void FormatDateYyyymmdd(SimpleDate date, char* out, size_t out_size) {
    snprintf(out, out_size, "%04d%02d%02d", date.year, date.month, date.day);
}

void FormatDateLabel(SimpleDate date, char* out, size_t out_size) {
    if (SameDate(date, TodayLocal())) {
        snprintf(out, out_size, "Heute");
        return;
    }
    if (SameDate(date, StepDate(TodayLocal(), -1))) {
        snprintf(out, out_size, "Gestern");
        return;
    }
    snprintf(out, out_size, "%02d.%02d.", date.day, date.month);
}

// Only the live/day AppState accessors are gated behind ARDUINO_ESP32P4_DEV (see
// AppState's own comment on why) — localizing the #ifdef to these two small adapters
// keeps the rest of this file's graph-mode logic board-agnostic, the same as every other
// landscape-only feature here.
#ifdef ARDUINO_ESP32P4_DEV
uint16_t FetchGraphSamples(openwb::GraphSample* out, uint16_t max_count) {
    return g_graph_mode == GraphMode::kLive ? state::State().GetLiveGraphSamples(out, max_count)
                                             : state::State().GetDayGraphSamples(out, max_count);
}
bool DayGraphIsLoading() { return state::State().IsDayGraphLoading(); }
void FetchVehicleName(uint8_t index, char* out, size_t out_size) { state::State().GetVehicleName(index, out, out_size); }
#else
uint16_t FetchGraphSamples(openwb::GraphSample* /*out*/, uint16_t /*max_count*/) { return 0; }
bool DayGraphIsLoading() { return false; }
void FetchVehicleName(uint8_t /*index*/, char* out, size_t /*out_size*/) { out[0] = '\0'; }
#endif

// Shared by GestureTick and RefreshGraph — both need "whatever the current graph mode is
// showing, as a flat buffer," and this feature's RAM budget on this board doesn't allow
// each to keep its own kPowerGraphMaxPoints-sized static copy. `*out_samples` points at
// the shared buffer on return; valid until the next call. Returns the sample count.
uint16_t FetchCurrentGraphSamples(openwb::GraphSample** out_samples) {
    static openwb::GraphSample samples[widgets::kPowerGraphMaxPoints];
    *out_samples = samples;
    return FetchGraphSamples(samples, widgets::kPowerGraphMaxPoints);
}

#ifdef ARDUINO_ESP32P4_DEV
// Polls for a two-finger pinch/pan over the graph's chart area and adjusts its zoom
// window (PowerHistoryGraphHandles::zoom_window_count/end_offset) accordingly — run from
// g_gesture_timer, much more often than RefreshTick/RefreshGraph's own 500ms/2000ms
// ticks, since a gesture needs to feel responsive. board::PollTwoFingerContacts (P4 only;
// see its own comment) reports raw, untracked contacts, not the single finger LVGL's own
// indev follows for normal taps — so this never interferes with ordinary button/legend
// taps elsewhere on screen.
void GestureTick(lv_timer_t* /*timer*/) {
    if (g_power_graph.chart == nullptr) return;

    int32_t tx[2], ty[2];
    uint8_t n = board::PollTwoFingerContacts(tx, ty);
    if (n < 2) {
        g_pinch_active = false;
        return;
    }

    // Only gesture over the chart's own plot area — pinching elsewhere on screen (e.g.
    // the chargepoint row) shouldn't zoom a graph the fingers aren't even over.
    lv_area_t chart_area;
    lv_obj_get_coords(g_power_graph.chart, &chart_area);
    int32_t mid_x = (tx[0] + tx[1]) / 2;
    int32_t mid_y = (ty[0] + ty[1]) / 2;
    if (mid_x < chart_area.x1 || mid_x > chart_area.x2 || mid_y < chart_area.y1 || mid_y > chart_area.y2) {
        g_pinch_active = false;
        return;
    }

    float dx = static_cast<float>(tx[0] - tx[1]);
    float dy = static_cast<float>(ty[0] - ty[1]);
    float distance = std::sqrt(dx * dx + dy * dy);

    if (!g_pinch_active) {
        // First frame of a new gesture: seed, don't move anything yet — there's no
        // previous frame to compare against.
        g_pinch_active = true;
        g_pinch_prev_distance = distance;
        g_pinch_prev_mid_x = static_cast<float>(mid_x);
        return;
    }
    // Two fingers resting still (distance unchanged) would otherwise divide by ~0 below.
    if (g_pinch_prev_distance < 1.0f) g_pinch_prev_distance = distance < 1.0f ? 1.0f : distance;

    openwb::GraphSample* samples;
    uint16_t total_count = FetchCurrentGraphSamples(&samples);
    if (total_count == 0) return;
    uint16_t current_window = g_power_graph.zoom_window_count != 0
                                   ? std::min<uint16_t>(g_power_graph.zoom_window_count, total_count)
                                   : static_cast<uint16_t>(total_count);

    // Fingers moving apart (distance growing) zooms in: fewer samples shown.
    float zoom_ratio = distance / g_pinch_prev_distance;
    uint16_t new_window = static_cast<uint16_t>(std::lround(static_cast<float>(current_window) / zoom_ratio));
    new_window = std::max<uint16_t>(kMinZoomWindowSamples, std::min<uint16_t>(new_window, total_count));

    // Pan: this chart is right-anchored at "now", so dragging right (content sliding
    // right under the fingers) reveals more of what's further back in time.
    lv_coord_t chart_width = chart_area.x2 - chart_area.x1;
    float samples_per_px =
        chart_width > 0 ? static_cast<float>(current_window) / static_cast<float>(chart_width) : 0.0f;
    float mid_dx = static_cast<float>(mid_x) - g_pinch_prev_mid_x;
    int32_t pan_delta_samples = static_cast<int32_t>(std::lround(mid_dx * samples_per_px));

    int32_t max_end_offset = static_cast<int32_t>(total_count) - static_cast<int32_t>(new_window);
    int32_t new_end_offset = static_cast<int32_t>(g_power_graph.zoom_window_end_offset) + pan_delta_samples;
    new_end_offset = std::max<int32_t>(0, std::min<int32_t>(new_end_offset, max_end_offset));

    g_power_graph.zoom_window_count = new_window;
    g_power_graph.zoom_window_end_offset = static_cast<uint16_t>(new_end_offset);

    g_pinch_prev_distance = distance;
    g_pinch_prev_mid_x = static_cast<float>(mid_x);

    widgets::SetPowerHistorySamples(g_power_graph, samples, total_count);
}
#endif

void RequestCurrentDailyLog() {
    char date_str[9];
    FormatDateYyyymmdd(g_graph_selected_date, date_str, sizeof(date_str));
    net::CommandRequest req{};
    req.type = net::CommandType::kRequestDailyLog;
    strlcpy(req.date_yyyymmdd, date_str, sizeof(req.date_yyyymmdd));
    net::EnqueueCommand(req);
}

void RefreshGraphHeader() {
    if (g_power_graph.chart == nullptr) return;
    if (g_graph_mode == GraphMode::kLive) {
        // On the P4, the live buffer only fills in once its retained openWB/graph/+ burst
        // has actually arrived (see HandleGraphMessage) — which, on this board's weaker,
        // hosted-over-SDIO WiFi link, can take noticeably longer than on the S3. Showing
        // "Lädt..." instead of a flat empty chart in that window matches how day mode
        // already handles its own, much longer, load time (see DayGraphIsLoading).
#ifdef ARDUINO_ESP32P4_DEV
        openwb::GraphSample sample;
        bool live_loading = FetchGraphSamples(&sample, 1) == 0;
        // Timing breadcrumb — see the chargepoint one just above.
        static bool logged_first_graph_sample = false;
        if (!logged_first_graph_sample && !live_loading) {
            logged_first_graph_sample = true;
            char msg[64];
            snprintf(msg, sizeof(msg), "first live graph sample %lums after screen shown",
                     static_cast<unsigned long>(lv_tick_get() - g_status_screen_shown_at_ms));
            util::LogInfo("screen_status", msg);
        }
#else
        // IsLandscapeWide() is a pure resolution check (lv_display_get_horizontal/
        // vertical_resolution), not actually tied to this #ifdef — FetchGraphSamples'
        // S3/sim stub always returns 0, so without this branch live_loading would be
        // permanently true (an indefinitely-stuck "Lädt...") on any non-P4 board that
        // ever ended up landscape-wide. Currently none do, but nothing enforces that.
        bool live_loading = false;
#endif
        widgets::UpdatePowerHistoryGraphHeader(g_power_graph, "Live", /*show_nav=*/false,
                                                /*show_today_button=*/false, live_loading);
        return;
    }
    char label[16];
    FormatDateLabel(g_graph_selected_date, label, sizeof(label));
    bool is_today = SameDate(g_graph_selected_date, TodayLocal());
    widgets::UpdatePowerHistoryGraphHeader(g_power_graph, label, /*show_nav=*/true,
                                            /*show_today_button=*/!is_today, DayGraphIsLoading());
}

void OnGraphModeTapped(lv_event_t* /*e*/) {
    // Day mode is temporarily disabled: getDailyLog's reply is a huge (hundreds-of-KB),
    // long-running transfer, and on real hardware it reliably drove the JC8012P4A1C's
    // ESP-Hosted WiFi link (SDIO to a separate ESP32-C6, not this chip's own radio) into a
    // reconnect-failure storm partway through, leaving the UI stuck on "Lädt..." forever
    // — a link-stability problem, not a parsing bug (confirmed separately: the real
    // payload parses correctly, full day included, once it's actually captured intact).
    // Deliberately left as a no-op rather than ripped out, since every other piece (the
    // day-nav buttons, RequestCurrentDailyLog, ParseDailyLogEntry, GrowableByteSink) is
    // still sound and worth keeping for whenever that link issue gets its own look.
}

void OnGraphPrevDayTapped(lv_event_t* /*e*/) {
    g_graph_selected_date = StepDate(g_graph_selected_date, -1);
    RequestCurrentDailyLog();
    RefreshGraphHeader();
}

void OnGraphNextDayTapped(lv_event_t* /*e*/) {
    SimpleDate next = StepDate(g_graph_selected_date, 1);
    if (DateAfter(next, TodayLocal())) return; // never go past today
    g_graph_selected_date = next;
    RequestCurrentDailyLog();
    RefreshGraphHeader();
}

void OnGraphTodayTapped(lv_event_t* /*e*/) {
    g_graph_selected_date = TodayLocal();
    RequestCurrentDailyLog();
    RefreshGraphHeader();
}

// Re-renders the chart from whichever buffer the current mode reads from (live: the
// rolling MQTT feed; day: the last getDailyLog reply), rate-limited — the live feed only
// actually changes server-side every ~10s, and a day's data doesn't change at all between
// fetches, so redrawing every RefreshTick (500ms) would just be wasted LVGL work. Also
// keeps the header (mode badge, loading state) current every tick, which is cheap.
void RefreshGraph() {
    if (g_power_graph.chart == nullptr) return;
    RefreshGraphHeader();

    static uint32_t last_refresh_ms = 0;
    if (lv_tick_get() - last_refresh_ms < kPowerGraphRefreshIntervalMs) return;
    last_refresh_ms = lv_tick_get();

    openwb::GraphSample* samples;
    uint16_t count = FetchCurrentGraphSamples(&samples);
    widgets::SetPowerHistorySamples(g_power_graph, samples, count);

    // Real vehicle names (retained "openWB/vehicle/{id}/name") arrive independently of
    // and much less often than the sample buffer above — cheap enough to just re-check
    // every refresh rather than wiring a separate change notification for it.
    for (uint8_t i = 0; i < openwb::GraphSample::kMaxVehicles; ++i) {
        char name[24];
        FetchVehicleName(i, name, sizeof(name));
        widgets::SetVehicleLegendName(g_power_graph, i, name);
    }
}

// One flow-bar category's current identity + value, sorted into slots each tick.
struct FlowItem {
    icon::Glyph glyph;
    lv_color_t color;
    float magnitude;
};

// Drops near-zero categories entirely rather than showing a "0 W" entry/sliver —
// e.g. an unconfigured Zähler, or a battery that's neither charging nor discharging.
uint8_t FilterNonZero(const FlowItem* candidates, uint8_t candidate_count, FlowItem* out) {
    uint8_t n = 0;
    for (uint8_t i = 0; i < candidate_count; ++i) {
        if (candidates[i].magnitude >= 1.0f || candidates[i].magnitude <= -1.0f) out[n++] = candidates[i];
    }
    return n;
}

// Ascending insertion sort — at most 6 items, not worth pulling in <algorithm> for.
void SortAscending(FlowItem* items, uint8_t count) {
    for (uint8_t i = 1; i < count; ++i) {
        FlowItem key = items[i];
        int j = static_cast<int>(i) - 1;
        while (j >= 0 && items[j].magnitude > key.magnitude) {
            items[j + 1] = items[j];
            --j;
        }
        items[j + 1] = key;
    }
}

// Icon + value legend entry; glyph is set later by ApplySortedSlots since slots don't
// own a fixed category.
void CreateLegendEntry(lv_obj_t* parent, lv_obj_t** out_icon_label, lv_obj_t** out_value_label) {
    lv_obj_t* entry = lv_obj_create(parent);
    lv_obj_set_style_bg_opa(entry, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(entry, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(entry, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_column(entry, 3, LV_PART_MAIN);
    lv_obj_set_flex_flow(entry, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(entry, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_size(entry, LV_SIZE_CONTENT, LV_SIZE_CONTENT);

    lv_obj_t* icon_label = lv_label_create(entry);
    lv_label_set_text(icon_label, "");
    lv_obj_set_style_text_font(icon_label, &font_icons_16, LV_PART_MAIN);

    lv_obj_t* value = lv_label_create(entry);
    lv_label_set_text(value, "-");
    lv_obj_set_style_text_font(value, &font_sans_14, LV_PART_MAIN);

    *out_icon_label = icon_label;
    *out_value_label = value;
}

lv_obj_t* CreateLegendRow(lv_obj_t* parent) {
    lv_obj_t* legend = lv_obj_create(parent);
    lv_obj_set_style_bg_opa(legend, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(legend, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(legend, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_column(legend, 10, LV_PART_MAIN);
    lv_obj_set_style_pad_row(legend, 2, LV_PART_MAIN);
    lv_obj_set_flex_flow(legend, LV_FLEX_FLOW_ROW_WRAP); // 4 entries don't fit one line
    lv_obj_set_size(legend, lv_pct(100), LV_SIZE_CONTENT);
    return legend;
}

void OnWifiResetConfirmed(lv_event_t* /*e*/) { net::ResetAndReprovision(); }

// LVGL v9's lv_msgbox_add_footer_button() does not auto-dismiss the box on click —
// without this, "Abbrechen" would do nothing and the modal would stay up forever.
void OnWifiResetCancel(lv_event_t* e) {
    lv_obj_t* mbox = static_cast<lv_obj_t*>(lv_event_get_user_data(e));
    lv_msgbox_close(mbox);
}

void ShowWifiResetPrompt() {
    lv_obj_t* mbox = lv_msgbox_create(nullptr);

    lv_obj_t* title = lv_msgbox_add_title(mbox, "WLAN zurücksetzen?");
    theme::ApplyMsgboxFont(title);

    lv_obj_t* text = lv_msgbox_add_text(mbox, "Das Display startet neu in den Einrichtungsmodus.");
    theme::ApplyMsgboxFont(text);

    lv_obj_t* confirm_btn = lv_msgbox_add_footer_button(mbox, "Zurücksetzen");
    theme::ApplyMsgboxFont(confirm_btn);

    lv_obj_t* cancel_btn = lv_msgbox_add_footer_button(mbox, "Abbrechen");
    theme::ApplyMsgboxFont(cancel_btn);

    // After header/footer exist, not right after create() — StyleMsgbox restyles those
    // too, and they're only created lazily by add_title()/add_footer_button() above.
    theme::StyleMsgbox(mbox);

    lv_obj_add_event_cb(confirm_btn, OnWifiResetConfirmed, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(cancel_btn, OnWifiResetCancel, LV_EVENT_CLICKED, mbox);
}

void OnPinSuccessShowWifiResetPrompt(void* /*user_data*/) { ShowWifiResetPrompt(); }

// On-device fallback for when the web UI isn't reachable. Gated behind RequirePin, same
// as the web UI's own "WLAN zurücksetzen" button.
void OnConnectionIconTapped(lv_event_t* /*e*/) { ui::RequirePin(OnPinSuccessShowWifiResetPrompt); }

lv_obj_t* CreateGlobalPanel(lv_obj_t* parent) {
    const theme::Palette& colors = theme::Colors(config::Store().Get().dark_mode);

    lv_obj_t* panel = lv_obj_create(parent);
    lv_obj_add_style(panel, theme::PanelStyle(), LV_PART_MAIN);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(panel, 14, LV_PART_MAIN);
    lv_obj_set_style_pad_row(panel, 6, LV_PART_MAIN);
    lv_obj_set_size(panel, lv_pct(100), LV_SIZE_CONTENT);

    // Bar 1: where power currently comes from.
    lv_obj_t* supply_legend = CreateLegendRow(panel);
    for (uint8_t i = 0; i < kSupplySlots; ++i) {
        CreateLegendEntry(supply_legend, &g_supply_icon_labels[i], &g_supply_value_labels[i]);
    }

    lv_color_t placeholder_colors[widgets::kFlowBarMaxSegments];
    for (lv_color_t& c : placeholder_colors) c = colors.muted;
    g_supply_bar = widgets::CreateFlowBar(panel, placeholder_colors, kSupplySlots);
    // margin, not padding: pad_bottom shrinks the bar's own content height instead.
    lv_obj_set_style_margin_bottom(g_supply_bar, 4, LV_PART_MAIN);

    // Bar 2: where it's currently going.
    lv_obj_t* demand_legend = CreateLegendRow(panel);
    for (uint8_t i = 0; i < kDemandSlots; ++i) {
        CreateLegendEntry(demand_legend, &g_demand_icon_labels[i], &g_demand_value_labels[i]);
    }

    g_demand_bar = widgets::CreateFlowBar(panel, placeholder_colors, kDemandSlots);

    return panel;
}

// Sorts ascending by magnitude, then rebinds each active slot's icon/color/value and
// the matching flow-bar segment to its newly-assigned category. Slots beyond
// active_count (up to max_slots) are hidden entirely — see FilterNonZero.
void ApplySortedSlots(FlowItem* items, uint8_t active_count, uint8_t max_slots, lv_obj_t** icon_labels,
                       lv_obj_t** value_labels, lv_obj_t* bar) {
    SortAscending(items, active_count);

    float magnitudes[widgets::kFlowBarMaxSegments];
    lv_color_t bar_colors[widgets::kFlowBarMaxSegments];
    char buf[24];

    for (uint8_t i = 0; i < active_count; ++i) {
        char utf8[4];
        icon::Utf8Encode(items[i].glyph, utf8);
        lv_label_set_text(icon_labels[i], utf8);
        lv_obj_set_style_text_color(icon_labels[i], items[i].color, LV_PART_MAIN);

        widgets::FormatPowerW(items[i].magnitude, buf, sizeof(buf));
        lv_label_set_text(value_labels[i], buf);
        lv_obj_remove_flag(lv_obj_get_parent(icon_labels[i]), LV_OBJ_FLAG_HIDDEN);

        magnitudes[i] = items[i].magnitude;
        bar_colors[i] = items[i].color;
    }
    for (uint8_t i = active_count; i < max_slots; ++i) {
        lv_obj_add_flag(lv_obj_get_parent(icon_labels[i]), LV_OBJ_FLAG_HIDDEN);
    }
    widgets::UpdateFlowBar(bar, magnitudes, bar_colors, active_count);
}

void ShowNoChargepointDataHint() {
    const config::AppConfig& cfg = config::Store().Get();
    char ids_buf[32] = "";
    for (uint8_t i = 0; i < cfg.chargepoint_count && i < config::AppConfig::kMaxChargepoints; ++i) {
        char one[8];
        snprintf(one, sizeof(one), "%s%u", i == 0 ? "" : ", ", config::GetChargepointId(cfg, i));
        strlcat(ids_buf, one, sizeof(ids_buf));
    }

    lv_obj_t* mbox = lv_msgbox_create(nullptr);
    g_no_data_hint_mbox = mbox;
    lv_obj_add_event_cb(mbox, [](lv_event_t* e) {
        if (lv_event_get_target(e) == g_no_data_hint_mbox) g_no_data_hint_mbox = nullptr;
    }, LV_EVENT_DELETE, nullptr);
    lv_obj_set_width(mbox, lv_pct(92));
    lv_obj_t* title = lv_msgbox_add_title(mbox, "Keine Ladepunkt-Daten");
    theme::ApplyMsgboxFont(title);
    lv_msgbox_add_close_button(mbox);
    // After the header exists, not right after create() — StyleMsgbox restyles it too,
    // and it's only created lazily by add_title()/add_close_button() above.
    theme::StyleMsgbox(mbox);
    lv_obj_t* text = lv_msgbox_add_text(
        mbox, "openWB ist verbunden, aber für die konfigurierte(n) Ladepunkt-ID(s) "
              "wurden noch keine Daten empfangen.");
    theme::ApplyMsgboxFont(text);

    lv_obj_t* content = lv_msgbox_get_content(mbox);
    char ids_line[64];
    snprintf(ids_line, sizeof(ids_line), "Konfiguriert: %s", ids_buf[0] != '\0' ? ids_buf : "-");
    lv_obj_t* ids_label = lv_label_create(content);
    lv_label_set_text(ids_label, ids_line);
    theme::ApplyMsgboxFont(ids_label);

    // Both forms, not just .local: mDNS resolution isn't reliable on every router/
    // phone/OS combination, and the plain IP always works as a fallback.
    char ip[16];
    state::State().GetIpAddress(ip, sizeof(ip));
    char url_line[96];
    snprintf(url_line, sizeof(url_line), "Bitte prüfen unter: http://%s.local\noder: http://%s", cfg.device_name, ip);
    lv_obj_t* url_label = lv_label_create(content);
    lv_label_set_text(url_label, url_line);
    lv_label_set_long_mode(url_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(url_label, lv_pct(100));
    theme::ApplyMsgboxFont(url_label);
}

void RefreshTick(lv_timer_t* /*timer*/) {
    float chargepoints_total_w = 0;
    bool any_chargepoint_valid = false;
    int8_t jump_candidate = -1;
    for (uint8_t i = 0; i < g_chargepoint_cards.size(); ++i) {
        openwb::ChargepointStatus cp = state::State().GetChargepointStatus(i);
        RefreshChargepointCard(g_chargepoint_cards[i], cp);
        if (cp.valid) {
            chargepoints_total_w += cp.power_w;
            any_chargepoint_valid = true;

            // Plugging in elsewhere is only interesting the moment it happens (not
            // "still plugged in"); charging starting or stopping is interesting both
            // ways, matching evcc-garage-display's own description of this behavior.
            if (g_seeded[i] &&
                ((cp.plugged && !g_prev_plugged[i]) || cp.charging != g_prev_charging[i])) {
                jump_candidate = static_cast<int8_t>(i);
            }
            g_prev_plugged[i] = cp.plugged;
            g_prev_charging[i] = cp.charging;
            g_seeded[i] = true;
        }
    }

    if (jump_candidate >= 0 && !widgets::RecentlyNavigated(kAutoJumpNavGuardMs)) {
        if (g_pager != nullptr) {
            widgets::JumpPagerTo(g_pager, static_cast<uint32_t>(jump_candidate) / g_cards_per_page);
        } else if (g_chargepoint_scroll_row != nullptr) {
            widgets::ScrollIntoViewSuppressingNav(g_chargepoint_cards[jump_candidate]);
        }
    }

#ifdef ARDUINO_ESP32P4_DEV
    // Timing breadcrumb for the "how long until everything shows up" investigation — see
    // openwb_mqtt.cpp's two and RefreshGraphHeader's own. One-shot: only the first time
    // any chargepoint goes valid after this screen was (re)built is interesting.
    static bool logged_first_valid_chargepoint = false;
    if (!logged_first_valid_chargepoint && any_chargepoint_valid) {
        logged_first_valid_chargepoint = true;
        char msg[64];
        snprintf(msg, sizeof(msg), "first valid chargepoint data %lums after screen shown",
                 static_cast<unsigned long>(lv_tick_get() - g_status_screen_shown_at_ms));
        util::LogInfo("screen_status", msg);
    }
#endif

    // The hint only ever warns that data hasn't arrived *yet* — once it has, the warning
    // is simply stale, not something to make someone dismiss by hand. Closing it here
    // mirrors the close button's own effect (same LV_EVENT_DELETE clears the handle).
    if (g_no_data_hint_mbox != nullptr && any_chargepoint_valid) {
        lv_msgbox_close(g_no_data_hint_mbox);
    }

    if (!g_shown_no_data_hint && !any_chargepoint_valid && !g_chargepoint_cards.empty() &&
        state::State().IsMqttConnected() &&
        lv_tick_get() - g_status_screen_shown_at_ms >= kNoDataHintGraceMs) {
        g_shown_no_data_hint = true;
        ShowNoChargepointDataHint();
    }

    openwb::GlobalStatus global = state::State().GetGlobalStatus();
    if (!global.valid) return;

    const theme::Palette& colors = theme::Colors(config::Store().Get().dark_mode);

    // Grid/battery sign splits import/charging (demand) from export/discharging (supply).
    float grid_import_w = global.grid_power_w > 0 ? global.grid_power_w : 0;
    float grid_export_w = global.grid_power_w < 0 ? -global.grid_power_w : 0;
    float battery_charging_w = global.battery_power_w > 0 ? global.battery_power_w : 0;
    float battery_discharging_w = global.battery_power_w < 0 ? -global.battery_power_w : 0;

    if (g_supply_bar != nullptr) {
        FlowItem supply_candidates[kSupplySlots] = {
            {icon::Glyph::kSun, colors.pv, global.pv_power_w},
            {icon::Glyph::kBolt, colors.grid, grid_import_w},
            {icon::Glyph::kBattery, colors.battery, battery_discharging_w},
        };
        FlowItem supply_active[kSupplySlots];
        uint8_t supply_count = FilterNonZero(supply_candidates, kSupplySlots, supply_active);
        ApplySortedSlots(supply_active, supply_count, kSupplySlots, g_supply_icon_labels,
                          g_supply_value_labels, g_supply_bar);
    }

    if (g_demand_bar != nullptr) {
        FlowItem demand_candidates[kDemandSlots] = {
            {icon::Glyph::kEvCharger, colors.chargepoint, chargepoints_total_w},
            {icon::Glyph::kBattery, colors.battery, battery_charging_w},
            {icon::Glyph::kBolt, colors.grid, grid_export_w},
            {icon::Glyph::kPlug, colors.consumer, global.consumer_power_w},
            {icon::Glyph::kHome, colors.muted, global.home_consumption_w},
            {icon::Glyph::kGauge, colors.grid, global.meter_power_w},
        };
        FlowItem demand_active[kDemandSlots];
        uint8_t demand_count = FilterNonZero(demand_candidates, kDemandSlots, demand_active);
        ApplySortedSlots(demand_active, demand_count, kDemandSlots, g_demand_icon_labels,
                          g_demand_value_labels, g_demand_bar);
    }

    RefreshGraph();
}

// True on a wide landscape panel (the JC8012P4A1C's 1280x800, rotated) — false on the
// ESP32-4848S040C's 480x480, which always takes the existing portrait/single-card layout
// below regardless of this check.
bool IsLandscapeWide() {
    lv_display_t* disp = lv_display_get_default();
    return lv_display_get_horizontal_resolution(disp) > lv_display_get_vertical_resolution(disp);
}

// Up to this many chargepoint cards share one screen/pager page in the landscape layout;
// more than this pages/swipes, same as the portrait layout's one-card-per-page.
constexpr uint8_t kLandscapeCardsPerPage = 3;

// Shared by CreateChargepointRow, BuildLandscapeStatusScreen and ComputeLandscapeCardWidth
// below — a single source of truth so the three stay in sync; drifting apart would silently
// overflow the row or leave a gap, not fail to build.
constexpr lv_coord_t kLandscapeScreenPad = 12;
constexpr lv_coord_t kLandscapeCardGap = 12;

// Transparent flex row, full width, only as tall as the (compact, fixed-height)
// chargepoint cards inside it need — unlike widgets::CreateGroupRow, the cards inside
// flex-grow horizontally to share the row's width evenly.
lv_obj_t* CreateChargepointRow(lv_obj_t* parent) {
    lv_obj_t* row = lv_obj_create(parent);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(row, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(row, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_column(row, kLandscapeCardGap, LV_PART_MAIN);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    return row;
}

// LV_EVENT_SCROLL_END handler for the scrollable (>kLandscapeCardsPerPage cards) variant
// of CreateChargepointRow — LV_SCROLL_SNAP_START snaps every snappable card's own start
// to the row's start, including the last one, which (whenever the final page has fewer
// than kLandscapeCardsPerPage cards) sits further right than the row's natural scroll
// end, so snapping to it overshoots: the last card ends up at the row's *left* edge with
// blank space trailing it, instead of stopping with the last card flush against the
// right edge. lv_obj_get_scroll_right returning negative means exactly this overshoot
// (see its own doc comment) — scroll back by that amount to land on the natural end.
// lv_obj_scroll_by's dx is the content's own on-screen offset, the inverse of
// lv_obj_get_scroll_x (see lv_obj_scroll_by_raw: `scroll.x += dx`, vs. get_scroll_x's
// `return -scroll.x`) — so undoing a negative overshoot here takes +|overshoot|, i.e.
// -overshoot, not overshoot itself.
void ClampChargepointRowOverscroll(lv_event_t* e) {
    auto* row = static_cast<lv_obj_t*>(lv_event_get_target(e));
    int32_t overshoot = lv_obj_get_scroll_right(row);
    if (overshoot < 0) lv_obj_scroll_by(row, -overshoot, 0, LV_ANIM_ON);
}

// Landscape layout's power-history graph — PV/Netz/Speicher/Ladepunkte/Hausverbrauch/
// Verbraucher plus battery SoC, mirroring quartz's own categories (see GraphSample's
// house_w/consumer_w/battery_soc_pct comments for the one deliberate gap: no separate
// "Zähler" category) — in a live (rolling MQTT feed) or day (getDailyLog) mode toggled by
// its own header button. Grows to fill whatever's left after the status bar/flow panel/
// chargepoint row above take their own (content-sized) height, rather than a fixed
// height, so it's as big as the rest of the layout allows.
void CreatePowerHistoryGraphPanel(lv_obj_t* parent) {
    const theme::Palette& colors = theme::Colors(config::Store().Get().dark_mode);
    const lv_color_t series_colors[widgets::kPowerGraphSeriesCount] = {
        colors.pv, colors.grid, colors.battery, colors.chargepoint, colors.muted, colors.consumer,
    };
    static const char* const kSeriesLabels[widgets::kPowerGraphSeriesCount] = {
        "Erzeugung", "Netz", "Speicher", "Ladepunkte", "Hausverbrauch", "Verbraucher",
    };
    // Battery SoC shares "Speicher"'s own color (same physical battery; dashed vs. solid
    // on power_history_graph.cpp's overlay chart distinguishes the percentage line from
    // the watts line) rather than a separate accent color.
    g_power_graph = widgets::CreatePowerHistoryGraph(parent, series_colors, kSeriesLabels,
                                                       widgets::kPowerGraphSeriesCount, colors.battery,
                                                       widgets::kPowerGraphMaxPoints, OnGraphModeTapped,
                                                       OnGraphPrevDayTapped, OnGraphNextDayTapped,
                                                       OnGraphTodayTapped, nullptr);
    RefreshGraphHeader();
}

// The width kLandscapeCardsPerPage cards get sharing a row evenly — used as a *fixed*
// card width regardless of how many cards actually exist, so 1 or 2 configured
// chargepoints stay the same size a 3rd would make them, just centered in the row with
// blank space either side, instead of stretching to fill it.
// CreateChargepointRow's own pad_all(0)/pad_column accounts for the rest of the row's
// width; kLandscapeScreenPad mirrors BuildLandscapeStatusScreen's own pad_all.
lv_coord_t ComputeLandscapeCardWidth() {
    lv_display_t* disp = lv_display_get_default();
    lv_coord_t row_width = lv_display_get_horizontal_resolution(disp) - 2 * kLandscapeScreenPad;
    return (row_width - kLandscapeCardGap * (kLandscapeCardsPerPage - 1)) / kLandscapeCardsPerPage;
}

// Landscape layout: status bar, flow panel, power-history graph, then chargepoint cards
// in a row. Up to kLandscapeCardsPerPage cards get a fixed width (ComputeLandscapeCardWidth,
// the same size kLandscapeCardsPerPage of them would get sharing the row evenly), centered
// in the row when there are fewer; beyond that, cards get the same fixed width inside a
// single horizontally-scrolling, scroll-snapping row, so an extra card peeks in at the
// row's right edge instead of splitting into pages — which, for a count not divisible by
// kLandscapeCardsPerPage, would otherwise leave a last page with too few cards stretched
// to the full row width.
void BuildLandscapeStatusScreen(lv_obj_t* screen, uint8_t chargepoint_count) {
    lv_obj_set_flex_flow(screen, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(screen, kLandscapeScreenPad, LV_PART_MAIN);
    lv_obj_set_style_pad_row(screen, 10, LV_PART_MAIN);

    lv_obj_t* status_bar = widgets::CreateStatusBar(screen);
    widgets::AddLichterketteBackground(status_bar);
    widgets::SetConnectionIconTapCallback(status_bar, OnConnectionIconTapped, nullptr);

    CreateGlobalPanel(screen);
    CreatePowerHistoryGraphPanel(screen);

    const config::AppConfig& cfg = config::Store().Get();
    lv_obj_t* row = CreateChargepointRow(screen);

    lv_coord_t card_width = ComputeLandscapeCardWidth();

    if (chargepoint_count <= kLandscapeCardsPerPage) {
        g_cards_per_page = chargepoint_count > 0 ? chargepoint_count : 1;
        // Centers the (fixed-width) cards in the row instead of letting flex stretch them
        // to fill it, for the common case of fewer than kLandscapeCardsPerPage configured.
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        for (uint8_t i = 0; i < chargepoint_count; ++i) {
            lv_obj_t* card = CreateChargepointCard(row, config::GetChargepointId(cfg, i), /*compact=*/true);
            lv_obj_set_width(card, card_width);
            g_chargepoint_cards.push_back(card);
        }
    } else {
        g_cards_per_page = 1; // no fixed page size anymore — see g_chargepoint_scroll_row

        lv_obj_add_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scroll_dir(row, LV_DIR_HOR);
        lv_obj_set_scroll_snap_x(row, LV_SCROLL_SNAP_START);
        lv_obj_set_scrollbar_mode(row, LV_SCROLLBAR_MODE_AUTO);
        lv_obj_add_event_cb(row, widgets::NoteScrollBeginAsNav, LV_EVENT_SCROLL_BEGIN, nullptr);
        lv_obj_add_event_cb(row, ClampChargepointRowOverscroll, LV_EVENT_SCROLL_END, nullptr);
        g_chargepoint_scroll_row = row;

        for (uint8_t i = 0; i < chargepoint_count; ++i) {
            lv_obj_t* card = CreateChargepointCard(row, config::GetChargepointId(cfg, i), /*compact=*/true);
            lv_obj_set_width(card, card_width);
            lv_obj_add_flag(card, LV_OBJ_FLAG_SNAPPABLE);
            g_chargepoint_cards.push_back(card);
        }
    }
}

} // namespace

void ShowStatusScreen(uint8_t chargepoint_count) {
    // Captured before creating the new screen so it can be freed below instead of
    // leaking — this runs again on every automatic dark/light schedule flip, not just
    // once at boot.
    lv_obj_t* old_screen = lv_screen_active();

    // Grace period/hint state is seeded once per boot, not on every call — otherwise a
    // scheduled dark/light flip (which also calls this) would reset the 10s grace timer
    // and the shown-once flag, popping the hint back up on every later flip instead of
    // at most once until the user fixes the chargepoint IDs or reboots.
    static bool hint_state_initialized = false;
    if (!hint_state_initialized) {
        hint_state_initialized = true;
        g_status_screen_shown_at_ms = lv_tick_get();
        g_shown_no_data_hint = false;
    }

    lv_obj_t* screen = lv_obj_create(nullptr);
    lv_obj_add_style(screen, theme::ScreenStyle(), LV_PART_MAIN);
    g_chargepoint_cards.clear();
    g_supply_bar = g_demand_bar = nullptr;
    for (uint8_t i = 0; i < kSupplySlots; ++i) g_supply_icon_labels[i] = g_supply_value_labels[i] = nullptr;
    for (uint8_t i = 0; i < kDemandSlots; ++i) g_demand_icon_labels[i] = g_demand_value_labels[i] = nullptr;
    g_power_graph = widgets::PowerHistoryGraphHandles{};
    g_graph_mode = GraphMode::kLive; // same reset-on-rebuild treatment as g_pager below
    g_pager = nullptr;
    g_chargepoint_scroll_row = nullptr;
    g_cards_per_page = 1;
    for (uint8_t i = 0; i < config::AppConfig::kMaxChargepoints; ++i) g_seeded[i] = false;

    if (IsLandscapeWide()) {
        BuildLandscapeStatusScreen(screen, chargepoint_count);
    } else if (chargepoint_count <= 1) {
        // No pager (only one card either way) — but the flow panel still shows, same as
        // with multiple chargepoints.
        lv_obj_set_flex_flow(screen, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_all(screen, 12, LV_PART_MAIN);
        lv_obj_set_style_pad_row(screen, 8, LV_PART_MAIN);

        lv_obj_t* status_bar = widgets::CreateStatusBar(screen);
        widgets::AddLichterketteBackground(status_bar);
        widgets::SetConnectionIconTapCallback(status_bar, OnConnectionIconTapped, nullptr);

        CreateGlobalPanel(screen);

        lv_obj_t* card = CreateChargepointCard(screen, /*chargepoint_id=*/
                                                config::GetChargepointId(config::Store().Get(), 0));
        lv_obj_set_width(card, lv_pct(100));
        lv_obj_set_flex_grow(card, 1);
        g_chargepoint_cards.push_back(card);
    } else {
        lv_obj_set_flex_flow(screen, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_all(screen, 12, LV_PART_MAIN);
        lv_obj_set_style_pad_row(screen, 12, LV_PART_MAIN);

        lv_obj_t* status_bar = widgets::CreateStatusBar(screen);
        widgets::AddLichterketteBackground(status_bar);
        widgets::SetConnectionIconTapCallback(status_bar, OnConnectionIconTapped, nullptr);

        CreateGlobalPanel(screen);

        lv_obj_t* pager = widgets::CreateGesturePager(screen);
        lv_obj_set_width(pager, lv_pct(100));
        lv_obj_set_flex_grow(pager, 1);
        g_pager = pager;

        const config::AppConfig& cfg = config::Store().Get();
        for (uint8_t i = 0; i < chargepoint_count && i < config::AppConfig::kMaxChargepoints; ++i) {
            lv_obj_t* tile = widgets::CreatePagerTile(pager, i);
            lv_obj_t* card = CreateChargepointCard(tile, config::GetChargepointId(cfg, i));
            SetNameTapCallback(card, widgets::AdvancePagerFromTap, pager); // tap-to-advance alongside swipe
            g_chargepoint_cards.push_back(card);
        }
        widgets::CreatePageDots(screen, pager);
    }

    lv_screen_load(screen);

    StopRefreshTimer();
    g_refresh_timer = lv_timer_create(RefreshTick, kRefreshIntervalMs, nullptr);
#ifdef ARDUINO_ESP32P4_DEV
    g_pinch_active = false;
    if (g_power_graph.chart != nullptr) {
        g_gesture_timer = lv_timer_create(GestureTick, kGestureTimerIntervalMs, nullptr);
    }
#endif

    // Deleted last, after the new screen is active: frees the previous screen's whole
    // widget tree (status bar, mode switches, chargepoint cards and their heap state via
    // each widget's own LV_EVENT_DELETE handler) instead of leaking it.
    if (old_screen != nullptr && old_screen != screen) lv_obj_del(old_screen);
}

lv_obj_t* DebugGetFirstChargepointCard() {
    return g_chargepoint_cards.empty() ? nullptr : g_chargepoint_cards[0];
}

void DebugShowWifiResetPrompt() { ShowWifiResetPrompt(); }

void StopRefreshTimer() {
    if (g_refresh_timer != nullptr) {
        lv_timer_del(g_refresh_timer);
        g_refresh_timer = nullptr;
    }
#ifdef ARDUINO_ESP32P4_DEV
    // Same use-after-free risk GestureTick's own screen-switch callers guard against by
    // calling this function at all (see screen_ota_progress.cpp/screen_touch_calibration.cpp):
    // it reads g_power_graph.chart, which is only valid while this status screen is active.
    if (g_gesture_timer != nullptr) {
        lv_timer_del(g_gesture_timer);
        g_gesture_timer = nullptr;
    }
#endif
}

} // namespace screens
