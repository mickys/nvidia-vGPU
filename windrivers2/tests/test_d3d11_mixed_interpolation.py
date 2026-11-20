# SPDX-License-Identifier: MIT
"""Check round53 MRT readback against exact pixel-center interpolation."""
import argparse
import csv
from fractions import Fraction
from math import isclose
from pathlib import Path

ORDERS = ("forward", "reverse")
INSIDE = ((17, 19), (35, 15), (11, 38))
OUTSIDE = (52, 52)
TOLERANCE = 2e-5
# Per-vertex RGBA numerators in eighths, indexed by COLOR semantic.
COLORS = (
    ((1, 6, 2, 7), (5, 1, 7, 2), (3, 4, 1, 5)),
    ((7, 2, 5, 1), (2, 7, 1, 6), (6, 3, 4, 3)),
)


def expected(target, x, y, control):
    # The 64x64 viewport maps the vertices to (8,8), (56,8), and (8,56).
    right = Fraction(2 * x + 1 - 16, 96)
    bottom = Fraction(2 * y + 1 - 16, 96)
    weights = (1 - right - bottom, right, bottom)
    if min(weights) < 0:
        return (-1, -1, -1, -1)
    semantic = 1 - target if control == "outputs" else target
    perspective = semantic == (1 if control == "modes" else 0)
    if perspective:
        divided = [weight / w for weight, w in zip(weights, (1, 2, 4))]
        weights = tuple(weight / sum(divided) for weight in divided)
    return tuple(sum(weight * value for weight, value in zip(weights, channel)) / 8
                 for channel in zip(*COLORS[semantic]))


def main(capture, control):
    keys = [(order, target, *point) for order in ORDERS for target in range(2)
            for point in (*INSIDE, OUTSIDE)]
    actual = {}
    with capture.open(newline="") as stream:
        for order, target, x, y, *channels in csv.reader(stream):
            key = (order, int(target), int(x), int(y))
            if key in actual or len(channels) != 4:
                raise SystemExit(f"Invalid readback row for {key}")
            actual[key] = tuple(map(float, channels))
    if actual.keys() != set(keys):
        raise SystemExit(f"Unexpected readback keys: {actual.keys()}")

    for key in keys:
        order, target, x, y = key
        pixel = actual[key]
        reference = tuple(map(float, expected(target, x, y, control)))
        if not all(isclose(a, b, rel_tol=0, abs_tol=TOLERANCE)
                   for a, b in zip(pixel, reference)):
            raise SystemExit(f"{key}: read {pixel}, expected {reference}")
        if control and (x, y) in INSIDE:
            standard = expected(target, x, y, None)
            if max(abs(a - b) for a, b in zip(pixel, standard)) <= 2 * TOLERANCE:
                raise SystemExit(f"{key}: {control} swap did not differ from standard")
        print(f"{order} target {target} ({x},{y}): read {pixel}, expected {reference}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path)
    parser.add_argument("--control", choices=("outputs", "modes"))
    args = parser.parse_args()
    main(args.capture, args.control)
