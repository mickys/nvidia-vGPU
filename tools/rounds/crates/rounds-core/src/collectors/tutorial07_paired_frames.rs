//! Validate Tutorial07 paired staging and desktop captures offline.
use regex::{Captures, Regex};
use serde::Serialize;
use sha2::{Digest, Sha256};
use std::{collections::BTreeSet, sync::LazyLock};

const SOURCE: (usize, usize) = (734, 501);
const RESIZED: (usize, usize) = (634, 451);
const TOLERANCE: u8 = 1;
const CLEAR: [u8; 3] = [25, 25, 112];

macro_rules! pattern {
    ($name:ident, $source:literal) => {
        static $name: LazyLock<Regex> = LazyLock::new(|| Regex::new($source).expect("fixed capture record pattern"));
    };
}
pattern!(
    OWNER,
    r"\AOwner PCI=10de:26b1 LUID=([0-9a-fA-F]{8}:[0-9a-fA-F]{8}) \\\\.\\DISPLAY2 HMONITOR=([0-9a-fA-F]+) rect=\((-?\d+),(-?\d+)\)-\((-?\d+),(-?\d+)\)\z"
);
pattern!(
    ADAPTER,
    r"\AAdapter=.+ Vendor=10de Device=26b1 Feature=([0-9a-fA-F]+) LUID=([0-9a-fA-F]{8}:[0-9a-fA-F]{8})\z"
);
pattern!(
    BEGIN,
    r"\APair begin phase=([01]) HWND=([0-9a-fA-F]+) elapsed_tick_ms=\d+\z"
);
pattern!(END, r"\APair complete phase=([01]) HWND=([0-9a-fA-F]+)\z");
pattern!(RESIZE, r"\AWindowResize=1 Client=634x451 Frame=\d+\z");
pattern!(
    STAGING,
    r"\AStaging phase=([01]) identity=([0-9a-fA-F]+) size=734x501 format=28 samples=1\z"
);
pattern!(WRITE, r"\AStaging\.Write ok=1 elapsedMs=\d+\z");
pattern!(
    PLACEMENT,
    r"\APlacement pass=1 HWND=([0-9a-fA-F]+) HMONITOR=(\S+) client=(-?\d+,-?\d+) (\d+x\d+) .*inside=1 visible=1 foreground=[01] owned=9/9\z"
);
pattern!(RUNTIME_RESIZE, r"(?i)resize_?buffers");

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Mode {
    Software,
    NativeDisplay2,
    NativeDisplay2Visible,
}

impl Mode {
    pub fn from_display2_flags(native: bool, visible: bool) -> Result<Self, Error> {
        match (native, visible) {
            (false, false) => Ok(Self::Software),
            (true, false) => Ok(Self::NativeDisplay2),
            (false, true) => Ok(Self::NativeDisplay2Visible),
            (true, true) => Err(Error::ConflictingModes),
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize)]
pub enum Frame {
    BeforeSource,
    BeforeClient,
    AfterSource,
    AfterClient,
}

const FRAMES: [Frame; 4] = [
    Frame::BeforeSource,
    Frame::BeforeClient,
    Frame::AfterSource,
    Frame::AfterClient,
];

#[derive(Debug, PartialEq, Eq)]
pub enum Error {
    ConflictingModes,
    CaptureCount,
    Exit { occluded: usize },
    Runtime,
    Record(&'static str),
    Display2Mapping,
    PairOrder,
    PhaseWindow,
    SaveOrder,
    MarkerOrder,
    BitBltPlacement,
    CaptureMonitor,
    OutputBounds,
    ResizePlacement,
    MissingFrame(Frame),
    BmpSize(Frame),
    BmpFormat(Frame),
    Uniform(Frame),
    InitialPixels,
    StaticSource,
    ResizedPixels,
    Ambiguous(Vec<Prediction>),
    Replicate { index: usize, frame: Frame },
}

pub struct Capture<'a> {
    pub app_stdout: &'a str,
    pub app_exit: &'a str,
    pub runtime_log: Option<&'a str>,
    pub before_source: Option<&'a [u8]>,
    pub before_client: Option<&'a [u8]>,
    pub after_source: Option<&'a [u8]>,
    pub after_client: Option<&'a [u8]>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize)]
pub enum Prediction {
    FreshStretch,
    FreshCrop,
    StaleStretch,
    StaleUnchanged,
}

const PREDICTIONS: [Prediction; 4] = [
    Prediction::FreshStretch,
    Prediction::FreshCrop,
    Prediction::StaleStretch,
    Prediction::StaleUnchanged,
];

#[derive(Debug, PartialEq, Serialize)]
pub struct Difference {
    pub pixels: usize,
    pub changed_pixels: usize,
    pub channels_outside_tolerance: usize,
    pub max: u8,
    pub mae: f64,
}

#[derive(Debug, PartialEq, Eq, Serialize)]
pub struct ImageSummary {
    pub frame: Frame,
    pub width: usize,
    pub height: usize,
    pub rgb_sha256: String,
    pub midnight_blue: Option<usize>,
    pub distinct_rgb: Option<usize>,
    pub uniform: Option<[u8; 3]>,
}

#[derive(Debug, PartialEq, Eq, Serialize)]
pub struct Placement<'a> {
    pub buffer_identity: &'a str,
    pub monitor: &'a str,
    pub origin: &'a str,
}

#[derive(Debug, PartialEq, Eq, Serialize)]
pub struct Display2<'a> {
    pub luid: &'a str,
    pub monitor: u64,
    pub feature: &'a str,
    pub rect: [i64; 4],
}

