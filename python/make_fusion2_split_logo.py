"""Rebuild the split FUSION2 logo: point-cloud tree left, terminal code right.

The left half is the point-cloud tree taken from the existing logo
(docs/fusion2_logo.png). Only the tree's teal points left of the trunk are
kept; stray code characters near the trunk are dropped. The right half is
redrawn as columns of terminal characters that fill the mirror image of the
left half, so both halves share one outline: the same height, the same
branch tiers, and the same ground line. The seam is centered on the canvas
and the prompt "fusion2 > " with a block cursor is set below the tree.

Usage (needs numpy and Pillow, for example the Anaconda Python):
    python make_fusion2_split_logo.py <source.png> <out.svg> [--seed N]
        [--transparent]

Render the SVG to PNG with a headless browser, for example:
    chrome --headless --screenshot=out.png --window-size=1200,1200 out.svg
"""

import argparse
import base64
import io
import random

import numpy as np
from PIL import Image, ImageFilter


# 1. settings -----------------------------------------------------------------

CANVAS = 1200
BACKGROUND = "#020605"
SEAM_X_SOURCE = 587          # trunk position in the source image
COLUMN_WIDTH = 15            # spacing of the code columns, in pixels
LINE_HEIGHT = 17             # spacing of characters within a column
FONT_SIZE = 15
TREE_BOTTOM_SOURCE = 900     # last row of the tree; the old prompt text sits below it
COVERAGE_BLUR = 7            # blur radius that turns thin branches into a crown outline
MIN_CELL_FILL = 0.10         # blurred coverage a cell needs to get a character
CODE_COLOR = (46, 230, 120)
HEAD_COLOR = (215, 255, 232)
GLYPHS = "ｱｲｳｴｵｶｷｸｹｺｻｼｽｾｿﾀﾁﾂﾃﾄﾅﾆﾇﾈﾉﾊﾋﾌﾍﾎﾏﾐﾑﾒﾓﾔﾕﾖﾗﾘﾙﾚﾛﾜﾝ0123456789"
FONT = "'Cascadia Mono', Consolas, monospace"
CODE_FONT = "'MS Gothic', 'Yu Gothic', monospace"   # one font for every code character


# 2. helper functions ----------------------------------------------------------

def rgb_text(color):
    return "rgb({},{},{})".format(*color)


def extract_tree_layer(source_rgb):
    """Return the left-half tree as an RGBA array and its brightness mask.

    A pixel belongs to the tree when it is bright enough and teal (blue close
    to green); code characters are green with little blue and are dropped.
    Alpha is the pixel's brightness, so the layer composites onto any
    background without a dark box around it.
    """
    red = source_rgb[..., 0]
    green = source_rgb[..., 1]
    blue = source_rgb[..., 2]
    is_teal = (green > 25) & (blue > 0.6 * green)
    is_left_of_seam = np.zeros(green.shape, dtype=bool)
    is_left_of_seam[:TREE_BOTTOM_SOURCE, :SEAM_X_SOURCE] = True
    is_tree = is_teal & is_left_of_seam

    brightness = source_rgb.max(axis=-1) / 255.0
    alpha = np.where(is_tree, brightness, 0.0)

    # color with the background removed: divide by alpha where it is nonzero
    safe_alpha = np.where(alpha > 0, alpha, 1.0)
    unmixed = np.clip(source_rgb / 255.0 / safe_alpha[..., None], 0, 1)

    layer_rgba = np.zeros(source_rgb.shape[:2] + (4,), dtype=np.uint8)
    layer_rgba[..., :3] = (unmixed * 255).astype(np.uint8)
    layer_rgba[..., 3] = (alpha * 255).astype(np.uint8)
    return layer_rgba, alpha


def png_data_uri(rgba_array):
    buffer = io.BytesIO()
    Image.fromarray(rgba_array, "RGBA").save(buffer, format="PNG", optimize=True)
    return "data:image/png;base64," + base64.b64encode(buffer.getvalue()).decode("ascii")


# 3. build the image -----------------------------------------------------------

