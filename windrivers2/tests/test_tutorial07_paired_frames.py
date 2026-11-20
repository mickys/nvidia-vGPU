#!/usr/bin/env python3
"""Exercise archive-derived controls without modifying the source captures."""
import argparse
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile


TOOLS = Path(__file__).resolve().parents[1] / "tools"
sys.path.insert(0, str(TOOLS))
from compare_tutorial07_paired_frames import RESIZED_SIZE, SOURCE_SIZE, crop, load, stretch


FILES = ("before-source.bmp", "before-client.bmp", "after-source.bmp",
         "after-client.bmp", "app.stdout", "app.exit", "runtime.log")


def edit_log(directory, old, new):
    path = directory / "app.stdout"
    text = path.read_text()
    start = text.index("Pair begin phase=1")
    prefix, phase = text[:start], text[start:]
    phase, count = re.subn(old, new, phase, count=1, flags=re.MULTILINE)
    if count != 1:
        raise ValueError(f"control did not match: {old}")
    path.write_text(prefix + phase)


def paint(path, region):
    data = bytearray(path.read_bytes())
    width, height = struct.unpack_from("<ii", data, 18)
    x, y, w, h = region or (0, 0, width, -height)
    for row in range(y, y + h):
        start = 54 + (row * width + x) * 4
        data[start:start + w * 4] = bytes(w * 4)
    path.write_bytes(data)


def blank_initial_pair(directory):
    for name in FILES[:2]:
        paint(directory / name, None)


def truncate_client(path):
    path.write_bytes(path.read_bytes()[:-4])


def run_cases(archive):
    cases = [
        ("stale-stretched", lambda d: stale(d, "stretch")),
        ("stale-same-origin", lambda d: stale(d, "crop")),
        ("wrong-phase-source", lambda d: shutil.copyfile(
            d / "before-source.bmp", d / "after-source.bmp")),
        ("blank-client", lambda d: paint(d / "after-client.bmp", None)),
        ("blank-initial-pair", blank_initial_pair),
        ("missing-client", lambda d: (d / "after-client.bmp").unlink()),
        ("truncated-client", lambda d: truncate_client(d / "after-client.bmp")),
        ("missing-stage-write", lambda d: edit_log(d, r"^Staging\.Write.*\n", "")),
        ("occluded-between-hit-points",
         lambda d: paint(d / "after-client.bmp", (210, 190, 16, 16))),
        ("failed-post-ownership", lambda d: edit_log(
            d, r"(Enter Pair.DesktopCapture\nPlacement .*owned=)9/9", r"\g<1>8/9")),
        ("wrong-post-owner", lambda d: edit_log(
            d, r"(Enter Pair.DesktopCapture\nPlacement .*HWND=)[0-9a-f]+", r"\g<1>0000000000000001")),
        ("shifted-origin", lambda d: edit_log(d, r"client=33,59", "client=34,59")),
        ("wrong-phase-begin-hwnd", lambda d: edit_log(
            d, r"(Pair begin phase=1 HWND=)[0-9a-f]+", r"\g<1>0000000000000001")),
        ("wrong-staging-phase", lambda d: edit_log(d, "Staging phase=1", "Staging phase=0")),
        ("unbracketed-capture", lambda d: edit_log(
            d, r"(Placement [^\n]+\n)(Enter Pair.DesktopCapture\n)", r"\2\1")),
    ]

    def check(label, expected, *directories):
        command = [sys.executable, "-B", "-O", str(TOOLS / "compare_tutorial07_paired_frames.py")]
        result = subprocess.run([*command, *map(str, directories)], capture_output=True, text=True)
        if result.returncode != expected or (expected == 1 and
                                             not result.stderr.startswith(f"{directories[-1]}:")):
            raise RuntimeError(f"{label}: unexpected exit {result.returncode}\n"
                               f"{result.stdout}{result.stderr}")
        print(f"{label}: {'ACCEPT' if expected == 0 else 'REJECT'}", flush=True)

    check("intact-replicates", 0, archive / "capture-a", archive / "capture-b")
    for label, mutate in cases:
        with tempfile.TemporaryDirectory(prefix="paired-control-") as tmp:
            directory = Path(tmp)
            for name in FILES:
                shutil.copyfile(archive / "capture-a" / name, directory / name)
            mutate(directory)
            check(label, 1, directory)

    with tempfile.TemporaryDirectory(prefix="paired-replicate-") as tmp:
        directory = Path(tmp)
        shutil.copytree(archive / "capture-b", directory, dirs_exist_ok=True)
        path = directory / "before-client.bmp"
        data = bytearray(path.read_bytes())
        data[54] ^= 1  # Within single-capture tolerance, but the replicate must be exact.
        path.write_bytes(data)
        check("one-code-single-capture", 0, directory)
        check("one-code-replicate-difference", 1, archive / "capture-a", directory)


def stale(directory, transform):
    path = directory / "after-client.bmp"
    source = "before-source.bmp" if transform == "stretch" else "before-client.bmp"
    image = load(directory / source, *SOURCE_SIZE)
    width, height = RESIZED_SIZE
    rgb = {"crop": crop, "stretch": stretch}[transform](image, width, height)
    output = bytearray(path.read_bytes())
    output[54::4], output[55::4], output[56::4] = rgb[2::3], rgb[1::3], rgb[0::3]
    path.write_bytes(output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    run_cases(parser.parse_args().archive)
