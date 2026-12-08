//! Durable queue and slot dispatch. The guest implementation is supplied by the caller.
#[cfg(target_os = "linux")]
pub(crate) mod retirement;
#[cfg(target_os = "linux")]
pub use retirement::JobRetirement;

use crate::admission::{AdmissionWait, Recent};
use crate::host::xid;
use crate::job::{
    AdmittedSlotState, CpuSample, Job, JobRecord, Measurement, Scheduler, checkpoint, job_id_kind, job_lock_held,
    read_json,
};
use crate::recovery::{HookOutcome, RecoveryCtx, RecoveryHook, Resource};
use crate::result::{Admission, Bounds, Caller, Document, InfraEvent, Pending, Role, Status};
use crate::state::{State, invalid, parse_utc_seconds, utc_now};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use std::collections::{BTreeMap, BTreeSet};
use std::fs;
use std::io;
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc;
use std::thread;
use std::time::{Duration, Instant, SystemTime};

const SLOT_LEASE: &str = "slot-lease";
const SLOTS: [&str; 4] = ["c01", "c02", "c03", "c04"];
const CONTROL_POLL: Duration = Duration::from_millis(50);
const RETRY: Duration = Duration::from_secs(30);

#[derive(Deserialize, Serialize)]
struct Waiting {
    #[serde(flatten)]
    spec: Pending,
    priority: u8,
    submitter: String,
    queued_utc: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    queue_seq: Option<u64>,
    #[serde(default)]
    wait: Option<AdmissionWait>,
}

impl Waiting {
    fn record_refusal(&mut self, state: &State, reason: &str) -> io::Result<()> {
        AdmissionWait::record(&mut self.wait, reason);
        state.json(queue_path(&self.spec.job_id)?, self)
    }
}

// A crash can publish a before-start result before job.json exists.
pub(crate) fn queued_wait_event(state: &State, id: &str) -> io::Result<Option<InfraEvent>> {
    #[derive(Deserialize)]
    struct QueueWait {
        wait: Option<AdmissionWait>,
    }
    let path = state.path(queue_path(id)?)?;
    read_json::<QueueWait>(&path)?
        .and_then(|entry| entry.wait)
        .map(|wait| wait.event("admission"))
        .transpose()
}

fn queue_path(id: &str) -> io::Result<PathBuf> {
    if job_id_kind(id).is_none() {
        return Err(invalid("invalid job ID"));
    }
    Ok(PathBuf::from("state/queue").join(format!("{id}.json")))
}

fn entries(state: &State, directory: &str) -> io::Result<Vec<PathBuf>> {
    let dir = state.path(directory)?;
    let iter = match fs::read_dir(dir) {
        Ok(iter) => iter,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(Vec::new()),
        Err(error) => return Err(error),
    };
    let mut paths = iter
        .map(|entry| entry.map(|entry| entry.path()))
        .collect::<io::Result<Vec<_>>>()?;
    paths.sort_unstable();
    Ok(paths)
}

fn waiting(state: &State) -> io::Result<Vec<Waiting>> {
    scan_waiting(state, &entries(state, "state/queue")?, warn_queue_file)
}

fn warn_queue_file(path: &std::path::Path, err: io::Error) {
    eprintln!("warning: skipping queue file {}: {err}", path.display());
}

fn scan_waiting(
    state: &State,
    paths: &[PathBuf],
    mut report: impl FnMut(&std::path::Path, io::Error),
) -> io::Result<Vec<Waiting>> {
    let mut waiting = Vec::new();
    for path in paths {
        if path.extension().is_none_or(|ext| ext != "json") {
            continue;
        }
        let entry = (|| {
            let Some(entry) = read_json::<Waiting>(&state.path(path)?)? else {
                return Ok(None);
            };
            if queue_path(&entry.spec.job_id)?.file_name() != path.file_name()
                || job_id_kind(&entry.spec.job_id) != Some(entry.spec.kind.as_str())
                || entry.priority > 9
                || parse_utc_seconds(&entry.queued_utc).is_none()
                || entry.spec.schema != "rounds.result/1"
                || validate_slot_request(&entry.spec).is_err()
            {
                return Err(invalid("invalid queue record"));
            }
            Ok(Some(entry))
        })();
        match entry {
            Ok(Some(entry)) => waiting.push(entry),
            Ok(None) => (),
            Err(err) => report(path, err),
        }
    }
    waiting.sort_by(|a, b| {
        b.priority
            .cmp(&a.priority)
            .then_with(|| a.queue_seq.cmp(&b.queue_seq))
            .then_with(|| a.queued_utc.cmp(&b.queued_utc))
            .then_with(|| a.spec.job_id.cmp(&b.spec.job_id))
    });
    Ok(waiting)
}

fn next_sequence(state: &State) -> io::Result<u64> {
    let path = "state/host.json";
    let mut host = read_json::<serde_json::Map<String, Value>>(&state.path(path)?)?.unwrap_or_default();
    let seq = match host.get("queue_seq_next") {
        Some(value) => value.as_u64().ok_or_else(|| invalid("invalid queue_seq_next"))?,
        None => waiting(state)?
            .iter()
            .filter_map(|entry| entry.queue_seq)
            .max()
            .unwrap_or(0)
            .checked_add(1)
            .ok_or_else(|| invalid("queue sequence exhausted"))?,
    };
    let next = seq.checked_add(1).ok_or_else(|| invalid("queue sequence exhausted"))?;
    host.entry("admission").or_insert_with(|| json!("open"));
    host.insert("queue_seq_next".into(), json!(next));
    state.json(path, &host)?;
    checkpoint("queue-sequence");
    Ok(seq)
}

pub(crate) fn state_attention(state: &State) -> io::Result<Vec<crate::job::Attention>> {
    use crate::job::Attention;
    let mut attention = Vec::new();
    scan_waiting(state, &entries(state, "state/queue")?, |path, error| {
        let id = path.file_stem().unwrap_or_default().to_string_lossy().into_owned();
        attention.push(Attention::internal(
            "queue",
            id,
            PathBuf::from("state/queue").join(path.file_name().unwrap_or_default()),
            &error,
        ));
    })?;
    cancellation_ids(state, |line, error| {
        attention.push(Attention::internal(
            "audit",
            line.to_string(),
            "state/audit.jsonl".into(),
            &error,
        ));
    })?;
    for slot in SLOTS {
        let problem = match SlotRecord::read(state, slot) {
            Err(error) => Some(error),
            Ok(record) if record.state == SlotState::Leased && orphaned_lease(state, &record)? => {
                let result_error = record
                    .lease_job
                    .as_deref()
                    .and_then(|id| released_slot_result(state, id).err());
                Some(result_error.unwrap_or_else(|| io::Error::other("orphaned slot lease awaiting recovery")))
            }
            Ok(_) => None,
        };
        if let Some(error) = problem {
            attention.push(Attention::internal("slot", slot.into(), slot_path(slot)?, &error));
        }
    }
    Ok(attention)
}

fn jobs(state: &State, directory: &str, file: &str) -> io::Result<Vec<Value>> {
    let mut jobs = Vec::new();
    for path in entries(state, directory)? {
        if path
            .file_name()
            .and_then(|name| name.to_str())
            .and_then(job_id_kind)
            .is_some()
            && let Some(value) = read_json(&state.path(path.join(file))?)?
        {
            jobs.push(value);
        }
    }
    Ok(jobs)
}

#[derive(Serialize)]
pub struct Listing {
    schema: &'static str,
    waiting: Vec<Value>,
    running: Vec<Value>,
    #[serde(skip_serializing_if = "Option::is_none")]
    finished: Option<Vec<Value>>,
}

fn denied(message: &str) -> io::Error {
    io::Error::new(io::ErrorKind::PermissionDenied, message)
}

impl Scheduler<'_> {
    fn used_job_id(&self, id: &str) -> io::Result<bool> {
        let state = self.state();
        Ok(state.path(queue_path(id)?)?.try_exists()?
            || state
                .ledger()?
                .events()
                .iter()
                .any(|entry| entry.kind == "job" && entry.id == id)
            || cancelled(state, id)?)
    }

    pub fn submit(&self, mut spec: Pending, priority: Option<u8>) -> io::Result<()> {
        let priority = priority.unwrap_or(5);
        let id = &spec.job_id;
        let path = queue_path(id)?;
        let state = self.state();
        if job_id_kind(id) != Some(spec.kind.as_str()) || spec.schema != "rounds.result/1" || priority > 9 {
            return Err(invalid("invalid queued envelope or priority"));
        }
        if needs_slots(&spec) {
            if !has_custody(state)? {
                return Err(denied("slot custody has not been taken"));
            }
            validate_slot_request(&spec)?;
        }
        if self.used_job_id(id)? {
            return Err(denied("job ID already used"));
        }
        spec.admission = None;
        let queued = Waiting {
            submitter: spec.caller.agent.clone(),
            spec,
            priority,
            queued_utc: utc_now(),
            queue_seq: Some(next_sequence(state)?),
            wait: None,
        };
        state.json(path, &queued)?;
        checkpoint("queue-submitted");
        Ok(())
    }

    pub fn listing(&self, all: bool) -> io::Result<Listing> {
        let state = self.state();
        let mut finished = if all {
            jobs(state, "runs", "result.json")?
        } else {
            Vec::new()
        };
        finished.sort_by(|a, b| {
            b["finished_utc"]
                .as_str()
                .cmp(&a["finished_utc"].as_str())
                .then_with(|| a["job_id"].as_str().cmp(&b["job_id"].as_str()))
        });
        finished.truncate(200);
        let finished = finished
            .into_iter()
            .map(|result| {
                json!({
                    "job_id": result["job_id"], "kind": result["kind"], "status": result["status"],
                    "exit_code": result["exit_code"], "finished_utc": result["finished_utc"]
                })
            })
            .collect();
        let mut running = jobs(state, "jobs", "job.json")?;
        running.retain(|job| !job["state"].as_str().is_some_and(|state| state.starts_with("done:")));
        let mut running: Vec<_> = running
            .into_iter()
            .map(|job| {
                let mut slots: Vec<_> = job["resources"]
                    .as_array()
                    .into_iter()
                    .flatten()
                    .filter(|res| res["kind"] == SLOT_LEASE)
                    .filter_map(|res| res["slot"].as_str())
                    .collect();
                slots.sort_unstable();
                let phase = job["state"].as_str().unwrap_or_default();
                let step = phase.strip_prefix("running:");
                let slot = if job["spec"]["kind"] == "base" {
                    None
                } else {
                    slots.first().copied()
                };
                json!({
                    "job_id": job["spec"]["job_id"], "kind": job["spec"]["kind"],
                    "state": if step.is_some() || phase == "finishing" { "running" } else { "admitted" },
                    "slot": slot, "slots": slots, "caller": job["spec"]["caller"],
                    "admitted_utc": job["spec"]["admission"]["checked_utc"], "step": step
                })
            })
            .collect();
        running.sort_by(|a, b| {
            a["admitted_utc"]
                .as_str()
                .cmp(&b["admitted_utc"].as_str())
                .then_with(|| a["job_id"].as_str().cmp(&b["job_id"].as_str()))
        });
        Ok(Listing {
            schema: "rounds.queue/1",
            waiting: waiting(state)?
                .into_iter()
                .enumerate()
                .map(|(index, entry)| {
                    let mut value = serde_json::to_value(entry)?;
                    value["queue_position"] = json!(index + 1);
                    Ok(value)
                })
                .collect::<Result<_, serde_json::Error>>()?,
            running,
            finished: all.then_some(finished),
        })
    }

    pub fn priority(&self, caller: &Caller, id: &str, priority: u8) -> io::Result<()> {
        if !matches!(caller.role, Role::Coordinator | Role::Owner) {
            return Err(denied("queue priority requires coordinator"));
        }
        if priority > 9 {
            return Err(invalid("priority must be 0–9"));
        }
        let path = queue_path(id)?;
        let state = self.state();
        let value = read_json(&state.path(&path)?)?.ok_or_else(|| denied("job is not waiting"))?;
        let mut queued: Waiting = serde_json::from_value(value)?;
        queued.priority = priority;
        state.json(path, &queued)
    }

    pub fn cancel(&self, caller: &Caller, id: &str) -> io::Result<()> {
        let path = queue_path(id)?;
        let state = self.state();
        let queued: Option<Value> = read_json(&state.path(&path)?)?;
        let can_cancel_own = matches!(caller.role, Role::Worker | Role::Fixer | Role::Reviewer)
            && queued.as_ref().is_some_and(|entry| entry["submitter"] == caller.agent);
        if !matches!(caller.role, Role::Coordinator | Role::Owner) && !can_cancel_own {
            return Err(denied("cancellation requires coordinator or waiting-job submitter"));
        }
        if queued.is_none() {
            let path = state.path(format!("jobs/{id}"))?;
            let record = read_json::<JobRecord>(&path.join("job.json"))?;
            let live_lock = match state.lock_existing_path(&path.join("job.lock")) {
                Err(error) if error.kind() == io::ErrorKind::TimedOut => true,
                Err(error) if error.kind() == io::ErrorKind::NotFound => false,
                Err(error) => return Err(error),
                Ok(_) => false,
            };
            if !live_lock || record.is_none_or(|record| record.state.starts_with("done:")) {
                let known = state
                    .ledger_snapshot()?
                    .iter()
                    .any(|event| event.kind == "job" && event.id == id);
                return Err(denied(&if known {
                    format!("{id} finished")
                } else {
                    "job is neither waiting nor running".into()
                }));
            }
        }
        let argv = ["queue".into(), "cancel".into(), id.into()];
        if queued.is_some() {
            if !cancelled(state, id)? {
                state.audit_command(caller, Some(id), &argv, 0, Some("waiting"))?;
            }
            checkpoint("queue-cancel-audited");
            state.remove(path)?;
        } else {
            state.audit_command(caller, Some(id), &argv, 0, Some("running"))?;
            checkpoint("queue-running-cancel-audited");
            state.write(format!("jobs/{id}/cancel"), b"")?;
            checkpoint("queue-cancel-marker");
        }
        Ok(())
    }
}

