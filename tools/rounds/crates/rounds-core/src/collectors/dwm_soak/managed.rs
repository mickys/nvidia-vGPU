//! Managed DWM soak bracket (DESIGN §§6.9, 16.8).

use super::{ADAPTER, UMD, Verdict, judge};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use std::collections::BTreeMap;
use std::io;
use std::time::{Duration, Instant};

/// UTC Windows FILETIME ticks, including for LastBootUpTime and event timestamps.
pub type FileTime = u64;

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct Stamp {
    pub boot_id: String,
    pub utc: FileTime,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct Dwm {
    pub pid: u32,
    pub birth: FileTime,
    pub session: u32,
}

impl Dwm {
    fn legacy_identity(&self) -> Value {
        json!({"pid": self.pid, "start": format!("{}/{}", self.birth, self.session)})
    }
}

#[derive(Debug, Deserialize, Serialize)]
pub struct Logon {
    pub at: Stamp,
    pub dwm: Vec<Dwm>,
}

#[derive(Debug, Deserialize, Serialize)]
pub struct ShellObservation {
    pub session_id: u32,
    pub steps: Vec<ShellStep>,
}

#[derive(Debug, Deserialize, Serialize)]
pub struct ShellStep {
    pub at: Stamp,
    pub name: String,
    pub ok: bool,
    pub detail: String,
    pub taskbar_ms: Option<i64>,
    pub dwm: Vec<Dwm>,
}

#[derive(Debug, Deserialize, Serialize)]
pub struct Timed<T> {
    pub utc: FileTime,
    pub value: T,
}

#[derive(Debug, Deserialize, Serialize)]
pub struct Counters {
    pub committed: Option<i64>,
    pub engine_time: Option<i64>,
}

#[derive(Debug, Deserialize, Serialize)]
pub struct Module {
    pub path: String,
    pub sha256: String,
}

#[derive(Debug, Deserialize, Serialize)]
pub struct EndProcess {
    pub dwm: Dwm,
    pub modules: Vec<Module>,
    /// Counter observations keyed by the exact adapter LUID.
    pub adapters: BTreeMap<u64, Counters>,
}

#[derive(Debug, Deserialize, Serialize)]
pub struct SystemEvent {
    pub source: String,
    pub id: u32,
}

#[derive(Debug, Deserialize, Serialize)]
pub struct End {
    pub at: Stamp,
    pub device_instance: String,
    pub driver_version: String,
    pub problem_code: u32,
    pub dwm: Vec<EndProcess>,
    pub application_faults: Vec<Timed<Value>>,
    pub system_faults: Vec<Timed<SystemEvent>>,
    pub live_kernel_reports: Vec<Timed<String>>,
}

pub struct Installation<'a> {
    pub boot_id: &'a str,
    pub device_instance: &'a str,
    pub driver_version: &'a str,
    /// Same-boot mapping of the installed device to its observed adapter.
    pub adapter_luid: Option<u64>,
    pub umd: &'a Module,
}

/// The managed runner supplies these observations in the console test. The enclosing
/// run job owns the cold boot and passes its existing test deadline to every action.
pub trait Console {
    fn boot_start(&mut self, deadline: Instant) -> io::Result<Stamp>;
    fn logon(&mut self, deadline: Instant) -> io::Result<Logon>;
    fn exercise(&mut self, duration: Duration, deadline: Instant) -> io::Result<Vec<ShellStep>>;
    fn end(&mut self, deadline: Instant) -> io::Result<End>;
}

#[derive(Debug, Deserialize, Serialize)]
pub struct Receipt {
    pub boot_start: Stamp,
    pub logon: Logon,
    pub steps: Vec<ShellStep>,
    pub end: End,
}

fn invalid(message: &str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, message)
}

/// Retain each verified observation even if a later acquisition fails.
#[derive(Default, Debug, Serialize)]
pub struct Bracket {
    pub boot_start: Option<Stamp>,
    pub logon: Option<Logon>,
    pub steps: Option<Vec<ShellStep>>,
    pub end: Option<End>,
}

pub fn collect(
    console: &mut impl Console,
    duration: Duration,
    deadline: Instant,
    bracket: &mut Bracket,
) -> io::Result<()> {
    fn remaining(deadline: Instant) -> io::Result<Duration> {
        deadline
            .checked_duration_since(Instant::now())
            .ok_or_else(|| io::Error::new(io::ErrorKind::TimedOut, "DWM soak test deadline"))
    }

    if duration.is_zero() || duration >= remaining(deadline)? {
        return Err(invalid("DWM shell duration must fit within the test deadline"));
    }
    bracket.boot_start = Some(console.boot_start(deadline)?);
    remaining(deadline)?;
    bracket.logon = Some(console.logon(deadline)?);
    if duration >= remaining(deadline)? {
        return Err(invalid("insufficient test time for DWM shell exercise"));
    }
    bracket.steps = Some(console.exercise(duration, deadline)?);
    remaining(deadline)?;
    bracket.end = Some(console.end(deadline)?);
    remaining(deadline)?;
    Ok(())
}

