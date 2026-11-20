#!/usr/bin/env python3
"""Verify offline Tutorial07 WineD3D/llvmpipe paired captures in round47 format."""

import argparse
import hashlib
from pathlib import Path
import re
import sys

from tutorial07_bmp import read_bgra


SOURCE_SIZE = (734, 501)
RESIZED_SIZE = (634, 451)
SOFTWARE_RGB_TOLERANCE = 1
IMAGE_SIZES = {
    "before-source": SOURCE_SIZE,
    "before-client": SOURCE_SIZE,
    "after-source": SOURCE_SIZE,
    "after-client": RESIZED_SIZE,
}


def load(path, width, height):
    pixels = read_bgra(path, width, height)
    rgb = bytearray(width * height * 3)
    rgb[0::3], rgb[1::3], rgb[2::3] = pixels[2::4], pixels[1::4], pixels[0::4]
    print(f"{path.name}: {width}x{height} RGB SHA256={hashlib.sha256(rgb).hexdigest()}")
    return width, height, rgb


def crop(source, width, height):
    source_width, _, pixels = source
    return b"".join(pixels[y * source_width * 3:(y * source_width + width) * 3]
                    for y in range(height))


def weights(source, target):
    for point in range(target):
        position = min(source - 1, max(0, (point + 0.5) * source / target - 0.5))
        base = int(position)
        yield base, min(base + 1, source - 1), position - base


def stretch(source, width, height):
    source_width, source_height, pixels = source
    columns = [(3 * x0, 3 * x1, fraction) for x0, x1, fraction in weights(source_width, width)]
    result = bytearray()
    for y0, y1, dy in weights(source_height, height):
        upper = y0 * source_width * 3
        lower = y1 * source_width * 3
        for x0, x1, dx in columns:
            for channel in range(3):
                a = pixels[upper + x0 + channel] * (1 - dx) + pixels[upper + x1 + channel] * dx
                b = pixels[lower + x0 + channel] * (1 - dx) + pixels[lower + x1 + channel] * dx
                result.append(int(a * (1 - dy) + b * dy + 0.5))
    return result


def compare(label, actual, prediction):
    if len(actual) != len(prediction):
        raise ValueError(f"{label}: RGB payload lengths differ")
    error = [abs(a - b) for a, b in zip(actual, prediction)]
    changed = sum(any(error[i:i + 3]) for i in range(0, len(error), 3))
    maximum = max(error)
    mae = sum(error) / len(error)
    outside_tolerance = sum(value > SOFTWARE_RGB_TOLERANCE for value in error)
    print(f"{label}: changed_pixels={changed}/{len(error) // 3} "
          f"channels_gt1={outside_tolerance}/{len(error)} MAE={mae:.6f} max={maximum}")
    return maximum, mae


def records(lines, prefix, pattern, count=1):
    matches = [(index, re.fullmatch(pattern, line)) for index, line in enumerate(lines)
               if line.startswith(prefix)]
    if len(matches) != count or any(match is None for _, match in matches):
        raise ValueError(f"expected {count} valid {prefix.strip()} record(s)")
    return matches


def verify_pair(lines, phase, hwnd, width, height):
    get_buffer, = records(lines, "Staging.GetBuffer=", r"Staging\.GetBuffer=0x00000000")
    staging, = records(lines, "Staging phase=", rf"Staging phase={phase} identity=([0-9a-fA-F]+) "
                       rf"size={SOURCE_SIZE[0]}x{SOURCE_SIZE[1]} format=28 samples=1")
    write, = records(lines, "Staging.Write", r"Staging\.Write ok=1 elapsedMs=\d+")
    present, = records(lines, "Present=", "Present=0x00000000")
    flush, = records(lines, "Pair.DwmFlush=", r"Pair\.DwmFlush=0x00000000")
    before, after = records(
        lines, "Placement ", rf"Placement pass=1 HWND={hwnd} HMONITOR=(\S+) "
        rf"client=(-?\d+,-?\d+) {width}x{height} .*inside=1 visible=1 foreground=[01] owned=9/9",
        count=2,
    )
    capture, = records(lines, "Enter Pair.DesktopCapture", r"Enter Pair\.DesktopCapture")
    offsets = [record[0] for record in (get_buffer, staging, write, present, flush, before, capture, after)]
    if offsets != sorted(offsets):
        raise ValueError("capture markers are out of order")
    if before[1].groups() != after[1].groups():
        raise ValueError("capture monitor or client origin changed across BitBlt")
    identity = staging[1][1]
    monitor, origin = before[1].groups()
    print(f"phase={phase} HWND={hwnd} buffer_identity={identity} HMONITOR={monitor} "
          f"client_origin={origin} client={width}x{height} ownership=9/9 before and after BitBlt")
    return identity, monitor, origin


