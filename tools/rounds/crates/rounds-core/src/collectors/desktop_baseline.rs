//! Offline boot and desktop load summaries from desktop_baseline/measure.py.
use serde::de::{MapAccess, Visitor};
use serde::{Deserialize, Deserializer, Serialize};
use serde_json::Value;
use std::collections::{BTreeMap, BTreeSet};

#[derive(Debug, Deserialize)]
pub struct DesktopRow {
    pub utc: i64,
    pub dwm_pid: Option<Vec<i64>>,
    #[serde(flatten)]
    pub event: DesktopEvent,
}

#[derive(Debug, Deserialize)]
#[serde(tag = "event", rename_all = "snake_case")]
pub enum DesktopEvent {
    Sample {
        tray_ms: f64,
        progman_ms: f64,
        start_host: bool,
    },
    Displays {
        attached: Vec<String>,
    },
    Phase {
        edge: String,
        name: String,
        frames: Option<String>,
    },
    Drag {
        moves: u64,
        move_gap_ms_p50: Option<f64>,
        move_gap_ms_p95: Option<f64>,
        move_gap_ms_max: Option<f64>,
        seconds: f64,
    },
    StartOpen {
        latency_ms: f64,
    },
    #[serde(other)]
    Other,
}

#[derive(Debug, Deserialize)]
pub struct SystemRow {
    pub utc: i64,
    pub interval_ms: u64,
    pub cpu_percent: Option<f64>,
    pub disk_busy_percent: Option<f64>,
    pub dwm_ms: u64,
    pub explorer_ms: u64,
    pub dwm_pids: Option<Vec<i64>>,
    #[serde(default, deserialize_with = "ordered_cpu")]
    pub top_ms: Vec<(String, u64)>,
}

fn ordered_cpu<'de, D: Deserializer<'de>>(deserializer: D) -> Result<Vec<(String, u64)>, D::Error> {
    struct OrderedMap;
    impl<'de> Visitor<'de> for OrderedMap {
        type Value = Vec<(String, u64)>;

        fn expecting(&self, formatter: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
            formatter.write_str("a mapping of process names to CPU milliseconds")
        }

        fn visit_map<M: MapAccess<'de>>(self, mut map: M) -> Result<Self::Value, M::Error> {
            let mut entries = Vec::new();
            while let Some(entry) = map.next_entry()? {
                entries.push(entry);
            }
            Ok(entries)
        }
    }

    struct Cpu(Vec<(String, u64)>);
    impl<'de> Deserialize<'de> for Cpu {
        fn deserialize<D: Deserializer<'de>>(d: D) -> Result<Self, D::Error> {
            d.deserialize_map(OrderedMap).map(Self)
        }
    }
    Ok(Option::<Cpu>::deserialize(deserializer)?.map_or_else(Vec::new, |cpu| cpu.0))
}

#[derive(Debug, Deserialize)]
pub struct Timing {
    pub start: f64,
    pub start_to_agent_s: f64,
    pub samples: Vec<HostSample>,
}

#[derive(Debug, Deserialize)]
pub struct HostSample {
    pub load: String,
    pub running: String,
    pub vgpu_gpu_percent: Option<f64>,
}

#[derive(Debug, Deserialize)]
pub struct Events {
    pub boot_utc: Option<i64>,
    pub logon_utc: Vec<i64>,
    pub process_start: Vec<ProcessStart>,
    pub dwm_exits: Vec<DwmExit>,
    pub app_faults: Vec<AppFault>,
    pub display_modules: Vec<String>,
    pub umd_processes: Vec<String>,
    // Passed through unchanged from the guest event envelope.
    pub video: Value,
    pub boot_performance: Value,
    pub bugchecks: usize,
}

#[derive(Debug, Deserialize)]
pub struct ProcessStart {
    pub name: String,
    pub utc: i64,
}

#[derive(Debug, Deserialize)]
pub struct DwmExit {
    pub utc: i64,
    pub message: String,
}

#[derive(Debug, Deserialize)]
pub struct AppFault {
    pub app: String,
    pub code: String,
    pub module: String,
}

