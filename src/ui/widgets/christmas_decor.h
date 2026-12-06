// Advent/Christmas seasonal decorations: a faint fir-tree-and-candles watermark behind
// each chargepoint card, a twinkling fairy-light strip behind the status bar, and a
// one-shot reindeer-sleigh flyover when a chargepoint starts charging. Gated on both
// config::AppConfig::seasonal_decorations_enabled and util::GetAdventInfo's season
// window — every function below is a safe no-op outside that window, so callers don't
// need to check first.
#pragma once

#include <lvgl.h>

namespace widgets {

// True exactly when the decorations below should be visible right now.
bool IsSeasonalDecorActive();

// A large, faint fir tree behind `card`'s own content, vertically centered on
// `vertical_anchor` (pass a fixed content row from the card, e.g. its status box — not
// the card's own bounding box, which grows by a variable amount depending on single- vs
// multi-chargepoint layout) and flanked by one candle per completed Advent week (1-4,
// two to a side) — all sent to the back of the card's z-order, like
// AddLichterketteBackground, so it reads as a watermark rather than another row. Call
// once, right after CreateChargepointCard. Returns nullptr (creates nothing) when
// IsSeasonalDecorActive() is false.
lv_obj_t* AddCardBackgroundDecor(lv_obj_t* card, lv_obj_t* vertical_anchor);

// A thin wavy string of twinkling lights, drawn into the status bar's own background
// (behind its existing clock/icons, sent to the back of its z-order) rather than as a
// separate row — call once, right after CreateStatusBar, passing the object it returned.
// No-op when IsSeasonalDecorActive() is false.
void AddLichterketteBackground(lv_obj_t* status_bar);

// One-shot: after a short delay, a small reindeer-and-sleigh flies across the top of the
// screen, then deletes itself. No-op if decorations aren't active or one is already
// in flight — call freely on every charging-start transition without your own guard.
void TriggerReindeerFlyover();

} // namespace widgets
