"""Rebuild the original FUSION2 logo with a code half that mirrors the tree.

The original logo (docs/fusion2_logo.png) is kept pixel for pixel, except
for the code half right of the trunk. That half is rebuilt from the
original's own code pixels, so its colors, glow, characters, and column
look are unchanged; only where each column runs is changed:

  1. Each code column of the original is cut out as a vertical strip.
  2. For every column, the rows where the mirrored tree reaches that
     column's distance from the trunk are found. These follow the left
     half's branch tiers, so the code's width and its breaks sit at the
     same heights as the branches on the left.
  3. The strip's own pixels are slid into those rows. Each stretch starts
     and ends on a gap between characters, so no character is cut.
     Columns past the original's outer edge reuse strips from the middle.
  4. Roots: the left half's root points are mirrored, and small copies of
     the original's own characters are placed along the strands in code
     columns, so the roots are text like the rest of the code half and
     match the left half's shape. (--roots bars draws thin glowing bars
     instead.) This replaces the original's flat ground line.

Usage (needs numpy and Pillow, for example the Anaconda Python):
    python rebuild_fusion2_logo_symmetric.py <original.png> <out.png> [--seed N]
        [--roots text|bars]
"""

import argparse
import random

import numpy as np
from PIL import Image, ImageFilter


# 1. settings -----------------------------------------------------------------

SEAM_X = 587                 # trunk position in the original
CODE_TOP_Y = 100             # rows of the code half that are rebuilt
CROWN_BOTTOM_Y = 790         # code columns stop here; roots take over below
ROOT_TOP_Y = 760             # top of the band of root and shrub points
REBUILD_BOTTOM_Y = 900       # last row of the rebuilt region (prompt is below)

# column strips of the original code, measured from the column profile:
# (left edge, right edge) in pixels; the first strip is the trunk column
ORIGINAL_STRIPS = [
    (588, 603), (603, 621), (621, 640), (640, 661), (661, 681),
    (681, 697), (697, 714), (714, 732), (732, 751), (751, 770),
]
EXTRA_STRIP_WIDTH = 18       # spacing for columns past the original's edge
N_DONOR_STRIPS = 5           # brightest strips reused for the outer columns
FIRST_DONOR_COLUMN = 8       # columns from here outward use donor strips (the
                             # original's outer strips are too sparse)

EDGE_SMOOTH_ROWS = 9         # rows over which the tree outline is smoothed
MIN_RUN_ROWS = 9             # shorter stretches than this are left empty
EDGE_TOLERANCE = 2           # a column runs where the tree reaches within this
GAP_MAX_BRIGHTNESS = 40      # a row of a strip this dark counts as a gap
HALO_FLOOR = 8               # light this faint above background is dropped (strip halo)
FEATHER_PIXELS = 3           # soft edge on each side of a laid-in piece
ROOT_GLYPH_SCALE = 0.62      # root characters are this fraction of the crown's size
ROOT_CELL_WIDTH = 9          # spacing of root characters across, in pixels
ROOT_CELL_HEIGHT = 11        # spacing of root characters down, in pixels
ROOT_DENSITY_BLUR = 2.0      # blur of the mirrored roots before placing characters
ROOT_MIN_DENSITY = 0.08      # root density a cell needs to get a character
ROOT_GLOW_RADIUS = 2.5       # glow around the root characters, in pixels
ROOT_GLOW_GAIN = 1.2         # strength of that glow
ROOT_WHITE_SHARE = 0.08      # share of root characters drawn from the white ones
ROOT_LINE_SPACING = 3        # every 3rd pixel column of the mirrored roots is drawn
ROOT_SMEAR_ROWS = 2          # vertical smear of the root bars, in rows
ROOT_GAIN = 1.1              # brightness of the root bars
ROOT_COLOR = (70, 255, 110)  # the original's bright ground-bar green


# 2. helper functions ----------------------------------------------------------

def running_max(values, half_window):
    padded = np.pad(values, half_window, mode="edge")
    stacked = [padded[offset:offset + len(values)] for offset in range(2 * half_window + 1)]
    return np.max(stacked, axis=0)


def tree_mask(image):
    """Pixels of the point-cloud tree: bright, teal, left of the trunk."""
    green = image[..., 1]
    blue = image[..., 2]
    is_tree = (green > 25) & (blue >= 0.6 * green)
    is_tree[:, SEAM_X:] = False
    is_tree[REBUILD_BOTTOM_Y:] = False
    return is_tree


