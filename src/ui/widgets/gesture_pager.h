// lv_tileview-based horizontal swipe between chargepoint pages.
#pragma once

#include <cstdint>

#include <lvgl.h>

namespace widgets {

lv_obj_t* CreateGesturePager(lv_obj_t* parent);
lv_obj_t* CreatePagerTile(lv_obj_t* pager, uint8_t index);

// Small circular page indicators below the pager (replaces the default scrollbar, which
// CreateGesturePager turns off) — one dot per tile, the current one highlighted. Create
// after all of `pager`'s tiles exist, since it reads the tile count at creation time.
lv_obj_t* CreatePageDots(lv_obj_t* parent, lv_obj_t* pager);

// LV_EVENT_CLICKED handler (user_data = the pager) that advances to the next tile,
// wrapping around — tap-to-advance alongside swipe (see screens::SetNameTapCallback).
void AdvancePagerFromTap(lv_event_t* e);

// Jumps straight to tile `index`, animated the same way a manual swipe is. No-op if
// that tile is already active — callers don't need to check themselves.
void JumpPagerTo(lv_obj_t* pager, uint32_t index);

// True if any pager's active tile changed (swipe, tap-to-advance, or JumpPagerTo) less
// than guard_ms ago — lets a caller avoid interrupting someone who just navigated. False
// before the first navigation ever happens, not true — a naively zero-initialized
// "last navigated at" timestamp would otherwise read as "just now" for the first
// guard_ms of uptime. Only one pager is ever alive at a time in this app, so this isn't
// tracked per-instance.
bool RecentlyNavigated(uint32_t guard_ms);

// Generic counterparts to the tileview-pager functions above, for a plain scrollable
// object (e.g. a horizontally-scrolling card row) instead of an lv_tileview — share the
// same RecentlyNavigated clock, since only one of a pager or a scroll row is ever alive
// on screen at once.

// LV_EVENT_SCROLL_BEGIN handler: counts a manual scroll (swipe) as navigation.
void NoteScrollBeginAsNav(lv_event_t* e);

// Scrolls `obj` into view without counting as "recently navigated" (see JumpPagerTo) —
// for an automatic jump-to-activity, not a manual swipe.
void ScrollIntoViewSuppressingNav(lv_obj_t* obj);

} // namespace widgets
