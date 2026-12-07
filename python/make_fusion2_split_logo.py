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
        [--transparent] [--style wispy|grid]

The default "wispy" style draws sparse, staggered, motion-blurred rain
columns; "grid" fills the mirrored crown with evenly spaced characters.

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
WISPY_SPACING = 21           # spacing of the rain columns in the wispy style
WISPY_LINE = 20              # spacing of characters within a rain column
WISPY_FONT_SIZE = 19
WISPY_CODE_COLOR = (60, 255, 100)
WISPY_TRUNK_COLOR = (60, 225, 185)
WISPY_HEAD_COLOR = (215, 228, 222)
ROOT_BAND_ABOVE = 70         # rows above the ground line that count as roots and shrubs
ROOT_FONT_SIZE = 8
BRANCH_SAMPLE_SHARE = 0.13   # share of mirrored branch points drawn as faint dashes
BRANCH_BLUR = 4              # blur radius for the foliage density the characters follow
BRANCH_MIN_DENSITY = 0.05    # foliage density below which a character is left out
ROOT_SAMPLE_SHARE = 0.09     # share of mirrored root points drawn as dashes
RAIN_STOP_ABOVE_GROUND = 30  # rain columns end this far above the ground line
BLEND_LEFT = 80              # pixels left of the seam where the tree starts turning green
BLEND_RIGHT = 150            # pixels right of the seam where the code is fully green
CODE_COLOR = (46, 230, 120)
HEAD_COLOR = (215, 255, 232)
GLYPHS = "ｱｲｳｴｵｶｷｸｹｺｻｼｽｾｿﾀﾁﾂﾃﾄﾅﾆﾇﾈﾉﾊﾋﾌﾍﾎﾏﾐﾑﾒﾓﾔﾕﾖﾗﾘﾙﾚﾛﾜﾝ0123456789"
FONT = "'Cascadia Mono', Consolas, monospace"
CODE_FONT = "'MS Gothic', 'Yu Gothic', monospace"   # one font for every code character


# 2. helper functions ----------------------------------------------------------

def rgb_text(color):
    return "rgb({},{},{})".format(*color)


def seam_blend_weight(distance_from_seam):
    """Share of code green at a distance from the seam (negative = tree side).

    Rises smoothly from 0 at BLEND_LEFT pixels left of the seam to 1 at
    BLEND_RIGHT pixels right of it, so the color turns from the tree's teal
    to the code's green gradually across the center instead of at the trunk.
    """
    share = (distance_from_seam + BLEND_LEFT) / (BLEND_LEFT + BLEND_RIGHT)
    share = np.clip(share, 0.0, 1.0)
    return share * share * (3 - 2 * share)


def seam_color(distance_from_seam):
    """Color of a code character at a distance right of the seam."""
    weight = float(seam_blend_weight(distance_from_seam))
    return tuple(
        int(teal + (green - teal) * weight)
        for teal, green in zip(WISPY_TRUNK_COLOR, WISPY_CODE_COLOR)
    )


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

    # shift the tree's color toward the code green as it nears the seam
    column_distance = np.arange(source_rgb.shape[1]) - SEAM_X_SOURCE
    blend_weight = seam_blend_weight(column_distance)[None, :, None]
    code_green = np.array(WISPY_CODE_COLOR, dtype=float) / 255.0
    tree_peak = unmixed.max(axis=-1, keepdims=True)
    green_at_tree_brightness = code_green / code_green.max() * tree_peak
    unmixed = unmixed + (green_at_tree_brightness - unmixed) * blend_weight

    layer_rgba = np.zeros(source_rgb.shape[:2] + (4,), dtype=np.uint8)
    layer_rgba[..., :3] = (unmixed * 255).astype(np.uint8)
    layer_rgba[..., 3] = (alpha * 255).astype(np.uint8)
    return layer_rgba, alpha


def png_data_uri(rgba_array):
    buffer = io.BytesIO()
    Image.fromarray(rgba_array, "RGBA").save(buffer, format="PNG", optimize=True)
    return "data:image/png;base64," + base64.b64encode(buffer.getvalue()).decode("ascii")