#[derive(Debug, Serialize)]
pub struct BootSummary<'a> {
    pub start_to_agent_s: f64,
    pub start_to_kernel_boot_s: Option<f64>,
    pub start_to_logon_s: Option<f64>,
    pub start_to_explorer_s: Option<f64>,
    pub start_to_first_probe_s: Option<f64>,
    pub start_to_usable_desktop_s: Option<f64>,
    pub probe_tray_ms_p95: Option<f64>,
    pub probe_tray_unanswered: usize,
    pub dwm_exits: usize,
    pub dwm_exit_codes: BTreeSet<&'a str>,
    pub dwm_fault_modules: BTreeSet<&'a str>,
    pub first_dwm_exit_s: Option<f64>,
    pub last_dwm_exit_s: Option<f64>,
    pub dwm_exit_message: Option<&'a str>,
    pub dwm_distinct_pids_sampled: usize,
    pub dwm_modules: &'a [String],
    pub processes_with_our_umd: &'a [String],
    pub video: &'a Value,
    pub boot_performance: &'a Value,
    pub bugchecks: usize,
    pub sampled_seconds: u64,
    pub cpu_s_by_process: BTreeMap<String, f64>,
    pub logon_window: BootWindow,
    pub settled_window: BootWindow,
    pub vgpu_gpu_percent: GpuSummary,
    pub host_load_first_last: Option<[&'a str; 2]>,
    pub host_running_round_domains: Option<&'a str>,
}

#[derive(Debug, Serialize)]
pub struct BootWindow {
    pub from_start_s: Option<[f64; 2]>,
    pub guest_cpu_percent_mean: Option<f64>,
    pub guest_cpu_percent_p95: Option<f64>,
    pub disk_busy_percent_mean: Option<f64>,
    pub disk_busy_percent_p95: Option<f64>,
    pub top_cpu_s: BTreeMap<String, f64>,
}

#[derive(Debug, Serialize)]
pub struct GpuSummary {
    pub samples: usize,
    pub mean: Option<f64>,
    pub max: Option<f64>,
}

#[derive(Debug, Serialize, Default)]
pub struct PhaseSummary<'a> {
    #[serde(flatten)]
    pub phase: Option<PhaseMetrics<'a>>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub window_moves: Option<WindowMoves>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub open_latency_ms: Option<OpenLatency>,
}

#[derive(Debug, Serialize)]
pub struct PhaseMetrics<'a> {
    pub seconds: f64,
    pub dwm_pid_begin: Option<&'a [i64]>,
    pub dwm_pid_end: Option<&'a [i64]>,
    pub frames_begin: Option<&'a str>,
    pub frames_end: Option<&'a str>,
    pub presents: BTreeMap<&'a str, PresentMetrics>,
    #[serde(flatten)]
    pub cpu: Option<PhaseCpu>,
    pub vgpu_gpu_percent_samples: Vec<f64>,
}

#[derive(Debug, Serialize)]
pub struct PresentMetrics {
    pub count: usize,
    pub per_s: f64,
    pub frame_ms_p50: Option<f64>,
    pub frame_ms_p95: Option<f64>,
    pub frame_ms_max: Option<f64>,
}

#[derive(Debug, Serialize)]
pub struct PhaseCpu {
    pub cpu_percent_of_guest_mean: f64,
    pub dwm_percent_of_one_cpu: f64,
    pub explorer_percent_of_one_cpu: f64,
    pub top_cpu_s: BTreeMap<String, f64>,
}

#[derive(Debug, Serialize)]
pub struct WindowMoves {
    pub event: &'static str,
    pub moves: u64,
    pub move_gap_ms_p50: Option<f64>,
    pub move_gap_ms_p95: Option<f64>,
    pub move_gap_ms_max: Option<f64>,
    pub utc: i64,
    pub seconds: f64,
}

#[derive(Debug, Serialize)]
pub struct OpenLatency {
    pub cycles: usize,
    pub opened: usize,
    pub p50: Option<f64>,
    pub max: Option<f64>,
    pub all: Vec<f64>,
}

