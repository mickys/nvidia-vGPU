//! Local job lifecycle, admission and crash recovery.

use crate::recovery::{RecoveryCtx, Registry, Resource};
use crate::result::{Admission, Bounds, Document, InfraEvent, Pending, Status, StepTiming};
use crate::state::{Event, Op, State, append, invalid, read_lines, utc_now};
use crate::sys_unix::{kill_group, statvfs};
use serde::{Deserialize, Serialize};
use std::fs::{self, File};
use std::io::{self, Read, Write};
use std::os::unix::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, ExitStatus, Stdio};
use std::time::{Duration, Instant};

const GIB: u64 = 1 << 30;
const LOCK_WAIT: Duration = Duration::from_secs(30);
const POLL: Duration = Duration::from_millis(100);
const DISK_POLL: Duration = Duration::from_secs(10);

pub struct Scheduler<'a> {
    state: &'a State,
    _lock: File,
    pub recovery_errors: std::collections::BTreeMap<String, io::Error>,
}

impl State {
    pub fn scheduler(&self) -> io::Result<Scheduler<'_>> {
        self.scheduler_with(&self.recovery)
    }

    pub fn scheduler_with(&self, registry: &Registry) -> io::Result<Scheduler<'_>> {
        let lock = self.lock("scheduler", LOCK_WAIT)?;
        let mut scheduler = Scheduler {
            state: self,
            _lock: lock,
            recovery_errors: Default::default(),
        };
        scheduler.recover(registry)?;
        Ok(scheduler)
    }
}

#[derive(Clone, Debug)]
pub struct Measurement {
    pub cpu_percent: f64,
    pub cpus: u32,
    pub total_memory: u64,
    pub available_memory: u64,
    pub free_bytes: u64,
}

impl Measurement {
    pub(crate) fn sample(root: &Path) -> io::Result<Self> {
        fn cpu() -> io::Result<(u64, u64, u32)> {
            let stat = fs::read_to_string("/proc/stat")?;
            let mut lines = stat.lines();
            let values = lines
                .next()
                .unwrap_or_default()
                .split_whitespace()
                .skip(1)
                .take(8)
                .map(str::parse::<u64>)
                .collect::<Result<Vec<_>, _>>()
                .map_err(io::Error::other)?;
            if values.len() < 5 {
                return Err(invalid("missing CPU statistics"));
            }
            let cpus = lines
                .filter(|line| {
                    line.strip_prefix("cpu")
                        .is_some_and(|s| s.starts_with(|c: char| c.is_ascii_digit()))
                })
                .count() as u32;
            Ok((values.iter().sum(), values[3] + values[4], cpus))
        }

        fn memory(meminfo: &str, key: &str) -> io::Result<u64> {
            meminfo
                .lines()
                .find_map(|line| line.strip_prefix(key))
                .and_then(|value| value.split_whitespace().next())
                .and_then(|kb| kb.parse::<u64>().ok())
                .and_then(|kb| kb.checked_mul(1024))
                .ok_or_else(|| invalid(format!("missing memory statistic {key}")))
        }

        let (start, idle_start, _) = cpu()?;
        std::thread::sleep(Duration::from_secs(1));
        let (end, idle_end, cpus) = cpu()?;
        let elapsed = end.saturating_sub(start);
        if elapsed == 0 || cpus == 0 {
            return Err(invalid("CPU statistics did not advance"));
        }
        let busy = elapsed.saturating_sub(idle_end.saturating_sub(idle_start));
        let meminfo = fs::read_to_string("/proc/meminfo")?;
        Ok(Self {
            cpu_percent: 100.0 * busy as f64 / elapsed as f64,
            cpus,
            total_memory: memory(&meminfo, "MemTotal:")?,
            available_memory: memory(&meminfo, "MemAvailable:")?,
            free_bytes: statvfs(root)?.0,
        })
    }

    pub fn evaluate(&self, planned: Bounds, recent: &[(String, Bounds)], waited_ms: u64) -> (bool, Admission) {
        let total_cpus = f64::from(planned.cpus) + recent.iter().map(|(_, b)| f64::from(b.cpus)).sum::<f64>();
        let total_mem = f64::from(planned.mem_gib) + recent.iter().map(|(_, b)| f64::from(b.mem_gib)).sum::<f64>();
        let total_memory_gib = self.total_memory as f64 / GIB as f64;
        let mem_percent = 100.0 * (1.0 - self.available_memory as f64 / self.total_memory as f64);
        let allowed = self.free_bytes >= 100 * GIB
            && self.cpu_percent + 100.0 * total_cpus / f64::from(self.cpus) <= 85.0
            && mem_percent + 100.0 * total_mem / total_memory_gib <= 85.0;
        (
            allowed,
            Admission {
                checked_utc: utc_now(),
                cpu_percent: self.cpu_percent,
                mem_percent,
                mem_available_gib: self.available_memory as f64 / GIB as f64,
                free_gib: self.free_bytes as f64 / GIB as f64,
                job_dir_gib_max: 10.0,
                waited_ms,
                planned,
                recent_admitted: recent.iter().map(|(id, _)| id.clone()).collect(),
                edi: None,
            },
        )
    }
}

#[derive(Deserialize, Serialize)]
pub struct JobRecord {
    pub spec: Pending,
    pub state: String,
    pub resources: Vec<Resource>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    recovery_events: Vec<InfraEvent>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    completed: Option<Document>,
}

#[derive(Clone, Copy)]
enum JobKind {
    Build,
    Gate,
    Run,
    Merge,
    Base,
    Child,
    SelfInstall,
    #[cfg(test)]
    Test,
}

impl JobKind {
    fn parse(name: &str) -> Option<Self> {
        Some(match name {
            "build" => Self::Build,
            "gate" => Self::Gate,
            "run" => Self::Run,
            "merge" => Self::Merge,
            "base" => Self::Base,
            "child" => Self::Child,
            "self" => Self::SelfInstall,
            #[cfg(test)]
            "test" => Self::Test,
            _ => return None,
        })
    }
}

fn job_id_kind(id: &str) -> Option<&str> {
    let (kind, tail) = id.split_once('-')?;
    JobKind::parse(kind)?;
    let (stamp, suffix) = tail.split_once('-')?;
    let valid_stamp = stamp.len() == 16
        && stamp.bytes().enumerate().all(|(i, b)| match i {
            8 => b == b'T',
            15 => b == b'Z',
            _ => b.is_ascii_digit(),
        });
    let valid_suffix = suffix.len() == 8 && suffix.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b));
    (valid_stamp && valid_suffix).then_some(kind)
}

struct JobPaths {
    job: PathBuf,
    run: PathBuf,
    scratch: PathBuf,
    log: PathBuf,
}

