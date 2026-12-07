//! PT-36 console workloads for the desktop-updates and display-changes plans.

use crate::result::Status;
use serde::{Deserialize, Serialize};
use std::io;
use std::time::Duration;

const WIDTH: usize = 640;
const HEIGHT: usize = 480;
const BACKGROUND: [u8; 3] = [24, 40, 56];

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Square {
    pub x: usize,
    pub y: usize,
    pub width: usize,
    pub height: usize,
    pub rgb: [u8; 3],
}

/// One open window on the selected attached display in the managed console.
pub trait PaintWindow {
    fn paint(&mut self, damage: Square) -> io::Result<()>;
    fn compose(&mut self, settle: Duration) -> io::Result<()>;
    /// RGB pixels in row-major order, captured from the window's screen rectangle.
    fn capture(&mut self) -> io::Result<Vec<[u8; 3]>>;
    fn close(self) -> io::Result<()>;
}

pub trait PaintConsole {
    type Window<'a>: PaintWindow
    where
        Self: 'a;

    /// Open a borderless topmost window at (+40,+40) on the named display.
    fn open_window(
        &mut self,
        display: &str,
        width: usize,
        height: usize,
        background: [u8; 3],
    ) -> io::Result<Self::Window<'_>>;
}

#[derive(Debug, Default, PartialEq, Eq, Deserialize, Serialize)]
pub struct Updates {
    /// Mismatched RGB pixels, ordered initial, steps 0–63, then idle 0–19.
    pub differences: Vec<usize>,
}

impl Updates {
    pub fn status(&self) -> Status {
        if self.differences.len() == 85 && self.differences.iter().all(|count| *count == 0) {
            Status::Pass
        } else {
            Status::Fail
        }
    }
}

pub fn desktop_updates(console: &mut impl PaintConsole, display: &str) -> io::Result<Updates> {
    let mut window = console.open_window(display, WIDTH, HEIGHT, BACKGROUND)?;
    let result = check_compositions(&mut window);
    let closed = window.close();
    closed.and(result)
}

fn check_compositions(window: &mut impl PaintWindow) -> io::Result<Updates> {
    let mut expected = vec![BACKGROUND; WIDTH * HEIGHT];
    let mut updates = Updates::default();
    capture(window, &expected, 1500, &mut updates)?;
    for step in 0..64 {
        let square = Square {
            x: step % 8 * 80 + 8,
            y: step / 8 * 60 + 6,
            width: 64,
            height: 48,
            rgb: [(40 + 3 * step) as u8, (220 - 3 * step) as u8, (step * 37) as u8],
        };
        window.paint(square)?;
        let (rows, _) = expected.as_chunks_mut::<WIDTH>();
        for row in &mut rows[square.y..square.y + square.height] {
            row[square.x..square.x + square.width].fill(square.rgb);
        }
        capture(window, &expected, 150, &mut updates)?;
    }
    for _ in 0..20 {
        capture(window, &expected, 37, &mut updates)?;
    }
    Ok(updates)
}

fn capture(
    window: &mut impl PaintWindow,
    expected: &[[u8; 3]],
    settle_ms: u64,
    updates: &mut Updates,
) -> io::Result<()> {
    window.compose(Duration::from_millis(settle_ms))?;
    let actual = window.capture()?;
    if actual.len() != expected.len() {
        return Err(io::Error::new(io::ErrorKind::InvalidData, "wrong capture size"));
    }
    updates
        .differences
        .push(actual.iter().zip(expected).filter(|(a, b)| a != b).count());
    Ok(())
}

#[derive(Clone, Copy, Debug, Eq, PartialEq, Deserialize, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum Topology {
    Internal,
    Clone,
    Extend,
    External,
}

pub const DEFAULT_TOPOLOGIES: [Topology; 7] = [
    Topology::Extend,
    Topology::Clone,
    Topology::Extend,
    Topology::External,
    Topology::Extend,
    Topology::Internal,
    Topology::Extend,
];

#[derive(Clone, Copy, Debug, Eq, PartialEq, Deserialize, Serialize)]
pub struct Resolution(pub u32, pub u32);

pub const DEFAULT_RESOLUTIONS: [Resolution; 4] = [
    Resolution(1024, 768),
    Resolution(640, 480),
    Resolution(1280, 800),
    Resolution(800, 600),
];

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct Display {
    pub name: String,
    /// Derived by the bound worker from the run's adapter identity.
    pub is_vgpu: bool,
    pub primary: bool,
    pub current: Mode,
    pub offered: Vec<Mode>,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq, Deserialize, Serialize)]
