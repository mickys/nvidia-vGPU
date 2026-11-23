#!/usr/bin/env python3
"""Replay FXC Texture2D fixtures through the compiler ABI and check SM89 code."""
import argparse
from pathlib import Path
import struct
import subprocess


def mutate_sample(blob, opcode, expected_length, replacements):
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
            if token & 0x7ff == opcode:
                assert length == expected_length and token >> 31
                for relative, bits in replacements.items():
                    struct.pack_into("<I", data, start + 4 * (index + relative),
                                     words[index + relative] ^ bits)
                return data
            assert length
            index += length
    raise ValueError("FXC output did not contain an extended sample instruction")


def check_explicit_lod(path, constant=False, zero=False):
    # NAK sm70_encode.rs encodes SM89 bindless TEX at opcode 0x361,
    # with .B at bit 59, 2D at bits 61:63 and LOD at bits 87:89.
    code = path.read_bytes()
    instructions = list(struct.iter_unpack("<4I", code))
    tex = [(b, c) for a, b, c, _ in instructions if a & 0xfff == 0x361]
    # NAK can encode a known zero with the dedicated LOD-zero mode.
    modes = (1, 3) if zero else (3,)
    if len(tex) != 1 or tex[0][0] >> 27 != 5 or ((tex[0][1] >> 23) & 7) not in modes:
        raise RuntimeError(f"{path.name}: expected bindless 2D TEX with explicit LOD")
    # The fragment pool starts at texture 128 and sampler 16. Match MOV
    # immediates for the packed t3/s5 handle and the nonzero constant LOD.
    immediates = {b for a, b, _, _ in instructions if a & 0xfff == 0x802}
    if ((21 << 20) | 131) not in immediates or (constant and 0x3fc00000 not in immediates):
        raise RuntimeError(f"{path.name}: missing t3/s5 handle or constant LOD")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("wine", "fxc", "probe", "dll", "out"):
        parser.add_argument(name, type=Path)
    parser.add_argument("--baseline-dll", type=Path)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(exist_ok=False)
    source = Path(__file__).resolve().parents[1] / "tests/shaders/textured-draw.hlsl"

    def win(path):
        return "Z:" + str(path.resolve()).replace("/", "\\")

    def run(exe, *argv):
        subprocess.run([args.wine.resolve(), exe.resolve(), *argv], cwd=out, check=True)

    def probe(name, option, dll=args.dll, prefix=""):
        run(args.probe, win(dll), win(out / f"{name}.dxbc"),
            win(out / f"{prefix}{name}.code"), win(out / f"{prefix}{name}.sph"), option)

    def compile_fixture(name, entry, profile="ps_5_0"):
        run(args.fxc, "/nologo", "/T", profile, "/E", entry,
            "/Fo", win(out / f"{name}.dxbc"), win(source))

    for profile in ("ps_4_0", "ps_5_0"):
        compile_fixture(profile, "ps_main", profile)
        probe(profile, "--texture-t3-s5")

    if args.baseline_dll:
        probe("ps_5_0", "--texture-t3-s5", args.baseline_dll, "baseline-")
    for suffix in ("code", "sph"):
        reference = (out / f"ps_4_0.{suffix}").read_bytes()
        if not reference or reference != (out / f"ps_5_0.{suffix}").read_bytes():
            raise RuntimeError(f"SM4 and SM5 native {suffix} differ")

        if args.baseline_dll and reference != (out / f"baseline-ps_5_0.{suffix}").read_bytes():
            raise RuntimeError(f"Implicit sample native {suffix} differs from baseline")

    for name in ("ps_lod_constant", "ps_lod_input", "ps_lod_temp", "ps_lod_zero"):
        compile_fixture(name, name)
        if args.baseline_dll:
            probe(name, "--expect-bound-texture-unsupported", args.baseline_dll, "baseline-")
        probe(name, "--texture-t3-s5")
        check_explicit_lod(out / f"{name}.code", constant=name == "ps_lod_constant",
                           zero=name == "ps_lod_zero")
    probe("ps_lod_input", "--expect-unsupported")

    for name in ("ps_lod_offset", "ps_lod_array", "ps_bias", "ps_grad", "ps_load", "ps_cmp"):
        compile_fixture(name, name)
        probe(name, "--expect-bound-texture-unsupported")

    blob = (out / "ps_5_0.dxbc").read_bytes()
    for name, tokens in (
        ("sample-control", {0: 1 << 13}),
        ("sample-dimension", {1: 1 << 6}),
        ("sample-sampler-index", {9: 1 << 22}),  # Relative sampler index.
    ):
        (out / f"{name}.dxbc").write_bytes(mutate_sample(blob, 0x45, 11, tokens))
        probe(name, "--expect-bound-texture-unsupported")
        if any((out / f"{name}.{suffix}").exists() for suffix in ("code", "sph")):
            raise RuntimeError(f"Native output produced for {name}")

    lod_blob = (out / "ps_lod_input.dxbc").read_bytes()
    for name, tokens in (
        ("lod-control", {0: 1 << 13}),
        ("lod-dimension", {1: 1 << 6}),
        ("lod-sampler-index", {9: 1 << 22}),
        ("lod-relative-index", {11: 1 << 22}),
        ("lod-operand-modifier", {11: 1 << 31}),
        ("lod-swizzle", {11: 1 << 2}),
    ):
        (out / f"{name}.dxbc").write_bytes(mutate_sample(lod_blob, 0x48, 13, tokens))
        probe(name, "--expect-bound-texture-unsupported")

    probe("ps_5_0", "--expect-unsupported")
    print("PASS: SM4/SM5 SM89 instructions, pixel header and t3/s5 bindings match; "
          "explicit LOD and packed bindings encoded; unsupported controls reject")


if __name__ == "__main__":
    main()
