//! Replay paired BC texture readbacks against the D3D11 reference tolerances.

use std::{collections::BTreeMap, fmt::Write as _};

// Units of one output byte, scaled so all interpolation, tolerance and slack
// denominators divide exactly. Conversion to float is only for legacy display.
const UNIT: i64 = 31 * 63 * 100 * 2 * 3 * 5 * 7 * 257;
const CHANNELS: [char; 4] = ['R', 'G', 'B', 'A'];

pub struct Input<'a> {
    pub readings: &'a [u8],
}

#[derive(Debug)]
pub struct Output {
    pub outside: u64,
    pub has_both_formats: bool,
    stdout: String,
}

impl Output {
    pub fn legacy_stdout(&self) -> &[u8] {
        self.stdout.as_bytes()
    }

    pub fn legacy_stderr(&self) -> &[u8] {
        if self.has_both_formats {
            b""
        } else {
            b"the readings do not hold both chains\n"
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct InvalidReadings(pub &'static str);

impl InvalidReadings {
    pub fn legacy_stderr(self) -> Vec<u8> {
        format!("{}\n", self.0).into_bytes()
    }
}

#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
enum Format {
    Bc3,
    Bc1Srgb,
}

impl Format {
    fn name(self) -> &'static str {
        match self {
            Self::Bc3 => "BC3_UNORM",
            Self::Bc1Srgb => "BC1_UNORM_SRGB",
        }
    }

    fn block_bytes(self) -> usize {
        match self {
            Self::Bc3 => 16,
            Self::Bc1Srgb => 8,
        }
    }
}

struct Chain<'a> {
    format: Format,
    width: usize,
    height: usize,
    levels: Vec<Level<'a>>,
}

struct Level<'a> {
    width: usize,
    height: usize,
    blocks: &'a [u8],
    sides: [&'a [u8]; 2],
}

fn take<'a>(data: &mut &'a [u8], size: usize) -> Result<&'a [u8], InvalidReadings> {
    let (front, remaining) = data
        .split_at_checked(size)
        .ok_or(InvalidReadings("the readings file ends early"))?;
    *data = remaining;
    Ok(front)
}

fn parse(data: &[u8]) -> Result<Vec<Chain<'_>>, InvalidReadings> {
    let mut data = data
        .strip_prefix(b"BCDECOD1")
        .ok_or(InvalidReadings("not a readings file"))?;
    let mut chains = Vec::new();
    while !data.is_empty() {
        let header = take(&mut data, 16)
            .map_err(|_| InvalidReadings("the readings file has trailing bytes or an incomplete header"))?;
        let word = |offset| u32::from_le_bytes(header[offset..offset + 4].try_into().unwrap());
        let format = match word(0) {
            77 => Format::Bc3,
            72 => Format::Bc1Srgb,
            _ => return Err(InvalidReadings("unknown chain in the readings file")),
        };
        let (width, height, count) = (word(4) as usize, word(8) as usize, word(12));
        if !(1..=16384).contains(&width) || !(1..=16384).contains(&height) {
            return Err(InvalidReadings("invalid chain dimensions in the readings file"));
        }
        if !(1..=14).contains(&count) || count > usize::BITS - width.max(height).leading_zeros() {
            return Err(InvalidReadings("invalid chain level count in the readings file"));
        }
        let mut levels = Vec::new();
        for level in 0..count {
            let w = (width >> level).max(1);
            let h = (height >> level).max(1);
            levels.push(Level {
                width: w,
                height: h,
                blocks: take(&mut data, w.div_ceil(4) * h.div_ceil(4) * format.block_bytes())?,
                sides: [take(&mut data, w * h * 4)?, take(&mut data, w * h * 4)?],
            });
        }
        chains.push(Chain {
            format,
            width,
            height,
            levels,
        });
    }
    Ok(chains)
}

#[derive(Clone, Copy, Default)]
struct Reference {
    value: i64,
    tolerance: i64,
}

