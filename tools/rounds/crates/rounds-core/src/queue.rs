//! Durable queue and slot dispatch. The guest implementation is supplied by the caller.

use crate::job::{Job, JobRecord, Measurement, Scheduler, checkpoint, job_id_kind, read_json};
use crate::recovery::{HookOutcome, RecoveryCtx, RecoveryHook, Resource};
use crate::result::{Bounds, Caller, Document, InfraEvent, Pending, Role, Status};
use crate::state::{State, StateLock, invalid, parse_utc_seconds, utc_now};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use std::collections::BTreeMap;
use std::fs;
use std::io;
use std::path::PathBuf;
use std::sync::mpsc;
use std::thread;
use std::time::{Duration, Instant, SystemTime};

const SLOT_LEASE: &str = "slot-lease";
const SLOTS: [&str; 4] = ["c01", "c02", "c03", "c04"];
const RETRY: Duration = Duration::from_secs(30);

#[derive(Deserialize, Serialize)]
struct Waiting {
    #[serde(flatten)]
    spec: Pending,
    priority: u8,
    submitter: String,
    queued_utc: String,
    #[serde(default)]
    wait: Option<AdmissionWait>,
}

#[derive(Deserialize, Serialize)]
struct AdmissionWait {
    first_utc: String,
    last_utc: String,
    count: u64,
    last_reason: String,
}

