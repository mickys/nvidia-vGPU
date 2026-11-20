#!/usr/bin/env python3
"""Verify Tutorial07 software pairs or measure native NVIDIA DISPLAY2 pairs."""

import argparse
from collections import Counter
import hashlib
from pathlib import Path
import re
import sys

from tutorial07_bmp import read_bgra


SOURCE_SIZE = (734, 501)
RESIZED_SIZE = (634, 451)
SOFTWARE_RGB_TOLERANCE = 1
# Conservative acceptance thresholds calibrated on the retained software pairs.
VISIBLE_RGB_TOLERANCE = 1
VISIBLE_ALTERNATIVE_MARGIN = 1.0
IMAGE_SIZES = {
    "before-source": SOURCE_SIZE,
    "before-client": SOURCE_SIZE,
    "after-source": SOURCE_SIZE,
    "after-client": RESIZED_SIZE,
}
MIDNIGHT_BLUE = bytes((25, 25, 112))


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


def display2_mapping(lines):
    owner, = records(
        lines, "Owner PCI=", r"Owner PCI=10de:26b1 LUID=([0-9a-fA-F]{8}:[0-9a-fA-F]{8}) "
        + re.escape(r"\\.\DISPLAY2") + r" HMONITOR=([0-9a-fA-F]+) "
        r"rect=\((-?\d+),(-?\d+)\)-\((-?\d+),(-?\d+)\)",
    )
    adapter, = records(
        lines, "Adapter=", r"Adapter=.+ Vendor=10de Device=26b1 Feature=([0-9a-fA-F]+) "
        r"LUID=([0-9a-fA-F]{8}:[0-9a-fA-F]{8})",
    )
    luid, monitor, *rect = owner[1].groups()
    feature, render_luid = adapter[1].groups()
    if owner[0] >= adapter[0] or luid.lower() != render_luid.lower() or not int(monitor, 16):
        raise ValueError("render adapter or output monitor does not match DISPLAY2")
    print(f"DISPLAY2 LUID={luid} HMONITOR={monitor} feature={feature} rect={','.join(rect)}")
    return int(monitor, 16), tuple(map(int, rect))


def verify_pair(lines, phase, hwnd, width, height, capture_results):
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
    if capture_results:
        saved, = records(lines, "Pair.DesktopCapture returned", r"Pair\.DesktopCapture returned saved=1")
        if not capture[0] < saved[0] < after[0]:
            raise ValueError("desktop save result outside capture interval")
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


def verify_log(directory, native_display2=False):
    lines = (directory / "app.stdout").read_text().splitlines()
    if (directory / "app.exit").read_text().strip() != "0":
        occluded = sum(line.lower() == "present=0x087a0001" for line in lines)
        detail = f" ({occluded} DXGI_STATUS_OCCLUDED Present records)" if occluded else ""
        raise ValueError(f"application did not exit successfully{detail}")
    if native_display2:
        output_monitor, (left, top, right, bottom) = display2_mapping(lines)
    else:
        runtime = (directory / "runtime.log").read_text()
        if 'GL_RENDERER: "llvmpipe' not in runtime or re.search(r"resize_?buffers", runtime, re.IGNORECASE):
            raise ValueError("expected llvmpipe renderer and no runtime ResizeBuffers record")

    begins = records(lines, "Pair begin ", r"Pair begin phase=([01]) HWND=([0-9a-fA-F]+) elapsed_tick_ms=\d+", 2)
    ends = records(lines, "Pair complete ", r"Pair complete phase=([01]) HWND=([0-9a-fA-F]+)", 2)
    resize, = records(lines, "WindowResize=", rf"WindowResize=1 Client={RESIZED_SIZE[0]}x{RESIZED_SIZE[1]} Frame=\d+")
    final, = records(lines, "FinalDeviceRemovedReason=", "FinalDeviceRemovedReason=0x00000000")
    if not begins[0][0] < ends[0][0] < resize[0] < begins[1][0] < ends[1][0] < final[0]:
        raise ValueError("expected two complete pairs bracketing one HWND client resize")

    # Early collector versions did not emit a desktop save result.
    capture_results = any(line.startswith("Pair.DesktopCapture returned") or
                          line == "Enter Pair.PostCapturePlacement" for line in lines)
    if capture_results:
        records(lines, "Pair.DesktopCapture returned", r"Pair\.DesktopCapture returned saved=1", 2)
    placements = []
    hwnd = begins[0][1][2]
    for phase, ((start, begin), (end, complete), size) in enumerate(zip(
        begins, ends, (SOURCE_SIZE, RESIZED_SIZE)
    )):
        if begin.groups() != (str(phase), hwnd) or complete.groups() != (str(phase), hwnd):
            raise ValueError(f"phase {phase}: inconsistent pair phase or HWND")
        try:
            placement = verify_pair(lines[start + 1:end], phase, hwnd, *size, capture_results)
            if native_display2:
                _, monitor, origin = placement
                x, y = map(int, origin.split(","))
                width, height = size
                if not re.fullmatch(r"[0-9a-fA-F]+", monitor) or int(monitor, 16) != output_monitor:
                    raise ValueError("capture HMONITOR does not match DISPLAY2")
                if not (left <= x < x + width <= right and top <= y < y + height <= bottom):
                    raise ValueError("capture client lies outside DISPLAY2")
            placements.append(placement)
        except ValueError as error:
            raise ValueError(f"phase {phase}: {error}") from error
    if placements[0] != placements[1]:
        raise ValueError("staging identity, monitor or client origin changed across resize")


