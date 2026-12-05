//! Edge desktop qualification (§§6.9 and 9.4.9).
use crate::{png, sha256};
use serde::Deserialize;
use serde_json::Value;
use std::io;
use std::time::{Duration, Instant};

pub const PAGE: &str = "windrivers2/tests/desktop_browser_probe.html";
pub const DEFAULT_SECONDS: u32 = 25;
const CAPTURES: usize = 10;
const INTERVAL: Duration = Duration::from_millis(300);

#[derive(Debug, Deserialize)]
pub struct BrowserPin {
    pub path: String,
    pub sha256: String,
}

#[derive(Deserialize)]
struct Browsers {
    edge: BrowserPin,
}

/// Read the Edge entry supplied by PT-21 from the verified leased base.
fn edge_pin(browsers: &Value) -> io::Result<BrowserPin> {
    let pin: Browsers =
        serde_json::from_value(browsers.clone()).map_err(|_| invalid("verified base has no Edge pin"))?;
    if pin.edge.path.is_empty()
        || pin.edge.sha256.len() != 64
        || !pin
            .edge
            .sha256
            .bytes()
            .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
    {
        return Err(invalid("invalid verified Edge pin"));
    }
    Ok(pin.edge)
}

/// Only the fixed workload switches may cross the managed-start wire.
pub fn valid_launch_args(args: &[String]) -> bool {
    let [position, size, app] = args else {
        return false;
    };
    let pair = |arg: &str, prefix: &str| {
        let (x, y) = arg.strip_prefix(prefix)?.split_once(',')?;
        Some((x.parse::<i32>().ok()?, y.parse::<i32>().ok()?))
    };
    pair(position, "--window-position=").is_some()
        && pair(size, "--window-size=").is_some_and(|(x, y)| x > 0 && y > 0)
        && app.starts_with("--app=file:///")
        && !app.contains('\0')
}

#[derive(Clone, Debug, PartialEq, Eq, Deserialize)]
pub struct Display {
    pub device: String,
    pub x: i32,
    pub y: i32,
    pub width: u32,
    pub height: u32,
}

#[derive(Clone, Debug, PartialEq, Eq, Deserialize, serde::Serialize)]
pub struct Process {
    pub pid: u32,
    pub birth_filetime: u64,
    pub image: String,
}

pub struct Launch {
    pub start_id: u64,
    pub boot: String,
    pub session_id: u32,
    pub launcher: Process,
}

#[derive(Deserialize)]
pub struct Window {
    pub hwnd: u64,
    pub foreground_hwnd: u64,
    #[serde(rename = "boot_id")]
    pub boot: String,
    pub session_id: u32,
    pub owner: Process,
    pub title: String,
    pub display: Display,
    pub visible: bool,
    pub minimized: bool,
    pub cloaked: bool,
}

pub struct StreamZero {
    pub bytes: Vec<u8>,
    pub sha256: String,
    pub byte_count: u64,
}

#[derive(Deserialize, serde::Serialize)]
pub struct GpuProcess {
    pub process: Process,
    pub modules: Vec<String>,
    pub use_gl: Option<String>,
}

#[derive(Deserialize, serde::Serialize)]
pub struct Activity {
    pub boot: String,
    pub session_id: u32,
    pub profile_root: Process,
    pub gpu_processes: Vec<GpuProcess>,
    pub gpu_engine_and_dxgi: Value,
    pub system_info: SystemInfo,
}

/// Edge diagnostic attached to the managed desktop activity result.
#[derive(Deserialize, serde::Serialize)]
pub struct SystemInfo {
    pub start_id: u64,
    pub result: Value,
}

impl SystemInfo {
    pub fn matches(&self, start_id: u64) -> bool {
        self.start_id == start_id && self.result["gpu"].is_object()
    }
}

