#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check desktop PNGs independently of Firefox readback and GPU attribution."""
import argparse
from datetime import datetime, timedelta
import hashlib
from io import BytesIO
import json
import math
from pathlib import Path
import re
import sys

from PIL import Image

BLUE = b"\x00\x00\xff"
YELLOW = b"\xff\xff\x00"
RED = b"\xff\x00\x00"
GREEN = b"\x00\xff\x00"
WHITE = b"\xff\xff\xff"
BLACK = b"\x00\x00\x00"


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def solid(image, box, color):
    return image.crop(box).getcolors(1) == [
        ((box[2] - box[0]) * (box[3] - box[1]), tuple(color))
    ]


def runs(row, color, minimum):
    pattern = re.compile(b"(?:" + re.escape(color) + b"){%d,}" % minimum)
    for offset in range(3):
        for match in pattern.finditer(row[offset:]):
            start, end = match.start() + offset, match.end() + offset
            if start % 3 == 0:
                yield start // 3, end // 3


def quad(image):
    """Locate an exact blue/yellow over red/green quadrant block."""
    width, height = image.size
    data = image.tobytes()
    candidates = set()
    for y in range(height - 1):
        row = data[y * width * 3:(y + 1) * width * 3]
        below = data[(y + 1) * width * 3:(y + 2) * width * 3]
        for left, mid in runs(row, BLUE, 16):
            if row[mid*3:(mid+16)*3] != YELLOW * 16 or below[left*3:mid*3] != RED * (mid-left):
                continue
            right = mid
            while right < width and row[right*3:(right+1)*3] == YELLOW:
                right += 1
            if abs((mid-left) - (right-mid)) > 1:
                continue
            top, bottom = y, y + 1
            upper = BLUE * (mid-left) + YELLOW * (right-mid)
            lower = RED * (mid-left) + GREEN * (right-mid)
            while top and data[(top-1)*width*3+left*3:(top-1)*width*3+right*3] == upper:
                top -= 1
            while bottom < height and data[bottom*width*3+left*3:bottom*width*3+right*3] == lower:
                bottom += 1
            if abs((y+1-top) - (bottom-y-1)) <= 1 and bottom-top >= 32:
                candidates.add((left, top, right, bottom))
    require(len(candidates) == 1, f"expected one solid four-color quad, found {len(candidates)}")
    return candidates.pop()


def legacy_marker(image, box):
    """Find the older probe's black-bounded white marker above or below its quad."""
    left, top, right, bottom = box
    expected_width = (right - left) * 24 / 320
    data = image.tobytes()
    stride = image.width * 3
    found = set()
    for y in range(max(1, 2 * top - bottom), min(image.height - 1, 2 * bottom - top)):
        if top <= y < bottom:
            continue
        row = data[y*stride:(y+1)*stride]
        for x0, x1 in runs(row, WHITE, max(1, math.floor(expected_width)-1)):
            if abs(x1-x0-expected_width) > 1 or not (0 < x0 < x1 < image.width):
                continue
            if not solid(image, (x0, y-1, x1, y), BLACK):
                continue
            if (image.getpixel((x0-1, y)) == tuple(BLACK)
                    and image.getpixel((x1, y)) == tuple(BLACK)):
                found.add((x0, y, x1))
    require(len(found) == 1, f"expected one black-bounded white marker, found {len(found)}")
    return found.pop()


def image_from(source):
    with Image.open(source) as png:
        require(png.format == "PNG", "expected a desktop PNG")
        return png.convert("RGB")


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def utc(value):
    stamp = datetime.fromisoformat(value.replace("Z", "+00:00"))
    require(stamp.utcoffset() == timedelta(0), "expected a UTC timestamp")
    return stamp


def bounds(value):
    left, top, right, bottom = value
    require(all(math.isfinite(x) for x in value) and left < right and top < bottom,
            "invalid rectangle")
    return value


