# Piece sprites

Original Staunton-inspired vector chess pieces drawn for mini-chess.
Artwork is released under the MIT License, the same license as the rest of
this project (see `../../LICENSE`).

- `wK.svg` … `wP.svg`: white pieces (warm ivory fill, dark brown outline,
  subtle shading and highlight).
- `bK.svg` … `bP.svg`: black pieces (deep charcoal fill, light rim and
  highlights so they stay legible on dark squares).
- Matching `.png` files are transparent 256×256 RGBA sprites rasterized from
  the SVGs.  Each SVG uses a 256×256 viewBox, with a shared pedestal,
  baseline and soft ground shadow; the GUI scales them with linear filtering
  to 85 px board squares (and the promotion picker) while preserving the
  aspect ratio.

Regenerate the PNGs after editing an SVG:

```sh
scripts/make-pieces.sh
```

The script uses `rsvg-convert` (librsvg) when available and otherwise falls
back to ImageMagick (`magick` or `convert`).  The GUI loads the PNGs through
SDL2_image; if they are missing it prints a warning and falls back to the
Unicode chess glyphs from SDL2_ttf.
