//! Local job lifecycle, admission and crash recovery.

use crate::recovery::{RecoveryCtx, Registry, Resource};
pub use crate::result::job_id_kind;
use crate::result::{Admission, Binding, Bounds, Document, InfraEvent, Pending, RunBlock, Status, StepTiming};
use crate::state::{Event, Op, State, append, invalid, read_lines, utc_now};
use crate::sys_unix::{kill_group, statvfs};
use serde::{Deserialize, Serialize};
use std::fs::{self, File};
use std::io::{self, Read, Write};
use std::os::unix::fs::MetadataExt;
use std::os::unix::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, ExitStatus, Stdio};
use std::time::{Duration, Instant};

mod wine;
use wine::stop_wine;
pub use wine::{WineStop, WineStopDetail};

pub(crate) const GIB: u64 = 1 << 30;
const LOCK_WAIT: Duration = Duration::from_secs(30);
const POLL: Duration = Duration::from_millis(100);
const DISK_LIMIT: u64 = 10 * GIB;
const DISK_POLL: Duration = Duration::from_secs(10);

pub struct Scheduler<'a> {
    state: &'a State,
    _lock: crate::state::StateLock,
    pub recovery_errors: std::collections::BTreeMap<String, io::Error>,
}

pub(crate) fn job_lock_held(state: &State, job: &Path) -> io::Result<bool> {
    match state.lock_existing_path(&job.join("job.lock")) {
        Ok(_) => Ok(false),
        Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(false),
        Err(error) if error.kind() == io::ErrorKind::TimedOut => Ok(true),
        Err(error) => Err(error),
    }
}

/// A pass-local index. Ledger writers may finish jobs while scheduler is held,
/// so validate the file identity under ledger before using cached entries.
struct RecoveryLedger<'a> {
    state: &'a State,
    path: PathBuf,
    stamp: Option<LedgerStamp>,
    latest: std::collections::BTreeMap<(String, String), Event>,
}

#[derive(Eq, PartialEq)]
struct LedgerStamp {
    device: u64,
    inode: u64,
    len: u64,
    modified: (i64, i64),
    changed: (i64, i64),
}

impl<'a> RecoveryLedger<'a> {
    fn prepare(state: &'a State) -> io::Result<Self> {
        let path = state.path("state/ledger.jsonl")?;
        let mut ledger = Self {
            state,
            path,
            stamp: None,
            latest: Default::default(),
        };
        // A concurrent append can invalidate this speculative read. If it
        // changes or fails, retry under ledger during the authoritative pass.
        if let Ok(stamp) = ledger.stamp() {
            checkpoint("recovery-ledger-preload");
            let _ = ledger.replay(stamp);
        }
        Ok(ledger)
    }

    fn stamp(&self) -> io::Result<Option<LedgerStamp>> {
        match fs::metadata(&self.path) {
            Ok(meta) => Ok(Some(LedgerStamp {
                device: meta.dev(),
                inode: meta.ino(),
                len: meta.len(),
                modified: (meta.mtime(), meta.mtime_nsec()),
                changed: (meta.ctime(), meta.ctime_nsec()),
            })),
            Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(None),
            Err(error) => Err(error),
        }
    }

    fn replay(&mut self, stamp: Option<LedgerStamp>) -> io::Result<()> {
        self.latest = self
            .state
            .ledger_snapshot()?
            .into_iter()
            .map(|event| ((event.kind.clone(), event.id.clone()), event))
            .collect();
        self.stamp = stamp;
        Ok(())
    }

    fn refresh(&mut self) -> io::Result<()> {
        let _lock = self.state.lock("ledger", LOCK_WAIT)?;
        let stamp = self.stamp()?;
        if self.stamp != stamp {
            self.replay(stamp)?;
        }
        Ok(())
    }

    fn current_seq(&mut self, event: &Event) -> io::Result<Option<u64>> {
        self.refresh()?;
        Ok(self
            .latest
            .get(&(event.kind.clone(), event.id.clone()))
            .map(|current| current.seq))
    }
}

impl State {
    pub fn scheduler(&self) -> io::Result<Scheduler<'_>> {
        self.scheduler_with(&self.recovery)
    }

    /// Poll the caller's shutdown or deadline while waiting for scheduler.
    pub fn scheduler_while(&self, remaining: impl FnMut() -> io::Result<Duration>) -> io::Result<Scheduler<'_>> {
        self.recovered_scheduler(&self.recovery, false, LOCK_WAIT, remaining)
    }

    pub(crate) fn scheduler_until(&self, deadline: Instant) -> io::Result<Scheduler<'_>> {
        self.recovered_scheduler(
            &self.recovery,
            false,
            deadline.saturating_duration_since(Instant::now()),
            || Ok(deadline.saturating_duration_since(Instant::now())),
        )
    }

    pub fn scheduler_with(&self, registry: &Registry) -> io::Result<Scheduler<'_>> {
        self.recovered_scheduler(registry, false, LOCK_WAIT, || Ok(Duration::MAX))
    }

    pub(crate) fn gc_scheduler(&self) -> io::Result<Scheduler<'_>> {
        self.recovered_scheduler(&self.recovery, true, LOCK_WAIT, || Ok(Duration::MAX))
    }

    fn recovered_scheduler(
        &self,
        registry: &Registry,
        local_only: bool,
        wait: Duration,
        remaining: impl FnMut() -> io::Result<Duration>,
    ) -> io::Result<Scheduler<'_>> {
        let mut ledger = RecoveryLedger::prepare(self)?;
        let lock = self.lock_while("scheduler", wait, remaining)?;
        // The process shares this State. Scheduler serializes the startup pass
        // across the serve threads and subsequent admission attempts. gc stays
        // local-only and leaves queue recovery to the next ordinary command.
        use std::sync::atomic::Ordering::Relaxed;
        if !local_only && !self.queue_recovered.load(Relaxed) {
            crate::handoff::recover(self).map_err(|error| io::Error::other(error.reason))?;
            self.queue_recovered.store(true, Relaxed);
        }
        let mut scheduler = Scheduler {
            state: self,
            _lock: lock,
            recovery_errors: Default::default(),
        };
        scheduler.recover(registry, local_only, &mut ledger)?;
        Ok(scheduler)
    }
}

// Cargo builds the CLI integration-test executable with the dev-only feature.
#[cfg(any(test, feature = "test-admission"))]
fn fixture_cpu(state: &State) -> io::Result<Option<CpuSample>> {
    let root = state.tmp().parent().expect("state tmp has a workspace root");
    let Ok(temp) = std::env::temp_dir().canonicalize() else {
        return Ok(None);
    };
    if root.parent() != Some(temp.as_path())
        || !root
            .file_name()
            .and_then(|name| name.to_str())
            .is_some_and(|name| name.starts_with("rounds-"))
    {
        return Ok(None);
    }
    let marker = state.tmp().join("test-admission-cpu");
    match fs::symlink_metadata(&marker) {
        Ok(meta) if meta.is_file() => {
            let percent: f64 = fs::read_to_string(marker)?.trim().parse().map_err(io::Error::other)?;
            if !(0.0..=100.0).contains(&percent) {
                return Err(invalid("fixture CPU percent is outside 0..=100"));
            }
            Ok(Some(CpuSample::fixture(percent)))
        }
        Ok(_) => Err(invalid("fixture CPU measurement must be a regular file")),
        Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(None),
        Err(error) => Err(error),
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

pub struct CpuSample {
    percent: f64,
    cpus: u32,
    ended: Instant,
}

impl CpuSample {
    #[cfg(any(test, feature = "test-admission"))]
    pub fn fixture(percent: f64) -> Self {
        Self {
            percent,
            cpus: 32,
            ended: Instant::now(),
        }
    }

    #[cfg(test)]
    pub(crate) fn fresh_for_test() -> Self {
        Self {
            percent: 0.0,
            cpus: 6,
            ended: Instant::now(),
        }
    }

    pub fn is_stale(&self) -> bool {
        self.ended.elapsed() > Duration::from_secs(5)
    }
}

impl Measurement {
    /// Require the same fixed CPU sample for externally prepared replay sites.
    #[cfg(any(test, feature = "test-admission"))]
    pub fn require_cpu_fixture(state: &State) -> io::Result<()> {
        if fixture_cpu(state)?.is_some_and(|sample| sample.percent == 5.0) {
            return Ok(());
        }
        Err(invalid(
            "replay needs a temporary rounds-* site with tmp/test-admission-cpu set to 5",
        ))
    }

    pub fn sample_cpu(state: &State) -> io::Result<CpuSample> {
        Self::sample_cpu_for(state, Duration::MAX)
    }

    pub(crate) fn sample_cpu_for(_state: &State, budget: Duration) -> io::Result<CpuSample> {
        #[cfg(any(test, feature = "test-admission"))]
        if let Some(sample) = fixture_cpu(_state)? {
            return Ok(sample);
        }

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

        let (start, idle_start, _) = cpu()?;
        std::thread::sleep(Duration::from_secs(1).min(budget));
        let (end, idle_end, cpus) = cpu()?;
        let elapsed = end.saturating_sub(start);
        if elapsed == 0 || cpus == 0 {
            return Err(invalid("CPU statistics did not advance"));
        }
        let busy = elapsed.saturating_sub(idle_end.saturating_sub(idle_start));
        Ok(CpuSample {
            percent: 100.0 * busy as f64 / elapsed as f64,
            cpus,
            ended: Instant::now(),
        })
    }

    pub(crate) fn read(root: &Path, cpu: &CpuSample) -> io::Result<Self> {
        fn memory(meminfo: &str, key: &str) -> io::Result<u64> {
            meminfo
                .lines()
                .find_map(|line| line.strip_prefix(key))
                .and_then(|value| value.split_whitespace().next())
                .and_then(|kb| kb.parse::<u64>().ok())
                .and_then(|kb| kb.checked_mul(1024))
                .ok_or_else(|| invalid(format!("missing memory statistic {key}")))
        }

        let meminfo = fs::read_to_string("/proc/meminfo")?;
        Ok(Self {
            cpu_percent: cpu.percent,
            cpus: cpu.cpus,
            total_memory: memory(&meminfo, "MemTotal:")?,
            available_memory: memory(&meminfo, "MemAvailable:")?,
            free_bytes: statvfs(root)?.0,
        })
    }

    pub fn evaluate(&self, planned: Bounds, recent: &[(String, Bounds)], waited_ms: u64) -> (bool, Admission) {
        let (reason, admission) = self.evaluate_with_reason(planned, recent, waited_ms);
        (reason.is_none(), admission)
    }

    pub(crate) fn evaluate_with_reason(
        &self,
        planned: Bounds,
        recent: &[(String, Bounds)],
        waited_ms: u64,
    ) -> (Option<&'static str>, Admission) {
        let total_cpus = f64::from(planned.cpus) + recent.iter().map(|(_, b)| f64::from(b.cpus)).sum::<f64>();
        let total_mem = f64::from(planned.mem_gib) + recent.iter().map(|(_, b)| f64::from(b.mem_gib)).sum::<f64>();
        let total_memory_gib = self.total_memory as f64 / GIB as f64;
        let mem_percent = 100.0 * (1.0 - self.available_memory as f64 / self.total_memory as f64);
        let cpu_ok = self.cpu_percent + 100.0 * total_cpus / f64::from(self.cpus) <= 85.0;
        let mem_ok = mem_percent + 100.0 * total_mem / total_memory_gib <= 85.0;
        let reason = if self.free_bytes < 100 * GIB {
            Some("disk")
        } else if !cpu_ok {
            Some("cpu")
        } else if !mem_ok {
            Some("memory")
        } else {
            None
        };
        (
            reason,
            Admission {
                checked_utc: utc_now(),
                cpu_percent: Some(self.cpu_percent),
                mem_percent: Some(mem_percent),
                mem_available_gib: Some(self.available_memory as f64 / GIB as f64),
                free_gib: Some(self.free_bytes as f64 / GIB as f64),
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
    #[serde(deserialize_with = "read_job_spec")]
    pub spec: Pending,
    pub state: String,
    pub resources: Vec<Resource>,
    #[serde(
        default,
        deserialize_with = "crate::state::optional_field",
        skip_serializing_if = "Option::is_none"
    )]
    pub artifact_keys: Option<Vec<String>>,
    #[serde(
        default,
        deserialize_with = "crate::state::optional_field",
        skip_serializing_if = "Option::is_none"
    )]
    pub admitted_slot_states: Option<std::collections::BTreeMap<String, AdmittedSlotState>>,

    #[serde(default, skip_serializing_if = "Option::is_none")]
    xid: Option<serde_json::Value>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    recovery_events: Vec<InfraEvent>,
    #[serde(
        default,
        deserialize_with = "crate::state::optional_field",
        skip_serializing_if = "Option::is_none"
    )]
    completed: Option<Document>,
}