def left_extent_by_row(is_tree):
    """Distance from the trunk to the tree's outer edge in each row."""
    column_distance = SEAM_X - np.arange(is_tree.shape[1])
    extent = np.where(is_tree, column_distance[None, :], 0).max(axis=1).astype(float)
    return running_max(extent, EDGE_SMOOTH_ROWS)


def runs_of_true(flags):
    """Return (start, end) index pairs of each run of True values."""
    runs = []
    index = 0
    while index < len(flags):
        if not flags[index]:
            index += 1
            continue
        start = index
        while index < len(flags) and flags[index]:
            index += 1
        runs.append((start, index))
    return runs


def strip_tape(image, background, strip):
    """The strip's code pixels from its first to last lit row, and its gap rows.

    The tape is what gets slid into place; gap rows are where a stretch may
    start or end without cutting a character.
    """
    left, right = strip
    strip_pixels = image[CODE_TOP_Y:CROWN_BOTTOM_Y, left:right].astype(float)
    row_brightness = (strip_pixels - background).clip(0).max(axis=(1, 2))
    lit_rows = np.nonzero(row_brightness > GAP_MAX_BRIGHTNESS)[0]
    tape = strip_pixels[lit_rows.min():lit_rows.max() + 1]
    tape_brightness = row_brightness[lit_rows.min():lit_rows.max() + 1]
    is_gap = tape_brightness <= GAP_MAX_BRIGHTNESS
    return tape, is_gap


def snap_down_to_gap(is_gap, row, limit):
    """First gap row at or after `row`, but not past `limit`."""
    for candidate in range(row, min(limit, len(is_gap))):
        if is_gap[candidate]:
            return candidate
    return row


def snap_up_to_gap(is_gap, row, floor):
    """Last gap row at or before `row`, but not before `floor`."""
    for candidate in range(min(row, len(is_gap) - 1), floor, -1):
        if is_gap[candidate]:
            return candidate
    return row


def cut_glyph_stamps(tapes, background, scale):
    """Cut single characters out of the code strips, as light above background.

    A character is a stretch of a strip between two gap rows that is about
    one character tall. Each is shrunk by `scale` for use in the roots.
    """
    stamps = []
    for tape, is_gap in tapes[1:]:
        row = 0
        while row < len(tape):
            if is_gap[row]:
                row += 1
                continue
            glyph_start = row
            while row < len(tape) and not is_gap[row]:
                row += 1
            glyph_height = row - glyph_start
            if glyph_height < 8 or glyph_height > 22:
                continue
            glyph_light = (tape[glyph_start:row] - background - HALO_FLOOR).clip(0)
            if glyph_light.max() < 80:
                continue
            glyph_image = Image.fromarray(glyph_light.clip(0, 255).astype(np.uint8), "RGB")
            new_size = (
                max(int(round(glyph_image.width * scale)), 1),
                max(int(round(glyph_image.height * scale)), 1),
            )
            small_glyph = glyph_image.resize(new_size, Image.LANCZOS)
            stamps.append(np.asarray(small_glyph).astype(float))
    return stamps


# 3. rebuild -------------------------------------------------------------------

