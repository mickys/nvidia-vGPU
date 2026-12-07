//! Offline reports for decoded DxgKrnl events and OSVGPU trace strings.

use std::collections::{BTreeMap, BTreeSet};

use serde::{Deserialize, Serialize};

/// Manifest-rendered event fields in payload order. Names may repeat.
#[derive(Clone, Debug, Deserialize, PartialEq, Eq, Serialize)]
pub struct Event {
    pub provider: String,
    pub id: u16,
    pub opcode: u8,
    pub pid: u32,
    pub task: String,
    pub fields: Vec<(String, String)>,
}

impl Event {
    fn field(&self, name: &str) -> Option<&str> {
        self.fields
            .iter()
            .find(|(key, _)| key == name)
            .map(|(_, value)| value.as_str())
    }

    fn joined(&self, name: &str) -> String {
        self.fields
            .iter()
            .filter(|(key, _)| key == name)
            .map(|(_, value)| value.as_str())
            .collect::<Vec<_>>()
            .join(" ")
    }
}

const DXGKRNL: &str = "Microsoft-Windows-DxgKrnl";
const KERNEL_PROCESS: &str = "Microsoft-Windows-Kernel-Process";

#[derive(Debug, PartialEq, Eq)]
pub struct BlitReport {
    pub lines: Vec<String>,
    pub tally: Vec<(String, usize)>,
}

pub fn dwm_blits(events: &[Event], dwm: &BTreeSet<u32>) -> BlitReport {
    let mut lines = Vec::new();
    let mut counts = BTreeMap::new();
    for event in events
        .iter()
        .filter(|event| event.provider == DXGKRNL && dwm.contains(&event.pid))
    {
        let field = |name: &'static str| event.joined(name);
        let rectangle = |names: [&'static str; 4]| names.map(field).join(",");
        let line = match event.id {
            166 => format!(
                "166 submit={} redirected={} flags={} src={} dst={} subrects={}",
                field("bSubmit"),
                field("bRedirectedPresent"),
                field("Flags"),
                rectangle(["Source.Left", "Source.Top", "Source.Right", "Source.Bottom"]),
                rectangle(["Dest.Left", "Dest.Top", "Dest.Right", "Dest.Bottom"]),
                field("SubRectCount"),
            ),
            167 => format!(
                "167 final={} count={} left={} top={} right={} bottom={}",
                field("FinalEvent"),
                field("RectCount"),
                field("Left"),
                field("Top"),
                field("Right"),
                field("Bottom"),
            ),
            _ => continue,
        };
        *counts.entry(line.clone()).or_default() += 1;
        lines.push(line);
    }
    let mut tally: Vec<_> = counts.into_iter().collect();
    tally.sort_by_key(|(_, count)| std::cmp::Reverse(*count));
    BlitReport { lines, tally }
}

#[derive(Debug, PartialEq, Eq)]
pub struct TerminalDevice<'a> {
    pub pid: u32,
    pub id: u16,
    pub opcode: u8,
    pub device: Option<&'a str>,
    pub adapter: Option<&'a str>,
    pub client_type: Option<&'a str>,
}

#[derive(Debug, PartialEq, Eq)]
pub struct ReasonReport<'a> {
    pub events: usize,
    pub errors: BTreeMap<(&'a str, &'a str), usize>,
    pub last_error: Option<&'a Event>,
    pub first_device: Option<&'a Event>,
    pub adapters: Vec<&'a Event>,
    pub terminal_devices: Vec<TerminalDevice<'a>>,
}

pub fn reason14_report<'a>(events: &'a [Event], process_names: &'a BTreeMap<u32, String>) -> ReasonReport<'a> {
    let mut names: BTreeMap<_, _> = process_names.iter().map(|(&pid, name)| (pid, name.as_str())).collect();
    for event in events
        .iter()
        .filter(|event| event.provider == KERNEL_PROCESS && event.id <= 2)
    {
        let pid = event.fields.first().and_then(|(_, value)| value.parse().ok());
        let image = event
            .fields
            .iter()
            .map(|(_, value)| value.as_str())
            .find(|value| value.to_ascii_lowercase().contains(".exe"));
        if let Some((pid, image)) = pid.zip(image) {
            names.insert(pid, image.rsplit(['\\', '/']).next().unwrap_or(image));
        }
    }

    let mut report = ReasonReport {
        events: 0,
        errors: BTreeMap::new(),
        last_error: None,
        first_device: None,
        adapters: Vec::new(),
        terminal_devices: Vec::new(),
    };
    let mut adapters = BTreeSet::new();
    for event in events.iter().filter(|event| event.provider == DXGKRNL) {
        report.events += 1;
        let name = names.get(&event.pid).copied().unwrap_or_default();
        if event.id == 467 {
            let reason = event.fields.last().map_or("", |(_, value)| value.as_str());
            *report.errors.entry((reason, name)).or_default() += 1;
            report.last_error = Some(event);
        }
        let adapter = event.field("pDxgAdapter").filter(|value| !value.is_empty());
        if event.task.contains("Adapter") && adapter.is_some_and(|adapter| adapters.insert(adapter)) {
            report.adapters.push(event);
        }
        if event.task == "Device" {
            report.first_device.get_or_insert(event);
            if name.to_ascii_lowercase().contains("windowsterminal") && report.terminal_devices.len() < 80 {
                report.terminal_devices.push(TerminalDevice {
                    pid: event.pid,
                    id: event.id,
                    opcode: event.opcode,
                    device: event.field("hDevice"),
                    adapter,
                    client_type: event.field("ClientType"),
                });
            }
        }
    }
    report
}

