#!/usr/bin/env python3
"""Compare archived Tutorial07 staging BMPs and classify phase-1 desktop bursts."""

import argparse
from collections import Counter
from pathlib import Path
import re
import struct


RGB_TOLERANCE = 1  # Maximum channel delta in G02 round 11 and 14 WARP/NVIDIA pairs.
BACKGROUND = (25, 25, 112)
POINTS = {
    (80, 102), (110, 104), (80, 131), (110, 133),
    (16, 16), (175, 16), (16, 175), (175, 175),
}
FOREGROUND = re.compile(r"foreground=([01]) foregroundHWND=\w+")
PLACEMENT = re.compile(
    r"Phase=1 HWND=\w+ PID=\d+ monitor=\w+ \S+ "
    r"client=\((-?\d+),(-?\d+)\) (\d+)x(\d+) visible=1 foreground=[01]"
)
OWNERSHIP = re.compile(r"client=(\d+),(\d+) screen=(-?\d+),(-?\d+) hit=\w+ owned=([01]) Enter GetPixel")
READ = re.compile(r"point=(\d+),(\d+) observed=([0-9a-fA-F]{1,8}) expected=[0-9a-fA-F]+ valid=([01]) match=[01]")


def read_bmp(path, size):
    data = path.read_bytes()
    if len(data) != 54 + 4 * size * size or data[:2] != b"BM":
        raise ValueError(f"{path}: invalid BMP signature or length")
    if struct.unpack_from("<I", data, 2)[0] != len(data) or struct.unpack_from(
        "<IIiiHHI", data, 10
    ) != (54, 40, size, -size, 1, 32, 0):
        raise ValueError(f"{path}: expected a {size}x{size} top-down uncompressed 32-bit BMP")
    return [(r, g, b) for b, g, r, _ in struct.iter_unpack("BBBB", data[54:])]


def delta(a, b):
    return max(abs(x - y) for x, y in zip(a, b))


def compare(reference, actual):
    histogram = Counter(delta(a, b) for a, b in zip(reference, actual))
    mask = sum((a == BACKGROUND) != (b == BACKGROUND) for a, b in zip(reference, actual))
    print(f"pixels={len(reference)} RGB_delta={dict(sorted(histogram.items()))} "
          f"foreground={len(reference) - reference.count(BACKGROUND)}/"
          f"{len(actual) - actual.count(BACKGROUND)} mask_differences={mask}")
    return int(mask != 0 or max(histogram) > RGB_TOLERANCE)


def parse_observer(path):
    bursts = {}
    placement = None
    seen_initial_placement = False
    for line in path.read_text().splitlines():
        phase = re.fullmatch(r"Phase=([01]) (.+)", line)
        if not phase:
            # Recognize damaged headers by the producer's payload structure.
            # Application prose can also contain "Phase:" and "try=0".
            if re.search(r"(?:^|\s)(?:try=\d+ (?:client=|point=|foreground=|owned=)|"
                         r"HWND=\S+ PID=\d+ monitor=|placement failed HWND=)", line):
                raise ValueError(f"{path}: malformed phase prefix")
            continue
        if phase[1] == "0":
            if phase[2].startswith("HWND="):
                if seen_initial_placement:
                    raise ValueError(f"{path}: duplicate phase-0 placement record")
                seen_initial_placement = True
            continue
        payload = phase[2]
        if payload.startswith(("backbuffer=", "foreground requested=", "observer ",
                               "sampleReference=", "viewportCount=")):
            continue
        if payload.startswith("HWND"):
            match = PLACEMENT.fullmatch(line)
            if not match or placement is not None:
                raise ValueError(f"{path}: malformed or duplicate phase-1 placement record")
            placement = tuple(map(int, match.groups()))
            continue
        prefix = re.fullmatch(r"try=(0|[1-9][0-9]*) (.+)", payload)
        if not prefix:
            raise ValueError(f"{path}: malformed phase-1 record")
        attempt, record = prefix.groups()
        burst = bursts.setdefault(int(attempt), {})
        if match := FOREGROUND.fullmatch(record):
            key, value = "foreground", match[1] == "1"
        elif match := OWNERSHIP.fullmatch(record):
            key = ("owned", int(match[1]), int(match[2]))
            value = (int(match[3]), int(match[4]), match[5] == "1")
        elif match := READ.fullmatch(record):
            key = ("read", int(match[1]), int(match[2]))
            value = int(match[3], 16) if match[4] == "1" else None
        elif match := re.fullmatch(r"owned=(\d+)/(\d+) matched=\d+/\d+", record):
            key, value = "ownership_total", (int(match[1]), int(match[2]))
        else:
            raise ValueError(f"{path}: malformed phase-1 sample in burst {attempt}")
        if isinstance(key, tuple) and key[1:] not in POINTS:
            raise ValueError(f"{path}: unexpected phase-1 point in burst {attempt}: {key[1:]}")
        if key in burst:
            raise ValueError(f"{path}: duplicate phase-1 record in burst {attempt}: {key}")
        burst[key] = value
    return bursts, placement