fn read_job_spec<'de, D: serde::Deserializer<'de>>(deserializer: D) -> Result<Pending, D::Error> {
    let pending = Pending::deserialize(deserializer)?;
    if pending.schema != "rounds.result/1" || job_id_kind(&pending.job_id) != Some(pending.kind.as_str()) {
        return Err(serde::de::Error::custom("invalid pending job envelope"));
    }
    Ok(pending)
}

#[derive(Clone, Copy, Deserialize, Eq, PartialEq, Serialize)]
#[serde(rename_all = "kebab-case")]
pub enum AdmittedSlotState {
    Free,
    NeedsReset,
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

    fn print_outputs(&self, state: &State) -> io::Result<()> {
        let paths = [
            self.job.clone(),
            self.run.clone(),
            self.log.clone(),
            self.scratch.clone(),
            self.job.join("job.lock"),
            self.job.join("job.json"),
            self.job.join("steps.jsonl"),
            self.run.join("result.json"),
            self.log.join("job.json"),
            self.log.join("steps.jsonl"),
            self.scratch.join("home"),
            self.scratch.join("tmp"),
            self.scratch.join("wine"),
            self.scratch.join("cargo-home"),
            self.scratch.join("target"),
        ];
        for path in paths {
            eprintln!("{}", state.path(path)?.display());
        }
        Ok(())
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
    #[serde(default, skip_serializing_if = "Option::is_none")]
    exit_code: Option<serde_json::Value>,
}

#[derive(Debug, Deserialize, PartialEq, Serialize)]
#[serde(rename_all = "lowercase")]
enum StepOp {
    Spawning,
    Start,
    End,
    Retry,
    Admission,
    Retained,
}

impl StepOp {
    fn is_note(&self) -> bool {
        matches!(self, Self::Retry | Self::Admission | Self::Retained)
    }
}

pub struct Job<'a> {
    state: &'a State,
    paths: JobPaths,
    record: JobRecord,
    result: Document,
    started: Instant,
    disk_limit: u64,
    tree_checked: bool,
    reset_slots: std::collections::BTreeSet<String>,
    base_host_refused: bool,
    final_guest_stopped: bool,
    pub(crate) journal_requests: Option<std::sync::mpsc::Sender<std::sync::mpsc::SyncSender<()>>>,
    _lock: crate::state::StateLock,
    _active_admission: Option<crate::queue::ActiveAdmission>,
}

impl<'a> Scheduler<'a> {
    pub fn enqueue(&self, pending: &Pending) -> io::Result<()> {
        self.submit(pending.clone(), None)
    }