fn percentile_index(len: usize, percent: usize) -> usize {
    let rank = len - 1;
    rank / 100 * percent + rank % 100 * percent / 100
}

#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct PresentGroup<'a> {
    pub pid: u32,
    pub callback: &'a str,
    pub flags: u64,
    pub source: &'a str,
    pub destination: &'a str,
    pub requested: bool,
    pub status: u64,
}

#[derive(Debug, PartialEq)]
pub struct PresentTiming<'a> {
    pub group: PresentGroup<'a>,
    pub process: &'a str,
    pub count: usize,
    pub median_us: f64,
    pub p95_us: f64,
}

fn bit(value: &str) -> Option<bool> {
    match value {
        "0" => Some(false),
        "1" => Some(true),
        _ => None,
    }
}

fn hexadecimal(value: &str) -> Option<u64> {
    u64::from_str_radix(value.strip_prefix("0x")?, 16).ok()
}

fn present(payload: &str, pid: u32) -> Option<(PresentGroup<'_>, u64)> {
    let mut columns = payload.split_ascii_whitespace();
    if columns.next()? != "osvgpu-present-v2" {
        return None;
    }
    let fields = columns
        .map(|field| field.split_once('='))
        .collect::<Option<BTreeMap<_, _>>>()?;
    let (begin, end) = fields.get("qpc")?.split_once(',')?;
    let ticks = end.parse::<u64>().ok()?.checked_sub(begin.parse().ok()?)?;
    let size = |name| {
        let (size, _) = fields.get(name)?.split_once(',')?;
        let (width, height) = size.split_once('x')?;
        width.parse::<u32>().ok()?;
        height.parse::<u32>().ok()?;
        Some(size)
    };
    bit(fields.get("runtime_called")?)?;
    let group = PresentGroup {
        pid,
        callback: fields.get("callback")?,
        flags: hexadecimal(fields.get("flags")?)?,
        source: size("src")?,
        destination: size("dst")?,
        requested: bit(fields.get("dst_requested")?)?,
        status: hexadecimal(fields.get("hr")?)?,
    };
    Some((group, ticks))
}

/// Read tracerpt CSV where column ten contains a hexadecimal process ID.
pub fn umd_present_csv<'a>(
    csv: &'a str,
    names: &'a BTreeMap<u32, String>,
    qpc_frequency: u64,
) -> Result<Vec<PresentTiming<'a>>, &'static str> {
    let records = csv.lines().filter_map(|line| {
        let marker = line.find("osvgpu-present-v2 ")?;
        let payload = &line[marker..];
        let pid = super::flip_order::csv_row(&mut { line }).ok()?;
        let pid = u32::from_str_radix(pid.get(9)?.trim_start_matches("0x"), 16).ok()?;
        Some((pid, payload.split('"').next()?.trim()))
    });
    umd_present_callbacks(records, names, qpc_frequency)
}

/// Input pairs contain the ETW header PID and the rendered message string.
pub fn umd_present_callbacks<'a>(
    records: impl IntoIterator<Item = (u32, &'a str)>,
    names: &'a BTreeMap<u32, String>,
    qpc_frequency: u64,
) -> Result<Vec<PresentTiming<'a>>, &'static str> {
    if qpc_frequency == 0 {
        return Err("zero QPC frequency");
    }
    let mut groups = BTreeMap::<_, Vec<_>>::new();
    for (pid, payload) in records {
        if let Some((group, ticks)) = present(payload, pid) {
            groups.entry(group).or_default().push(ticks);
        }
    }
    Ok(groups
        .into_iter()
        .map(|(group, mut ticks)| {
            ticks.sort_unstable();
            let count = ticks.len();
            let micros = |percent| ticks[percentile_index(count, percent)] as f64 * 1e6 / qpc_frequency as f64;
            PresentTiming {
                process: names.get(&group.pid).map_or("?", String::as_str),
                group,
                count,
                median_us: micros(50),
                p95_us: micros(95),
            }
        })
        .collect())
}