#[derive(Debug, PartialEq, Serialize)]
pub struct Report<'a> {
    pub hwnd: &'a str,
    pub placement: Placement<'a>,
    pub display2: Option<Display2<'a>>,
    pub images: [ImageSummary; 4],
    pub initial: Difference,
    pub motion: Difference,
    pub source_clear_mask_change: Option<usize>,
    pub resized: [(Prediction, Difference); 4],
    pub stretched_predictions: Difference,
    pub visible_pixels_pass: bool,
}

fn records<'a, const N: usize>(
    lines: &[&'a str],
    prefix: &'static str,
    pattern: &Regex,
) -> Result<[(usize, Captures<'a>); N], Error> {
    let mut found = lines.iter().enumerate().filter(|(_, line)| line.starts_with(prefix));
    let mut next_record = || {
        let (index, line) = found.next().ok_or(Error::Record(prefix))?;
        Ok((index, pattern.captures(line).ok_or(Error::Record(prefix))?))
    };
    let mut result = Vec::with_capacity(N);
    for _ in 0..N {
        result.push(next_record()?);
    }
    if found.next().is_some() {
        return Err(Error::Record(prefix));
    }
    result.try_into().map_err(|_| Error::Record(prefix))
}

fn literal_record(lines: &[&str], prefix: &'static str, expected: &str) -> Result<usize, Error> {
    let mut matches = lines.iter().enumerate().filter(|(_, line)| line.starts_with(prefix));
    let (index, line) = matches.next().ok_or(Error::Record(prefix))?;
    if *line != expected || matches.next().is_some() {
        return Err(Error::Record(prefix));
    }
    Ok(index)
}

fn field<'a>(record: &Captures<'a>, index: usize) -> &'a str {
    record.get(index).map_or("", |matched| matched.as_str())
}

fn display2_mapping<'a>(lines: &[&'a str]) -> Result<Display2<'a>, Error> {
    let [(owner_index, owner)] = records(lines, "Owner PCI=", &OWNER)?;
    let [(adapter_index, adapter)] = records(lines, "Adapter=", &ADAPTER)?;
    let luid = field(&owner, 1);
    let monitor = u64::from_str_radix(field(&owner, 2), 16).map_err(|_| Error::Display2Mapping)?;
    if owner_index >= adapter_index || monitor == 0 || !luid.eq_ignore_ascii_case(field(&adapter, 2)) {
        return Err(Error::Display2Mapping);
    }
    let mut rect = [0; 4];
    for (index, coordinate) in rect.iter_mut().enumerate() {
        *coordinate = field(&owner, index + 3).parse().map_err(|_| Error::Display2Mapping)?;
    }
    Ok(Display2 {
        luid,
        monitor,
        feature: field(&adapter, 1),
        rect,
    })
}

fn verify_pair<'a>(
    lines: &[&'a str],
    phase: &str,
    hwnd: &str,
    dimensions: &str,
    capture_results: bool,
) -> Result<Placement<'a>, Error> {
    let get_buffer = literal_record(lines, "Staging.GetBuffer=", "Staging.GetBuffer=0x00000000")?;
    let [(staging, identity)] = records(lines, "Staging phase=", &STAGING)?;
    if field(&identity, 1) != phase {
        return Err(Error::Record("Staging phase="));
    }
    let [(write, _)] = records(lines, "Staging.Write", &WRITE)?;
    let present = literal_record(lines, "Present=", "Present=0x00000000")?;
    let flush = literal_record(lines, "Pair.DwmFlush=", "Pair.DwmFlush=0x00000000")?;
    let [(before, first), (after, last)] = records(lines, "Placement ", &PLACEMENT)?;
    for placement in [&first, &last] {
        if field(placement, 1) != hwnd || field(placement, 4) != dimensions {
            return Err(Error::Record("Placement "));
        }
    }
    let capture = literal_record(lines, "Enter Pair.DesktopCapture", "Enter Pair.DesktopCapture")?;
    if capture_results {
        let saved = literal_record(
            lines,
            "Pair.DesktopCapture returned",
            "Pair.DesktopCapture returned saved=1",
        )?;
        if !(capture < saved && saved < after) {
            return Err(Error::SaveOrder);
        }
    }
    if ![get_buffer, staging, write, present, flush, before, capture, after].is_sorted() {
        return Err(Error::MarkerOrder);
    }
    let monitor = field(&first, 2);
    let origin = field(&first, 3);
    if monitor != field(&last, 2) || origin != field(&last, 3) {
        return Err(Error::BitBltPlacement);
    }
    Ok(Placement {
        buffer_identity: field(&identity, 2),
        monitor,
        origin,
    })
}