    pub(crate) fn state(&self) -> &'a State {
        self.state
    }

    /// Read memory, disk and recent reservations with scheduler held.
    pub fn measure_admission(
        &self,
        planned: Bounds,
        sample: &CpuSample,
        waited_ms: u64,
    ) -> io::Result<(Option<&'static str>, Admission)> {
        self.measure_admission_with(planned, sample, waited_ms, Measurement::read)
    }

    fn measure_admission_with(
        &self,
        planned: Bounds,
        sample: &CpuSample,
        waited_ms: u64,
        measure: impl FnOnce(&Path, &CpuSample) -> io::Result<Measurement>,
    ) -> io::Result<(Option<&'static str>, Admission)> {
        let recent = crate::admission::Recent::read(self.state)?;
        let measured = measure(self.state.tmp(), sample)?;
        let (reason, admission) = measured.evaluate_with_reason(planned, &recent.bounds(), waited_ms);
        Ok((if sample.is_stale() { Some("cpu") } else { reason }, admission))
    }

    /// Admit a new job using a CPU sample taken before acquiring scheduler.
    pub fn create(
        &self,
        mut spec: Document,
        planned: Bounds,
        sample: &CpuSample,
        waited_ms: u64,
        artifact_keys: Vec<String>,
    ) -> io::Result<Option<Job<'a>>> {
        let (reason, admission) = self.measure_admission(planned, sample, waited_ms)?;
        if reason.is_some() {
            return Ok(None);
        }
        spec.admission = admission;
        self.create_with_artifacts(spec, artifact_keys).map(Some)
    }

    /// Create an already measured job under scheduler and record its reservation once.
    pub fn create_admitted(&self, spec: Document) -> io::Result<Job<'a>> {
        self.create_admitted_inner(spec, None, None)
    }

    /// Create a job whose admission has already been decided under scheduler.
    pub fn create_with_artifacts(&self, spec: Document, artifact_keys: Vec<String>) -> io::Result<Job<'a>> {
        self.create_admitted_inner(spec, Some(artifact_keys), None)
    }

    pub(crate) fn create_with_slots(
        &self,
        spec: Document,
        admitted_slot_states: std::collections::BTreeMap<String, AdmittedSlotState>,
    ) -> io::Result<Job<'a>> {
        if admitted_slot_states.is_empty() {
            return self.create_admitted(spec);
        }
        let artifact_keys = if spec.kind == "run" {
            spec.request["artifact_key"].as_str().map(|key| vec![key.to_owned()])
        } else {
            None
        };
        self.create_admitted_inner(spec, artifact_keys, Some(admitted_slot_states))
    }

    fn create_admitted_inner(
        &self,
        spec: Document,
        artifact_keys: Option<Vec<String>>,
        admitted_slot_states: Option<std::collections::BTreeMap<String, AdmittedSlotState>>,
    ) -> io::Result<Job<'a>> {
        let (mut job, active) = crate::queue::track_admission(|| {
            self.create_admitted_untracked(spec, artifact_keys, admitted_slot_states)
        })?;
        job._active_admission = active;
        Ok(job)
    }

    fn create_admitted_untracked(
        &self,
        mut spec: Document,
        artifact_keys: Option<Vec<String>>,
        admitted_slot_states: Option<std::collections::BTreeMap<String, AdmittedSlotState>>,
    ) -> io::Result<Job<'a>> {
        spec.initialize_unbound_run()?;
        if let Some(slot) = admitted_slot_states.as_ref().and_then(|slots| slots.keys().next()) {
            set_unbound_run_slot(&mut spec, slot);
        }
        let id = &spec.job_id;
        let paths = JobPaths::new(self.state, id)?;
        if job_id_kind(id) != Some(spec.kind.as_str()) {
            return Err(invalid("job ID and result kind mismatch"));
        }
        paths.print_outputs(self.state)?;
        let mut ledger = self.state.ledger()?;
        let last = ledger.events().iter().rev().find(|e| e.kind == "job" && e.id == *id);
        let retry = last.is_some_and(|event| event.op == Op::Failed)
            && self.state.path(format!("state/queue/{id}.json"))?.try_exists()?;
        if (last.is_some() && !retry) || paths.job.try_exists()? || paths.run.try_exists()? {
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
            artifact_keys,
            admitted_slot_states,
            xid: None,
            recovery_events: std::mem::take(&mut spec.infra_events),
            completed: None,
        };
        self.state.json(paths.job.join("job.json"), &record)?;
        checkpoint("admitted");
        event.bytes = Some(directory_size(&paths.job)?);
        self.state.ledger()?.record(&mut event, Op::Created)?;
        checkpoint("created");
        crate::admission::Recent::read(self.state)?.record(self.state, id, "admission", spec.admission.planned)?;
        self.state.remove(format!("state/queue/{}.json", record.spec.job_id))?;
        Ok(Job {
            state: self.state,
            paths,
            record,
            result: spec,
            started: Instant::now(),
            disk_limit: DISK_LIMIT,
            tree_checked: false,
            reset_slots: Default::default(),
            base_host_refused: false,
            final_guest_stopped: false,
            journal_requests: None,
            _lock: lock,
            _active_admission: None,
        })
    }

    fn recover(&mut self, registry: &Registry, local_only: bool, ledger: &mut RecoveryLedger<'_>) -> io::Result<()> {
        ledger.refresh()?;
        let (toolchains, other): (Vec<_>, Vec<_>) = ledger
            .latest
            .values()
            .cloned()
            .partition(|event| matches!(event.kind.as_str(), "toolchain-partial" | "toolchain"));
        let other = other
            .into_iter()
            .filter(|event| !local_only || event.git_ref.is_none())
            .collect();
        self.recover_entries(other, registry, ledger)?;
        // Keep partially published imports and their publication intents together.
        let pending: Vec<_> = toolchains
            .into_iter()
            .filter(|event| {
                matches!(event.op, Op::Intent | Op::Removing)
                    || (event.kind == "toolchain-partial" && event.op == Op::Created)
            })
            .collect();
        if !local_only
            && !pending.is_empty()
            && let Some(_toolchain) = self.state.try_toolchain_lock()?
        {
            self.recover_entries(pending, registry, ledger)?;
        }
        for directory in ["state", "state/queue", "state/slots", "state/cards"] {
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
        crate::queue::recover_cancellations(self.state, &mut self.recovery_errors)?;
        crate::queue::recover_released_slots(self.state, &mut self.recovery_errors)?;
        Ok(())
    }

    fn recover_entries(
        &mut self,
        events: Vec<Event>,
        registry: &Registry,
        ledger: &mut RecoveryLedger<'_>,
    ) -> io::Result<()> {
        for mut event in events {
            let kind = &event.kind;
            let id = &event.id;
            #[cfg(target_os = "linux")]
            let _artifact_lock = if matches!(kind.as_str(), "artifact" | "artifact-partial" | "reference")
                && matches!(event.op, Op::Intent | Op::Removing)
            {
                let key = if kind == "artifact-partial" {
                    id.split_once('.')
                        .ok_or_else(|| invalid("invalid artifact partial ID"))?
                        .0
                } else {
                    id
                };
                match self.state.lock(&crate::build::artifact_lock(key)?, Duration::ZERO) {
                    Ok(lock) => Some(lock),
                    Err(error) if error.kind() == io::ErrorKind::TimedOut => continue,
                    Err(error) => return Err(error),
                }
            } else {
                None
            };
            // Recovering a job can finish its run entry from this snapshot.
            if ledger.current_seq(&event)?.is_some_and(|seq| seq != event.seq) {
                continue;
            }
            if event.kind == "wip-ref" && event.op == Op::Removing {
                crate::gc::validate_wip_ref(&event)?;
            }
            if event.kind == "job" {
                if let Err(error) = self.recover_job(&mut event, registry, ledger) {
                    self.recovery_errors.insert(event.id, error);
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
                    if ledger.current_seq(&event)? != Some(event.seq) {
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
                    && (self.work_start_is_live()? || ledger.current_seq(&event)? != Some(event.seq))
                {
                    continue;
                }
                let path = if event.op == Op::Removing && crate::gc::is_path_kind(&event.kind) {
                    crate::gc::checked_path(self.state, &event)?
                } else {
                    self.state.path(path)?
                };
                let exists = path.try_exists()?;
                match event.op {
                    Op::Removing => {
                        if event.kind == "toolchain" {
                            let renamed = crate::gc::toolchain_removed_path(self.state, &path)?;
                            let target = if renamed.try_exists()? { &renamed } else { &path };
                            self.remove_partial("toolchain-partial", target)?;
                        } else {
                            self.remove_partial(&event.kind, &path)?;
                        }
                        event.bytes.get_or_insert(0);
                        self.state.ledger()?.record_removed(&mut event)?;
                    }
                    #[cfg(target_os = "linux")]
                    Op::Intent if event.kind == "reference" && exists => {
                        let path = crate::gc::checked_path(self.state, &event)?;
                        crate::reference_cache::read_entry(self.state, &path)?;
                        event.bytes = Some(directory_size(&path)?);
                        self.state.ledger()?.record(&mut event, Op::Created)?;
                    }
                    Op::Intent if event.kind == "artifact" && exists => {
                        if !path.join("manifest.json").is_file() {
                            return Err(invalid("published artifact has no manifest"));
                        }
                        event.bytes = Some(directory_size(&path)?);
                        self.state.ledger()?.record(&mut event, Op::Created)?;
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
                        self.state.check_removal(&path)?;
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
                if event.kind == "queue-ref" && event.op == Op::Intent {
                    continue;
                }
                let _mirror = self.state.lock("mirror", Duration::from_secs(300))?;
                if ledger.current_seq(&event)? != Some(event.seq) {
                    continue;
                }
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
        if matches!(_kind, "toolchain-partial" | "artifact-partial") {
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
                Ok(_) => {}
                Err(error) if error.kind() == io::ErrorKind::NotFound => {}
                Err(error) if error.kind() == io::ErrorKind::TimedOut => return Ok(true),
                Err(error) => return Err(error),
            }
        }
        Ok(false)
    }

    fn job_is_live(&self, paths: &JobPaths) -> io::Result<bool> {
        job_lock_held(self.state, &paths.job)
    }

    fn recover_job(&self, event: &mut Event, registry: &Registry, ledger: &mut RecoveryLedger<'_>) -> io::Result<()> {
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
        if ledger.current_seq(event)?.is_some_and(|seq| seq != event.seq) {
            return Ok(());
        }
        self.recover_dead_job(event, registry, &paths, 0)
    }

    fn recover_dead_job(
        &self,
        event: &mut Event,
        registry: &Registry,
        paths: &JobPaths,
        retries: u64,
    ) -> io::Result<()> {
        let evidence = classify_dead_job(paths, event)?;
        if let DeadJob::Published(result) = evidence {
            if paths.scratch.try_exists()? && crate::paint::disposition(&step_journal(paths)?)?.is_terminal() {
                self.state.remove(&paths.scratch)?;
            } else if paths.scratch.try_exists()? {
                // The published run is immutable. Journal any Wine retry in
                // the job directory, even when the archived journal exists.
                let journal = paths.job.join("steps.jsonl");
                wine::stop_unfinished(&journal)?;
                recover_wine(self.state, event, paths, &result, &journal)?;
            }
            record_published_run(self.state, paths, &result)?;
            if event.op == Op::Intent {
                return remove_before_start(self.state, event, paths);
            }
            return remove_job(self.state, event, paths);
        }
        if let DeadJob::Archived(record) = evidence {
            return finish_recovered(self.state, event, paths, completed_result(&record)?);
        }
        let record_path = &paths.job.join("job.json");
        if let DeadJob::Live(mut record) = evidence {
            let mut result = match record.completed.clone() {
                Some(result) => result,
                None => {
                    let mut result = result_from_pending(record.spec.clone())?;
                    restore_run_binding(&mut result, &record, paths)?;
                    result
                }
            };
            let steps = steps_for(paths)?;
            stop_job_steps(self.state, record_path, &mut record, &steps)?;
            result.infra_events.extend(record.recovery_events.iter().cloned());
            let hooks = registry.ordered(&record.resources)?;
            if !record.state.starts_with("done:") || !hooks.is_empty() {
                let last = steps
                    .iter()
                    .rev()
                    .find(|step| !step.op.is_note())
                    .map_or("before-start", |step| step.step.as_str());
                event_for(&mut result, "tool-recovered", last, last);
                let mut ctx = RecoveryCtx {
                    state: self.state,
                    paint: registry.paint.as_deref(),
                    paint_retry: retries != 0,
                    quarantine: None,
                };
                let completed_quarantine = result.status == Status::Quarantined && record.completed.is_some();
                if let Some(incident) = crate::host::xid::incident(self.state, &record.spec.job_id)? {
                    if incident.reason != "host-instability" {
                        ctx.quarantine = Some(incident.reason.clone());
                    }
                    if record.completed.is_none() {
                        crate::host::xid::apply(&mut result, incident);
                    }
                }
                if completed_quarantine && ctx.quarantine.is_none() {
                    let reason = result
                        .block
                        .get("run")
                        .and_then(|run| run["quarantine"]["reason"].as_str())
                        .unwrap_or(result.summary.as_str());
                    ctx.quarantine = Some(reason.to_owned());
                }
                for (resource, hook) in hooks {
                    let outcome = hook.recover(&record, resource, &mut ctx)?;
                    if outcome.keep {
                        return keep_paint(self.state, event, retries);
                    }
                    result.infra_events.extend(outcome.infra_events);
                    result.evidence.extend(outcome.evidence);
                    if let Some(reason) = outcome.quarantine {
                        ctx.quarantine = Some(reason);
                    }
                }
                let paint = crate::paint::disposition(&step_journal(paths)?)?;
                if paint.is_terminal() {
                    for item in crate::paint::evidence(&step_journal(paths)?)? {
                        if !result.evidence.iter().any(|existing| existing.path == item.path) {
                            result.evidence.push(item);
                        }
                    }
                }
                if record.completed.is_none() && paint == crate::paint::Disposition::Retained {
                    crate::result::recover_evidence(&paths.run, &mut result.evidence)?;
                }
                let status = if ctx.quarantine.is_some() {
                    Status::Quarantined
                } else {
                    Status::Infra
                };
                let state = record.state.clone();
                if !completed_quarantine {
                    set_completion(&mut record, &mut result, status, "Recovered interrupted job");
                }
                if let Err(error) = result.encode() {
                    record.state = state;
                    // Hooks already released the resources. Preserve the job
                    // and its original journal for status attention.
                    if !record.resources.is_empty() {
                        record.resources.clear();
                        self.state.json(record_path, &record)?;
                    }
                    return Err(error);
                }
                record.resources.clear();
            }
            record.recovery_events.clear();
            record.completed = Some(result.clone());
            self.state.json(record_path, &record)?;
            checkpoint("recovery-done");
            clean_temps(self.state, &paths.job)?;
            clean_temps(self.state, &paths.log)?;
            if event.op == Op::Intent {
                event.bytes = Some(directory_size(&paths.job)?);
                self.state.ledger()?.record(event, Op::Created)?;
            }
            finish_recovered(self.state, event, paths, &result)?;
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
            let pending: Pending = serde_json::from_value(spec)?;
            let mut result = result_from_pending(pending)?;
            // An intent with no directory has no admitted job and normally needs only a failed line.
            // If recovery already wrote a result, replaying this branch leaves that result intact.
            if paths.job.try_exists()? {
                result
                    .infra_events
                    .extend(crate::queue::queued_wait_event(self.state, &event.id)?);
                result.summary = "Recovered job before start".into();
                result.finished_utc = utc_now();
                event_for(&mut result, "tool-recovered", "", "before-start");
                result.encode()?;
                write_result(self.state, paths, &result)?;
            }
            remove_before_start(self.state, event, paths)?;
        } else {
            return Err(io::Error::other(
                "admitted job has no readable live or archived job record",
            ));
        }
        Ok(())
    }
}

enum DeadJob {
    Published(Box<Document>),
    Archived(Box<JobRecord>),
    Live(Box<JobRecord>),
    BeforeStart,
}

fn classify_dead_job(paths: &JobPaths, event: &Event) -> io::Result<DeadJob> {
    if event.path.as_deref() != Some(&paths.job) {
        return Err(io::Error::other("job ledger path mismatch"));
    }
    if let Some(result) = read_json::<Document>(&paths.run.join("result.json"))? {
        if result.job_id != event.id {
            return Err(io::Error::other("published job ID mismatch"));
        }
        result.encode()?;
        return Ok(DeadJob::Published(Box::new(result)));
    }
    if let Some(record) = read_json::<JobRecord>(&paths.log.join("job.json"))? {
        if completed_result(&record)?.job_id != event.id {
            return Err(io::Error::other("archived job ID mismatch"));
        }
        return Ok(DeadJob::Archived(Box::new(record)));
    }
    if let Some(record) = read_json::<JobRecord>(&paths.job.join("job.json"))? {
        if record.state.starts_with("done:") || event.op != Op::Intent {
            return Ok(DeadJob::Live(Box::new(record)));
        }
        if record.state != "admitted" {
            return Err(io::Error::other("uncreated job has a running record"));
        }
    }
    if event.op != Op::Intent {
        return Err(io::Error::other(
            "admitted job has no readable live or archived job record",
        ));
    }
    if steps_for(paths)?.iter().any(|step| !step.op.is_note()) || paths.scratch.try_exists()? {
        return Err(io::Error::other("job record missing after a step was recorded"));
    }
    Ok(DeadJob::BeforeStart)
}

#[derive(Serialize)]
pub struct StatusReport {
    schema: &'static str,
    pub attention: Vec<Attention>,
    exit_code: u8,
}

#[derive(Serialize)]
pub struct Attention {
    pub kind: String,
    pub id: String,
    path: Option<PathBuf>,
    pub reason: &'static str,
    detail: Option<serde_json::Value>,
}

/// Stop Wine for an active job and record the attempt in its live journal.
pub fn stop_job_wine(state: &State, job_id: &str, digest: &str) -> io::Result<WineStop> {
    let paths = JobPaths::new(state, job_id)?;
    stop_wine(state, &paths, digest, job_id, &paths.job.join("steps.jsonl"))
}

impl Attention {
    pub fn message(&self) -> Option<&str> {
        self.detail.as_ref()?.get("message")?.as_str()
    }

    pub fn expired_post(id: String, path: PathBuf, last_error: Option<String>) -> Self {
        Self {
            kind: "post".into(),
            id,
            path: Some(path),
            reason: "post-expired",
            detail: Some(serde_json::json!({ "last_error": last_error })),
        }
    }

    pub(crate) fn internal(kind: &str, id: String, path: PathBuf, error: &dyn std::fmt::Display) -> Self {
        Self {
            kind: kind.into(),
            id,
            path: Some(path),
            reason: "internal",
            detail: Some(serde_json::json!({"message": error.to_string()})),
        }
    }
}

pub fn status(state: &State) -> io::Result<StatusReport> {
    use std::collections::{BTreeMap, BTreeSet};

    let mut created = BTreeSet::new();
    let mut latest = BTreeMap::new();
    let mut toolchain_imports = crate::gc::ToolchainImports::default();
    for event in state.ledger_snapshot()? {
        toolchain_imports.observe(&event);
        if event.kind == "job" && event.op == Op::Created {
            created.insert(event.id.clone());
        }
        latest.insert((event.kind.clone(), event.id.clone()), event);
    }
    let mut attention = crate::queue::state_attention(state)?;
    attention.extend(crate::handoff::state_attention(state)?);
    if let Err(error) = crate::admission::Recent::load(state) {
        attention.push(Attention {
            kind: "state".into(),
            id: "recent-admissions".into(),
            path: Some(crate::admission::RECENT_PATH.into()),
            reason: "internal",
            detail: Some(serde_json::json!({"message": error.to_string()})),
        });
    }
    for event in latest.into_values() {
        let kept = event.op == Op::Failed && event.keep == Some(true);
        let (reason, detail) = if kept {
            (
                "kept",
                if event.kind == "job" {
                    event.detail.as_ref().map(serde_json::to_value).transpose()?
                } else {
                    None
                },
            )
        } else if toolchain_imports.missing_provenance(&event) {
            ("missing import provenance", None)
        } else if event.kind == "job" && matches!(event.op, Op::Intent | Op::Created) {
            let paths = JobPaths::new(state, &event.id)?;
            if !paths.job.is_dir() {
                continue;
            }
            let _lock = match state.lock_existing_path(&paths.job.join("job.lock")) {
                Ok(lock) => Some(lock),
                Err(err) if err.kind() == io::ErrorKind::TimedOut => continue,
                Err(err) if err.kind() == io::ErrorKind::NotFound && created.contains(&event.id) => continue,
                Err(err) if err.kind() == io::ErrorKind::NotFound => None,
                Err(err) => return Err(err),
            };
            let message = match classify_dead_job(&paths, &event) {
                Err(err) => err.to_string(),
                Ok(DeadJob::BeforeStart) if job_id_kind(&event.id) == Some("run") => {
                    "run interrupted before binding was recorded".into()
                }
                Ok(DeadJob::Live(record))
                    if record.spec.kind == "run"
                        && record.completed.is_none()
                        && !paths.job.join("binding.json").try_exists()? =>
                {
                    "run interrupted before binding was recorded".into()
                }
                Ok(evidence)
                    if matches!(evidence, DeadJob::Published(_) | DeadJob::Archived(_))
                        || matches!(&evidence, DeadJob::Live(record) if record.completed.is_some()) =>
                {
                    match state.check_removal(&paths.job) {
                        Err(err) if err.kind() == io::ErrorKind::CrossesDevices => err.to_string(),
                        Err(err) => return Err(err),
                        Ok(()) => continue,
                    }
                }
                Ok(_) => continue,
            };
            ("internal", Some(serde_json::json!({"message": message})))
        } else {
            continue;
        };
        attention.push(Attention {
            kind: event.kind,
            id: event.id,
            path: event.path,
            reason,
            detail,
        });
    }
    attention.sort_by(|left, right| (&left.kind, &left.id).cmp(&(&right.kind, &right.id)));
    Ok(StatusReport {
        schema: "rounds.status/1",
        attention,
        exit_code: 0,
    })
}

#[derive(Serialize)]
#[serde(untagged)]
pub enum ShownResult {
    Complete,
    Pending {
        schema: &'static str,
        job_id: String,
        exit_code: u8,
        state: &'static str,
        queue_position: Option<u64>,
    },
}

pub fn show_result(state: &State, id: &str) -> Result<ShownResult, crate::work::Error> {
    let paths = JobPaths::new(state, id)?;
    let path = paths.run.join("result.json");
    let refuse = |reason| crate::work::Error {
        code: 2,
        reason,
        detail: None,
    };
    let events = state.ledger_snapshot()?;
    if events
        .iter()
        .rev()
        .find(|event| event.kind == "run" && event.id == id)
        .is_some_and(|event| matches!(event.op, Op::Removing | Op::Removed))
    {
        return Err(refuse("removed by gc; see the card comment".into()));
    }
    if path.try_exists()? {
        return Ok(ShownResult::Complete);
    }
    let event = events.iter().rev().find(|event| event.kind == "job" && event.id == id);
    if event.is_some_and(|event| event.op == Op::Failed && event.keep == Some(true)) {
        match state.lock_existing_path(&paths.job.join("job.lock")) {
            Ok(_lock) => {
                if path.try_exists()? {
                    return Ok(ShownResult::Complete);
                }
                let reason = if event
                    .and_then(|event| event.detail.as_ref())
                    .is_some_and(|detail| detail.reason == "paint-retained")
                {
                    "an unresolved paint disposition"
                } else {
                    "a failed Wine stop"
                };
                return Err(refuse(format!("{id} is kept after {reason} (rounds recover --retry)")));
            }
            Err(err) if err.kind() == io::ErrorKind::TimedOut || err.kind() == io::ErrorKind::NotFound => {}
            Err(err) => return Err(err.into()),
        }
    }
    let record = read_json::<JobRecord>(&paths.job.join("job.json"))?;
    if path.try_exists()? {
        return Ok(ShownResult::Complete);
    }
    let pending = if let Some(record) = record {
        if record.state == "admitted" {
            "admitted"
        } else {
            "running"
        }
    } else if state.path(format!("state/queue/{id}.json"))?.try_exists()? {
        "queued"
    } else if event.is_some_and(|event| matches!(event.op, Op::Intent | Op::Created)) {
        "admitted"
    } else if path.try_exists()? {
        return Ok(ShownResult::Complete);
    } else {
        return Err(refuse(format!("unknown job {id}")));
    };
    Ok(ShownResult::Pending {
        schema: "rounds.pending/1",
        job_id: id.into(),
        exit_code: 7,
        state: pending,
        queue_position: None,
    })
}

pub(crate) fn clean_temps(state: &State, path: &Path) -> io::Result<()> {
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

impl<'a> Job<'a> {
    pub(crate) fn admitted_slot_state(&self, slot: &str) -> AdmittedSlotState {
        self.record
            .admitted_slot_states
            .as_ref()
            .and_then(|slots| slots.get(slot).copied())
            .unwrap_or(AdmittedSlotState::NeedsReset)
    }

    /// Authorize an ordinary leased reset. A previously quarantined slot
    /// cannot hold this lease until the coordinator's release audit is durable.
    pub fn audit_slot_reset(&self, slot: &str) -> io::Result<Option<String>> {
        if self.host_interruption_requested()? || self.cancellation_requested()? {
            return Err(io::Error::new(
                io::ErrorKind::PermissionDenied,
                "interrupted slot reset",
            ));
        }
        let release = crate::queue::reset_release_audit(self.state, slot, &self.record.spec.job_id)?;
        let argv = ["child", "reset", slot].map(str::to_owned);
        self.state
            .audit(&self.result.caller, Some(&self.record.spec.job_id), &argv, 0)?;
        Ok(release)
    }

    pub fn slot_journal_since(&self, slot: &str) -> &str {
        self.record
            .resources
            .iter()
            .find(|resource| resource.kind == "slot-lease" && resource.slot == slot)
            .map_or(self.result.started_utc.as_str(), |resource| resource.since_utc.as_str())
    }

    pub fn record_stop_fault(&self, fault: crate::host::xid::StopFault) -> io::Result<()> {
        crate::queue::apply_stop_fault(self.state, &self.record.spec.job_id, fault)
    }

    pub fn record_slot_reset(&mut self, slot: &str) {
        self.reset_slots.insert(slot.into());
    }

    pub(crate) fn completed_slot_reset(&self, slot: &str) -> bool {
        self.reset_slots.contains(slot)
    }

    /// Record the host's exit-2 refusal, which leaves all base slots untouched.
    pub fn record_base_host_refusal(&mut self, reason: &str) {
        self.base_host_refused = true;
        event_for(&mut self.result, "host-command-failed", "base-build", reason);
    }

    pub(crate) fn base_host_refused(&self) -> bool {
        self.base_host_refused
    }

    pub(crate) fn record_final_guest_stop(&mut self) {
        self.final_guest_stopped = true;
    }

    /// Sample the host journal tail and wait for the lease watcher to process it.
    pub fn catch_up_host_journal(&self) -> io::Result<()> {
        self.catch_up_host_journal_until(None)
    }

    /// Catch up within the caller's deadline when one is supplied.
    pub fn catch_up_host_journal_until(&self, deadline: Option<Instant>) -> io::Result<()> {
        if let Some(requests) = &self.journal_requests {
            let (reply, caught_up) = std::sync::mpsc::sync_channel(1);
            let watcher_failed = || io::Error::other("journal watcher failed during catch-up");
            requests.send(reply).map_err(|_| watcher_failed())?;
            if let Some(deadline) = deadline {
                caught_up
                    .recv_timeout(deadline.saturating_duration_since(Instant::now()))
                    .map_err(|error| match error {
                        std::sync::mpsc::RecvTimeoutError::Timeout => io::Error::from(io::ErrorKind::TimedOut),
                        std::sync::mpsc::RecvTimeoutError::Disconnected => watcher_failed(),
                    })?;
            } else {
                caught_up.recv().map_err(|_| watcher_failed())?;
            }
        }
        Ok(())
    }

    pub fn host_interruption_requested(&self) -> io::Result<bool> {
        Ok(crate::host::xid::incident(self.state, &self.record.spec.job_id)?.is_some())
    }

    pub fn cancellation_requested(&self) -> io::Result<bool> {
        self.state.path(self.paths.job.join("cancel"))?.try_exists()
    }

    pub(crate) fn state(&self) -> &'a State {
        self.state
    }

    pub fn scratch(&self) -> &Path {
        &self.paths.scratch
    }

    /// Stop Wine using this job's prefix, toolchain and journal.
    pub fn stop_wine(&mut self) -> io::Result<WineStop> {
        stop_job_wine(self.state, &self.record.spec.job_id, &self.record.spec.inputs.toolchain)
    }

    /// Persist the binding before tests start, so recovery can copy it.
    pub fn record_binding(&mut self, binding: &Binding) -> io::Result<()> {
        if self.result.kind != "run" {
            return Err(invalid("binding requires a run job"));
        }
        let value = serde_json::to_value(binding)?;
        self.state.json(self.paths.job.join("binding.json"), &value)?;
        checkpoint("binding");
        self.result.binding = Some(value);
        Ok(())
    }

    pub fn result_mut(&mut self) -> &mut Document {
        &mut self.result
    }

    pub(crate) fn started(&self) -> Instant {
        self.started
    }

    /// Keep a single durable summary per heavy step for completion or crash recovery.
    pub(crate) fn record_admission_wait(
        &mut self,
        step: &str,
        wait: &crate::admission::AdmissionWait,
    ) -> io::Result<()> {
        let event = wait.event(step)?;
        let events = &mut self.record.recovery_events;
        if let Some(previous) = events
            .iter_mut()
            .find(|event| event.kind == "admission-wait" && event.step == step)
        {
            *previous = event;
        } else {
            events.push(event);
        }
        self.state.json(self.paths.job.join("job.json"), &self.record)
    }

    pub(crate) fn record_build_admission(&self, step: &str, admission: &Admission) -> io::Result<()> {
        append(
            &self.paths.job.join("steps.jsonl"),
            &serde_json::json!({
                "step": step, "op": "admission", "ts": admission.checked_utc, "admission": admission,
            }),
        )
    }

    pub(crate) fn stop_build_wine(&mut self) -> io::Result<()> {
        let report = self.stop_wine()?;
        match report.detail(&self.record.spec.inputs.toolchain, 0) {
            Some(detail) => Err(detail.error()),
            None => Ok(()),
        }
    }

    pub(crate) fn retain_paint(&self) -> io::Result<()> {
        let mut event = Event::path("job", &self.record.spec.job_id, &self.paths.job);
        keep_paint(self.state, &mut event, 0)
    }

    /// Dispatch through the runner while the caller owns this job's slot lease.
    pub fn dispatch_paint(
        &mut self,
        attempt: crate::paint::Attempt,
        runner: &mut dyn crate::paint::Runner,
    ) -> io::Result<crate::paint::DispatchOutcome> {
        if (attempt.wire.is_some() && attempt.custody.lease != self.record.spec.job_id)
            || !self
                .record
                .resources
                .iter()
                .any(|resource| resource.kind == "slot-lease" && resource.slot == attempt.custody.slot)
        {
            return Err(invalid("paint requires the job's slot lease"));
        }
        crate::paint::dispatch(self.state, &self.paths.job.join("steps.jsonl"), attempt, runner)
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

    /// Before starting work on a resolved tree, verify that it survived mirror maintenance.
    pub fn check_tree(&mut self) -> io::Result<bool> {
        if self.tree_checked {
            return Ok(!self
                .result
                .infra_events
                .iter()
                .any(|event| event.kind == "tree-removed"));
        }
        let tree = &self.record.spec.inputs.tree;
        if tree.is_empty() || matches!(self.record.spec.kind.as_str(), "base" | "child" | "self" | "test") {
            self.tree_checked = true;
            return Ok(true);
        }
        self.state.require_job_lock_order()?;
        let started_utc = utc_now();
        let started = Instant::now();
        let journal = self.paths.job.join("steps.jsonl");
        self.record.state = "running:tree-check".into();
        self.state.json(self.paths.job.join("job.json"), &self.record)?;
        let mut entry = Step {
            step: "tree-check".into(),
            op: StepOp::Start,
            ts: started_utc.clone(),
            process: None,
            marker: None,
            exit_code: None,
        };
        append(&journal, &entry)?;
        let missing = crate::work::missing_tree(self.state, tree, self.record.spec.inputs.base_tree.as_deref())?;
        entry.op = StepOp::End;
        entry.ts = utc_now();
        append(&journal, &entry)?;
        if let Some(tree) = missing {
            self.result.infra_events.push(InfraEvent {
                kind: "tree-removed".into(),
                step: "tree-check".into(),
                at_utc: utc_now(),
                detail: serde_json::json!({ "tree": tree }),
                evidence: None,
            });
        }
        self.result.timings.steps.push(StepTiming {
            name: "tree-check".into(),
            started_utc,
            duration_ms: millis(started.elapsed()),
            status: if missing.is_none() { "pass" } else { "infra" }.into(),
        });
        self.tree_checked = true;
        Ok(missing.is_none())
    }

    /// Run one local step after making its process identity durable.
    /// Call check_tree before acquiring mirror or artifact locks.
    pub fn run_step(&mut self, step: &LocalStep, gate: &Path) -> io::Result<StepOutcome> {
        self.run_step_inner(step, gate, None)
    }

    #[cfg(target_os = "linux")]
    pub(crate) fn run_logged_step(
        &mut self,
        step: &LocalStep,
        gate: &Path,
        log: &File,
        input: &Path,
    ) -> io::Result<StepOutcome> {
        self.run_step_inner(step, gate, Some((log, input)))
    }

    fn run_step_inner(
        &mut self,
        step: &LocalStep,
        gate: &Path,
        log: Option<(&File, &Path)>,
    ) -> io::Result<StepOutcome> {
        if self.cancellation_requested()? {
            return Ok(StepOutcome::Cancelled);
        }
        let name = &step.name;
        if self.check_cancel(name)? {
            return Ok(StepOutcome::Cancelled);
        }
        if !self.check_tree()? {
            return Ok(StepOutcome::TreeRemoved);
        }
        let started_utc = utc_now();
        let started = Instant::now();
        self.record.state = format!("running:{name}");
        self.state.json(self.paths.job.join("job.json"), &self.record)?;
        checkpoint("running");
        let scratch = self.state.path(&self.paths.scratch)?;
        if !step.program.is_absolute() || !gate.is_absolute() {
            return Err(invalid("step program and gate must be absolute"));
        }
        let home = step
            .env
            .iter()
            .rev()
            .find(|(key, _)| key == "HOME")
            .map_or_else(|| scratch.join("home"), |(_, path)| PathBuf::from(path));
        let home = self.state.path(home)?;
        if !home.starts_with(&scratch) {
            return Err(invalid("step HOME must be inside job scratch"));
        }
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
        if steps
            .iter()
            .rev()
            .find(|step| !step.op.is_note())
            .is_some_and(|step| step.op != StepOp::End)
        {
            return Err(io::Error::other("previous step has no durable end"));
        }
        let index = steps.iter().filter(|s| s.op == StepOp::Spawning).count();
        let marker = format!("{}:{index}", self.record.spec.job_id);
        append(
            &journal,
            &Step {
                exit_code: None,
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
        if gate == Path::new("/bin/bash") {
            // The test substitute executes on its main thread, like the CLI gate.
            command
                .args([
                    "-c",
                    r#"IFS= read -r -N 1 gate && [[ $gate == 1 ]] && exec "$@""#,
                    "test-step-gate",
                ])
                .arg(&step.program)
                .args(&step.args);
        } else {
            command.arg(STEP_GATE).arg(&step.program).args(&step.args);
        }
        if step.wine {
            command.env("WINEPREFIX", wine);
        } else {
            command.env_remove("WINEPREFIX");
        }
        if let Some((log, input)) = log {
            command.stdout(log.try_clone()?).stderr(log.try_clone()?);
            command.env("ROUNDS_STEP_STDIN", self.state.path(input)?);
        }
        command
            .env("ROUNDS_STEP", &marker)
            .env("HOME", home)
            .env("TMPDIR", &temp)
            .env("TMP", &temp)
            .env("TEMP", &temp)
            .env("CARGO_HOME", cargo)
            .env("CARGO_TARGET_DIR", target)
            .env("LC_ALL", "C")
            .env("TZ", "UTC");
        if log.is_some() {
            command.envs(step.env.iter().map(|(key, value)| (key, value)));
        }
        let mut child = command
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
                    exit_code: None,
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
                    while group_members(Path::new("/proc"), pid)?.len() < 3 && start.elapsed() < Duration::from_secs(3)
                    {
                        std::thread::sleep(POLL);
                    }
                    if group_members(Path::new("/proc"), pid)?.len() < 3 {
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
                exit_code: None,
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
            StepOutcome::Cancelled | StepOutcome::TreeRemoved => "infra",
            StepOutcome::Timeout => {
                event_for(&mut self.result, "timeout", name, "step deadline exceeded");
                if log.is_none() && step.failure == Status::Fail {
                    "fail"
                } else {
                    "infra"
                }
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
        if self.check_cancel(name)? {
            return Ok(StepOutcome::Cancelled);
        }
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
                    if !matches!(&usage, Ok((bytes, free)) if *bytes <= self.disk_limit && *free >= 100 * GIB) {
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
        let bytes = allocated_size([&self.paths.job, &self.paths.run])?;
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
                if bytes > self.disk_limit || free_bytes < 100 * GIB {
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

    /// One heavy-step admission attempt for this job.
    pub fn check_admission(&mut self, step: &str, planned: Bounds) -> io::Result<crate::admission::Decision> {
        self.check_admission_until(step, planned, || Ok(Duration::MAX))
    }

    /// Poll the caller for the remaining budget or an interruption during admission.
    pub fn check_admission_until(
        &mut self,
        step: &str,
        planned: Bounds,
        remaining: impl Fn() -> io::Result<Duration>,
    ) -> io::Result<crate::admission::Decision> {
        if self.check_cancel(step)? {
            return Ok(crate::admission::Decision::Cancelled);
        }
        let check = || {
            crate::admission::check_until(
                self.state,
                &self.record.spec.job_id,
                step,
                planned,
                self.record.spec.kind == "gate",
                &remaining,
            )
        };
        #[cfg(not(test))]
        let decision = check()?;
        #[cfg(test)]
        let decision = match tests::ADMISSION_DECISION.take() {
            Some(decision) => decision,
            None => check()?,
        };
        if self.check_cancel(step)? {
            return Ok(crate::admission::Decision::Cancelled);
        }
        if matches!(decision, crate::admission::Decision::Wait("disk")) {
            let (bytes, free_bytes) = self.disk_usage()?;
            return Ok(crate::admission::Decision::DiskLimit { bytes, free_bytes });
        }
        if let crate::admission::Decision::Admitted(admission) = &decision {
            append(
                &self.paths.job.join("steps.jsonl"),
                &serde_json::json!({
                    "step": step,
                    "op": StepOp::Admission,
                    "ts": admission.checked_utc,
                    "admission": admission,
                }),
            )?;
        }
        Ok(decision)
    }

    /// Check at step boundaries and before retrying a heavy-step admission.
    pub fn check_cancel(&mut self, step: &str) -> io::Result<bool> {
        let cancelled = self.cancellation_requested()?;
        if cancelled && !self.result.infra_events.iter().any(|event| event.kind == "cancelled") {
            event_for(&mut self.result, "cancelled", step, "cancel marker");
        }
        Ok(cancelled)
    }

    pub fn finish(self, status: Status, summary: &str) -> io::Result<Document> {
        self.finish_live(status, summary, |_| {}, None::<fn(Option<&Document>) -> io::Result<()>>)
    }

    /// Retire the slots under scheduler. A published result supplies the normal
    /// release decision. A finish error calls the same hook without a result.
    pub(crate) fn finish_with_release(
        self,
        status: Status,
        summary: &str,
        published: impl FnOnce(&Document),
        release: impl FnMut(Option<&Document>) -> io::Result<()>,
    ) -> io::Result<Document> {
        self.finish_live(status, summary, published, Some(release))
    }

    fn finish_live(
        mut self,
        status: Status,
        summary: &str,
        after_publish: impl FnOnce(&Document),
        mut release: Option<impl FnMut(Option<&Document>) -> io::Result<()>>,
    ) -> io::Result<Document> {
        let mut scheduler = None;
        let mut event = Event::path("job", &self.record.spec.job_id, &self.paths.job);
        let prepared = (|| {
            self.commit_completion(status, summary, &mut scheduler)?;
            let published = publish_finished(self.state, &mut event, &self.paths, &self.result, false)
                .map_err(finish_mount_error)?;
            after_publish(&published);
            checkpoint("end-5-wait");
            scheduler = Some(end_scheduler(self.state, || Ok(()))?);
            if let Some(release) = &mut release {
                release(Some(&published))?;
            }
            Ok(())
        })();
        if let Err(error) = prepared {
            if let Some(release) = &mut release {
                if scheduler.is_none() {
                    scheduler = Some(end_scheduler(self.state, || Ok(()))?);
                }
                if let Err(slot_error) = release(None) {
                    let status = if self.result.status == Status::Quarantined {
                        self.result.status
                    } else {
                        status
                    };
                    self.preserve_quarantine_for_recovery(status)?;
                    return Err(slot_error);
                }
                drop(scheduler);
            }
            return Err(error);
        }
        checkpoint("end-5-locked");
        remove_job(self.state, &mut event, &self.paths).map_err(finish_mount_error)?;
        Ok(self.result)
    }

    fn preserve_quarantine_for_recovery(&mut self, status: Status) -> io::Result<()> {
        // After publication or archival, recovery already has the quarantined
        // completion. An encode failure can leave only the recorded run evidence.
        if status != Status::Quarantined || self.record.completed.is_some() {
            return Ok(());
        }
        let mut result = result_from_pending(self.record.spec.clone())?;
        restore_run_binding(&mut result, &self.record, &self.paths)?;
        if let Some(quarantine) = self.result.block.get("run").and_then(|run| run.get("quarantine"))
            && let Some(run) = result.block.get_mut("run")
        {
            run["quarantine"] = quarantine.clone();
            if let Some(path) = quarantine["journal"].as_str() {
                result
                    .evidence
                    .extend(self.result.evidence.iter().filter(|row| row.path == path).cloned());
            }
        }
        set_completion(
            &mut self.record,
            &mut result,
            Status::Quarantined,
            "Quarantined run failed to finish",
        );
        result.encode()?;
        self.record.completed = Some(result);
        self.state.json(self.paths.job.join("job.json"), &self.record)
    }

    fn commit_completion(
        &mut self,
        status: Status,
        summary: &str,
        scheduler: &mut Option<crate::state::StateLock>,
    ) -> io::Result<()> {
        self.state.require_job_lock_order()?;
        if !self.record.resources.is_empty() {
            return Err(io::Error::other("job has unreleased resources"));
        }
        let steps = steps_for(&self.paths)?;
        stop_job_steps(self.state, &self.paths.job.join("job.json"), &mut self.record, &steps)?;
        self.record.state = "finishing".into();
        self.state.json(self.paths.job.join("job.json"), &self.record)?;
        checkpoint("finishing");
        self.result.infra_events.append(&mut self.record.recovery_events);
        checkpoint("end-1-wait");
        let journal = self.paths.job.join("steps.jsonl");
        *scheduler = Some(end_scheduler(self.state, || {
            append(
                &journal,
                &Step {
                    step: "end-1-scheduler".into(),
                    op: StepOp::Retry,
                    ts: utc_now(),
                    process: None,
                    marker: None,
                    exit_code: None,
                },
            )
        })?);
        let incident = crate::host::xid::incident(self.state, &self.record.spec.job_id)?;
        let (status, summary) = match &incident {
            Some(incident) => {
                // Consume only under scheduler, alongside the terminal job record.
                let host_status = crate::host::xid::apply(&mut self.result, incident.clone());
                if host_status == Status::Quarantined {
                    if self.final_guest_stopped {
                        crate::host::xid::note(
                            &mut self.result,
                            "runner-lost",
                            "Xid detected after final guest stop boundary; host evidence only for this incident",
                            Some(incident.journal.path.clone()),
                        );
                    }
                    self.record.xid = Some(serde_json::json!({
                        "xid": incident.xid, "pid": incident.pid, "mdev": incident.mdev,
                        "journal": incident.journal.path,
                    }));
                }
                if status == Status::Quarantined && host_status != Status::Quarantined {
                    (status, summary)
                } else {
                    (host_status, incident.reason.as_str())
                }
            }
            None => (status, summary),
        };
        if self.state.path(self.paths.job.join("xid-known"))?.try_exists()? {
            crate::host::xid::note(
                &mut self.result,
                "xid-known",
                "guest VGX version is already initialized",
                None,
            );
        }
        let cancelled = self.check_cancel("end-1")?;
        checkpoint("end-1-checked");
        let verdict = if self.result.kind == "run" {
            self.result.run_block()?.verdict_status()
        } else {
            status
        };
        let (status, summary) = self.result.completion_status(verdict, status, summary)?;
        let (status, summary) = if self
            .result
            .infra_events
            .iter()
            .any(|event| event.kind == "tree-removed")
            && status != Status::Quarantined
        {
            (Status::Infra, "Resolved tree was removed")
        } else if cancelled && matches!(status, Status::Pass | Status::Fail | Status::Invalid) {
            (Status::Infra, "Job cancelled")
        } else {
            (status, summary)
        };
        set_completion(&mut self.record, &mut self.result, status, summary);
        self.result.timings.total_ms = millis(self.started.elapsed());
        self.result.encode()?;
        self.record.completed = Some(self.result.clone());
        if let Err(error) = self.state.json(self.paths.job.join("job.json"), &self.record) {
            self.record.completed = None;
            return Err(error);
        }
        checkpoint("end-1-written");
        drop(scheduler.take());
        checkpoint("done");
        Ok(())
    }
}

pub struct LocalStep {
    pub wine: bool,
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
    Cancelled,
    TreeRemoved,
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
    let input = match std::env::var_os("ROUNDS_STEP_STDIN").map(File::open).transpose() {
        Ok(input) => input.map_or_else(Stdio::null, Stdio::from),
        Err(error) => return error,
    };
    Command::new(program)
        .args(args)
        .env_remove("ROUNDS_STEP_STDIN")
        .stdin(input)
        .exec()
}

pub(crate) fn directory_size(path: &Path) -> io::Result<u64> {
    tree_size(path, fs::Metadata::len)
}

fn tree_size(path: &Path, size_of: fn(&fs::Metadata) -> u64) -> io::Result<u64> {
    let metadata = match fs::symlink_metadata(path) {
        Ok(metadata) => metadata,
        Err(error) if vanished(&error) => return Ok(0),
        Err(error) => return Err(error),
    };
    let mut size = size_of(&metadata);
    if metadata.is_dir() {
        let entries = match fs::read_dir(path) {
            Ok(entries) => entries,
            Err(error) if vanished(&error) => return Ok(0),
            Err(error) => return Err(error),
        };
        for entry in entries {
            match entry {
                Ok(entry) => size = size.saturating_add(tree_size(&entry.path(), size_of)?),
                Err(error) if vanished(&error) => {}
                Err(error) => return Err(error),
            }
        }
    }
    Ok(size)
}

fn allocated_size<'a>(paths: impl IntoIterator<Item = &'a PathBuf>) -> io::Result<u64> {
    fn walk(path: &Path, seen: &mut std::collections::HashSet<(u64, u64)>) -> io::Result<u64> {
        let metadata = match fs::symlink_metadata(path) {
            Ok(metadata) => metadata,
            Err(error) if vanished(&error) => return Ok(0),
            Err(error) => return Err(error),
        };
        if !seen.insert((metadata.dev(), metadata.ino())) {
            return Ok(0);
        }
        let mut size = metadata.blocks().saturating_mul(512);
        if metadata.is_dir() {
            let entries = match fs::read_dir(path) {
                Ok(entries) => entries,
                Err(error) if vanished(&error) => return Ok(0),
                Err(error) => return Err(error),
            };
            for entry in entries {
                match entry {
                    Ok(entry) => size = size.saturating_add(walk(&entry.path(), seen)?),
                    Err(error) if vanished(&error) => {}
                    Err(error) => return Err(error),
                }
            }
        }
        Ok(size)
    }

    let mut seen = std::collections::HashSet::new();
    paths.into_iter().try_fold(0_u64, |total, path| {
        walk(path, &mut seen).map(|size| total.saturating_add(size))
    })
}

fn vanished(error: &io::Error) -> bool {
    matches!(error.kind(), io::ErrorKind::NotFound | io::ErrorKind::NotADirectory)
}

pub(crate) struct ProcStat {
    flags: u64,
    pub(crate) pid: i32,
    comm: String,
    pub(crate) pgid: i32,
    pub(crate) zombie: bool,
    pub(crate) starttime: u64,
}

pub(crate) fn proc_stat(pid: i32) -> io::Result<Option<ProcStat>> {
    proc_stat_at(Path::new("/proc"), pid)
}

fn proc_stat_at(proc_root: &Path, pid: i32) -> io::Result<Option<ProcStat>> {
    let stat = match fs::read(proc_root.join(format!("{pid}/stat"))) {
        Ok(stat) => stat,
        Err(error) if vanished(&error) || error.raw_os_error() == Some(libc::ESRCH) => return Ok(None),
        Err(error) => return Err(error),
    };
    let stat = String::from_utf8_lossy(&stat);
    let parsed = (|| {
        let (name, fields) = stat.rsplit_once(") ")?;
        let (_, comm) = name.split_once(" (")?;
        let mut fields = fields.split_whitespace();
        let zombie = fields.next()? == "Z";
        let pgid = fields.nth(1)?.parse().ok()?;
        let flags = fields.nth(3)?.parse().ok()?;
        let starttime = fields.nth(12)?.parse().ok()?;
        Some(ProcStat {
            flags,
            pid,
            comm: comm.into(),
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
    processes_at(Path::new("/proc"))
}

fn processes_at(proc_root: &Path) -> io::Result<Vec<ProcStat>> {
    let mut processes = Vec::new();
    for entry in fs::read_dir(proc_root)? {
        let entry = entry?;
        if let Some(pid) = entry.file_name().to_str().and_then(|name| name.parse::<i32>().ok())
            && let Some(stat) = proc_stat_at(proc_root, pid)?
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

fn group_members(proc_root: &Path, pgid: i32) -> io::Result<Vec<ProcStat>> {
    Ok(processes_at(proc_root)?
        .into_iter()
        .filter(|stat| stat.pgid == pgid)
        .collect())
}

fn group_is_empty(proc_root: &Path, members: &[ProcStat]) -> io::Result<bool> {
    for member in members {
        if !member.zombie || !zombie_exited(proc_root, member.pid)? {
            return Ok(false);
        }
    }
    Ok(true)
}

fn zombie_exited(proc_root: &Path, pid: i32) -> io::Result<bool> {
    match fs::read_dir(proc_root.join(format!("{pid}/task"))) {
        Ok(mut tasks) => {
            if tasks.nth(1).transpose()?.is_some() {
                return Ok(false);
            }
        }
        Err(error) if vanished(&error) => return Ok(true),
        Err(error) => return Err(error),
    }
    // A worker can become the leader between the group scan and the task count.
    Ok(proc_stat_at(proc_root, pid)?.is_none_or(|stat| stat.zombie))
}

fn wait_empty(pgid: i32) -> io::Result<Vec<i32>> {
    let start = Instant::now();
    loop {
        let members = group_members(Path::new("/proc"), pgid)?;
        if group_is_empty(Path::new("/proc"), &members)? {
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
            if group_is_empty(Path::new("/proc"), &group_members(Path::new("/proc"), pgid)?)? {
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
    recorded_group_at(Path::new("/proc"), process, marker)
}

fn recorded_group_at(proc_root: &Path, process: &Process, marker: Option<&str>) -> io::Result<Option<i32>> {
    if process.pid != process.pgid || process.pgid <= 1 {
        return Err(io::Error::other("invalid recorded process group"));
    }
    let members = group_members(proc_root, process.pgid)?;
    if group_is_empty(proc_root, &members)? {
        return Ok(None);
    }
    if let Some(leader) = proc_stat_at(proc_root, process.pid)? {
        return Ok((leader.starttime == process.starttime && !members.is_empty()).then_some(process.pgid));
    }
    if let Some(marker) = marker
        && marked_groups_at(proc_root, marker)?.contains(&process.pgid)
    {
        return Ok(Some(process.pgid));
    }
    let members: Vec<_> = group_members(proc_root, process.pgid)?
        .into_iter()
        .filter(|member| !member.zombie)
        .map(|member| {
            let cmdline = fs::read(proc_root.join(format!("{}/cmdline", member.pid)))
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
    marked_groups_at(Path::new("/proc"), marker)
}

fn marked_groups_at(proc_root: &Path, marker: &str) -> io::Result<std::collections::BTreeSet<i32>> {
    let own_pid = i32::try_from(std::process::id()).map_err(io::Error::other)?;
    let own_group = proc_stat_at(proc_root, own_pid)?
        .ok_or_else(|| io::Error::other("missing tool process"))?
        .pgid;
    let marker = format!("ROUNDS_STEP={marker}");
    let mut groups = std::collections::BTreeSet::new();
    for stat in processes_at(proc_root)? {
        if stat.zombie || stat.pgid <= 1 || stat.pgid == own_group {
            continue;
        }
        match fs::read(proc_root.join(format!("{}/environ", stat.pid))) {
            Ok(env) if env.split(|byte| *byte == 0).any(|entry| entry == marker.as_bytes()) => {
                if proc_stat_at(proc_root, stat.pid)?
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
        if step.step == "paint" {
            // Paint is a guest action. The slot hook owns its recovery.
            continue;
        }
        match step.op {
            StepOp::End => {
                active.remove(&step.step);
            }
            StepOp::Spawning | StepOp::Start => {
                active.insert(&step.step, step);
            }
            StepOp::Retry | StepOp::Admission | StepOp::Retained => {}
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
    result.exit_code = result.completion_exit_code(status);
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

fn result_from_pending(spec: Pending) -> io::Result<Document> {
    let admission = spec
        .admission
        .clone()
        .ok_or_else(|| invalid("admitted job has no admission block"))?;
    let mut result = spec.result(admission);
    result.initialize_unbound_run()?;
    Ok(result)
}

pub(crate) fn read_json<T: serde::de::DeserializeOwned>(path: &Path) -> io::Result<Option<T>> {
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
        let bytes = document.encode()?;
        if let Some(bad) = document.verify_evidence(&paths.run).first() {
            return Err(invalid(format!("result evidence failed verification: {}", bad.path)));
        }
        // A restart may retire this job as soon as the result exists. Make
        // its retry record durable first, using exactly the bytes to be posted.
        if document.kind == "run"
            && document.request["no_post"] != true
            && let Some(card) = document.caller.card
        {
            state.json(
                format!("state/posts/{}.json", document.job_id),
                &crate::board::PostRecord::pending(document, card, &bytes),
            )?;
        }
        state.write(paths.run.join("result.json"), &bytes)?;
    }
    checkpoint("result-published");
    record_published_run(state, paths, document)
}

fn finish_mount_error(error: io::Error) -> io::Error {
    if error.kind() == io::ErrorKind::CrossesDevices {
        // A mount that prevents archival or removal needs operator attention.
        io::Error::other(error)
    } else {
        error
    }
}

fn finish_recovered(state: &State, event: &mut Event, paths: &JobPaths, document: &Document) -> io::Result<()> {
    publish_finished(state, event, paths, document, true)?;
    remove_job(state, event, paths)
}

fn publish_finished(
    state: &State,
    event: &mut Event,
    paths: &JobPaths,
    document: &Document,
    recovery: bool,
) -> io::Result<Document> {
    run_intent(state, paths, document)?;
    checkpoint("run-intent");
    fs::create_dir_all(&paths.log)?;
    for name in ["steps.jsonl", "job.json"] {
        let source = state.path(paths.job.join(name))?;
        let destination = state.path(paths.log.join(name))?;
        if source.try_exists()? && !(recovery && name == "steps.jsonl" && destination.try_exists()?) {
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
    if recovery && crate::paint::disposition(&step_journal(paths)?)?.is_terminal() {
        state.remove(&paths.scratch)?;
        checkpoint("scratch-removed");
    } else if recovery {
        let journal = step_journal(paths)?;
        wine::stop_unfinished(&journal)?;
        recover_wine(state, event, paths, result, &journal)?;
    } else {
        cleanup_scratch(state, paths, result, &paths.log.join("steps.jsonl"))?;
    }
    clean_temps(state, &paths.run)?;
    write_result(state, paths, result)?;
    checkpoint("result");
    Ok(result.clone())
}

fn end_scheduler(state: &State, mut retry: impl FnMut() -> io::Result<()>) -> io::Result<crate::state::StateLock> {
    state.require_job_lock_order()?;
    let wait = LOCK_WAIT;
    #[cfg(test)]
    let wait = if std::env::var_os("ROUNDS_TEST_SHORT_END_WAIT").is_some() {
        Duration::from_millis(100)
    } else {
        wait
    };
    loop {
        match state.lock("scheduler", wait) {
            Err(error) if error.kind() == io::ErrorKind::TimedOut => retry()?,
            acquired => return acquired,
        }
    }
}

fn restore_run_binding(result: &mut Document, record: &JobRecord, paths: &JobPaths) -> io::Result<()> {
    let slot = record
        .admitted_slot_states
        .as_ref()
        .and_then(|slots| slots.keys().next().cloned())
        .or_else(|| record.resources.first().map(|resource| resource.slot.clone()))
        .or_else(|| record.spec.request["slot"].as_str().map(str::to_owned));
    let Some(binding) = read_json::<Binding>(&paths.job.join("binding.json"))? else {
        if let Some(slot) = &slot {
            set_unbound_run_slot(result, slot);
        }
        return Ok(());
    };
    let run = RunBlock {
        slot: slot.ok_or_else(|| invalid("bound run has no recorded slot"))?,
        base_id: binding.base_id.clone(),
        snapshot: None,
        cold: result.request["cold"].as_bool().unwrap_or_default(),
        tests: vec![],
        collectors: vec![],
        ring_log: None,
        batch: None,
        quarantine: None,
    };
    result.binding = Some(serde_json::to_value(binding)?);
    result.block.insert("run".into(), serde_json::to_value(run)?);
    Ok(())
}

/// An unpinned queued run has no request slot and no Edi admission; its
/// unbound run block names the slot leased at admission.
fn set_unbound_run_slot(result: &mut Document, slot: &str) {
    if result.binding.is_none()
        && let Some(run) = result.block.get_mut("run")
        && run.get("slot").is_some_and(|value| value == "")
    {
        run["slot"] = slot.into();
    }
}

fn completed_result(record: &JobRecord) -> io::Result<&Document> {
    record
        .completed
        .as_ref()
        .filter(|_| record.state.starts_with("done:"))
        .ok_or_else(|| io::Error::other("archived job record is incomplete"))
}

fn recover_wine(
    state: &State,
    event: &mut Event,
    paths: &JobPaths,
    result: &Document,
    journal: &Path,
) -> io::Result<()> {
    let digest = &result.inputs.toolchain;
    let report = stop_wine(state, paths, digest, &result.job_id, journal)?;
    if let Some(detail) = report.detail(digest, 0) {
        event.keep = Some(true);
        let error = detail.error();
        event.detail = Some(detail);
        state.ledger()?.record(event, Op::Failed)?;
        return Err(error);
    }
    checkpoint("wine-stopped");
    state.remove(&paths.scratch)?;
    checkpoint("scratch-removed");
    Ok(())
}

/// §4.0 error document for a job whose final Wine stop did not succeed.
#[derive(Debug, Serialize)]
pub struct WineStopError {
    schema: &'static str,
    exit_code: u8,
    name: &'static str,
    reason: String,
    usage: Option<()>,
    job_id: String,
    detail: Option<()>,
}

impl std::fmt::Display for WineStopError {
    fn fmt(&self, formatter: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        formatter.write_str(&self.reason)
    }
}

impl std::error::Error for WineStopError {}

fn cleanup_scratch(state: &State, paths: &JobPaths, result: &Document, journal: &Path) -> io::Result<()> {
    let report = stop_wine(state, paths, &result.inputs.toolchain, &result.job_id, journal)?;
    if let Some(detail) = report.detail(&result.inputs.toolchain, 0) {
        return Err(io::Error::other(WineStopError {
            schema: "rounds.error/1",
            exit_code: 70,
            name: "internal",
            reason: detail.error().to_string(),
            usage: None,
            job_id: result.job_id.clone(),
            detail: None,
        }));
    }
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
    state.check_removal(&paths.job)?;
    let bytes = directory_size(&paths.job)?;
    if event.op != Op::Removing {
        state.ledger()?.record(event, Op::Removing)?;
    }
    checkpoint("removing");
    state.remove(&paths.job)?;
    #[cfg(target_os = "linux")]
    let _ = crate::queue::retirement::notify(state);
    checkpoint("job-removed");
    event.bytes = Some(bytes);
    state.ledger()?.record_removed(event)
}

#[cfg(test)]
type CheckpointHook = (String, Box<dyn FnOnce()>);

#[cfg(test)]
thread_local! {
    pub(crate) static CHECKPOINT_HOOK: std::cell::RefCell<Option<CheckpointHook>> =
        const { std::cell::RefCell::new(None) };
}

#[inline]
pub(crate) fn checkpoint(_stage: &str) {
    #[cfg(test)]
    {
        let matches_hook = CHECKPOINT_HOOK.with_borrow(|hook| hook.as_ref().is_some_and(|(stage, _)| stage == _stage));
        if matches_hook {
            let (_, hook) = CHECKPOINT_HOOK.take().unwrap();
            hook();
            return;
        }
        let first = std::env::var("ROUNDS_TEST_CHECKPOINT").as_deref() == Ok(_stage);
        let second = std::env::var("ROUNDS_TEST_SECOND_CHECKPOINT").as_deref() == Ok(_stage);
        if first || second {
            let marker = PathBuf::from(std::env::var_os("ROUNDS_TEST_MARKER").unwrap());
            let (marker, resume) = if second {
                (
                    marker.with_extension("second"),
                    Some(marker.with_extension("second-resume")),
                )
            } else {
                (marker, std::env::var_os("ROUNDS_TEST_RESUME").map(PathBuf::from))
            };
            fs::write(marker, _stage).unwrap();
            while !resume.as_deref().is_some_and(Path::exists) {
                std::thread::sleep(Duration::from_millis(10));
            }
        }
    }
}

#[cfg(test)]
pub(crate) mod tests;

#[derive(Debug, Serialize)]
pub struct RecoverRetry {
    schema: &'static str,
    job_id: String,
    pub outcome: &'static str,
    case: u8,
    #[serde(skip_serializing_if = "Option::is_none")]
    wine_stop: Option<WineStop>,
    result: Option<RetryResult>,
    retries: u64,
    pub exit_code: u8,
}

#[derive(Debug, Serialize)]
struct RetryResult {
    path: PathBuf,
    sha256: String,
}

fn keep_paint(state: &State, event: &mut Event, retries: u64) -> io::Result<()> {
    event.keep = Some(true);
    event.detail = Some(WineStopDetail {
        reason: "paint-retained".into(),
        cause: "paint-retained".into(),
        digest: String::new(),
        processes: Vec::new(),
        message: "Paint disposition is unresolved".into(),
        retries,
    });
    state.ledger()?.record(event, Op::Failed)
}

pub(crate) fn paint_journal(state: &State, id: &str) -> io::Result<PathBuf> {
    step_journal(&JobPaths::new(state, id)?)
}

pub(crate) fn paint_disposition(state: &State, id: &str) -> io::Result<crate::paint::Disposition> {
    crate::paint::disposition(&paint_journal(state, id)?)
}

pub fn recover_retry(
    state: &State,
    caller: &crate::result::Caller,
    id: &str,
) -> Result<RecoverRetry, crate::work::Error> {
    use crate::result::Role;
    use crate::work::Error;

    let error = |code, reason: String| Error {
        code,
        reason,
        detail: None,
    };
    if job_id_kind(id).is_none() {
        return Err(error(64, "invalid job ID".into()));
    }
    if !matches!(caller.role, Role::Coordinator | Role::Owner) {
        return Err(error(2, "role may not call recover --retry".into()));
    }
    let scheduler = state.scheduler()?;
    let paths = JobPaths::new(state, id)?;
    let (mut event, pending) = {
        let ledger = state.ledger()?;
        let entries = || {
            ledger
                .events()
                .iter()
                .rev()
                .filter(|event| event.kind == "job" && event.id == id)
        };
        let event = entries()
            .next()
            .filter(|event| {
                event.op == Op::Failed
                    && event.keep == Some(true)
                    && event
                        .detail
                        .as_ref()
                        .is_some_and(|detail| matches!(detail.reason.as_str(), "paint-retained" | "wine-stop"))
            })
            .cloned()
            .ok_or_else(|| error(2, format!("{id} is not a job kept after a failed Wine stop")))?;
        let pending = entries()
            .find(|event| event.op == Op::Intent)
            .and_then(|event| event.spec.clone());
        (event, pending)
    };
    if !paths.job.try_exists()? {
        return Err(error(2, format!("tmp/jobs/{id} is missing")));
    }
    let _job_lock = match state.lock_existing_path(&paths.job.join("job.lock")) {
        Ok(lock) => Some(lock),
        Err(err) if err.kind() == io::ErrorKind::NotFound => None,
        Err(err) if err.kind() == io::ErrorKind::TimedOut => return Err(error(2, "job lock held".into())),
        Err(err) => return Err(err.into()),
    };
    let detail = event.detail.as_ref().expect("eligible event has detail");
    if detail.reason == "paint-retained" {
        if _job_lock.is_none() {
            return Err(error(2, "kept paint job lock is missing".into()));
        }
        if event.path.as_deref() != Some(&paths.job) {
            return Err(error(70, "job ledger path mismatch".into()));
        }
        let retries = detail
            .retries
            .checked_add(1)
            .ok_or_else(|| error(70, "paint retries overflow".into()))?;
        if let Some(record) = read_json::<JobRecord>(&paths.job.join("job.json"))? {
            for resource in record.resources.iter().filter(|resource| resource.kind == "slot-lease") {
                let _probe = state
                    .lock(&format!("slot-{}", resource.slot), Duration::ZERO)
                    .map_err(|err| {
                        error(
                            if err.kind() == io::ErrorKind::TimedOut { 2 } else { 70 },
                            err.to_string(),
                        )
                    })?;
            }
        }
        scheduler
            .recover_dead_job(&mut event, &state.recovery, &paths, retries)
            .map_err(|err| {
                error(
                    if err.kind() == io::ErrorKind::TimedOut { 2 } else { 70 },
                    err.to_string(),
                )
            })?;
        let path = paths.run.join("result.json");
        let kept = event.op == Op::Failed;
        let result = if kept {
            None
        } else {
            Some(RetryResult {
                sha256: crate::sha256_file(&path)?,
                path,
            })
        };
        return Ok(RecoverRetry {
            schema: "rounds.recover/1",
            job_id: id.into(),
            outcome: if kept { "kept" } else { "released" },
            case: 4,
            wine_stop: None,
            result,
            retries,
            exit_code: if kept { 4 } else { 0 },
        });
    }
    let run = || -> io::Result<RecoverRetry> {
        if event.path.as_deref() != Some(&paths.job) {
            return Err(invalid("job ledger path mismatch"));
        }
        let path = paths.run.join("result.json");
        let (case, document) = if let Some(result) = read_json::<Document>(&path)? {
            (1, result)
        } else {
            let record = read_json::<JobRecord>(&paths.log.join("job.json"))?
                .ok_or_else(|| invalid("archived job record missing"))?;
            (2, completed_result(&record)?.clone())
        };
        if document.job_id != id {
            return Err(invalid("completed job ID mismatch"));
        }
        document.encode()?;
        let pending: Pending = serde_json::from_value(pending.ok_or_else(|| invalid("job intent has no spec"))?)?;
        if pending.job_id != id {
            return Err(invalid("pending job ID mismatch"));
        }
        let digest = &pending.inputs.toolchain;
        let journal = if case == 1 {
            paths.job.join("steps.jsonl")
        } else {
            step_journal(&paths)?
        };
        wine::stop_unfinished(&journal)?;
        let report = wine::attempt(state, &paths, digest, id, &journal, wine::RETRY_STEP)?;
        let retries = event.detail.as_ref().expect("eligible event has detail").retries;
        let mut output = RecoverRetry {
            schema: "rounds.recover/1",
            job_id: id.into(),
            outcome: "released",
            case,
            wine_stop: None,
            result: None,
            retries,
            exit_code: 0,
        };
        if report.cause.is_some() {
            output.retries = retries.checked_add(1).ok_or_else(|| invalid("Wine retries overflow"))?;
            event.detail = report.detail(digest, output.retries);
            state.ledger()?.record(&mut event, Op::Failed)?;
            output.outcome = "kept";
            output.exit_code = 4;
        } else {
            state.remove(&paths.scratch)?;
            checkpoint("scratch-removed");
            if case == 2 {
                write_result(state, &paths, &document)?;
            } else {
                record_published_run(state, &paths, &document)?;
            }
            checkpoint("result");
            output.result = Some(RetryResult {
                sha256: crate::sha256_file(&path)?,
                path,
            });
            remove_job(state, &mut event, &paths)?;
        }
        output.wine_stop = Some(report);
        Ok(output)
    };
    run().map_err(|err| error(70, err.to_string()))
}
