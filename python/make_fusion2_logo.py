"""Build the FUSION2 logo as an SVG, from a procedural 3D conifer.

Concept: the terminal's falling character columns are the lidar pulses.
Each column of characters falls from above, ends in a bright character at
the first return on the canopy, and continues down through the crown as
point returns. The tree is therefore drawn only from scan columns, so the
point cloud and the terminal text are one image rather than two halves.

Usage:
    python make_fusion2_logo.py <out.svg> [--seed N] [--variant full|icon]

Only the Python standard library is used. Render the SVG to PNG with a
headless browser, for example:
    chrome --headless --screenshot=out.png --window-size=1200,1200 out.svg
"""

import argparse
import math
import random


# 1. settings -----------------------------------------------------------------

CANVAS = 1200
BACKGROUND = "#030806"

# colors from the base of the tree (index 0) to its tip (last index)
HEIGHT_RAMP = [
    (10, 120, 80),
    (24, 190, 120),
    (52, 230, 170),
    (120, 255, 220),
]
RAIN_COLOR = (40, 235, 130)
HEAD_COLOR = (225, 255, 245)
GLYPHS = "0123456789.:+-"
FONT = "'Cascadia Mono', 'Cascadia Code', Consolas, monospace"


# 2. helper functions ----------------------------------------------------------

def mix_colors(color_a, color_b, weight):
    """Blend two RGB colors; weight 0 gives color_a, 1 gives color_b."""
    return tuple(int(a + (b - a) * weight) for a, b in zip(color_a, color_b))


def height_color(height_fraction):
    """Color for a point at a given fraction of tree height (0 base, 1 tip)."""
    height_fraction = min(max(height_fraction, 0.0), 1.0)
    position = height_fraction * (len(HEIGHT_RAMP) - 1)
    lower_index = min(int(position), len(HEIGHT_RAMP) - 2)
    weight = position - lower_index
    return mix_colors(HEIGHT_RAMP[lower_index], HEIGHT_RAMP[lower_index + 1], weight)


def rgb_text(color):
    return "rgb({},{},{})".format(*color)


def crown_radius(height_fraction):
    """Crown radius of a narrow conifer at a fraction of tree height."""
    if height_fraction < 0.2:
        return 0.0
    above_crown_base = (height_fraction - 0.2) / 0.8
    return 0.23 * (1.0 - above_crown_base) ** 1.05 + 0.008


def build_conifer(rng):
    """Return a list of (x, y, z) points for a conifer of height 1."""
    points = []

    # A. stem
    for _ in range(2200):
        z = rng.uniform(0.0, 0.97)
        stem_radius = 0.016 * (1.0 - z)
        angle = rng.uniform(0, 2 * math.pi)
        points.append((stem_radius * math.cos(angle), stem_radius * math.sin(angle), z))

    # B. branch whorls, each with drooping branches carrying foliage
    whorl_height = 0.22
    while whorl_height < 0.985:
        radius_here = crown_radius(whorl_height)
        n_branches = rng.randint(5, 8)
        whorl_rotation = rng.uniform(0, 2 * math.pi)
        for branch_i in range(n_branches):
            azimuth = whorl_rotation + branch_i * 2 * math.pi / n_branches + rng.uniform(-0.3, 0.3)
            branch_length = radius_here * rng.uniform(0.8, 1.1)
            droop = branch_length * rng.uniform(0.55, 0.8)
            n_foliage = int(40 + 1400 * branch_length)
            for _ in range(n_foliage):
                # position along the branch, weighted toward the outer part
                if rng.random() < 0.85:
                    along = 0.35 + 0.65 * rng.random() ** 0.7
                else:
                    along = rng.random()
                distance_out = along * branch_length
                z_branch = whorl_height - droop * along ** 1.6 + 0.25 * droop * along ** 4
                spread = 0.004 + 0.022 * along * branch_length / 0.23
                x = distance_out * math.cos(azimuth) + rng.gauss(0, spread)
                y = distance_out * math.sin(azimuth) + rng.gauss(0, spread)
                z = z_branch + rng.gauss(0, spread * 0.6)
                points.append((x, y, z))
        whorl_height += rng.uniform(0.05, 0.068)

    # C. leader at the tip
    for _ in range(250):
        z = rng.uniform(0.95, 1.03)
        points.append((rng.gauss(0, 0.004), rng.gauss(0, 0.004), z))

    return points