def verify_log(directory):
    if (directory / "app.exit").read_text().strip() != "0":
        raise ValueError("application did not exit successfully")
    runtime = (directory / "runtime.log").read_text()
    if 'GL_RENDERER: "llvmpipe' not in runtime or re.search(r"resize_?buffers", runtime, re.IGNORECASE):
        raise ValueError("expected llvmpipe renderer and no runtime ResizeBuffers record")

    lines = (directory / "app.stdout").read_text().splitlines()
    begins = records(lines, "Pair begin ", r"Pair begin phase=([01]) HWND=([0-9a-fA-F]+) elapsed_tick_ms=\d+", 2)
    ends = records(lines, "Pair complete ", r"Pair complete phase=([01]) HWND=([0-9a-fA-F]+)", 2)
    resize, = records(lines, "WindowResize=", rf"WindowResize=1 Client={RESIZED_SIZE[0]}x{RESIZED_SIZE[1]} Frame=\d+")
    final, = records(lines, "FinalDeviceRemovedReason=", "FinalDeviceRemovedReason=0x00000000")
    if not begins[0][0] < ends[0][0] < resize[0] < begins[1][0] < ends[1][0] < final[0]:
        raise ValueError("expected two complete pairs bracketing one HWND client resize")

    placements = []
    hwnd = begins[0][1][2]
    for phase, ((start, begin), (end, complete), size) in enumerate(zip(
        begins, ends, (SOURCE_SIZE, RESIZED_SIZE)
    )):
        if begin.groups() != (str(phase), hwnd) or complete.groups() != (str(phase), hwnd):
            raise ValueError(f"phase {phase}: inconsistent pair phase or HWND")
        try:
            placements.append(verify_pair(lines[start + 1:end], phase, hwnd, *size))
        except ValueError as error:
            raise ValueError(f"phase {phase}: {error}") from error
    if placements[0] != placements[1]:
        raise ValueError("staging identity, monitor or client origin changed across resize")


def analyze(directory):
    print(directory)
    verify_log(directory)
    images = {name: load(directory / f"{name}.bmp", *size) for name, size in IMAGE_SIZES.items()}
    before_source = images["before-source"]
    before_client = images["before-client"]
    after_source = images["after-source"]
    after_client = images["after-client"]
    for name in ("before-source", "after-source"):
        _, _, rgb = images[name]
        if rgb == rgb[:3] * (len(rgb) // 3):
            raise ValueError(f"{name}: uniform staged source")
    if compare("initial client vs initial source", before_client[2], before_source[2])[0] > SOFTWARE_RGB_TOLERANCE:
        raise ValueError("initial client differs from staged source beyond software tolerance")
    if compare("source pose change", after_source[2], before_source[2])[0] <= SOFTWARE_RGB_TOLERANCE:
        raise ValueError("staged poses do not differ beyond software tolerance")

    width, height, actual = after_client
    candidates = {
        "fresh stretch": stretch(after_source, width, height),
        "fresh crop": crop(after_source, width, height),
        "stale stretch": stretch(before_source, width, height),
        "stale unchanged": crop(before_client, width, height),
    }
    scores = {name: compare(f"resized client vs {name}", actual, prediction)
              for name, prediction in candidates.items()}
    compare("fresh vs stale stretched predictions", candidates["fresh stretch"], candidates["stale stretch"])
    if scores["fresh stretch"][0] > SOFTWARE_RGB_TOLERANCE:
        raise ValueError("resized client differs from fresh stretch beyond software tolerance")
    if any(mae <= SOFTWARE_RGB_TOLERANCE for name, (_, mae) in scores.items() if name != "fresh stretch"):
        raise ValueError("an alternative prediction is within the software mean-error threshold")
    return {name: image[2] for name, image in images.items()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("captures", nargs="+", type=Path, metavar="CAPTURE_DIR")
    args = parser.parse_args()
    reference = None
    for directory in args.captures:
        try:
            images = analyze(directory)
            if reference is None:
                reference = images
            else:
                for name, rgb in images.items():
                    if rgb != reference[name]:
                        raise ValueError(f"{name}.bmp: RGB differs from {args.captures[0]}")
        except (OSError, ValueError) as error:
            print(f"{directory}: {error}", file=sys.stderr)
            return 1
    if len(args.captures) > 1:
        print(f"All four RGB captures are byte-identical across {len(args.captures)} runs.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
