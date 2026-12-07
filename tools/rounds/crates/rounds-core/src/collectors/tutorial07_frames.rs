//! Judge archived square Tutorial07 staging frames and phase-1 desktop bursts.
use super::tutorial07_bmp::{BmpError, read_rgb};
use regex::Regex;
use std::{collections::BTreeMap, sync::LazyLock};

const TOLERANCE: u8 = 1;
const BACKGROUND: [u8; 3] = [25, 25, 112];
const POINTS: [(i64, i64); 8] = [
    (80, 102),
    (110, 104),
    (80, 131),
    (110, 133),
    (16, 16),
    (175, 16),
    (16, 175),
    (175, 175),
];

fn delta(a: [u8; 3], b: [u8; 3]) -> u8 {
    a.into_iter().zip(b).map(|(x, y)| x.abs_diff(y)).max().unwrap()
}

#[derive(Debug, PartialEq, Eq)]
pub struct StagingReport {
    pub rgb_delta: BTreeMap<u8, usize>,
    pub foreground_reference: usize,
    pub foreground_actual: usize,
    pub mask_differences: usize,
}

impl StagingReport {
    pub fn passes(&self) -> bool {
        self.mask_differences == 0 && self.rgb_delta.keys().all(|&d| d <= TOLERANCE)
    }
}

pub fn staging(size: usize, reference: &[u8], actual: &[u8]) -> Result<StagingReport, BmpError> {
    if !matches!(size, 184 | 192) {
        return Err(BmpError::Format);
    }
    let reference = read_rgb(reference, (size, size))?;
    let actual = read_rgb(actual, (size, size))?;
    let mut report = StagingReport {
        rgb_delta: BTreeMap::new(),
        foreground_reference: 0,
        foreground_actual: 0,
        mask_differences: 0,
    };
    for (a, b) in reference.into_iter().zip(actual) {
        *report.rgb_delta.entry(delta(a, b)).or_default() += 1;
        report.foreground_reference += usize::from(a != BACKGROUND);
        report.foreground_actual += usize::from(b != BACKGROUND);
        report.mask_differences += usize::from((a == BACKGROUND) != (b == BACKGROUND));
    }
    Ok(report)
}

#[derive(Debug, PartialEq, Eq)]
pub enum Classification {
    InvalidOwnership,
    InvalidRead,
    InvalidOwnershipSummary,
    InvalidForeground,
    SolidWhite,
    SolidBlack,
    StaleInitialCube,
    FreshResizedCube,
    AmbiguousOrUnmatched,
}

#[derive(Debug, PartialEq, Eq)]
pub struct BurstReport {
    pub attempt: u64,
    pub classification: Classification,
    pub valid_owned: usize,
}

#[derive(Debug, PartialEq, Eq)]
pub struct DesktopReport {
    pub reference_point_rgb_deltas: [u8; 8],
    pub coordinate_pairs: Option<usize>,
    pub bursts: Vec<BurstReport>,
}

impl DesktopReport {
    pub fn passes(&self) -> bool {
        self.bursts
            .iter()
            .all(|burst| burst.classification == Classification::FreshResizedCube)
    }
}

#[derive(Default)]
struct Burst {
    foreground: Option<bool>,
    ownership: [Option<(i64, i64, bool)>; 8],
    reads: [Option<Option<u32>>; 8],
    total: Option<(i64, i64)>,
}

type Placement = (i64, i64, i64, i64);

fn record<T>(slot: &mut Option<T>, value: T) -> Result<(), String> {
    if slot.replace(value).is_some() {
        return Err("duplicate phase-1 record".into());
    }
    Ok(())
}

fn number(value: &str) -> Result<i64, String> {
    value
        .parse()
        .map_err(|_| format!("invalid observer coordinate or count: {value}"))
}

fn point(x: &str, y: &str) -> Result<usize, String> {
    let point = (number(x)?, number(y)?);
    POINTS
        .iter()
        .position(|&candidate| candidate == point)
        .ok_or_else(|| format!("unexpected phase-1 point: {point:?}"))
}

macro_rules! pattern {
    ($name:ident, $source:literal) => {
        static $name: LazyLock<Regex> = LazyLock::new(|| Regex::new($source).expect("fixed observer pattern"));
    };
}

