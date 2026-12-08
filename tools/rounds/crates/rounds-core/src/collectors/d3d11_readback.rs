//! Judges for the D3D11 float readback probes.
use super::flip_order::csv_row_preserving_whitespace;
use std::collections::BTreeMap;

const TOLERANCE: f64 = 2e-5;
const POINTS: [(i32, i32); 4] = [(17, 19), (35, 15), (11, 38), (52, 52)];
const SAMPLES: [(i32, i32); 4] = [(6, 2), (14, 6), (2, 10), (10, 14)];

type Pixel = [f64; 4];
type Key = (String, i32, i32, i32);
type Capture = BTreeMap<Key, Pixel>;

fn parse(mut input: &str, tagged: bool) -> Result<Capture, String> {
    let mut capture = BTreeMap::new();
    while !input.is_empty() {
        let row = csv_row_preserving_whitespace(&mut input).map_err(|e| format!("invalid CSV: {e:?}"))?;
        let (mode, tag, x, y, channels) = match row.as_slice() {
            [mode, tag, x, y, channels @ ..] if tagged => (mode, tag.as_str(), x, y, channels),
            [mode, x, y, channels @ ..] if !tagged => (mode, "0", x, y, channels),
            _ => return Err(format!("invalid readback row: {row:?}")),
        };
        let number = |value: &str| {
            value
                .trim()
                .parse::<i32>()
                .map_err(|_| format!("invalid integer: {value}"))
        };
        let key = (mode.clone(), number(tag)?, number(x)?, number(y)?);
        let channels: &[String; 4] = channels
            .try_into()
            .map_err(|_| format!("invalid channel count: {key:?}"))?;
        let mut pixel = [0.0; 4];
        for (value, field) in pixel.iter_mut().zip(channels) {
            *value = field.trim().parse().map_err(|_| format!("invalid channel: {field}"))?;
        }
        if capture.insert(key.clone(), pixel).is_some() {
            return Err(format!("duplicate readback row: {key:?}"));
        }
    }
    Ok(capture)
}

fn delta(a: Pixel, b: Pixel) -> f64 {
    a.into_iter().zip(b).map(|(a, b)| (a - b).abs()).fold(0.0, f64::max)
}

fn check(capture: &mut Capture, mode: &str, tag: i32, point: (i32, i32), expected: Pixel) -> Result<Pixel, String> {
    let key = (mode.to_owned(), tag, point.0, point.1);
    let actual = capture
        .remove(&key)
        .ok_or_else(|| format!("missing readback: {key:?}"))?;
    if !actual
        .into_iter()
        .zip(expected)
        .all(|(a, b)| (a - b).abs() <= TOLERANCE)
    {
        return Err(format!("{key:?}: read {actual:?}, expected {expected:?}"));
    }
    Ok(actual)
}

fn complete(capture: Capture) -> Result<(), String> {
    if capture.is_empty() {
        Ok(())
    } else {
        Err(format!("unexpected readback keys: {:?}", capture.keys()))
    }
}

fn normalize(weights: [f64; 3]) -> [f64; 3] {
    let divided = [weights[0], weights[1] / 2.0, weights[2] / 4.0];
    let sum = divided.iter().sum::<f64>();
    divided.map(|value| value / sum)
}

fn pixel_center((x, y): (i32, i32)) -> [f64; 3] {
    // Triangle vertices in the 64x64 viewport are (8,8), (56,8), and (8,56).
    let right = (f64::from(x) - 7.5) / 48.0;
    let bottom = (f64::from(y) - 7.5) / 48.0;
    [1.0 - right - bottom, right, bottom]
}

