"""Offline oracle for the PLAN5 G02 64x64 RGBA8 scissor receipt."""
import argparse
from pathlib import Path

WIDTH = HEIGHT = 64
SCISSOR = (12, 10, 44, 38)
BLUE = bytes((0, 0, 255, 255))
RED = bytes((255, 0, 0, 255))


def verify(data: bytes, pitch: int) -> None:
    if pitch < WIDTH * 4 or len(data) != pitch * HEIGHT:
        raise ValueError('invalid row pitch or byte length')
    red = blue = 0
    for y in range(HEIGHT):
        for x in range(WIDTH):
            actual = data[y * pitch + x * 4:y * pitch + x * 4 + 4]
            inside = SCISSOR[0] <= x < SCISSOR[2] and SCISSOR[1] <= y < SCISSOR[3]
            expected = RED if inside else BLUE
            if actual != expected:
                raise ValueError(f'pixel ({x},{y}): {actual.hex()} != {expected.hex()}')
            red += inside
            blue += not inside
    assert (red, blue) == (896, 3200)


def selftest() -> None:
    pitch = 320
    data = bytearray(b'\xa5' * (pitch * HEIGHT))
    for y in range(HEIGHT):
        for x in range(WIDTH):
            inside = SCISSOR[0] <= x < SCISSOR[2] and SCISSOR[1] <= y < SCISSOR[3]
            data[y * pitch + x * 4:y * pitch + x * 4 + 4] = RED if inside else BLUE
    verify(data, pitch)
    for x, y in ((12, 10), (43, 37), (44, 37), (11, 10)):
        bad = bytearray(data)
        bad[y * pitch + x * 4] ^= 1
        try:
            verify(bad, pitch)
        except ValueError:
            pass
        else:
            raise AssertionError(f'missed changed pixel ({x},{y})')
    try:
        verify(data, 255)
    except ValueError:
        pass
    else:
        raise AssertionError('accepted short pitch')
    print('scissor receipt oracle PASS: 896 red, 3200 blue; padded pitch and boundary negatives')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('rgba', nargs='?', type=Path)
    parser.add_argument('--row-pitch', type=int, default=256)
    args = parser.parse_args()
    if args.rgba:
        verify(args.rgba.read_bytes(), args.row_pitch)
        print('scissor receipt PASS')
    else:
        selftest()