impl JobPaths {
    fn new(state: &State, id: &str) -> io::Result<Self> {
        if job_id_kind(id).is_none() {
            return Err(invalid("invalid job ID"));
        }
        let job = state.path(format!("jobs/{id}"))?;
        let run = state.path(format!("runs/{id}"))?;
        Ok(Self {
            scratch: job.join("scratch"),
            log: run.join("logs"),
            job,
            run,
        })
    }
}

#[derive(Clone, Debug, Deserialize, Serialize)]
struct Process {
    pgid: i32,
    pid: i32,
    starttime: u64,
}

#[derive(Debug, Deserialize, Serialize)]
struct Step {
    step: String,
    op: StepOp,
    ts: String,
    #[serde(flatten, skip_serializing_if = "Option::is_none")]
    process: Option<Process>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    marker: Option<String>,
}

#[derive(Debug, Deserialize, PartialEq, Serialize)]
#[serde(rename_all = "lowercase")]
enum StepOp {
    Spawning,
    Start,
    End,
}

pub struct Job<'a> {
    state: &'a State,
    paths: JobPaths,
    record: JobRecord,
    result: Document,
    started: Instant,
    _lock: File,
}

impl<'a> Scheduler<'a> {
    pub fn enqueue(&self, pending: &Pending) -> io::Result<()> {
        if job_id_kind(&pending.job_id) != Some(pending.kind.as_str()) {
            return Err(invalid("invalid queued job ID or kind"));
        }
        let paths = JobPaths::new(self.state, &pending.job_id)?;
        if paths.job.try_exists()? || paths.run.try_exists()? {
            return Err(invalid("job ID already used"));
        }
        #[derive(Serialize)]
        struct Queued<'a> {
            #[serde(flatten)]
            spec: &'a Pending,
            queued_utc: String,
        }
        let queued = Queued {
            spec: pending,
            queued_utc: utc_now(),
        };
        self.state.json(format!("state/queue/{}.json", pending.job_id), &queued)
    }

    pub fn measure(
        &self,
        planned: Bounds,
        recent: &[(String, Bounds)],
        waited_ms: u64,
    ) -> io::Result<(bool, Admission)> {
        Ok(Measurement::sample(self.state.tmp())?.evaluate(planned, recent, waited_ms))
    }

    pub fn create(
        &self,
        mut spec: Document,
        planned: Bounds,
        recent: &[(String, Bounds)],
        waited_ms: u64,
    ) -> io::Result<Option<Job<'a>>> {
        let (allowed, admission) = self.measure(planned, recent, waited_ms)?;
        if !allowed {
            return Ok(None);
        }
        spec.admission = admission;
        self.create_admitted(spec).map(Some)
    }

    fn create_admitted(&self, spec: Document) -> io::Result<Job<'a>> {
        let id = &spec.job_id;
        let paths = JobPaths::new(self.state, id)?;
        if job_id_kind(id) != Some(spec.kind.as_str()) {
            return Err(invalid("job ID and result kind mismatch"));
        }
        let mut ledger = self.state.ledger()?;
        if ledger.events().iter().any(|e| e.kind == "job" && e.id == *id)
            || paths.job.try_exists()?
            || paths.run.try_exists()?
        {
            return Err(invalid("job ID already used"));
        }
        let mut event = Event::path("job", id, &paths.job);
        event.spec = Some(serde_json::to_value(Pending::from(&spec))?);
        ledger.record(&mut event, Op::Intent)?;
        drop(ledger);
        checkpoint("intent");
        fs::create_dir_all(self.state.path("jobs")?)?;
        fs::create_dir(&paths.job)?;
        checkpoint("mkdir");
        let lock = self.state.lock_path(&paths.job.join("job.lock"), Duration::ZERO)?;
        checkpoint("locked");
        // Even a zero-step job has a complete journal to archive.
        self.state.write(paths.job.join("steps.jsonl"), b"")?;
        let record = JobRecord {
            spec: Pending::from(&spec),
            state: "admitted".into(),
            resources: Vec::new(),
            recovery_events: Vec::new(),
            completed: None,
        };
        self.state.json(paths.job.join("job.json"), &record)?;
        checkpoint("admitted");
        event.bytes = Some(directory_size(&paths.job)?);
        self.state.ledger()?.record(&mut event, Op::Created)?;
        checkpoint("created");
        self.state.remove(format!("state/queue/{}.json", record.spec.job_id))?;
        Ok(Job {
            state: self.state,
            paths,
            record,
            result: spec,
            started: Instant::now(),
            _lock: lock,
        })
    }

    fn recover(&mut self, registry: &Registry) -> io::Result<()> {
        let (toolchains, other): (Vec<_>, Vec<_>) = self
            .state
            .ledger()?
            .latest()
            .into_iter()
            .partition(|((kind, _), _)| matches!(kind.as_str(), "toolchain-partial" | "toolchain"));
        self.recover_entries(other, registry)?;
        // Keep partially published imports and their publication intents together.
        let pending: Vec<_> = toolchains
            .into_iter()
            .filter(|((kind, _), event)| {
                matches!(event.op, Op::Intent | Op::Removing)
                    || (kind == "toolchain-partial" && event.op == Op::Created)
            })
            .collect();
        if !pending.is_empty()
            && let Some(_toolchain) = self.state.try_toolchain_lock()?
        {
            self.recover_entries(pending, registry)?;
        }
        for directory in ["state", "state/queue"] {
            clean_temps(self.state, &self.state.path(directory)?)?;
        }
        let queue = self.state.path("state/queue")?;
        if queue.is_dir() {
            for entry in fs::read_dir(queue)? {
                let path = entry?.path();
                let Some(id) = path.file_stem().and_then(|s| s.to_str()) else {
                    continue;
                };
                if path.extension().is_some_and(|s| s == "json") && job_id_kind(id).is_some() {
                    let paths = JobPaths::new(self.state, id)?;
                    if paths.job.try_exists()? || paths.run.join("result.json").try_exists()? {
                        self.state.remove(path)?;
                    }
                }
            }
        }
        Ok(())
    }

    fn recover_entries(&mut self, events: Vec<((String, String), Event)>, registry: &Registry) -> io::Result<()> {
        for ((kind, id), mut event) in events {
            // Recovering a job can finish its run entry from this snapshot.
            if self
                .state
                .ledger()?
                .events()
                .iter()
                .rev()
                .find(|current| current.kind == kind && current.id == id)
                .is_some_and(|current| current.seq != event.seq)
            {
                continue;
            }
            if event.kind == "job" {
                if let Err(error) = self.recover_job(&mut event, registry) {
                    self.recovery_errors.insert(id, error);
                }
            } else if let Some(path) = event.path.clone() {
                let lock_path = if event.kind == "work"
                    && event.op != Op::Created
                    && path.parent() == Some(self.state.path("work")?.as_path())
                {
                    Some(crate::work::reservation_path(self.state, &event.id)?)
                } else {
                    None
                };
                let _reservation = if let Some(lock_path) = &lock_path {
                    let lock = match self.state.lock_existing_path(lock_path) {
                        Ok(lock) => Some(lock),
                        Err(error) if error.kind() == io::ErrorKind::TimedOut => continue,
                        Err(error) if error.kind() == io::ErrorKind::NotFound => None,
                        Err(error) => return Err(error),
                    };
                    if !self
                        .state
                        .ledger()?
                        .current(&event)
                        .is_some_and(|current| current.seq == event.seq)
                    {
                        continue;
                    }
                    lock
                } else {
                    None
                };
                // Initialization can only begin while a work start holds its
                // reservation. Let that owner publish the mirror without
                // taking mirror in rule (a).
                if event.kind == "mirror"
                    && event.op == Op::Intent
                    && (self.work_start_is_live()?
                        || !self
                            .state
                            .ledger()?
                            .current(&event)
                            .is_some_and(|current| current.seq == event.seq))
                {
                    continue;
                }
                let path = self.state.path(path)?;
                let exists = path.try_exists()?;
                match event.op {
                    Op::Removing => {
                        self.remove_partial(&event.kind, &path)?;
                        event.bytes.get_or_insert(0);
                        self.state.ledger()?.record_removed(&mut event)?;
                    }
                    Op::Intent => {
                        if matches!(event.kind.as_str(), "artifact-partial" | "toolchain-partial") {
                            self.remove_partial(&event.kind, &path)?;
                        } else if exists {
                            event.keep = Some(true);
                        }
                        self.state.ledger()?.record(&mut event, Op::Failed)?;
                    }
                    _ => {}
                }
                if let Some(lock_path) = lock_path
                    && matches!(event.op, Op::Failed | Op::Removed)
                {
                    self.state.remove(lock_path)?;
                }
                if matches!(event.kind.as_str(), "artifact-partial" | "toolchain-partial")
                    && event.op == Op::Created
                    && exists
                {
                    let id = path
                        .file_name()
                        .and_then(|s| s.to_str())
                        .and_then(|s| s.rsplit_once(".partial."))
                        .map(|(_, id)| id)
                        .ok_or_else(|| invalid("invalid artifact partial path"))?;
                    let job = JobPaths::new(self.state, id)?;
                    if !self.recovery_errors.contains_key(id) && !self.job_is_live(&job)? {
                        let bytes = directory_size(&path)?;
                        self.state.ledger()?.record(&mut event, Op::Removing)?;
                        self.state.remove(&path)?;
                        event.bytes = Some(bytes);
                        self.state.ledger()?.record_removed(&mut event)?;
                    }
                }
                if path.is_dir() && event.kind != "work" {
                    clean_temps(self.state, &path)?;
                }
            } else if let Some(reference) = event.git_ref.as_deref()
                && matches!(event.op, Op::Intent | Op::Removing)
            {
                let _mirror = self.state.lock("mirror", Duration::from_secs(300))?;
                let exists = crate::work::recover_ref(self.state, reference, event.op == Op::Removing)?;
                if event.op == Op::Removing {
                    event.bytes = Some(0);
                    self.state.ledger()?.record_removed(&mut event)?;
                } else {
                    event.keep = exists.then_some(true);
                    self.state.ledger()?.record(&mut event, Op::Failed)?;
                }
            }
        }
        Ok(())
    }

    fn remove_partial(&self, _kind: &str, path: &Path) -> io::Result<()> {
        #[cfg(target_os = "linux")]
        if _kind == "toolchain-partial" {
            return crate::toolchain::remove_import_partial(self.state, path);
        }
        self.state.remove(path)
    }

    fn work_start_is_live(&self) -> io::Result<bool> {
        let work = self.state.path("work")?;
        let entries = self.state.ledger()?.latest();
        for event in entries.values() {
            if event.kind != "work"
                || event.op != Op::Intent
                || event.path.as_deref().and_then(Path::parent) != Some(work.as_path())
            {
                continue;
            }
            let lock_path = crate::work::reservation_path(self.state, &event.id)?;
            match self.state.lock_existing_path(&lock_path) {
                Ok(lock) => lock.unlock()?,
                Err(error) if error.kind() == io::ErrorKind::NotFound => {}
                Err(error) if error.kind() == io::ErrorKind::TimedOut => return Ok(true),
                Err(error) => return Err(error),
            }
        }
        Ok(false)
    }

    fn job_is_live(&self, paths: &JobPaths) -> io::Result<bool> {
        match self.state.lock_existing_path(&paths.job.join("job.lock")) {
            Ok(_) => Ok(false),
            Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(false),
            Err(error) if error.kind() == io::ErrorKind::TimedOut => Ok(true),
            Err(error) => Err(error),
        }
    }

    fn recover_job(&self, event: &mut Event, registry: &Registry) -> io::Result<()> {
        if matches!(event.op, Op::Removed | Op::Failed) {
            return Ok(());
        }
        let paths = JobPaths::new(self.state, &event.id)?;
        if event.path.as_deref() != Some(&paths.job) {
            return Err(invalid("job ledger path mismatch"));
        }
        let _lock = match self.state.lock_existing_path(&paths.job.join("job.lock")) {
            Ok(lock) => Some(lock),
            Err(error) if error.kind() == io::ErrorKind::TimedOut => return Ok(()),
            // Admission and ledger reconciliation run under the scheduler.
            // An intent can precede lock creation. A removing entry can outlive
            // the lock and still needs rule (a) to complete its removal.
            Err(error) if error.kind() == io::ErrorKind::NotFound => match event.op {
                Op::Intent | Op::Removing => None,
                _ => return Ok(()),
            },
            Err(error) => return Err(error),
        };
        // Finish can remove the directory while recovery is opening its lock.
        // Recheck the ledger after taking custody, including when the lock was unlinked.
        if self
            .state
            .ledger()?
            .events()
            .iter()
            .rev()
            .find(|current| current.kind == "job" && current.id == event.id)
            .is_some_and(|current| current.seq != event.seq)
        {
            return Ok(());
        }
        let published = paths.run.join("result.json");
        if let Some(result) = read_json::<Document>(&published)? {
            if result.job_id != event.id {
                return Err(io::Error::other("published job ID mismatch"));
            }
            result.encode()?;
            if paths.scratch.try_exists()? {
                // The published run is immutable. Journal any Wine retry in
                // the job directory, even when the archived journal exists.
                let journal = paths.job.join("steps.jsonl");
                stop_active_steps(&read_lines(&journal)?, &mut Vec::new(), |_| Ok(()))?;
                cleanup_scratch(self.state, &paths, &result, &journal)?;
            }
            record_published_run(self.state, &paths, &result)?;
            if event.op == Op::Intent {
                return remove_before_start(self.state, event, &paths);
            }
            return remove_job(self.state, event, &paths);
        }
        let job_file = paths.job.join("job.json");
        let archived_file = paths.log.join("job.json");
        let record_path = if archived_file.try_exists()? {
            &archived_file
        } else {
            &job_file
        };
        let record = read_json::<JobRecord>(record_path)?;
        if let Some(mut record) =
            record.filter(|record| event.op != Op::Intent || record_path != &job_file || record.state != "admitted")
        {
            if record_path == &archived_file {
                completed_result(&record)?;
            }
            let mut result = record.completed.clone().unwrap_or_else(|| record.spec.clone().result());
            let steps = steps_for(&paths)?;
            stop_job_steps(self.state, record_path, &mut record, &steps)?;
            result.infra_events.append(&mut record.recovery_events);
            let hooks = registry.ordered(&record.resources)?;
            if !record.state.starts_with("done:") || !hooks.is_empty() {
                let last = steps.last().map_or("before-start", |step| step.step.as_str());
                event_for(&mut result, "tool-recovered", last, last);
                let mut ctx = RecoveryCtx {
                    state: self.state,
                    quarantine: None,
                };
                for (resource, hook) in hooks {
                    let outcome = hook.recover(&record, resource, &mut ctx)?;
                    result.infra_events.extend(outcome.infra_events);
                    result.evidence.extend(outcome.evidence);
                    if let Some(reason) = outcome.quarantine {
                        ctx.quarantine = Some(reason);
                    }
                }
                let status = if ctx.quarantine.is_some() {
                    Status::Quarantined
                } else {
                    Status::Infra
                };
                set_completion(&mut record, &mut result, status, "Recovered interrupted job");
                record.resources.clear();
            }
            record.completed = Some(result.clone());
            self.state.json(record_path, &record)?;
            checkpoint("recovery-done");
            clean_temps(self.state, &paths.job)?;
            clean_temps(self.state, &paths.log)?;
            if event.op == Op::Intent {
                event.bytes = Some(directory_size(&paths.job)?);
                self.state.ledger()?.record(event, Op::Created)?;
            }
            finish(self.state, event, &paths, &result)?;
        } else if event.op == Op::Intent {
            let spec = {
                let ledger = self.state.ledger()?;
                ledger
                    .events()
                    .iter()
                    .rev()
                    .find(|e| e.kind == "job" && e.id == event.id && e.op == Op::Intent)
                    .and_then(|e| e.spec.clone())
                    .ok_or_else(|| io::Error::other("job intent has no spec"))?
            };
            // A missing record cannot authorize removing evidence of a running step.
            if !steps_for(&paths)?.is_empty() || paths.scratch.try_exists()? {
                return Err(io::Error::other("job record missing after a step was recorded"));
            }
            let pending: Pending = serde_json::from_value(spec)?;
            let mut result = pending.result();
            // An intent with no directory has no admitted job and normally needs only a failed line.
            // If recovery already wrote a result, replaying this branch leaves that result intact.
            if paths.job.try_exists()? {
                result.summary = "Recovered job before start".into();
                result.finished_utc = utc_now();
                event_for(&mut result, "tool-recovered", "", "before-start");
                write_result(self.state, &paths, &result)?;
            }
            remove_before_start(self.state, event, &paths)?;
        } else {
            return Err(io::Error::other(
                "admitted job has no readable live or archived job record",
            ));
        }
        Ok(())
    }
}