fn verify_bounds(placement: &Placement<'_>, output: &Display2<'_>, size: (i64, i64)) -> Result<(), Error> {
    if !placement.monitor.bytes().all(|b| b.is_ascii_hexdigit())
        || u64::from_str_radix(placement.monitor, 16).ok() != Some(output.monitor)
    {
        return Err(Error::CaptureMonitor);
    }
    let (x, y) = placement.origin.split_once(',').ok_or(Error::OutputBounds)?;
    let x = x.parse::<i64>().map_err(|_| Error::OutputBounds)?;
    let y = y.parse::<i64>().map_err(|_| Error::OutputBounds)?;
    let [left, top, right, bottom] = output.rect;
    if x < left
        || y < top
        || x.checked_add(size.0).is_none_or(|edge| edge > right)
        || y.checked_add(size.1).is_none_or(|edge| edge > bottom)
    {
        return Err(Error::OutputBounds);
    }
    Ok(())
}

type LogReport<'a> = (&'a str, Placement<'a>, Option<Display2<'a>>);

fn verify_log<'a>(capture: &Capture<'a>, mode: Mode) -> Result<LogReport<'a>, Error> {
    let lines: Vec<_> = super::split_lines(capture.app_stdout).collect();
    if capture.app_exit.trim() != "0" {
        return Err(Error::Exit {
            occluded: lines
                .iter()
                .filter(|line| line.eq_ignore_ascii_case("present=0x087a0001"))
                .count(),
        });
    }
    let display2 = if mode == Mode::Software {
        if !capture
            .runtime_log
            .is_some_and(|log| log.contains("GL_RENDERER: \"llvmpipe") && !RUNTIME_RESIZE.is_match(log))
        {
            return Err(Error::Runtime);
        }
        None
    } else {
        Some(display2_mapping(&lines)?)
    };
    let [(begin0, first), (begin1, second)] = records(&lines, "Pair begin ", &BEGIN)?;
    let [(end0, first_end), (end1, second_end)] = records(&lines, "Pair complete ", &END)?;
    let [(resize, _)] = records(&lines, "WindowResize=", &RESIZE)?;
    let final_index = literal_record(
        &lines,
        "FinalDeviceRemovedReason=",
        "FinalDeviceRemovedReason=0x00000000",
    )?;
    if !(begin0 < end0 && end0 < resize && resize < begin1 && begin1 < end1 && end1 < final_index) {
        return Err(Error::PairOrder);
    }
    let capture_results = lines
        .iter()
        .any(|line| line.starts_with("Pair.DesktopCapture returned") || *line == "Enter Pair.PostCapturePlacement");
    if capture_results {
        let saved: Vec<_> = lines
            .iter()
            .copied()
            .filter(|line| line.starts_with("Pair.DesktopCapture returned"))
            .collect();
        if saved
            != [
                "Pair.DesktopCapture returned saved=1",
                "Pair.DesktopCapture returned saved=1",
            ]
        {
            return Err(Error::Record("Pair.DesktopCapture returned"));
        }
    }
    let hwnd = field(&first, 2);
    let mut placements = Vec::with_capacity(2);
    for (phase, begin, end, begin_record, end_record, dimensions, size) in [
        ("0", begin0, end0, first, first_end, "734x501", (734, 501)),
        ("1", begin1, end1, second, second_end, "634x451", (634, 451)),
    ] {
        if [begin_record, end_record]
            .iter()
            .any(|record| field(record, 1) != phase || field(record, 2) != hwnd)
        {
            return Err(Error::PhaseWindow);
        }
        let placement = verify_pair(&lines[begin + 1..end], phase, hwnd, dimensions, capture_results)?;
        if let Some(output) = &display2 {
            verify_bounds(&placement, output, size)?;
        }
        placements.push(placement);
    }
    let [first, second]: [Placement<'_>; 2] = placements.try_into().map_err(|_| Error::PairOrder)?;
    if first != second {
        return Err(Error::ResizePlacement);
    }
    Ok((hwnd, first, display2))
}

type Rgb = Vec<[u8; 3]>;

