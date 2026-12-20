"""Check forevertas-ui-capture PACKS C03_REPLAY OUT c03-water-restarts.

CPU image comparison, no additional renderer or game files required here.
Requires Pillow and NumPy. Use FT_CAPTURE_FLAT_ONLY=1 for the Simplified-only
fixture. Do not compare screenshots from different renderers to each other.
"""
import argparse
from pathlib import Path

import numpy as np
from PIL import Image


def measure(directory, state):
    def load(suffix):
        with Image.open(directory / f"{state}-{suffix}.png") as image:
            return np.asarray(image.convert("RGB"), dtype=np.int16)

    off, bare, on, water = (load(s) for s in ("off-car", "off-empty", "on-car", "on-empty"))

    def difference(left, right):
        return np.abs(left - right).max(axis=2)

    # Pixels independently known to contain both the car and water; avoid
    # antialias edges, crosshairs, and background-only pixels.
    mask = (difference(off, bare) > 16) & (difference(water, bare) > 12)
    inner = mask.copy()
    inner[[0, -1], :] = False
    inner[:, [0, -1]] = False
    for axis in (0, 1):
        for step in (-1, 1):
            inner &= np.roll(mask, step, axis)
    count = int(inner.sum())
    if count < 100:
        raise ValueError(f"{state}: inconclusive; only {count} usable pixels")
    delta = difference(on, off)[inner]
    unchanged = float(np.mean(delta <= 2))
    contrast = float(np.median(difference(on, water)[inner]))
    print(f"{state}: {count} pixels; unchanged {unchanged:.1%}; ghost/water contrast {contrast:.1f}")
    return unchanged, contrast


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--crossing", action="store_true", help="also require visible parts on both sides at the controlled intersection")
    args = parser.parse_args()
    above, _ = measure(args.directory, "above-latest")
    below, _ = measure(args.directory, "below-latest")
    _, front = measure(args.directory, "above-earlier")
    _, back = measure(args.directory, "below-earlier")
    ok = above > 0.94 and below < 0.06 and front > 2 * back
    if args.crossing:
        fraction, _ = measure(args.directory, "crossing-latest")
        ok &= 0.03 < fraction < 0.97
    if not ok:
        raise SystemExit("Water did not separate the foreground and submerged restart portions")


if __name__ == "__main__":
    main()