fn cancellation_ids(state: &State, mut report: impl FnMut(usize, serde_json::Error)) -> io::Result<Vec<String>> {
    let path = state.path("state/audit.jsonl")?;
    let audit = match fs::read(path) {
        Ok(audit) => audit,
        Err(err) if err.kind() == io::ErrorKind::NotFound => return Ok(Vec::new()),
        Err(err) => return Err(err),
    };
    let mut ids = Vec::new();
    for (index, line) in audit.split_inclusive(|&byte| byte == b'\n').enumerate() {
        if !line.ends_with(b"\n") {
            break;
        }
        let entry: Value = match serde_json::from_slice(line) {
            Ok(entry) => entry,
            Err(err) => {
                report(index + 1, err);
                continue;
            }
        };
        if let Some(id) = entry["job_id"].as_str().filter(|id| job_id_kind(id).is_some())
            && entry["exit_code"] == 0
            && entry["argv"] == json!(["queue", "cancel", id])
            && entry["cancelled"] != "running"
        {
            ids.push(id.into());
        }
    }
    Ok(ids)
}

pub(crate) fn cancelled(state: &State, id: &str) -> io::Result<bool> {
    Ok(cancellation_ids(state, |_, _| {})?.iter().any(|current| current == id))
}

pub(crate) fn recover_cancellations(state: &State, errors: &mut BTreeMap<String, io::Error>) -> io::Result<()> {
    for id in cancellation_ids(state, |line, err| {
        errors.insert(format!("audit.jsonl:{line}"), err.into());
    })? {
        state.remove(queue_path(&id)?)?;
    }
    Ok(())
}

pub trait SlotBackend: Sync {
    fn after_background_run(&self, _: &Document, _: &dyn Fn() -> bool) {}

    fn slots(&self) -> &[&str];

    fn journal(&self, _since: &str) -> io::Result<Option<Box<dyn xid::Feed>>> {
        Ok(None)
    }

    fn planned(&self, kind: &str) -> Bounds {
        match kind {
            "build" => Bounds { cpus: 4, mem_gib: 8 },
            "gate" | "self" => Bounds { cpus: 4, mem_gib: 4 },
            _ => Bounds { cpus: 0, mem_gib: 0 },
        }
    }

    fn supports(&self, kind: &str) -> bool {
        kind == "run" && !self.slots().is_empty()
    }

    /// The scheduler has acquired all leases. This is the execution seam for
    /// job kinds whose command implementations are supplied by the backend.
    fn execute(&self, slots: &[LeasedSlot], job: &mut Job<'_>) -> io::Result<(Status, String)> {
        let [slot] = slots else {
            return Err(invalid("run requires one slot"));
        };
        self.run(&slot.slot, slot.reset, job)
    }

    /// Called after publication with the slot lease held and scheduler unlocked.
    fn post_run_result(&self, _result: &Document) -> io::Result<()> {
        Ok(())
    }

    /// Gates publish their cache pointer only after finishing their result.
    fn execute_gate(&self, job: Job<'_>) -> io::Result<Document> {
        job.finish(Status::Infra, "no queued gate backend")
    }

    fn run(&self, slot: &str, reset: bool, job: &mut Job<'_>) -> io::Result<(Status, String)>;
}

fn needs_slots(spec: &Pending) -> bool {
    matches!(spec.kind.as_str(), "run" | "child" | "base")
}

fn validate_slot_request(spec: &Pending) -> io::Result<()> {
    match (spec.kind.as_str(), spec.request.get("slot")) {
        ("run", None | Some(Value::Null)) => Ok(()),
        ("run" | "child", Some(Value::String(slot))) => slot_path(slot).map(|_| ()),
        ("run" | "child", _) => Err(invalid("invalid slot")),
        _ => Ok(()),
    }
}

fn resets_slot(spec: &Pending) -> bool {
    match spec.kind.as_str() {
        "run" => true,
        "child" => matches!(
            spec.request["action"].as_str(),
            Some("reset" | "start" | "runner-check")
        ),
        _ => false,
    }
}

fn slot_path(slot: &str) -> io::Result<PathBuf> {
    if !SLOTS.contains(&slot) {
        return Err(invalid("invalid slot"));
    }
    Ok(PathBuf::from("state/slots").join(format!("{slot}.json")))
}

fn has_custody(state: &State) -> io::Result<bool> {
    state.path("state/custody.json")?.try_exists()
}

#[derive(Deserialize, Serialize)]
struct SlotRecord {
    schema: String,
    slot: String,
    state: SlotState,
    lease_job: Option<String>,
    leased_utc: Option<String>,
    base_id: Option<String>,
    last_driver_key: Option<String>,
    edi_fingerprint: Option<String>,
    quarantine: Option<Quarantine>,
    updated_utc: String,
}

#[derive(Clone, Copy, Deserialize, Eq, PartialEq, Serialize)]
#[serde(rename_all = "kebab-case")]
enum SlotState {
    Free,
    Leased,
    NeedsReset,
    Quarantined,
}

#[derive(Deserialize, Serialize)]
struct Quarantine {
    reason: String,
    at_utc: String,
    job_id: Option<String>,
    xid: Option<u64>,
    released_utc: Option<String>,
    released_by: Option<String>,
    release_reason: Option<String>,
}

impl SlotRecord {
    fn free(slot: &str) -> Self {
        Self {
            schema: "rounds.slot/1".into(),
            slot: slot.into(),
            state: SlotState::Free,
            lease_job: None,
            leased_utc: None,
            base_id: None,
            last_driver_key: None,
            edi_fingerprint: None,
            quarantine: None,
            updated_utc: utc_now(),
        }
    }

    fn read(state: &State, slot: &str) -> io::Result<Self> {
        let Some(record) = read_json::<Self>(&state.path(slot_path(slot)?)?)? else {
            return Ok(Self::free(slot));
        };
        let leased = record.state == SlotState::Leased;
        if record.schema != "rounds.slot/1"
            || record.slot != slot
            || (leased != record.lease_job.is_some())
            || (leased != record.leased_utc.is_some())
            || record
                .lease_job
                .as_deref()
                .is_some_and(|id| !matches!(job_id_kind(id), Some("run" | "base" | "child")))
            || (record.state == SlotState::Quarantined && record.quarantine.is_none())
        {
            return Err(io::Error::new(io::ErrorKind::InvalidData, "invalid slot record"));
        }
        Ok(record)
    }

    fn set(&mut self, status: SlotState, job: Option<&str>) {
        self.updated_utc = utc_now();
        self.state = status;
        self.lease_job = job.map(str::to_owned);
        self.leased_utc = job.map(|_| self.updated_utc.clone());
    }

    fn quarantine(&mut self, reason: &str, job: Option<&str>) {
        self.set(SlotState::Quarantined, None);
        self.quarantine = Some(Quarantine {
            reason: reason.into(),
            at_utc: self.updated_utc.clone(),
            job_id: job.map(str::to_owned),
            xid: None,
            released_utc: None,
            released_by: None,
            release_reason: None,
        });
    }