fn promote(value: i64, bits: u32) -> i64 {
    (value << (8 - bits)) | (value >> (2 * bits - 8))
}

fn le(bytes: &[u8]) -> u64 {
    let mut padded = [0; 8];
    padded[..bytes.len()].copy_from_slice(bytes);
    u64::from_le_bytes(padded)
}

struct Block {
    color: [[Reference; 3]; 4],
    alpha: [[Reference; 2]; 8],
    color_indices: u64,
    alpha_indices: u64,
    unequal: bool,
    four_colors: bool,
    eight_alphas: bool,
}

impl Block {
    fn new(format: Format, bytes: &[u8]) -> Self {
        let color = &bytes[bytes.len() - 8..];
        let first = le(&color[..2]);
        let second = le(&color[2..4]);
        let four_colors = format == Format::Bc3 || first > second;
        let mut palette = [[Reference::default(); 3]; 4];
        for (channel, (shift, bits)) in [(11, 5), (5, 6), (0, 5)].into_iter().enumerate() {
            let mask = (1 << bits) - 1;
            let a = ((first >> shift) & mask) as i64;
            let b = ((second >> shift) & mask) as i64;
            let x = promote(a, bits) * UNIT;
            let y = promote(b, bits) * UNIT;
            let spread = ((a - b).abs() * 255 * (UNIT / mask as i64)).max((x - y).abs());
            let tolerance = UNIT + spread / 100 * 3;
            let (third, fourth) = if four_colors {
                ((2 * x + y) / 3, (x + 2 * y) / 3)
            } else {
                ((x + y) / 2, 0)
            };
            for (entry, value) in palette.iter_mut().zip([x, y, third, fourth]) {
                entry[channel] = Reference { value, tolerance };
            }
        }
        let a = i64::from(bytes[0]) * UNIT;
        let b = i64::from(bytes[1]) * UNIT;
        let eight_alphas = a > b;
        let alpha = std::array::from_fn(|index| {
            let i = index as i64;
            let value = match i {
                0 => a,
                1 => b,
                _ if eight_alphas => ((8 - i) * a + (i - 1) * b) / 7,
                2..=5 => ((6 - i) * a + (i - 1) * b) / 5,
                6 => 0,
                _ => 255 * UNIT,
            };
            let spread = (a - b).abs() / 100 * 3;
            [UNIT, UNIT / 257].map(|limit| Reference {
                value,
                tolerance: limit + spread,
            })
        });
        Self {
            color: palette,
            alpha,
            color_indices: le(&color[4..]),
            alpha_indices: le(&bytes[2..8]),
            unequal: first != second,
            four_colors,
            eight_alphas,
        }
    }

    fn color_index(&self, texel: usize) -> usize {
        (self.color_indices >> (2 * texel) & 3) as usize
    }

    fn alpha_index(&self, texel: usize) -> usize {
        (self.alpha_indices >> (3 * texel) & 7) as usize
    }

    fn references(&self, format: Format, texel: usize) -> [(usize, Reference); 5] {
        let index = self.color_index(texel);
        let [r, g, b] = self.color[index];
        let [loose, strict] = if format == Format::Bc3 {
            self.alpha[self.alpha_index(texel)]
        } else {
            [Reference {
                value: if !self.four_colors && index == 3 { 0 } else { 255 * UNIT },
                tolerance: UNIT,
            }; 2]
        };
        [(0, r), (1, g), (2, b), (3, loose), (3, strict)]
    }
}

#[derive(Clone, Copy)]
struct Reading {
    reference: Reference,
    byte: u8,
    level: usize,
    x: usize,
    y: usize,
    channel: usize,
    offset: i64,
}

fn judge(reading: Reading, slack: i64) -> usize {
    let Reference { value, tolerance } = reading.reference;
    if value == 0 || value == 255 * UNIT {
        return usize::from(reading.offset != 0);
    }
    if reading.offset + slack < tolerance {
        0
    } else if (reading.offset - slack).max(0) >= tolerance {
        1
    } else {
        2
    }
}