#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum UploadGroup<'a> {
    Operation {
        op: &'a str,
        dst_usage: u32,
        src_usage: i32,
        dst_gpu: bool,
    },
    Process {
        exe: &'a str,
        op: &'a str,
        dst_gpu: bool,
    },
    Texture {
        op: &'a str,
        format: u32,
        bind: u64,
    },
    ProcessWaits {
        exe: &'a str,
    },
    Layout {
        exe: &'a str,
        op: &'a str,
        dst_flags: u64,
        src_flags: u64,
        dst_primary: bool,
        src_primary: bool,
    },
    Failure {
        op: &'a str,
        status: u64,
        exe: &'a str,
    },
}

#[derive(Debug, PartialEq, Eq)]
pub struct UploadTiming {
    pub count: usize,
    pub total_us: u128,
    pub median_us: u64,
    pub p95_us: u64,
    pub max_us: u64,
    pub waits: usize,
    pub wait_us: u128,
}

impl UploadTiming {
    fn of(mut times: Vec<u64>) -> Self {
        times.sort_unstable();
        let count = times.len();
        let waits = &times[times.partition_point(|&us| us < 1000)..];
        let sum = |values: &[u64]| values.iter().map(|&us| u128::from(us)).sum();
        Self {
            count,
            total_us: sum(&times),
            median_us: times[percentile_index(count, 50)],
            p95_us: times[percentile_index(count, 95)],
            max_us: times[count - 1],
            waits: waits.len(),
            wait_us: sum(waits),
        }
    }
}

#[derive(Debug, PartialEq, Eq)]
pub struct UploadReport<'a> {
    pub events: usize,
    pub groups: BTreeMap<UploadGroup<'a>, UploadTiming>,
}

fn upload(payload: &str) -> Option<(u64, Vec<UploadGroup<'_>>)> {
    let payload = payload.strip_prefix("osvgpu-upload-v1 ")?;
    let (fields, exe) = payload.split_once(" exe=")?;
    let exe = exe.split(['"', ',']).next()?.trim();
    if exe.is_empty() {
        return None;
    }
    let fields = fields
        .split_ascii_whitespace()
        .map(|field| field.split_once('='))
        .collect::<Option<BTreeMap<_, _>>>()?;
    let op = *fields.get("op")?;
    let us = fields.get("us")?.parse().ok()?;
    let dst_gpu = bit(fields.get("dst_gpu")?)?;
    let status = hexadecimal(fields.get("status")?)?;
    let mut groups = vec![
        UploadGroup::Operation {
            op,
            dst_usage: fields.get("dst_usage")?.parse().ok()?,
            src_usage: fields.get("src_usage")?.parse().ok()?,
            dst_gpu,
        },
        UploadGroup::Process { exe, op, dst_gpu },
    ];
    if dst_gpu && matches!(op, "update" | "copy") {
        groups.push(UploadGroup::Texture {
            op,
            format: fields.get("fmt")?.parse().ok()?,
            bind: hexadecimal(fields.get("dst_bind")?)?,
        });
    }
    if us >= 1000 {
        groups.push(UploadGroup::ProcessWaits { exe });
    }
    if op.starts_with("copy") || op == "present-wait" {
        groups.push(UploadGroup::Layout {
            exe,
            op,
            dst_flags: hexadecimal(fields.get("dst_flags")?)?,
            src_flags: hexadecimal(fields.get("src_flags")?)?,
            dst_primary: bit(fields.get("dst_primary")?)?,
            src_primary: bit(fields.get("src_primary")?)?,
        });
    }
    if status != 0 {
        groups.push(UploadGroup::Failure { op, status, exe });
    }
    Some((us, groups))
}

/// Read the provider strings from tracerpt CSV.
pub fn upload_csv(csv: &str) -> UploadReport<'_> {
    upload_and_map_summary(csv.lines().filter_map(|line| {
        let marker = line.find("osvgpu-upload-v1 ")?;
        line[marker..].split('"').next()
    }))
}

/// Input messages are the rendered OSVGPU provider strings, one per event.
pub fn upload_and_map_summary<'a>(records: impl IntoIterator<Item = &'a str>) -> UploadReport<'a> {
    let mut events = 0;
    let mut groups = BTreeMap::<_, Vec<_>>::new();
    for (us, keys) in records.into_iter().filter_map(upload) {
        events += 1;
        for key in keys {
            groups.entry(key).or_default().push(us);
        }
    }
    let mut groups: BTreeMap<_, _> = groups
        .into_iter()
        .map(|(key, times)| (key, UploadTiming::of(times)))
        .collect();
    let mut layouts: Vec<_> = groups
        .iter()
        .filter(|(key, _)| matches!(key, UploadGroup::Layout { .. }))
        .map(|(key, timing)| (std::cmp::Reverse(timing.count), key.clone()))
        .collect();
    layouts.sort_unstable();
    for (_, key) in layouts.into_iter().skip(24) {
        groups.remove(&key);
    }
    UploadReport { events, groups }
}

#[cfg(test)]
#[path = "trace_reports_cases.rs"]
mod tests;
