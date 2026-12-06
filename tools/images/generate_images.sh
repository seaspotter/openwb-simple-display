#!/usr/bin/env bash
# Generates LVGL A8 (alpha-only) image assets from the licensed source SVGs in
# tools/images/source/ — see that directory's LICENSE_NOTE.md. Unlike
# tools/icons/generate_icons.sh (single-color glyphs baked into a font), these are full
# illustrations rasterized to a transparent-background mask, recolored at runtime (see
# ui/theme/images/images.h) to match the active light/dark theme.
#
# Requires:
#   - ImageMagick's `convert` (rasterizes the source SVGs)
#   - LVGL's own LVGLImage.py, from the pinned `lvgl@9.2.2` PlatformIO library — found
#     automatically under .pio/libdeps/*/lvgl/scripts/ once any env has been built once
#     (`pio run -e sim_screenshot` is the cheapest way to populate it)
#   - Python packages lz4 and pypng for that script: `pip3 install lz4 pypng` (a venv is
#     fine — this only needs to run when regenerating these assets, not for normal builds)
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SOURCE_DIR="${SCRIPT_DIR}/source"
OUT_DIR="${SCRIPT_DIR}/../../src/ui/theme/images"
WORK_DIR="$(mktemp -d)"
trap 'rm -rf "${WORK_DIR}"' EXIT

LVGL_IMAGE_PY="$(find "${SCRIPT_DIR}/../.." -path "*/.pio/libdeps/*/lvgl/scripts/LVGLImage.py" -print -quit)"
if [ -z "${LVGL_IMAGE_PY}" ]; then
  echo "LVGLImage.py not found under .pio/libdeps/ — build any env at least once first" >&2
  echo "  (e.g. \`pio run -e sim_screenshot\`), then re-run this script." >&2
  exit 1
fi

if ! command -v convert >/dev/null 2>&1; then
  echo "ImageMagick's 'convert' not found — install it (e.g. apt install imagemagick)" >&2
  exit 1
fi

mkdir -p "${OUT_DIR}"

# name, source svg, target pixel width (height follows the source's own aspect ratio).
# Rasterized at 4x target width first for clean downscaling antialiasing, then a solid
# black recolor (preserving only the alpha channel — the actual runtime tint is applied
# per-theme via lv_obj_set_style_image_recolor, so source color never matters) and a
# tight trim before the final resize.
declare -a IMAGES=(
  "img_sleigh_flyover;${SOURCE_DIR}/sleigh-flyover.svg;240"
  "img_pine_tree_bg;${SOURCE_DIR}/pine-sprig.svg;140"
  "img_candle_bg;${SOURCE_DIR}/candle.svg;40"
)

for entry in "${IMAGES[@]}"; do
  IFS=';' read -r name svg width <<<"${entry}"
  raw="${WORK_DIR}/${name}_raw.png"
  mask="${WORK_DIR}/${name}_mask.png"

  # game-icons.net's own SVGs (pine-sprig.svg, candle.svg) draw a full-canvas opaque
  # black background rect before the actual white icon path — their usual "white icon on
  # a black square" preview convention. Left in, rasterizing would produce a solid opaque
  # square instead of a transparent-background icon shape; strip it first. No-op on
  # sleigh-flyover.svg, which was already isolated down to just its silhouette path.
  svg_no_bg="${WORK_DIR}/${name}_src.svg"
  sed 's#<path d="M0 0h512v512H0z"/>##' "${svg}" >"${svg_no_bg}"

  convert -background none -density 600 "${svg_no_bg}" "${raw}"
  # -colorize fully tints the RGB channels toward black while leaving the alpha channel
  # (including anti-aliased edge coverage) untouched — works regardless of the source
  # SVG's own fill color, unlike an exact-color -opaque swap which would leave
  # partially-transparent edge pixels their original (un-recolored) hue.
  convert "${raw}" -fill black -colorize 100% -trim +repage -resize "${width}x" "${mask}"

  python3 "${LVGL_IMAGE_PY}" "${mask}" --cf A8 --ofmt C -o "${WORK_DIR}/out_${name}"
  cp "${WORK_DIR}/out_${name}/${name}_mask.c" "${OUT_DIR}/${name}.c"
  # LVGLImage.py names the struct/array after the input filename (<name>_mask) — rename
  # to the plain asset name so callers don't need to know this implementation detail.
  sed -i "s/${name}_mask/${name}/g" "${OUT_DIR}/${name}.c"
  echo "generated ${name}.c"
done
