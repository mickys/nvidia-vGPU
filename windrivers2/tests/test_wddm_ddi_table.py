#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check which functions DriverEntry puts in the Render and Present slots, with
OSVGPU_INTERNAL_SHARED_MAP_TRACE off and on (cards #96 and #201).

Both cards wrap Render. The chain must be one assignment per slot:
  DxgkDdiRender  = osvgpu_wddm_render_tracked (#201 DMA numbering), whose
                   tracked call (between track_dma_begin and track_dma) is
                   osvgpu_wddm_render_traced (#96 counters) when the switch is
                   1 and osvgpu_wddm_render_clear when it is 0;
  DxgkDdiPresent = osvgpu_wddm_present_tracked, which calls osvgpu_wddm_present.
The functions are cut out of wddm.c (and the trace include), reduced to their
preprocessor lines and the lines that name a Render or Present function, and
run through "$CC -E" with each switch value, so #if blocks resolve as the
compiler resolves them. Any other macro is undefined there and counts as 0."""
import os
import re
import shlex
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
KMD = ROOT / "src/kmd"
SOURCES = {
    "wddm.c": (KMD / "wddm.c").read_text(),
    "osvgpu_wddm_shared_trace.inc": (KMD / "osvgpu_wddm_shared_trace.inc").read_text(),
}

FUNCTIONS = (
    ("wddm.c", "DriverEntry", r"^NTSTATUS NTAPI DriverEntry\("),
    ("wddm.c", "render_tracked", r"^static NTSTATUS APIENTRY osvgpu_wddm_render_tracked\("),
    ("wddm.c", "present_tracked", r"^static NTSTATUS APIENTRY osvgpu_wddm_present_tracked\("),
    ("osvgpu_wddm_shared_trace.inc", "render_traced",
     r"^static NTSTATUS APIENTRY osvgpu_wddm_render_traced\("),
)
NAMES = r"osvgpu_wddm_(?:render_tracked|render_traced|render_clear|present_tracked|present)\b"
KEEP = re.compile(r"^\s*#\s*(?:if|ifdef|ifndef|elif|else|endif)\b|DxgkDdiRender\b|"
                  r"DxgkDdiPresent\b|osvgpu_wddm_track_dma(?:_begin)?\b|" + NAMES)


def function_body(source, pattern):
    text = SOURCES[source]
    match = re.search(pattern, text, re.M)
    if match is None:
        raise SystemExit(f"FAIL: {pattern} not found in {source}")
    end = re.search(r"^\}", text[match.start():], re.M)
    return text[match.start():match.start() + end.end()]


def reduced(body):
    lines = []
    for line in body.splitlines()[1:]:   # drop the signature line
        if KEEP.search(line):
            lines.append(line)
    return "\n".join(lines) + "\n"


def preprocess(text, value):
    cc = shlex.split(os.environ.get("CC", "cc"))
    result = subprocess.run(cc + ["-E", "-P", "-x", "c",
                                  f"-DOSVGPU_INTERNAL_SHARED_MAP_TRACE={value}", "-"],
                            input=text, capture_output=True, text=True, check=True)
    return result.stdout


def calls(text, exclude):
    return [name for name in re.findall(NAMES, text) if name != exclude]


failures = 0


def check(condition, message):
    global failures
    if condition:
        print(f"PASS {message}")
    else:
        failures += 1
        print(f"FAIL {message}")


bodies = {key: reduced(function_body(source, pattern))
          for source, key, pattern in FUNCTIONS}

for value in (0, 1):
    out = {key: preprocess(text, value) for key, text in bodies.items()}
    entry = out["DriverEntry"]
    render = re.findall(r"DxgkDdiRender\s*=\s*(\w+)", entry)
    present = re.findall(r"DxgkDdiPresent\s*=\s*(\w+)", entry)
    check(render == ["osvgpu_wddm_render_tracked"],
          f"trace={value}: one DxgkDdiRender assignment, osvgpu_wddm_render_tracked ({render})")
    check(present == ["osvgpu_wddm_present_tracked"],
          f"trace={value}: one DxgkDdiPresent assignment, osvgpu_wddm_present_tracked ({present})")

    # The tracked call is the one between track_dma_begin and track_dma; the
    # early return for a NULL adapter or args may call render_clear directly
    # (render_traced counts nothing then either).
    tracked = re.search(r"osvgpu_wddm_track_dma_begin\b(.*?)osvgpu_wddm_track_dma\(",
                        out["render_tracked"], re.S)
    inner = calls(tracked[1], "") if tracked else []
    want = "osvgpu_wddm_render_traced" if value else "osvgpu_wddm_render_clear"
    check(inner == [want],
          f"trace={value}: render_tracked's tracked call is {want} ({inner})")

    present_inner = set(calls(out["present_tracked"], "osvgpu_wddm_present_tracked"))
    check(present_inner == {"osvgpu_wddm_present"},
          f"trace={value}: present_tracked calls osvgpu_wddm_present ({sorted(present_inner)})")

    traced_inner = set(calls(out["render_traced"], "osvgpu_wddm_render_traced"))
    check(traced_inner == {"osvgpu_wddm_render_clear"},
          f"trace={value}: render_traced calls osvgpu_wddm_render_clear ({sorted(traced_inner)})")

if failures:
    print(f"DDI table: {failures} check(s) failed")
    sys.exit(1)
print("DDI table: Render and Present chains PASS with OSVGPU_INTERNAL_SHARED_MAP_TRACE 0 and 1")