fn load(data: Option<&[u8]>, frame: Frame, size: (usize, usize)) -> Result<Rgb, Error> {
    let data = data.ok_or(Error::MissingFrame(frame))?;
    let (width, height) = size;
    // Dimensions come exclusively from the two fixed producer formats.
    let bytes = 54 + 4 * width * height;
    if data.len() != bytes || !data.starts_with(b"BM") {
        return Err(Error::BmpSize(frame));
    }
    if data[2..6] != (bytes as u32).to_le_bytes()
        || data[10..14] != 54u32.to_le_bytes()
        || data[14..18] != 40u32.to_le_bytes()
        || data[18..22] != (width as i32).to_le_bytes()
        || data[22..26] != (-(height as i32)).to_le_bytes()
        || data[26..28] != 1u16.to_le_bytes()
        || data[28..30] != 32u16.to_le_bytes()
        || data[30..34] != [0; 4]
    {
        return Err(Error::BmpFormat(frame));
    }
    Ok(data[54..]
        .as_chunks::<4>()
        .0
        .iter()
        .map(|p| [p[2], p[1], p[0]])
        .collect())
}

fn crop(source: &[[u8; 3]]) -> Rgb {
    source
        .as_chunks::<{ SOURCE.0 }>()
        .0
        .iter()
        .take(RESIZED.1)
        .flat_map(|row| row[..RESIZED.0].iter().copied())
        .collect()
}

fn weights(source: usize, target: usize) -> impl Iterator<Item = (usize, usize, f64)> {
    (0..target).map(move |point| {
        let position = ((point as f64 + 0.5) * source as f64 / target as f64 - 0.5).clamp(0.0, (source - 1) as f64);
        let base = position as usize;
        (base, (base + 1).min(source - 1), position - base as f64)
    })
}

fn stretch(source: &[[u8; 3]]) -> Rgb {
    // All coordinates derive from fixed dimensions and a validated source BMP.
    let columns: Vec<_> = weights(SOURCE.0, RESIZED.0).collect();
    let mut result = Vec::with_capacity(RESIZED.0 * RESIZED.1);
    for (y0, y1, dy) in weights(SOURCE.1, RESIZED.1) {
        for &(x0, x1, dx) in &columns {
            let [p00, p01, p10, p11] = [
                source[y0 * SOURCE.0 + x0],
                source[y0 * SOURCE.0 + x1],
                source[y1 * SOURCE.0 + x0],
                source[y1 * SOURCE.0 + x1],
            ];
            result.push(std::array::from_fn(|channel| {
                let a = f64::from(p00[channel]) * (1.0 - dx) + f64::from(p01[channel]) * dx;
                let b = f64::from(p10[channel]) * (1.0 - dx) + f64::from(p11[channel]) * dx;
                (a * (1.0 - dy) + b * dy + 0.5) as u8
            }));
        }
    }
    result
}

fn compare(actual: &[[u8; 3]], prediction: &[[u8; 3]]) -> Difference {
    // Each image has at most 734 * 501 pixels. The sum fits in u32.
    let mut maximum = 0;
    let mut sum = 0u32;
    let mut changed_pixels = 0;
    let mut channels_outside_tolerance = 0;
    for (a, b) in actual.iter().zip(prediction) {
        let delta = std::array::from_fn::<_, 3, _>(|channel| a[channel].abs_diff(b[channel]));
        changed_pixels += usize::from(delta != [0; 3]);
        for error in delta {
            maximum = maximum.max(error);
            sum += u32::from(error);
            channels_outside_tolerance += usize::from(error > TOLERANCE);
        }
    }
    Difference {
        pixels: actual.len(),
        changed_pixels,
        channels_outside_tolerance,
        max: maximum,
        mae: f64::from(sum) / (actual.len() * 3) as f64,
    }
}

fn uniform(rgb: &[[u8; 3]]) -> Option<[u8; 3]> {
    rgb.first()
        .copied()
        .filter(|color| rgb.iter().all(|pixel| pixel == color))
}

fn describe(frame: Frame, rgb: &[[u8; 3]], native: bool) -> ImageSummary {
    let (width, height) = if frame == Frame::AfterClient { RESIZED } else { SOURCE };
    ImageSummary {
        frame,
        width,
        height,
        rgb_sha256: format!("{:x}", Sha256::digest(rgb.as_flattened())),
        midnight_blue: native.then(|| rgb.iter().filter(|&&pixel| pixel == CLEAR).count()),
        distinct_rgb: native.then(|| rgb.iter().collect::<BTreeSet<_>>().len()),
        uniform: uniform(rgb),
    }
}

