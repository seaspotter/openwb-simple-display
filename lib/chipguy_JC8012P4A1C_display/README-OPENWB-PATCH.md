# Local patches: production (rev>=3.0) ESP32-P4 silicon, "New Panel" LCD cell

Vendored from upstream `chipguyhere/JC8012P4A1C_display` (MIT) and
`chipguyhere/JC8012P4A1C_board` (MIT). Both patches below were found and verified against
real hardware: a Guition JC8012P4A1C-I-W-Y with genuine production ESP32-P4 silicon
(ROM banner `esp32p4-eco7`, chip revision v3.2) — not the pre-production ("ES") silicon most
community ESP32-P4 resources, including this library, were written and tested against.

1. **`esp_lcd_jd9365.h` — `JD9365_PANEL_BUS_DSI_2CH_CONFIG()`'s `phy_clk_src`.**
   Was hardcoded to `MIPI_DSI_PHY_PLLREF_CLK_SRC_PLL_F20M`. ESP-IDF's own source
   (`esp_lcd_mipi_dsi_bus.c`) documents this clock source as valid only on pre-production
   ("ES", chip revision < 3.0) ESP32-P4 silicon; real production silicon (rev >= 3.0, like
   ours) only supports `{XTAL, APLL, CPLL, SPLL, MPLL}` as the DSI PHY's PLL reference.
   Forcing F20M on rev >= 3.0 silicon aborted via a HAL-level assertion inside
   `esp_lcd_new_dsi_bus()`, on every boot, regardless of Arduino vs. plain ESP-IDF, lane
   bit rate, or CPU core (all independently ruled out before finding this).
   Fixed by passing `0` instead, which asks `esp_lcd_new_dsi_bus()` to auto-select —
   correctly resolving to XTAL on rev >= 3.0 chips while staying correct for older ES
   chips too (`0` still picks the legacy F20M path there). See the upstream ESP-IDF commit
   `be2b6efadc` ("feat(dsi): split the dphy config clock and pll reference clock... this is
   a breaking change in the esp32p4 ver3.0 silicon") for the authoritative explanation.

2. **`esp_lcd_jd9365.c` — `vendor_specific_init_default[]`'s gamma/VCOM table.**
   The bundled table is tuned for the "Old Panel" LCD cell revision of this board. Guition
   ships (at least) two LCD cell revisions for the JC8012P4A1C-I-W-Y — confirmed directly
   from Guition's own official demo repo (`guitionofficial/P4-series`), which contains
   separate `..._Old_Panel/` and `..._New_Panel/` demo folders, each with its own
   `esp_lcd_jd9365.c`. Diffing this library's table against both showed it matches
   Old Panel almost exactly (one trivial trailing command short); it differs from New
   Panel in ~170 of ~235 commands. Our physical unit is New Panel hardware: with the
   original (Old Panel) table, the panel initialized without error, but showed either a
   washed-out/pale cycling color or a fully dark screen depending on the run — never a
   stable image.
   Fixed by replacing the table with New Panel's, taken verbatim from
   `guitionofficial/P4-series/.../JC8012P4A1C_I_W_Y_New_Panel/common_components/
   esp_lcd_jd9365/esp_lcd_jd9365.c` (Espressif, `SPDX-License-Identifier: Apache-2.0`,
   per that file's own header — a clear, permissive license independent of the parent
   repo's own missing top-level LICENSE). The pixel clock was left at this library's
   existing 60 MHz (New Panel's own demo documents 70 MHz, not an integer divisor of this
   library's two supported DPI clock sources — PLL_F240M/PLL_F160M, see `initHardware()`'s
   pixel-clock comment); see the vsync back porch fix below for why the porches *were*
   also updated to New Panel's, despite an earlier version of this note claiming the
   existing (Old Panel) porches "worked fine."

3. **`JC8012_TIMING_DEFAULT` and friends (this header) — `vsync_back_porch`.**
   Every timing preset used `vbp = 8`, the Old Panel cell's value, copied over along with
   the rest of the Old Panel timing when fix #2 above only swapped the gamma/VCOM table.
   On New Panel hardware this produced a perfectly stable but *wrong* image: a static,
   content-independent vertical wraparound of roughly the top 1/5 of the frame onto the
   bottom (confirmed with a full-screen horizontal-stripe test pattern — present
   identically whether driven by this library's own double/single-buffered DPI driver or
   by stock ESP-IDF's `esp_lcd_new_panel_dpi()`, ruling out this library's DMA/framebuffer
   code and pointing at the shared panel timing instead). Guition's own New Panel demo
   (`guitionofficial/P4-series/.../JC8012P4A1C_I_W_Y_New_Panel/.../esp_lcd_jd9365.h`,
   `JD9365_800_1280_PANEL_60HZ_DPI_CONFIG`) documents `vsync_back_porch = 10` for this
   cell, not 8. Fixed by raising every preset's `vbp` to 10 and taking the 2 extra lines
   out of `vfp`, so each preset's total line count/refresh rate is unchanged from what its
   own comment documents — confirmed on real New Panel hardware: the same stripe test is
   a clean, correctly-ordered frame at `vbp = 10`.

All three are compile-time-constant, panel-specific tuning values, not architectural
changes — re-check against upstream before ever re-pinning this library to a newer
release; it may pick up chip-revision-aware defaults and/or New Panel support on its own
by then.

4. **`gsl3680_touch.h`/`.cpp` — added `getTouches()`.** Not a fix, an addition: a second,
   independent read method reporting up to N raw contacts (not just the one `getTouch()`
   tracks), for openwb-display's own pinch-zoom/pan gesture on the power-history graph.
   See its doc comment for why this didn't need to touch `getTouch()` or its single-finger
   tracking at all.

5. **`esp_lcd_panel_dpi_bb.c` — `chipguy_lcd_dpi_panel_resume()`'s pending-state
   handling.** Found by an automated PR review, not hardware: `resume()` applied a
   pending layout or raster band (set via `chipguy_lcd_dpi_panel_set_layout()`/
   `_set_raster()` while paused) but not a pending custom block list (set via
   `_set_blocks()`), unlike the frame-done ISR (`dma_block_done_cb`), which applies
   all three. A block list set while paused would sit un-applied until whatever
   frame-done ISR happened to fire after the *next* resume() — functionally dormant
   for openwb-display itself, since nothing in this project calls `_set_blocks()`,
   `_pause()`, or `_resume()` (that's this library's own unused "terminal" custom-
   block-list feature, not our LVGL framebuffer path), but fixed anyway for
   correctness and because any downstream project pairing this library's pause/
   resume with its terminal mode would hit it. Fixed by applying `blocks_pending`
   alongside `layout_pending`/`raster_pending` in `resume()`'s existing critical
   section, matching the ISR's own three-way handling.

GSL3680 touch controller firmware is deliberately **not** vendored here — see
`tools/p4_firmware_installer/README.md`.
