#!/usr/bin/env python3
"""Judge `test_d3d11_bc_mips --decode` readings against the D3D11.3 functional
spec's reference decode and error tolerance (sections 19.5.2, 19.5.3, 19.5.6,
19.5.8 and 19.5.9), texel by texel (card #366). The method is card #327's.

    bc_decode_check.py <readings file>   judge; exit 1 if any value is outside
    bc_decode_check.py --self-test       check this program on made-up readings

A reading is a render target byte r, taken to mean a value within `slack` of a
step of r/255: 0.6 for the float to UNORM or sRGB conversion (3.2.3.6, 3.2.3.8),
and 1.1 where the sRGB to float conversion's 0.5 (3.2.3.7) is counted too. A
channel is `within` when that whole range is inside the tolerance, `outside` when
none of it is and `undetermined` otherwise. A value the reference decodes to 0 or
1 must be the byte 0 or 255. BC3_UNORM is judged as an RGBA8 target holds it,
BC1_UNORM_SRGB as an RGBA8 sRGB target holds it, which is sRGB space, where the
spec applies the tolerance; alpha is linear in both. The spec does not say which
limit BC3's alpha takes, so it is judged twice: 1/255 (the BC3 section) and
1/65535 (BC4U's, which that section names for the decoding)."""
import struct
import sys
from collections import Counter
from fractions import Fraction as F

BC3, BC1_SRGB = 77, 72
NAMES = {BC3: 'BC3_UNORM', BC1_SRGB: 'BC1_UNORM_SRGB'}


def promote(value, bits):  # 19.5.3, MSB extension to 8 bits
    return (value << (8 - bits)) | (value >> (2 * bits - 8))


def colour_palette(block, four_always):
    """For the 8 bytes of a colour block: per index, ([R, G, B] as (reference,
    tolerance), is it the three-colour mode's transparent black)."""
    c0, c1 = block[0] | block[1] << 8, block[2] | block[3] << 8
    four = four_always or c0 > c1
    palette = []
    for index in range(4):
        channels = []
        for shift, bits in ((11, 5), (5, 6), (0, 5)):
            e0, e1 = (c0 >> shift) & ((1 << bits) - 1), (c1 >> shift) & ((1 << bits) - 1)
            p0, p1 = F(promote(e0, bits), 255), F(promote(e1, bits), 255)
            if index == 0:
                reference = p0
            elif index == 1:
                reference = p1
            elif four:
                reference = (2 * p0 + p1) / 3 if index == 2 else (p0 + 2 * p1) / 3
            else:
                reference = (p0 + p1) / 2 if index == 2 else F(0)
            spread = max(abs(F(e0, (1 << bits) - 1) - F(e1, (1 << bits) - 1)), abs(p0 - p1))
            channels.append((reference, F(1, 255) + F(3, 100) * spread))
        palette.append((channels, not four and index == 3))
    return palette


def alpha_palette(block, limit):
    """For the 8 bytes of a BC4U block: per index, (reference, tolerance)."""
    a0, a1 = F(block[0], 255), F(block[1], 255)
    palette = []
    for index in range(8):
        if index == 0:
            reference = a0
        elif index == 1:
            reference = a1
        elif block[0] > block[1]:
            reference = ((8 - index) * a0 + (index - 1) * a1) / 7
        elif index < 6:
            reference = ((6 - index) * a0 + (index - 1) * a1) / 5
        else:
            reference = F(0) if index == 6 else F(1)
        palette.append((reference, limit + F(3, 100) * abs(a0 - a1)))
    return palette


def judge(byte, reference, tolerance, slack):
    if reference == 0 or reference == 1:
        return 'within' if byte == reference * 255 else 'outside'
    off = abs(F(byte, 255) - reference)
    if off + slack < tolerance:
        return 'within'
    if max(off - slack, 0) >= tolerance:
        return 'outside'
    return 'undetermined'