impl Waiting {
    fn record_refusal(&mut self, state: &State, reason: &str) -> io::Result<()> {
        let now = utc_now();
        let wait = self.wait.get_or_insert_with(|| AdmissionWait {
            first_utc: now.clone(),
            last_utc: String::new(),
            count: 0,
            last_reason: String::new(),
        });
        wait.last_utc = now;
        wait.count += 1;
        wait.last_reason = reason.into();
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
        .map(|wait| serde_json::to_value(wait).map(wait_event).map_err(io::Error::from))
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
    let mut waiting = Vec::new();
    for path in entries(state, "state/queue")? {
        if path.extension().is_none_or(|ext| ext != "json") {
            continue;
        }
        let entry = (|| {
            let Some(entry) = read_json::<Waiting>(&state.path(&path)?)? else {
                return Ok(None);
            };
            if queue_path(&entry.spec.job_id)?.file_name() != path.file_name()
                || job_id_kind(&entry.spec.job_id) != Some(entry.spec.kind.as_str())
                || entry.priority > 9
                || parse_utc_seconds(&entry.queued_utc).is_none()
            {
                return Err(invalid("invalid queue record"));
            }
            Ok(Some(entry))
        })();
        match entry {
            Ok(Some(entry)) => waiting.push(entry),
            Ok(None) => (),
            Err(err) => eprintln!("warning: skipping queue file {}: {err}", path.display()),
        }
    }
    waiting.sort_by(|a, b| {
        b.priority
            .cmp(&a.priority)
            .then_with(|| a.queued_utc.cmp(&b.queued_utc))
            // Second-precision ties use deterministic job ID order.
            .then_with(|| a.spec.job_id.cmp(&b.spec.job_id))
    });
    Ok(waiting)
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
    pub fn submit(&self, mut spec: Pending, priority: Option<u8>) -> io::Result<()> {
        let priority = priority.unwrap_or(5);
        let id = &spec.job_id;
        let path = queue_path(id)?;
        let state = self.state();
        if job_id_kind(id) != Some(spec.kind.as_str()) || spec.schema != "rounds.result/1" || priority > 9 {
            return Err(invalid("invalid queued envelope or priority"));
        }
        if spec.kind == "run" {
            if !has_custody(state)? {
                return Err(denied("slot custody has not been taken"));
            }
            if !spec.request["slot"].is_null() {
                slot_path(spec.request["slot"].as_str().ok_or_else(|| invalid("invalid slot"))?)?;
            }
        }
        if state.path(&path)?.try_exists()?
            || state
                .ledger()?
                .events()
                .iter()
                .any(|entry| entry.kind == "job" && entry.id == *id)
            || cancelled(state, id)?
        {
            return Err(denied("job ID already used"));
        }
        spec.admission = None;
        let queued = Waiting {
            submitter: spec.caller.agent.clone(),
            spec,
            priority,
            queued_utc: utc_now(),
            wait: None,
        };
        state.json(path, &queued)
    }

    pub fn listing(&self, all: bool) -> io::Result<Listing> {
        let state = self.state();
        let finished = jobs(state, "runs", "result.json")?;
        let mut running = jobs(state, "jobs", "job.json")?;
        running.retain(|job| !finished.iter().any(|result| result["job_id"] == job["spec"]["job_id"]));
        Ok(Listing {
            schema: "rounds.queue/1",
            waiting: waiting(state)?
                .into_iter()
                .map(serde_json::to_value)
                .collect::<Result<_, _>>()?,
            running,
            finished: all.then_some(finished),
        })
    }

    pub fn priority(&self, caller: &Caller, id: &str, priority: u8) -> io::Result<()> {
        if caller.role != Role::Coordinator {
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
        if caller.role != Role::Coordinator && !queued.as_ref().is_some_and(|entry| entry["submitter"] == caller.agent)
        {
            return Err(denied("cancellation requires coordinator or waiting-job submitter"));
        }
        if queued.is_none()
            && (!state.path(format!("jobs/{id}/job.json"))?.try_exists()?
                || state.path(format!("runs/{id}/result.json"))?.try_exists()?)
        {
            return Err(denied("job is neither waiting nor running"));
        }
        if queued.is_none() && !slots_lease_job(state, id)? {
            // v7.4 D5: CLI jobs have no cancellation consumer.
            return Err(denied("running job is not managed by the slot scheduler"));
        }
        if !cancelled(state, id)? {
            state.audit(caller, Some(id), &["queue".into(), "cancel".into(), id.into()], 0)?;
        }
        checkpoint("queue-cancel-audited");
        if queued.is_some() {
            state.remove(path)?;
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

pub trait EdiAdmission: Sync {
    /// Offline preflight only. The authoritative check must run at child start
    /// under Edi's ledger.lock (8.6). Post-admission refusal is open in v7.4 D3.
    fn snapshot(&self, slot: &str) -> io::Result<Option<Value>>;
}

pub trait SlotBackend: Sync {
    fn slots(&self) -> &[&str];
    /// Reset first when requested, then run and collect evidence. Check
    /// Job::cancellation_requested at each step boundary.
    fn run(&self, slot: &str, reset: bool, job: &mut Job<'_>) -> io::Result<(Status, String)>;
}

fn guest_bounds() -> Bounds {
    Bounds { cpus: 0, mem_gib: 0 }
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
            || leased != record.lease_job.is_some()
            || leased != record.leased_utc.is_some()
            || record
                .lease_job
                .as_deref()
                .is_some_and(|id| job_id_kind(id) != Some("run"))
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

fn slots_lease_job(state: &State, job: &str) -> io::Result<bool> {
    for slot in SLOTS {
        match SlotRecord::read(state, slot) {
            Ok(record) if record.lease_job.as_deref() == Some(job) => return Ok(true),
            Ok(_) => (),
            Err(err) if err.kind() == io::ErrorKind::InvalidData => (),
            Err(err) => return Err(err),
        }
    }
    Ok(false)
}

fn read_slot_or_quarantine(state: &State, slot: &str) -> io::Result<(SlotRecord, Option<io::Error>)> {
    match SlotRecord::read(state, slot) {
        Ok(record) => Ok((record, None)),
        Err(err) if matches!(err.kind(), io::ErrorKind::InvalidData | io::ErrorKind::UnexpectedEof) => {
            let mut record = SlotRecord::free(slot);
            record.quarantine(&format!("invalid slot record: {err}"), None);
            record.save(state)?;
            Ok((record, Some(err)))
        }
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
        let (mut slot, error) = read_slot_or_quarantine(ctx.state, &res.slot)?;
        if let Some(error) = error {
            eprintln!("internal: recovery of {}: {error}", res.slot);
        }
        let id = job.spec.job_id.as_str();
        if slot.lease_job.as_deref() == Some(id) || (slot.lease_job.is_none() && slot.state != SlotState::Quarantined) {
            if let Some(reason) = &ctx.quarantine {
                slot.quarantine(reason, Some(id));
            } else {
                slot.set(SlotState::NeedsReset, None);
            }
            slot.save(ctx.state)?;
        }
        Ok(HookOutcome::default())
    }
}

struct Lease {
    record: SlotRecord,
    reset: bool,
    _lock: StateLock,
}

impl Lease {
    fn try_take(state: &State, slot: &str) -> io::Result<Option<Self>> {
        let lock = match state.lock(&format!("slot-{slot}"), Duration::ZERO) {
            Ok(lock) => lock,
            Err(error) if error.kind() == io::ErrorKind::TimedOut => return Ok(None),
            Err(error) => return Err(error),
        };
        let record = SlotRecord::read(state, slot)?;
        let reset = match record.state {
            SlotState::Free => false,
            SlotState::NeedsReset => true,
            _ => return Ok(None),
        };
        Ok(Some(Self {
            record,
            reset,
            _lock: lock,
        }))
    }
}

// A crash can land after the runtime publishes the result but before the
// worker updates the slot. The result is immutable, so only repair the slot.
pub(crate) fn recover_released_slots(state: &State, errors: &mut BTreeMap<String, io::Error>) -> io::Result<()> {
    for slot in SLOTS {
        if !state.path(slot_path(slot)?)?.try_exists()? {
            continue;
        }
        let _lock = match state.lock(&format!("slot-{slot}"), Duration::ZERO) {
            Ok(lock) => lock,
            Err(error) if error.kind() == io::ErrorKind::TimedOut => continue,
            Err(error) => return Err(error),
        };
        let (mut record, error) = read_slot_or_quarantine(state, slot)?;
        if let Some(error) = error {
            errors.insert(slot.into(), error);
        }
        let Some(id) = record.lease_job.clone() else {
            continue;
        };
        let Some(result) = read_json::<Document>(&state.path(format!("runs/{id}/result.json"))?)? else {
            continue;
        };
        if result.status == Status::Quarantined {
            record.quarantine(&result.summary, Some(&id));
        } else {
            record.set(SlotState::NeedsReset, None);
        }
        record.save(state)?;
    }
    Ok(())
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

/// Poll the control plane while workers run. Completion wakes dispatch
/// immediately, independently of the admission retry timer.
pub fn schedule(
    state: &State,
    backend: &impl SlotBackend,
    edi: &impl EdiAdmission,
    mut poll: impl FnMut() -> io::Result<bool>,
) -> io::Result<()> {
    schedule_with_sample(
        state,
        backend,
        edi,
        Measurement::sample_cpu,
        |sample| {
            (!sample.is_stale())
                .then(|| Measurement::read(state.tmp(), &sample))
                .transpose()
        },
        &mut poll,
    )
}

#[cfg(test)]
pub(crate) fn schedule_with(
    state: &State,
    backend: &impl SlotBackend,
    edi: &impl EdiAdmission,
    measure: impl Fn() -> io::Result<Measurement>,
    poll: &mut impl FnMut() -> io::Result<bool>,
) -> io::Result<()> {
    schedule_with_sample(state, backend, edi, || Ok(()), |()| measure().map(Some), poll)
}

pub(crate) fn schedule_with_sample<T>(
    state: &State,
    backend: &impl SlotBackend,
    edi: &impl EdiAdmission,
    sample: impl Fn() -> io::Result<T>,
    measure: impl Fn(T) -> io::Result<Option<Measurement>>,
    poll: &mut impl FnMut() -> io::Result<bool>,
) -> io::Result<()> {
    thread::scope(|scope| {
        let (send, receive) = mpsc::channel();
        let mut retry_at = Instant::now();
        let mut workers = Vec::new();
        let queue_path = state.path("state/queue")?;
        let mut queue_modified = None;
        let mut stale_samples = 0;
        while poll()? {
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
                let custody = !backend.slots().is_empty() && has_custody(state)?;
                // Sample CPU and preflight Edi before taking scheduler.
                let mut snapshots = BTreeMap::new();
                if custody {
                    for &slot in backend.slots() {
                        snapshots.insert(slot, edi.snapshot(slot)?);
                    }
                }
                let sample = if custody && queue_modified.or(modified).is_some() {
                    Some(sample()?)
                } else {
                    None
                };
                let scheduler = state.scheduler()?;
                for (id, err) in &scheduler.recovery_errors {
                    eprintln!("internal: recovery of {id}: {err}");
                }
                if custody && has_custody(state)? {
                    let host: Option<Value> = read_json(&state.path("state/host.json")?)?;
                    let stopped = host.is_some_and(|host| host["admission"] == "stopped");
                    let mut pending = waiting(state)?
                        .into_iter()
                        .filter(|entry| entry.spec.kind == "run")
                        .peekable();
                    let measured = if !stopped && pending.peek().is_some() {
                        sample.map(&measure).transpose()?.flatten()
                    } else {
                        None
                    };
                    if !stopped && pending.peek().is_some() && measured.is_none() {
                        stale_samples += 1;
                        if stale_samples < 3 {
                            drop(scheduler);
                            retry_at = Instant::now();
                            continue;
                        }
                    }
                    stale_samples = 0;
                    for mut entry in pending {
                        let Some(measured) = &measured else {
                            entry.record_refusal(state, if stopped { "host-stopped" } else { "cpu" })?;
                            if !stopped {
                                break;
                            }
                            continue;
                        };
                        let elapsed = wait_time(&entry.queued_utc, SystemTime::now())?;
                        let (reason, mut admission) = measured.evaluate_with_reason(
                            guest_bounds(),
                            &crate::admission::Recent::read(state)?.bounds(),
                            elapsed,
                        );
                        if let Some(reason) = reason {
                            entry.record_refusal(state, reason)?;
                            // All run jobs have the same planned host bounds (8.6).
                            // A global refusal ends this pass (v7.4 D6).
                            break;
                        }
                        let pin = entry.spec.request["slot"].as_str();
                        let mut reason = "no-slot";
                        let mut started = false;
                        for &slot in backend
                            .slots()
                            .iter()
                            .filter(|&&slot| pin.is_none_or(|pin| pin == slot))
                        {
                            let Some(mut lease) = Lease::try_take(state, slot)? else {
                                continue;
                            };
                            let Some(Some(snapshot)) = snapshots.get(slot) else {
                                reason = "edi";
                                continue;
                            };
                            admission.edi = Some(snapshot.clone());
                            let mut result = entry.spec.clone().result(admission);
                            if let Some(wait) = &entry.wait {
                                result.infra_events.push(wait_event(serde_json::to_value(wait)?));
                            }
                            let id = result.job_id.clone();
                            let mut job = scheduler.create_admitted(result)?;
                            // v7.4 D2: the offline backend has no artifact step.
                            // Live execution must resolve 4.9/8.2 vs 8.6 before wiring it here.
                            job.record_resource(Resource {
                                kind: SLOT_LEASE.into(),
                                slot: slot.into(),
                                since_utc: utc_now(),
                            })?;
                            checkpoint("queue-resource-recorded");
                            lease.record.set(SlotState::Leased, Some(&id));
                            lease.record.save(state)?;
                            checkpoint("queue-leased");
                            let send = send.clone();
                            workers.push(scope.spawn(move || {
                                let outcome = run_slot(state, backend, slot, job, lease).map(|_| ());
                                let _ = send.send(outcome);
                            }));
                            started = true;
                            break;
                        }
                        if !started {
                            entry.record_refusal(state, reason)?;
                        }
                    }
                }
                queue_modified = fs::metadata(&queue_path).and_then(|metadata| metadata.modified()).ok();
                retry_at = Instant::now() + RETRY;
            }
            thread::sleep(Duration::from_millis(50));
        }
        for worker in workers {
            worker.join().map_err(|_| io::Error::other("slot worker panicked"))?;
        }
        for outcome in receive.try_iter() {
            outcome?;
        }
        Ok(())
    })
}

fn wait_event(detail: Value) -> InfraEvent {
    InfraEvent {
        kind: "admission-wait".into(),
        at_utc: utc_now(),
        step: "admission".into(),
        detail,
        evidence: None,
    }
}

fn run_slot(
    state: &State,
    backend: &impl SlotBackend,
    slot: &str,
    mut job: Job<'_>,
    mut lease: Lease,
) -> io::Result<Document> {
    let id = job.result_mut().job_id.clone();
    let ran = if job.cancellation_requested()? || cancelled(state, &id)? {
        Ok((Status::Infra, "cancelled".into()))
    } else {
        backend.run(slot, lease.reset, &mut job)
    };
    let (mut status, mut summary) = ran.unwrap_or_else(|error| (Status::Infra, error.to_string()));
    let marker = job.check_cancel("slot-lease")?;
    // PT-22-4 writes the marker. Until it lands, keep consuming the queue's audit signal.
    let audit = !marker && cancelled(state, &id)?;
    if (marker || audit) && status != Status::Quarantined {
        status = Status::Infra;
        summary = "cancelled".into();
    }
    if audit
        && !job
            .result_mut()
            .infra_events
            .iter()
            .any(|event| event.kind == "cancelled")
    {
        job.result_mut().infra_events.push(InfraEvent {
            kind: "cancelled".into(),
            at_utc: utc_now(),
            step: "slot-lease".into(),
            detail: "cancelled".into(),
            evidence: None,
        });
    }
    job.release_resource(SLOT_LEASE, slot)?;
    let mut slot_lock = Some(lease._lock);
    job.finish_with_release(status, &summary, |result| {
        if let Some(result) = result {
            checkpoint("queue-before-slot-release");
            match result.status {
                Status::Quarantined => lease.record.quarantine(&result.summary, Some(&result.job_id)),
                Status::Pass | Status::Fail => lease.record.set(SlotState::Free, None),
                _ => lease.record.set(SlotState::NeedsReset, None),
            }
        } else if status == Status::Quarantined {
            lease.record.quarantine(&summary, Some(&id));
        } else {
            lease.record.set(SlotState::NeedsReset, None);
        }
        if result.is_none() {
            checkpoint("queue-error-before-slot-write");
        }
        let saved = lease.record.save(state);
        if saved.is_ok() || result.is_none() {
            drop(slot_lock.take());
        }
        if result.is_none() && saved.is_ok() {
            checkpoint("queue-error-slot-unlocked");
        }
        saved
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicU32, Ordering};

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
        let mut lease = Lease::try_take(&state, "c01").unwrap().unwrap();
        let mut job = scheduler.create_admitted(draft).unwrap();
        job.record_resource(Resource {
            kind: SLOT_LEASE.into(),
            slot: "c01".into(),
            since_utc: utc_now(),
        })
        .unwrap();
        lease.record.set(SlotState::Leased, Some(&id));
        lease.record.save(&state).unwrap();
        scheduler.cancel(&caller, &id).unwrap();
        drop(scheduler);

        run_slot(&state, &NeverRun, "c01", job, lease).unwrap();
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