type Group = (&'static str, &'static str);
type TotalKey = (Format, Group, i64);

#[derive(Default)]
struct Report {
    totals: Vec<(TotalKey, [u64; 3])>,
    total_index: BTreeMap<TotalKey, usize>,
    stdout: String,
}

impl Report {
    fn count(&mut self, key: TotalKey, verdict: usize) {
        let index = *self.total_index.entry(key).or_insert_with(|| {
            self.totals.push((key, [0; 3]));
            self.totals.len() - 1
        });
        self.totals[index].1[verdict] += 1;
    }

    fn chain(&mut self, chain: Chain<'_>) {
        let Chain {
            format,
            width,
            height,
            levels,
        } = chain;
        let slacks: &[i64] = if format == Format::Bc3 { &[6] } else { &[6, 11] };
        let mut kinds = [0usize; 6];
        let mut worst: Vec<(Group, Reading)> = Vec::new();
        let mut outside: Vec<(Group, Vec<Reading>)> = Vec::new();
        let mut apart = [0; 4];
        let mut texels = 0;
        for (level, data) in levels.iter().enumerate() {
            let across = data.width.div_ceil(4);
            let blocks: Vec<_> = data
                .blocks
                .chunks_exact(format.block_bytes())
                .map(|bytes| Block::new(format, bytes))
                .collect();
            for block in &blocks {
                kinds[0] += 1;
                kinds[1] += usize::from(block.unequal);
                kinds[2] += usize::from((1..16).any(|t| block.color_index(t) != block.color_index(0)));
                if format == Format::Bc3 {
                    kinds[3] += usize::from(block.eight_alphas);
                    kinds[4] += usize::from(!block.eight_alphas);
                    kinds[5] += usize::from((1..16).any(|t| block.alpha_index(t) != block.alpha_index(0)));
                } else if !block.four_colors {
                    kinds[3] += 1;
                    kinds[4] += (0..16).filter(|&t| block.color_index(t) == 3).count();
                }
            }
            for y in 0..data.height {
                for x in 0..data.width {
                    texels += 1;
                    let block = &blocks[(y / 4) * across + x / 4];
                    let references = block.references(format, (y % 4) * 4 + x % 4);
                    let start = (y * data.width + x) * 4;
                    for (channel, difference) in apart.iter_mut().enumerate() {
                        *difference =
                            (*difference).max(data.sides[0][start + channel].abs_diff(data.sides[1][start + channel]));
                    }
                    let groups: &[&str] = if format == Format::Bc3 {
                        &[
                            "colour",
                            "colour",
                            "colour",
                            "alpha, limit 1/255",
                            "alpha, limit 1/65535",
                        ]
                    } else {
                        &["colour", "colour", "colour", "alpha"]
                    };
                    for (name, pixels) in ["warp", "vgpu"].into_iter().zip(data.sides) {
                        for (&group, (channel, reference)) in groups.iter().zip(references) {
                            let key = (name, group);
                            let byte = pixels[start + channel];
                            let offset = (i64::from(byte) * UNIT - reference.value).abs();
                            let reading = Reading {
                                reference,
                                byte,
                                level,
                                x,
                                y,
                                channel,
                                offset,
                            };
                            if let Some((_, record)) = worst.iter_mut().find(|(k, _)| *k == key) {
                                if reading.offset > record.offset {
                                    *record = reading;
                                }
                            } else {
                                worst.push((key, reading));
                            }
                            for &slack in slacks {
                                let verdict = judge(reading, slack * (UNIT / 10));
                                self.count((format, key, slack), verdict);
                                if verdict == 1 && slack == slacks[0] {
                                    if let Some((_, records)) = outside.iter_mut().find(|(k, _)| *k == key) {
                                        if records.len() < 8 {
                                            records.push(reading);
                                        }
                                    } else {
                                        outside.push((key, vec![reading]));
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        let output = &mut self.stdout;
        writeln!(
            output,
            "{} {width}x{height}, {} levels, {texels} texels",
            format.name(),
            levels.len()
        )
        .unwrap();
        write!(
            output,
            "  blocks: blocks {}, colour endpoints unequal {}, more than one colour index {}",
            kinds[0], kinds[1], kinds[2]
        )
        .unwrap();
        if format == Format::Bc3 {
            writeln!(
                output,
                ", eight-value alpha mode {}, six-value alpha mode {}, more than one alpha index {}",
                kinds[3], kinds[4], kinds[5]
            )
            .unwrap();
        } else {
            writeln!(
                output,
                ", three-colour mode {}, texels on the transparent black {}",
                kinds[3], kinds[4]
            )
            .unwrap();
        }
        for &((form, (name, group), slack), [within, outside, undetermined]) in &self.totals {
            if form == format {
                writeln!(output, "  {name} {group}, reading within {}.{} of a step: {within} within, {outside} outside, {undetermined} undetermined of {}", slack / 10, slack % 10, within + outside + undetermined).unwrap();
            }
        }
        let display = |value: i64| value as f64 / UNIT as f64;
        for ((name, group), reading) in worst {
            let Reading {
                reference,
                byte,
                level,
                x,
                y,
                channel,
                offset,
            } = reading;
            writeln!(output, "  {name} {group}, largest difference from the reference: {:.3}/255 (tolerance there {:.3}/255): level {level} texel {x},{y} {} read {byte}, reference {:.3}", display(offset), display(reference.tolerance), CHANNELS[channel], display(reference.value)).unwrap();
        }
        for ((name, group), entries) in outside {
            for Reading {
                reference,
                byte,
                level,
                x,
                y,
                channel,
                ..
            } in entries
            {
                writeln!(output, "  OUTSIDE {name} {group}: level {level} texel {x},{y} {} read {byte}, reference {:.3}, tolerance {:.3}", CHANNELS[channel], display(reference.value), display(reference.tolerance)).unwrap();
            }
        }
        let [r, g, b, a] = apart;
        writeln!(
            output,
            "  vGPU against WARP, largest difference per channel R G B A: {r} {g} {b} {a}"
        )
        .unwrap();
    }
}

pub fn collect(input: Input<'_>) -> Result<Output, InvalidReadings> {
    let mut report = Report::default();
    for chain in parse(input.readings)? {
        report.chain(chain);
    }
    let has_both_formats = [Format::Bc3, Format::Bc1Srgb]
        .into_iter()
        .all(|format| report.totals.iter().any(|((candidate, _, _), _)| *candidate == format));
    let outside = report
        .totals
        .iter()
        .filter(|((_, (_, group), _), _)| *group != "alpha, limit 1/65535")
        .map(|(_, counts)| counts[1])
        .sum();
    if has_both_formats {
        let verdict = if outside == 0 { "PASS" } else { "FAIL" };
        writeln!(
            report.stdout,
            "{verdict}: {outside} value(s) outside the tolerance (BC3 alpha under 1/65535 not counted)"
        )
        .unwrap();
    }
    Ok(Output {
        outside,
        has_both_formats,
        stdout: report.stdout,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn legacy_readings() {
        let fixtures: [(&[u8], &[u8], u64); 2] = [
            (
                include_bytes!("../../../../tests/fixtures/collectors/bc_decode/clean.bin"),
                include_bytes!("../../../../tests/fixtures/collectors/bc_decode/clean.txt"),
                0,
            ),
            (
                include_bytes!("../../../../tests/fixtures/collectors/bc_decode/outside.bin"),
                include_bytes!("../../../../tests/fixtures/collectors/bc_decode/outside.txt"),
                3,
            ),
        ];
        for (readings, expected, outside) in fixtures {
            let output = collect(Input { readings }).unwrap();
            assert!(output.has_both_formats);
            assert_eq!(output.outside, outside);
            assert_eq!(
                std::str::from_utf8(output.legacy_stdout()),
                std::str::from_utf8(expected)
            );
        }
    }
}

#[cfg(test)]
#[path = "bc_decode_cases.rs"]
mod recorded_cases;