fn analyze<'a>(capture: &Capture<'a>, mode: Mode) -> Result<(Report<'a>, [Rgb; 4]), Error> {
    let (hwnd, placement, display2) = verify_log(capture, mode)?;
    let images = [
        load(capture.before_source, Frame::BeforeSource, SOURCE)?,
        load(capture.before_client, Frame::BeforeClient, SOURCE)?,
        load(capture.after_source, Frame::AfterSource, SOURCE)?,
        load(capture.after_client, Frame::AfterClient, RESIZED)?,
    ];
    let [before_source, before_client, after_source, after_client] = &images;
    if mode == Mode::Software {
        for (frame, rgb) in [(Frame::BeforeSource, before_source), (Frame::AfterSource, after_source)] {
            if uniform(rgb).is_some() {
                return Err(Error::Uniform(frame));
            }
        }
    } else if mode == Mode::NativeDisplay2Visible {
        for (frame, rgb) in FRAMES.into_iter().zip(&images) {
            if uniform(rgb).is_some() {
                return Err(Error::Uniform(frame));
            }
        }
    }
    let initial = compare(before_client, before_source);
    let motion = compare(after_source, before_source);
    if mode == Mode::NativeDisplay2Visible && motion.max <= TOLERANCE {
        return Err(Error::StaticSource);
    }
    if mode != Mode::NativeDisplay2 && initial.max > TOLERANCE {
        return Err(Error::InitialPixels);
    }
    if mode == Mode::Software && motion.max <= TOLERANCE {
        return Err(Error::StaticSource);
    }

    let predictions = [
        stretch(after_source),
        crop(after_source),
        stretch(before_source),
        crop(before_client),
    ];
    let resized = std::array::from_fn(|index| (PREDICTIONS[index], compare(after_client, &predictions[index])));
    let fresh = &resized[0].1;
    if mode != Mode::NativeDisplay2 {
        if fresh.max > TOLERANCE {
            return Err(Error::ResizedPixels);
        }
        let reference = if mode == Mode::NativeDisplay2Visible {
            fresh.mae
        } else {
            0.0
        };
        let ambiguous: Vec<_> = resized[1..]
            .iter()
            .filter_map(|(prediction, difference)| (difference.mae - reference <= 1.0).then_some(*prediction))
            .collect();
        if !ambiguous.is_empty() {
            return Err(Error::Ambiguous(ambiguous));
        }
    }
    let native = mode != Mode::Software;
    let report = Report {
        hwnd,
        placement,
        display2,
        images: std::array::from_fn(|index| describe(FRAMES[index], &images[index], native)),
        initial,
        motion,
        source_clear_mask_change: native.then(|| {
            before_source
                .iter()
                .zip(after_source)
                .filter(|(a, b)| (**a == CLEAR) != (**b == CLEAR))
                .count()
        }),
        resized,
        stretched_predictions: compare(&predictions[0], &predictions[2]),
        visible_pixels_pass: mode == Mode::NativeDisplay2Visible,
    };
    Ok((report, images))
}