def build_ground(rng):
    """Return ground points: a disc with low shrubs near the stem."""
    points = []
    for _ in range(5000):
        radius = 0.42 * math.sqrt(rng.random())
        angle = rng.uniform(0, 2 * math.pi)
        x = radius * math.cos(angle)
        y = radius * math.sin(angle)
        z = 0.008 * math.sin(7 * x) * math.cos(5 * y) + rng.gauss(0, 0.002)
        points.append((x, y, z))
    for _ in range(400):
        center_angle = rng.uniform(0, 2 * math.pi)
        center_radius = rng.uniform(0.12, 0.36)
        x = center_radius * math.cos(center_angle) + rng.gauss(0, 0.03)
        y = center_radius * math.sin(center_angle) + rng.gauss(0, 0.03)
        points.append((x, y, abs(rng.gauss(0, 0.025))))
    return points


def project(point, view_turn, view_pitch):
    """Rotate a point about the vertical axis, tilt the view, return (u, v, depth)."""
    x, y, z = point
    x_turned = x * math.cos(view_turn) - y * math.sin(view_turn)
    y_turned = x * math.sin(view_turn) + y * math.cos(view_turn)
    v = z * math.cos(view_pitch) - y_turned * math.sin(view_pitch)
    depth = y_turned * math.cos(view_pitch) + z * math.sin(view_pitch)
    return x_turned, v, depth


# 3. build the image -----------------------------------------------------------

