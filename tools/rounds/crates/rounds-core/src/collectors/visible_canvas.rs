//! Check screenshot pixels against independent Firefox window observations.

use super::firefox_gpu_activity::utc;
use serde::Deserialize;
use sha2::{Digest, Sha256};
use std::collections::BTreeSet;
use std::time::Duration;

type Rect = [f64; 4];
type Pixel = [u8; 3];
type Box = [usize; 4];
type Result<T> = std::result::Result<T, &'static str>;

const RED: Pixel = [255, 0, 0];
const GREEN: Pixel = [0, 255, 0];
const BLUE: Pixel = [0, 0, 255];
const YELLOW: Pixel = [255, 255, 0];
const WHITE: Pixel = [255; 3];
const BLACK: Pixel = [0; 3];

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Launch {
    pub(crate) webgl: u8,
    run_id: String,
    hwnd: String,
    pub(crate) owner_pid: u32,
    pub(crate) owner_created_utc: String,
    dpi_awareness: u8,
    device: String,
    launch_utc: String,
    invoke_utc: String,
}

#[derive(Deserialize, PartialEq, Eq)]
struct Screen {
    x: i32,
    y: i32,
    width: usize,
    height: usize,
    device: String,
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
struct Observation {
    hwnd: String,
    foreground_hwnd: String,
    title_matches: bool,
    owner_pid: u32,
    owner_created_utc: String,
    window: [i32; 4],
    canvas: Rect,
    screen: Screen,
    utc: String,
}

impl Observation {
    fn matches_process(&self, launch: &Launch, birth: Duration) -> Result<bool> {
        Ok(self.owner_pid == launch.owner_pid && stamp(&self.owner_created_utc)? == birth)
    }
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
struct Presentation {
    phase: String,
    published_utc: String,
    expires_utc: String,
    canvas: Rect,
    device_pixel_ratio: f64,
    quad: Rect,
    marker: Rect,
    samples: [[f64; 5]; 6],
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
pub(crate) struct Page {
    webgl: u8,
    run_id: String,
    status: String,
    #[cfg(unix)]
    pub(crate) renderer: Option<String>,
    #[cfg(unix)]
    #[serde(rename = "actualRGBA")]
    pub(crate) actual_rgba: Option<String>,
    pub(crate) start_utc: String,
    pub(crate) end_utc: Option<String>,
    presentation: Presentation,
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Checkpoint {
    pub(crate) sha256: String,
    pub(crate) page: Page,
    before: Observation,
    after: Observation,
    capture_start_utc: String,
    capture_end_utc: String,
}

#[cfg(unix)]
impl Checkpoint {
    pub(crate) fn matches_launch(&self, launch: &Launch) -> bool {
        self.page.webgl == launch.webgl && self.page.run_id == launch.run_id
    }

    pub(crate) fn matches_window_owner(&self, launch: &Launch) -> Result<bool> {
        let birth = stamp(&launch.owner_created_utc)?;
        for observation in [&self.before, &self.after] {
            if observation.hwnd != launch.hwnd || !observation.matches_process(launch, birth)? {
                return Ok(false);
            }
        }
        Ok(true)
    }
}

pub struct Capture<'a> {
    pub checkpoint: &'a Checkpoint,
    pub png: &'a [u8],
}

#[derive(Debug, PartialEq, Eq)]
pub struct Frame {
    pub quad: Box,
    pub marker: Box,
}

fn require(condition: bool, reason: &'static str) -> Result<()> {
    condition.then_some(()).ok_or(reason)
}

fn stamp(value: &str) -> Result<Duration> {
    if let Some(value) = value.strip_suffix("+00:00") {
        utc(&format!("{value}Z"))
    } else {
        utc(value)
    }
}

fn bounds([l, t, r, b]: Rect) -> Result<()> {
    require(
        [l, t, r, b].into_iter().all(f64::is_finite) && l < r && t < b,
        "invalid rectangle",
    )
}

fn near(a: Rect, b: Rect, tolerance: f64) -> bool {
    a.into_iter().zip(b).all(|(a, b)| (a - b).abs() <= tolerance)
}

struct Image {
    width: usize,
    height: usize,
    pixels: Vec<Pixel>,
}

impl Image {
    fn row(&self, y: usize) -> &[Pixel] {
        &self.pixels[y * self.width..(y + 1) * self.width]
    }

