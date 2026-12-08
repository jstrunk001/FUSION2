"""Make a white-background version of the FUSION2 logo from the dark one.

Usage:
    python make_fusion2_logo_white.py <dark_logo.png> <out.png>

The dark logo is docs/assets/fusion2_logo_dark.png. The white output is the
default logo, docs/assets/fusion2_logo.png, used by the README and the manual.

The dark logo is light drawn on a near-black background. Each pixel's
brightness above the background is read as how much ink covers that pixel.
The color under that ink is darkened so it stays readable on white: bright
green and teal become deeper green and teal, and near-white characters
(the prompt text and the white code characters) become near-black.
"""

import sys

import numpy as np
from PIL import Image

# 1. settings
BACKGROUND_RGB = np.array([4.0, 6.0, 8.0])   # the dark logo's background color
INK_FLOOR = 0.05          # light below this is glow haze and is dropped
INK_FULL = 0.65           # light at or above this is solid ink
INK_GAMMA = 0.8           # below 1 keeps thin points visible
PROMPT_TOP_Y = 900        # rows from here down hold the "fusion2 >" prompt and cursor
PROMPT_INK_FLOOR = 0.30   # the prompt's glow is wide, so its haze cutoff is higher
PROMPT_INK_FULL = 0.55    # and its edges go to solid ink quickly, for crisp letters
VALUE_SATURATED = 0.45    # brightness of fully saturated ink (greens, teals)
VALUE_GRAY = 0.13         # brightness of gray or white ink (text, white glyphs)
SATURATION_BOOST = 1.15   # saturation multiplier, so darkened colors stay vivid


def rgb_to_hsv(rgb):
    """Convert an array of RGB values in 0-1 to hue, saturation, value."""
    # A. find the largest and smallest channel of each pixel
    channel_max = rgb.max(axis=-1)
    channel_min = rgb.min(axis=-1)
    channel_range = channel_max - channel_min

    # B. saturation and value
    saturation = np.where(channel_max > 0, channel_range / np.maximum(channel_max, 1e-9), 0.0)
    value = channel_max

    # C. hue, from which channel is largest
    red, green, blue = rgb[..., 0], rgb[..., 1], rgb[..., 2]
    safe_range = np.maximum(channel_range, 1e-9)
    hue_red = ((green - blue) / safe_range) % 6
    hue_green = (blue - red) / safe_range + 2
    hue_blue = (red - green) / safe_range + 4
    hue = np.where(channel_max == red, hue_red, np.where(channel_max == green, hue_green, hue_blue))
    hue = np.where(channel_range > 0, hue / 6.0, 0.0)
    return hue, saturation, value


def hsv_to_rgb(hue, saturation, value):
    """Convert hue, saturation, value arrays in 0-1 back to RGB in 0-1."""
    sector = np.floor(hue * 6).astype(int) % 6
    fraction = hue * 6 - np.floor(hue * 6)
    p = value * (1 - saturation)
    q = value * (1 - fraction * saturation)
    t = value * (1 - (1 - fraction) * saturation)
    choices = [
        np.stack([value, t, p], -1)
        , np.stack([q, value, p], -1)
        , np.stack([p, value, t], -1)
        , np.stack([p, q, value], -1)
        , np.stack([t, p, value], -1)
        , np.stack([value, p, q], -1)
    ]
    rgb = np.zeros(hue.shape + (3,))
    for sector_i in range(6):
        rgb[sector == sector_i] = choices[sector_i][sector == sector_i]
    return rgb


def make_white_version(dark_path, out_path):
    # 1. read the dark logo
    dark_rgb = np.asarray(Image.open(dark_path).convert("RGB")).astype(float)

    # 2. remove the background color, leaving only the drawn light
    light_rgb = np.clip(dark_rgb - BACKGROUND_RGB, 0, None) / (255.0 - BACKGROUND_RGB)

    # 3. read ink coverage from the brightest channel
    light_peak_only = light_rgb.max(axis=-1)
    ink_floor = np.full(light_peak_only.shape, INK_FLOOR)
    ink_full = np.full(light_peak_only.shape, INK_FULL)
    ink_floor[PROMPT_TOP_Y:, :] = PROMPT_INK_FLOOR
    ink_full[PROMPT_TOP_Y:, :] = PROMPT_INK_FULL
    light_rescaled = np.clip((light_peak_only - ink_floor) / (ink_full - ink_floor), 0, 1)
    ink_coverage = light_rescaled ** INK_GAMMA

    # 4. find the full-strength color under the ink
    light_peak = np.maximum(light_rgb.max(axis=-1, keepdims=True), 1e-6)
    ink_color_full = light_rgb / light_peak

    # 5. darken the ink color: saturated colors to a mid tone, grays to near-black
    hue, saturation, _ = rgb_to_hsv(ink_color_full)
    saturation_vivid = np.clip(saturation * SATURATION_BOOST, 0, 1)
    value_dark = VALUE_GRAY + (VALUE_SATURATED - VALUE_GRAY) * saturation
    ink_color_dark = hsv_to_rgb(hue, saturation_vivid, value_dark)

    # 6. lay the ink over white
    coverage = ink_coverage[..., None]
    white_rgb = (1 - coverage) * 1.0 + coverage * ink_color_dark

    # 7. save
    out_image = Image.fromarray(np.round(white_rgb * 255).astype(np.uint8))
    out_image.save(out_path)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    make_white_version(sys.argv[1], sys.argv[2])