fn parse(observer: &str) -> Result<(BTreeMap<u64, Burst>, Option<Placement>), String> {
    pattern!(
        DAMAGED,
        r"(?:^|\s)(?:try=\d+ (?:client=|point=|foreground=|owned=)|HWND=\S+ PID=\d+ monitor=|placement failed HWND=)"
    );
    pattern!(
        PLACEMENT,
        r"\AHWND=\w+ PID=\d+ monitor=\w+ \S+ client=\((-?\d+),(-?\d+)\) (\d+)x(\d+) visible=1 foreground=[01]\z"
    );
    pattern!(ATTEMPT, r"\Atry=(0|[1-9][0-9]*) (.+)\z");
    pattern!(FOREGROUND, r"\Aforeground=([01]) foregroundHWND=\w+\z");
    pattern!(
        OWNERSHIP,
        r"\Aclient=(\d+),(\d+) screen=(-?\d+),(-?\d+) hit=\w+ owned=([01]) Enter GetPixel\z"
    );
    pattern!(
        READ,
        r"\Apoint=(\d+),(\d+) observed=([0-9a-fA-F]{1,8}) expected=[0-9a-fA-F]+ valid=([01]) match=[01]\z"
    );
    pattern!(TOTAL, r"\Aowned=(\d+)/(\d+) matched=\d+/\d+\z");
    let mut bursts = BTreeMap::<u64, Burst>::new();
    let mut placement = None;
    let mut initial_seen = false;
    for line in super::split_lines(observer) {
        if let Some(payload) = line.strip_prefix("Phase=0 ").filter(|s| !s.is_empty()) {
            if payload.starts_with("HWND=") && std::mem::replace(&mut initial_seen, true) {
                return Err("duplicate phase-0 placement record".into());
            }
            continue;
        }
        let Some(payload) = line.strip_prefix("Phase=1 ").filter(|s| !s.is_empty()) else {
            if DAMAGED.is_match(line) {
                return Err("malformed phase prefix".into());
            }
            continue;
        };
        if [
            "backbuffer=",
            "foreground requested=",
            "observer ",
            "sampleReference=",
            "viewportCount=",
        ]
        .iter()
        .any(|prefix| payload.starts_with(prefix))
        {
            continue;
        }
        if payload.starts_with("HWND") {
            let p = PLACEMENT.captures(payload).ok_or("malformed phase-1 placement")?;
            record(
                &mut placement,
                (number(&p[1])?, number(&p[2])?, number(&p[3])?, number(&p[4])?),
            )?;
            continue;
        }
        let attempt = ATTEMPT.captures(payload).ok_or("malformed phase-1 record")?;
        let burst = bursts
            .entry(attempt[1].parse().map_err(|_| "invalid observer attempt")?)
            .or_default();
        let data = &attempt[2];
        if let Some(c) = FOREGROUND.captures(data) {
            record(&mut burst.foreground, &c[1] == "1")?;
        } else if let Some(c) = OWNERSHIP.captures(data) {
            record(
                &mut burst.ownership[point(&c[1], &c[2])?],
                (number(&c[3])?, number(&c[4])?, &c[5] == "1"),
            )?;
        } else if let Some(c) = READ.captures(data) {
            let value = (&c[4] == "1").then(|| u32::from_str_radix(&c[3], 16).expect("checked observed color"));
            record(&mut burst.reads[point(&c[1], &c[2])?], value)?;
        } else if let Some(c) = TOTAL.captures(data) {
            record(&mut burst.total, (number(&c[1])?, number(&c[2])?))?;
        } else {
            return Err(format!("malformed phase-1 sample in burst {}", &attempt[1]));
        }
    }
    if bursts.is_empty() {
        return Err("no phase-1 bursts".into());
    }
    Ok((bursts, placement))
}

fn classify(burst: Burst, initial: [[u8; 3]; 8], resized: [[u8; 3]; 8]) -> (Classification, usize) {
    use Classification::*;
    let owned = burst.ownership.map(|sample| sample.is_some_and(|(_, _, yes)| yes));
    let samples = std::array::from_fn::<_, 8, _>(|i| {
        let value = burst.reads[i].flatten()?;
        (owned[i] && value <= 0xff_ffff).then(|| {
            let [r, g, b, _] = value.to_le_bytes();
            [r, g, b]
        })
    });
    let count = samples.iter().flatten().count();
    let label = if owned.contains(&false) {
        InvalidOwnership
    } else if count != POINTS.len() {
        InvalidRead
    } else if burst.total != Some((8, 8)) {
        InvalidOwnershipSummary
    } else if burst.foreground != Some(true) {
        InvalidForeground
    } else if samples == [Some([255; 3]); 8] {
        SolidWhite
    } else if samples == [Some([0; 3]); 8] {
        SolidBlack
    } else {
        let matches = |reference: [[u8; 3]; 8]| {
            samples
                .into_iter()
                .flatten()
                .zip(reference)
                .all(|(a, b)| delta(a, b) <= TOLERANCE)
        };
        match (matches(initial), matches(resized)) {
            (true, false) => StaleInitialCube,
            (false, true) => FreshResizedCube,
            _ => AmbiguousOrUnmatched,
        }
    };
    (label, count)
}