def validate_coordinates(path, bursts, placement):
    if placement is None:
        print("phase1_screen_coordinates=unchecked (no phase-1 client origin recorded)")
        return
    origin_x, origin_y, width, height = placement
    checked = 0
    for attempt, burst in sorted(bursts.items()):
        for x, y in sorted(POINTS):
            sample = burst.get(("owned", x, y))
            if sample is None:
                continue
            screen_x, screen_y, _ = sample
            expected = (origin_x + x, origin_y + y)
            if not (0 <= x < width and 0 <= y < height):
                raise ValueError(f"{path}: burst {attempt} client point {(x, y)} outside {width}x{height}")
            if (screen_x, screen_y) != expected:
                raise ValueError(f"{path}: burst {attempt} client point {(x, y)}: "
                                 f"screen {(screen_x, screen_y)}, expected {expected}")
            checked += 1
    print(f"phase1_coordinate_pairs={checked}/{len(bursts) * len(POINTS)}")
    print(f"phase1_screen_coordinates=checked client_origin=({origin_x},{origin_y})")


def classify(burst, initial, resized):
    colors = {}
    for x, y in POINTS:
        value = burst.get(("read", x, y))
        sample = burst.get(("owned", x, y))
        if sample is not None and sample[2] and value is not None and value <= 0xffffff:
            colors[x, y] = (value & 255, (value >> 8) & 255, value >> 16)
    if colors.keys() != POINTS:
        label = "invalid-ownership" if any(
            not burst.get(("owned", *p), (0, 0, False))[2] for p in POINTS
        ) else "invalid-read"
        return label, len(colors)
    if burst.get("ownership_total") != (len(POINTS), len(POINTS)):
        return "invalid-ownership-summary", len(colors)
    if not burst.get("foreground"):
        return "invalid-foreground", len(colors)

    if set(colors.values()) == {(255, 255, 255)}:
        return "solid-white", len(colors)
    if set(colors.values()) == {(0, 0, 0)}:
        return "solid-black", len(colors)

    old_match = all(delta(color, initial[p]) <= RGB_TOLERANCE for p, color in colors.items())
    new_match = all(delta(color, resized[p]) <= RGB_TOLERANCE for p, color in colors.items())
    if old_match and not new_match:
        return "stale-initial-cube", len(colors)
    if new_match and not old_match:
        return "fresh-resized-cube", len(colors)
    return "ambiguous-or-unmatched", len(colors)


def classify_log(initial, resized, observer):
    initial = {(x, y): initial[y * 192 + x] for x, y in POINTS}
    resized = {(x, y): resized[y * 184 + x] for x, y in POINTS}
    separations = [delta(initial[p], resized[p]) for p in POINTS]
    if max(separations) <= 2 * RGB_TOLERANCE:
        raise ValueError("reference colors cannot separate initial and resized frames")
    print(f"reference_point_RGB_deltas={sorted(separations)}")
    bursts, placement = parse_observer(observer)
    if not bursts:
        raise ValueError(f"{observer}: no phase-1 bursts")
    validate_coordinates(observer, bursts, placement)
    passed = True
    for attempt, burst in sorted(bursts.items()):
        label, valid = classify(burst, initial, resized)
        print(f"burst={attempt} classification={label} valid_owned={valid}/{len(POINTS)}")
        passed &= label == "fresh-resized-cube"
    return passed


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    staging = commands.add_parser("staging", help="compare full RGB readbacks and foreground masks")
    staging.add_argument("size", type=int, choices=(184, 192))
    staging.add_argument("reference", type=Path)
    staging.add_argument("actual", type=Path)
    desktop = commands.add_parser("desktop", help="require a visible resized cube in every observer burst")
    desktop.add_argument("initial", type=Path, help="192x192 staging reference")
    desktop.add_argument("resized", type=Path, help="184x184 staging reference")
    desktop.add_argument("observer", type=Path, help="round 14/15 format observer log")
    desktop.add_argument("--report-only", action="store_true",
                         help="report classifications without failing on non-fresh frames")
    args = parser.parse_args()
    try:
        if args.command == "staging":
            return compare(read_bmp(args.reference, args.size), read_bmp(args.actual, args.size))
        passed = classify_log(read_bmp(args.initial, 192), read_bmp(args.resized, 184), args.observer)
        return int(not passed and not args.report_only)
    except (OSError, ValueError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    raise SystemExit(main())
