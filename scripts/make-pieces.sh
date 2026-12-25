#!/bin/sh
# Rasterize assets/pieces/*.svg to 256x256 RGBA PNGs.
# Original artwork for mini-chess, MIT License (see LICENSE).
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(dirname "$here")
dir="$root/assets/pieces"

if command -v rsvg-convert >/dev/null 2>&1; then
    for svg in "$dir"/*.svg; do
        rsvg-convert -w 256 -h 256 -o "${svg%.svg}.png" "$svg"
    done
elif command -v magick >/dev/null 2>&1; then
    for svg in "$dir"/*.svg; do
        magick -background none "$svg" -resize 256x256 "PNG32:${svg%.svg}.png"
    done
elif command -v convert >/dev/null 2>&1; then
    for svg in "$dir"/*.svg; do
        convert -background none "$svg" -resize 256x256 "PNG32:${svg%.svg}.png"
    done
else
    echo "error: need rsvg-convert (librsvg) or ImageMagick (magick/convert)" >&2
    exit 1
fi

echo "rasterized $(ls "$dir"/*.png | wc -l) piece sprites in $dir"