    fn solid(&self, [l, t, r, b]: Box, color: Pixel) -> bool {
        (t..b).all(|y| self.row(y)[l..r].iter().all(|pixel| *pixel == color))
    }

    fn quad(&self) -> Result<Box> {
        let mut candidates = BTreeSet::new();
        for y in 0..self.height - 1 {
            let row = self.row(y);
            let mut left = 0;
            while left < row.len() {
                let blue = row[left..].iter().position(|p| *p == BLUE);
                let Some(offset) = blue else { break };
                left += offset;
                let mid = left + row[left..].iter().take_while(|p| **p == BLUE).count();
                let right = mid + row[mid..].iter().take_while(|p| **p == YELLOW).count();
                if mid - left >= 16
                    && right - mid >= 16
                    && (mid - left).abs_diff(right - mid) <= 1
                    && self.solid([left, y + 1, mid, y + 2], RED)
                {
                    let top = (0..=y)
                        .rev()
                        .take_while(|i| self.row(*i)[left..right] == row[left..right])
                        .last()
                        .unwrap();
                    let bottom = (y + 1..self.height)
                        .take_while(|i| {
                            self.solid([left, *i, mid, *i + 1], RED) && self.solid([mid, *i, right, *i + 1], GREEN)
                        })
                        .last()
                        .map_or(y + 1, |i| i + 1);
                    if (y + 1 - top).abs_diff(bottom - y - 1) <= 1 && bottom - top >= 32 {
                        candidates.insert([left, top, right, bottom]);
                    }
                }
                left = right;
            }
        }
        require(candidates.len() == 1, "expected one solid four-color quad")?;
        Ok(candidates.pop_first().unwrap())
    }
}

fn geometry(launch: &Launch, info: &Checkpoint, image: &Image, last: bool) -> Result<Frame> {
    let pre = &info.before;
    let page = &info.page.presentation;
    let screen = &pre.screen;
    require(
        (image.width, image.height) == (screen.width, screen.height),
        "screen bounds mismatch",
    )?;
    let window = pre.window.map(f64::from);
    let canvas = pre.canvas;
    let css = page.canvas;
    for rect in [window, canvas, css] {
        bounds(rect)?;
    }
    let scale = page.device_pixel_ratio;
    require(scale > 0.0 && scale <= 8.0, "invalid device pixel ratio")?;
    let (css_w, css_h) = (css[2] - css[0], css[3] - css[1]);
    require(
        (css_w * scale - (canvas[2] - canvas[0])).abs() <= 1.0
            && (css_h * scale - (canvas[3] - canvas[1])).abs() <= 1.0,
        "accessibility canvas dimensions disagree with viewport/DPI",
    )?;
    require(
        window[0] <= canvas[0] && canvas[2] <= window[2] && window[1] <= canvas[1] && canvas[3] <= window[3],
        "accessibility canvas is outside the Firefox window",
    )?;
    let [cx, cy, ex, ey] = std::array::from_fn(|i| canvas[i] - f64::from(if i % 2 == 0 { screen.x } else { screen.y }));
    require(
        cx >= 0.0 && cy >= 0.0 && ex <= image.width as f64 && ey <= image.height as f64,
        "accessibility canvas is clipped by the capture screen",
    )?;
    let css_point = |x: f64, y: f64| (css[0] + x * css_w / 640.0, css[1] + y * css_h / 360.0);
    let project = |x: f64, y: f64| (cx + (x - css[0]) * scale, cy + (y - css[1]) * scale);
    let css_box = |[l, t, r, b]: Rect| {
        let (l, t) = css_point(l, t);
        let (r, b) = css_point(r, b);
        [l, t, r, b]
    };
    let project_box = |[l, t, r, b]: Rect| {
        let (l, t) = project(l, t);
        let (r, b) = project(r, b);
        [l, t, r, b]
    };
    let expected_quad = css_box([160.0, 90.0, 480.0, 270.0]);
    bounds(page.quad)?;
    require(
        near(page.quad, expected_quad, 0.01),
        "quad metadata disagrees with workload geometry",
    )?;
    let predicted = project_box(expected_quad);
    let quad = image.quad()?;
    require(
        near(quad.map(|n| n as f64), predicted, 1.0),
        "quad does not align with independent accessibility canvas bounds",
    )?;

    let offset = if last { 8 } else { 0 };
    let nonce = u32::from_str_radix(&launch.run_id[offset..offset + 8], 16).unwrap();
    let mx = f64::from(16 + if last { 304 } else { 0 } + nonce % 280);
    let my = if last { 60.0 } else { 40.0 };
    let expected_marker = css_box([mx, my, mx + 24.0, my + 12.0]);
    bounds(page.marker)?;
    require(
        near(page.marker, expected_marker, 0.01),
        "marker metadata disagrees with run ID and checkpoint",
    )?;
    for ((x, y, color), reported) in [
        (240.5, 224.5, RED),
        (400.5, 224.5, GREEN),
        (240.5, 134.5, BLUE),
        (400.5, 134.5, YELLOW),
        (mx + 12.5, my + 5.5, WHITE),
        (10.5, 309.5, BLACK),
    ]
    .into_iter()
    .zip(page.samples)
    {
        let (x, y) = css_point(x, y);
        require(
            (reported[0] - x).abs() <= 0.01 && (reported[1] - y).abs() <= 0.01 && reported[2..] == color.map(f64::from),
            "sample metadata disagrees with workload geometry or color",
        )?;
        let (x, y) = project(x, y);
        require(
            x >= 0.0 && y >= 0.0 && x < image.width as f64 && y < image.height as f64,
            "sample is off-screen",
        )?;
        require(image.row(y as usize)[x as usize] == color, "incorrect screen sample")?;
    }
    let reserved = project_box(expected_marker).map(f64::round_ties_even);
    let [l, t, r, b] = reserved;
    require(
        l >= 3.0
            && t >= 3.0
            && r <= image.width as f64 - 3.0
            && b <= image.height as f64 - 3.0
            && r - l > 4.0
            && b - t > 4.0,
        "marker is off-screen or too small",
    )?;
    let [l, t, r, b] = reserved.map(|n| n as usize);
    let reason = "marker is stale, obscured or misplaced";
    let mut marker: Option<Box> = None;
    for y in t - 2..b + 2 {
        for x in l - 2..r + 2 {
            if image.row(y)[x] == WHITE {
                marker = Some(marker.map_or([x, y, x + 1, y + 1], |[l, t, r, _]| [l.min(x), t, r.max(x + 1), y + 1]));
            }
        }
    }
    let marker = marker.ok_or(reason)?;
    let [ml, mt, mr, mb] = marker;
    require(
        near(marker.map(|n| n as f64), reserved, 1.0)
            && image.solid(marker, WHITE)
            && image.solid([ml - 1, mt - 1, mr + 1, mt], BLACK)
            && image.solid([ml - 1, mb, mr + 1, mb + 1], BLACK)
            && image.solid([ml - 1, mt, ml, mb], BLACK)
            && image.solid([mr, mt, mr + 1, mb], BLACK),
        reason,
    )?;
    let (l, t, r, b) = (
        cx.ceil() as usize + 1,
        cy.ceil() as usize + 1,
        (ex.floor() - 1.0) as usize,
        (predicted[1].floor() - 1.0) as usize,
    );
    require(
        l < ml && mr < r && t < mt && mb < b,
        "marker falls outside the verified strip",
    )?;
    for region in [[l, t, r, mt], [l, mb, r, b], [l, mt, ml, mb], [mr, mt, r, mb]] {
        require(
            image.solid(region, BLACK),
            "superseded marker or occlusion in the marker strip",
        )?;
    }
    Ok(Frame { quad, marker })
}

fn checkpoint(launch: &Launch, capture: &Capture<'_>, last: bool) -> Result<Frame> {
    let info = capture.checkpoint;
    let page = &info.page;
    let (phase, status, seconds) = if last {
        ("complete", "passed", 10)
    } else {
        ("frame1", "running", 6)
    };
    require(
        format!("{:x}", Sha256::digest(capture.png)).eq_ignore_ascii_case(&info.sha256),
        "screenshot digest mismatch",
    )?;
    require(
        page.webgl == launch.webgl,
        "checkpoint WebGL version disagrees with requested version",
    )?;
    require(page.run_id == launch.run_id, "page belongs to a different launch")?;
    require(page.status == status, "unexpected page checkpoint")?;
    require(page.presentation.phase == phase, "unexpected checkpoint phase")?;
    let birth = stamp(&launch.owner_created_utc)?;
    for obs in [&info.before, &info.after] {
        require(
            obs.hwnd == launch.hwnd && obs.foreground_hwnd == launch.hwnd && obs.title_matches,
            "foreground HWND or checkpoint title changed",
        )?;
        require(
            obs.matches_process(launch, birth)?,
            "HWND owner PID or process lifetime changed",
        )?;
        require(
            obs.screen.width > 0 && obs.screen.height > 0,
            "invalid physical screen bounds",
        )?;
        require(obs.screen.device == launch.device, "screen changed")?;
    }
    require(info.before.window == info.after.window, "capture changed window")?;
    require(info.before.canvas == info.after.canvas, "capture changed canvas")?;
    require(info.before.screen == info.after.screen, "capture changed screen")?;
    let invoke = stamp(&launch.invoke_utc)?;
    let start = stamp(&page.start_utc)?;
    let published = stamp(&page.presentation.published_utc)?;
    let pre = stamp(&info.before.utc)?;
    let capture_start = stamp(&info.capture_start_utc)?;
    let capture_end = stamp(&info.capture_end_utc)?;
    let post = stamp(&info.after.utc)?;
    let expires = stamp(&page.presentation.expires_utc)?;
    require(
        invoke <= start
            && start <= published
            && published <= pre
            && pre <= capture_start
            && capture_start <= capture_end
            && capture_end <= post
            && post < expires,
        "capture outside its ordered checkpoint interval",
    )?;
    require(
        expires - published <= Duration::from_secs(seconds),
        "checkpoint expiry exceeds its capture window",
    )?;
    if last {
        let end = stamp(page.end_utc.as_deref().ok_or("invalid workload completion time")?)?;
        require(start < end && end <= published, "invalid workload completion time")?;
    }
    let (width, height, pixels) = crate::png::read_rgb(capture.png).map_err(|_| "invalid runner screenshot PNG")?;
    geometry(launch, info, &Image { width, height, pixels }, last)
}

/// Validate both checkpoints for the same foreground launch.
pub fn collect(launch: &Launch, first: Capture<'_>, last: Capture<'_>) -> Result<[Frame; 2]> {
    require(matches!(launch.webgl, 1 | 2), "invalid requested WebGL version")?;
    require(
        launch.run_id.len() == 32
            && launch
                .run_id
                .bytes()
                .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b)),
        "invalid launch ID",
    )?;
    require(
        launch.owner_pid > 0
            && launch.hwnd.parse::<u64>().is_ok_and(|hwnd| hwnd > 0)
            && matches!(launch.dpi_awareness, 1 | 2),
        "invalid owner or DPI metadata",
    )?;
    let birth = stamp(&launch.owner_created_utc)?;
    require(
        stamp(&launch.launch_utc)? <= birth && birth <= stamp(&launch.invoke_utc)?,
        "owner lifetime does not belong to this launch",
    )?;
    let frames = [checkpoint(launch, &first, false)?, checkpoint(launch, &last, true)?];
    let (first, last) = (first.checkpoint, last.checkpoint);
    require(first.before.screen == last.before.screen, "capture pair changed screen")?;
    require(first.before.window == last.before.window, "capture pair changed window")?;
    require(first.before.canvas == last.before.canvas, "capture pair changed canvas")?;
    require(
        first.page.presentation.device_pixel_ratio == last.page.presentation.device_pixel_ratio,
        "capture pair changed scale",
    )?;
    require(first.page.start_utc == last.page.start_utc, "capture pair changed run")?;
    let end = stamp(last.page.end_utc.as_deref().ok_or("invalid workload completion time")?)?;
    require(
        stamp(&first.capture_end_utc)? < end
            && end <= stamp(&last.capture_start_utc)?
            && stamp(&first.page.presentation.expires_utc)? <= stamp(&last.page.presentation.published_utc)?,
        "capture pair is out of run order",
    )?;
    Ok(frames)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[derive(Deserialize)]
    struct Recording {
        launch: Launch,
        checks: [RecordedCheckpoint; 2],
        width: usize,
        height: usize,
        expected: [RecordedFrame; 2],
    }

