# Seasonal decoration image sources

Unlike `tools/icons/` and `tools/fonts/` (single-color glyphs rendered as font
characters), these are full raster/vector illustrations converted to LVGL `A8`
(alpha-only) image assets — see `tools/images/generate_images.sh`. Being alpha-only,
the original source color doesn't matter: each is recolored at runtime via
`lv_obj_set_style_image_recolor` to match the active light/dark theme, the same way an
icon-font glyph takes its color from the label's text color.

## `sleigh-flyover.svg`

Isolated from a composite "I believe in Santa Claus" card downloaded from
<https://freesvg.org/santas-sleigh-red-silhouette> on 2026-12-06 (that page states:
"Public Domain (CC0)... Free for personal and commercial use. No attribution required.",
linking to the CC0 1.0 deed). freesvg.org mirrors OpenClipart.org, a long-established
public-domain clipart repository. The original file also contained a decorative frame,
a circle, and "I believe in Santa Claus" text; only the red sleigh-and-reindeer-team
silhouette path was kept (see that file's single `<path>`).

## `pine-sprig.svg` / `candle.svg`

From [game-icons.net](https://game-icons.net) (artist: Lorc), via the project's own
GitHub source repository, commit-pinned by content at fetch time:
- <https://raw.githubusercontent.com/game-icons/icons/master/lorc/pine-tree.svg>
- <https://raw.githubusercontent.com/game-icons/icons/master/lorc/candle-light.svg>

Licensed **CC BY 3.0** (<https://creativecommons.org/licenses/by/3.0/>) — unlike the
sleigh artwork above, this one requires attribution. Credit: "Pine tree" and "Candle
light" icons by Lorc, available on game-icons.net, CC BY 3.0.