def build_svg(seed, variant):
    rng = random.Random(seed)

    # A. layout: where the tree sits on the canvas
    if variant == "icon":
        tree_height_px = 980
        base_y = 1110
        column_width = 14
        glyph_size = 18
    else:
        tree_height_px = 760
        base_y = 880
        column_width = 9
        glyph_size = 14
    center_x = CANVAS / 2
    view_turn = 0.4
    view_pitch = 0.12

    # B. project tree and ground points to the screen
    tree_points = build_conifer(rng)
    ground_points = build_ground(rng)
    screen_points = []
    for point in tree_points:
        u, v, depth = project(point, view_turn, view_pitch)
        screen_points.append((center_x + u * tree_height_px, base_y - v * tree_height_px, depth, point[2], "tree"))
    for point in ground_points:
        u, v, depth = project(point, view_turn, view_pitch)
        screen_points.append((center_x + u * tree_height_px, base_y - v * tree_height_px, depth, point[2], "ground"))

    # C. snap every point to its scan column
    columns = {}
    for screen_x, screen_y, depth, z, kind in screen_points:
        column_index = int(round((screen_x - center_x) / column_width))
        columns.setdefault(column_index, []).append((screen_y, depth, z, kind))

    rain_elements = []
    point_elements = []
    head_elements = []

    for column_index in sorted(columns):
        column_x = center_x + column_index * column_width
        column_points = sorted(columns[column_index])

        # D. keep the nearest return in each short height bin of the column,
        #    the way the scanner sees the facing surface, then thin lightly
        nearest_by_bin = {}
        for screen_y, depth, z, kind in column_points:
            bin_key = int(screen_y // 3.2)
            if bin_key not in nearest_by_bin or depth < nearest_by_bin[bin_key][1]:
                nearest_by_bin[bin_key] = (screen_y, depth, z, kind)
        kept_points = []
        for bin_key in sorted(nearest_by_bin):
            keep_chance = 0.8 if nearest_by_bin[bin_key][3] == "tree" else 0.45
            if rng.random() < keep_chance:
                kept_points.append(nearest_by_bin[bin_key])
        if not kept_points:
            continue

        # E. draw returns as small points, sized and lit by depth and colored by height
        for screen_y, depth, z, kind in kept_points:
            nearness = min(max(0.55 - depth * 2.4, 0.0), 1.0)
            color = height_color(z) if kind == "tree" else mix_colors((12, 80, 60), (30, 170, 130), nearness)
            radius = 0.9 + 1.0 * nearness
            opacity = 0.45 + 0.55 * nearness
            jitter = rng.uniform(-0.8, 0.8)
            point_elements.append(
                '<circle cx="{:.1f}" cy="{:.1f}" r="{:.2f}" fill="{}" fill-opacity="{:.2f}"/>'.format(
                    column_x + jitter, screen_y, radius, rgb_text(color), opacity
                )
            )

        # F. the falling pulse: a trail of characters above the first return
        first_return_y = kept_points[0][0]
        first_return_z = kept_points[0][2]
        if kept_points[0][3] == "ground":
            continue
        if rng.random() < 0.45:
            continue
        line_height = glyph_size * 1.15
        trail_length = rng.randint(2, 9) if variant == "full" else rng.randint(2, 6)
        for step_i in range(1, trail_length + 1):
            glyph_y = first_return_y - step_i * line_height
            if glyph_y < 60:
                break
            fade = 1.0 - step_i / (trail_length + 1)
            glyph = rng.choice(GLYPHS)
            rain_elements.append(
                '<text x="{:.1f}" y="{:.1f}" fill="{}" fill-opacity="{:.2f}">{}</text>'.format(
                    column_x, glyph_y, rgb_text(RAIN_COLOR), 0.08 + 0.62 * fade ** 1.8, glyph
                )
            )

        # G. the bright character where the pulse meets the canopy
        head_color = mix_colors(height_color(first_return_z), HEAD_COLOR, 0.6)
        head_elements.append(
            '<text x="{:.1f}" y="{:.1f}" fill="{}">{}</text>'.format(
                column_x, first_return_y + glyph_size * 0.35, rgb_text(head_color), rng.choice(GLYPHS)
            )
        )

    # H. assemble the SVG
    parts = [
        '<svg xmlns="http://www.w3.org/2000/svg" width="{0}" height="{0}" viewBox="0 0 {0} {0}">'.format(CANVAS),
        "<defs>",
        '<filter id="glow" x="-50%" y="-50%" width="200%" height="200%">'
        '<feGaussianBlur stdDeviation="2.2" result="blur"/>'
        '<feMerge><feMergeNode in="blur"/><feMergeNode in="SourceGraphic"/></feMerge></filter>',
        '<filter id="softglow" x="-10%" y="-10%" width="120%" height="120%">'
        '<feGaussianBlur stdDeviation="3" result="blur"/>'
        '<feMerge><feMergeNode in="blur"/><feMergeNode in="SourceGraphic"/></feMerge></filter>',
        '<radialGradient id="halo" cx="50%" cy="55%" r="50%">'
        '<stop offset="0%" stop-color="#0c3a2a" stop-opacity="0.55"/>'
        '<stop offset="100%" stop-color="#030806" stop-opacity="0"/></radialGradient>',
        "</defs>",
        '<rect width="100%" height="100%" fill="{}"/>'.format(BACKGROUND),
        '<rect width="100%" height="100%" fill="url(#halo)"/>',
        '<g font-family="{}" font-size="{}" text-anchor="middle">'.format(FONT, glyph_size),
        *rain_elements,
        "</g>",
        '<g filter="url(#softglow)">',
        *point_elements,
        "</g>",
        '<g font-family="{}" font-size="{}" font-weight="700" text-anchor="middle" filter="url(#glow)">'.format(FONT, glyph_size),
        *head_elements,
        "</g>",
    ]

    # I. terminal prompt under the tree (full logo only)
    if variant == "full":
        prompt_y = 1010
        parts.append(
            '<text x="{:.0f}" y="{}" font-family="{}" font-size="56" font-weight="600" '
            'fill="#e8fff6" text-anchor="end" filter="url(#glow)">'
            '<tspan fill="{}">&gt;</tspan> fusion2</text>'.format(
                center_x + 120, prompt_y, FONT, rgb_text(RAIN_COLOR)
            )
        )
        parts.append(
            '<rect x="{:.0f}" y="{}" width="30" height="58" fill="rgb(120,255,220)" filter="url(#glow)"/>'.format(
                center_x + 138, prompt_y - 48
            )
        )

    parts.append("</svg>")
    return "\n".join(parts)


# 4. command line --------------------------------------------------------------

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("out_svg")
    parser.add_argument("--seed", type=int, default=7)
    parser.add_argument("--variant", choices=["full", "icon"], default="full")
    arguments = parser.parse_args()
    svg_text = build_svg(arguments.seed, arguments.variant)
    with open(arguments.out_svg, "w", encoding="utf-8") as svg_file:
        svg_file.write(svg_text)
    print("wrote", arguments.out_svg)
