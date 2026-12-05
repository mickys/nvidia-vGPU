//! Attribute NVIDIA journal messages in journal order, scoped to one host boot.

use crate::job::read_json;
use crate::result::{Document, Evidence, InfraEvent, Status};
use crate::state::{State, utc_now};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use std::collections::BTreeMap;
use std::io;

const KNOWN: &str = "VGPU message 1 failed, guest VGX version is already initialized";

#[derive(Debug, PartialEq, Eq)]
pub enum Event {
    Known,
    Fault(Fault),
}

#[derive(Debug, Deserialize, PartialEq, Eq, Serialize)]
pub struct Fault {
    pub xid: u64,
    pub pid: Option<u64>,
    pub mdev: Option<String>,
    pub slot: Option<String>,
}

#[derive(Default)]
pub struct Attribution {
    managers: BTreeMap<u64, String>,
}

impl Attribution {
    /// Feed manager history before processing the active job's journal window.
    pub fn observe(&mut self, line: &str, slots: &BTreeMap<String, String>) -> Option<Event> {
        if line.contains(KNOWN) {
            return Some(Event::Known);
        }
        if let Some((pid, message)) = line
            .split_once("nvidia-vgpu-mgr[")
            .and_then(|(_, tail)| tail.split_once("]:"))
            && let Ok(pid) = pid.parse()
            && message.to_ascii_lowercase().contains("start")
        {
            // A restart without a usable UUID must not leave the old owner.
            self.managers.remove(&pid);
            if let Some(uuid) = message
                .split(|c: char| !c.is_ascii_hexdigit() && c != '-')
                .find(|token| is_uuid(token))
            {
                self.managers.insert(pid, uuid.to_ascii_lowercase());
            }
        }
        let (_, fault) = line.split_once("NVRM:")?;
        let fault = fault.trim_start().strip_prefix("Xid")?.strip_prefix(' ')?;
        let payload = if fault.starts_with("(PCI:") {
            fault.split_once("):")?.1
        } else {
            fault
        };
        let xid = payload.trim_start().split([',', ' ']).next()?.parse().ok()?;
        let pid = payload
            .split([',', ' '])
            .find_map(|field| field.strip_prefix("pid="))
            .and_then(|pid| pid.parse().ok());
        let mdev = pid.and_then(|pid| self.managers.get(&pid)).cloned();
        let mut matches = slots.iter().filter(|(_, uuid)| mdev.as_ref() == Some(*uuid));
        let slot = matches
            .next()
            .filter(|_| matches.next().is_none())
            .map(|(slot, _)| slot.clone());
        Some(Event::Fault(Fault { xid, pid, mdev, slot }))
    }
}

fn is_uuid(token: &str) -> bool {
    token.len() == 36
        && token.bytes().enumerate().all(|(i, b)| {
            if matches!(i, 8 | 13 | 18 | 23) {
                b == b'-'
            } else {
                b.is_ascii_hexdigit()
            }
        })
}

#[derive(Debug, Deserialize, Serialize)]
pub struct StopFault {
    pub fault: Fault,
    pub timestamp_us: u64,
    pub journal: String,
}

impl std::fmt::Display for StopFault {
    fn fmt(&self, out: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(out, "shutdown withheld after Xid {}", self.fault.xid)
    }
}

impl std::error::Error for StopFault {}

pub fn journal_row(row: &Value, since_us: u64) -> io::Result<Option<Row>> {
    let message = match &row["MESSAGE"] {
        Value::String(message) => message.clone(),
        Value::Array(bytes) => {
            let bytes = bytes
                .iter()
                .map(|value| value.as_u64().and_then(|byte| u8::try_from(byte).ok()))
                .collect::<Option<Vec<_>>>()
                .ok_or_else(|| crate::state::invalid("invalid journal message bytes"))?;
            String::from_utf8_lossy(&bytes).into_owned()
        }
        _ => return Ok(None),
    };
    let timestamp_us = row["__REALTIME_TIMESTAMP"]
        .as_str()
        .and_then(|timestamp| timestamp.parse::<u64>().ok());
    let historical = timestamp_us.is_none_or(|timestamp| timestamp < since_us);
    let message = if row["SYSLOG_IDENTIFIER"] == "nvidia-vgpu-mgr" {
        let pid = row["SYSLOG_PID"]
            .as_str()
            .or_else(|| row["_PID"].as_str())
            .unwrap_or_default();
        format!("nvidia-vgpu-mgr[{pid}]: {message}")
    } else {
        message
    };
    Ok(Some(Row {
        message,
        historical,
        timestamp_us,
    }))
}

pub trait Feed: Send {
    /// Sample the producer's current tail. Poll until the tail has been consumed.
    fn begin_boundary(&mut self) -> io::Result<()>;
    fn boundary_reached(&self) -> bool;
    fn slots(&self) -> &BTreeMap<String, String>;
    /// Return one row, or None when the poll deadline expires.
    fn next(&mut self) -> io::Result<Option<Row>>;
}

pub struct Row {
    pub message: String,
    /// Historical manager lines seed the PID map without triggering actions.
    pub historical: bool,
    pub timestamp_us: Option<u64>,
}

#[derive(Clone, Deserialize, Serialize)]
pub(crate) struct Incident {
    pub reason: String,
    pub slot: Option<String>,
    pub xid: Option<u64>,
    pub pid: Option<u64>,
    pub mdev: Option<String>,
    pub journal: Evidence,
}

fn marker(id: &str) -> String {
    format!("jobs/{id}/xid.json")
}

pub(crate) fn incident(state: &State, id: &str) -> io::Result<Option<Incident>> {
    read_json(&state.path(marker(id))?)
}

pub(crate) fn preserve(state: &State, id: &str, reason: &str, fault: Option<&Fault>, window: &str) -> io::Result<()> {
    if incident(state, id)?.is_some() {
        return Ok(());
    }
    let path = "evidence/host/journal.txt";
    state.write(format!("runs/{id}/{path}"), window.as_bytes())?;
    state.json(
        marker(id),
        &Incident {
            reason: reason.into(),
            slot: fault.and_then(|fault| fault.slot.clone()),
            xid: fault.map(|fault| fault.xid),
            pid: fault.and_then(|fault| fault.pid),
            mdev: fault.and_then(|fault| fault.mdev.clone()),
            journal: Evidence {
                path: path.into(),
                sha256: crate::sha256(window.as_bytes())?,
                bytes: window.len() as u64,
                kind: "journal".into(),
            },
        },
    )
}

pub(crate) fn apply(result: &mut Document, incident: Incident) -> Status {
    let path = incident.journal.path.clone();
    result.evidence.push(incident.journal);
    if incident.reason == "host-instability" {
        note(result, "host-instability", &incident.reason, Some(path));
        return Status::Infra;
    }
    if let Some(run) = result.block.get_mut("run") {
        run["quarantine"] = json!({
            "reason": incident.reason, "xid": incident.xid, "pid": incident.pid,
            "mdev": incident.mdev, "journal": path,
        });
    }
    Status::Quarantined
}

pub(crate) fn note(result: &mut Document, kind: &str, detail: &str, evidence: Option<String>) {
    result.infra_events.push(InfraEvent {
        kind: kind.into(),
        at_utc: utc_now(),
        step: "journal-follow".into(),
        detail: json!(detail),
        evidence,
    });
}
