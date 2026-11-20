# SPDX-License-Identifier: MIT
"""Validate CSV readback from test_d3d11_interpolation.cpp."""
import csv
from fractions import Fraction
from itertools import combinations
from math import isclose
from pathlib import Path
import sys

MODES = ("flat", "perspective", "noperspective")
INSIDE = ((17, 19), (35, 15), (11, 38))
OUTSIDE = (52, 52)
TOLERANCE = 2e-5


def expected(mode, x, y):
    # The perspective divide and 64x64 D3D viewport put the three vertices
    # at (8,8), (56,8), and (8,56). Evaluate the two edge slopes at the
    # pixel center. Each vertex contributes to just one RGB channel.
    green = (Fraction(x) + Fraction(1, 2) - 8) / 48
    blue = (Fraction(y) + Fraction(1, 2) - 8) / 48
    weights = (1 - green - blue, green, blue)
    if min(weights) < 0:
        return (-1, -1, -1, -1)
    if mode == "flat":
        return (1, 0, 0, 1)
    if mode == "perspective":
        divided = [weight / w for weight, w in zip(weights, (1, 2, 4))]
        weights = tuple(weight / sum(divided) for weight in divided)
    return (*weights, 1)


def main(capture):
    with Path(capture).open(newline="") as stream:
        rows = list(csv.reader(stream))
    keys = [(mode, *point) for mode in MODES for point in (*INSIDE, OUTSIDE)]
    actual = {}
    for mode, x, y, *channels in rows:
        key = (mode, int(x), int(y))
        if key in actual or len(channels) != 4:
            raise SystemExit(f"Invalid readback row for {key}")
        actual[key] = tuple(map(float, channels))
    if actual.keys() != set(keys):
        raise SystemExit(f"Unexpected readback keys: {actual.keys()}")

    for key in keys:
        pixel = actual[key]
        reference = tuple(map(float, expected(*key)))
        if not all(isclose(a, b, rel_tol=0, abs_tol=TOLERANCE)
                   for a, b in zip(pixel, reference)):
            raise SystemExit(f"{key}: read {pixel}, expected {reference}")
        print(f"{key}: read {pixel}, expected {reference}")
    for point in INSIDE:
        for left, right in combinations(MODES, 2):
            delta = max(abs(a - b) for a, b in
                        zip(actual[(left, *point)], actual[(right, *point)]))
            if delta <= 2 * TOLERANCE:
                raise SystemExit(f"{point}: could not distinguish {left} and {right}")


if __name__ == "__main__":
    main(sys.argv[1])
