"""Read fixed-size, top-down 32-bit Tutorial07 BMP payloads."""

import struct


def read_bgra(path, width, height):
    data = path.read_bytes()
    if len(data) != 54 + 4 * width * height or data[:2] != b"BM":
        raise ValueError(f"{path}: invalid BMP signature or length")
    if struct.unpack_from("<I", data, 2)[0] != len(data) or struct.unpack_from(
        "<IIiiHHI", data, 10
    ) != (54, 40, width, -height, 1, 32, 0):
        raise ValueError(f"{path}: expected a {width}x{height} top-down uncompressed 32-bit BMP")
    return data[54:]
