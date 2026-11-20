# SPDX-License-Identifier: MIT
"""Validate the float resolve readback from test_d3d11_centroid.cpp."""
import argparse
import csv
from fractions import Fraction as F
from math import isclose

# Standard 4x sample coordinates in sixteenths, relative to pixel top left.
SAMPLES = ((6, 2), (14, 6), (2, 10), (10, 14))
INTERIOR = ((17, 19), (21, 32))
EDGE = (24, 24)
OUTSIDE = (25, 24)
TOLERANCE = 2e-5


def color(x, y, covered):
    right = (x - 8) / F(65, 4)
    blue = (y - 8) / 48
    perspective = (1 - right, (right - blue) / 2, blue / 4)
    total = sum(perspective)
    return tuple(float(v / total * covered) for v in perspective) + (float(covered),)


def matches(actual, expected):
    return all(isclose(a, b, abs_tol=TOLERANCE, rel_tol=0)
               for a, b in zip(actual, expected))


def verify(capture, center_fallback):
    with open(capture, newline="") as stream:
        pixels = {}
        for mode, tag, x, y, *channels in csv.reader(stream):
            key = mode, int(tag), int(x), int(y)
            if key in pixels or len(channels) != 4:
                raise SystemExit(f"Invalid readback row for {key}")
            pixels[key] = tuple(map(float, channels))

    def check(key, expected):
        actual = pixels.pop(key, None)
        if actual is None or not matches(actual, expected):
            raise SystemExit(f"{key}: read {actual}, expected {expected}")
        return actual

    for index, sample in enumerate(SAMPLES):
        for axis, coordinate in zip(("x", "y"), sample):
            for step in range(1, 16, 2):
                alpha = 0.25 if coordinate < step else 0
                check((f"sample-{axis}", 16 * index + step, *EDGE), (0, 0, 0, alpha))
        print(f"sample {index}: standard coordinate {sample} bracketed by raster sweeps")

    for mode in ("center", "centroid"):
        for x, y in INTERIOR:
            expected = color(x + F(1, 2), y + F(1, 2), 1)
            actual = check((mode, 0, x, y), expected)
            print(f"{mode} interior {(x, y)}: read {actual}, expected {expected}")
        check((mode, 0, *OUTSIDE), (0, 0, 0, 0))

    # Only sample 2 is left of the vertical edge x=24.25. Center lies
    # outside. Resolve averages the single shaded sample with three zeros.
    x, y = EDGE
    center = color(x + F(1, 2), y + F(1, 2), F(1, 4))
    sx, sy = SAMPLES[2]
    centroid = color(x + F(sx, 16), y + F(sy, 16), F(1, 4))
    center_actual = check(("center", 0, *EDGE), center)
    centroid_expected = center if center_fallback else centroid
    centroid_actual = check(("centroid", 0, *EDGE), centroid_expected)
    print(f"edge center: read {center_actual}, expected {center}")
    print(f"edge centroid: read {centroid_actual}, covered-sample reference {centroid}")
    if center_fallback:
        print("Observed backend limit: centroid evaluated at center")
    else:
        delta = max(abs(a - b) for a, b in zip(center_actual, centroid_actual))
        if delta <= 2 * TOLERANCE:
            raise SystemExit("Edge readback did not distinguish centroid from center")
        print(f"Edge readback distinguished centroid from center by {delta:.9g}")
    if pixels:
        raise SystemExit(f"Unexpected readback rows: {list(pixels)}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture")
    parser.add_argument("--expect-center-fallback", action="store_true",
                        help="verify a backend that evaluates centroid at center")
    arguments = parser.parse_args()
    verify(arguments.capture, arguments.expect_center_fallback)
