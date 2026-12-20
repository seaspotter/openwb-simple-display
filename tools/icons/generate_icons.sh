#!/usr/bin/env bash
# Generates LVGL icon fonts from the Lucide Icons (ISC) webfont. Requires lv_font_conv:
# `npm install -g lv_font_conv`.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SOURCE_FONT="${SCRIPT_DIR}/source/lucide.ttf"
OUT_DIR="${SCRIPT_DIR}/../../src/ui/theme/fonts"

if [ ! -f "${SOURCE_FONT}" ]; then
  echo "Missing ${SOURCE_FONT} — download it (and its LICENSE) into" >&2
  echo "tools/icons/source/ before running this script. Not fetched automatically:" >&2
  echo "this script doesn't pull external files on its own." >&2
  echo "  curl -fsSL -o ${SOURCE_FONT} \\" >&2
  echo "    https://cdn.jsdelivr.net/npm/lucide-static@1.89.0/font/lucide.ttf" >&2
  exit 1
fi

if ! command -v lv_font_conv >/dev/null 2>&1; then
  echo "lv_font_conv not found. Install with: npm install -g lv_font_conv" >&2
  exit 1
fi

mkdir -p "${OUT_DIR}"

# The lucide-static webfont as published can't be read by lv_font_conv directly — its
# GSUB table fails to parse ("Coverage format must be 1 or 2", a bug in that release, not
# in anything specific to the icons used here). Worked around by stripping the
# GSUB/GPOS/GDEF tables into a scratch copy before conversion (icon fonts don't need
# OpenType layout/substitution features, so this loses nothing that matters here) — done
# here, not left as a one-off manual step, so a maintainer who just follows this script's
# own download instructions above doesn't immediately hit the same parse failure.
WORK_FONT="${SOURCE_FONT}"
if command -v python3 >/dev/null 2>&1 && python3 -c "import fontTools" >/dev/null 2>&1; then
  SCRATCH_FONT="$(mktemp --suffix=.ttf)"
  trap 'rm -f "${SCRATCH_FONT}"' EXIT
  python3 - "${SOURCE_FONT}" "${SCRATCH_FONT}" <<'PYEOF'
import sys
from fontTools.ttLib import TTFont

f = TTFont(sys.argv[1], lazy=True)  # lazy: avoids decompiling the broken GSUB table at all
for tbl in ("GSUB", "GPOS", "GDEF"):
    if tbl in f:
        del f[tbl]
f.save(sys.argv[2])
PYEOF
  WORK_FONT="${SCRATCH_FONT}"
else
  echo "Note: python3/fontTools not found — using ${SOURCE_FONT} as-is. If lv_font_conv" >&2
  echo "fails below with a GSUB/Coverage error, install fontTools (pip install" >&2
  echo "fonttools) and re-run, or see tools/icons/source/LICENSE_NOTE.md for the" >&2
  echo "manual table-stripping snippet." >&2
fi

# Codepoints per lucide-static@1.89.0's font/lucide.css; pin that version if
# regenerating, since codepoints can shift between releases. Some of these use a
# different name than their Tabler-icons predecessor (see icon::Glyph in fonts.h,
# which keeps our own semantic names unchanged either way): zap (was bolt),
# triangle-alert (was alert-triangle). Chargepoint and consumer icons were switched
# from zap/droplet to ev-charger/plug to match openWB's own quartz web theme, which
# uses those exact icons for the same concepts.
#   0xE178 sun            -> PV (Erzeugung)
#   0xE1B4 zap            -> Netz (grid)
#   0xE053 battery        -> Speicher (battery)
#   0xE0F5 house          -> Hausverbrauch (home base load)
#   0xE37F plug           -> Verbraucher (other consumers), matching Quartz
#   0xE697 ev-charger     -> Ladepunkte (chargepoints), matching Quartz
#   0xE1BF gauge          -> Zähler (auto-discovered extra sub-meter(s))
#   0xE180 target         -> "Ziel" stat column (active Ladebegrenzung target value)
#   0xE10C lock-open      -> chargepoint lock button (unlocked state)
#   0xE10B lock           -> chargepoint lock button (locked state)
#   0xE154 settings       -> future settings-gear use
#   0xE1D5 car            -> connected vehicle row
#   0xE193 triangle-alert -> status bar: a chargepoint has a fault
#   0xE089 cloud-download -> status bar: firmware update available
#   0xE1AE wifi           -> status bar: MQTT connected
#   0xE1AF wifi-off       -> status bar: MQTT disconnected
lv_font_conv \
  --font "${WORK_FONT}" \
  --size 16 \
  --bpp 4 \
  --format lvgl \
  --no-compress \
  --range 0xE053,0xE089,0xE0F5,0xE10B,0xE10C,0xE154,0xE178,0xE180,0xE193,0xE1AE,0xE1AF,0xE1B4,0xE1BF,0xE1D5,0xE37F,0xE697 \
  --lv-font-name font_icons_16 \
  -o "${OUT_DIR}/font_icons_16.c"
echo "generated font_icons_16.c"

# 24px: lock/lock-open (the lock toggle's tap target) plus the status bar's icons, plus
# the chargepoint card's plug-state badge (sized to match its lock/settings neighbors).
lv_font_conv \
  --font "${WORK_FONT}" \
  --size 24 \
  --bpp 4 \
  --format lvgl \
  --no-compress \
  --range 0xE089,0xE10B,0xE10C,0xE154,0xE193,0xE1AE,0xE1AF,0xE45C,0xE45D \
  --lv-font-name font_icons_24 \
  -o "${OUT_DIR}/font_icons_24.c"
echo "generated font_icons_24.c"