    #[derive(Deserialize)]
    struct RecordedCheckpoint {
        shapes: Vec<(Box, Pixel)>,
        meta: Checkpoint,
    }

    #[derive(Deserialize)]
    struct RecordedFrame {
        quad: Box,
        marker: Box,
    }

    impl Recording {
        fn read() -> Self {
            serde_json::from_str(include_str!(
                "../../../../tests/fixtures/collectors/visible_canvas/case.json"
            ))
            .unwrap()
        }

        fn png(&self, index: usize) -> Vec<u8> {
            let mut bgrx = vec![0; self.width * self.height * 4];
            for &([l, t, r, b], [red, green, blue]) in &self.checks[index].shapes {
                for y in t..b {
                    for x in l..r {
                        let offset = (y * self.width + x) * 4;
                        bgrx[offset..offset + 4].copy_from_slice(&[blue, green, red, 0]);
                    }
                }
            }
            let mut png = Vec::new();
            crate::png::write_bgrx(&mut png, self.width as u32, self.height as u32, &bgrx).unwrap();
            png
        }

        fn check(&self, png: &[Vec<u8>; 2]) -> Result<[Frame; 2]> {
            let frames = std::array::from_fn::<_, 2, _>(|index| Capture {
                checkpoint: &self.checks[index].meta,
                png: &png[index],
            });
            let [first, last] = frames;
            collect(&self.launch, first, last)
        }
    }