    fn save(&self, state: &State) -> io::Result<()> {
        state.json(slot_path(&self.slot)?, self)
    }
}

/// Keep the audit durable before making the slot eligible for a reset.
pub fn quarantine_release(
    state: &State,
    caller: &Caller,
    slot: &str,
    reason: &str,
    release_child: impl FnOnce(&str, &str, Option<&str>) -> io::Result<String>,
) -> io::Result<()> {
    if !matches!(caller.role, Role::Coordinator | Role::Owner) {
        return Err(denied("quarantine release requires coordinator"));
    }
    if reason.trim().is_empty() {
        return Err(invalid("quarantine release requires a reason"));
    }
    let _scheduler = state.lock("scheduler", Duration::from_secs(30))?;
    let mut record = SlotRecord::read(state, slot)?;
    if record.state != SlotState::Quarantined {
        return Err(denied("slot is not quarantined"));
    }
    let _slot = state.lock(&format!("slot-{slot}"), Duration::ZERO)?;
    let quarantine = record.quarantine.as_mut().expect("validated quarantine");
    if let Some(id) = &quarantine.job_id {
        let disposition = crate::job::paint_disposition(state, id);
        let ledger = state.ledger()?;
        let mut job_events = ledger
            .events()
            .iter()
            .rev()
            .filter(|event| event.kind == "job" && event.id == *id);
        let retained = |event: &crate::state::Event| {
            event.keep == Some(true)
                && event
                    .detail
                    .as_ref()
                    .is_some_and(|detail| detail.reason == "paint-retained")
        };
        let latest = job_events.next();
        let kept = latest.is_some_and(retained);
        let had_paint = kept || job_events.any(retained) || quarantine.reason == "paint-retained";
        if kept
            || match disposition {
                Ok(disposition) if disposition.is_terminal() => false,
                Ok(crate::paint::Disposition::None) => had_paint,
                _ => true,
            }
        {
            return Err(denied("paint disposition is unresolved"));
        }
    }
    let released_utc = utc_now();
    quarantine.released_utc = Some(released_utc.clone());
    quarantine.released_by = Some(caller.agent.clone());
    quarantine.release_reason = Some(reason.into());
    let argv = ["slot", "quarantine-release", slot, "--reason", reason].map(str::to_owned);
    state.audit(caller, quarantine.job_id.as_deref(), &argv, 0)?;
    // The slot lock keeps this release exclusive while other slots can progress.
    drop(_scheduler);
    record.edi_fingerprint = Some(release_child(slot, &released_utc, record.edi_fingerprint.as_deref())?);
    record.set(SlotState::NeedsReset, None);
    record.save(state)
}

#[derive(Debug)]
pub struct ForeignChange(pub serde_json::Value);

impl std::fmt::Display for ForeignChange {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("foreign-change")
    }
}

impl std::error::Error for ForeignChange {}

pub fn foreign_change(error: &io::Error) -> Option<&serde_json::Value> {
    error.get_ref()?.downcast_ref::<ForeignChange>().map(|change| &change.0)
}

#[derive(Debug)]
struct KeptPaintJob(String);

impl std::fmt::Display for KeptPaintJob {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("paint disposition is unresolved")
    }
}

impl std::error::Error for KeptPaintJob {}

pub fn kept_paint_job(error: &io::Error) -> Option<&str> {
    error
        .get_ref()?
        .downcast_ref::<KeptPaintJob>()
        .map(|job| job.0.as_str())
}

/// Update the admission record under the scheduler's existing slot lease.
pub fn child_host_step(
    state: &State,
    slot: &str,
    send: impl FnOnce(Option<&str>) -> io::Result<crate::base::build::HostReply>,
) -> io::Result<crate::base::build::HostReply> {
    let mut record = SlotRecord::read(state, slot)?;
    if record.state != SlotState::Leased {
        return Err(io::Error::new(
            io::ErrorKind::PermissionDenied,
            "child host step requires a slot lease",
        ));
    }
    let reply = send(record.edi_fingerprint.as_deref())?;
    if let Some(fingerprint) = child_step_fingerprint(record.edi_fingerprint.as_deref(), &reply)? {
        record.edi_fingerprint = Some(fingerprint.to_owned());
        record.save(state)?;
    }
    Ok(reply)
}

pub fn child_step_fingerprint<'a>(
    expected: Option<&str>,
    reply: &'a crate::base::build::HostReply,
) -> io::Result<Option<&'a str>> {
    if reply.exit == 2 && reply.refused_reason.as_deref() == Some("foreign-change") {
        let detail = &reply.data["foreign_change"];
        if detail["expected"].as_str() != expected || detail["observed"].as_str().is_none() {
            return Err(invalid("invalid foreign-change evidence"));
        }
        return Err(io::Error::new(
            io::ErrorKind::PermissionDenied,
            ForeignChange(detail.clone()),
        ));
    }
    let fingerprint = reply.data["edi_fingerprint"].as_str();
    if fingerprint.is_none() && reply.exit == 0 {
        return Err(invalid("missing post-step Edi fingerprint"));
    }
    Ok(fingerprint)
}

pub(crate) fn reset_release_audit(state: &State, slot: &str, job: &str) -> io::Result<Option<String>> {
    let record = SlotRecord::read(state, slot)?;
    if record.lease_job.as_deref() != Some(job) {
        return Err(denied("slot reset requires the active scheduler lease"));
    }
    Ok(record.quarantine.and_then(|hold| hold.released_utc))
}

fn readable_slot(state: &State, slot: &str) -> io::Result<Option<SlotRecord>> {
    match SlotRecord::read(state, slot) {
        Ok(record) => Ok(Some(record)),
        Err(err) if matches!(err.kind(), io::ErrorKind::InvalidData | io::ErrorKind::UnexpectedEof) => Ok(None),
        Err(err) => Err(err),
    }
}

pub struct SlotLeaseRecovery;

impl RecoveryHook for SlotLeaseRecovery {
    fn kind(&self) -> &'static str {
        SLOT_LEASE
    }

    fn recover(&self, job: &JobRecord, res: &Resource, ctx: &mut RecoveryCtx<'_>) -> io::Result<HookOutcome> {
        let _lease = ctx.state.lock(&format!("slot-{}", res.slot), Duration::ZERO)?;
        let id = job.spec.job_id.as_str();
        let mut disposition = crate::job::paint_disposition(ctx.state, id);
        let Some(mut slot) = readable_slot(ctx.state, &res.slot)? else {
            return Ok(HookOutcome {
                keep: ctx.paint_retry || !matches!(disposition, Ok(crate::paint::Disposition::None)),
                ..Default::default()
            });
        };
        let owns_slot = slot.lease_job.as_deref() == Some(id)
            || (slot.state == SlotState::Quarantined
                && slot
                    .quarantine
                    .as_ref()
                    .is_some_and(|item| item.job_id.as_deref() == Some(id) && item.released_utc.is_none()));
        if matches!(disposition, Ok(crate::paint::Disposition::Unresolved))
            && owns_slot
            && xid::incident(ctx.state, id)?.is_none()
            && let Ok(journal) = crate::job::paint_journal(ctx.state, id)
            && crate::paint::recover(ctx.state, &journal, &res.slot, id, ctx.paint).is_ok()
        {
            disposition = crate::job::paint_disposition(ctx.state, id);
        }
        let safe = match disposition {
            Ok(disposition) if disposition.is_terminal() => true,
            Ok(crate::paint::Disposition::None) => !ctx.paint_retry,
            _ => false,
        };
        if !safe {
            if owns_slot && slot.state != SlotState::Quarantined {
                slot.quarantine(ctx.quarantine.as_deref().unwrap_or("paint-retained"), Some(id));
                slot.save(ctx.state)?;
            }
            return Ok(HookOutcome {
                keep: true,
                ..Default::default()
            });
        }
        if slot.lease_job.as_deref() == Some(id) || (slot.lease_job.is_none() && slot.state != SlotState::Quarantined) {
            let incident = xid::incident(ctx.state, id)?;
            if let Some(reason) = &ctx.quarantine
                && incident
                    .as_ref()
                    .and_then(|incident| incident.slot.as_deref())
                    .is_none_or(|target| target == res.slot)
            {
                slot.quarantine(reason, Some(id));
                if let Some(quarantine) = &mut slot.quarantine {
                    quarantine.xid = incident.and_then(|incident| incident.xid);
                }
            } else {
                slot.set(SlotState::NeedsReset, None);
            }
            slot.save(ctx.state)?;
        }
        Ok(HookOutcome::default())
    }
}

pub struct LeasedSlot {
    pub slot: String,
    pub reset: bool,
}

impl SlotRecord {
    fn admission_state(&self) -> Option<AdmittedSlotState> {
        match self.state {
            SlotState::Free => Some(AdmittedSlotState::Free),
            SlotState::NeedsReset => Some(AdmittedSlotState::NeedsReset),
            SlotState::Leased | SlotState::Quarantined => None,
        }
    }
}

fn available_slot(state: &State, slot: &str) -> io::Result<Option<SlotRecord>> {
    let Some(record) = readable_slot(state, slot)? else {
        return Ok(None);
    };
    if record.admission_state().is_none() {
        return Ok(None);
    }
    // A lock may still be held by a direct slot operation.
    match state.lock(&format!("slot-{slot}"), Duration::ZERO) {
        Ok(_) => Ok(Some(record)),
        Err(error) if error.kind() == io::ErrorKind::TimedOut => Ok(None),
        Err(error) => Err(error),
    }
}

fn select_slots(state: &State, offered: &[&str], spec: &Pending) -> io::Result<Option<Vec<SlotRecord>>> {
    if !needs_slots(spec) {
        return Ok(Some(Vec::new()));
    }
    let base = spec.kind == "base";
    let pin = spec.request["slot"].as_str();
    let mut selected = Vec::new();
    for slot in SLOTS {
        if !offered.contains(&slot) || (!base && pin.is_some_and(|pin| pin != slot)) {
            continue;
        }
        if let Some(record) = available_slot(state, slot)? {
            selected.push(record);
            if !base {
                break;
            }
        }
    }
    Ok((selected.len() == if base { SLOTS.len() } else { 1 }).then_some(selected))
}

fn base_blocks(state: &State) -> io::Result<bool> {
    for slot in SLOTS {
        if readable_slot(state, slot)?.is_none_or(|record| record.state == SlotState::Quarantined) {
            return Ok(false);
        }
    }
    Ok(true)
}

fn admit<'a>(scheduler: &Scheduler<'a>, result: Document, slots: &mut [SlotRecord]) -> io::Result<Job<'a>> {
    let admitted = slots
        .iter()
        .map(|record| {
            (
                record.slot.clone(),
                record.admission_state().expect("selected slot is leasable"),
            )
        })
        .collect();
    let id = result.job_id.clone();
    let mut job = scheduler.create_with_slots(result, admitted)?;
    for slot in slots {
        job.record_resource(Resource {
            kind: SLOT_LEASE.into(),
            slot: slot.slot.clone(),
            since_utc: utc_now(),
        })?;
        checkpoint("queue-resource-recorded");
        slot.set(SlotState::Leased, Some(&id));
        slot.save(scheduler.state())?;
        checkpoint("queue-leased");
    }
    Ok(job)
}

// A crash can land after the runtime publishes the result but before the
// worker updates the slot. The result is immutable, so only repair the slot.
pub(crate) fn recover_released_slots(state: &State, errors: &mut BTreeMap<String, io::Error>) -> io::Result<()> {
    for slot in SLOTS {
        if !state.path(slot_path(slot)?)?.try_exists()? {
            continue;
        }
        let mut record = match SlotRecord::read(state, slot) {
            Ok(record) => record,
            Err(error) => {
                errors.insert(slot.into(), error);
                continue;
            }
        };
        if record.state != SlotState::Leased {
            continue;
        }
        if !orphaned_lease(state, &record)? {
            continue;
        }
        let Some(id) = record.lease_job.clone() else {
            continue;
        };
        let _lock = match state.lock(&format!("slot-{slot}"), Duration::ZERO) {
            Ok(lock) => lock,
            Err(error) if error.kind() == io::ErrorKind::TimedOut => continue,
            Err(error) => return Err(error),
        };
        if !matches!(
            crate::job::paint_disposition(state, &id),
            Ok(crate::paint::Disposition::None
                | crate::paint::Disposition::Removed
                | crate::paint::Disposition::Retained)
        ) {
            record.quarantine("paint-retained", Some(&id));
            record.save(state)?;
            continue;
        }
        let result = match released_slot_result(state, &id) {
            Ok(Some(result)) => result,
            // DESIGN 3.3/D8: a failed recovery must leave the lease intact.
            Ok(None) => continue,
            Err(error) => {
                errors.insert(slot.into(), error);
                continue;
            }
        };
        if result.status == Status::Quarantined {
            record.quarantine(&result.summary, Some(&id));
            if let Some(quarantine) = &mut record.quarantine {
                quarantine.xid = result
                    .block
                    .get("run")
                    .and_then(|run| run["quarantine"]["xid"].as_u64());
            }
        } else {
            record.set(SlotState::NeedsReset, None);
        }
        record.save(state)?;
        eprintln!("internal: released orphaned lease for slot {slot}");
    }
    Ok(())
}