/// The legacy reader replaces non-ASCII bytes and skips malformed JSON lines.
pub fn jsonl<T: serde::de::DeserializeOwned>(bytes: &[u8]) -> Result<Vec<T>, serde_json::Error> {
    let text: String = bytes
        .iter()
        .map(|&byte| if byte.is_ascii() { char::from(byte) } else { '\u{fffd}' })
        .collect();
    super::split_lines(&text)
        .filter_map(|line| match serde_json::from_str(line) {
            Err(error) if error.is_syntax() || error.is_eof() => None,
            result => Some(result),
        })
        .collect()
}

fn rounded(value: f64) -> f64 {
    // Decimal formatting rounds the original binary float, without first multiplying by ten.
    format!("{value:.1}").parse().expect("formatted float")
}

fn percentile(values: &[f64], fraction: f64) -> Option<f64> {
    let mut ordered = values.to_vec();
    ordered.sort_by(f64::total_cmp);
    let index = ((ordered.len() as f64 * fraction) as usize).min(ordered.len().saturating_sub(1));
    ordered.get(index).copied().map(rounded)
}

fn mean(values: &[f64]) -> Option<f64> {
    (!values.is_empty()).then(|| rounded(values.iter().sum::<f64>() / values.len() as f64))
}

fn max(values: &[f64]) -> Option<f64> {
    values.iter().copied().max_by(f64::total_cmp)
}

fn top_cpu(rows: &[&SystemRow], limit: usize) -> BTreeMap<String, f64> {
    let mut names = Vec::<(&str, u128)>::new();
    let mut indexes = BTreeMap::new();
    for row in rows {
        for (name, ms) in &row.top_ms {
            let next = names.len();
            let index = *indexes.entry(name.as_str()).or_insert_with(|| {
                names.push((name, 0));
                next
            });
            names[index].1 += u128::from(*ms);
        }
    }
    // Stable sort preserves first observation when totals tie at the limit.
    names.sort_by_key(|(_, ms)| std::cmp::Reverse(*ms));
    names
        .into_iter()
        .take(limit)
        .map(|(name, ms)| (name.to_owned(), rounded(ms as f64 / 1000.0)))
        .collect()
}

fn boot_window(rows: &[&SystemRow], since: impl Fn(i64) -> f64) -> BootWindow {
    let cpu: Vec<_> = rows.iter().filter_map(|row| row.cpu_percent).collect();
    let disk: Vec<_> = rows.iter().filter_map(|row| row.disk_busy_percent).collect();
    BootWindow {
        from_start_s: rows
            .first()
            .zip(rows.last())
            .map(|(first, last)| [since(first.utc), since(last.utc)]),
        guest_cpu_percent_mean: mean(&cpu),
        guest_cpu_percent_p95: percentile(&cpu, 0.95),
        disk_busy_percent_mean: mean(&disk),
        disk_busy_percent_p95: percentile(&disk, 0.95),
        top_cpu_s: top_cpu(rows, 6),
    }
}

