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
   repo's own missing top-level LICENSE). The pixel clock and vertical porches were left
   at this library's existing (Old Panel) values rather than also switched to New Panel's
   documented 70 MHz/porch numbers: 70 MHz isn't an integer divisor of this library's two
   supported DPI clock sources (PLL_F240M/PLL_F160M — see `initHardware()`'s pixel-clock
   comment), and the existing 60 MHz timing worked fine once the gamma table was corrected.

Both are compile-time-constant, panel-specific tuning values, not architectural changes —
re-check against upstream before ever re-pinning this library to a newer release; it may
pick up chip-revision-aware defaults and/or New Panel support on its own by then.

GSL3680 touch controller firmware is deliberately **not** vendored here — see
`tools/p4_touch_firmware_installer/README.md`.
