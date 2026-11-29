#!/usr/bin/env python3
"""Reject duplicate or multi-bit WDDM adapter capability assignments."""
from pathlib import Path
import re

header = Path(__file__).resolve().parents[1] / "include/osvgpu/umd_protocol.h"
words: dict[int, dict[int, str]] = {16: {}, 20: {}, 24: {}}
for name, value in re.findall(
    r"^#define (OSVGPU_UMD_(?:FEATURE[23]?|ADAPTER)_[A-Z0-9_]+) (0x[0-9a-fA-F]+|[0-9]+)u\b",
    header.read_text(),
    re.M,
):
    if name.startswith("OSVGPU_UMD_ADAPTER_INFO_"):
        continue
    if name.startswith("OSVGPU_UMD_FEATURE_"):
        offset = 16
    elif name.startswith("OSVGPU_UMD_FEATURE3_"):
        offset = 24
    else:
        offset = 20
    mask = int(value, 0)  # Assignments are written in hexadecimal and decimal.
    assert 0 < mask <= 0x80000000 and not (mask & (mask - 1)), (name, value)
    assert mask not in words[offset], (offset, value, name, words[offset].get(mask))
    words[offset][mask] = name
assert len(words[16]) == 32
assert words[20].get(1) == "OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128"
assert words[20].get(2) == "OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STORE"
print("WDDM capability words: all assignments are distinct and the copy/compute ABI matches")