fn released_slot_result(state: &State, id: &str) -> io::Result<Option<Document>> {
    let path = format!("runs/{id}/result.json");
    let bytes = match fs::read(state.path(&path)?) {
        Ok(bytes) => bytes,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(None),
        Err(error) => return Err(io::Error::new(error.kind(), format!("{path}: {error}"))),
    };
    Document::decode(&bytes)
        .map(Some)
        .map_err(|error| io::Error::new(error.kind(), format!("{path}: {error}")))
}

fn orphaned_lease(state: &State, record: &SlotRecord) -> io::Result<bool> {
    match &record.lease_job {
        Some(id) => job_lock_held(state, &state.path(format!("jobs/{id}"))?).map(|live| !live),
        None => Ok(true),
    }
}

fn wait_time(queued: &str, now: SystemTime) -> io::Result<u64> {
    let queued = parse_utc_seconds(queued).ok_or_else(|| invalid("invalid queue timestamp"))?;
    Ok(now
        .duration_since(SystemTime::UNIX_EPOCH)
        .unwrap_or_default()
        .saturating_sub(queued)
        .as_millis()
        .try_into()
        .unwrap_or(u64::MAX))
}

/// A live socket listener makes queue ordering active for local jobs.
pub fn serve_running(state: &State) -> io::Result<bool> {
    use std::os::unix::fs::FileTypeExt;
    let socket = state.path("state/rounds.sock")?;
    match fs::symlink_metadata(socket) {
        Ok(metadata) if metadata.file_type().is_socket() => {}
        Ok(_) => return Ok(false),
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(false),
        Err(error) => return Err(error),
    }
    let lock = state.path("state/locks/serve.lock")?;
    match state.lock_existing_path(&lock) {
        Err(error) if error.kind() == io::ErrorKind::TimedOut => Ok(true),
        Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(false),
        Ok(_) => Ok(false),
        Err(error) => Err(error),
    }
}

/// Submit a prepared job without executing its backend in this process.
pub fn submit_background(state: &State, spec: Pending, priority: Option<u8>) -> io::Result<Value> {
    if !serve_running(state)? {
        return Err(denied("no scheduler (rounds serve is not running)"));
    }
    let id = spec.job_id.clone();
    let scheduler = state.scheduler()?;
    scheduler.submit(spec, priority)?;
    let position = waiting(state)?
        .iter()
        .position(|entry| entry.spec.job_id == id)
        .map(|pos| pos + 1);
    Ok(json!({
        "schema": "rounds.pending/1", "job_id": id, "exit_code": 7,
        "state": "queued", "queue_position": position
    }))
}

/// Serializes a daemon's stop boundary with durable job admission and job exit.
#[derive(Clone, Default)]
pub struct AdmissionDrain(std::sync::Arc<std::sync::Mutex<DrainState>>);

#[derive(Default)]
struct DrainState {
    active: usize,
    drained: Option<usize>,
}

thread_local! {
    static ADMISSION_DRAIN: std::cell::RefCell<Option<AdmissionDrain>> = const { std::cell::RefCell::new(None) };
}

impl AdmissionDrain {
    pub fn scope<T>(&self, execute: impl FnOnce() -> T) -> T {
        struct Restore(Option<AdmissionDrain>);
        impl Drop for Restore {
            fn drop(&mut self) {
                ADMISSION_DRAIN.replace(self.0.take());
            }
        }
        let _restore = Restore(ADMISSION_DRAIN.replace(Some(self.clone())));
        execute()
    }

    pub fn stop(&self) -> usize {
        let mut state = self.0.lock().unwrap();
        let active = state.active;
        *state.drained.get_or_insert(active)
    }

    pub fn is_draining(&self) -> bool {
        self.0.lock().unwrap().drained.is_some()
    }
}

pub fn admission_is_draining() -> bool {
    ADMISSION_DRAIN.with_borrow(|drain| drain.as_ref().is_some_and(AdmissionDrain::is_draining))
}

pub(crate) struct ActiveAdmission(AdmissionDrain);

impl Drop for ActiveAdmission {
    fn drop(&mut self) {
        self.0.0.lock().unwrap().active -= 1;
    }
}

pub(crate) fn track_admission<T>(admit: impl FnOnce() -> io::Result<T>) -> io::Result<(T, Option<ActiveAdmission>)> {
    let Some(drain) = ADMISSION_DRAIN.with_borrow(Clone::clone) else {
        return admit().map(|job| (job, None));
    };
    let mut state = drain.0.lock().unwrap();
    if state.drained.is_some() {
        return Err(io::Error::new(io::ErrorKind::Interrupted, "daemon shutdown"));
    }
    let job = admit()?;
    state.active += 1;
    drop(state);
    Ok((job, Some(ActiveAdmission(drain))))
}

/// Run a prepared job in the caller, including local-only admission retries.
pub fn run_local(
    state: &State,
    backend: &impl SlotBackend,
    spec: Pending,
    priority: Option<u8>,
) -> io::Result<Document> {
    run_local_until(state, backend, spec, priority, &|| false)
}

/// What a foreground caller is told as soon as its job is admitted.
pub struct Admitted<'a> {
    pub job_id: &'a str,
    /// The first slot leased to the job; `None` for a job without slots.
    pub slot: Option<&'a str>,
    pub waited_ms: u64,
}

impl std::fmt::Display for Admitted<'_> {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "admitted {}", self.job_id)?;
        if let Some(slot) = self.slot {
            write!(f, " slot={slot}")?;
        }
        write!(f, " waited_ms={}", self.waited_ms)
    }
}

/// `run_local`, calling `admitted` once after admission and before the backend runs.
pub fn run_local_observed(
    state: &State,
    backend: &impl SlotBackend,
    spec: Pending,
    priority: Option<u8>,
    admitted: &dyn Fn(&Admitted<'_>),
) -> io::Result<Document> {
    run_local_inner(state, backend, spec, priority, &|| false, admitted)
}

/// Stop waiting for admission when the daemon shuts down. Admitted jobs finish normally.
pub fn run_local_until(
    state: &State,
    backend: &impl SlotBackend,
    spec: Pending,
    priority: Option<u8>,
    shutdown: &dyn Fn() -> bool,
) -> io::Result<Document> {
    run_local_inner(state, backend, spec, priority, shutdown, &|_| {})
}

fn run_local_inner(
    state: &State,
    backend: &impl SlotBackend,
    spec: Pending,
    priority: Option<u8>,
    shutdown: &dyn Fn() -> bool,
    admitted: &dyn Fn(&Admitted<'_>),
) -> io::Result<Document> {
    let shutdown = || shutdown() || admission_is_draining();
    let stop = is_child_stop(&spec);
    run_local_admission(
        state,
        backend,
        spec,
        priority,
        || {
            if stop {
                return Ok((
                    state.scheduler_while(|| {
                        check_shutdown(&shutdown)?;
                        Ok(Duration::MAX)
                    })?,
                    None,
                ));
            }
            measure_admission(
                state,
                || Measurement::sample_cpu(state),
                |cpu| read_measurement(state, &cpu),
                &shutdown,
            )
        },
        || wait_until_retry(RETRY, &shutdown),
        Watch {
            shutdown: &shutdown,
            admitted,
        },
    )
}

pub fn check_shutdown(shutdown: &dyn Fn() -> bool) -> io::Result<()> {
    if shutdown() {
        return Err(io::Error::new(io::ErrorKind::Interrupted, "daemon shutdown"));
    }
    Ok(())
}

pub fn wait_until_retry(delay: Duration, shutdown: &dyn Fn() -> bool) -> io::Result<()> {
    let deadline = Instant::now() + delay;
    loop {
        check_shutdown(shutdown)?;
        let remaining = deadline.saturating_duration_since(Instant::now());
        if remaining.is_zero() {
            return Ok(());
        }
        thread::sleep(remaining.min(CONTROL_POLL));
    }
}

/// Run a local job with caller-supplied admission sampling and retry timing.
pub fn run_local_with<'a>(
    state: &'a State,
    backend: &impl SlotBackend,
    spec: Pending,
    priority: Option<u8>,
    measure: impl Fn() -> io::Result<(Scheduler<'a>, Option<Measurement>)>,
    mut wait_retry: impl FnMut(),
) -> io::Result<Document> {
    run_local_admission(
        state,
        backend,
        spec,
        priority,
        measure,
        || {
            wait_retry();
            Ok(())
        },
        Watch {
            shutdown: &|| false,
            admitted: &|_| {},
        },
    )
}

fn is_child_stop(spec: &Pending) -> bool {
    spec.kind == "child" && spec.request["action"] == "stop"
}

/// The caller's view of a local admission: when to give up, and whom to tell on success.
pub(crate) struct Watch<'w> {
    pub shutdown: &'w dyn Fn() -> bool,
    pub admitted: &'w dyn Fn(&Admitted<'_>),
}