fn clean_temps(state: &State, path: &Path) -> io::Result<()> {
    if !path.is_dir() {
        return Ok(());
    }
    for entry in fs::read_dir(path)? {
        let entry = entry?;
        let name = entry.file_name();
        let Some((prefix, hex)) = name.to_str().and_then(|s| s.rsplit_once('.')) else {
            continue;
        };
        let Some((base, pid)) = prefix.rsplit_once(".tmp.") else {
            continue;
        };
        if !base.is_empty()
            && hex.len() == 8
            && hex.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
            && !pid.is_empty()
            && pid.bytes().all(|b| b.is_ascii_digit())
            && !Path::new("/proc").join(pid).try_exists()?
            && entry.file_type()?.is_file()
        {
            state.remove(entry.path())?;
        }
    }
    Ok(())
}

impl Job<'_> {
    pub fn scratch(&self) -> &Path {
        &self.paths.scratch
    }

    pub fn result_mut(&mut self) -> &mut Document {
        &mut self.result
    }

    /// Record the intent before acquiring a resource.
    pub fn record_resource(&mut self, resource: Resource) -> io::Result<()> {
        self.record.resources.push(resource);
        self.state.json(self.paths.job.join("job.json"), &self.record)
    }

    /// Clear the resource only after release succeeds.
    pub fn release_resource(&mut self, kind: &str, slot: &str) -> io::Result<()> {
        self.record.resources.retain(|res| res.kind != kind || res.slot != slot);
        self.state.json(self.paths.job.join("job.json"), &self.record)
    }

    /// Run one local step via the gate in the rounds executable. The gate cannot start
    /// the actual command until the step's process identity is durable.
    pub fn run_step(&mut self, step: &LocalStep, gate: &Path) -> io::Result<StepOutcome> {
        let name = &step.name;
        let started_utc = utc_now();
        let started = Instant::now();
        self.record.state = format!("running:{name}");
        self.state.json(self.paths.job.join("job.json"), &self.record)?;
        checkpoint("running");
        let scratch = self.state.path(&self.paths.scratch)?;
        if !step.program.is_absolute() || !gate.is_absolute() {
            return Err(invalid("step program and gate must be absolute"));
        }
        let home = self.state.path(scratch.join("home"))?;
        let temp = self.state.path(scratch.join("tmp"))?;
        let wine = self.state.path(scratch.join("wine"))?;
        let cargo = self.state.path(scratch.join("cargo-home"))?;
        let target = self.state.path(scratch.join("target"))?;
        for output in [&home, &temp, &wine, &cargo, &target] {
            eprintln!("{}", output.display());
        }
        for directory in [&home, &temp, &cargo, &target] {
            fs::create_dir_all(directory)?;
        }
        let journal = self.state.path(self.paths.job.join("steps.jsonl"))?;
        let steps = read_lines::<Step>(&journal)?;
        if steps.last().is_some_and(|step| step.op != StepOp::End) {
            return Err(io::Error::other("previous step has no durable end"));
        }
        let index = steps.iter().filter(|s| s.op == StepOp::Spawning).count();
        let marker = format!("{}:{index}", self.record.spec.job_id);
        append(
            &journal,
            &Step {
                step: name.clone(),
                op: StepOp::Spawning,
                ts: utc_now(),
                process: None,
                marker: Some(marker.clone()),
            },
        )?;
        let mut command = Command::new(gate);
        command
            .env_clear()
            .envs(step.env.iter().map(|(key, value)| (key, value)));
        #[cfg(not(test))]
        command.arg(STEP_GATE).arg(&step.program).args(&step.args);
        #[cfg(test)]
        if gate == std::env::current_exe()? {
            command.args(["--exact", "job::tests::step_child", "--nocapture"]);
        } else {
            command.arg(STEP_GATE).arg(&step.program).args(&step.args);
        }
        let mut child = command
            .env("ROUNDS_STEP", &marker)
            .env("HOME", home)
            .env("TMPDIR", &temp)
            .env("TMP", &temp)
            .env("TEMP", &temp)
            .env("WINEPREFIX", wine)
            .env("CARGO_HOME", cargo)
            .env("CARGO_TARGET_DIR", target)
            .env("LC_ALL", "C")
            .env("TZ", "UTC")
            .current_dir(scratch)
            .process_group(0)
            .stdin(Stdio::piped())
            .spawn()?;
        checkpoint("gate-spawned");
        #[cfg(test)]
        if std::env::var("ROUNDS_TEST_CHECKPOINT").as_deref() == Ok("marker-only") {
            child.stdin.take().unwrap().write_all(b"1")?;
            checkpoint("marker-only");
        }

        let outcome = (|| {
            let pid = i32::try_from(child.id()).map_err(io::Error::other)?;
            let starttime = proc_starttime(pid)?.ok_or_else(|| io::Error::other("step gate disappeared"))?;
            append(
                &journal,
                &Step {
                    step: name.clone(),
                    op: StepOp::Start,
                    ts: started_utc.clone(),
                    marker: Some(marker.clone()),
                    process: Some(Process {
                        pgid: pid,
                        pid,
                        starttime,
                    }),
                },
            )?;
            checkpoint("step-recorded");
            child
                .stdin
                .take()
                .ok_or_else(|| io::Error::other("missing gate pipe"))?
                .write_all(b"1")?;
            checkpoint("mid-step");
            #[cfg(test)]
            match std::env::var("ROUNDS_TEST_CHECKPOINT").as_deref() {
                Ok("multi-member") => {
                    let start = Instant::now();
                    while group_members(pid)?.len() < 3 && start.elapsed() < Duration::from_secs(3) {
                        std::thread::sleep(POLL);
                    }
                    if group_members(pid)?.len() < 3 {
                        return Err(io::Error::other("test group did not gain children"));
                    }
                    checkpoint("multi-member");
                }
                Ok("leader-exited") => {
                    child.wait()?;
                    checkpoint("leader-exited");
                }
                _ => {}
            }

            self.wait_step(
                &mut child,
                Process {
                    pgid: pid,
                    pid,
                    starttime,
                },
                &marker,
                started,
                step.timeout,
            )
        })();
        if outcome.is_err() {
            child.stdin.take();
            if child.try_wait()?.is_none() {
                stop_child(&mut child, false)?;
            }
        }
        let outcome = outcome?;
        append(
            &journal,
            &Step {
                step: name.clone(),
                op: StepOp::End,
                marker: None,
                ts: utc_now(),
                process: None,
            },
        )?;
        checkpoint("step-ended");
        let status = match &outcome {
            StepOutcome::Exited(status) if status.success() => "pass",
            StepOutcome::Exited(_) => match step.failure {
                Status::Fail => "fail",
                Status::Invalid => "invalid",
                _ => "infra",
            },
            StepOutcome::Timeout => {
                event_for(&mut self.result, "timeout", name, "step deadline exceeded");
                if step.failure == Status::Fail { "fail" } else { "infra" }
            }
            StepOutcome::DiskLimit { bytes, free_bytes } => {
                event_for(
                    &mut self.result,
                    "disk-limit",
                    name,
                    &format!("job bytes={bytes}, free bytes={free_bytes}"),
                );
                "infra"
            }
        };
        self.result.timings.steps.push(StepTiming {
            name: name.clone(),
            started_utc,
            duration_ms: millis(started.elapsed()),
            status: status.into(),
        });
        self.state.json(self.paths.job.join("job.json"), &self.record)?;
        Ok(outcome)
    }

    fn wait_step(
        &self,
        child: &mut Child,
        process: Process,
        marker: &str,
        started: Instant,
        timeout: Duration,
    ) -> io::Result<StepOutcome> {
        std::thread::scope(|scope| {
            let (stop, stop_signal) = std::sync::mpsc::channel::<()>();
            let (report, reports) = std::sync::mpsc::channel();
            scope.spawn(move || {
                loop {
                    let usage = self.disk_usage().or_else(|_| self.disk_usage());
                    if !matches!(&usage, Ok((bytes, free)) if *bytes <= 10 * GIB && *free >= 100 * GIB) {
                        let _ = report.send(usage);
                        break;
                    }
                    if !matches!(
                        stop_signal.recv_timeout(DISK_POLL),
                        Err(std::sync::mpsc::RecvTimeoutError::Timeout)
                    ) {
                        break;
                    }
                }
            });
            let outcome = self.poll_step(child, (&process, marker), started, timeout, &reports);
            drop(stop);
            outcome
        })
    }

    fn disk_usage(&self) -> io::Result<(u64, u64)> {
        let bytes = directory_size(&self.paths.job)?.saturating_add(directory_size(&self.paths.run)?);
        Ok((bytes, statvfs(self.state.tmp())?.0))
    }

    fn poll_step(
        &self,
        child: &mut Child,
        identity: (&Process, &str),
        started: Instant,
        timeout: Duration,
        reports: &std::sync::mpsc::Receiver<io::Result<(u64, u64)>>,
    ) -> io::Result<StepOutcome> {
        loop {
            let usage = match reports.try_recv() {
                Ok(usage) => Some(usage?),
                Err(_) => None,
            };
            if let Some((bytes, free_bytes)) = usage {
                stop_child(child, false)?;
                return Ok(StepOutcome::DiskLimit { bytes, free_bytes });
            }
            if let Some(status) = child.try_wait()? {
                // A step must never leave children writing into scratch.
                if let Some(group) = recorded_group(identity.0, Some(identity.1))? {
                    stop_empty_group(group)?;
                }
                let (bytes, free_bytes) = self.disk_usage().or_else(|_| self.disk_usage())?;
                if bytes > 10 * GIB || free_bytes < 100 * GIB {
                    return Ok(StepOutcome::DiskLimit { bytes, free_bytes });
                }
                return Ok(StepOutcome::Exited(status));
            }
            if started.elapsed() >= timeout {
                stop_child(child, true)?;
                return Ok(StepOutcome::Timeout);
            }
            std::thread::sleep(POLL);
        }
    }

    pub fn finish(mut self, status: Status, summary: &str) -> io::Result<Document> {
        if !self.record.resources.is_empty() {
            return Err(io::Error::other("job has unreleased resources"));
        }
        let steps = steps_for(&self.paths)?;
        stop_job_steps(self.state, &self.paths.job.join("job.json"), &mut self.record, &steps)?;
        self.record.state = "finishing".into();
        self.state.json(self.paths.job.join("job.json"), &self.record)?;
        checkpoint("finishing");
        self.result.infra_events.append(&mut self.record.recovery_events);
        set_completion(&mut self.record, &mut self.result, status, summary);
        self.result.timings.total_ms = millis(self.started.elapsed());
        self.result.encode()?;
        self.record.completed = Some(self.result.clone());
        self.state.json(self.paths.job.join("job.json"), &self.record)?;
        checkpoint("done");
        let mut event = Event::path("job", &self.record.spec.job_id, &self.paths.job);
        finish(self.state, &mut event, &self.paths, &self.result)?;
        Ok(self.result)
    }
}

