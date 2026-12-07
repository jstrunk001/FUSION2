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
  4. Roots: the left half's root points are mirrored in full and drawn
     in the original's code green as thin, vertically smeared bars, so the
     strands match the left half; this replaces the original's flat ground
     line.

Usage (needs numpy and Pillow, for example the Anaconda Python):
    python rebuild_fusion2_logo_symmetric.py <original.png> <out.png> [--seed N]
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


# 3. rebuild -------------------------------------------------------------------

def rebuild(original_path, out_path, seed):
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

    # G. roots: mirror the left half's root points in full, so the strands
    #    keep their shape, keeping only every ROOT_LINE_SPACING-th pixel
    #    column so they read as the original's thin vertical code bars
    root_band = slice(ROOT_TOP_Y, REBUILD_BOTTOM_Y)
    root_brightness = image[root_band].max(axis=-1) / 255.0
    root_alpha = np.where(is_tree[root_band], root_brightness, 0.0)
    root_layer = np.zeros(image.shape[:2], dtype=float)
    for source_col in range(SEAM_X - 1, -1, -1):
        mirrored_x = 2 * SEAM_X - source_col
        if mirrored_x >= image.shape[1]:
            continue
        if (mirrored_x - SEAM_X) % ROOT_LINE_SPACING != 0:
            continue
        root_layer[root_band, mirrored_x] = root_alpha[:, source_col]

    # H. smear the bars vertically, add the original's glow, add as light
    smeared = np.zeros_like(root_layer)
    for shift in range(-ROOT_SMEAR_ROWS, ROOT_SMEAR_ROWS + 1):
        smeared = np.maximum(smeared, np.roll(root_layer, shift, axis=0) * (1 - abs(shift) / (ROOT_SMEAR_ROWS + 1)))
    smeared_image = Image.fromarray((smeared.clip(0, 1) * 255).astype(np.uint8), "L")
    root_glow = np.asarray(smeared_image.filter(ImageFilter.GaussianBlur(2.0))).astype(float) / 255.0
    root_light = np.clip(ROOT_GAIN * smeared + 1.3 * root_glow, 0, 1)[..., None] * np.array(ROOT_COLOR, dtype=float)
    #    (only right of the trunk and within the rebuilt rows, so the tree and
    #    the prompt stay exactly as in the original)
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
    arguments = parser.parse_args()
    rebuild(arguments.original_png, arguments.out_png, arguments.seed)