    #[test]
    fn legacy_checkpoint_replay() {
        let recording = Recording::read();
        let actual = recording.check(&[recording.png(0), recording.png(1)]).unwrap();
        assert_eq!(
            actual,
            recording.expected.map(|frame| Frame {
                quad: frame.quad,
                marker: frame.marker
            })
        );
    }

    #[test]
    fn rejects_capture_outside_checkpoint_interval() {
        let mut recording = Recording::read();
        let png = [recording.png(0), recording.png(1)];
        recording.checks[0].meta.capture_end_utc = recording.checks[0].meta.page.presentation.expires_utc.clone();
        assert_eq!(
            recording.check(&png),
            Err("capture outside its ordered checkpoint interval")
        );
    }

    #[test]
    fn rejects_quad_metadata_with_incorrect_geometry() {
        let mut recording = Recording::read();
        let png = [recording.png(0), recording.png(1)];
        recording.checks[0].meta.page.presentation.quad[0] += 1.0;
        assert_eq!(
            recording.check(&png),
            Err("quad metadata disagrees with workload geometry")
        );
    }

    #[test]
    fn changed_identity_and_pixels_do_not_pass() {
        let mut recording = Recording::read();
        let png = [recording.png(0), recording.png(1)];
        recording.checks[0].meta.before.foreground_hwnd = "10".into();
        assert_eq!(
            recording.check(&png),
            Err("foreground HWND or checkpoint title changed")
        );
        recording.checks[0].meta.before.foreground_hwnd = "42".into();
        recording.checks[0].shapes.push(([10, 10, 11, 11], WHITE));
        let png = [recording.png(0), recording.png(1)];
        assert_eq!(recording.check(&png), Err("screenshot digest mismatch"));
        recording.checks[0].meta.sha256 = format!("{:x}", Sha256::digest(&png[0]));
        assert_eq!(
            recording.check(&png),
            Err("superseded marker or occlusion in the marker strip")
        );
    }
}