pub struct LocalStep {
    pub name: String,
    pub program: PathBuf,
    pub args: Vec<std::ffi::OsString>,
    pub env: Vec<(std::ffi::OsString, std::ffi::OsString)>,
    pub timeout: Duration,
    pub failure: Status,
}

#[derive(Debug)]
pub enum StepOutcome {
    Exited(ExitStatus),
    Timeout,
    DiskLimit { bytes: u64, free_bytes: u64 },
}

pub const STEP_GATE: &str = "__rounds-local-step";

pub fn step_gate(args: impl IntoIterator<Item = std::ffi::OsString>) -> io::Error {
    let mut args = args.into_iter();
    let mut allow = [0];
    match io::stdin().read_exact(&mut allow) {
        Ok(()) if allow == *b"1" => {}
        _ => return invalid("step gate was not released"),
    }
    let Some(program) = args.next() else {
        return invalid("missing step program");
    };
    Command::new(program).args(args).stdin(Stdio::null()).exec()
}

pub(crate) fn directory_size(path: &Path) -> io::Result<u64> {
    let metadata = match fs::symlink_metadata(path) {
        Ok(metadata) => metadata,
        Err(error) if vanished(&error) => return Ok(0),
        Err(error) => return Err(error),
    };
    let mut size = metadata.len();
    if metadata.is_dir() {
        let entries = match fs::read_dir(path) {
            Ok(entries) => entries,
            Err(error) if vanished(&error) => return Ok(0),
            Err(error) => return Err(error),
        };
        for entry in entries {
            match entry {
                Ok(entry) => size = size.saturating_add(directory_size(&entry.path())?),
                Err(error) if vanished(&error) => {}
                Err(error) => return Err(error),
            }
        }
    }
    Ok(size)
}

