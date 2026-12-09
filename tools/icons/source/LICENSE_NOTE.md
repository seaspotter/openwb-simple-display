# Icon source

`lucide.ttf` (and `LICENSE` alongside it) is the Lucide Icons webfont, ISC licensed, from
https://github.com/lucide-icons/lucide — downloaded from `lucide-static@1.89.0` on jsDelivr:

```
curl -fsSL -o lucide.ttf \
  https://cdn.jsdelivr.net/npm/lucide-static@1.89.0/font/lucide.ttf
curl -fsSL -o LICENSE \
  https://raw.githubusercontent.com/lucide-icons/lucide/main/LICENSE
```

The downloaded `lucide.ttf` as published can't be read by `lv_font_conv` directly — its
GSUB table fails to parse ("Coverage format must be 1 or 2", a bug in that release, not
in anything specific to the icons we use). Worked around by stripping the GSUB/GPOS/GDEF
tables before conversion (icons don't need OpenType layout/substitution features, so this
loses nothing that matters here):

```python
from fontTools.ttLib import TTFont
f = TTFont("lucide.ttf", lazy=True)  # lazy: avoids decompiling the broken GSUB table at all
for tbl in ("GSUB", "GPOS", "GDEF"):
    if tbl in f:
        del f[tbl]
f.save("lucide.ttf")
```

`tools/icons/generate_icons.sh` extracts a handful of specific icons (by their
Private-Use-Area codepoint, confirmed against that version's `font/lucide.css`) into
`src/ui/theme/fonts/font_icons_16.c`/`font_icons_24.c` — icons as font glyphs, not
rasterized images.