pub(crate) fn run_local_admission<'a>(
    state: &'a State,
    backend: &impl SlotBackend,
    spec: Pending,
    priority: Option<u8>,
    measure: impl Fn() -> io::Result<(Scheduler<'a>, Option<Measurement>)>,
    mut wait_retry: impl FnMut() -> io::Result<()>,
    watch: Watch<'_>,
) -> io::Result<Document> {
    let Watch { shutdown, admitted } = watch;
    let priority = priority.unwrap_or(5);
    if priority > 9 || job_id_kind(&spec.job_id) != Some(spec.kind.as_str()) || spec.schema != "rounds.result/1" {
        return Err(invalid("invalid local envelope or priority"));
    }
    validate_slot_request(&spec)?;
    if !backend.supports(&spec.kind) {
        return Err(invalid("no backend for this job kind"));
    }
    let stop = is_child_stop(&spec);
    let started = Instant::now();
    let mut seq = None;
    let mut wait: Option<AdmissionWait> = None;
    loop {
        check_shutdown(shutdown)?;
        let ordered = !stop && serve_running(state)?;
        let (scheduler, measured) = measure()?;
        let recent = Recent::read(state)?.bounds();
        let stopped =
            read_json::<Value>(&state.path("state/host.json")?)?.is_some_and(|host| host["admission"] == "stopped");
        if needs_slots(&spec) && !has_custody(state)? {
            return Err(denied("slot custody has not been taken"));
        }
        let mut refused = None;
        let elapsed = if wait.is_some() {
            started.elapsed().as_millis().try_into().unwrap_or(u64::MAX)
        } else {
            0
        };
        let decision = if stop {
            Some((
                None,
                Admission {
                    checked_utc: utc_now(),
                    cpu_percent: None,
                    mem_percent: None,
                    mem_available_gib: None,
                    free_gib: None,
                    job_dir_gib_max: 10.0,
                    waited_ms: 0,
                    planned: Bounds { cpus: 0, mem_gib: 0 },
                    recent_admitted: Vec::new(),
                    edi: None,
                },
            ))
        } else {
            measured
                .as_ref()
                .map(|m| m.evaluate_with_reason(backend.planned(&spec.kind), &recent, elapsed))
        };
        if let Some((reason, admission)) = decision.filter(|_| !stopped) {
            if let Some(reason) = reason {
                refused = Some((reason, format!("admission {reason}")));
            } else if let Some(mut slots) = select_slots(state, backend.slots(), &spec)? {
                if let Some(measured) = measured.filter(|_| ordered) {
                    let mut reserved = Vec::new();
                    let mut projected = Bounds { cpus: 0, mem_gib: 0 };
                    let mut slot_blocked = false;
                    for entry in waiting(state)?.into_iter().filter(|entry| {
                        entry.priority > priority
                            || (entry.priority == priority
                                && seq.is_none_or(|seq| entry.queue_seq.is_none_or(|other| other <= seq)))
                    }) {
                        if !backend.supports(&entry.spec.kind) || (slot_blocked && needs_slots(&entry.spec)) {
                            continue;
                        }
                        let planned = backend.planned(&entry.spec.kind);
                        let (reason, _) = measured.evaluate_with_reason(add_bounds(projected, planned), &recent, 0);
                        if let Some(reason) = reason {
                            refused = Some((reason, format!("admission {reason}")));
                            break;
                        }
                        let offered: Vec<_> = backend
                            .slots()
                            .iter()
                            .copied()
                            .filter(|slot| !reserved.contains(slot))
                            .collect();
                        match select_slots(state, &offered, &entry.spec)? {
                            Some(earlier) => {
                                reserved.extend(
                                    earlier
                                        .iter()
                                        .filter_map(|record| SLOTS.into_iter().find(|slot| *slot == record.slot)),
                                );
                                let remaining: Vec<_> = backend
                                    .slots()
                                    .iter()
                                    .copied()
                                    .filter(|slot| !reserved.contains(slot))
                                    .collect();
                                let Some(new_selection) = select_slots(state, &remaining, &spec)? else {
                                    let conflict = slots
                                        .iter()
                                        .find(|slot| reserved.contains(&slot.slot.as_str()))
                                        .expect("earlier lease conflicts with local selection");
                                    refused = Some((
                                        "no-slot",
                                        format!(
                                            "slot {} is wanted by waiting job {}",
                                            conflict.slot, entry.spec.job_id
                                        ),
                                    ));
                                    break;
                                };
                                slots = new_selection;
                                projected = add_bounds(projected, planned);
                            }
                            None => {
                                slot_blocked = blocks_slots(state, &entry.spec)?;
                                if slot_blocked && needs_slots(&spec) {
                                    refused = Some((
                                        "no-slot",
                                        format!(
                                            "slot {} is wanted by waiting job {}",
                                            slots[0].slot, entry.spec.job_id
                                        ),
                                    ));
                                    break;
                                }
                            }
                        }
                    }
                    if refused.is_none() {
                        let planned = add_bounds(projected, backend.planned(&spec.kind));
                        let (reason, _) = measured.evaluate_with_reason(planned, &recent, elapsed);
                        refused = reason.map(|reason| (reason, format!("admission {reason}")));
                    }
                }
                if refused.is_none() {
                    let reset = resets_slot(&spec);
                    let job_id = spec.job_id.clone();
                    let mut result = spec.result(admission);
                    if let Some(wait) = &wait {
                        result.infra_events.push(wait.event("admission")?);
                    }
                    check_shutdown(shutdown)?;
                    let job = admit(&scheduler, result, &mut slots)?;
                    drop(scheduler);
                    admitted(&Admitted {
                        job_id: &job_id,
                        slot: slots.first().map(|record| record.slot.as_str()),
                        waited_ms: elapsed,
                    });
                    return run_leased(state, backend, job, slots, reset);
                }
            } else {
                let slot = if spec.kind == "base" {
                    let mut first = None;
                    for slot in SLOTS {
                        if !backend.slots().contains(&slot) || available_slot(state, slot)?.is_none() {
                            first = Some(slot);
                            break;
                        }
                    }
                    first
                } else {
                    spec.request["slot"].as_str()
                };
                let message = if let Some(slot) = slot {
                    let label = match readable_slot(state, slot)?.map(|record| record.state) {
                        Some(SlotState::Leased) => "leased",
                        Some(SlotState::Quarantined) => "quarantined",
                        _ => "unleasable",
                    };
                    format!("slot {slot} is {label}")
                } else {
                    "admission no-slot".into()
                };
                refused = Some(("no-slot", message));
            }
        } else {
            let reason = if stopped { "host-stopped" } else { "cpu" };
            refused = Some((reason, format!("admission {reason}")));
        }
        let (reason, message) = refused.expect("unadmitted job has a refusal");
        if !matches!(spec.kind.as_str(), "build" | "gate" | "run") {
            return Err(denied(&message));
        }
        if seq.is_none() {
            seq = Some(next_sequence(state)?);
        }
        AdmissionWait::record(&mut wait, reason);
        drop(scheduler);
        wait_retry()?;
    }
}

fn add_bounds(first: Bounds, second: Bounds) -> Bounds {
    Bounds {
        cpus: first.cpus.saturating_add(second.cpus),
        mem_gib: first.mem_gib.saturating_add(second.mem_gib),
    }
}

fn blocks_slots(state: &State, spec: &Pending) -> io::Result<bool> {
    if spec.kind == "base" {
        base_blocks(state)
    } else {
        Ok(spec.request["slot"].is_null())
    }
}

/// Recover the highest occurrence committed before its marker could be written.
fn recover_schedule_watermark(
    scheduler: &Scheduler<'_>,
    marker: &std::path::Path,
    suffix: &str,
) -> io::Result<Option<u64>> {
    let state = scheduler.state();
    let queued = entries(state, "state/queue")?;
    let ledger = state.ledger_snapshot()?;
    let cancellations = cancellation_ids(state, |_, _| {})?;
    let committed = queued
        .iter()
        .filter(|path| path.extension().is_some_and(|ext| ext == "json"))
        .filter_map(|path| path.file_stem()?.to_str())
        .chain(
            ledger
                .iter()
                .filter(|event| event.kind == "job")
                .map(|event| event.id.as_str()),
        )
        .chain(cancellations.iter().map(String::as_str))
        .filter_map(|id| {
            let stamp = id.strip_prefix("build-")?.strip_suffix(suffix)?;
            let [y1, y2, y3, y4, m1, m2, d1, d2, b'T', h1, h2, n1, n2, s1, s2, b'Z'] = *stamp.as_bytes() else {
                return None;
            };
            let utc = [
                y1, y2, y3, y4, b'-', m1, m2, b'-', d1, d2, b'T', h1, h2, b':', n1, n2, b':', s1, s2, b'Z',
            ];
            Some(parse_utc_seconds(std::str::from_utf8(&utc).ok()?)?.as_secs())
        })
        .max();
    let saved = read_json::<u64>(marker)?;
    if let Some(seconds) = committed.filter(|_| committed > saved) {
        state.json(marker, &seconds)?;
    }
    Ok(saved.max(committed))
}

/// Submit at most one build for the latest occurrence of a daily schedule.
pub fn submit_scheduled_build(
    state: &State,
    name: &str,
    now: SystemTime,
    utc_offset: Duration,
    prepare: impl FnOnce(String) -> io::Result<Pending>,
) -> io::Result<Option<String>> {
    const DAY: u64 = 86_400;
    let offset = utc_offset.as_secs();
    if offset >= DAY {
        return Err(invalid("daily UTC offset must be less than one day"));
    }
    let Ok(elapsed) = now.duration_since(SystemTime::UNIX_EPOCH) else {
        return Ok(None);
    };
    let Some(since_first) = elapsed.as_secs().checked_sub(offset) else {
        return Ok(None);
    };
    // Unix day boundaries are UTC. Before today's cutoff the latest due
    // occurrence is yesterday's; after downtime only the latest is eligible.
    let seconds = since_first / DAY * DAY + offset;
    let occurrence = SystemTime::UNIX_EPOCH + Duration::from_secs(seconds);
    let digest = crate::sha256(name.as_bytes())?;
    let marker = state.path(format!("state/schedule/{digest}.json"))?;
    let already_current = || -> io::Result<bool> { Ok(read_json::<u64>(&marker)?.is_some_and(|last| last >= seconds)) };
    if already_current()? {
        return Ok(None);
    }

    // The stable ID bridges a kill between the queue commit and the marker
    // write. Queue entries, the ledger and cancellations all reserve it.
    let stamp = crate::state::utc_at(occurrence).replace(['-', ':'], "");
    let suffix = format!("-{}", &digest[..8]);
    let id = format!("build-{stamp}{suffix}");
    {
        let scheduler = state.scheduler()?;
        if recover_schedule_watermark(&scheduler, &marker, &suffix)?.is_some_and(|last| last >= seconds) {
            return Ok(None);
        }
    }

    let spec = prepare(id.clone())?;
    if spec.job_id != id || spec.kind != "build" || spec.caller.role != Role::Coordinator {
        return Err(invalid("invalid scheduled build envelope"));
    }
    let scheduler = state.scheduler()?;
    if already_current()?
        || recover_schedule_watermark(&scheduler, &marker, &suffix)?.is_some_and(|last| last >= seconds)
    {
        return Ok(None);
    }
    let submitted = !scheduler.used_job_id(&id)?;
    if submitted {
        scheduler.submit(spec, None)?;
    }
    state.json(marker, &seconds)?;
    Ok(submitted.then_some(id))
}

/// Poll the control plane while workers run. Completion wakes dispatch
/// immediately, independently of the admission retry timer.
pub fn schedule(
    state: &State,
    backend: &impl SlotBackend,
    shutdown: &dyn Fn() -> bool,
    mut poll: impl FnMut() -> io::Result<bool>,
) -> io::Result<usize> {
    dispatch(
        state,
        backend,
        || {
            measure_admission(
                state,
                || Measurement::sample_cpu(state),
                |cpu| read_measurement(state, &cpu),
                shutdown,
            )
        },
        &mut poll,
        shutdown,
    )
}

#[cfg(test)]
pub(crate) fn schedule_with(
    state: &State,
    backend: &impl SlotBackend,
    measure: impl Fn() -> io::Result<Measurement>,
    poll: &mut impl FnMut() -> io::Result<bool>,
) -> io::Result<()> {
    schedule_with_sample(state, backend, || Ok(()), |()| measure().map(Some), poll)
}

pub(crate) fn read_measurement(state: &State, sample: &CpuSample) -> io::Result<Option<Measurement>> {
    (!sample.is_stale())
        .then(|| Measurement::read(state.tmp(), sample))
        .transpose()
}

