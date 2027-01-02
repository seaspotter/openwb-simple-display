#include "screen_chargepoint.h"

#include <cstdlib>
#include <cstring>

#include "config/config_store.h"
#include "net/net_task.h"
#include "state/app_state.h"
#include "ui/theme/fonts/fonts.h"
#include "ui/theme/theme_colors.h"
#include "ui/theme/theme_quartz.h"
#include "ui/ui_events.h"
#include "ui/widgets/christmas_decor.h"
#include "ui/widgets/format_power.h"
#include "ui/widgets/layout_helpers.h"
#include "ui/widgets/mode_switch.h"

namespace screens {
namespace {

constexpr float kCurrentStepAmps = 1.0f;
constexpr float kCurrentMinAmps = 6.0f;
constexpr float kCurrentMaxAmps = 32.0f;

// While a chargepoint keeps charging, re-trigger the reindeer flyover every so often
// instead of just once at the start — randomized within this range so it averages out to
// roughly 2 flights every 5-10 minutes, per the user's own ask, rather than a fixed,
// noticeably mechanical cadence.
constexpr uint32_t kMinFlyoverIntervalMs = 150000; // 2.5 min
constexpr uint32_t kMaxFlyoverIntervalMs = 300000; // 5 min

uint32_t RandomFlyoverIntervalMs() {
    return kMinFlyoverIntervalMs + static_cast<uint32_t>(rand()) % (kMaxFlyoverIntervalMs - kMinFlyoverIntervalMs);
}

// Keyed by the real MQTT chargepoint id (not a per-widget field) and kept at file scope so
// the pacing survives a ShowStatusScreen() rebuild — ApplyDarkModeSchedule/
// ApplySeasonalDecorSchedule (lvgl_port.cpp) can rebuild the whole screen (and every
// ChargepointCardWidgets with it) mid-charge on their own 30s schedule tick; without this,
// that rebuild would silently reset per-widget pacing state and fire an out-of-schedule
// flyover the moment it next refreshes.
struct FlyoverPacing {
    uint8_t chargepoint_id = 0; // 0 = unused slot; openWB chargepoint ids start at 1
    bool was_charging = false;
    uint32_t last_flyover_ms = 0;
    uint32_t next_interval_ms = 0; // the randomized interval chosen at the last flyover
};
FlyoverPacing g_flyover_pacing[config::AppConfig::kMaxChargepoints];

FlyoverPacing& PacingFor(uint8_t chargepoint_id) {
    for (auto& p : g_flyover_pacing) {
        if (p.chargepoint_id == chargepoint_id) return p;
    }
    for (auto& p : g_flyover_pacing) {
        if (p.chargepoint_id == 0) {
            p.chargepoint_id = chargepoint_id;
            return p;
        }
    }
    // Every slot already claimed by a different id than requested — can only happen if
    // more than kMaxChargepoints distinct ids are ever passed in, which the rest of this
    // app already assumes can't happen (see AppConfig::kMaxChargepoints). Reusing slot 0
    // just means that other chargepoint's own pacing resets, not a crash.
    g_flyover_pacing[0].chargepoint_id = chargepoint_id;
    return g_flyover_pacing[0];
}

struct ChargepointCardWidgets {
    uint8_t chargepoint_id;

    // Looked up by SetNameTapCallback — not safe to assume it's card's child index 0
    // anymore now that AddCardBackgroundTree sends its own image to the back (index 0)
    // of the card's z-order.
    lv_obj_t* header_row;
    lv_obj_t* name_label;
    lv_obj_t* lock_icon_label;
    lv_obj_t* state_label;
    lv_obj_t* status_box_label;
    lv_obj_t* vehicle_name_label;
    lv_obj_t* soc_label;
    // Cached each RefreshChargepointCard so OnSocTapped (fired later, on a touch) doesn't
    // need to re-derive them: the last-known value to prefill the editor with, and
    // whether the connected vehicle's soc_module is actually "manual" right now (the
    // editor would otherwise look editable but have no effect — see
    // DiscoveredVehicle::soc_is_manual's own comment).
    float soc_percent = -1;
    bool manual_soc_editable = false;

    lv_obj_t* mode_switch;
    float instant_current_a = 0; // cached "Ladestrom" target, read by OnSettingsTapped

    lv_obj_t* stat_power_label;
    lv_obj_t* stat_phases_label;
    lv_obj_t* stat_current_label;
    lv_obj_t* stat_charged_label;
    // Its own flex sibling, not one of the fixed stat columns above — stats_row's
    // space-between alignment pins it to the card's right edge regardless of how wide
    // the other stats are, and it's hidden outright (not just its content) when the
    // current mode has no limit set, matching quartz web's v-if on the Ziel StatBlock.
    lv_obj_t* goal_col;
    lv_obj_t* stat_goal_label;

    bool locked = false;
    openwb::ChargeMode current_mode = openwb::ChargeMode::kStop;