fn vanished(error: &io::Error) -> bool {
    matches!(error.kind(), io::ErrorKind::NotFound | io::ErrorKind::NotADirectory)
}

pub(crate) struct ProcStat {
    pub(crate) pid: i32,
    pub(crate) pgid: i32,
    pub(crate) zombie: bool,
    pub(crate) starttime: u64,
}

pub(crate) fn proc_stat(pid: i32) -> io::Result<Option<ProcStat>> {
    let stat = match fs::read(format!("/proc/{pid}/stat")) {
        Ok(stat) => stat,
        Err(error) if vanished(&error) || error.raw_os_error() == Some(libc::ESRCH) => return Ok(None),
        Err(error) => return Err(error),
    };
    let stat = String::from_utf8_lossy(&stat);
    let parsed = (|| {
        let (_, fields) = stat.rsplit_once(") ")?;
        let mut fields = fields.split_whitespace();
        let zombie = fields.next()? == "Z";
        let pgid = fields.nth(1)?.parse().ok()?;
        let starttime = fields.nth(16)?.parse().ok()?;
        Some(ProcStat {
            pid,
            pgid,
            zombie,
            starttime,
        })
    })();
    parsed
        .map(Some)
        .ok_or_else(|| io::Error::other("invalid /proc process stat"))
}

