# Local patch: Arduino-ESP32 3.x / ESP-IDF 5.5+ compatibility

Vendored from upstream `rzeldent/esp32-smartdisplay` tag `2.1.1`. Both that release and
git `master` (as of 2026-11-28) fail to build under ESP-IDF 5.5+: `esp_lcd_panel_t`'s
`disp_off` field was renamed `disp_on_off` (inverted boolean), and
`esp_lcd_rgb_panel_config_t` dropped `on_frame_trans_done`/`user_ctx`/`relax_on_idle`.

Patches:

1. All `esp_panel_*.c`: `_disp_off` → `_disp_on_off`, each body unchanged except a
   leading `bool off = !on_off;`. Only `esp_panel_st7701.c` is exercised by this board;
   the rest are patched for compile correctness only, unverified.
2. `esp_panel_st7701.c`/`.h`: `esp_lcd_new_panel_st7701()` gained
   `on_frame_trans_done`/`user_ctx` params, registered via
   `esp_lcd_rgb_panel_register_event_callbacks()` after panel creation instead of as
   struct fields. `lvgl_panel_st7701_par.c` updated to match; `relax_on_idle` dropped
   (no replacement in the new flags).
3. `esp32_smartdisplay.c`/`.h`: `uint` → `uint32_t` (latent portability bug, already
   fixed unreleased on upstream master).
4. `lvgl_panel_st7701_par.c`: added `bounce_buffer_size_px` (upstream never sets one) —
   not an IDF-compat fix, this is what actually fixed OTA-write-time display flicker.

Re-check against upstream before ever re-pinning to a registry release.

(Two attempts at disabling `gt911_read_info()`'s resolution-mismatch correction — first by
reading X_Output_Max/Y_Output_Max instead, then by just never enabling it — were tried and
reverted on 2026-11-29: both left touch completely unresponsive on real hardware. The
resolution-mismatch theory itself may still be wrong, or something else about this driver's
init sequence depends on that correction being enabled; unresolved.)