pub fn summarise_boot<'a>(
    timing: &'a Timing,
    events: &'a Events,
    desktop: &[DesktopRow],
    system: &[SystemRow],
    offset_ms: f64,
) -> BootSummary<'a> {
    let since = |utc: i64| rounded((utc as f64 + offset_ms - timing.start * 1000.0) / 1000.0);
    let usable = desktop
        .windows(6)
        .find(|rows| {
            rows.iter().all(|row| {
                matches!(
                    row.event, DesktopEvent::Sample { tray_ms, progman_ms, start_host: true }
                        if (0.0..250.0).contains(&tray_ms) && (0.0..250.0).contains(&progman_ms)
                )
            })
        })
        .map(|rows| since(rows[0].utc));
    let tray: Vec<_> = desktop
        .iter()
        .filter_map(|row| match row.event {
            DesktopEvent::Sample { tray_ms, .. } => Some(tray_ms),
            _ => None,
        })
        .collect();
    let answered: Vec<_> = tray.iter().copied().filter(|&ms| ms >= 0.0).collect();
    let dwm_faults = events
        .app_faults
        .iter()
        .filter(|fault| fault.app.eq_ignore_ascii_case("dwm.exe"));
    let dwm_pids: BTreeSet<_> = system.iter().flat_map(|row| row.dwm_pids.iter().flatten()).collect();
    let gpu: Vec<_> = timing
        .samples
        .iter()
        .filter_map(|sample| sample.vgpu_gpu_percent)
        .collect();
    let rows: Vec<_> = system.iter().collect();
    BootSummary {
        start_to_agent_s: timing.start_to_agent_s,
        start_to_kernel_boot_s: events.boot_utc.map(since),
        start_to_logon_s: events.logon_utc.first().copied().map(since),
        start_to_explorer_s: events
            .process_start
            .iter()
            .filter(|p| p.name == "explorer")
            .map(|p| p.utc)
            .min()
            .map(since),
        start_to_first_probe_s: desktop.first().map(|row| since(row.utc)),
        start_to_usable_desktop_s: usable,
        probe_tray_ms_p95: percentile(&answered, 0.95),
        probe_tray_unanswered: tray.iter().filter(|&&ms| ms == -2.0).count(),
        dwm_exits: events.dwm_exits.len(),
        dwm_exit_codes: dwm_faults.clone().map(|f| f.code.as_str()).collect(),
        dwm_fault_modules: dwm_faults.map(|f| f.module.as_str()).collect(),
        first_dwm_exit_s: events.dwm_exits.first().map(|row| since(row.utc)),
        last_dwm_exit_s: events.dwm_exits.last().map(|row| since(row.utc)),
        dwm_exit_message: events.dwm_exits.last().map(|row| row.message.as_str()),
        dwm_distinct_pids_sampled: dwm_pids.len(),
        dwm_modules: &events.display_modules,
        processes_with_our_umd: &events.umd_processes,
        video: &events.video,
        boot_performance: &events.boot_performance,
        bugchecks: events.bugchecks,
        sampled_seconds: (system.iter().map(|row| u128::from(row.interval_ms)).sum::<u128>() as f64 / 1000.0)
            .round_ties_even() as u64,
        cpu_s_by_process: top_cpu(&rows, 12),
        logon_window: boot_window(&rows[..rows.len().min(30)], since),
        settled_window: boot_window(&rows[rows.len().saturating_sub(60)..], since),
        vgpu_gpu_percent: GpuSummary {
            samples: gpu.len(),
            mean: mean(&gpu),
            max: max(&gpu),
        },
        host_load_first_last: timing
            .samples
            .first()
            .zip(timing.samples.last())
            .map(|(first, last)| [first.load.as_str(), last.load.as_str()]),
        host_running_round_domains: timing.samples.last().map(|row| row.running.as_str()),
    }
}

#[derive(Debug)]
pub enum LoadError {
    InvalidPresent(usize),
    ZeroPhaseDuration(String),
    InvalidCpuWindow(String),
}

impl std::fmt::Display for LoadError {
    fn fmt(&self, out: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::InvalidPresent(line) => write!(out, "invalid Present record on line {line}"),
            Self::ZeroPhaseDuration(name) => write!(out, "zero duration in Present phase {name}"),
            Self::InvalidCpuWindow(name) => {
                write!(out, "missing CPU percentage or zero system interval in phase {name}")
            }
        }
    }
}

impl std::error::Error for LoadError {}

#[derive(Clone, Copy)]
struct PhaseEdge<'a> {
    utc: i64,
    frames: Option<&'a str>,
    dwm_pid: Option<&'a [i64]>,
}