def checkpoint(directory, label, run):
    path = directory / f"{label}.png"
    info = read_json(directory / f"{label}.screen.json")
    png = path.read_bytes()
    require(hashlib.sha256(png).hexdigest() == info["sha256"].lower(),
            "screenshot digest mismatch")
    payload = info["page"]
    require(type(payload["webgl"]) is int and payload["webgl"] == run["webgl"],
            "checkpoint WebGL version disagrees with requested version")
    require(payload["runId"] == run["runId"], "page belongs to a different launch")
    require(payload["status"] == {"frame1": "running", "complete": "passed"}[label],
            "unexpected page checkpoint")
    page = payload["presentation"]
    require(page["phase"] == label, "unexpected checkpoint phase")
    pre, post = info["before"], info["after"]
    for obs in (pre, post):
        require(obs["hwnd"] == obs["foregroundHwnd"] == run["hwnd"] and obs["titleMatches"] is True,
                "foreground HWND or checkpoint title changed")
        require(obs["ownerPid"] == run["ownerPid"]
                and utc(obs["ownerCreatedUtc"]) == utc(run["ownerCreatedUtc"]),
                "HWND owner PID or process lifetime changed")
        require(all(type(v) is int for v in obs["window"]), "invalid physical window bounds")
        screen = obs["screen"]
        require(all(type(screen[k]) is int for k in ("x", "y", "width", "height"))
                and screen["width"] > 0 and screen["height"] > 0, "invalid physical screen bounds")
        require(obs["screen"]["device"] == run["device"], "screen changed")
    for key in ("window", "canvas", "screen"):
        require(pre[key] == post[key], f"capture changed {key}")
    start, end = (utc(info[key]) for key in ("captureStartUtc", "captureEndUtc"))
    page_start = utc(payload["startUtc"])
    published, expires = (utc(page[key]) for key in ("publishedUtc", "expiresUtc"))
    require(utc(run["invokeUtc"]) <= page_start <= published <= utc(pre["utc"]) <= start
            <= end <= utc(post["utc"]) < expires, "capture outside its ordered checkpoint interval")
    require(expires - published <= timedelta(seconds=6 if label == "frame1" else 10),
            "checkpoint expiry exceeds its capture window")
    if label == "complete":
        require(page_start < utc(payload["endUtc"]) <= published, "invalid workload completion time")

    image = image_from(BytesIO(png))
    screen = pre["screen"]
    require(image.size == (screen["width"], screen["height"]), "screen bounds mismatch")
    window = bounds(pre["window"])
    canvas = bounds(pre["canvas"])
    css = bounds(page["canvas"])
    scale = page["devicePixelRatio"]
    require(math.isfinite(scale) and 0 < scale <= 8, "invalid device pixel ratio")
    require(abs((css[2]-css[0])*scale-(canvas[2]-canvas[0])) <= 1
            and abs((css[3]-css[1])*scale-(canvas[3]-canvas[1])) <= 1,
            "accessibility canvas dimensions disagree with viewport/DPI")
    require(window[0] <= canvas[0] < canvas[2] <= window[2]
            and window[1] <= canvas[1] < canvas[3] <= window[3],
            "accessibility canvas is outside the Firefox window")
    cx, cy, ex, ey = (canvas[0]-screen["x"], canvas[1]-screen["y"],
                      canvas[2]-screen["x"], canvas[3]-screen["y"])
    require(0 <= cx < ex <= image.width and 0 <= cy < ey <= image.height,
            "accessibility canvas is clipped by the capture screen")

    def project(x, y):
        return cx + (x-css[0])*scale, cy + (y-css[1])*scale

    css_w, css_h = css[2]-css[0], css[3]-css[1]

    def canvas_box(l, t, r, b):
        return (css[0]+l*css_w/640, css[1]+t*css_h/360,
                css[0]+r*css_w/640, css[1]+b*css_h/360)

    def same_css_box(observed, expected):
        return all(abs(a-b) <= 0.01 for a,b in zip(bounds(observed), expected))

    expected_quad = canvas_box(160, 90, 480, 270)
    require(same_css_box(page["quad"], expected_quad), "quad metadata disagrees with workload geometry")
    predicted_quad = (*project(*expected_quad[:2]), *project(*expected_quad[2:]))
    box = quad(image)
    require(all(abs(actual-expected) <= 1 for actual,expected in zip(box,predicted_quad)),
            "quad does not align with independent accessibility canvas bounds")

    # Derive the reserved marker coordinates from the launch ID independently
    # of the supplied marker metadata or detected image.
    last = label == "complete"
    offset = 8 if last else 0
    marker_x = 16 + (304 if last else 0) + int(run["runId"][offset:offset+8], 16) % 280
    marker_y = 60 if last else 40
    expected_marker = canvas_box(marker_x, marker_y, marker_x+24, marker_y+12)
    require(same_css_box(page["marker"], expected_marker),
            "marker metadata disagrees with run ID and checkpoint")
    points = []
    probes = [(240.5, 224.5, RED), (400.5, 224.5, GREEN),
              (240.5, 134.5, BLUE), (400.5, 134.5, YELLOW),
              (marker_x + 12.5, marker_y + 5.5, WHITE), (10.5, 309.5, BLACK)]
    require(len(page["samples"]) == len(probes), "expected six viewport samples")
    for (px, py, expected), reported in zip(probes, page["samples"]):
        vx = css[0] + px * css_w / 640
        vy = css[1] + py * css_h / 360
        require(len(reported) == 5 and abs(reported[0]-vx) <= 0.01
                and abs(reported[1]-vy) <= 0.01 and reported[2:] == list(expected),
                "sample metadata disagrees with workload geometry or color")
        x, y = (math.floor(v) for v in project(vx, vy))
        require(0 <= x < image.width and 0 <= y < image.height, "sample is off-screen")
        actual = image.getpixel((x, y))
        require(actual == tuple(expected), f"screen sample ({x}, {y}) RGB {actual}")
        points.append({"x": x+screen["x"], "y": y+screen["y"], "rgb": actual})

    x0, y0, x1, y1 = (*project(*expected_marker[:2]), *project(*expected_marker[2:]))
    # A fractional screen origin can shift a raster edge by one pixel.
    # Require a solid interior and a black border beyond that uncertainty.
    l, t, r, b = map(round, (x0, y0, x1, y1))
    require(3 <= l < r <= image.width-3 and 3 <= t < b <= image.height-3
            and r-l > 4 and b-t > 4, "marker is off-screen or too small")
    whites = [(x, y) for y in range(t-2, b+2) for x in range(l-2, r+2)
              if image.getpixel((x, y)) == tuple(WHITE)]
    require(whites, "marker is stale, obscured or misplaced")
    xs, ys = zip(*whites)
    marker = (min(xs), min(ys), max(xs)+1, max(ys)+1)
    ml, mt, mr, mb = marker
    require(all(abs(a-b) <= 1 for a,b in zip(marker, (l,t,r,b)))
            and solid(image, marker, WHITE)
            and solid(image, (ml-1, mt-1, mr+1, mt), BLACK)
            and solid(image, (ml-1, mb, mr+1, mb+1), BLACK)
            and solid(image, (ml-1, mt, ml, mb), BLACK)
            and solid(image, (mr, mt, mr+1, mb), BLACK),
            "marker is stale, obscured or misplaced")
    # Check the whole marker strip, including the other checkpoint's row
    # and the ordinary animation row. Only the observed rectangle may be white.
    left, top = math.ceil(cx)+1, math.ceil(cy)+1
    right, bottom = math.floor(ex)-1, math.floor(predicted_quad[1])-1
    require(left < ml < mr < right and top < mt < mb < bottom,
            "marker falls outside the verified strip")
    for region in ((left, top, right, mt), (left, mb, right, bottom),
                   (left, mt, ml, mb), (mr, mt, right, mb)):
        require(solid(image, region, BLACK), "superseded marker or occlusion in the marker strip")
    return dict(quad=box, marker=marker, samples=points, screen=screen, window=window,
                canvas=canvas, scale=scale, run=payload["startUtc"], hwnd=run["hwnd"],
                ownerPid=run["ownerPid"], ownerCreatedUtc=run["ownerCreatedUtc"],
                captureStartUtc=info["captureStartUtc"], captureEndUtc=info["captureEndUtc"],
                publishedUtc=page["publishedUtc"], expiresUtc=page["expiresUtc"],
                workloadEndUtc=payload.get("endUtc"))


