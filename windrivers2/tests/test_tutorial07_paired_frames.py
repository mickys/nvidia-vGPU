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
        ("contradictory-desktop-save", lambda d: edit_log(
            d, r"^Enter Pair\.DesktopCapture$", "Enter Pair.DesktopCapture\nPair.DesktopCapture returned saved=0")),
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
    write_rgb(path, rgb)


def write_rgb(path, rgb):
    output = bytearray(path.read_bytes())
    output[54::4], output[55::4], output[56::4] = rgb[2::3], rgb[1::3], rgb[0::3]
    path.write_bytes(output)


def run_display2_controls(archive):
    # Exercise the native log contract with software pixels and fabricated mapping.
    with tempfile.TemporaryDirectory(prefix="paired-display2-") as tmp:
        directory = Path(tmp)
        for name in FILES:
            if name != "runtime.log":
                shutil.copyfile(archive / "capture-a" / name, directory / name)
        path = directory / "app.stdout"
        log = path.read_text()
        log = re.sub(r"^Owner PCI=.*$", lambda match: (
            "Owner PCI=10de:26b1 LUID=00000000:00006b20 "
            r"\\.\DISPLAY2" + " HMONITOR=2 rect=(1280,0)-(2080,600)"
        ), log, flags=re.MULTILINE)
        log = re.sub(r"^Adapter=.*$", "Adapter=fixture Vendor=10de Device=26b1 "
                     "Feature=a100 LUID=00000000:00006b20", log, flags=re.MULTILINE)
        log = re.sub(r"HMONITOR=[0-9a-f]+ client=33,", "HMONITOR=2 client=1313,", log)
        command = [sys.executable, "-B", str(TOOLS / "compare_tutorial07_paired_frames.py")]

        def run(label, flags, expected, marker):
            result = subprocess.run([*command, *flags], capture_output=True, text=True)
            if result.returncode != expected or marker not in result.stdout + result.stderr:
                raise RuntimeError(f"{label}: {result.stdout}{result.stderr}")
            verdict = "DISPLAY2 visible pixel verdict: PASS"
            if (verdict in result.stdout) != (expected == 0 and "--native-display2-visible" in flags):
                raise RuntimeError(f"{label}: unexpected verdict output")
            print(f"display2 fixture {label}: exit {expected}", flush=True)

        def check(label, records, expected, marker, mode="--native-display2"):
            path.write_text(records)
            run(label, [mode, str(directory)], expected, marker)

        def visible(label, records, expected, marker):
            check(f"visible {label}", records, expected, marker, "--native-display2-visible")

        check("mapped", log, 0, "resized client vs fresh stretch:")
        check("wrong-output", log.replace("DISPLAY2", "DISPLAY1"), 1, "Owner PCI=")
        check("wrong-adapter", log.replace("Feature=a100 LUID=00000000:00006b20",
                                           "Feature=a100 LUID=00000000:00006b21"),
              1, "render adapter or output monitor")
        check("wrong-monitor", log.replace("HMONITOR=2 client=", "HMONITOR=3 client="),
              1, "capture HMONITOR")
        check("bounds", log.replace("client=1313,", "client=1513,"), 1, "outside DISPLAY2")
        check("ownership", log.replace("owned=9/9", "owned=8/9"), 1, "Placement")
        visible("retained BMPs with synthetic mapping", log, 0, "visible pixel verdict: PASS")
        visible("origin outside output", log.replace("client=1313,", "client=1513,"),
                1, "outside DISPLAY2")
        shifted = log.index("Pair begin phase=1")
        visible("origin changed within output",
                log[:shifted] + log[shifted:].replace("client=1313,", "client=1314,"),
                1, "client origin changed across resize")
        visible("ownership", log.replace("owned=9/9", "owned=8/9"), 1, "Placement")
        run("visible extra capture", ["--native-display2-visible", str(directory), str(directory)],
            2, "requires one capture directory")
        run("conflicting modes", ["--native-display2", "--native-display2-visible", str(directory)],
            2, "not allowed with argument")

        stale(directory, "stretch")
        check("stale-reported", log, 0, "resized client vs stale stretch: changed_pixels=0/")
        visible("stale", log, 1, "resized client differs from fresh stretch")
        paint(directory / "after-client.bmp", None)
        check("black-reported", log, 0, "uniform=RGB (0, 0, 0)")
        visible("black", log, 1, "after-client: uniform RGB")
        stale(directory, "stretch")
        shutil.copyfile(directory / "before-source.bmp", directory / "after-source.bmp")
        check("static-source-reported", log, 0, "source clear mask change: 0/")
        visible("static", log, 1, "staged poses do not differ")

        # Both poses have spatial detail and differ visibly, but a nearly flat
        # field cannot distinguish a fresh stretch from a fresh crop by MAE.
        width, height = SOURCE_SIZE
        for phase, value in (("before", 32), ("after", 64)):
            row = bytes([value] * 3) * (width - 10) + bytes([value + 8] * 3) * 10
            rgb = row * height
            write_rgb(directory / f"{phase}-source.bmp", rgb)
            client = rgb if phase == "before" else stretch((width, height, rgb), *RESIZED_SIZE)
            write_rgb(directory / f"{phase}-client.bmp", client)
        check("ambiguous-reported", log, 0, "resized client vs fresh crop:")
        visible("ambiguous", log, 1, "insufficient MAE margin over fresh crop")
        (directory / "app.exit").write_text("3\n")
        check("occluded-status", log.replace("Present=0x00000000", "Present=0x087a0001"),
              1, "DXGI_STATUS_OCCLUDED")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    archive = parser.parse_args().archive
    run_cases(archive)
    run_display2_controls(archive)
