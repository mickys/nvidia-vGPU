//! Managed DWM soak bracket and qualification caller (DESIGN §§6.9, 16.8).

use super::{ADAPTER, UMD, Verdict, judge};
use crate::result::{Document, Status, job_id_kind};
use serde::Serialize;
use serde_json::{Value, json};
use std::collections::BTreeMap;
use std::io;
use std::path::Path;
use std::time::{Duration, Instant};

/// UTC Windows FILETIME ticks, including for LastBootUpTime and event timestamps.
pub type FileTime = u64;

#[derive(Clone, Debug, Serialize)]
pub struct Stamp {
    pub boot_id: String,
    pub utc: FileTime,
}

#[derive(Clone, Debug, Serialize)]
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

#[derive(Debug, Serialize)]
pub struct Logon {
    pub at: Stamp,
    pub dwm: Vec<Dwm>,
}

#[derive(Debug, Serialize)]
pub struct ShellStep {
    pub at: Stamp,
    pub name: String,
    pub ok: bool,
    pub detail: String,
    pub taskbar_ms: Option<i64>,
    pub dwm: Vec<Dwm>,
}

#[derive(Debug, Serialize)]
pub struct Timed<T> {
    pub utc: FileTime,
    pub value: T,
}

#[derive(Debug, Serialize)]
pub struct Counters {
    pub committed: Option<i64>,
    pub engine_time: Option<i64>,
}

#[derive(Debug, Serialize)]
pub struct Module {
    pub path: String,
    pub sha256: String,
}

#[derive(Debug, Serialize)]
pub struct EndProcess {
    pub dwm: Dwm,
    pub modules: Vec<Module>,
    /// Counter observations keyed by the exact adapter LUID.
    pub adapters: BTreeMap<u64, Counters>,
}

#[derive(Debug, Serialize)]
pub struct SystemEvent {
    pub source: String,
    pub id: u32,
}

#[derive(Debug, Serialize)]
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

#[derive(Debug, Serialize)]
pub struct Receipt {
    pub boot_start: Stamp,
    pub logon: Logon,
    pub steps: Vec<ShellStep>,
    pub end: End,
}

fn invalid(message: &str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, message)
}

pub fn collect(console: &mut impl Console, duration: Duration, deadline: Instant) -> io::Result<Receipt> {
    fn remaining(deadline: Instant) -> io::Result<Duration> {
        deadline
            .checked_duration_since(Instant::now())
            .ok_or_else(|| io::Error::new(io::ErrorKind::TimedOut, "DWM soak test deadline"))
    }

    if duration.is_zero() || duration >= remaining(deadline)? {
        return Err(invalid("DWM shell duration must fit within the test deadline"));
    }
    let boot_start = console.boot_start(deadline)?;
    remaining(deadline)?;
    let logon = console.logon(deadline)?;
    if duration >= remaining(deadline)? {
        return Err(invalid("insufficient test time for DWM shell exercise"));
    }
    let steps = console.exercise(duration, deadline)?;
    remaining(deadline)?;
    let end = console.end(deadline)?;
    remaining(deadline)?;
    Ok(Receipt {
        boot_start,
        logon,
        steps,
        end,
    })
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

#[derive(Debug)]
pub struct Qualification {
    pub boots: [io::Result<Document>; 3],
}

impl Qualification {
    pub fn passed(&self) -> bool {
        self.boots
            .iter()
            .all(|boot| boot.as_ref().is_ok_and(|result| result.status == Status::Pass))
    }
}

/// Caller boundary for three ordinary cold runs. Submit waits for a job to finish
/// and returns its identity even when the job reports a non-pass result.
pub fn qualify(
    runs: &Path,
    tree: &str,
    manifest: &str,
    mut submit: impl FnMut(&[&str]) -> io::Result<String>,
    mut read: impl FnMut(&Path) -> io::Result<Vec<u8>>,
) -> Qualification {
    let mut seen = Vec::new();
    let boots = std::array::from_fn(|_| {
        let id = submit(&["run", tree, "--tests", manifest, "--cold"])?;
        if job_id_kind(&id) != Some("run") || seen.contains(&id) {
            return Err(invalid("invalid or reused DWM cold job ID"));
        }
        seen.push(id.clone());
        let result: Document = serde_json::from_slice(&read(&runs.join(&id).join("result.json"))?)?;
        if result.job_id != id || result.kind != "run" {
            return Err(invalid("DWM cold result does not belong to the submitted run"));
        }
        if result.schema != "rounds.result/1" || result.exit_code != result.status.exit_code() {
            return Err(invalid("invalid DWM cold job result envelope"));
        }
        Ok(result)
    });
    Qualification { boots }
}

#[cfg(test)]
mod tests;
