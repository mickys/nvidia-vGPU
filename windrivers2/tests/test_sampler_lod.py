#!/usr/bin/env python3
"""Compile the production DDI sampler conversion with a minimal host shim."""

import argparse
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=ROOT / "src/um/osvgpu_umd_stub.c")
    args = parser.parse_args()

    source = args.source.read_text()
    start = source.index("static BOOL osvgpu_sampler_packet(")
    end = source.index("\n}\n", start) + len("\n}\n")
    with tempfile.TemporaryDirectory() as directory:
        build = Path(directory)
        (build / "sampler_packet.inc").write_text(source[start:end])
        binary = build / "test_sampler_lod"
        subprocess.run([
            *shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-O2",
            "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "include"),
            "-I", str(build), str(ROOT / "tests/test_sampler_lod.c"),
            "-o", str(binary), "-lm",
        ], check=True)
        return subprocess.run([str(binary)], check=False).returncode


if __name__ == "__main__":
    raise SystemExit(main())