def build_svg(source_path, seed, transparent):
    rng = random.Random(seed)

    # A. read the source logo and keep only the left-half tree
    source_rgb = np.asarray(Image.open(source_path).convert("RGB")).astype(float)
    tree_rgba, tree_alpha = extract_tree_layer(source_rgb)

    # B. crop to the tree's bounding box so the embedded image stays small
    rows_with_tree = np.nonzero(tree_alpha.max(axis=1) > 0.05)[0]
    cols_with_tree = np.nonzero(tree_alpha.max(axis=0) > 0.05)[0]
    top = rows_with_tree.min()
    bottom = rows_with_tree.max() + 1
    left = cols_with_tree.min()
    tree_crop = tree_rgba[top:bottom, left:SEAM_X_SOURCE]
    alpha_crop = tree_alpha[top:bottom, left:SEAM_X_SOURCE]

    # C. place the seam at the canvas center
    shift_x = CANVAS / 2 - SEAM_X_SOURCE
    seam_x = CANVAS / 2

    # D. blur the tree's coverage into a crown outline, then mirror it to
    #    get the shape the code must fill
    is_covered = (alpha_crop > 0.12).astype(np.uint8) * 255
    covered_image = Image.fromarray(is_covered, "L")
    blurred_image = covered_image.filter(ImageFilter.GaussianBlur(COVERAGE_BLUR))
    blurred_coverage = np.asarray(blurred_image).astype(float) / 255.0
    mirrored_alpha = blurred_coverage[:, ::-1]
    half_width = mirrored_alpha.shape[1]

    # E. one character per grid cell that the mirrored tree covers
    code_elements = []
    head_elements = []
    n_columns = int(half_width // COLUMN_WIDTH)
    n_lines = int(mirrored_alpha.shape[0] // LINE_HEIGHT)
    for column_i in range(n_columns):
        x_start = column_i * COLUMN_WIDTH
        column_x = seam_x + x_start + COLUMN_WIDTH / 2 + 2
        cell_fills = []
        for line_i in range(n_lines):
            y_start = line_i * LINE_HEIGHT
            cell = mirrored_alpha[y_start:y_start + LINE_HEIGHT, x_start:x_start + COLUMN_WIDTH]
            cell_fills.append(float(cell.mean()))

        # F. walk down the column; each unbroken run of covered cells is one stream
        line_i = 0
        is_first_run = True
        while line_i < n_lines:
            if cell_fills[line_i] < MIN_CELL_FILL:
                line_i += 1
                continue
            run_start = line_i
            while line_i < n_lines and cell_fills[line_i] >= MIN_CELL_FILL:
                line_i += 1
            run_end = line_i
            run_length = run_end - run_start
            for position_i, cell_i in enumerate(range(run_start, run_end)):
                glyph_y = top + cell_i * LINE_HEIGHT + LINE_HEIGHT * 0.8
                glyph = rng.choice(GLYPHS)
                if position_i == 0 and run_length >= 3 and is_first_run:
                    head_elements.append(
                        '<text x="{:.1f}" y="{:.1f}">{}</text>'.format(column_x, glyph_y, glyph)
                    )
                    continue
                density = min((cell_fills[cell_i] - MIN_CELL_FILL) / 0.3, 1.0)
                fade_down = 1.0 - 0.45 * position_i / max(run_length, 1)
                opacity = (0.3 + 0.7 * density) * fade_down
                code_elements.append(
                    '<text x="{:.1f}" y="{:.1f}" fill-opacity="{:.2f}">{}</text>'.format(
                        column_x, glyph_y, opacity, glyph
                    )
                )
            is_first_run = False

    # G. assemble the SVG
    parts = [
        '<svg xmlns="http://www.w3.org/2000/svg" width="{0}" height="{0}" viewBox="0 0 {0} {0}">'.format(CANVAS),
        "<defs>",
        '<filter id="glow" x="-50%" y="-50%" width="200%" height="200%">'
        '<feGaussianBlur stdDeviation="2.5" result="blur"/>'
        '<feMerge><feMergeNode in="blur"/><feMergeNode in="SourceGraphic"/></feMerge></filter>',
        '<filter id="softglow" x="-5%" y="-5%" width="110%" height="110%">'
        '<feGaussianBlur stdDeviation="1.6" result="blur"/>'
        '<feMerge><feMergeNode in="blur"/><feMergeNode in="SourceGraphic"/></feMerge></filter>',
        '<linearGradient id="seam" x1="0" y1="0" x2="0" y2="1">'
        '<stop offset="0" stop-color="#7affd8" stop-opacity="0"/>'
        '<stop offset="0.25" stop-color="#7affd8" stop-opacity="0.55"/>'
        '<stop offset="1" stop-color="#7affd8" stop-opacity="0.75"/></linearGradient>',
        "</defs>",
    ]
    if not transparent:
        parts.append('<rect width="100%" height="100%" fill="{}"/>'.format(BACKGROUND))

    # H. left half: the point-cloud tree
    parts.append(
        '<image x="{:.0f}" y="{}" width="{}" height="{}" href="{}"/>'.format(
            left + shift_x, top, tree_crop.shape[1], tree_crop.shape[0], png_data_uri(tree_crop)
        )
    )

    # I. the seam: a thin scan line along the trunk
    parts.append(
        '<rect x="{:.1f}" y="{}" width="1.6" height="{}" fill="url(#seam)" filter="url(#softglow)"/>'.format(
            seam_x - 0.8, top + 10, bottom - top - 40
        )
    )

    # J. right half: the terminal code
    parts.append(
        '<g font-family="{}" font-size="{}" text-anchor="middle" fill="{}" filter="url(#softglow)">'.format(
            CODE_FONT, FONT_SIZE, rgb_text(CODE_COLOR)
        )
    )
    parts.extend(code_elements)
    parts.append("</g>")
    parts.append(
        '<g font-family="{}" font-size="{}" font-weight="600" text-anchor="middle" fill="{}" filter="url(#glow)">'.format(
            CODE_FONT, FONT_SIZE, rgb_text(HEAD_COLOR)
        )
    )
    parts.extend(head_elements)
    parts.append("</g>")

    # K. the prompt under the tree, centered as one line with the cursor
    prompt_baseline = 1000
    parts.append(
        '<text x="{:.0f}" y="{}" font-family="{}" font-size="52" font-weight="600" '
        'fill="#eafff6" text-anchor="middle" filter="url(#glow)">'
        'fusion2 <tspan fill="{}">&gt;</tspan> <tspan fill="#6dffd6">█</tspan></text>'.format(
            seam_x, prompt_baseline, FONT, rgb_text(CODE_COLOR)
        )
    )

    parts.append("</svg>")
    return "\n".join(parts)


# 4. command line --------------------------------------------------------------

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("source_png")
    parser.add_argument("out_svg")
    parser.add_argument("--seed", type=int, default=3)
    parser.add_argument("--transparent", action="store_true")
    arguments = parser.parse_args()
    svg_text = build_svg(arguments.source_png, arguments.seed, arguments.transparent)
    with open(arguments.out_svg, "w", encoding="utf-8") as svg_file:
        svg_file.write(svg_text)
    print("wrote", arguments.out_svg)