pub fn desktop(initial: &[u8], resized: &[u8], observer: &str) -> Result<DesktopReport, String> {
    let initial = read_rgb(initial, (192, 192)).map_err(|e| format!("initial frame: {e:?}"))?;
    let resized = read_rgb(resized, (184, 184)).map_err(|e| format!("resized frame: {e:?}"))?;
    let initial = POINTS.map(|(x, y)| initial[y as usize * 192 + x as usize]);
    let resized = POINTS.map(|(x, y)| resized[y as usize * 184 + x as usize]);
    let mut separations = std::array::from_fn(|i| delta(initial[i], resized[i]));
    separations.sort_unstable();
    if separations[7] <= 2 * TOLERANCE {
        return Err("reference colors cannot separate initial and resized frames".into());
    }
    let (bursts, placement) = parse(observer)?;
    let mut coordinate_pairs = placement.map(|_| 0);
    let mut reports = Vec::new();
    for (attempt, burst) in bursts {
        if let Some((origin_x, origin_y, width, height)) = placement {
            for ((x, y), sample) in POINTS.into_iter().zip(burst.ownership) {
                if let Some((sx, sy, _)) = sample {
                    if x >= width
                        || y >= height
                        || origin_x.checked_add(x) != Some(sx)
                        || origin_y.checked_add(y) != Some(sy)
                    {
                        return Err(format!("burst {attempt}: invalid screen coordinates for {x},{y}"));
                    }
                    *coordinate_pairs.as_mut().expect("placement exists") += 1;
                }
            }
        }
        let (classification, valid_owned) = classify(burst, initial, resized);
        reports.push(BurstReport {
            attempt,
            classification,
            valid_owned,
        });
    }
    Ok(DesktopReport {
        reference_point_rgb_deltas: separations,
        coordinate_pairs,
        bursts: reports,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    fn bmp(size: usize, [r, g, b]: [u8; 3]) -> Vec<u8> {
        let mut bytes = vec![0; 54];
        bytes[..2].copy_from_slice(b"BM");
        bytes[2..6].copy_from_slice(&((54 + 4 * size * size) as u32).to_le_bytes());
        bytes[10..14].copy_from_slice(&54_u32.to_le_bytes());
        bytes[14..18].copy_from_slice(&40_u32.to_le_bytes());
        bytes[18..22].copy_from_slice(&(size as i32).to_le_bytes());
        bytes[22..26].copy_from_slice(&(-(size as i32)).to_le_bytes());
        bytes[26..28].copy_from_slice(&1_u16.to_le_bytes());
        bytes[28..30].copy_from_slice(&32_u16.to_le_bytes());
        bytes.extend([b, g, r, 255].repeat(size * size));
        bytes
    }

    #[test]
    fn legacy_desktop_classifications() {
        for line in include_str!("../../../../tests/fixtures/collectors/port-p08/tutorial07.jsonl").lines() {
            let case: serde_json::Value = serde_json::from_str(line).unwrap();
            let report = desktop(
                &bmp(192, [61, 72, 83]),
                &bmp(184, [19, 28, 37]),
                case["observer"].as_str().unwrap(),
            );
            if let Some(label) = case["classification"].as_str() {
                let report = report.unwrap();
                assert_eq!(format!("{:?}", report.bursts[0].classification), label);
                assert_eq!(report.passes(), case["pass"].as_bool().unwrap());
            } else {
                assert!(report.is_err(), "{report:?}");
            }
        }
    }

    #[test]
    fn staging_tolerance_mask_and_top_down() {
        let clear = bmp(184, BACKGROUND);
        let mut actual = clear.clone();
        assert!(staging(184, &clear, &actual).unwrap().passes());
        actual[54] ^= 1;
        let report = staging(184, &clear, &actual).unwrap();
        assert_eq!(report.mask_differences, 1);
        assert!(!report.passes());
        actual[22..26].copy_from_slice(&184_i32.to_le_bytes());
        assert_eq!(staging(184, &clear, &actual), Err(BmpError::Format));
    }
}