pub fn summarise_load<'a>(
    desktop: &'a [DesktopRow],
    gpu: &[(f64, f64)],
    presents_text: &'a str,
    system: &[SystemRow],
) -> Result<BTreeMap<&'a str, PhaseSummary<'a>>, LoadError> {
    let mut dwm_pids: BTreeSet<_> = system
        .iter()
        .flat_map(|row| row.dwm_pids.iter().flatten().copied())
        .collect();
    let mut begins = BTreeMap::new();
    let mut phases = BTreeMap::new();
    let mut moves = None;
    let mut latencies = Vec::new();
    for row in desktop {
        dwm_pids.extend(row.dwm_pid.iter().flatten().copied());
        match &row.event {
            DesktopEvent::Phase { edge, name, frames } => {
                let marker = PhaseEdge {
                    utc: row.utc,
                    frames: frames.as_deref(),
                    dwm_pid: row.dwm_pid.as_deref(),
                };
                if edge == "begin" {
                    begins.insert(name.as_str(), marker);
                } else if let Some(first) = begins.get(name.as_str()) {
                    phases.insert(name.as_str(), (*first, marker));
                }
            }
            DesktopEvent::Drag {
                moves: count,
                move_gap_ms_p50,
                move_gap_ms_p95,
                move_gap_ms_max,
                seconds,
            } => {
                moves = Some(WindowMoves {
                    event: "drag",
                    moves: *count,
                    move_gap_ms_p50: *move_gap_ms_p50,
                    move_gap_ms_p95: *move_gap_ms_p95,
                    move_gap_ms_max: *move_gap_ms_max,
                    utc: row.utc,
                    seconds: *seconds,
                });
            }
            DesktopEvent::StartOpen { latency_ms } => latencies.push(*latency_ms),
            _ => {}
        }
    }

    let mut presents = BTreeMap::<_, Vec<_>>::new();
    for (index, line) in presents_text.split('\n').enumerate() {
        let fields: Vec<_> = line.split_whitespace().collect();
        if let [name, pid, utc, ticks] = fields[..] {
            let error = |_| LoadError::InvalidPresent(index + 1);
            let name = if dwm_pids.contains(&pid.parse().map_err(error)?) {
                "dwm"
            } else {
                name
            };
            presents
                .entry(name)
                .or_default()
                .push((utc.parse::<i64>().map_err(error)?, ticks.parse::<i64>().map_err(error)?));
        }
    }

    let mut result = BTreeMap::<_, PhaseSummary<'_>>::new();
    for (name, (first, last)) in phases {
        let inside = |utc| (first.utc..=last.utc).contains(&utc);
        let seconds = (i128::from(last.utc) - i128::from(first.utc)) as f64 / 1000.0;
        let mut metrics = BTreeMap::new();
        for (&process, stamps) in &presents {
            let mut ticks: Vec<_> = stamps
                .iter()
                .filter(|&&(utc, _)| inside(utc))
                .map(|&(_, ticks)| ticks)
                .collect();
            if ticks.is_empty() {
                continue;
            }
            if seconds == 0.0 {
                return Err(LoadError::ZeroPhaseDuration(name.into()));
            }
            ticks.sort_unstable();
            let gaps: Vec<_> = ticks
                .windows(2)
                .map(|pair| (i128::from(pair[1]) - i128::from(pair[0])) as f64 / 10000.0)
                .collect();
            metrics.insert(
                process,
                PresentMetrics {
                    count: ticks.len(),
                    per_s: rounded(ticks.len() as f64 / seconds),
                    frame_ms_p50: percentile(&gaps, 0.5),
                    frame_ms_p95: percentile(&gaps, 0.95),
                    frame_ms_max: max(&gaps).map(rounded),
                },
            );
        }
        let window: Vec<_> = system.iter().filter(|row| inside(row.utc)).collect();
        let cpu = if window.is_empty() {
            None
        } else {
            let wall = window.iter().map(|row| u128::from(row.interval_ms)).sum::<u128>() as f64;
            let values: Vec<_> = window.iter().filter_map(|row| row.cpu_percent).collect();
            if wall == 0.0 || values.len() != window.len() {
                return Err(LoadError::InvalidCpuWindow(name.into()));
            }
            Some(PhaseCpu {
                cpu_percent_of_guest_mean: mean(&values).expect("nonempty CPU window"),
                dwm_percent_of_one_cpu: rounded(
                    100.0 * window.iter().map(|row| u128::from(row.dwm_ms)).sum::<u128>() as f64 / wall,
                ),
                explorer_percent_of_one_cpu: rounded(
                    100.0 * window.iter().map(|row| u128::from(row.explorer_ms)).sum::<u128>() as f64 / wall,
                ),
                top_cpu_s: top_cpu(&window, 8),
            })
        };
        result.entry(name).or_default().phase = Some(PhaseMetrics {
            seconds: rounded(seconds),
            dwm_pid_begin: first.dwm_pid,
            dwm_pid_end: last.dwm_pid,
            frames_begin: first.frames,
            frames_end: last.frames,
            presents: metrics,
            cpu,
            vgpu_gpu_percent_samples: gpu
                .iter()
                .filter(|&&(t, _)| (first.utc as f64 / 1000.0..=last.utc as f64 / 1000.0).contains(&t))
                .map(|&(_, value)| value)
                .collect(),
        });
    }
    if let Some(moves) = moves {
        result.entry("drag").or_default().window_moves = Some(moves);
    }
    if !latencies.is_empty() {
        let opened: Vec<_> = latencies.iter().copied().filter(|&v| v >= 0.0).collect();
        result.entry("start").or_default().open_latency_ms = Some(OpenLatency {
            cycles: latencies.len(),
            opened: opened.len(),
            p50: percentile(&opened, 0.5),
            max: max(&opened),
            all: latencies,
        });
    }
    Ok(result)
}