pub struct Mode {
    pub resolution: Resolution,
    pub hz: u32,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct Desktop {
    pub attached: Vec<Display>,
    pub dwm_pids: Vec<u32>,
}

/// Bound to one managed worker/session. The worker applies the test deadline
/// to normal operations and reserves time to restore a changed configuration.
pub trait DisplayConsole: PaintConsole {
    type Configuration;
    type SavedMode;

    fn save_configuration(&mut self) -> io::Result<Self::Configuration>;
    fn restore_configuration(&mut self, saved: Self::Configuration) -> io::Result<()>;
    fn observe(&mut self) -> io::Result<Desktop>;
    fn set_topology(&mut self, topology: Topology) -> io::Result<i32>;
    fn settle(&mut self, duration: Duration) -> io::Result<()>;
    fn save_mode(&mut self, device: &str) -> io::Result<Self::SavedMode>;
    fn change_mode(&mut self, device: &str, size: Resolution, test: bool) -> io::Result<i32>;
    fn restore_mode(&mut self, device: &str, saved: Self::SavedMode) -> io::Result<()>;
}

#[derive(Debug, Deserialize, Serialize)]
pub struct TopologyStep {
    pub topology: Topology,
    pub result: i32,
    pub observed: Desktop,
    pub updates: Option<Updates>,
}

#[derive(Debug, Deserialize, Serialize)]
pub struct ModeStep {
    pub device: String,
    pub requested: Resolution,
    pub tested: i32,
    pub applied: i32,
    pub observed: Desktop,
    pub updates: Option<Updates>,
}

#[derive(Debug, Deserialize, Serialize)]
pub struct DisplayChanges {
    pub initial: Desktop,
    pub topologies: Vec<TopologyStep>,
    pub before_modes: Desktop,
    pub modes: Vec<ModeStep>,
}

impl DisplayChanges {
    pub fn status(&self) -> Status {
        let topology_failed = self
            .topologies
            .iter()
            .any(|step| step.result != 0 || updates_failed(&step.updates));
        // Legacy mode requests are diagnostic unless the requested mode
        // takes effect and is exercised by a desktop update check.
        let mode_failed = self.modes.iter().any(|step| updates_failed(&step.updates));
        if topology_failed || mode_failed {
            Status::Fail
        } else {
            Status::Pass
        }
    }
}

fn updates_failed(updates: &Option<Updates>) -> bool {
    updates.as_ref().is_some_and(|run| run.status() != Status::Pass)
}

fn at_resolution(desktop: &Desktop, device: &str, resolution: Resolution) -> bool {
    desktop
        .attached
        .iter()
        .any(|display| display.name.eq_ignore_ascii_case(device) && display.current.resolution == resolution)
}

#[derive(Clone, Copy)]
struct CompositionDisplay<'a> {
    name: &'a str,
    explicit: bool,
}

impl CompositionDisplay<'_> {
    fn matches(self, display: &Display) -> bool {
        display.name.eq_ignore_ascii_case(self.name) && (self.explicit || display.is_vgpu)
    }
}

pub fn display_changes(
    console: &mut impl DisplayConsole,
    device: &str,
    explicit: bool,
    topologies: &[Topology],
    resolutions: &[Resolution],
) -> io::Result<DisplayChanges> {
    let initial = console.observe()?;
    if initial.attached.is_empty() {
        return Err(io::Error::new(io::ErrorKind::NotFound, "no attached display"));
    }
    let composition = CompositionDisplay { name: device, explicit };
    if !initial.attached.iter().any(|display| composition.matches(display)) {
        return Err(io::Error::new(
            io::ErrorKind::NotFound,
            format!("no attached display {device}"),
        ));
    }
    let saved = console.save_configuration()?;
    let result = check_changes(console, composition, initial, topologies, resolutions);
    console.restore_configuration(saved).and(result)
}

fn check_changes(
    console: &mut impl DisplayConsole,
    composition: CompositionDisplay<'_>,
    initial: Desktop,
    topologies: &[Topology],
    resolutions: &[Resolution],
) -> io::Result<DisplayChanges> {
    let mut topology_steps = Vec::new();
    for &topology in topologies {
        let result = console.set_topology(topology)?;
        console.settle(Duration::from_secs(8))?;
        let observed = console.observe()?;
        let updates = if result == 0 {
            check_attached(console, &observed, composition)?
        } else {
            None
        };
        topology_steps.push(TopologyStep {
            topology,
            result,
            observed,
            updates,
        });
    }
    let before_modes = console.observe()?;
    let mut modes = Vec::new();
    for display in &before_modes.attached {
        for &size in resolutions {
            if display.current.resolution != size {
                modes.push(check_mode(console, &display.name, size, composition)?);
            }
        }
    }
    Ok(DisplayChanges {
        initial,
        topologies: topology_steps,
        before_modes,
        modes,
    })
}

