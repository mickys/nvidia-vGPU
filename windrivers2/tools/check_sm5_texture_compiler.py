#!/usr/bin/env python3
"""Compile the same HLSL with FXC for SM4 and SM5 and compare the native images."""
import argparse
from pathlib import Path
import struct
import subprocess


def mutate_sample(blob, replacements):
    """Change one token in FXC's SHEX payload before the ABI probe unwraps it."""
    data = bytearray(blob)
    count, = struct.unpack_from("<I", data, 28)
    for offset, in struct.iter_unpack("<I", data[32:32 + count * 4]):
        if data[offset:offset + 4] != b"SHEX":
            continue
        size, = struct.unpack_from("<I", data, offset + 4)
        start = offset + 8
        words = struct.unpack_from(f"<{size // 4}I", data, start)
        index = 2
        while index < len(words):
            token = words[index]
            length = (token >> 24) & 0x7f
            if token & 0x7ff == 0x45:
                assert length == 11 and token >> 31
                for relative, bits in replacements.items():
                    struct.pack_into("<I", data, start + 4 * (index + relative),
                                     words[index + relative] ^ bits)
                return data
            assert length
            index += length
    raise ValueError("FXC output did not contain an extended sample instruction")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("wine", "fxc", "probe", "dll", "out"):
        parser.add_argument(name, type=Path)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(exist_ok=False)
    source = Path(__file__).resolve().parents[1] / "tests/shaders/textured-draw.hlsl"

    def win(path):
        return "Z:" + str(path.resolve()).replace("/", "\\")

    def run(exe, *argv):
        subprocess.run([args.wine.resolve(), exe.resolve(), *argv], cwd=out, check=True)

    def probe(name, option):
        run(args.probe, win(args.dll), win(out / f"{name}.dxbc"),
            win(out / f"{name}.code"), win(out / f"{name}.sph"), option)

    for profile in ("ps_4_0", "ps_5_0"):
        run(args.fxc, "/nologo", "/T", profile, "/E", "ps_main",
            "/Fo", win(out / f"{profile}.dxbc"), win(source))
        probe(profile, "--texture-t3-s5")

    for suffix in ("code", "sph"):
        reference = (out / f"ps_4_0.{suffix}").read_bytes()
        if not reference or reference != (out / f"ps_5_0.{suffix}").read_bytes():
            raise RuntimeError(f"SM4 and SM5 native {suffix} differ")

    blob = (out / "ps_5_0.dxbc").read_bytes()
    for name, tokens in (
        ("sample-control", {0: 1 << 13}),
        ("sample-dimension", {1: 1 << 6}),
        ("sample-sampler-index", {9: 1 << 22}),  # Relative sampler index.
    ):
        (out / f"{name}.dxbc").write_bytes(mutate_sample(blob, tokens))
        probe(name, "--expect-bound-texture-unsupported")
        if any((out / f"{name}.{suffix}").exists() for suffix in ("code", "sph")):
            raise RuntimeError(f"Native output produced for {name}")

    probe("ps_5_0", "--expect-unsupported")
    print("PASS: SM4/SM5 SM89 instructions, pixel header and t3/s5 bindings match; "
          "unsupported controls, operands and unbound requests reject")


if __name__ == "__main__":
    main()