def running_max(values, half_window):
    """Running maximum of a 1-D array over +/- half_window entries."""
    padded = np.pad(values, half_window, mode="edge")
    stacked = [padded[offset:offset + len(values)] for offset in range(2 * half_window + 1)]
    return np.max(stacked, axis=0)


def build_wispy_code(alpha_crop, top, seam_x, rng):
    """Draw the code half as sparse, staggered, motion-blurred rain columns.

    Each column starts where the mirrored crown edge reaches it, so the
    column tops step down along the outline of the tree. Below that, the
    column breaks into separate streams with gaps. Within a stream the
    characters brighten toward its lower end, which sometimes ends in a pale
    white character. Thin light streaks run along some streams. The roots and
    ground are the point cloud's root points, mirrored and drawn as short
    glowing dashes with a few small characters.

    Returns a dict of SVG element lists: trunk, code, heads, streaks, ground.
    """
    elements = {
        "trunk": [], "code": [], "heads": [], "streaks": [],
        "ground": [], "ground_dashes": [], "branch_dashes": [],
    }

    # A. outer edge of the tree in each row, as a distance from the seam,
    #    smoothed so single stray points do not set the outline
    is_covered = alpha_crop > 0.12
    n_rows, half_width = is_covered.shape
    column_index = np.arange(half_width)
    distance_from_seam = (half_width - 1 - column_index)[None, :]
    edge_distance = np.where(is_covered, distance_from_seam, 0).max(axis=1).astype(float)
    edge_distance = running_max(edge_distance, 14)

    # B. ground row: the row with the most tree points in the lowest part
    rows_per_count = is_covered.sum(axis=1)
    lowest_start = int(n_rows * 0.8)
    ground_row = lowest_start + int(np.argmax(rows_per_count[lowest_start:]))
    ground_y = top + ground_row

    # B2. foliage density of the mirrored tree, which sets where characters
    #     appear and how bright they are, so the code follows the branch tiers
    covered_image = Image.fromarray(is_covered.astype(np.uint8) * 255, "L")
    density_image = covered_image.filter(ImageFilter.GaussianBlur(BRANCH_BLUR))
    foliage_density = np.asarray(density_image).astype(float)[:, ::-1] / 255.0

    # C. one rain column every WISPY_SPACING pixels out from the seam
    n_columns = int(edge_distance.max() // WISPY_SPACING) + 1
    for column_i in range(n_columns):
        distance = 10 + column_i * WISPY_SPACING
        column_x = seam_x + distance
        rows_reaching = np.nonzero(edge_distance[:ground_row - 40] >= distance - 4)[0]
        if len(rows_reaching) == 0:
            continue
        is_trunk = column_i == 0
        column_top_y = top + rows_reaching.min() + rng.uniform(0, 10)
        column_level = 1.0 if is_trunk else rng.uniform(0.45, 1.0)

        # D. break the column into streams separated by gaps
        glyph_y = column_top_y + WISPY_LINE
        while glyph_y < ground_y - RAIN_STOP_ABOVE_GROUND:
            stream_length = rng.randint(3, 13)
            stream_glyph_ys = []
            for _ in range(stream_length):
                if glyph_y >= ground_y - RAIN_STOP_ABOVE_GROUND:
                    break
                stream_glyph_ys.append(glyph_y)
                glyph_y += WISPY_LINE
            stream_level = column_level * rng.uniform(0.55, 1.0)

            # E. characters brighten toward the stream's lower end and with the
            #    foliage density under them; none are drawn between branch tiers
            for position_i, stream_glyph_y in enumerate(stream_glyph_ys):
                glyph = rng.choice(GLYPHS)
                density_row = int(stream_glyph_y - top - WISPY_LINE * 0.35)
                density_window = foliage_density[
                    max(density_row - 7, 0):density_row + 7,
                    max(int(distance) - 9, 0):int(distance) + 9,
                ]
                local_density = float(density_window.mean()) if density_window.size else 0.0
                if not is_trunk and local_density < BRANCH_MIN_DENSITY:
                    continue
                density_boost = 1.0 if is_trunk else min(0.3 + local_density / 0.3, 1.0)
                is_last = position_i == len(stream_glyph_ys) - 1
                if is_last and not is_trunk and rng.random() < 0.35:
                    elements["heads"].append(
                        '<text x="{:.1f}" y="{:.1f}" fill-opacity="{:.2f}">{}</text>'.format(
                            column_x, stream_glyph_y, 0.55 + 0.4 * stream_level, glyph
                        )
                    )
                    continue
                along = (position_i + 1) / len(stream_glyph_ys)
                opacity = stream_level * (0.35 + 0.65 * along ** 1.3) * density_boost
                target = "trunk" if is_trunk else "code"
                elements[target].append(
                    '<text x="{:.1f}" y="{:.1f}" fill="{}" fill-opacity="{:.2f}">{}</text>'.format(
                        column_x, stream_glyph_y, rgb_text(seam_color(distance)), opacity, glyph
                    )
                )

            # F. a thin light streak along some streams
            if stream_glyph_ys and rng.random() < 0.3:
                streak_top = stream_glyph_ys[0] - WISPY_LINE * 0.9
                streak_height = stream_glyph_ys[-1] - streak_top
                elements["streaks"].append(
                    '<rect x="{:.1f}" y="{:.1f}" width="1.4" height="{:.1f}" fill="{}" fill-opacity="{:.2f}"/>'.format(
                        column_x - 0.7, streak_top, streak_height, rgb_text(seam_color(distance)),
                        0.06 + 0.1 * stream_level
                    )
                )

            # G. a gap before the next stream, longer lower in the crown
            depth_share = (glyph_y - column_top_y) / max(ground_y - column_top_y, 1)
            glyph_y += WISPY_LINE * rng.randint(0, 2 + int(4 * depth_share))

        # H. short faint streaks between the columns
        if not is_trunk and rng.random() < 0.6:
            between_x = column_x - WISPY_SPACING / 2
            streak_top = rng.uniform(column_top_y, ground_y - 60)
            elements["streaks"].append(
                '<rect x="{:.1f}" y="{:.1f}" width="1.2" height="{:.1f}" fill="{}" fill-opacity="{:.2f}"/>'.format(
                    between_x, streak_top, rng.uniform(20, 70),
                    rgb_text(seam_color(between_x - seam_x)), rng.uniform(0.15, 0.35)
                )
            )

    # H2. branches: mirror the point cloud's branch points and draw a sparse
    #     sample as faint dashes behind the characters
    branch_bottom_row = max(ground_row - ROOT_BAND_ABOVE, 0)
    branch_alpha = alpha_crop[:branch_bottom_row, ::-1]
    branch_rows, branch_cols = np.nonzero(branch_alpha > 0.2)
    for point_i in range(len(branch_rows)):
        if rng.random() > BRANCH_SAMPLE_SHARE:
            continue
        point_row = branch_rows[point_i]
        point_col = branch_cols[point_i]
        if point_col < 4:
            continue
        point_alpha = float(branch_alpha[point_row, point_col])
        dash_height = rng.uniform(1.8, 4.0)
        elements["branch_dashes"].append(
            '<rect x="{:.1f}" y="{:.1f}" width="1.1" height="{:.1f}" fill="{}" fill-opacity="{:.2f}"/>'.format(
                seam_x + point_col, top + point_row - dash_height / 2, dash_height,
                rgb_text(seam_color(point_col)), 0.15 + 0.5 * point_alpha
            )
        )

    # I. roots and ground: mirror the point cloud's root points and draw each
    #    sampled point as a short glowing vertical dash, so the strands keep
    #    their shape; a few small characters sit on the densest strands
    root_top_row = max(ground_row - ROOT_BAND_ABOVE, 0)
    root_alpha = alpha_crop[root_top_row:, ::-1]
    root_rows, root_cols = np.nonzero(root_alpha > 0.15)
    for point_i in range(len(root_rows)):
        if rng.random() > ROOT_SAMPLE_SHARE:
            continue
        point_row = root_rows[point_i]
        point_col = root_cols[point_i]
        point_alpha = float(root_alpha[point_row, point_col])
        dash_x = seam_x + point_col
        dash_y = top + root_top_row + point_row
        dash_color = rgb_text(seam_color(point_col))
        if point_alpha > 0.6 and rng.random() < 0.08:
            elements["ground"].append(
                '<text x="{:.1f}" y="{:.1f}" fill="{}" fill-opacity="{:.2f}">{}</text>'.format(
                    dash_x, dash_y + 3, dash_color, point_alpha, rng.choice(GLYPHS)
                )
            )
            continue
        dash_height = rng.uniform(1.8, 4.5)
        elements["ground_dashes"].append(
            '<rect x="{:.1f}" y="{:.1f}" width="1.1" height="{:.1f}" fill="{}" fill-opacity="{:.2f}"/>'.format(
                dash_x, dash_y - dash_height / 2, dash_height, dash_color, 0.2 + 0.65 * point_alpha
            )
        )
    return elements


# 3. build the image -----------------------------------------------------------

def build_svg(source_path, seed, transparent, style):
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
    #    (grid style only; the wispy style is drawn by build_wispy_code)
    code_elements = []
    head_elements = []
    n_columns = int(half_width // COLUMN_WIDTH)
    if style == "wispy":
        n_columns = 0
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
        '<filter id="streak" x="-60%" y="-20%" width="220%" height="140%">'
        '<feGaussianBlur in="SourceGraphic" stdDeviation="0.4 4.5" result="smear"/>'
        '<feGaussianBlur in="SourceGraphic" stdDeviation="3.5" result="halo"/>'
        '<feMerge><feMergeNode in="halo"/><feMergeNode in="halo"/><feMergeNode in="smear"/>'
        '<feMergeNode in="SourceGraphic"/></feMerge></filter>',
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
    if style == "wispy":
        wispy = build_wispy_code(alpha_crop, top, seam_x, rng)
        # a thin dark outline under each character keeps it readable over the
        # branch dashes
        group_open = (
            '<g font-family="{}" font-size="{}" font-weight="700" text-anchor="middle" fill="{}" '
            'stroke="' + BACKGROUND + '" stroke-width="2.5" stroke-opacity="0.85" paint-order="stroke" '
            'filter="url(#streak)">'
        )
        parts.append('<g fill="{}" filter="url(#streak)">'.format(rgb_text(WISPY_CODE_COLOR)))
        parts.extend(wispy["streaks"])
        parts.append("</g>")
        parts.append('<g filter="url(#softglow)">')
        parts.extend(wispy["branch_dashes"])
        parts.extend(wispy["ground_dashes"])
        parts.append("</g>")
        parts.append(
            '<g font-family="{}" font-size="{}" font-weight="700" text-anchor="middle" fill="{}" filter="url(#softglow)">'.format(
                CODE_FONT, ROOT_FONT_SIZE, rgb_text(WISPY_CODE_COLOR)
            )
        )
        parts.extend(wispy["ground"])
        parts.append("</g>")
        parts.append(group_open.format(CODE_FONT, WISPY_FONT_SIZE, rgb_text(WISPY_TRUNK_COLOR)))
        parts.extend(wispy["trunk"])
        parts.append("</g>")
        parts.append(group_open.format(CODE_FONT, WISPY_FONT_SIZE, rgb_text(WISPY_CODE_COLOR)))
        parts.extend(wispy["code"])
        parts.append("</g>")
        parts.append(
            '<g font-family="{}" font-size="{}" text-anchor="middle" fill="{}">'.format(
                CODE_FONT, WISPY_FONT_SIZE, rgb_text(WISPY_HEAD_COLOR)
            )
        )
        parts.extend(wispy["heads"])
        parts.append("</g>")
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
    parser.add_argument("--style", choices=["wispy", "grid"], default="wispy")
    arguments = parser.parse_args()
    svg_text = build_svg(arguments.source_png, arguments.seed, arguments.transparent, arguments.style)
    with open(arguments.out_svg, "w", encoding="utf-8") as svg_file:
        svg_file.write(svg_text)
    print("wrote", arguments.out_svg)