fn check_mode(
    console: &mut impl DisplayConsole,
    device: &str,
    requested: Resolution,
    composition: CompositionDisplay<'_>,
) -> io::Result<ModeStep> {
    let saved = console.save_mode(device)?;
    let tested = console.change_mode(device, requested, true)?;
    let applied = console.change_mode(device, requested, false)?;
    let result = finish_mode(console, device, requested, tested, applied, composition);
    if applied == 0 {
        console.restore_mode(device, saved)?;
        console.settle(Duration::from_secs(5))?;
    }
    result
}

fn finish_mode(
    console: &mut impl DisplayConsole,
    device: &str,
    requested: Resolution,
    tested: i32,
    applied: i32,
    composition: CompositionDisplay<'_>,
) -> io::Result<ModeStep> {
    console.settle(Duration::from_secs(5))?;
    let observed = console.observe()?;
    let updates = if applied == 0 && at_resolution(&observed, device, requested) {
        check_attached(console, &observed, composition)?
    } else {
        None
    };
    Ok(ModeStep {
        device: device.into(),
        requested,
        tested,
        applied,
        observed,
        updates,
    })
}

fn check_attached(
    console: &mut impl PaintConsole,
    desktop: &Desktop,
    composition: CompositionDisplay<'_>,
) -> io::Result<Option<Updates>> {
    desktop
        .attached
        .iter()
        .find(|display| composition.matches(display))
        .map(|display| desktop_updates(console, &display.name))
        .transpose()
}

#[cfg(test)]
mod tests;

/// The whole workload runs in one console worker so restoration does not
/// depend on a second request from the host.
#[derive(Clone, Debug, Deserialize, Eq, PartialEq, Serialize)]
#[serde(tag = "plan", rename_all = "kebab-case", deny_unknown_fields)]
pub enum Workload {
    DesktopUpdates {
        display: Option<String>,
    },
    DisplayChanges {
        #[serde(default, skip_serializing_if = "Option::is_none")]
        display: Option<String>,
        topologies: Vec<Topology>,
        resolutions: Vec<Resolution>,
    },
}

impl Workload {
    pub fn display(&self) -> Option<&str> {
        match self {
            Self::DesktopUpdates { display } | Self::DisplayChanges { display, .. } => display.as_deref(),
        }
    }
}

#[derive(Debug, Deserialize, Serialize)]
pub struct DisplayPrecondition {
    pub attached: Vec<String>,
}

impl std::fmt::Display for DisplayPrecondition {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(
            f,
            "expected exactly one attached display on the bound adapter; attached displays: {:?}",
            self.attached
        )
    }
}

pub fn select_display<'a>(
    explicit: Option<&'a str>,
    attached: &'a [(String, bool)],
    sources: &[String],
) -> Result<&'a str, DisplayPrecondition> {
    if let Some(explicit) = explicit {
        return Ok(explicit);
    }
    let mut matches = attached
        .iter()
        .map(|(name, _)| name.as_str())
        .filter(|name| sources.iter().any(|source| source.eq_ignore_ascii_case(name)));
    if let (Some(name), None) = (matches.next(), matches.next()) {
        return Ok(name);
    }
    Err(DisplayPrecondition {
        attached: attached.iter().map(|(name, _)| name.clone()).collect(),
    })
}

#[derive(Debug, Deserialize, Serialize)]
#[serde(tag = "plan", content = "observations", rename_all = "kebab-case")]
pub enum Observations {
    DesktopUpdates(Updates),
    DisplayChanges(DisplayChanges),
}

#[derive(Debug, Deserialize, Serialize)]
pub struct WorkerReceipt {
    pub session_id: u32,
    pub observations: Observations,
}

#[derive(Deserialize)]
struct Adapter {
    instance_id: String,
    luid: Option<String>,
    luid_error: serde_json::Value,
}

pub fn adapter_luid(value: &serde_json::Value, instance: &str) -> Option<u64> {
    let adapters: Vec<Adapter> = serde_json::from_value(value.get("adapters")?.clone()).ok()?;
    let mut matched = adapters
        .iter()
        .filter(|adapter| adapter.instance_id.eq_ignore_ascii_case(instance));
    let entry = matched.next()?;
    if matched.next().is_some() || !entry.luid_error.is_null() {
        return None;
    }
    let (high, low) = entry.luid.as_deref()?.split_once(':')?;
    if high.len() != 8 || low.len() != 8 {
        return None;
    }
    Some((u64::from(u32::from_str_radix(high, 16).ok()?) << 32) | u64::from(u32::from_str_radix(low, 16).ok()?))
}
