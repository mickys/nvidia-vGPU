#!/usr/bin/env python3
"""Check that the miniport's nonempty PE sections have memory access flags."""

import argparse
from pathlib import Path
import struct


def check_sections(image):
    if image[:2] != b"MZ":
        raise ValueError("missing DOS signature")
    pe_offset, = struct.unpack_from("<I", image, 0x3C)
    if image[pe_offset:pe_offset + 4] != b"PE\0\0":
        raise ValueError("missing PE signature")
    coff_offset = pe_offset + 4
    _, count, _, _, _, optional_size, _ = struct.unpack_from("<HHIIIHH", image, coff_offset)
    table_offset = coff_offset + 20 + optional_size
    if not count or table_offset + count * 40 > len(image):
        raise ValueError("invalid section table")
    for index in range(count):
        offset = table_offset + index * 40
        name, virtual_size, rva, raw_size = struct.unpack_from("<8sIII", image, offset)
        characteristics, = struct.unpack_from("<I", image, offset + 36)
        # IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE
        if (virtual_size or raw_size) and not characteristics & 0xE0000000:
            name = name.rstrip(b"\0").decode("ascii", errors="replace")
            raise ValueError(f"section {name} at RVA {rva:#x} has no memory access flags")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("miniport", type=Path)
    args = parser.parse_args()
    try:
        check_sections(args.miniport.read_bytes())
    except (OSError, ValueError, struct.error) as error:
        parser.exit(1, f"{args.miniport}: {error}\n")


if __name__ == "__main__":
    main()