fn measure_admission<'a, T>(
    state: &'a State,
    sample: impl Fn() -> io::Result<T>,
    measure: impl Fn(T) -> io::Result<Option<Measurement>>,
    shutdown: &dyn Fn() -> bool,
) -> io::Result<(Scheduler<'a>, Option<Measurement>)> {
    for attempt in 0..3 {
        check_shutdown(shutdown)?;
        let sample = sample()?;
        let scheduler = state.scheduler_while(|| {
            check_shutdown(shutdown)?;
            Ok(Duration::MAX)
        })?;
        let measured = measure(sample)?;
        if measured.is_some() || attempt == 2 {
            return Ok((scheduler, measured));
        }
    }
    unreachable!()
}

#[cfg(test)]
pub(crate) fn schedule_with_sample<T>(
    state: &State,
    backend: &impl SlotBackend,
    sample: impl Fn() -> io::Result<T>,
    measure: impl Fn(T) -> io::Result<Option<Measurement>>,
    poll: &mut impl FnMut() -> io::Result<bool>,
) -> io::Result<()> {
    dispatch(
        state,
        backend,
        || measure_admission(state, &sample, &measure, &|| false),
        poll,
        &|| false,
    )
    .map(|_| ())
}

fn dispatch<'a>(
    state: &'a State,
    backend: &impl SlotBackend,
    measure: impl Fn() -> io::Result<(Scheduler<'a>, Option<Measurement>)>,
    poll: &mut impl FnMut() -> io::Result<bool>,
    drain: &dyn Fn() -> bool,
) -> io::Result<usize> {
    let stopping = AtomicBool::new(false);
    thread::scope(|scope| {
        // Signal workers on errors too, before the scope joins them.
        struct StopOnExit<'a>(&'a AtomicBool);
        impl Drop for StopOnExit<'_> {
            fn drop(&mut self) {
                self.0.store(true, Ordering::Release);
            }
        }
        let stop_on_exit = StopOnExit(&stopping);
        let shutdown = || stopping.load(Ordering::Acquire);
        let (send, receive) = mpsc::channel();
        let mut retry_at = Instant::now();
        let mut workers = Vec::new();
        let queue_path = state.path("state/queue")?;
        let mut queue_modified = None;
        let mut reported_unsupported = BTreeSet::new();
        let mut reported_slots = BTreeMap::new();
        'scheduling: while poll()? {
            while let Ok(outcome) = receive.try_recv() {
                outcome?;
                retry_at = Instant::now();
            }
            workers.retain(|worker: &thread::ScopedJoinHandle<'_, ()>| !worker.is_finished());
            let modified = match fs::metadata(&queue_path) {
                Ok(metadata) => Some(metadata.modified()?),
                Err(error) if error.kind() == io::ErrorKind::NotFound => None,
                Err(error) => return Err(error),
            };
            if modified != queue_modified || Instant::now() >= retry_at {
                let (scheduler, measured) = match measure() {
                    Err(error) if error.kind() == io::ErrorKind::Interrupted && drain() => break,
                    result => result?,
                };
                reported_slots.retain(|slot, _| scheduler.recovery_errors.contains_key(slot));
                for (id, err) in &scheduler.recovery_errors {
                    if SLOTS.contains(&id.as_str()) {
                        let message = err.to_string();
                        if reported_slots.get(id.as_str()) == Some(&message) {
                            continue;
                        }
                        // Slot attention is also available on demand through status.
                        reported_slots.insert(id.clone(), message);
                    }
                    eprintln!("internal: recovery of {id}: {err}");
                }
                let host: Option<Value> = read_json(&state.path("state/host.json")?)?;
                let stopped = host.is_some_and(|host| host["admission"] == "stopped");
                let mut recent = Recent::read(state)?.bounds();
                let mut slot_blocked = false;
                let paths = entries(state, "state/queue")?;
                let entries = scan_waiting(state, &paths, warn_queue_file)?;
                // A failed read or decode does not remove a job from the queue.
                let waiting_ids: BTreeSet<_> = paths
                    .iter()
                    .filter(|path| path.extension().is_some_and(|ext| ext == "json"))
                    .filter_map(|path| path.file_stem()?.to_str())
                    .collect();
                reported_unsupported.retain(|id: &String| waiting_ids.contains(id.as_str()));
                for mut entry in entries {
                    if slot_blocked && needs_slots(&entry.spec) {
                        continue;
                    }
                    if !backend.supports(&entry.spec.kind) {
                        if reported_unsupported.insert(entry.spec.job_id.clone()) {
                            eprintln!(
                                "internal: no backend for waiting {} job {}",
                                entry.spec.kind, entry.spec.job_id
                            );
                        }
                        // DESIGN 16.11 D6: only an admission refusal blocks later jobs.
                        continue;
                    }
                    let (reason, admission) = match measured.as_ref().filter(|_| !stopped) {
                        Some(measured) => measured.evaluate_with_reason(
                            backend.planned(&entry.spec.kind),
                            &recent,
                            wait_time(&entry.queued_utc, SystemTime::now())?,
                        ),
                        None => {
                            entry.record_refusal(state, if stopped { "host-stopped" } else { "cpu" })?;
                            break;
                        }
                    };
                    if let Some(reason) = reason {
                        entry.record_refusal(state, reason)?;
                        break;
                    }
                    if needs_slots(&entry.spec) && !has_custody(state)? {
                        // No job result/error writer is available at this pre-start seam.
                        entry.record_refusal(state, "no-slot")?;
                        continue;
                    }
                    let Some(mut slots) = select_slots(state, backend.slots(), &entry.spec)? else {
                        entry.record_refusal(state, "no-slot")?;
                        slot_blocked = blocks_slots(state, &entry.spec)?;
                        continue;
                    };
                    recent.push((entry.spec.job_id.clone(), admission.planned));
                    let reset = resets_slot(&entry.spec);
                    let mut result = entry.spec.result(admission);
                    if let Some(wait) = &entry.wait {
                        result.infra_events.push(wait.event("admission")?);
                    }
                    let gate = result.kind == "gate";
                    if drain() {
                        break 'scheduling;
                    }
                    let job = match admit(&scheduler, result, &mut slots) {
                        Err(error) if error.kind() == io::ErrorKind::Interrupted && drain() => break 'scheduling,
                        result => result?,
                    };
                    let send = send.clone();
                    let admission = ADMISSION_DRAIN.with_borrow(Clone::clone);
                    workers.push(scope.spawn(move || {
                        let execute = || {
                            let outcome = if gate {
                                backend.execute_gate(job)
                            } else {
                                run_leased(state, backend, job, slots, reset)
                            }
                            .map(|result| backend.after_background_run(&result, &shutdown));
                            let _ = send.send(outcome);
                        };
                        if let Some(admission) = admission {
                            admission.scope(execute);
                        } else {
                            execute();
                        }
                    }));
                }
                queue_modified = fs::metadata(&queue_path).and_then(|metadata| metadata.modified()).ok();
                retry_at = Instant::now() + RETRY;
            }
            thread::sleep(CONTROL_POLL);
        }
        let drained = workers.iter().filter(|worker| !worker.is_finished()).count();
        drop(stop_on_exit);
        for worker in workers {
            worker.join().map_err(|_| io::Error::other("slot worker panicked"))?;
        }
        for outcome in receive.try_iter() {
            outcome?;
        }
        Ok(drained)
    })
}

fn set_host_admission(state: &State, admission: &str, reason: &str) -> io::Result<()> {
    let path = "state/host.json";
    let mut host = read_json::<serde_json::Map<String, Value>>(&state.path(path)?)?.unwrap_or_default();
    host.insert("admission".into(), json!(admission));
    host.insert("reason".into(), json!(reason));
    state.json(path, &host)
}

pub fn host_admission_resume(state: &State, caller: &Caller, reason: &str) -> io::Result<()> {
    if !matches!(caller.role, Role::Coordinator | Role::Owner) {
        return Err(denied("host admission resume requires coordinator"));
    }
    if reason.trim().is_empty() {
        return Err(invalid("host admission resume requires a reason"));
    }
    let _scheduler = state.lock("scheduler", Duration::from_secs(30))?;
    let argv = ["host-admission", "resume", "--reason", reason].map(str::to_owned);
    state.audit(caller, None, &argv, 0)?;
    set_host_admission(state, "open", reason)
}

pub(crate) fn apply_stop_fault(state: &State, job: &str, stop: xid::StopFault) -> io::Result<()> {
    let at = stop.timestamp_us;
    let event = xid::Event::Fault(stop.fault);
    apply_journal_event_inner(state, Some(event), Some(at), &stop.journal, Some(job))
}

fn apply_journal_event(
    state: &State,
    event: Option<xid::Event>,
    timestamp_us: Option<u64>,
    window: &str,
) -> io::Result<()> {
    apply_journal_event_inner(state, event, timestamp_us, window, None)
}

fn apply_journal_event_inner(
    state: &State,
    event: Option<xid::Event>,
    timestamp_us: Option<u64>,
    window: &str,
    stop_job: Option<&str>,
) -> io::Result<()> {
    let _scheduler = state.lock("scheduler", Duration::from_secs(30))?;
    let (reason, fault) = match &event {
        Some(xid::Event::Fault(fault)) if fault.slot.is_some() => ("xid", Some(fault)),
        Some(xid::Event::Fault(fault)) => ("xid-unattributed", Some(fault)),
        Some(xid::Event::Known) => ("xid-known", None),
        None => ("host-instability", None),
    };
    let attributed_slot = fault.and_then(|fault| fault.slot.as_deref());
    if matches!(reason, "xid-unattributed" | "host-instability") {
        set_host_admission(state, "stopped", reason)?;
    }
    for slot in SLOTS {
        if attributed_slot.is_some_and(|target| target != slot) {
            continue;
        }
        let Some(record) = readable_slot(state, slot)? else {
            continue;
        };
        let Some(id) = record.lease_job else {
            continue;
        };
        if stop_job != Some(id.as_str())
            && timestamp_us
                .zip(record.leased_utc.as_deref().and_then(parse_utc_seconds))
                .is_some_and(|(event, lease)| u128::from(event) < lease.as_micros())
        {
            continue;
        }
        let path = state.path(format!("jobs/{id}/job.json"))?;
        if read_json::<JobRecord>(&path)?.is_none_or(|job| job.state.starts_with("done:")) {
            continue;
        }
        if reason == "xid-known" {
            state.write(format!("jobs/{id}/xid-known"), b"")?;
        } else {
            xid::preserve(state, &id, reason, fault, window)?;
        }
    }
    Ok(())
}

fn journal_boundary(
    feed: &mut dyn xid::Feed,
    mut poll: impl FnMut(&mut dyn xid::Feed) -> io::Result<()>,
) -> io::Result<()> {
    let started = std::time::Instant::now();
    feed.begin_boundary()?;
    while !feed.boundary_reached() {
        if started.elapsed() >= Duration::from_secs(120) {
            return Err(io::Error::new(io::ErrorKind::TimedOut, "journal boundary not reached"));
        }
        poll(feed)?;
    }
    Ok(())
}