fn proc_starttime(pid: i32) -> io::Result<Option<u64>> {
    Ok(proc_stat(pid)?.map(|stat| stat.starttime))
}

pub(crate) fn processes() -> io::Result<Vec<ProcStat>> {
    let mut processes = Vec::new();
    for entry in fs::read_dir("/proc")? {
        let entry = entry?;
        if let Some(pid) = entry.file_name().to_str().and_then(|name| name.parse::<i32>().ok())
            && let Some(stat) = proc_stat(pid)?
        {
            processes.push(stat);
        }
    }
    Ok(processes)
}

pub(crate) fn signal_group(pgid: i32, signal: i32) -> io::Result<bool> {
    match kill_group(pgid, signal) {
        Ok(()) => Ok(true),
        Err(error) if error.raw_os_error() == Some(libc::ESRCH) => Ok(false),
        Err(error) => Err(error),
    }
}

fn group_members(pgid: i32) -> io::Result<Vec<ProcStat>> {
    Ok(processes()?.into_iter().filter(|stat| stat.pgid == pgid).collect())
}

fn wait_empty(pgid: i32) -> io::Result<Vec<i32>> {
    let start = Instant::now();
    loop {
        let members = group_members(pgid)?;
        if members.iter().all(|member| member.zombie) {
            return Ok(members.into_iter().map(|member| member.pid).collect());
        }
        if start.elapsed() >= LOCK_WAIT {
            return Err(io::Error::other(format!(
                "process group {pgid} still live after 30 seconds"
            )));
        }
        std::thread::sleep(POLL);
    }
}

pub(crate) fn stop_empty_group(pgid: i32) -> io::Result<Vec<i32>> {
    signal_group(pgid, libc::SIGKILL)?;
    wait_empty(pgid)
}

pub(crate) const TERM_GRACE: Duration = Duration::from_secs(10);

/// Stop a process group while its caller retains the unreaped leader.
pub(crate) fn terminate_group(pgid: i32) -> io::Result<()> {
    if signal_group(pgid, libc::SIGTERM)? {
        let started = Instant::now();
        while started.elapsed() < TERM_GRACE {
            if group_members(pgid)?.iter().all(|member| member.zombie) {
                return Ok(());
            }
            std::thread::sleep(POLL);
        }
    }
    stop_empty_group(pgid)?;
    Ok(())
}

pub(crate) fn stop_child(child: &mut Child, graceful: bool) -> io::Result<()> {
    let pgid = i32::try_from(child.id()).map_err(io::Error::other)?;
    if graceful {
        terminate_group(pgid)?;
    } else {
        stop_empty_group(pgid)?;
    }
    child.try_wait()?;
    Ok(())
}