def block_references(form, block):
    """[16 texels][channel] -> list of (group name, channel, reference, tolerance)."""
    if form == BC1_SRGB:
        colour = colour_palette(block, False)
        indices = int.from_bytes(block[4:8], 'little')
        texels = []
        for texel in range(16):
            channels, black = colour[(indices >> (2 * texel)) & 3]
            entry = [('colour', c) + channels[c] for c in range(3)]
            entry.append(('alpha', 3, F(0) if black else F(1), F(1, 255)))
            texels.append(entry)
        return texels
    colour = colour_palette(block[8:16], True)
    colour_indices = int.from_bytes(block[12:16], 'little')
    strict, loose = alpha_palette(block, F(1, 65535)), alpha_palette(block, F(1, 255))
    alpha_indices = int.from_bytes(block[2:8], 'little')
    texels = []
    for texel in range(16):
        channels, _ = colour[(colour_indices >> (2 * texel)) & 3]
        entry = [('colour', c) + channels[c] for c in range(3)]
        index = (alpha_indices >> (3 * texel)) & 7
        entry.append(('alpha, limit 1/255', 3) + loose[index])
        entry.append(('alpha, limit 1/65535', 3) + strict[index])
        texels.append(entry)
    return texels


def block_kinds(form, block, kinds):
    colour = block[8:16] if form == BC3 else block
    c0, c1 = colour[0] | colour[1] << 8, colour[2] | colour[3] << 8
    indices = int.from_bytes(colour[4:8], 'little')
    used = {(indices >> (2 * t)) & 3 for t in range(16)}
    kinds['blocks'] += 1
    kinds['colour endpoints unequal'] += c0 != c1
    kinds['more than one colour index'] += len(used) > 1
    if form == BC1_SRGB:
        kinds['three-colour mode'] += c0 <= c1
        kinds['texels on the transparent black'] += sum(
            c0 <= c1 and (indices >> (2 * t)) & 3 == 3 for t in range(16))
    else:
        kinds['eight-value alpha mode'] += block[0] > block[1]
        kinds['six-value alpha mode'] += block[0] <= block[1]
        alpha = int.from_bytes(block[2:8], 'little')
        kinds['more than one alpha index'] += len({(alpha >> (3 * t)) & 7 for t in range(16)}) > 1


def parse(data):
    if data[:8] != b'BCDECOD1':
        raise SystemExit('not a readings file')
    at, chains = 8, []
    while at < len(data):
        if len(data) - at < 16:
            raise SystemExit('the readings file has trailing bytes or an incomplete header')
        form, width, height, levels = struct.unpack_from('<4I', data, at)
        at += 16
        if form not in NAMES:
            raise SystemExit('unknown chain in the readings file')
        if not 1 <= width <= 16384 or not 1 <= height <= 16384:
            raise SystemExit('invalid chain dimensions in the readings file')
        if not 1 <= levels <= 14 or levels > max(width, height).bit_length():
            raise SystemExit('invalid chain level count in the readings file')
        block_bytes = 16 if form == BC3 else 8
        chain = (form, width, height, [])
        for level in range(levels):
            w, h = max(width >> level, 1), max(height >> level, 1)
            across, down = (w + 3) // 4, (h + 3) // 4
            blocks = data[at:at + across * down * block_bytes]
            at += len(blocks)
            sides = []
            for _ in range(2):
                pixels = data[at:at + w * h * 4]
                at += len(pixels)
                sides.append(pixels)
            if len(blocks) != across * down * block_bytes or len(sides[1]) != w * h * 4:
                raise SystemExit('the readings file ends early')
            chain[3].append((w, h, across, block_bytes, blocks, sides))
        chains.append(chain)
    return chains