pub struct Input<'a> {
    pub slot: &'a str,
    pub config: &'a str,
    pub package_sha256: Option<&'a str>,
    pub first_boot: BootInput<'a>,
    pub measured_boot: BootInput<'a>,
    pub desktop: &'a [DesktopRow],
    pub system: &'a [SystemRow],
    pub load_desktop: &'a [DesktopRow],
    pub load_system: &'a [SystemRow],
    pub presents: &'a str,
    pub load_gpu: &'a [(f64, f64)],
    pub after_load_events: &'a Events,
}

pub struct BootInput<'a> {
    pub timing: &'a Timing,
    pub events: &'a Events,
    pub offset_ms: f64,
}

#[derive(Debug, Serialize)]
pub struct FirstBootSummary {
    pub start_to_agent_s: f64,
    pub start_to_kernel_boot_s: Option<f64>,
    pub start_to_logon_s: Option<f64>,
    pub dwm_exits_by_collection: usize,
}

#[derive(Debug, Serialize)]
pub struct Output<'a> {
    pub slot: &'a str,
    pub config: &'a str,
    pub package_sha256: Option<&'a str>,
    pub first_boot: FirstBootSummary,
    pub boot: BootSummary<'a>,
    pub displays: Option<&'a [String]>,
    pub load: BTreeMap<&'a str, PhaseSummary<'a>>,
    pub load_displays: Option<&'a [String]>,
    pub dwm_exits_after_load: usize,
    pub dwm_modules_after_load: &'a [String],
    pub bugchecks_after_load: usize,
}

pub fn collect(input: Input<'_>) -> Result<Output<'_>, LoadError> {
    let first = input.first_boot;
    let measured = input.measured_boot;
    let since = |utc: i64| rounded((utc as f64 + first.offset_ms - first.timing.start * 1000.0) / 1000.0);
    Ok(Output {
        slot: input.slot,
        config: input.config,
        package_sha256: input.package_sha256,
        first_boot: FirstBootSummary {
            start_to_agent_s: first.timing.start_to_agent_s,
            start_to_kernel_boot_s: first.events.boot_utc.map(since),
            start_to_logon_s: first.events.logon_utc.first().copied().map(since),
            dwm_exits_by_collection: first.events.dwm_exits.len(),
        },
        boot: summarise_boot(
            measured.timing,
            measured.events,
            input.desktop,
            input.system,
            measured.offset_ms,
        ),
        displays: displays(input.desktop),
        load: summarise_load(input.load_desktop, input.load_gpu, input.presents, input.load_system)?,
        load_displays: displays(input.load_desktop),
        dwm_exits_after_load: input.after_load_events.dwm_exits.len(),
        dwm_modules_after_load: &input.after_load_events.display_modules,
        bugchecks_after_load: input.after_load_events.bugchecks,
    })
}

fn displays(rows: &[DesktopRow]) -> Option<&[String]> {
    rows.iter().find_map(|row| match &row.event {
        DesktopEvent::Displays { attached } => Some(attached.as_slice()),
        _ => None,
    })
}

#[cfg(test)]
#[path = "desktop_baseline_cases.rs"]
mod cases;