def verify(directory):
    run = read_json(directory / "capture-run.json")
    require(type(run["webgl"]) is int and run["webgl"] in (1, 2), "invalid requested WebGL version")
    require(re.fullmatch(r"[a-f0-9]{32}", run["runId"]) is not None, "invalid launch ID")
    require(type(run["ownerPid"]) is int and run["ownerPid"] > 0
            and int(run["hwnd"]) > 0 and type(run["dpiAwareness"]) is int
            and run["dpiAwareness"] in (1, 2), "invalid owner or DPI metadata")
    require(utc(run["launchUtc"]) <= utc(run["ownerCreatedUtc"]) <= utc(run["invokeUtc"]),
            "owner lifetime does not belong to this launch")
    first, last = (checkpoint(directory, label, run) for label in ("frame1", "complete"))
    for key in ("screen", "window", "canvas", "scale", "run"):
        require(first[key] == last[key], f"capture pair changed {key}")
    require(utc(first["captureEndUtc"]) < utc(last["workloadEndUtc"]) <= utc(last["captureStartUtc"])
            and utc(first["expiresUtc"]) <= utc(last["publishedUtc"]), "capture pair is out of run order")
    return [first, last]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, nargs="?")
    parser.add_argument("--legacy", type=Path, nargs="+", metavar="PNG",
                        help="inspect old screenshots without runner capture metadata")
    args = parser.parse_args()
    try:
        if args.legacy and not args.directory:
            frames = []
            for path in args.legacy:
                image = image_from(path)
                box = quad(image)
                frames.append({"image": str(path), "quad": box, "markerTopRow": legacy_marker(image, box)})
            x = [frame["markerTopRow"][0]-frame["quad"][0] for frame in frames]
            require(len(set(x)) > 1, "marker did not move relative to quad")
            result = {"visible": "legacy-observed", "frames": frames}
        elif args.directory and not args.legacy:
            result = {"visible": "passed", "frames": verify(args.directory)}
        else:
            parser.error("specify a runner directory or --legacy screenshots")
    except (ValueError, OSError, LookupError, TypeError, OverflowError, AttributeError) as error:
        print(json.dumps({"visible": "failed", "reason": str(error)}, indent=2))
        return 1
    print(json.dumps(result, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