fn follow_journal(
    state: &State,
    feed: &mut dyn xid::Feed,
    stop: &AtomicBool,
    ready: std::sync::mpsc::SyncSender<()>,
    requests: std::sync::mpsc::Receiver<std::sync::mpsc::SyncSender<()>>,
) -> io::Result<()> {
    let mut parser = xid::Attribution::default();
    let mut window = std::collections::VecDeque::new();
    let mut poll = |feed: &mut dyn xid::Feed| -> io::Result<()> {
        let Some(row) = feed.next()? else { return Ok(()) };
        let event = parser.observe(&row.message, feed.slots());
        if !row.historical {
            if window.len() == 128 {
                window.pop_front();
            }
            window.push_back(row.message);
            if let Some(event) = event {
                let evidence = window.iter().map(String::as_str).collect::<Vec<_>>().join("\n");
                apply_journal_event(state, Some(event), row.timestamp_us, &evidence)?;
            }
        }
        Ok(())
    };
    let mut reply = None;
    let followed = (|| {
        journal_boundary(feed, &mut poll)?;
        let _ = ready.send(());
        while !stop.load(Ordering::Acquire) {
            if let Ok(request) = requests.try_recv() {
                reply = Some(request);
                journal_boundary(feed, &mut poll)?;
                let _ = reply.take().expect("pending catch-up request").send(());
            } else {
                poll(feed)?;
            }
        }
        journal_boundary(feed, &mut poll)?;
        Ok::<(), io::Error>(())
    })();
    if let Err(error) = followed {
        apply_journal_event(state, None, None, &format!("{error}\n"))?;
        return Err(error);
    }
    Ok(())
}

fn run_leased(
    state: &State,
    backend: &impl SlotBackend,
    mut job: Job<'_>,
    mut records: Vec<SlotRecord>,
    with_reset: bool,
) -> io::Result<Document> {
    let mut locks = Vec::new();
    let mut slots = Vec::new();
    for record in &records {
        locks.push(state.lock(&format!("slot-{}", record.slot), Duration::ZERO)?);
        slots.push(LeasedSlot {
            slot: record.slot.clone(),
            reset: with_reset && job.admitted_slot_state(&record.slot) == AdmittedSlotState::NeedsReset,
        });
    }
    let stop = AtomicBool::new(false);
    let ran = thread::scope(|scope| {
        struct StopOnDrop<'a>(&'a AtomicBool);
        impl Drop for StopOnDrop<'_> {
            fn drop(&mut self) {
                self.0.store(true, Ordering::Release);
            }
        }
        let stop_on_drop = StopOnDrop(&stop);
        let (ready, readiness) = std::sync::mpsc::sync_channel(1);
        let worker = if slots.is_empty() || job.cancellation_requested()? {
            None
        } else {
            match backend.journal(&job.result_mut().started_utc) {
                Ok(Some(mut feed)) => {
                    let stop = &stop;
                    let (send, requests) = std::sync::mpsc::channel();
                    job.journal_requests = Some(send);
                    Some(scope.spawn(move || follow_journal(state, feed.as_mut(), stop, ready, requests)))
                }
                Ok(None) => None,
                Err(error) => {
                    apply_journal_event(state, None, None, &format!("{error}\n"))?;
                    None
                }
            }
        };
        let result = (|| {
            if worker.is_some() {
                readiness
                    .recv()
                    .map_err(|_| io::Error::other("journal watcher failed before readiness"))?;
            }
            if job.cancellation_requested()? {
                Ok((Status::Infra, "cancelled".into()))
            } else if job.host_interruption_requested()? {
                Ok((Status::Infra, "host journal interruption".into()))
            } else if job.result_mut().kind == "run" {
                crate::handoff::record_native_job(state, job.result_mut())
                    .and_then(|()| backend.execute(&slots, &mut job))
            } else {
                backend.execute(&slots, &mut job)
            }
        })();
        drop(stop_on_drop);
        if let Some(worker) = worker {
            worker
                .join()
                .map_err(|_| io::Error::other("journal watcher panicked"))??;
        }
        result
    });
    let (status, summary) = ran.unwrap_or_else(|error| (Status::Infra, error.to_string()));
    let final_states: Vec<_> = slots
        .iter()
        .map(|slot| {
            (
                job.admitted_slot_state(&slot.slot),
                job.completed_slot_reset(&slot.slot),
            )
        })
        .collect();
    if !matches!(
        crate::job::paint_disposition(state, &job.result_mut().job_id),
        Ok(crate::paint::Disposition::None | crate::paint::Disposition::Removed | crate::paint::Disposition::Retained)
    ) {
        for record in &records {
            // Host steps only update the on-disk lease while it is held.
            let mut current = SlotRecord::read(state, &record.slot)?;
            current.quarantine("paint-retained", Some(&job.result_mut().job_id));
            current.save(state)?;
        }
        let id = job.result_mut().job_id.clone();
        job.retain_paint()?;
        return Err(io::Error::other(KeptPaintJob(id)));
    }
    for record in &records {
        job.release_resource(SLOT_LEASE, &record.slot)?;
    }
    let base_host_refused = job.base_host_refused();
    let id = job.result_mut().job_id.clone();
    let xid = job
        .result_mut()
        .block
        .get("run")
        .and_then(|run| run["quarantine"]["xid"].as_u64());
    let mut attempted = false;
    let error_summary = summary.clone();
    let after_publish = |result: &Document| {
        if result.kind == "run"
            && result.request["no_post"] != true
            && let Err(error) = backend.post_run_result(result)
        {
            eprintln!("{}: card post: {error}", result.job_id);
        }
    };
    job.finish_with_release(status, &summary, after_publish, move |result| {
        // A failed write during the normal pass stays leased for recovery.
        // Every other slot has already had its own write attempted.
        if attempted {
            return Ok(());
        }
        attempted = true;
        checkpoint(if result.is_some() {
            "queue-before-slot-release"
        } else {
            "queue-error-before-slot-write"
        });
        let (status, summary, xid) = result.map_or((status, error_summary.as_str(), xid), |result| {
            (
                result.status,
                result.summary.as_str(),
                result
                    .block
                    .get("run")
                    .and_then(|run| run["quarantine"]["xid"].as_u64()),
            )
        });
        let incident = xid::incident(state, &id)?;
        let (status, summary, xid) = match &incident {
            Some(incident) if incident.reason != "host-instability" => {
                (Status::Quarantined, incident.reason.as_str(), incident.xid)
            }
            _ => (status, summary, xid),
        };
        let base_refused =
            result.is_some_and(|result| result.kind == "base" && status == Status::Infra && base_host_refused);
        let mut first_error = None;
        for (record, &(admitted, reset)) in records.iter_mut().zip(&final_states) {
            // The leased backend can update the fingerprint between host steps.
            match SlotRecord::read(state, &record.slot) {
                Ok(current) => record.edi_fingerprint = current.edi_fingerprint,
                Err(error) => {
                    first_error.get_or_insert(error);
                    continue;
                }
            }
            match status {
                Status::Quarantined
                    if incident
                        .as_ref()
                        .and_then(|incident| incident.slot.as_deref())
                        .is_none_or(|slot| slot == record.slot) =>
                {
                    record.quarantine(summary, Some(&id));
                    if let Some(quarantine) = &mut record.quarantine {
                        quarantine.xid = xid;
                    }
                }
                Status::Pass | Status::Fail if result.is_some() && (admitted == AdmittedSlotState::Free || reset) => {
                    record.set(SlotState::Free, None);
                }
                Status::Infra if base_refused && admitted == AdmittedSlotState::Free => {
                    record.set(SlotState::Free, None);
                }
                _ => record.set(SlotState::NeedsReset, None),
            }
            if let Err(error) = record.save(state) {
                first_error.get_or_insert(error);
            }
        }
        locks.clear();
        if result.is_none() && first_error.is_none() {
            checkpoint("queue-error-slot-unlocked");
        }
        first_error.map_or(Ok(()), Err)
    })
}