/// An error is infra (unusable evidence). A completed judge with problems is fail.
pub fn judge_receipt(receipt: &Receipt, installed: &Installation<'_>) -> io::Result<Verdict> {
    let Receipt {
        boot_start,
        logon,
        steps,
        end,
    } = receipt;
    let mut previous = boot_start.utc;
    for at in std::iter::once(boot_start)
        .chain(std::iter::once(&logon.at))
        .chain(steps.iter().map(|step| &step.at))
        .chain(std::iter::once(&end.at))
    {
        if at.boot_id != installed.boot_id || at.boot_id.is_empty() || at.utc == 0 || at.utc < previous {
            return Err(invalid(
                "DWM observations do not form an ordered bracket on the bound boot",
            ));
        }
        previous = at.utc;
    }

    let identities = logon
        .dwm
        .iter()
        .chain(steps.iter().flat_map(|step| &step.dwm))
        .chain(end.dwm.iter().map(|process| &process.dwm));
    if identities
        .into_iter()
        .any(|dwm| dwm.pid == 0 || dwm.birth < boot_start.utc || dwm.birth > end.at.utc)
    {
        return Err(invalid("DWM process identity is outside the bound boot"));
    }
    if !end.device_instance.eq_ignore_ascii_case(installed.device_instance) {
        return Err(invalid("DWM driver sample is for a different device"));
    }
    let luid = installed
        .adapter_luid
        .ok_or_else(|| invalid("bound DWM adapter LUID is unresolved"))?;
    let dwm = end
        .dwm
        .iter()
        .map(|process| {
            let Some(Counters {
                committed: Some(committed),
                engine_time: Some(engine_time),
            }) = process.adapters.get(&luid)
            else {
                return Err(invalid("bound DWM adapter counters were not measured"));
            };
            if *committed < 0 || *engine_time < 0 {
                return Err(invalid("bound DWM adapter has invalid counter values"));
            }
            let bound_umd = process.modules.iter().any(|module| {
                module.path.eq_ignore_ascii_case(&installed.umd.path)
                    && module.sha256.eq_ignore_ascii_case(&installed.umd.sha256)
            });
            let mut projected = process.dwm.legacy_identity();
            projected["modules"] = if bound_umd { json!([UMD]) } else { json!([]) };
            projected["adapters"] = json!({ADAPTER: {"committed": committed, "engine_time": engine_time}});
            Ok(projected)
        })
        .collect::<io::Result<Vec<_>>>()?;
    let in_window = |utc| (boot_start.utc..=end.at.utc).contains(&utc);
    let system_faults: Vec<_> = end
        .system_faults
        .iter()
        .filter(|event| in_window(event.utc))
        .filter(|event| {
            let SystemEvent { source, id } = &event.value;
            (*id == 4101 && source.eq_ignore_ascii_case("Display"))
                || (*id == 1001 && source.eq_ignore_ascii_case("Microsoft-Windows-WER-SystemErrorReporting"))
        })
        .map(|event| json!({"source": event.value.source, "id": event.value.id, "time": event.utc.to_string()}))
        .collect();
    let record = json!({
        "logon": {"dwm": logon.dwm.iter().map(Dwm::legacy_identity).collect::<Vec<_>>()},
        "steps": steps.iter().map(|step| json!({
            "step": step.name, "time": step.at.utc.to_string(), "ok": step.ok, "detail": step.detail,
            "taskbar_ms": step.taskbar_ms, "dwm": step.dwm.iter().map(Dwm::legacy_identity).collect::<Vec<_>>(),
        })).collect::<Vec<_>>(),
        "end": {
            "driver": {"version": end.driver_version, "code": end.problem_code}, "dwm": dwm,
            "faults": end.application_faults.iter().filter(|event| in_window(event.utc))
                .map(|event| &event.value).collect::<Vec<_>>(),
            "system": system_faults,
            "live_kernel_reports": end.live_kernel_reports.iter().filter(|event| in_window(event.utc))
                .map(|event| &event.value).collect::<Vec<_>>(),
        },
    });
    let mut verdict = judge(&record, Some(installed.driver_version))?;
    if !steps.first().is_some_and(|step| step.name == "begin" && step.ok)
        || !steps.last().is_some_and(|step| step.name == "end" && step.ok)
    {
        verdict
            .problems
            .push("shell exercise did not complete its begin/end bracket".into());
    }
    Ok(verdict)
}

/// Convert the complete WMI CIM_DATETIME value to UTC FILETIME ticks.
pub fn boot_filetime(cim: &str) -> Option<FileTime> {
    let sign = match cim.as_bytes().get(21)? {
        b'+' => 1,
        b'-' => -1,
        _ => return None,
    };
    if cim.len() != 25
        || cim.as_bytes()[14] != b'.'
        || !cim.as_bytes()[..14]
            .iter()
            .chain(&cim.as_bytes()[15..21])
            .chain(&cim.as_bytes()[22..])
            .all(u8::is_ascii_digit)
    {
        return None;
    }
    let timestamp = format!(
        "{}-{}-{}T{}:{}:{}Z",
        &cim[..4],
        &cim[4..6],
        &cim[6..8],
        &cim[8..10],
        &cim[10..12],
        &cim[12..14]
    );
    let local = i64::try_from(crate::utc::parse_utc_seconds(&timestamp)?.as_secs()).ok()?;
    let minutes: i64 = cim[22..].parse().ok()?;
    let micros: u64 = cim[15..21].parse().ok()?;
    let utc = u64::try_from(local + 11_644_473_600 - sign * minutes * 60).ok()?;
    Some(utc * 10_000_000 + micros * 10)
}

mod events;
pub use events::{event_samples, flip_events};

#[cfg(test)]
mod tests;
