#!/usr/bin/env python3
"""Attribute captured WoW64 probe logs to the pinned native D3D9/10 paths.

Input is a JSON file with ``luid``, ``umd_sha256``, ``compiler_sha256`` and
``runs``. Each run has ``api``, ``log`` and ``exit_code``. Logs are read relative
to the JSON file. This verifies evidence; it never launches a guest or signs media.
"""

import argparse
import json
import re
from pathlib import Path


HEX = re.compile(r"[0-9a-fA-F]{64}\Z")
LUID = re.compile(r"[0-9a-fA-F]{8}:[0-9a-fA-F]{8}\Z")
FALLBACK = re.compile(r"(?:Fallback=|\b(?:d3d10warp|d3d9on12|d3d11on12)\.dll\b)", re.I)


def require(condition, message):
    if not condition:
        raise ValueError(message)


def verify(manifest):
    data = json.loads(manifest.read_text(encoding="utf-8"))
    luid = data["luid"]
    require(isinstance(luid, str) and LUID.fullmatch(luid), "invalid LUID")
    hashes = [data["umd_sha256"], data["compiler_sha256"]]
    require(all(isinstance(h, str) and HEX.fullmatch(h) for h in hashes), "invalid SHA-256")
    runs = data["runs"]
    require(isinstance(runs, list) and len(runs) == 2, "require exactly two probe runs")
    require({run["api"] for run in runs} == {"d3d9-hal", "d3d10-draw"},
            "require one D3D9 HAL and one D3D10 draw run")
    for run in runs:
        api = run["api"]
        path = (manifest.parent / run["log"]).resolve()
        require(path.is_relative_to(manifest.parent.resolve()), f"{api}: log escapes manifest directory")
        log = path.read_text(encoding="utf-8")
        require(run["exit_code"] == 0, f"{api}: nonzero exit")
        require(not FALLBACK.search(log), f"{api}: fallback module present")
        require(f"DXGICandidate LUID={luid}" in log, f"{api}: selected LUID absent")
        require(re.search(r"^Pinned=.*[/\\]osvgpu-wddm-umd32\.dll Machine=I386 SHA256=" +
                          re.escape(hashes[0]) + r"$", log, re.I | re.M),
                f"{api}: UMD pin absent")
        identities = [line for line in log.splitlines() if line.startswith("LoadedIdentity=")]
        expected_identity = "LoadedIdentity=osvgpu-wddm-umd32.dll Result=PASS"
        # D3D9 emits a separate identity line. D3D10 verifies the mapped UMD
        # while reading its draw receipt instead.
        require(identities == ([expected_identity] if api == "d3d9-hal" else []),
                f"{api}: unexpected loaded identity receipt")
        verdicts = [line for line in log.splitlines() if line.startswith("API=")]
        detail = ("CreateDevice(HAL, hardware VP)=0x00000000" if api == "d3d9-hal"
                  else "native shader draw and readback")
        require(verdicts == [f"API={api} Result=PASS {detail}"], f"{api}: invalid verdict")
        if api == "d3d9-hal":
            caps = [line for line in log.splitlines()
                    if line.startswith("D3D9SelectedOrdinal=") or "GetDeviceCaps(HAL)=" in line]
            require(len(caps) == 1 and re.fullmatch(
                r"D3D9SelectedOrdinal=[0-9]+ Output=\S+ GetDeviceCaps\(HAL\)=0x00000000 "
                r"DevCaps=0x[0-9a-fA-F]{8}", caps[0]), "D3D9: invalid HAL caps receipt")
            creation = [line for line in log.splitlines() if "CreateDevice(HAL, hardware VP)=" in line]
            require(creation == verdicts, "D3D9: conflicting hardware HAL creation receipt")
        else:
            require(re.search(r"^Pinned=.*[/\\]osvgpu-shader-compil32\.dll Machine=I386 SHA256=" +
                              re.escape(hashes[1]) + r"$", log, re.I | re.M),
                    "D3D10: compiler pin absent")
            device = [line for line in log.splitlines() if line.startswith("D3D10CreateDevice=")]
            require(device == ["D3D10CreateDevice=0x00000000"], "D3D10: device absent")
            pixels = [line for line in log.splitlines() if line.startswith("ShaderReadback")]
            readback = (re.fullmatch(r"ShaderReadback Pixels=2048 Pitch=([0-9]+) Bad=0 ValidPitch=1",
                                     pixels[0]) if len(pixels) == 1 else None)
            require(readback and 256 <= int(readback[1]) <= (0xffffffff - 256) // 31,
                    "D3D10: exact pixel readback absent")
            draws = [line for line in log.splitlines() if line.startswith("DrawReceipt=")]
            require(draws == ["DrawReceipt=PASS BoundShaderCompiler=PASS"],
                    "D3D10: native draw/compiler receipt absent")
    return "WoW64 D3D9 HAL and D3D10 draw/readback attribution verified"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manifest", type=Path)
    args = parser.parse_args()
    try:
        print(verify(args.manifest))
    except (KeyError, OSError, TypeError, ValueError, json.JSONDecodeError) as error:
        parser.exit(1, f"WoW64 attribution failed: {error}\n")


if __name__ == "__main__":
    main()