    // Cached from the latest status, read by OnSettingsTapped when building the popup.
    char instant_limit_type[8] = "none";
    float instant_limit_soc = 0;
    float instant_limit_amount_kwh = 0;
    char pv_limit_type[8] = "none";
    float pv_limit_soc = 0;
    float pv_limit_amount_kwh = 0;
    float max_price_eco_ct = 0;
};

ChargepointCardWidgets* WidgetsOf(lv_obj_t* card) {
    return static_cast<ChargepointCardWidgets*>(lv_obj_get_user_data(card));
}

// Without this, re-creating the status screen (e.g. on every automatic dark/light
// transition, once per configured chargepoint) would leak one ChargepointCardWidgets
// block per card.
void OnCardDeleted(lv_event_t* e) {
    delete static_cast<ChargepointCardWidgets*>(lv_event_get_user_data(e));
}

// Fresh per-popup-open state, same lifetime pattern as LimitEditorState — seeded from
// the latest known real value every time the popup is opened, rather than a long-lived
// field on ChargepointCardWidgets that only ever reflected local taps and never the
// actual configured current (e.g. set from the browser).
struct CurrentEditorState {
    uint8_t chargepoint_id;
    float current_a;
    lv_obj_t* value_label;
};

void OnCurrentStep(lv_event_t* e) {
    auto* state = static_cast<CurrentEditorState*>(lv_event_get_user_data(e));
    lv_obj_t* btn = static_cast<lv_obj_t*>(lv_event_get_target(e));
    intptr_t direction = reinterpret_cast<intptr_t>(lv_obj_get_user_data(btn));

    state->current_a += static_cast<float>(direction) * kCurrentStepAmps;
    if (state->current_a < kCurrentMinAmps) state->current_a = kCurrentMinAmps;
    if (state->current_a > kCurrentMaxAmps) state->current_a = kCurrentMaxAmps;

    lv_label_set_text_fmt(state->value_label, "%.0f A", state->current_a);
    ui::RequestChargecurrentDebounced(state->chargepoint_id, state->current_a);
}

// Circular icon badge matching Quartz's plug-state badge (openWB/core#4539). Same
// padding as the lock/settings icons next to it, so all three circles match in size.
void ApplyIconBadgeStyle(lv_obj_t* icon_label, lv_color_t color, bool tinted) {
    lv_obj_set_style_radius(icon_label, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_pad_all(icon_label, 4, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(icon_label, tinted ? static_cast<lv_opa_t>(46) : LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(icon_label, tinted ? color : theme::Colors(config::Store().Get().dark_mode).bg,
                               LV_PART_MAIN);
    lv_obj_set_style_text_color(icon_label, tinted ? color : theme::Colors(config::Store().Get().dark_mode).muted,
                                 LV_PART_MAIN);
}

// Fixed width, not flex_grow: each stat keeps its own position regardless of how many
// digits its neighbors' values happen to have this tick.
lv_obj_t* CreateStatColumn(lv_obj_t* parent, const char* label_text, lv_coord_t width) {
    const theme::Palette& colors = theme::Colors(config::Store().Get().dark_mode);

    lv_obj_t* col = lv_obj_create(parent);
    lv_obj_set_style_bg_opa(col, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(col, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(col, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_row(col, 2, LV_PART_MAIN);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_size(col, width, LV_SIZE_CONTENT);
    lv_obj_remove_flag(col, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* label = lv_label_create(col);
    lv_label_set_text(label, label_text);
    lv_obj_set_style_text_font(label, &font_sans_11, LV_PART_MAIN);
    lv_obj_set_style_text_color(label, colors.muted, LV_PART_MAIN);

    return col;
}

void OnLockToggle(lv_event_t* e) {
    auto* widgets = static_cast<ChargepointCardWidgets*>(lv_event_get_user_data(e));
    widgets->locked = !widgets->locked;

    net::CommandRequest req{};
    req.type = net::CommandType::kSetChargepointLock;
    req.chargepoint_id = widgets->chargepoint_id;
    req.locked = widgets->locked;
    net::EnqueueCommand(req);

    const theme::Palette& colors = theme::Colors(config::Store().Get().dark_mode);
    char utf8[4];
    icon::Utf8Encode(widgets->locked ? icon::Glyph::kLock : icon::Glyph::kLockOpen, utf8);
    lv_label_set_text(widgets->lock_icon_label, utf8);
    lv_obj_set_style_text_color(widgets->lock_icon_label, widgets->locked ? colors.error : colors.pv,
                                  LV_PART_MAIN);
}

const char* ModeTitle(openwb::ChargeMode mode) {
    switch (mode) {
        case openwb::ChargeMode::kInstant: return "Sofortladen";
        case openwb::ChargeMode::kPv: return "PV-Laden";
        case openwb::ChargeMode::kTarget: return "Zielladen";
        case openwb::ChargeMode::kEco: return "Eco-Laden";
        case openwb::ChargeMode::kStop: return "Gestoppt";
    }
    return "Einstellungen";
}

// A muted "eyebrow" label matching CreateStatColumn's style, for a setting's name
// inside the popup.
lv_obj_t* CreateSettingLabel(lv_obj_t* parent, const char* text) {
    const theme::Palette& colors = theme::Colors(config::Store().Get().dark_mode);
    lv_obj_t* label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, &font_sans_11, LV_PART_MAIN);
    lv_obj_set_style_text_color(label, colors.muted, LV_PART_MAIN);
    return label;
}

// A centered -/value/+ row; `on_step` receives the row's own user_data (set by the
// caller) and the clicked button's direction (-1/+1) via its own user_data.
lv_obj_t* CreateStepperRow(lv_obj_t* parent, lv_event_cb_t on_step, void* user_data,
                            lv_obj_t** out_value_label) {
    lv_obj_t* row = lv_obj_create(parent);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(row, 0, LV_PART_MAIN);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);

    lv_obj_t* minus_btn = lv_button_create(row);
    lv_obj_add_style(minus_btn, theme::FlatButtonStyle(), LV_PART_MAIN);
    lv_obj_set_user_data(minus_btn, reinterpret_cast<void*>(-1));
    lv_label_set_text(lv_label_create(minus_btn), "-");
    // A single "-"/"+" glyph with no explicit padding is a small target for a frequently
    // tapped control (current adjustment) — same fix as the icon-only touch targets.
    lv_obj_set_ext_click_area(minus_btn, 12);
    lv_obj_add_event_cb(minus_btn, on_step, LV_EVENT_CLICKED, user_data);

    *out_value_label = lv_label_create(row);
    lv_obj_set_style_pad_hor(*out_value_label, 12, LV_PART_MAIN);

    lv_obj_t* plus_btn = lv_button_create(row);
    lv_obj_add_style(plus_btn, theme::FlatButtonStyle(), LV_PART_MAIN);
    lv_obj_set_user_data(plus_btn, reinterpret_cast<void*>(1));
    lv_label_set_text(lv_label_create(plus_btn), "+");
    lv_obj_set_ext_click_area(plus_btn, 12);
    lv_obj_add_event_cb(plus_btn, on_step, LV_EVENT_CLICKED, user_data);

    return row;
}

// Like CreateStepperRow, but with a coarse and a fine step on each side of the value
// (-coarse, -fine, value, +fine, +coarse) — for a value like a price where a single
// step size is either too slow to reach or too coarse to land on precisely.
lv_obj_t* CreateFourButtonStepperRow(lv_obj_t* parent, lv_event_cb_t on_step, void* user_data,
                                       intptr_t fine_step, intptr_t coarse_step,
                                       lv_obj_t** out_value_label) {
    lv_obj_t* row = lv_obj_create(parent);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(row, 0, LV_PART_MAIN);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 4, LV_PART_MAIN);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);

    auto add_button = [&](const char* text, intptr_t step) {
        lv_obj_t* btn = lv_button_create(row);
        lv_obj_add_style(btn, theme::FlatButtonStyle(), LV_PART_MAIN);
        lv_obj_set_user_data(btn, reinterpret_cast<void*>(step));
        lv_label_set_text(lv_label_create(btn), text);
        lv_obj_add_event_cb(btn, on_step, LV_EVENT_CLICKED, user_data);
    };

    add_button("--", -coarse_step);
    add_button("-", -fine_step);

    *out_value_label = lv_label_create(row);
    lv_obj_set_style_pad_hor(*out_value_label, 8, LV_PART_MAIN);

    add_button("+", fine_step);
    add_button("++", coarse_step);

    return row;
}

constexpr const char* kLimitTypeButtonMap[] = {"Keine", "SoC", "Menge", ""};

// Sofortladen/PV-Laden's "Ladebegrenzung" (none/soc/amount) editor — same shape for
// both modes, just a different pair of simpleAPI topics (see SetInstantLimit*/SetPvLimit*
// in openwb_mqtt.h). Heap-allocated per popup-open, same lifetime pattern as
// ModeSwitchUserData: leaked when the popup (and its widgets) are destroyed, like every
// other per-screen widget struct in this project.
struct LimitEditorState {
    uint8_t chargepoint_id;
    bool is_pv;
    float soc_value;
    float amount_value;
    lv_obj_t* soc_row;
    lv_obj_t* amount_row;
    lv_obj_t* soc_value_label;
    lv_obj_t* amount_value_label;
};

void OnLimitSocStep(lv_event_t* e) {
    auto* state = static_cast<LimitEditorState*>(lv_event_get_user_data(e));
    lv_obj_t* btn = static_cast<lv_obj_t*>(lv_event_get_target(e));
    intptr_t dir = reinterpret_cast<intptr_t>(lv_obj_get_user_data(btn));

    state->soc_value += static_cast<float>(dir) * 1.0f;
    if (state->soc_value < 0) state->soc_value = 0;
    if (state->soc_value > 100) state->soc_value = 100;
    lv_label_set_text_fmt(state->soc_value_label, "%.0f %%", state->soc_value);

    net::CommandRequest req{};
    req.type = state->is_pv ? net::CommandType::kSetPvLimitSoc : net::CommandType::kSetInstantLimitSoc;
    req.chargepoint_id = state->chargepoint_id;
    req.value = state->soc_value;
    net::EnqueueCommand(req);
}

void OnLimitAmountStep(lv_event_t* e) {
    auto* state = static_cast<LimitEditorState*>(lv_event_get_user_data(e));
    lv_obj_t* btn = static_cast<lv_obj_t*>(lv_event_get_target(e));
    intptr_t dir = reinterpret_cast<intptr_t>(lv_obj_get_user_data(btn));

    state->amount_value += static_cast<float>(dir) * 1.0f;
    if (state->amount_value < 1) state->amount_value = 1;
    if (state->amount_value > 50) state->amount_value = 50;
    lv_label_set_text_fmt(state->amount_value_label, "%.0f kWh", state->amount_value);

    net::CommandRequest req{};
    req.type = state->is_pv ? net::CommandType::kSetPvLimitAmount : net::CommandType::kSetInstantLimitAmount;
    req.chargepoint_id = state->chargepoint_id;
    req.value = state->amount_value;
    net::EnqueueCommand(req);
}

void OnLimitTypeChanged(lv_event_t* e) {
    auto* state = static_cast<LimitEditorState*>(lv_event_get_user_data(e));
    lv_obj_t* obj = static_cast<lv_obj_t*>(lv_event_get_target(e));
    uint32_t selected = lv_buttonmatrix_get_selected_button(obj);
    if (selected == LV_BUTTONMATRIX_BUTTON_NONE) return;

    const char* type = selected == 0 ? "none" : selected == 1 ? "soc" : "amount";
    net::CommandRequest req{};
    req.type = state->is_pv ? net::CommandType::kSetPvLimitType : net::CommandType::kSetInstantLimitType;
    req.chargepoint_id = state->chargepoint_id;
    strlcpy(req.limit_type, type, sizeof(req.limit_type));
    net::EnqueueCommand(req);

    // VALUE_CHANGED fires on PRESS, but lv_buttonmatrix only flips its own internal
    // checked bit later, on RELEASE — setting it here too makes the pill move the
    // instant the tap registers, instead of depending on that separate, later step.
    lv_buttonmatrix_clear_button_ctrl_all(obj, LV_BUTTONMATRIX_CTRL_CHECKED);
    lv_buttonmatrix_set_button_ctrl(obj, selected, LV_BUTTONMATRIX_CTRL_CHECKED);
    lv_obj_invalidate(obj);

    lv_obj_add_flag(state->soc_row, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(state->amount_row, LV_OBJ_FLAG_HIDDEN);
    if (selected == 1) lv_obj_remove_flag(state->soc_row, LV_OBJ_FLAG_HIDDEN);
    else if (selected == 2) lv_obj_remove_flag(state->amount_row, LV_OBJ_FLAG_HIDDEN);
}

void CreateLimitEditor(lv_obj_t* parent, uint8_t chargepoint_id, bool is_pv, const char* initial_type,
                        float initial_soc, float initial_amount) {
    const theme::Palette& colors = theme::Colors(config::Store().Get().dark_mode);
    auto* state = new LimitEditorState{chargepoint_id, is_pv,  initial_soc, initial_amount,
                                        nullptr,         nullptr, nullptr,     nullptr};

    CreateSettingLabel(parent, "Ladebegrenzung");

    // A plain lv_buttonmatrix inside an lv_msgbox doesn't pick up the theme's own
    // checked-state coloring the way the main mode switch (a direct screen child) does
    // — same family of inheritance quirk as lv_msgbox's font (see ApplyMsgboxFont), just
    // for state styling instead. Setting it explicitly here, rather than relying on
    // theme defaults, is what actually makes the active option visible.
    lv_obj_t* matrix = lv_buttonmatrix_create(parent);
    // Unlike lv_button, lv_buttonmatrix never clears the base lv_obj default of
    // SCROLLABLE — with the display's low touch-scroll threshold, a tap with any jitter
    // could still be consumed as the matrix trying to scroll itself, aborting the click.
    lv_obj_remove_flag(matrix, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(matrix, lv_pct(100), 36);
    // No shared pill background — each option is its own bordered, square-rounded box,
    // matching quartz web's BaseSegmentedControl.vue (the same "Begrenzung" selector).
    lv_obj_set_style_bg_opa(matrix, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(matrix, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(matrix, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_column(matrix, 6, LV_PART_MAIN);
    lv_obj_set_style_radius(matrix, theme::kRadiusSmall, LV_PART_ITEMS);
    lv_obj_set_style_border_width(matrix, 1, LV_PART_ITEMS);
    lv_obj_set_style_border_color(matrix, colors.border, LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(matrix, LV_OPA_TRANSP, LV_PART_ITEMS);
    lv_obj_set_style_shadow_width(matrix, 0, LV_PART_ITEMS);
    lv_obj_set_style_text_color(matrix, colors.text, LV_PART_ITEMS);
    lv_obj_set_style_border_color(matrix, colors.accent, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_bg_opa(matrix, LV_OPA_COVER, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(matrix, colors.accent, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(matrix, lv_color_white(), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_buttonmatrix_set_map(matrix, kLimitTypeButtonMap);
    lv_buttonmatrix_set_one_checked(matrix, true);
    // Without CHECKABLE, tapping a button still fires VALUE_CHANGED (so the MQTT write
    // goes out) but LVGL never moves its own internal checked bit — the exact bug
    // reported: the write takes effect, but the active option never visibly changes.
    lv_buttonmatrix_set_button_ctrl_all(matrix, LV_BUTTONMATRIX_CTRL_CHECKABLE);
    uint32_t initial_index = strcmp(initial_type, "soc") == 0 ? 1 : strcmp(initial_type, "amount") == 0 ? 2 : 0;
    lv_buttonmatrix_set_button_ctrl(matrix, initial_index, LV_BUTTONMATRIX_CTRL_CHECKED);
    lv_obj_add_event_cb(matrix, OnLimitTypeChanged, LV_EVENT_VALUE_CHANGED, state);

    state->soc_row = CreateStepperRow(parent, OnLimitSocStep, state, &state->soc_value_label);
    lv_label_set_text_fmt(state->soc_value_label, "%.0f %%", state->soc_value);
    if (initial_index != 1) lv_obj_add_flag(state->soc_row, LV_OBJ_FLAG_HIDDEN);

    state->amount_row = CreateStepperRow(parent, OnLimitAmountStep, state, &state->amount_value_label);
    lv_label_set_text_fmt(state->amount_value_label, "%.0f kWh", state->amount_value);
    if (initial_index != 2) lv_obj_add_flag(state->amount_row, LV_OBJ_FLAG_HIDDEN);
}

struct PriceEditorState {
    uint8_t chargepoint_id;
    float price_ct;
    lv_obj_t* value_label;
};

// Button user_data is the step in *tenths* of a ct (-10/-1/+1/+10 -> -1,0/-0,1/+0,1/+1,0),
// so one row can offer both a coarse and a fine adjustment — a single 0.5ct step was too
// coarse to reach most real prices (which commonly carry two decimal places) without a
// separate fine control.
void OnPriceStep(lv_event_t* e) {
    auto* state = static_cast<PriceEditorState*>(lv_event_get_user_data(e));
    lv_obj_t* btn = static_cast<lv_obj_t*>(lv_event_get_target(e));
    intptr_t step_tenths = reinterpret_cast<intptr_t>(lv_obj_get_user_data(btn));

    state->price_ct += static_cast<float>(step_tenths) * 0.1f;
    if (state->price_ct < 0) state->price_ct = 0;
    lv_label_set_text_fmt(state->value_label, "%.1f ct/kWh", state->price_ct);

    net::CommandRequest req{};
    req.type = net::CommandType::kSetMaxPriceEco;
    req.chargepoint_id = state->chargepoint_id;
    req.value = state->price_ct;
    net::EnqueueCommand(req);
}

// Sofortladen's current stepper and the per-mode limit/price editors, relocated here
// from the card body (they used to show inline, pushing everything else down).
void ShowSettingsPopup(ChargepointCardWidgets* widgets) {
    lv_obj_t* mbox = lv_msgbox_create(nullptr);
    // Default msgbox width is comfortably narrower than the screen; wide enough content
    // (the Ladebegrenzung selector's three buttons, the four-button price stepper) was
    // shifting/clipping inside it instead of the box growing to fit.
    lv_obj_set_width(mbox, lv_pct(92));
    lv_obj_t* title = lv_msgbox_add_title(mbox, ModeTitle(widgets->current_mode));
    theme::ApplyMsgboxFont(title);
    lv_msgbox_add_close_button(mbox);
    lv_obj_t* content = lv_msgbox_get_content(mbox);
    // Scrollable by default, unlike every other container in this file — with the
    // display's low touch-scroll threshold (LV_INDEV_DEF_SCROLL_LIMIT), the buttonmatrix
    // below competed with this content area for the same gesture, so a tap sometimes
    // registered as an aborted scroll instead of a click and needed a second, cleaner tap.
    lv_obj_remove_flag(content, LV_OBJ_FLAG_SCROLLABLE);

    switch (widgets->current_mode) {
        case openwb::ChargeMode::kInstant: {
            auto* current_state =
                new CurrentEditorState{widgets->chargepoint_id, widgets->instant_current_a, nullptr};
            CreateSettingLabel(content, "Ladestrom");
            lv_obj_t* current_row =
                CreateStepperRow(content, OnCurrentStep, current_state, &current_state->value_label);
            lv_obj_set_style_pad_bottom(current_row, 8, LV_PART_MAIN);
            lv_label_set_text_fmt(current_state->value_label, "%.0f A", current_state->current_a);

            CreateLimitEditor(content, widgets->chargepoint_id, /*is_pv=*/false, widgets->instant_limit_type,
                               widgets->instant_limit_soc, widgets->instant_limit_amount_kwh);
            break;
        }
        case openwb::ChargeMode::kPv: {
            CreateLimitEditor(content, widgets->chargepoint_id, /*is_pv=*/true, widgets->pv_limit_type,
                               widgets->pv_limit_soc, widgets->pv_limit_amount_kwh);
            break;
        }
        case openwb::ChargeMode::kEco: {
            auto* price_state = new PriceEditorState{widgets->chargepoint_id, widgets->max_price_eco_ct, nullptr};
            CreateSettingLabel(content, "Max. Preis");
            // Step in tenths of a ct: fine = 0.1 ct, coarse = 1.0 ct.
            CreateFourButtonStepperRow(content, OnPriceStep, price_state, /*fine_step=*/1, /*coarse_step=*/10,
                                        &price_state->value_label);
            lv_label_set_text_fmt(price_state->value_label, "%.1f ct/kWh", price_state->price_ct);
            break;
        }
        default: {
            lv_obj_t* text = lv_msgbox_add_text(mbox, "Keine Einstellungen für diesen Lademodus verfügbar.");
            theme::ApplyMsgboxFont(text);
            break;
        }
    }
}

void OnSettingsTapped(lv_event_t* e) {
    ShowSettingsPopup(static_cast<ChargepointCardWidgets*>(lv_event_get_user_data(e)));
}

// Heap-allocated per button, same leaked-on-popup-destroy lifetime as every other
// per-popup widget struct in this file (e.g. LimitEditorState) — `mbox` lets the handler
// close the picker itself, since a plain button (unlike lv_msgbox's own footer buttons)
// has no built-in "close the containing msgbox" behavior.
struct VehiclePickerState {
    uint8_t chargepoint_id;
    uint8_t vehicle_id;
    lv_obj_t* mbox;
};

void OnVehiclePicked(lv_event_t* e) {
    auto* picked = static_cast<VehiclePickerState*>(lv_event_get_user_data(e));
    net::CommandRequest req{};
    req.type = net::CommandType::kSetVehicle;
    req.chargepoint_id = picked->chargepoint_id;
    req.vehicle_id = picked->vehicle_id;
    net::EnqueueCommand(req);
    lv_msgbox_close(picked->mbox);
}

// Lets the user reassign a chargepoint's connected vehicle from a pick-list of real
// names (see state::AppState::GetDiscoveredVehicles) instead of a raw id — openWB's own
// web UI has no on-device equivalent to mirror here.
void ShowVehiclePicker(uint8_t chargepoint_id) {
    lv_obj_t* mbox = lv_msgbox_create(nullptr);
    lv_obj_set_width(mbox, lv_pct(92));
    lv_obj_t* title = lv_msgbox_add_title(mbox, "Fahrzeug wählen");
    theme::ApplyMsgboxFont(title);
    lv_msgbox_add_close_button(mbox);
    lv_obj_t* content = lv_msgbox_get_content(mbox);
    lv_obj_set_style_pad_row(content, 8, LV_PART_MAIN);

    openwb::DiscoveredVehicle vehicles[state::AppState::kMaxDiscoveredVehicles];
    uint8_t count = state::State().GetDiscoveredVehicles(vehicles, state::AppState::kMaxDiscoveredVehicles);
    if (count == 0) {
        lv_obj_t* text = lv_msgbox_add_text(mbox, "Noch keine Fahrzeuge von openWB bekannt.");
        theme::ApplyMsgboxFont(text);
        return;
    }

    const theme::Palette& colors = theme::Colors(config::Store().Get().dark_mode);
    for (uint8_t i = 0; i < count; ++i) {
        // Bordered/transparent, not theme::FlatButtonStyle()'s solid accent fill — that
        // style reads fine for a single +/- stepper but a whole list of equally-weighted
        // options in solid accent color was too visually heavy (no single item is "the"
        // current assignment here, unlike the checkable Ladebegrenzung selector).
        lv_obj_t* btn = lv_button_create(content);
        lv_obj_set_width(btn, lv_pct(100));
        lv_obj_set_style_radius(btn, theme::kRadiusSmall, LV_PART_MAIN);
        lv_obj_set_style_shadow_width(btn, 0, LV_PART_MAIN);
        lv_obj_set_style_border_width(btn, 1, LV_PART_MAIN);
        lv_obj_set_style_border_color(btn, colors.border, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_bg_color(btn, colors.accent, LV_PART_MAIN | LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, LV_PART_MAIN | LV_STATE_PRESSED);

        lv_obj_t* label = lv_label_create(btn);
        lv_label_set_text(label, vehicles[i].name[0] != '\0' ? vehicles[i].name : "Unbenanntes Fahrzeug");
        lv_obj_set_style_text_color(label, colors.text, LV_PART_MAIN);
        theme::ApplyMsgboxFont(label);

        auto* picked = new VehiclePickerState{chargepoint_id, vehicles[i].id, mbox};
        lv_obj_add_event_cb(btn, OnVehiclePicked, LV_EVENT_CLICKED, picked);
    }
}

void OnVehicleTapped(lv_event_t* e) {
    ShowVehiclePicker(static_cast<ChargepointCardWidgets*>(lv_event_get_user_data(e))->chargepoint_id);
}

// Heap-allocated per popup-open, same leaked-on-destroy lifetime as LimitEditorState/
// VehiclePickerState. Unlike every other stepper in this file (OnLimitSocStep etc.),
// which publishes on every single tap, this one only updates the local value/label —
// per the user's own ask, nothing is sent to openWB until "Speichern" is pressed.
struct ManualSocEditorState {
    uint8_t chargepoint_id;
    float soc_value;
    lv_obj_t* value_label;
    lv_obj_t* mbox;
};

void OnManualSocStep(lv_event_t* e) {
    auto* state = static_cast<ManualSocEditorState*>(lv_event_get_user_data(e));
    lv_obj_t* btn = static_cast<lv_obj_t*>(lv_event_get_target(e));
    intptr_t step = reinterpret_cast<intptr_t>(lv_obj_get_user_data(btn));

    state->soc_value += static_cast<float>(step);
    if (state->soc_value < 0) state->soc_value = 0;
    if (state->soc_value > 100) state->soc_value = 100;
    lv_label_set_text_fmt(state->value_label, "%.0f %%", state->soc_value);
}

void OnManualSocSave(lv_event_t* e) {
    auto* state = static_cast<ManualSocEditorState*>(lv_event_get_user_data(e));
    net::CommandRequest req{};
    req.type = net::CommandType::kSetManualSoc;
    req.chargepoint_id = state->chargepoint_id;
    req.value = state->soc_value;
    net::EnqueueCommand(req);
    lv_msgbox_close(state->mbox);
}

void OnManualSocCancel(lv_event_t* e) {
    lv_msgbox_close(static_cast<lv_obj_t*>(lv_event_get_user_data(e)));
}

// Only ever opened when ChargepointCardWidgets::manual_soc_editable is true (set in
// RefreshChargepointCard) — i.e. the connected vehicle's configured soc_module really is
// "manual", the one case where openWB itself has no other way to learn a SoC and this
// write actually takes effect (see openwb::SetManualSoc's own comment).
void ShowManualSocEditor(uint8_t chargepoint_id, float current_soc) {
    lv_obj_t* mbox = lv_msgbox_create(nullptr);
    lv_obj_set_width(mbox, lv_pct(92));
    lv_obj_t* title = lv_msgbox_add_title(mbox, "Manueller Ladestand");
    theme::ApplyMsgboxFont(title);
    lv_msgbox_add_close_button(mbox);
    lv_obj_t* content = lv_msgbox_get_content(mbox);

    auto* state = new ManualSocEditorState{chargepoint_id, current_soc < 0 ? 0.0f : current_soc, nullptr, mbox};
    CreateFourButtonStepperRow(content, OnManualSocStep, state, /*fine_step=*/1, /*coarse_step=*/10,
                                &state->value_label);
    lv_label_set_text_fmt(state->value_label, "%.0f %%", state->soc_value);

    lv_obj_t* save_btn = lv_msgbox_add_footer_button(mbox, "Speichern");
    theme::ApplyMsgboxFont(save_btn);
    lv_obj_add_event_cb(save_btn, OnManualSocSave, LV_EVENT_CLICKED, state);

    lv_obj_t* cancel_btn = lv_msgbox_add_footer_button(mbox, "Abbrechen");
    theme::ApplyMsgboxFont(cancel_btn);
    lv_obj_add_event_cb(cancel_btn, OnManualSocCancel, LV_EVENT_CLICKED, mbox);
}

void OnSocTapped(lv_event_t* e) {
    auto* widgets = static_cast<ChargepointCardWidgets*>(lv_event_get_user_data(e));
    if (!widgets->manual_soc_editable) return;
    ShowManualSocEditor(widgets->chargepoint_id, widgets->soc_percent);
}

} // namespace

// Screenshot/documentation tool only (see src/sim/screenshot_main.cpp) — opens the
// settings popup for `card` without needing a simulated touch event.
void DebugOpenSettingsPopup(lv_obj_t* card) {
    auto* widgets = WidgetsOf(card);
    if (widgets != nullptr) ShowSettingsPopup(widgets);
}

void DebugOpenVehiclePicker(lv_obj_t* card) {
    auto* widgets = WidgetsOf(card);
    if (widgets != nullptr) ShowVehiclePicker(widgets->chargepoint_id);
}

void DebugOpenManualSocEditor(lv_obj_t* card) {
    auto* widgets = WidgetsOf(card);
    if (widgets != nullptr) ShowManualSocEditor(widgets->chargepoint_id, widgets->soc_percent);
}

lv_obj_t* CreateChargepointCard(lv_obj_t* parent, uint8_t chargepoint_id) {
    const theme::Palette& colors = theme::Colors(config::Store().Get().dark_mode);

    lv_obj_t* card = lv_obj_create(parent);
    lv_obj_add_style(card, theme::PanelStyle(), LV_PART_MAIN);
    lv_obj_set_size(card, lv_pct(100), lv_pct(100));
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(card, 16, LV_PART_MAIN);
    lv_obj_set_style_pad_top(card, 10, LV_PART_MAIN);
    lv_obj_set_style_pad_row(card, 10, LV_PART_MAIN);

    auto* widgets = new ChargepointCardWidgets{};
    widgets->chargepoint_id = chargepoint_id;
    lv_obj_set_user_data(card, widgets);
    lv_obj_add_event_cb(card, OnCardDeleted, LV_EVENT_DELETE, widgets);

    // Header: name (left); lock, settings and state badge (right).
    lv_obj_t* header_row = lv_obj_create(card);
    lv_obj_set_style_bg_opa(header_row, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(header_row, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(header_row, 0, LV_PART_MAIN);
    lv_obj_set_flex_flow(header_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header_row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                           LV_FLEX_ALIGN_CENTER);
    lv_obj_set_size(header_row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_remove_flag(header_row, LV_OBJ_FLAG_SCROLLABLE);
    widgets->header_row = header_row;

    lv_obj_t* header_left = widgets::CreateGroupRow(header_row, LV_FLEX_ALIGN_START);
    widgets::CreateIconLabel(header_left, icon::Glyph::kEvCharger, colors.chargepoint);
    widgets->name_label = lv_label_create(header_left);
    lv_label_set_text(widgets->name_label, "Ladepunkt");
    lv_obj_set_style_text_font(widgets->name_label, &font_sans_14_bold, LV_PART_MAIN);

    // START, not END: a content-sized flex container with END alignment clips its
    // first child on this LVGL version.
    // Wider than this row strictly needs visually — see widgets::kIconRowGap's comment.
    lv_obj_t* header_right = widgets::CreateGroupRow(header_row, LV_FLEX_ALIGN_START, widgets::kIconRowGap);

    widgets->state_label =
        widgets::CreateIconLabel(header_right, icon::Glyph::kUnplug, colors.muted, &font_icons_24);
    ApplyIconBadgeStyle(widgets->state_label, colors.muted, /*tinted=*/false);

    widgets->lock_icon_label =
        widgets::CreateIconLabel(header_right, icon::Glyph::kLockOpen, colors.muted, &font_icons_24);
    lv_obj_add_flag(widgets->lock_icon_label, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_pad_all(widgets->lock_icon_label, 4, LV_PART_MAIN);
    lv_obj_set_style_radius(widgets->lock_icon_label, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(widgets->lock_icon_label, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(widgets->lock_icon_label, colors.bg, LV_PART_MAIN);
    // See status_bar.cpp's settings icon for why — same small-icon-near-an-edge class of
    // touch target, same fix.
    lv_obj_set_ext_click_area(widgets->lock_icon_label, widgets::kIconClickAreaPad);
    lv_obj_add_event_cb(widgets->lock_icon_label, OnLockToggle, LV_EVENT_CLICKED, widgets);

    lv_obj_t* settings_icon_label =
        widgets::CreateIconLabel(header_right, icon::Glyph::kSettings, colors.muted, &font_icons_24);
    lv_obj_add_flag(settings_icon_label, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_pad_all(settings_icon_label, 4, LV_PART_MAIN);
    lv_obj_set_style_radius(settings_icon_label, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(settings_icon_label, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(settings_icon_label, colors.bg, LV_PART_MAIN);
    lv_obj_set_ext_click_area(settings_icon_label, widgets::kIconClickAreaPad);
    lv_obj_add_event_cb(settings_icon_label, OnSettingsTapped, LV_EVENT_CLICKED, widgets);

    // openWB's own state_str message, verbatim, in a tinted box.
    lv_obj_t* status_box = lv_obj_create(card);
    lv_obj_set_style_radius(status_box, theme::kRadiusSmall, LV_PART_MAIN);
    lv_obj_set_style_border_width(status_box, 0, LV_PART_MAIN);
    lv_obj_set_style_bg_color(status_box, colors.accent, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(status_box, static_cast<lv_opa_t>(28), LV_PART_MAIN);
    lv_obj_set_style_pad_hor(status_box, 12, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(status_box, 16, LV_PART_MAIN);
    lv_obj_set_size(status_box, lv_pct(100), LV_SIZE_CONTENT);
    // Reserves ~3 lines up front so the layout doesn't jump when a longer message arrives.
    lv_obj_set_style_min_height(status_box, 90, LV_PART_MAIN);
    lv_obj_remove_flag(status_box, LV_OBJ_FLAG_SCROLLABLE);

    widgets->status_box_label = lv_label_create(status_box);
    lv_label_set_long_mode(widgets->status_box_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(widgets->status_box_label, lv_pct(100));
    lv_obj_set_style_text_font(widgets->status_box_label, &font_sans_14, LV_PART_MAIN);
    lv_obj_set_style_text_color(widgets->status_box_label, colors.text, LV_PART_MAIN);
    lv_label_set_text(widgets->status_box_label, "-");

    // Connected vehicle + SoC. A bit more breathing room than the card's own uniform
    // 10px inter-section gap (per the user's own ask) — both rows here are now tap
    // targets (vehicle picker, manual-SoC editor), so a little extra space helps them
    // read as separate from the status box above and the mode switch below.
    lv_obj_t* vehicle_row = lv_obj_create(card);
    lv_obj_set_style_bg_opa(vehicle_row, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(vehicle_row, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(vehicle_row, 0, LV_PART_MAIN);
    // Small, not 6px each — the two-chargepoint view (the common case, both cards
    // sharing the screen) has far less vertical slack than the single-chargepoint view;
    // 6px/6px measurably overflowed it (scroll_bottom=6px, confirmed via
    // lv_obj_get_scroll_bottom on the card) and triggered an unwanted scrollbar.
    lv_obj_set_style_pad_top(vehicle_row, 3, LV_PART_MAIN);
    lv_obj_set_style_pad_bottom(vehicle_row, 3, LV_PART_MAIN);
    lv_obj_set_flex_flow(vehicle_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(vehicle_row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                           LV_FLEX_ALIGN_CENTER);
    lv_obj_set_size(vehicle_row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_remove_flag(vehicle_row, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* vehicle_left = widgets::CreateGroupRow(vehicle_row, LV_FLEX_ALIGN_START);
    // Tappable: opens a pick-list to reassign which vehicle is connected (see
    // ShowVehiclePicker) — the whole icon+name group, not just the label, for a
    // comfortably large touch target.
    lv_obj_add_flag(vehicle_left, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(vehicle_left, OnVehicleTapped, LV_EVENT_CLICKED, widgets);
    widgets::CreateIconLabel(vehicle_left, icon::Glyph::kCar, colors.car);
    widgets->vehicle_name_label = lv_label_create(vehicle_left);
    lv_label_set_text(widgets->vehicle_name_label, "Kein Fahrzeug bekannt");

    widgets->soc_label = lv_label_create(vehicle_row);
    lv_obj_set_style_text_color(widgets->soc_label, colors.muted, LV_PART_MAIN);
    lv_label_set_text(widgets->soc_label, "SoC: -");
    // CLICKABLE is toggled per refresh (see RefreshChargepointCard) — only meaningful once
    // the connected vehicle's soc_module is actually "manual"; the handler itself also
    // guards on manual_soc_editable, so this is a secondary, not the only, gate.
    lv_obj_set_ext_click_area(widgets->soc_label, 10);
    lv_obj_add_event_cb(widgets->soc_label, OnSocTapped, LV_EVENT_CLICKED, widgets);

    widgets->mode_switch = widgets::CreateModeSwitch(card, chargepoint_id);

    // Stats: Leistung/Phasen/Strom/Geladen grouped on the left; Ziel pinned to the card's
    // right edge via stats_row's own space-between alignment (its own flex sibling, not a
    // fixed trailing column) — matches quartz web's ml-auto on the Ziel StatBlock.
    lv_obj_t* stats_row = lv_obj_create(card);
    lv_obj_set_style_bg_opa(stats_row, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(stats_row, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(stats_row, 0, LV_PART_MAIN);
    lv_obj_set_flex_flow(stats_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(stats_row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_size(stats_row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_remove_flag(stats_row, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* stats_left_row = lv_obj_create(stats_row);
    lv_obj_set_style_bg_opa(stats_left_row, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(stats_left_row, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(stats_left_row, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_column(stats_left_row, 6, LV_PART_MAIN);
    lv_obj_set_flex_flow(stats_left_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_size(stats_left_row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_remove_flag(stats_left_row, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* power_col = CreateStatColumn(stats_left_row, "Leistung", 80);
    widgets->stat_power_label = lv_label_create(power_col);
    lv_obj_set_style_text_font(widgets->stat_power_label, &font_sans_14, LV_PART_MAIN);
    lv_label_set_text(widgets->stat_power_label, "0 W");

    lv_obj_t* phases_col = CreateStatColumn(stats_left_row, "Phasen", 44);
    widgets->stat_phases_label = lv_label_create(phases_col);
    lv_obj_set_style_text_font(widgets->stat_phases_label, &font_sans_14, LV_PART_MAIN);
    lv_label_set_text(widgets->stat_phases_label, "-");

    lv_obj_t* current_col = CreateStatColumn(stats_left_row, "Strom", 48);
    widgets->stat_current_label = lv_label_create(current_col);
    lv_obj_set_style_text_font(widgets->stat_current_label, &font_sans_14, LV_PART_MAIN);
    lv_label_set_text(widgets->stat_current_label, "-");

    lv_obj_t* charged_col = CreateStatColumn(stats_left_row, "Geladen", 70);
    widgets->stat_charged_label = lv_label_create(charged_col);
    lv_obj_set_style_text_font(widgets->stat_charged_label, &font_sans_14, LV_PART_MAIN);
    lv_label_set_text(widgets->stat_charged_label, "0,0 kWh");

    // Hidden outright until RefreshChargepointCard finds an active limit — see the
    // struct comment above.
    widgets->goal_col = lv_obj_create(stats_row);
    lv_obj_set_style_bg_opa(widgets->goal_col, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(widgets->goal_col, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(widgets->goal_col, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_row(widgets->goal_col, 2, LV_PART_MAIN);
    lv_obj_set_flex_flow(widgets->goal_col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_size(widgets->goal_col, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_remove_flag(widgets->goal_col, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(widgets->goal_col, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t* goal_caption = lv_label_create(widgets->goal_col);
    lv_label_set_text(goal_caption, "Ziel");
    lv_obj_set_style_text_font(goal_caption, &font_sans_11, LV_PART_MAIN);
    lv_obj_set_style_text_color(goal_caption, colors.muted, LV_PART_MAIN);

    lv_obj_t* goal_value_row = widgets::CreateGroupRow(widgets->goal_col, LV_FLEX_ALIGN_START, 4);
    widgets::CreateIconLabel(goal_value_row, icon::Glyph::kGoal, colors.muted);
    widgets->stat_goal_label = lv_label_create(goal_value_row);
    lv_obj_set_style_text_font(widgets->stat_goal_label, &font_sans_14, LV_PART_MAIN);
    lv_label_set_text(widgets->stat_goal_label, "-");

    widgets::AddCardBackgroundDecor(card, status_box);

    return card;
}

void SetNameTapCallback(lv_obj_t* card, lv_event_cb_t cb, void* user_data) {
    lv_obj_t* header_row = WidgetsOf(card)->header_row;
    // header_left (bolt icon + name) is the deeper hit-test match, so it needs the bubble
    // flag to reach header_row's handler — attaching cb directly to both was the first,
    // unreachable-by-bubbling version of this.
    lv_obj_t* header_left = lv_obj_get_child(header_row, 0);
    lv_obj_add_flag(header_left, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_event_cb(header_row, cb, LV_EVENT_CLICKED, user_data);
    // Same enlarged-hit-area treatment as the lock icon/settings gear (kIconClickAreaPad).
    lv_obj_set_ext_click_area(header_left, widgets::kIconClickAreaPad);
}

void RefreshChargepointCard(lv_obj_t* card, const openwb::ChargepointStatus& status) {
    auto* widgets = WidgetsOf(card);
    if (widgets == nullptr || !status.valid) return;

    lv_label_set_text(widgets->name_label, status.name[0] != '\0' ? status.name : "Ladepunkt");

    // Fallback for status_box_label only — the badge itself is icon-only (see below).
    const char* state = status.locked ? "Gesperrt" : status.charging ? "Lädt" : status.plugged ? "Angesteckt, wartet"
                                                                                                 : "Nicht angesteckt";
    const theme::Palette& colors = theme::Colors(config::Store().Get().dark_mode);
    // Icon shape follows plug state only; color follows charging/plugged. Lock has its
    // own icon already, so it no longer wins here (matches Quartz, openWB/core#4539).
    char icon_utf8[4];
    icon::Utf8Encode(status.plugged ? icon::Glyph::kPlugZap : icon::Glyph::kUnplug, icon_utf8);
    lv_label_set_text(widgets->state_label, icon_utf8);
    if (status.charging) {
        ApplyIconBadgeStyle(widgets->state_label, colors.pv, /*tinted=*/true);
    } else if (status.plugged) {
        ApplyIconBadgeStyle(widgets->state_label, colors.battery, /*tinted=*/true);
    } else {
        ApplyIconBadgeStyle(widgets->state_label, colors.muted, /*tinted=*/false);
    }

    lv_label_set_text(widgets->status_box_label, status.state_str[0] != '\0' ? status.state_str : state);

    FlyoverPacing& pacing = PacingFor(status.id);
    if (status.charging) {
        // Subtraction form, not lv_tick_get() >= deadline: wraps correctly once
        // lv_tick_get() itself wraps (~49.7 days uptime), same as every other tick-based
        // timer in this codebase (e.g. ui_events.cpp, screen_touch_calibration.cpp).
        if (!pacing.was_charging || lv_tick_get() - pacing.last_flyover_ms >= pacing.next_interval_ms) {
            widgets::TriggerReindeerFlyover();
            pacing.last_flyover_ms = lv_tick_get();
            pacing.next_interval_ms = RandomFlyoverIntervalMs();
        }
    }
    pacing.was_charging = status.charging;

    widgets->locked = status.locked;
    char lock_utf8[4];
    icon::Utf8Encode(status.locked ? icon::Glyph::kLock : icon::Glyph::kLockOpen, lock_utf8);
    lv_label_set_text(widgets->lock_icon_label, lock_utf8);
    lv_obj_set_style_text_color(widgets->lock_icon_label, status.locked ? colors.error : colors.pv, LV_PART_MAIN);

    if (status.connected_vehicle_name[0] != '\0') {
        lv_label_set_text(widgets->vehicle_name_label, status.connected_vehicle_name);
    } else {
        lv_label_set_text(widgets->vehicle_name_label, "Kein Fahrzeug bekannt");
    }
    if (status.soc_percent >= 0) {
        lv_label_set_text_fmt(widgets->soc_label, "SoC: %.0f%%", status.soc_percent);
    } else {
        lv_label_set_text(widgets->soc_label, "SoC: -");
    }

    widgets->soc_percent = status.soc_percent;
    widgets->manual_soc_editable = false;
    if (status.connected_vehicle_id_known) {
        openwb::DiscoveredVehicle vehicles[state::AppState::kMaxDiscoveredVehicles];
        uint8_t vehicle_count =
            state::State().GetDiscoveredVehicles(vehicles, state::AppState::kMaxDiscoveredVehicles);
        for (uint8_t i = 0; i < vehicle_count; ++i) {
            if (vehicles[i].id == status.connected_vehicle_id) {
                widgets->manual_soc_editable = vehicles[i].soc_is_manual;
                break;
            }
        }
    }
    if (widgets->manual_soc_editable) {
        lv_obj_add_flag(widgets->soc_label, LV_OBJ_FLAG_CLICKABLE);
    } else {
        lv_obj_remove_flag(widgets->soc_label, LV_OBJ_FLAG_CLICKABLE);
    }

    char power_buf[24];
    widgets::FormatPowerW(status.power_w, power_buf, sizeof(power_buf));
    lv_label_set_text(widgets->stat_power_label, power_buf);
    if (status.phases_in_use > 0) {
        lv_label_set_text_fmt(widgets->stat_phases_label, "%u~", status.phases_in_use);
    } else {
        lv_label_set_text(widgets->stat_phases_label, "-");
    }
    if (status.evse_current_a > 0) {
        char current_buf[16];
        snprintf(current_buf, sizeof(current_buf), "%.1f A", status.evse_current_a);
        for (char* p = current_buf; *p != '\0'; ++p) {
            if (*p == '.') {
                *p = ',';
                break;
            }
        }
        lv_label_set_text(widgets->stat_current_label, current_buf);
    } else {
        lv_label_set_text(widgets->stat_current_label, "-");
    }
    lv_label_set_text_fmt(widgets->stat_charged_label, "%.1f kWh", status.energy_charged_wh / 1000.0f);

    openwb::ChargeMode mode = openwb::ChargeMode::kStop;
    bool mode_known = true;
    if (strcmp(status.chargemode, "instant_charging") == 0) {
        mode = openwb::ChargeMode::kInstant;
    } else if (strcmp(status.chargemode, "pv_charging") == 0) {
        mode = openwb::ChargeMode::kPv;
    } else if (strcmp(status.chargemode, "scheduled_charging") == 0) {
        mode = openwb::ChargeMode::kTarget;
    } else if (strcmp(status.chargemode, "eco_charging") == 0) {
        mode = openwb::ChargeMode::kEco;
    } else if (strcmp(status.chargemode, "stop") == 0) {
        mode = openwb::ChargeMode::kStop;
    } else {
        mode_known = false;
    }

    strlcpy(widgets->instant_limit_type, status.instant_limit_type, sizeof(widgets->instant_limit_type));
    widgets->instant_limit_soc = status.instant_limit_soc;
    widgets->instant_limit_amount_kwh = status.instant_limit_amount_kwh;
    strlcpy(widgets->pv_limit_type, status.pv_limit_type, sizeof(widgets->pv_limit_type));
    widgets->pv_limit_soc = status.pv_limit_soc;
    widgets->pv_limit_amount_kwh = status.pv_limit_amount_kwh;
    widgets->max_price_eco_ct = status.max_price_eco_ct;

    if (mode_known) {
        widgets->current_mode = mode;
        widgets::SetSelectedMode(widgets->mode_switch, mode);
    }

    widgets->instant_current_a = status.instant_current_a;

    const char* limit_type = mode == openwb::ChargeMode::kInstant   ? status.instant_limit_type
                              : mode == openwb::ChargeMode::kPv     ? status.pv_limit_type
                                                                     : "none";
    if (mode_known && strcmp(limit_type, "soc") == 0) {
        float soc = mode == openwb::ChargeMode::kInstant ? status.instant_limit_soc : status.pv_limit_soc;
        lv_label_set_text_fmt(widgets->stat_goal_label, "%.0f %%", soc);
        lv_obj_remove_flag(widgets->goal_col, LV_OBJ_FLAG_HIDDEN);
    } else if (mode_known && strcmp(limit_type, "amount") == 0) {
        float amount =
            mode == openwb::ChargeMode::kInstant ? status.instant_limit_amount_kwh : status.pv_limit_amount_kwh;
        lv_label_set_text_fmt(widgets->stat_goal_label, "%.0f kWh", amount);
        lv_obj_remove_flag(widgets->goal_col, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(widgets->goal_col, LV_OBJ_FLAG_HIDDEN);
    }
}

} // namespace screens