pub fn interpolation(input: &str) -> Result<(), String> {
    let mut capture = parse(input, false)?;
    for point in POINTS {
        let weights = pixel_center(point);
        let mut pixels = Vec::new();
        for (mode, weights) in [
            ("flat", [1.0, 0.0, 0.0]),
            ("perspective", normalize(weights)),
            ("noperspective", weights),
        ] {
            let expected = if point == POINTS[3] {
                [-1.0; 4]
            } else {
                [weights[0], weights[1], weights[2], 1.0]
            };
            let pixel = check(&mut capture, mode, 0, point, expected)?;
            if point != POINTS[3] && pixels.iter().any(|&other| delta(pixel, other) <= 2.0 * TOLERANCE) {
                return Err(format!("{point:?}: {mode} did not distinguish interpolation modes"));
            }
            pixels.push(pixel);
        }
    }
    complete(capture)
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum MixedControl {
    Standard,
    SwapOutputs,
    SwapModes,
}

fn mixed_color(target: usize, point: (i32, i32), control: MixedControl) -> Pixel {
    const COLORS: [[[u8; 4]; 3]; 2] = [
        [[1, 6, 2, 7], [5, 1, 7, 2], [3, 4, 1, 5]],
        [[7, 2, 5, 1], [2, 7, 1, 6], [6, 3, 4, 3]],
    ];
    if point == POINTS[3] {
        return [-1.0; 4];
    }
    let semantic = if control == MixedControl::SwapOutputs {
        1 - target
    } else {
        target
    };
    let mut weights = pixel_center(point);
    if semantic == usize::from(control == MixedControl::SwapModes) {
        weights = normalize(weights);
    }
    std::array::from_fn(|channel| {
        weights
            .into_iter()
            .zip(COLORS[semantic])
            .map(|(weight, vertex)| weight * f64::from(vertex[channel]) / 8.0)
            .sum()
    })
}

pub fn mixed_interpolation(input: &str, control: MixedControl) -> Result<(), String> {
    let mut capture = parse(input, true)?;
    for order in ["forward", "reverse"] {
        for target in 0..2 {
            for point in POINTS {
                let pixel = check(
                    &mut capture,
                    order,
                    target as i32,
                    point,
                    mixed_color(target, point, control),
                )?;
                if point != POINTS[3]
                    && control != MixedControl::Standard
                    && delta(pixel, mixed_color(target, point, MixedControl::Standard)) <= 2.0 * TOLERANCE
                {
                    return Err(format!(
                        "{order} target {target} {point:?}: swap did not differ from standard"
                    ));
                }
            }
        }
    }
    complete(capture)
}

fn centroid_color(x: f64, y: f64, covered: f64) -> Pixel {
    let right = (x - 8.0) / 16.25;
    let blue = (y - 8.0) / 48.0;
    let [r, g, b] = normalize([1.0 - right, right - blue, blue]);
    [r * covered, g * covered, b * covered, covered]
}

pub fn centroid(input: &str, center_fallback: bool) -> Result<(), String> {
    const EDGE: (i32, i32) = (24, 24);
    let mut capture = parse(input, true)?;
    for (index, (x, y)) in SAMPLES.into_iter().enumerate() {
        for (axis, coordinate) in [("sample-x", x), ("sample-y", y)] {
            for step in (1..16).step_by(2) {
                let alpha = if coordinate < step { 0.25 } else { 0.0 };
                check(
                    &mut capture,
                    axis,
                    16 * index as i32 + step,
                    EDGE,
                    [0.0, 0.0, 0.0, alpha],
                )?;
            }
        }
    }
    for mode in ["center", "centroid"] {
        for (x, y) in [(17, 19), (21, 32)] {
            check(
                &mut capture,
                mode,
                0,
                (x, y),
                centroid_color(f64::from(x) + 0.5, f64::from(y) + 0.5, 1.0),
            )?;
        }
        check(&mut capture, mode, 0, (25, 24), [0.0; 4])?;
    }
    let center = centroid_color(24.5, 24.5, 0.25);
    // Only sample 2 is covered. Resolve averages its color with three zeros.
    let sample = centroid_color(24.125, 24.625, 0.25);
    let actual_center = check(&mut capture, "center", 0, EDGE, center)?;
    let actual_centroid = check(
        &mut capture,
        "centroid",
        0,
        EDGE,
        if center_fallback { center } else { sample },
    )?;
    if !center_fallback && delta(actual_center, actual_centroid) <= 2.0 * TOLERANCE {
        return Err("edge readback did not distinguish centroid from center".into());
    }
    complete(capture)
}

#[cfg(test)]
mod tests {
    use super::*;
    const FIXTURES: &str = include_str!("../../../../tests/fixtures/collectors/port-p08/readbacks.jsonl");

    #[test]
    fn legacy_judges() {
        let mut count = 0;
        for line in FIXTURES.lines() {
            let case: serde_json::Value = serde_json::from_str(line).unwrap();
            let input = case["input"].as_str().unwrap();
            let mode = case["mode"].as_str().unwrap();
            let result = match mode {
                "interpolation" => interpolation(input),
                "centroid" => centroid(input, false),
                "fallback" => centroid(input, true),
                "standard" => mixed_interpolation(input, MixedControl::Standard),
                "outputs" => mixed_interpolation(input, MixedControl::SwapOutputs),
                "modes" => mixed_interpolation(input, MixedControl::SwapModes),
                _ => panic!("unexpected case mode: {mode}"),
            };
            assert_eq!(result.is_ok(), case["pass"].as_bool().unwrap(), "{mode}: {result:?}");
            count += 1;
        }
        assert_eq!(count, 18);
    }
}