def describe_pixels(label, rgb):
    pixels = len(rgb) // 3
    colors = Counter(zip(rgb[0::3], rgb[1::3], rgb[2::3]))
    clear = colors[tuple(MIDNIGHT_BLUE)]
    uniform = len(colors) == 1
    print(f"{label}: MidnightBlue={clear}/{pixels} nonclear={pixels - clear} "
          f"distinct_rgb={len(colors)} uniform={'RGB ' + str(tuple(rgb[:3])) if uniform else 'no'}")


def verify_visible_pixels(images, initial, motion, scores):
    print(f"DISPLAY2 visible pixel thresholds: max RGB error <= {VISIBLE_RGB_TOLERANCE}, "
          f"alternative MAE margin > {VISIBLE_ALTERNATIVE_MARGIN:g} RGB code")
    for name, (_, _, rgb) in images.items():
        if rgb == rgb[:3] * (len(rgb) // 3):
            raise ValueError(f"{name}: uniform RGB; visible content not established")
    if motion[0] <= VISIBLE_RGB_TOLERANCE:
        raise ValueError("staged poses do not differ beyond the visible RGB tolerance")
    if initial[0] > VISIBLE_RGB_TOLERANCE:
        raise ValueError("initial client differs from staged source beyond the visible RGB tolerance")
    fresh_max, fresh_mae = scores["fresh stretch"]
    if fresh_max > VISIBLE_RGB_TOLERANCE:
        raise ValueError("resized client differs from fresh stretch beyond the visible RGB tolerance")
    close = [name for name, (_, mae) in scores.items()
             if name != "fresh stretch" and mae - fresh_mae <= VISIBLE_ALTERNATIVE_MARGIN]
    if close:
        raise ValueError(f"ambiguous resized pixels: insufficient MAE margin over {', '.join(close)}")
    print("DISPLAY2 visible pixel verdict: PASS (changing content matches initial source and fresh stretch)")


def analyze(directory, native_display2=False, visible=False):
    print(directory)
    verify_log(directory, native_display2)
    images = {name: load(directory / f"{name}.bmp", *size) for name, size in IMAGE_SIZES.items()}
    before_source = images["before-source"]
    before_client = images["before-client"]
    after_source = images["after-source"]
    after_client = images["after-client"]
    if native_display2:
        for name, (_, _, rgb) in images.items():
            describe_pixels(name, rgb)
    else:
        for name in ("before-source", "after-source"):
            _, _, rgb = images[name]
            if rgb == rgb[:3] * (len(rgb) // 3):
                raise ValueError(f"{name}: uniform staged source")
    initial = compare("initial client vs initial source", before_client[2], before_source[2])
    if not native_display2 and initial[0] > SOFTWARE_RGB_TOLERANCE:
        raise ValueError("initial client differs from staged source beyond software tolerance")
    motion = compare("source pose change", after_source[2], before_source[2])
    if native_display2:
        before_rgb, after_rgb = before_source[2], after_source[2]
        changed_mask = sum(
            (before_rgb[i:i + 3] == MIDNIGHT_BLUE) != (after_rgb[i:i + 3] == MIDNIGHT_BLUE)
            for i in range(0, len(before_rgb), 3)
        )
        print(f"source clear mask change: {changed_mask}/{len(before_rgb) // 3} pixels")
    if not native_display2 and motion[0] <= SOFTWARE_RGB_TOLERANCE:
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
    if not native_display2 and scores["fresh stretch"][0] > SOFTWARE_RGB_TOLERANCE:
        raise ValueError("resized client differs from fresh stretch beyond software tolerance")
    if not native_display2 and any(
        mae <= SOFTWARE_RGB_TOLERANCE for name, (_, mae) in scores.items() if name != "fresh stretch"
    ):
        raise ValueError("an alternative prediction is within the software mean-error threshold")
    if visible:
        verify_visible_pixels(images, initial, motion, scores)
    return {name: image[2] for name, image in images.items()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--native-display2", action="store_true",
                      help="measure one DISPLAY2 capture without applying an RGB verdict")
    mode.add_argument("--native-display2-visible", action="store_true",
                      help="require changing DISPLAY2 pixels matching the initial source and fresh stretch "
                      "(max RGB error 1, alternative MAE margin greater than 1)")
    parser.add_argument("captures", nargs="+", type=Path, metavar="CAPTURE_DIR")
    args = parser.parse_args()
    visible = args.native_display2_visible
    native_display2 = args.native_display2 or visible
    if native_display2 and len(args.captures) != 1:
        flag = "--native-display2-visible" if visible else "--native-display2"
        parser.error(f"{flag} requires one capture directory")
    reference = None
    for directory in args.captures:
        try:
            images = analyze(directory, native_display2, visible)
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