#[cfg(test)]
mod xid_tests;

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicU32, Ordering};

    #[test]
    fn admission_drain_serializes_admission_and_snapshots_only_active_jobs() {
        let drain = AdmissionDrain::default();
        drain.scope(|| {
            let (_, finished) = track_admission(|| Ok(())).unwrap();
            drop(finished);
        });
        let (admitted, in_admission) = std::sync::mpsc::channel();
        let (stop_attempt, requested) = std::sync::mpsc::channel();
        let (complete, wait_for_stop) = std::sync::mpsc::channel();
        thread::scope(|scope| {
            let admission = &drain;
            scope.spawn(move || {
                admission.scope(|| {
                    let (_, running) = track_admission(|| {
                        assert!(admission.0.try_lock().is_err(), "admission must hold the drain lock");
                        admitted.send(()).unwrap();
                        requested.recv().unwrap();
                        Ok(())
                    })
                    .unwrap();
                    wait_for_stop.recv().unwrap();
                    drop(running);
                });
            });
            in_admission.recv().unwrap();
            stop_attempt.send(()).unwrap();
            let drained = drain.stop();
            complete.send(()).unwrap();
            assert_eq!(drained, 1);
        });
        assert_eq!(drain.stop(), 1);
        drain.scope(|| {
            let result = track_admission(|| -> io::Result<()> { panic!("admitted after stop") });
            assert!(matches!(result, Err(error) if error.kind() == io::ErrorKind::Interrupted));
        });
    }

    #[test]
    fn drain_requested_during_measurement_leaves_waiting_jobs_queued() {
        struct NoRun;
        impl SlotBackend for NoRun {
            fn slots(&self) -> &[&str] {
                &[]
            }

            fn supports(&self, kind: &str) -> bool {
                kind == "build"
            }

            fn run(&self, _: &str, _: bool, _: &mut Job<'_>) -> io::Result<(Status, String)> {
                Err(io::Error::other("draining scheduler admitted a waiting job"))
            }
        }

        let root = std::env::temp_dir().join(format!("rounds-scheduler-drain-{}", std::process::id()));
        fs::create_dir_all(root.join("src/.git")).unwrap();
        fs::create_dir(root.join("tmp")).unwrap();
        let state = State::open(&root).unwrap();
        let draft = Document::decode(include_bytes!("../../../tests/fixtures/results/build.json")).unwrap();
        state.scheduler().unwrap().submit(Pending::from(&draft), None).unwrap();
        let path = state.path(format!("state/queue/{}.json", draft.job_id)).unwrap();
        let queued = fs::read(&path).unwrap();
        let draining = std::cell::Cell::new(false);
        let result = dispatch(
            &state,
            &NoRun,
            || {
                let scheduler = state.scheduler()?;
                draining.set(true);
                Ok((
                    scheduler,
                    Some(Measurement {
                        cpu_percent: 5.0,
                        cpus: 22,
                        total_memory: 117 * (1 << 30),
                        available_memory: 110 * (1 << 30),
                        free_bytes: 110 * (1 << 30),
                    }),
                ))
            },
            &mut || Ok(!draining.get()),
            &|| draining.get(),
        );
        assert_eq!(
            fs::read(path).ok().as_deref(),
            Some(queued.as_slice()),
            "waiting job was admitted"
        );
        assert_eq!(result.unwrap(), 0);
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn shutdown_interrupts_contended_scheduler_admission() {
        let root = std::env::temp_dir().join(format!("rounds-scheduler-shutdown-{}", std::process::id()));
        fs::create_dir_all(root.join("src/.git")).unwrap();
        fs::create_dir(root.join("tmp")).unwrap();
        let state = State::open(&root).unwrap();
        let _held = state.lock("scheduler", Duration::ZERO).unwrap();
        let checks = std::cell::Cell::new(0);
        let outcome = measure_admission(
            &state,
            || Ok(()),
            |()| panic!("measurement ran despite shutdown"),
            &|| {
                checks.set(checks.get() + 1);
                checks.get() >= 3
            },
        );
        assert_eq!(outcome.err().unwrap().kind(), io::ErrorKind::Interrupted);
        drop(_held);
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn shutdown_interrupts_local_admission_wait() {
        struct NoAdmission;
        impl SlotBackend for NoAdmission {
            fn slots(&self) -> &[&str] {
                &[]
            }

            fn supports(&self, kind: &str) -> bool {
                kind == "build"
            }

            fn run(&self, _: &str, _: bool, _: &mut Job<'_>) -> io::Result<(Status, String)> {
                panic!("unadmitted job reached the backend");
            }
        }

        let root = std::env::temp_dir().join(format!("rounds-admission-shutdown-{}", std::process::id()));
        fs::create_dir_all(root.join("src/.git")).unwrap();
        fs::create_dir(root.join("tmp")).unwrap();
        let state = State::open(&root).unwrap();
        let draft = Document::decode(include_bytes!("../../../tests/fixtures/results/build.json")).unwrap();
        let drain = AdmissionDrain::default();
        drain.stop();
        let refused = drain.scope(|| run_local(&state, &NoAdmission, Pending::from(&draft), None));
        assert!(matches!(refused, Err(error) if error.kind() == io::ErrorKind::Interrupted));
        let stopping = AtomicBool::new(false);
        let shutdown = || stopping.load(Ordering::Acquire);
        let started = Instant::now();
        let result = thread::scope(|scope| {
            let (waiting, ready) = mpsc::channel();
            let stopping = &stopping;
            scope.spawn(move || {
                ready.recv_timeout(Duration::from_secs(2)).unwrap();
                stopping.store(true, Ordering::Release);
            });
            run_local_admission(
                &state,
                &NoAdmission,
                Pending::from(&draft),
                None,
                || Ok((state.scheduler()?, None)),
                || {
                    waiting.send(()).unwrap();
                    wait_until_retry(Duration::from_secs(3), &shutdown)
                },
                Watch {
                    shutdown: &shutdown,
                    admitted: &|_| panic!("unadmitted job was reported admitted"),
                },
            )
        });
        fs::remove_dir_all(root).unwrap();
        assert!(
            started.elapsed() < Duration::from_secs(2),
            "shutdown did not wake the admission wait"
        );
        assert_eq!(result.unwrap_err().kind(), io::ErrorKind::Interrupted);
    }

    #[test]
    fn child_fingerprint_is_preserved_when_foreign_change_quarantines_the_slot() {
        use crate::base::build::HostReply;
        struct Replaced<'a>(&'a State);
        impl SlotBackend for Replaced<'_> {
            fn slots(&self) -> &[&str] {
                &["c01"]
            }

            fn run(&self, slot: &str, _: bool, job: &mut Job<'_>) -> io::Result<(Status, String)> {
                child_host_step(self.0, slot, |expected| {
                    assert_eq!(expected, None);
                    Ok(HostReply {
                        exit: 0,
                        refused_reason: None,
                        error: None,
                        data: json!({"edi_fingerprint":"baseline"}),
                    })
                })?;
                let refusal = child_host_step(self.0, slot, |expected| {
                    assert_eq!(expected, Some("baseline"));
                    Ok(HostReply {
                        exit: 2,
                        refused_reason: Some("foreign-change".into()),
                        error: None,
                        data: json!({"foreign_change":{"expected":expected,"observed":"replacement"}}),
                    })
                });
                let detail = refusal.err().and_then(|error| foreign_change(&error).cloned()).unwrap();
                job.result_mut().infra_events.push(crate::result::InfraEvent {
                    kind: "foreign-change".into(),
                    step: "child-stop".into(),
                    at_utc: utc_now(),
                    detail,
                    evidence: None,
                });
                Ok((Status::Quarantined, "foreign-change".into()))
            }
        }
        let root = std::env::temp_dir().join(format!("rounds-foreign-release-{}", std::process::id()));
        fs::create_dir_all(root.join("src/.git")).unwrap();
        fs::create_dir(root.join("tmp")).unwrap();
        let state = State::open(&root).unwrap();
        let mut draft = Document::decode(include_bytes!("../../../tests/fixtures/results/run.json")).unwrap();
        draft.binding = None;
        draft.admission.edi.as_mut().unwrap()["slot"] = json!("c01");
        draft.block.insert("run".into(), json!({}));
        draft.evidence.clear();
        draft.infra_events.clear();
        let backend = Replaced(&state);
        let scheduler = state.scheduler().unwrap();
        let mut slots = select_slots(&state, backend.slots(), &Pending::from(&draft))
            .unwrap()
            .unwrap();
        let job = admit(&scheduler, draft, &mut slots).unwrap();
        drop(scheduler);
        let result = run_leased(&state, &backend, job, slots, true).unwrap();
        assert_eq!(result.status, Status::Quarantined);
        assert_eq!(result.exit_code, 5);
        assert_eq!(result.infra_events[0].detail["observed"], "replacement");
        let slot = SlotRecord::read(&state, "c01").unwrap();
        assert!(slot.state == SlotState::Quarantined);
        assert_eq!(slot.quarantine.unwrap().reason, "foreign-change");
        assert_eq!(slot.edi_fingerprint.as_deref(), Some("baseline"));
        fs::remove_dir_all(&root).unwrap();
    }

    #[test]
    fn paint_retained_quarantine_preserves_post_start_fingerprint() {
        struct Retained<'a>(&'a State);
        impl SlotBackend for Retained<'_> {
            fn slots(&self) -> &[&str] {
                &["c03"]
            }

            fn run(&self, slot: &str, _: bool, job: &mut Job<'_>) -> io::Result<(Status, String)> {
                for (before, after) in [("pre-reset", "post-reset"), ("post-reset", "post-start")] {
                    child_host_step(self.0, slot, |expected| {
                        assert_eq!(expected, Some(before));
                        Ok(crate::base::build::HostReply {
                            exit: 0,
                            refused_reason: None,
                            error: None,
                            data: json!({"edi_fingerprint":after}),
                        })
                    })?;
                }
                let journal = crate::job::paint_journal(self.0, &job.result_mut().job_id)?;
                self.0.write(
                    journal,
                    include_bytes!("../../../tests/fixtures/collectors/desktop_paint_recovery/fu557/steps.jsonl"),
                )?;
                Ok((Status::Infra, "paint disposition is unresolved".into()))
            }
        }

        let root = std::env::temp_dir().join(format!("rounds-paint-fingerprint-{}", std::process::id()));
        fs::create_dir_all(root.join("src/.git")).unwrap();
        fs::create_dir(root.join("tmp")).unwrap();
        let state = State::open(&root).unwrap();
        let mut slot = SlotRecord::read(&state, "c03").unwrap();
        slot.edi_fingerprint = Some("pre-reset".into());
        slot.save(&state).unwrap();
        let mut draft = Document::decode(include_bytes!("../../../tests/fixtures/results/run.json")).unwrap();
        draft.job_id = "run-20261207T072815Z-5aaade67".into();
        draft.request["slot"] = json!("c03");
        draft.admission.edi.as_mut().unwrap()["slot"] = json!("c03");
        draft.binding = None;
        draft.evidence.clear();
        let backend = Retained(&state);
        let scheduler = state.scheduler().unwrap();
        let mut slots = select_slots(&state, backend.slots(), &Pending::from(&draft))
            .unwrap()
            .unwrap();
        let job = admit(&scheduler, draft, &mut slots).unwrap();
        drop(scheduler);
        let error = run_leased(&state, &backend, job, slots, true).unwrap_err();
        assert_eq!(kept_paint_job(&error), Some("run-20261207T072815Z-5aaade67"));
        let slot = SlotRecord::read(&state, "c03").unwrap();
        assert_eq!(slot.quarantine.unwrap().reason, "paint-retained");
        let fingerprint = slot.edi_fingerprint;
        fs::remove_dir_all(&root).unwrap();
        assert_eq!(fingerprint.as_deref(), Some("post-start"));
    }

    #[test]
    fn cancel_before_backend_starts_publishes_and_releases_slot() {
        struct NeverRun;
        impl SlotBackend for NeverRun {
            fn slots(&self) -> &[&str] {
                &["c01"]
            }

            fn run(&self, _: &str, _: bool, _: &mut Job<'_>) -> io::Result<(Status, String)> {
                panic!("cancelled job reached the backend");
            }
        }

        static NEXT: AtomicU32 = AtomicU32::new(0);
        let root = std::env::temp_dir().join(format!(
            "rounds-pre-run-cancel-{}-{}",
            std::process::id(),
            NEXT.fetch_add(1, Ordering::Relaxed)
        ));
        struct Cleanup(PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        fs::create_dir(&root).unwrap();
        let _cleanup = Cleanup(root.clone());
        fs::create_dir_all(root.join("src/.git")).unwrap();
        fs::create_dir(root.join("tmp")).unwrap();
        let state = State::open(&root).unwrap();
        let mut draft = Document::decode(include_bytes!("../../../tests/fixtures/results/run.json")).unwrap();
        draft.binding = None;
        draft.admission.edi.as_mut().unwrap()["slot"] = json!("c01");
        draft.block.insert("run".into(), json!({}));
        draft.evidence.clear();
        draft.infra_events.clear();
        let id = draft.job_id.clone();
        let mut caller = draft.caller.clone();
        caller.role = Role::Coordinator;
        let scheduler = state.scheduler().unwrap();
        let mut slots = select_slots(&state, NeverRun.slots(), &Pending::from(&draft))
            .unwrap()
            .unwrap();
        let job = admit(&scheduler, draft, &mut slots).unwrap();
        scheduler.cancel(&caller, &id).unwrap();
        drop(scheduler);

        run_leased(&state, &NeverRun, job, slots, true).unwrap();
        let path = state.path(format!("runs/{id}/result.json")).unwrap();
        let result = Document::decode(&fs::read(&path).unwrap()).unwrap();
        assert_eq!(result.status, Status::Infra);
        assert_eq!(result.exit_code, 4);
        assert!(result.binding.is_none());
        let run = result.run_block().unwrap();
        assert_eq!(run.slot, "c01");
        assert!(run.tests.is_empty());
        assert!(result.infra_events.iter().any(|event| event.kind == "cancelled"));
        assert!(result.verify_evidence(path.parent().unwrap()).is_empty());
        let slot = SlotRecord::read(&state, "c01").unwrap();
        assert!(slot.state == SlotState::NeedsReset);
        assert!(slot.lease_job.is_none());
    }
}