fn recorded_group(process: &Process, marker: Option<&str>) -> io::Result<Option<i32>> {
    if process.pid != process.pgid || process.pgid <= 1 {
        return Err(io::Error::other("invalid recorded process group"));
    }
    let members = group_members(process.pgid)?;
    if members.iter().all(|member| member.zombie) {
        return Ok(None);
    }
    if let Some(leader) = proc_stat(process.pid)? {
        return Ok((leader.starttime == process.starttime && !members.is_empty()).then_some(process.pgid));
    }
    if let Some(marker) = marker
        && marked_groups(marker)?.contains(&process.pgid)
    {
        return Ok(Some(process.pgid));
    }
    let members: Vec<_> = group_members(process.pgid)?
        .into_iter()
        .filter(|member| !member.zombie)
        .map(|member| {
            let cmdline = fs::read(format!("/proc/{}/cmdline", member.pid))
                .map(|bytes| {
                    String::from_utf8_lossy(&bytes)
                        .trim_end_matches('\0')
                        .replace('\0', " ")
                })
                .unwrap_or_else(|error| format!("<unavailable: {error}>"));
            format!("PID {} ({cmdline})", member.pid)
        })
        .collect();
    if members.is_empty() {
        return Ok(None);
    }
    Err(io::Error::other(format!(
        "live leaderless process group {} has no step marker: {}",
        process.pgid,
        members.join(", ")
    )))
}

fn marked_groups(marker: &str) -> io::Result<std::collections::BTreeSet<i32>> {
    let own_pid = i32::try_from(std::process::id()).map_err(io::Error::other)?;
    let own_group = proc_stat(own_pid)?
        .ok_or_else(|| io::Error::other("missing tool process"))?
        .pgid;
    let marker = format!("ROUNDS_STEP={marker}");
    let mut groups = std::collections::BTreeSet::new();
    for stat in processes()? {
        if stat.zombie || stat.pgid <= 1 || stat.pgid == own_group {
            continue;
        }
        match fs::read(format!("/proc/{}/environ", stat.pid)) {
            Ok(env) if env.split(|byte| *byte == 0).any(|entry| entry == marker.as_bytes()) => {
                if proc_stat(stat.pid)?
                    .is_some_and(|current| current.starttime == stat.starttime && current.pgid == stat.pgid)
                {
                    groups.insert(stat.pgid);
                }
            }
            Ok(_) => {}
            Err(error)
                if vanished(&error)
                    || error.kind() == io::ErrorKind::PermissionDenied
                    || error.raw_os_error() == Some(libc::ESRCH) => {}
            Err(error) => return Err(error),
        }
    }
    Ok(groups)
}

fn steps_for(paths: &JobPaths) -> io::Result<Vec<Step>> {
    read_lines(&step_journal(paths)?)
}

fn step_journal(paths: &JobPaths) -> io::Result<PathBuf> {
    let archived = paths.log.join("steps.jsonl");
    Ok(if archived.try_exists()? {
        archived
    } else {
        paths.job.join("steps.jsonl")
    })
}

fn stop_job_steps(state: &State, path: &Path, record: &mut JobRecord, steps: &[Step]) -> io::Result<()> {
    let mut events = std::mem::take(&mut record.recovery_events);
    stop_active_steps(steps, &mut events, |events| {
        record.recovery_events = events.to_vec();
        state.json(path, &record)
    })?;
    record.recovery_events = events;
    Ok(())
}

fn stop_active_steps(
    steps: &[Step],
    events: &mut Vec<InfraEvent>,
    mut persist: impl FnMut(&[InfraEvent]) -> io::Result<()>,
) -> io::Result<()> {
    let mut active = std::collections::BTreeMap::new();
    for step in steps {
        if step.op == StepOp::End {
            active.remove(&step.step);
        } else {
            active.insert(&step.step, step);
        }
    }
    for step in active.into_values() {
        let mut stop = |pgid| {
            let detail = format!("PGIDs [{pgid}]");
            let index = events.iter().position(|event| {
                event.kind == "orphan-kill-intent" && event.step == step.step && event.detail == detail
            });
            let index = match index {
                Some(index) => index,
                None => {
                    let index = events.len();
                    events.push(InfraEvent {
                        kind: "orphan-kill-intent".into(),
                        at_utc: utc_now(),
                        step: step.step.clone(),
                        detail: detail.clone().into(),
                        evidence: None,
                    });
                    persist(events)?;
                    index
                }
            };
            checkpoint("recovery-before-kill");
            signal_group(pgid, libc::SIGKILL)?;
            checkpoint("recovery-after-signal");
            let zombies = wait_empty(pgid)?;
            events[index].kind = "orphan-killed".into();
            events[index].detail = format!("{detail}, zombie PIDs {zombies:?}").into();
            persist(events)?;
            Ok::<(), io::Error>(())
        };
        if let Some(process) = &step.process {
            if let Some(group) = recorded_group(process, step.marker.as_deref())? {
                stop(group)?;
            }
        } else if let Some(marker) = &step.marker {
            let start = Instant::now();
            loop {
                let groups = marked_groups(marker)?;
                if groups.is_empty() {
                    break;
                }
                if start.elapsed() >= LOCK_WAIT {
                    return Err(io::Error::other("marked step still live after 30 seconds"));
                }
                for group in groups {
                    stop(group)?;
                }
            }
        } else {
            return Err(io::Error::other("step has neither a process identity nor a marker"));
        }
    }
    // A previous pass can have signalled the group and died before recording
    // the outcome. Identity checks above still govern every new signal.
    for event in events.iter_mut().filter(|event| event.kind == "orphan-kill-intent") {
        event.kind = "orphan-killed".into();
    }
    checkpoint("recovery-after-kill");
    Ok(())
}