/// Read the §9.4.9 activity projection from the existing runner transport.
pub fn runner_activity(
    client: &mut crate::runner_client::Client<impl io::Read + io::Write>,
    start_id: u64,
    deadline: Instant,
) -> io::Result<Activity> {
    let remaining = deadline.saturating_duration_since(Instant::now());
    let timeout_ms = remaining.as_millis().min(15_000) as u64;
    if timeout_ms == 0 {
        return Err(io::Error::new(
            io::ErrorKind::TimedOut,
            "Edge activity deadline expired",
        ));
    }
    let reply = client
        .call_with_limit(
            "desktop",
            serde_json::json!({"observe":"activity","start_id":start_id}),
            timeout_ms,
            deadline,
        )?
        .map_err(|error| io::Error::other(error.message))?;
    let observed: crate::managed_browser::ActivityObservation = serde_json::from_value(reply.clone())?;
    let activity = Activity {
        boot: observed.stamp.boot_id,
        session_id: observed.stamp.session_id,
        profile_root: Process {
            pid: observed.processes.root.pid,
            birth_filetime: observed.processes.root.birth_filetime,
            image: observed.processes.root.image,
        },
        gpu_processes: serde_json::from_value(reply["gpu_processes"].clone())?,
        gpu_engine_and_dxgi: serde_json::json!({"gpu_engine": observed.gpu_engine, "dxgi": observed.dxgi}),
        system_info: serde_json::from_value(reply["system_info"].clone())?,
    };
    if !activity.system_info.matches(start_id) {
        return Err(invalid("Edge SystemInfo activity identity mismatch"));
    }
    Ok(activity)
}

pub struct Report {
    pub renderer: String,
    pub title: String,
    pub activity: Activity,
    pub captures: Vec<Capture>,
}

impl Report {
    pub fn passed(&self) -> bool {
        self.captures
            .iter()
            .all(|capture| capture.origin.is_some() && capture.wrong.is_empty())
    }
}