def run(data, out=print):
    """Judge the readings; returns {(format, side, slack, group): Counter}."""
    totals = {}
    for form, width, height, levels in parse(data):
        kinds = Counter()
        slacks = [F(6, 10) / 255] + ([F(11, 10) / 255] if form == BC1_SRGB else [])
        worst, listed, apart = {}, {}, Counter()
        texel_count = 0
        for level, (w, h, across, block_bytes, blocks, sides) in enumerate(levels):
            cache = {}
            for number in range(len(blocks) // block_bytes):
                block_kinds(form, blocks[number * block_bytes:(number + 1) * block_bytes], kinds)
            for y in range(h):
                for x in range(w):
                    number = (y // 4) * across + x // 4
                    refs = cache.get(number)
                    if refs is None:
                        refs = cache[number] = block_references(
                            form, blocks[number * block_bytes:(number + 1) * block_bytes])
                    entry = refs[(y % 4) * 4 + x % 4]
                    at = (y * w + x) * 4
                    texel_count += 1
                    for c in range(4):
                        apart[c] = max(apart[c], abs(sides[0][at + c] - sides[1][at + c]))
                    for side, name in enumerate(('warp', 'vgpu')):
                        for group, channel, reference, tolerance in entry:
                            byte = sides[side][at + channel]
                            off = abs(F(byte, 255) - reference) * 255
                            key = (name, group)
                            if key not in worst or off > worst[key][0]:
                                worst[key] = (off, tolerance * 255, level, x, y, channel, byte,
                                              reference * 255)
                            for slack in slacks:
                                verdict = judge(byte, reference, tolerance, slack)
                                full = (NAMES[form], name, slack * 255, group)
                                totals.setdefault(full, Counter())[verdict] += 1
                                if verdict == 'outside' and slack == slacks[0]:
                                    entries = listed.setdefault(key, [])
                                    if len(entries) < 8:
                                        entries.append((level, x, y, 'RGBA'[channel], byte,
                                                        float(reference * 255),
                                                        float(tolerance * 255)))
        out('%s %dx%d, %d levels, %d texels' % (NAMES[form], width, height, len(levels), texel_count))
        out('  blocks: ' + ', '.join('%s %d' % item for item in kinds.items()))
        for full, counts in totals.items():
            if full[0] != NAMES[form]:
                continue
            out('  %s %s, reading within %.1f of a step: %d within, %d outside, %d undetermined of %d' %
                (full[1], full[3], float(full[2]), counts['within'], counts['outside'],
                 counts['undetermined'], sum(counts.values())))
        for (name, group), (off, tolerance, level, x, y, channel, byte, reference) in worst.items():
            out('  %s %s, largest difference from the reference: %.3f/255 (tolerance there %.3f/255): '
                'level %d texel %d,%d %s read %d, reference %.3f' %
                (name, group, float(off), float(tolerance), level, x, y, 'RGBA'[channel], byte,
                 float(reference)))
        for key, entries in listed.items():
            for level, x, y, channel, byte, reference, tolerance in entries:
                out('  OUTSIDE %s %s: level %d texel %d,%d %s read %d, reference %.3f, tolerance %.3f' %
                    (key[0], key[1], level, x, y, channel, byte, reference, tolerance))
        out('  vGPU against WARP, largest difference per channel R G B A: %d %d %d %d' %
            tuple(apart[c] for c in range(4)))
    return totals


def made_up(tamper=()):
    """A readings file of one 8x8 chain per format whose readings are the
    reference rounded to a byte; `tamper` is (format, side, level, byte offset,
    new value or None for +40) changes."""
    out = [b'BCDECOD1']
    state = 0x12345
    for form in (BC3, BC1_SRGB):
        block_bytes = 16 if form == BC3 else 8
        out.append(struct.pack('<4I', form, 8, 8, 2))
        for level, size in enumerate((8, 4)):
            across = size // 4
            blocks = bytearray()
            for _ in range(across * across * block_bytes):
                state = (state * 1103515245 + 12345) & 0xffffffff
                blocks.append(state >> 24)
            pixels = bytearray(size * size * 4)
            for y in range(size):
                for x in range(size):
                    number = (y // 4) * across + x // 4
                    entry = block_references(form, bytes(blocks[number * block_bytes:(number + 1) * block_bytes]))
                    for group, channel, reference, _ in entry[(y % 4) * 4 + x % 4]:
                        pixels[(y * size + x) * 4 + channel] = int(reference * 255 + F(1, 2))
            sides = [bytearray(pixels), bytearray(pixels)]
            for t_form, t_side, t_level, offset, value in tamper:
                if t_form == form and t_level == level:
                    sides[t_side][offset] = (sides[t_side][offset] + 40) % 256 if value is None else value
            out += [bytes(blocks), bytes(sides[0]), bytes(sides[1])]
    return b''.join(out)


def outside(totals, side):
    return sum(c['outside'] for key, c in totals.items() if key[1] == side)


def self_test():
    quiet = lambda *_: None
    clean = run(made_up(), quiet)
    assert outside(clean, 'warp') == 0 and outside(clean, 'vgpu') == 0, 'rounded references must pass'
    for key, counts in clean.items():
        if key[3] != 'alpha, limit 1/65535':
            assert counts['undetermined'] == 0, (key, counts)
    # A colour byte moved by 40 on the vGPU side only is outside, once per slack used.
    moved = run(made_up([(BC3, 1, 0, 4 * 9 + 1, None)]), quiet)
    assert outside(moved, 'vgpu') == 1 and outside(moved, 'warp') == 0, outside(moved, 'vgpu')
    srgb = run(made_up([(BC1_SRGB, 0, 1, 4 * 5 + 2, None)]), quiet)
    assert outside(srgb, 'warp') == 2 and outside(srgb, 'vgpu') == 0, outside(srgb, 'warp')
    # A value the reference makes exactly 1 (BC1's opaque alpha) must be 255.
    data = made_up()
    chains = parse(data)
    opaque = next(i for i in range(64) if chains[1][3][0][5][1][i * 4 + 3] == 255)
    inexact = run(made_up([(BC1_SRGB, 1, 0, opaque * 4 + 3, 254)]), quiet)
    assert outside(inexact, 'vgpu') == 2, outside(inexact, 'vgpu')
    def must_reject(malformed, label, expected_diagnostic=None):
        try:
            parse(malformed)
        except SystemExit as error:
            if expected_diagnostic is not None and error.code != expected_diagnostic:
                raise AssertionError('%s reported %r, expected %r' %
                                     (label, error.code, expected_diagnostic))
            return
        except Exception as error:
            raise AssertionError('%s raised %s instead of a parser refusal' %
                                 (label, type(error).__name__)) from error
        raise AssertionError('%s must be refused' % label)

    must_reject(data[:-1], 'a short file')
    incomplete = 'the readings file has trailing bytes or an incomplete header'
    for remaining in range(1, 16):
        must_reject(b'BCDECOD1' + bytes(remaining),
                    '%d-byte incomplete first header' % remaining, incomplete)
        must_reject(data + bytes(remaining),
                    '%d-byte incomplete trailing header' % remaining, incomplete)
    for label, width, height, levels in (
            ('zero width', 0, 8, 2), ('zero height', 8, 0, 2),
            ('oversized width', 16385, 8, 2), ('oversized height', 8, 16385, 2),
            ('zero levels', 8, 8, 0), ('too many levels', 8, 8, 4),
            ('levels past 1x1', 8, 8, 5)):
        malformed = bytearray(data)
        struct.pack_into('<4I', malformed, 8, BC3, width, height, levels)
        must_reject(bytes(malformed), label)
    print('bc_decode_check self-test passed (truncation, trailing bytes, dimensions, and levels)')


if __name__ == '__main__':
    if sys.argv[1:] == ['--self-test']:
        self_test()
    elif len(sys.argv) == 2:
        result = run(open(sys.argv[1], 'rb').read())
        formats = {key[0] for key in result}
        if formats != set(NAMES.values()):
            raise SystemExit('the readings do not hold both chains')
        # BC3's alpha is within one of its two limits at least; the strict
        # limit's verdicts are reported and do not decide the exit status.
        bad = sum(c['outside'] for key, c in result.items() if key[3] != 'alpha, limit 1/65535')
        print('%s: %d value(s) outside the tolerance (BC3 alpha under 1/65535 not counted)' %
              ('FAIL' if bad else 'PASS', bad))
        sys.exit(1 if bad else 0)
    else:
        raise SystemExit(__doc__)