fn stop_wine(state: &State, paths: &JobPaths, document: &Document, journal: &Path) -> io::Result<()> {
    let prefix = state.path(paths.scratch.join("wine"))?;
    if !prefix.try_exists()? {
        return Ok(());
    }
    let digest = &document.inputs.toolchain;
    if digest.len() != 64 || !digest.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b)) {
        return Err(io::Error::other("invalid Wine toolchain digest"));
    }
    let toolchains = state.path("toolchain")?;
    state.path(toolchains.join(digest))?;
    // Cleanup depends on the recorded executable inventory, including during recovery.
    let server = crate::toolchain::Verified::open_inventory(&toolchains, digest)?.program("wineserver")?;
    let journal = state.path(journal)?;
    let marker = format!(
        "{}:{}",
        document.job_id,
        read_lines::<Step>(&journal)?
            .iter()
            .filter(|s| s.op == StepOp::Spawning)
            .count()
    );
    let mut entry = Step {
        step: "wineserver -k".into(),
        ts: utc_now(),
        op: StepOp::Spawning,
        marker: Some(marker.clone()),
        process: None,
    };
    append(&journal, &entry)?;
    let mut child = Command::new(server)
        .arg("-k")
        .env_clear()
        .env("ROUNDS_STEP", marker)
        .env("WINEPREFIX", &prefix)
        .env("HOME", paths.scratch.join("home"))
        .env("TMPDIR", paths.scratch.join("tmp"))
        .current_dir(&paths.scratch)
        .stdin(Stdio::null())
        .process_group(0)
        .spawn()?;
    checkpoint("wine-spawned");
    let deadline = Instant::now() + LOCK_WAIT;
    loop {
        if let Some(status) = child.try_wait()? {
            let group = i32::try_from(child.id()).map_err(io::Error::other)?;
            if let Some(marker) = &entry.marker
                && marked_groups(marker)?.contains(&group)
            {
                stop_empty_group(group)?;
            }
            return if status.success() {
                entry.op = StepOp::End;
                entry.ts = utc_now();
                append(&journal, &entry)
            } else {
                Err(io::Error::other(format!("wineserver -k failed: {status}")))
            };
        }
        if Instant::now() >= deadline {
            stop_child(&mut child, false)?;
            return Err(io::Error::other("wineserver -k timed out"));
        }
        std::thread::sleep(POLL);
    }
}

fn millis(duration: Duration) -> u64 {
    duration.as_millis().try_into().unwrap_or(u64::MAX)
}

fn set_completion(record: &mut JobRecord, result: &mut Document, status: Status, summary: &str) {
    record.state = format!(
        "done:{}",
        match status {
            Status::Pass => "pass",
            Status::Fail => "fail",
            Status::Invalid => "invalid",
            Status::Infra => "infra",
            Status::Quarantined => "quarantined",
        }
    );
    result.status = status;
    result.exit_code = status.exit_code();
    result.summary = summary.into();
    result.finished_utc = utc_now();
}

fn event_for(spec: &mut Document, kind: &str, step: &str, detail: &str) {
    spec.infra_events.push(InfraEvent {
        kind: kind.into(),
        at_utc: utc_now(),
        step: step.into(),
        detail: serde_json::Value::String(detail.into()),
        evidence: None,
    });
}

fn read_json<T: serde::de::DeserializeOwned>(path: &Path) -> io::Result<Option<T>> {
    match fs::read(path) {
        Ok(data) => Ok(Some(serde_json::from_slice(&data)?)),
        Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(None),
        Err(error) => Err(error),
    }
}

fn run_intent(state: &State, paths: &JobPaths, document: &Document) -> io::Result<()> {
    let mut ledger = state.ledger()?;
    if !ledger
        .events()
        .iter()
        .any(|e| e.kind == "run" && e.id == document.job_id && e.op == Op::Intent)
    {
        ledger.record(&mut Event::path("run", &document.job_id, &paths.run), Op::Intent)?;
    }
    Ok(())
}

fn record_published_run(state: &State, paths: &JobPaths, document: &Document) -> io::Result<()> {
    let bytes = directory_size(&paths.run)?;
    let mut ledger = state.ledger()?;
    if !ledger
        .events()
        .iter()
        .any(|e| e.kind == "run" && e.id == document.job_id && e.op == Op::Created)
    {
        let mut run = Event::path("run", &document.job_id, &paths.run);
        run.bytes = Some(bytes);
        ledger.record(&mut run, Op::Created)?;
    }
    Ok(())
}

fn write_result(state: &State, paths: &JobPaths, document: &Document) -> io::Result<()> {
    run_intent(state, paths, document)?;
    if !paths.run.join("result.json").try_exists()? {
        state.write(paths.run.join("result.json"), &document.encode()?)?;
    }
    checkpoint("result-published");
    record_published_run(state, paths, document)
}

fn finish(state: &State, event: &mut Event, paths: &JobPaths, document: &Document) -> io::Result<()> {
    run_intent(state, paths, document)?;
    checkpoint("run-intent");
    fs::create_dir_all(&paths.log)?;
    for name in ["steps.jsonl", "job.json"] {
        let source = state.path(paths.job.join(name))?;
        let destination = state.path(paths.log.join(name))?;
        if source.try_exists()? {
            fs::rename(source, destination)?;
            checkpoint(match name {
                "job.json" => "job-archived",
                _ => "steps-archived",
            });
            File::open(&paths.log)?.sync_all()?;
            File::open(&paths.job)?.sync_all()?;
        } else if !destination.try_exists()? {
            return Err(io::Error::other(format!("missing live and archived {name}")));
        }
    }
    let archived = read_json::<JobRecord>(&paths.log.join("job.json"))?
        .ok_or_else(|| io::Error::other("archived job record missing"))?;
    let result = completed_result(&archived)?;
    if result.job_id != event.id {
        return Err(io::Error::other("archived job ID mismatch"));
    }
    cleanup_scratch(state, paths, result, &paths.log.join("steps.jsonl"))?;
    clean_temps(state, &paths.run)?;
    write_result(state, paths, result)?;
    checkpoint("result");
    remove_job(state, event, paths)
}

fn completed_result(record: &JobRecord) -> io::Result<&Document> {
    record
        .completed
        .as_ref()
        .filter(|_| record.state.starts_with("done:"))
        .ok_or_else(|| io::Error::other("archived job record is incomplete"))
}

fn cleanup_scratch(state: &State, paths: &JobPaths, result: &Document, journal: &Path) -> io::Result<()> {
    stop_wine(state, paths, result, journal)?;
    checkpoint("wine-stopped");
    state.remove(&paths.scratch)?;
    checkpoint("scratch-removed");
    Ok(())
}

fn remove_before_start(state: &State, event: &mut Event, paths: &JobPaths) -> io::Result<()> {
    state.remove(&paths.job)?;
    checkpoint("before-start-removed");
    state.ledger()?.record(event, Op::Failed)
}

fn remove_job(state: &State, event: &mut Event, paths: &JobPaths) -> io::Result<()> {
    let bytes = directory_size(&paths.job)?;
    if event.op != Op::Removing {
        state.ledger()?.record(event, Op::Removing)?;
    }
    checkpoint("removing");
    state.remove(&paths.job)?;
    checkpoint("job-removed");
    event.bytes = Some(bytes);
    state.ledger()?.record_removed(event)
}

#[inline]
pub(crate) fn checkpoint(_stage: &str) {
    #[cfg(test)]
    if std::env::var("ROUNDS_TEST_CHECKPOINT").as_deref() == Ok(_stage) {
        let marker = std::env::var_os("ROUNDS_TEST_MARKER").unwrap();
        fs::write(marker, _stage).unwrap();
        loop {
            std::thread::park();
        }
    }
}

#[cfg(test)]
mod tests;