/// Measure native captures or verify a software/visible capture verdict.
pub fn collect<'a>(captures: &[Capture<'a>], mode: Mode) -> Result<Vec<Report<'a>>, Error> {
    if captures.is_empty() || (mode != Mode::Software && captures.len() != 1) {
        return Err(Error::CaptureCount);
    }
    let mut reference = None;
    let mut reports = Vec::new();
    for (index, capture) in captures.iter().enumerate() {
        let (report, images) = analyze(capture, mode)?;
        if let Some(reference) = &reference {
            for ((frame, actual), expected) in FRAMES.into_iter().zip(&images).zip(reference) {
                if actual != expected {
                    return Err(Error::Replicate { index, frame });
                }
            }
        } else {
            reference = Some(images);
        }
        reports.push(report);
    }
    Ok(reports)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::collectors::tests::named_cases;

    macro_rules! fixture {
        ($name:literal) => {
            include_str!(concat!(
                "../../../../tests/fixtures/collectors/tutorial07_paired_frames/",
                $name
            ))
        };
    }

    fn source(phase: usize) -> Rgb {
        (0..SOURCE.1)
            .flat_map(|y| {
                (0..SOURCE.0).map(move |x| {
                    [
                        (x / 17 * 37 + phase * 93) as u8,
                        (y / 13 * 49 + phase * 51) as u8,
                        ((x + y) / 19 * 71 + phase * 23) as u8,
                    ]
                })
            })
            .collect()
    }

    fn bmp(rgb: &[[u8; 3]], (width, height): (usize, usize)) -> Vec<u8> {
        let bytes = 54 + 4 * width * height;
        let mut data = vec![0; 54];
        data[..2].copy_from_slice(b"BM");
        data[2..6].copy_from_slice(&(bytes as u32).to_le_bytes());
        data[10..14].copy_from_slice(&54u32.to_le_bytes());
        data[14..18].copy_from_slice(&40u32.to_le_bytes());
        data[18..22].copy_from_slice(&(width as i32).to_le_bytes());
        data[22..26].copy_from_slice(&(-(height as i32)).to_le_bytes());
        data[26..28].copy_from_slice(&1u16.to_le_bytes());
        data[28..30].copy_from_slice(&32u16.to_le_bytes());
        data.extend(rgb.iter().flat_map(|&[r, g, b]| [b, g, r, 255]));
        data
    }

    #[derive(Clone)]
    struct Fixture {
        stdout: String,
        exit: &'static str,
        runtime: Option<&'static str>,
        frames: [Option<Vec<u8>>; 4],
    }

    impl Fixture {
        fn software() -> Self {
            let b0 = source(0);
            let b1 = source(1);
            let initial = bmp(&b0, SOURCE);
            Self {
                stdout: fixture!("app.stdout").to_owned(),
                exit: "0\n",
                runtime: Some(fixture!("runtime.log")),
                frames: [
                    Some(initial.clone()),
                    Some(initial),
                    Some(bmp(&b1, SOURCE)),
                    Some(bmp(&stretch(&b1), RESIZED)),
                ],
            }
        }

        fn native() -> Self {
            let mut fixture = Self::software();
            fixture.stdout = fixture
                .stdout
                .replace(
                    "Owner PCI=fixture",
                    r"Owner PCI=10de:26b1 LUID=00000000:00006b20 \\.\DISPLAY2 HMONITOR=2 rect=(1280,0)-(2080,600)",
                )
                .replace(
                    "Adapter=fixture",
                    "Adapter=fixture Vendor=10de Device=26b1 Feature=a100 LUID=00000000:00006b20",
                )
                .replace("HMONITOR=1 client=33,", "HMONITOR=2 client=1313,");
            fixture.runtime = None;
            fixture
        }

        fn capture(&self) -> Capture<'_> {
            let [before_source, before_client, after_source, after_client] =
                self.frames.each_ref().map(Option::as_deref);
            Capture {
                app_stdout: &self.stdout,
                app_exit: self.exit,
                runtime_log: self.runtime,
                before_source,
                before_client,
                after_source,
                after_client,
            }
        }

        fn phase_one(&mut self, old: &str, new: &str) {
            let start = self.stdout.find("Pair begin phase=1").unwrap();
            let phase = self.stdout.split_off(start);
            assert!(phase.contains(old));
            self.stdout.push_str(&phase.replacen(old, new, 1));
        }

        fn stale(&mut self, stretched: bool) {
            let rgb = source(0);
            let predicted = if stretched { stretch(&rgb) } else { crop(&rgb) };
            self.frames[3] = Some(bmp(&predicted, RESIZED));
        }

        fn blank(&mut self, frame: usize) {
            self.frames[frame].as_mut().unwrap()[54..].fill(0);
        }

        fn one_code(&mut self) {
            self.frames[1].as_mut().unwrap()[54] ^= 1;
        }

        fn ambiguous(&mut self) {
            for (phase, value) in [32, 64].into_iter().enumerate() {
                let rgb: Rgb = (0..SOURCE.0 * SOURCE.1)
                    .map(|p| [value + if p % SOURCE.0 >= SOURCE.0 - 10 { 8 } else { 0 }; 3])
                    .collect();
                let (client, size) = if phase == 0 {
                    (rgb.clone(), SOURCE)
                } else {
                    (stretch(&rgb), RESIZED)
                };
                self.frames[phase * 2] = Some(bmp(&rgb, SOURCE));
                self.frames[phase * 2 + 1] = Some(bmp(&client, size));
            }
        }
    }

    fn expect_legacy(label: &str, exit: u8, native: bool) {
        let record = if native {
            format!("display2 fixture {label}: exit {exit}")
        } else {
            format!("{label}: {}", if exit == 0 { "ACCEPT" } else { "REJECT" })
        };
        assert!(fixture!("cases.txt").lines().any(|line| line == record), "{record}");
    }

    fn software_replay(name: &str) {
        let label = name.replace('_', "-");
        let mut input = Fixture::software();
        let second = input.clone();
        let expected = match name {
            "intact_replicates" => {
                let reports = collect(&[input.capture(), second.capture()], Mode::Software).unwrap();
                assert_eq!(reports[0], reports[1]);
                let report = &reports[0];
                let golden = fixture!("software-output.txt");
                let names = ["before-source", "before-client", "after-source", "after-client"];
                for (image, name) in report.images.iter().zip(names) {
                    let line = format!(
                        "{name}.bmp: {}x{} RGB SHA256={}",
                        image.width, image.height, image.rgb_sha256
                    );
                    assert!(golden.lines().any(|record| record == line), "{line}");
                }
                let differences = [
                    ("initial client vs initial source", &report.initial),
                    ("source pose change", &report.motion),
                    ("resized client vs fresh stretch", &report.resized[0].1),
                    ("resized client vs fresh crop", &report.resized[1].1),
                    ("resized client vs stale stretch", &report.resized[2].1),
                    ("resized client vs stale unchanged", &report.resized[3].1),
                    ("fresh vs stale stretched predictions", &report.stretched_predictions),
                ];
                for (label, diff) in differences {
                    let line = format!(
                        "{label}: changed_pixels={}/{} channels_gt1={}/{} MAE={:.6} max={}",
                        diff.changed_pixels,
                        diff.pixels,
                        diff.channels_outside_tolerance,
                        diff.pixels * 3,
                        diff.mae,
                        diff.max
                    );
                    assert!(golden.lines().any(|record| record == line), "{line}");
                }
                expect_legacy(&label, 0, false);
                return;
            }
            "stale_stretched" => {
                input.stale(true);
                Error::ResizedPixels
            }
            "stale_same_origin" => {
                input.stale(false);
                Error::ResizedPixels
            }
            "wrong_phase_source" => {
                input.frames[2] = input.frames[0].clone();
                Error::StaticSource
            }
            "blank_client" => {
                input.blank(3);
                Error::ResizedPixels
            }
            "blank_initial_pair" => {
                input.blank(0);
                input.blank(1);
                Error::Uniform(Frame::BeforeSource)
            }
            "missing_client" => {
                input.frames[3] = None;
                Error::MissingFrame(Frame::AfterClient)
            }
            "truncated_client" => {
                let bytes = input.frames[3].as_mut().unwrap();
                bytes.truncate(bytes.len() - 4);
                Error::BmpSize(Frame::AfterClient)
            }
            "contradictory_desktop_save" => {
                input.phase_one(
                    "Enter Pair.DesktopCapture\n",
                    "Enter Pair.DesktopCapture\nPair.DesktopCapture returned saved=0\n",
                );
                Error::Record("Pair.DesktopCapture returned")
            }
            "missing_stage_write" => {
                input.phase_one("Staging.Write ok=1 elapsedMs=1\n", "");
                Error::Record("Staging.Write")
            }
            "occluded_between_hit_points" => {
                let bitmap = input.frames[3].as_mut().unwrap();
                for y in 190..206 {
                    let start = 54 + 4 * (y * RESIZED.0 + 210);
                    bitmap[start..start + 64].fill(0);
                }
                Error::ResizedPixels
            }
            "failed_post_ownership" => {
                let last = input.stdout.rfind("owned=9/9").unwrap();
                input.stdout.replace_range(last..last + 9, "owned=8/9");
                Error::Record("Placement ")
            }
            "wrong_post_owner" => {
                input.phase_one(
                    "Enter Pair.DesktopCapture\nPlacement pass=1 HWND=ab",
                    "Enter Pair.DesktopCapture\nPlacement pass=1 HWND=1",
                );
                Error::Record("Placement ")
            }
            "shifted_origin" => {
                input.phase_one("client=33,59", "client=34,59");
                Error::BitBltPlacement
            }
            "wrong_phase_begin_hwnd" => {
                input.phase_one("Pair begin phase=1 HWND=ab", "Pair begin phase=1 HWND=1");
                Error::PhaseWindow
            }
            "wrong_staging_phase" => {
                input.phase_one("Staging phase=1", "Staging phase=0");
                Error::Record("Staging phase=")
            }
            "unbracketed_capture" => {
                let start = input.stdout.rfind("Pair begin phase=1").unwrap();
                let (placement, capture) = input.stdout[start..].split_once("Enter Pair.DesktopCapture\n").unwrap();
                let last = placement.rfind("Placement ").unwrap();
                let swapped = format!(
                    "{}Enter Pair.DesktopCapture\n{}{capture}",
                    &placement[..last],
                    &placement[last..]
                );
                input.stdout.replace_range(start.., &swapped);
                Error::MarkerOrder
            }
            "one_code_single_capture" => {
                input.one_code();
                assert!(collect(&[input.capture()], Mode::Software).is_ok());
                expect_legacy(&label, 0, false);
                return;
            }
            "one_code_replicate_difference" => {
                input.one_code();
                assert_eq!(
                    collect(&[second.capture(), input.capture()], Mode::Software),
                    Err(Error::Replicate {
                        index: 1,
                        frame: Frame::BeforeClient
                    })
                );
                expect_legacy(&label, 1, false);
                return;
            }
            _ => panic!("unknown software control {name}"),
        };
        assert_eq!(collect(&[input.capture()], Mode::Software), Err(expected));
        expect_legacy(&label, 1, false);
    }

    named_cases!(software_replay; intact_replicates, stale_stretched, stale_same_origin, wrong_phase_source,
        blank_client, blank_initial_pair, missing_client, truncated_client, contradictory_desktop_save,
        missing_stage_write, occluded_between_hit_points, failed_post_ownership, wrong_post_owner,
        shifted_origin, wrong_phase_begin_hwnd, wrong_staging_phase, unbracketed_capture,
        one_code_single_capture, one_code_replicate_difference);

    fn native_replay(name: &str) {
        let mut input = Fixture::native();
        let visible = name.starts_with("visible_");
        let mode = if visible {
            Mode::NativeDisplay2Visible
        } else {
            Mode::NativeDisplay2
        };
        let (label, expected) = match name {
            "mapped" => ("mapped", None),
            "visible_retained_bmps_with_synthetic_mapping" => ("visible retained BMPs with synthetic mapping", None),
            "wrong_output" => {
                input.stdout = input.stdout.replace("DISPLAY2", "DISPLAY1");
                ("wrong-output", Some(Error::Record("Owner PCI=")))
            }
            "wrong_adapter" => {
                input.stdout = input.stdout.replace(
                    "Feature=a100 LUID=00000000:00006b20",
                    "Feature=a100 LUID=00000000:00006b21",
                );
                ("wrong-adapter", Some(Error::Display2Mapping))
            }
            "wrong_monitor" => {
                input.stdout = input.stdout.replace("HMONITOR=2 client=", "HMONITOR=3 client=");
                ("wrong-monitor", Some(Error::CaptureMonitor))
            }
            "bounds" | "visible_origin_outside_output" => {
                input.stdout = input.stdout.replace("client=1313,", "client=1513,");
                (
                    if visible {
                        "visible origin outside output"
                    } else {
                        "bounds"
                    },
                    Some(Error::OutputBounds),
                )
            }
            "ownership" | "visible_ownership" => {
                input.stdout = input.stdout.replace("owned=9/9", "owned=8/9");
                (
                    if visible { "visible ownership" } else { "ownership" },
                    Some(Error::Record("Placement ")),
                )
            }
            "visible_origin_changed_within_output" => {
                let phase = input.stdout.find("Pair begin phase=1").unwrap();
                let shifted = input.stdout[phase..].replace("client=1313,", "client=1314,");
                input.stdout.replace_range(phase.., &shifted);
                ("visible origin changed within output", Some(Error::ResizePlacement))
            }
            "visible_extra_capture" => {
                assert_eq!(
                    collect(&[input.capture(), input.capture()], mode),
                    Err(Error::CaptureCount)
                );
                expect_legacy("visible extra capture", 2, true);
                return;
            }
            "conflicting_modes" => {
                assert_eq!(Mode::from_display2_flags(true, true), Err(Error::ConflictingModes));
                expect_legacy("conflicting modes", 2, true);
                return;
            }
            "stale_reported" | "visible_stale" => {
                input.stale(true);
                if visible {
                    ("visible stale", Some(Error::ResizedPixels))
                } else {
                    ("stale-reported", None)
                }
            }
            "black_reported" | "visible_black" => {
                input.blank(3);
                if visible {
                    ("visible black", Some(Error::Uniform(Frame::AfterClient)))
                } else {
                    ("black-reported", None)
                }
            }
            "static_source_reported" | "visible_static" => {
                input.stale(true);
                input.frames[2] = input.frames[0].clone();
                if visible {
                    ("visible static", Some(Error::StaticSource))
                } else {
                    ("static-source-reported", None)
                }
            }
            "ambiguous_reported" | "visible_ambiguous" => {
                input.ambiguous();
                if visible {
                    ("visible ambiguous", Some(Error::Ambiguous(vec![Prediction::FreshCrop])))
                } else {
                    ("ambiguous-reported", None)
                }
            }
            "occluded_status" => {
                input.ambiguous();
                input.exit = "3\n";
                input.stdout = input.stdout.replace("Present=0x00000000", "Present=0x087a0001");
                ("occluded-status", Some(Error::Exit { occluded: 2 }))
            }
            _ => panic!("unknown native control {name}"),
        };
        let result = collect(&[input.capture()], mode);
        if let Some(error) = expected {
            assert_eq!(result, Err(error));
            expect_legacy(label, 1, true);
        } else {
            let reports = result.unwrap();
            let report = &reports[0];
            assert_eq!(report.visible_pixels_pass, visible);
            match name {
                "stale_reported" => assert_eq!(report.resized[2].1.changed_pixels, 0),
                "black_reported" => assert_eq!(report.images[3].uniform, Some([0; 3])),
                "static_source_reported" => assert_eq!(report.source_clear_mask_change, Some(0)),
                "ambiguous_reported" => assert_eq!(report.resized[1].0, Prediction::FreshCrop),
                _ => assert_eq!(report.resized[0].1.max, 0),
            }
            expect_legacy(label, 0, true);
        }
    }

    named_cases!(native_replay; mapped, wrong_output, wrong_adapter, wrong_monitor, bounds, ownership,
        visible_retained_bmps_with_synthetic_mapping, visible_origin_outside_output,
        visible_origin_changed_within_output, visible_ownership, visible_extra_capture, conflicting_modes,
        stale_reported, visible_stale, black_reported, visible_black, static_source_reported, visible_static,
        ambiguous_reported, visible_ambiguous, occluded_status);
}