#[derive(Debug, PartialEq, Eq, serde::Serialize)]
pub struct Capture {
    pub origin: Option<(usize, usize)>,
    pub wrong: Vec<(&'static str, usize)>,
}

/// Projection of the managed worker and its verified stream transfers.
/// All calls share the original manifest deadline. The adapter owns the fresh
/// profile, file staging, verified process/module observations and job object.
pub trait ManagedWorker {
    fn display(&mut self, device: Option<&str>, deadline: Instant) -> io::Result<Display>;
    fn stage_page(&mut self, source_path: &str, deadline: Instant) -> io::Result<String>;
    fn start(&mut self, pin: &BrowserPin, args: &[String], deadline: Instant) -> io::Result<Launch>;
    fn delay(&mut self, duration: Duration, deadline: Instant) -> io::Result<()>;
    fn activity(&mut self, start_id: u64, deadline: Instant) -> io::Result<Activity>;
    fn window(&mut self, start_id: u64, deadline: Instant) -> io::Result<Window>;
    fn screenshot(&mut self, display: &str, deadline: Instant) -> io::Result<StreamZero>;
    fn stop(&mut self, start_id: u64, deadline: Instant) -> io::Result<()>;
}

pub fn run(
    worker: &mut impl ManagedWorker,
    verified_browsers: &Value,
    device: Option<&str>,
    seconds: u32,
    deadline: Instant,
) -> io::Result<Report> {
    let pin = edge_pin(verified_browsers)?;
    let settle = Duration::from_secs(u64::from(seconds));
    if seconds == 0 || deadline.saturating_duration_since(Instant::now()) <= settle + INTERVAL * CAPTURES as u32 {
        return Err(invalid("Edge workload exceeds manifest budget"));
    }
    let display = worker.display(device, deadline)?;
    if display.device.is_empty()
        || device.is_some_and(|device| !display.device.eq_ignore_ascii_case(device))
        || display.width == 0
        || display.height <= 60
    {
        return Err(invalid("Edge display unavailable"));
    }
    let page = worker.stage_page(PAGE, deadline)?;
    let args = [
        format!("--window-position={},{}", display.x, display.y),
        format!("--window-size={},{}", display.width, display.height - 60),
        format!("--app={page}"),
    ];
    let launch = worker.start(&pin, &args, deadline)?;
    let result = observe(worker, &pin, &display, &launch, settle, deadline);
    let stopped = worker.stop(launch.start_id, deadline);
    match result {
        Ok(report) => stopped.map(|()| report),
        Err(error) => Err(error),
    }
}

fn observe(
    worker: &mut impl ManagedWorker,
    pin: &BrowserPin,
    display: &Display,
    launch: &Launch,
    settle: Duration,
    deadline: Instant,
) -> io::Result<Report> {
    if !matches_pin(&launch.launcher, pin) {
        return Err(invalid("Edge launcher identity mismatch"));
    }
    worker.delay(settle, deadline)?;
    let activity = worker.activity(launch.start_id, deadline)?;
    if !activity.system_info.matches(launch.start_id)
        || activity.boot != launch.boot
        || activity.session_id != launch.session_id
        || !matches_pin(&activity.profile_root, pin)
        || activity.gpu_processes.iter().any(|gpu| !matches_pin(&gpu.process, pin))
    {
        return Err(invalid("Edge activity identity mismatch"));
    }
    let mut captures = Vec::with_capacity(CAPTURES);
    let mut last_title = String::new();
    let mut renderer = String::new();
    for _ in 0..CAPTURES {
        let before = worker.window(launch.start_id, deadline)?;
        let shot = worker.screenshot(&display.device, deadline)?;
        let after = worker.window(launch.start_id, deadline)?;
        if !window_matches(&before, launch, &activity.profile_root, display)
            || !window_matches(&after, launch, &activity.profile_root, display)
            || before.hwnd != after.hwnd
        {
            return Err(invalid("stale or foreign Edge window"));
        }
        renderer = after.title.split_once(" renderer=").unwrap().1.to_owned();
        last_title = after.title;
        captures.push(judge(shot, display)?);
        worker.delay(INTERVAL, deadline)?;
    }
    Ok(Report {
        renderer,
        title: last_title,
        activity,
        captures,
    })
}

fn matches_pin(process: &Process, pin: &BrowserPin) -> bool {
    process.pid != 0 && process.birth_filetime != 0 && process.image.eq_ignore_ascii_case(&pin.path)
}

fn window_matches(window: &Window, launch: &Launch, owner: &Process, display: &Display) -> bool {
    window.boot == launch.boot
        && window.session_id == launch.session_id
        && window.owner == *owner
        && window.display == *display
        && window.hwnd != 0
        && window.hwnd == window.foreground_hwnd
        && window.visible
        && !window.minimized
        && !window.cloaked
        && window
            .title
            .strip_prefix("OSVGPU-BROWSER frames=")
            .is_some_and(|record| {
                record.split_once(" dpr=").is_some_and(|(frames, rest)| {
                    frames.parse::<u64>().is_ok_and(|frames| frames > 0)
                        && rest.split_once(" renderer=").is_some_and(|(dpr, renderer)| {
                            dpr.parse::<f64>().is_ok_and(|dpr| dpr.is_finite() && dpr > 0.0) && !renderer.is_empty()
                        })
                })
            })
}

struct Block(&'static str, usize, usize, usize, usize, [u8; 3]);

const BLOCKS: &[Block] = &[
    Block("red", 40, 40, 160, 120, [208, 48, 32]),
    Block("green", 220, 40, 160, 120, [48, 176, 64]),
    Block("blue", 400, 40, 160, 120, [32, 80, 208]),
    Block("layer", 40, 190, 160, 120, [240, 192, 16]),
    Block("webgl", 220, 190, 160, 120, [16, 200, 168]),
    Block("background", 40, 340, 520, 80, [32, 64, 96]),
];

fn judge(shot: StreamZero, display: &Display) -> io::Result<Capture> {
    if shot.byte_count != shot.bytes.len() as u64
        || shot.byte_count > png::MAX_BYTES
        || shot.sha256 != sha256(shot.bytes.as_slice())?
    {
        return Err(invalid("Edge screenshot stream 0 mismatch"));
    }
    if png::dimensions(&shot.bytes)? != (display.width, display.height) {
        return Err(invalid("Edge screenshot display dimensions mismatch"));
    }
    let (width, height, pixels) = png::read_rgb(&shot.bytes)?;
    let origin = (0..=height.saturating_sub(20)).find_map(|y| {
        if width < 20 || height < 20 {
            return None;
        }
        (0..=width - 20)
            .find(|&x| {
                (y..y + 20).all(|row| {
                    pixels[row * width + x..row * width + x + 20]
                        .iter()
                        .all(|p| *p == [255, 0, 255])
                })
            })
            .map(|x| (x, y))
    });
    let mut wrong = Vec::new();
    if let Some((x, y)) = origin {
        for &Block(name, dx, dy, w, h, expected) in BLOCKS {
            let count = (y + dy..y + dy + h)
                .map(|row| {
                    (x + dx..x + dx + w)
                        .filter(|&col| {
                            row >= height
                                || col >= width
                                || pixels[row * width + col]
                                    .iter()
                                    .zip(expected)
                                    .any(|(&a, b)| a.abs_diff(b) > 2)
                        })
                        .count()
                })
                .sum();
            if count != 0 {
                wrong.push((name, count));
            }
        }
    }
    Ok(Capture { origin, wrong })
}

fn invalid(message: &'static str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, message)
}

#[cfg(test)]
mod tests;