def rebuild(original_path, out_path, seed, root_style):
    rng = random.Random(seed)

    # A. read the original and estimate the background color
    image = np.asarray(Image.open(original_path).convert("RGB")).astype(float)
    #    for each row, taken from an empty area right of the tree
    background_rows = np.median(image[:, 1000:1150], axis=1)
    background = np.median(background_rows[CODE_TOP_Y:REBUILD_BOTTOM_Y], axis=0)

    # B. measure the tree's outline, row by row
    is_tree = tree_mask(image)
    extent = left_extent_by_row(is_tree)

    # C. cut a tape from every original strip before clearing anything
    tapes = [strip_tape(image, background, strip) for strip in ORIGINAL_STRIPS]

    # D. clear the code half of the original
    rebuilt = image.copy()
    rebuilt[CODE_TOP_Y:REBUILD_BOTTOM_Y, SEAM_X + 1:] = background_rows[CODE_TOP_Y:REBUILD_BOTTOM_Y, None, :]

    # E. list every column: the original strips, then extra columns outward
    columns = []
    #    (the outer columns borrow the brightest strips, ranked by total light)
    strip_light = [float((tape - background).clip(0).sum()) for tape, _ in tapes]
    ranked_strips = sorted(range(1, len(tapes)), key=lambda strip_i: -strip_light[strip_i])
    donor_strips = ranked_strips[:N_DONOR_STRIPS]
    for strip_i, strip in enumerate(ORIGINAL_STRIPS):
        if strip_i >= FIRST_DONOR_COLUMN:
            columns.append((strip[0], rng.choice(donor_strips)))
        else:
            columns.append((strip[0], strip_i))
    max_extent = extent[CODE_TOP_Y:CROWN_BOTTOM_Y].max()
    next_left = ORIGINAL_STRIPS[-1][1]
    while next_left - SEAM_X < max_extent:
        columns.append((next_left, rng.choice(donor_strips)))
        next_left += EXTRA_STRIP_WIDTH

    # F. slide each column's tape into the rows the mirrored tree covers
    for column_left, tape_i in columns:
        tape, is_gap = tapes[tape_i]
        tape_width = tape.shape[1]
        column_right = min(column_left + tape_width, rebuilt.shape[1])
        column_distance = column_left + tape_width / 2 - SEAM_X
        is_trunk = column_left == ORIGINAL_STRIPS[0][0]

        is_reached = extent >= column_distance - EDGE_TOLERANCE
        if is_trunk:
            is_reached = extent > 0
        is_reached[:CODE_TOP_Y] = False
        is_reached[CROWN_BOTTOM_Y:] = False

        tape_position = rng.randrange(0, max(len(tape) // 3, 1))
        for run_start, run_end in runs_of_true(is_reached):
            run_length = run_end - run_start
            if run_length < MIN_RUN_ROWS:
                continue

            # start on a gap in the tape, wrapping to the top when it runs out
            if tape_position + run_length >= len(tape):
                tape_position = 0
            tape_start = snap_down_to_gap(is_gap, tape_position, tape_position + 20)
            tape_end = min(tape_start + run_length, len(tape))
            tape_end = snap_up_to_gap(is_gap, tape_end - 1, tape_start) + 1
            piece = tape[tape_start:tape_end, :column_right - column_left]

            # lay the piece in as added light: only its glow above the
            #    background, minus the faint halo, with feathered edges
            piece_light = (piece - background - HALO_FLOOR).clip(0)
            piece_height, piece_width = piece_light.shape[:2]
            feather_x = np.minimum(np.arange(piece_width) + 1, piece_width - np.arange(piece_width))
            feather_x = np.clip(feather_x / FEATHER_PIXELS, 0, 1)
            feather_y = np.minimum(np.arange(piece_height) + 1, piece_height - np.arange(piece_height))
            feather_y = np.clip(feather_y / FEATHER_PIXELS, 0, 1)
            piece_light = piece_light * feather_y[:, None, None] * feather_x[None, :, None]
            rows_slice = slice(run_start, run_start + piece_height)
            rebuilt[rows_slice, column_left:column_right] = np.maximum(
                rebuilt[rows_slice, column_left:column_right],
                background_rows[rows_slice, None, :] + piece_light,
            )
            tape_position = tape_end

    # G. roots: mirror the left half's root points, then place small copies
    #    of the original's own characters along the strands, in code columns,
    #    brighter where the mirrored roots are dense
    root_band = slice(ROOT_TOP_Y, REBUILD_BOTTOM_Y)
    root_brightness = image[root_band].max(axis=-1) / 255.0
    root_alpha = np.where(is_tree[root_band], root_brightness, 0.0)
    if root_style == "text":

        # A. mirror the root points into the code half
        mirrored_roots = np.zeros((root_alpha.shape[0], image.shape[1]), dtype=float)
        for source_col in range(SEAM_X - 1, -1, -1):
            mirrored_x = 2 * SEAM_X - source_col
            if mirrored_x < image.shape[1]:
                mirrored_roots[:, mirrored_x] = root_alpha[:, source_col]

        # B. smooth the mirrored roots into a density map for placing characters
        roots_image = Image.fromarray((mirrored_roots.clip(0, 1) * 255).astype(np.uint8), "L")
        roots_blurred = roots_image.filter(ImageFilter.GaussianBlur(ROOT_DENSITY_BLUR))
        root_density = np.asarray(roots_blurred).astype(float) / 255.0

        # C. cut single characters out of the original code columns
        glyph_stamps = cut_glyph_stamps(tapes, background, ROOT_GLYPH_SCALE)

        # sort them into green and white characters (white: red close to green)
        green_stamps = []
        white_stamps = []
        for stamp in glyph_stamps:
            total_light = stamp.reshape(-1, 3).sum(axis=0)
            if total_light[0] > 0.6 * total_light[1]:
                white_stamps.append(stamp)
            else:
                green_stamps.append(stamp)
        if not white_stamps:
            white_stamps = green_stamps

        # D. one character per cell where the roots are dense enough
        root_light = np.zeros(image.shape, dtype=float)
        cell_x = SEAM_X + 4
        while cell_x < image.shape[1] - ROOT_CELL_WIDTH:
            cell_y = 0
            while cell_y < root_density.shape[0] - ROOT_CELL_HEIGHT:
                cell = root_density[cell_y:cell_y + ROOT_CELL_HEIGHT, cell_x:cell_x + ROOT_CELL_WIDTH]
                cell_density = float(cell.mean())
                is_dense_enough = cell_density >= ROOT_MIN_DENSITY
                keep_chance = min((cell_density - 0.05) / 0.25, 1.0)
                if is_dense_enough and rng.random() < keep_chance:
                    if rng.random() < ROOT_WHITE_SHARE:
                        stamp = rng.choice(white_stamps)
                    else:
                        stamp = rng.choice(green_stamps)
                    stamp_height, stamp_width = stamp.shape[:2]
                    level = min(0.5 + cell_density / 0.3, 1.3)
                    stamp_top = ROOT_TOP_Y + cell_y + (ROOT_CELL_HEIGHT - stamp_height) // 2
                    stamp_left = cell_x + (ROOT_CELL_WIDTH - stamp_width) // 2
                    stamp_rows = slice(stamp_top, stamp_top + stamp_height)
                    stamp_cols = slice(stamp_left, stamp_left + stamp_width)
                    root_light[stamp_rows, stamp_cols] = np.maximum(
                        root_light[stamp_rows, stamp_cols], stamp * level
                    )
                cell_y += ROOT_CELL_HEIGHT
            cell_x += ROOT_CELL_WIDTH

        # E. add a soft glow around the root characters, like the crown's code
        root_light_image = Image.fromarray(root_light.clip(0, 255).astype(np.uint8), "RGB")
        root_glow_image = root_light_image.filter(ImageFilter.GaussianBlur(ROOT_GLOW_RADIUS))
        root_glow = np.asarray(root_glow_image).astype(float)
        root_light = root_light + ROOT_GLOW_GAIN * root_glow

    else:
        # A. roots as bars: mirror the left half's root points in full, so the strands
        #    keep their shape, keeping only every ROOT_LINE_SPACING-th pixel
        #    column so they read as the original's thin vertical code bars
        root_layer = np.zeros(image.shape[:2], dtype=float)
        for source_col in range(SEAM_X - 1, -1, -1):
            mirrored_x = 2 * SEAM_X - source_col
            if mirrored_x >= image.shape[1]:
                continue
            if (mirrored_x - SEAM_X) % ROOT_LINE_SPACING != 0:
                continue
            root_layer[root_band, mirrored_x] = root_alpha[:, source_col]

        # B. smear the bars vertically, add the original's glow, add as light
        smeared = np.zeros_like(root_layer)
        for shift in range(-ROOT_SMEAR_ROWS, ROOT_SMEAR_ROWS + 1):
            smeared = np.maximum(smeared, np.roll(root_layer, shift, axis=0) * (1 - abs(shift) / (ROOT_SMEAR_ROWS + 1)))
        smeared_image = Image.fromarray((smeared.clip(0, 1) * 255).astype(np.uint8), "L")
        root_glow = np.asarray(smeared_image.filter(ImageFilter.GaussianBlur(2.0))).astype(float) / 255.0
        root_light = np.clip(ROOT_GAIN * smeared + 1.3 * root_glow, 0, 1)[..., None] * np.array(ROOT_COLOR, dtype=float)

    # H. add the roots as light, only right of the trunk and within the
    #    rebuilt rows, so the tree and the prompt stay exactly as in the original
    code_rows = slice(CODE_TOP_Y, REBUILD_BOTTOM_Y)
    code_cols = slice(SEAM_X + 1, None)
    rebuilt[code_rows, code_cols] = np.maximum(
        rebuilt[code_rows, code_cols],
        background_rows[code_rows, None, :] + root_light[code_rows, code_cols],
    )

    # I. save
    Image.fromarray(rebuilt.clip(0, 255).astype(np.uint8), "RGB").save(out_path)
    print("wrote", out_path)


# 4. command line --------------------------------------------------------------

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("original_png")
    parser.add_argument("out_png")
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--roots", choices=["text", "bars"], default="text")
    arguments = parser.parse_args()
    rebuild(arguments.original_png, arguments.out_png, arguments.seed, arguments.roots)
