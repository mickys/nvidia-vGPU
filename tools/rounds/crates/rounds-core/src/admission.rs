//! Local admission and the recent reservations shared by CLI jobs and serve.

use crate::job::{CpuSample, Measurement, job_lock_held};
use crate::result::{Admission, Bounds, InfraEvent, job_id_kind};
use crate::state::{State, invalid, utc_at, utc_now};
use serde::{Deserialize, Serialize};
use std::io;
use std::path::Path;
use std::time::{Duration, SystemTime};

pub(crate) const RECENT_PATH: &str = "state/recent-admissions.json";
const ADMITTED_GRACE: Duration = Duration::from_secs(60);
const RECENT_SCHEMA: &str = "rounds.recent/1";

pub enum Decision {
    Admitted(Admission),
    Wait(&'static str),
    DiskLimit { bytes: u64, free_bytes: u64 },
    Cancelled,
}

/// The shared 8.6 summary for queued and in-process admission waits.
#[derive(Deserialize, Serialize)]
pub struct AdmissionWait {
    first_utc: String,
    last_utc: String,
    count: u64,
    last_reason: String,
}

impl AdmissionWait {
    pub fn record(summary: &mut Option<Self>, reason: &str) {
        let now = utc_now();
        let wait = summary.get_or_insert_with(|| Self {
            first_utc: now.clone(),
            last_utc: String::new(),
            count: 0,
            last_reason: String::new(),
        });
        wait.last_utc = now;
        wait.count += 1;
        wait.last_reason = reason.into();
    }

    pub fn event(&self, step: &str) -> io::Result<InfraEvent> {
        Ok(InfraEvent {
            kind: "admission-wait".into(),
            at_utc: utc_now(),
            step: step.into(),
            detail: serde_json::to_value(self)?,
            evidence: None,
        })
    }
}

#[derive(Deserialize, Serialize)]
pub struct Recent {
    schema: String,
    entries: Vec<Entry>,
}

#[derive(Deserialize, Serialize)]
struct Entry {
    job_id: String,
    step: String,
    at_utc: String,
    #[serde(flatten)]
    bounds: Bounds,
}

impl Recent {
    /// Read and filter reservations while holding scheduler.
    pub fn read(state: &State) -> io::Result<Self> {
        let recent = match Self::load(state) {
            Ok(recent) => recent,
            Err(error) if error.kind() == io::ErrorKind::InvalidData => Self::empty(),
            Err(error) => return Err(error),
        };
        let cutoff = utc_at(SystemTime::now() - ADMITTED_GRACE);
        let mut live = Vec::new();
        for entry in recent.entries {
            if entry.at_utc >= cutoff && job_lock_held(state, &state.path(format!("jobs/{}", entry.job_id))?)? {
                live.push(entry);
            }
        }
        Ok(Self {
            entries: live,
            ..recent
        })
    }

    fn empty() -> Self {
        Self {
            schema: RECENT_SCHEMA.into(),
            entries: Vec::new(),
        }
    }

    pub(crate) fn load(state: &State) -> io::Result<Self> {
        let recent: Self = match std::fs::read(state.path(RECENT_PATH)?) {
            Ok(data) => {
                serde_json::from_slice(&data).map_err(|error| io::Error::new(io::ErrorKind::InvalidData, error))?
            }
            Err(error) if error.kind() == io::ErrorKind::NotFound => Self::empty(),
            Err(error) => return Err(error),
        };
        if recent.schema != RECENT_SCHEMA {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "unknown recent-admissions schema",
            ));
        }
        if recent.entries.iter().any(|entry| job_id_kind(&entry.job_id).is_none()) {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "invalid recent admission job ID",
            ));
        }
        Ok(recent)
    }

    pub fn bounds(&self) -> Vec<(String, Bounds)> {
        self.entries
            .iter()
            .map(|entry| (entry.job_id.clone(), entry.bounds))
            .collect()
    }

    fn persist(&self, state: &State) -> io::Result<()> {
        state.json(RECENT_PATH, self)
    }

    /// Append under scheduler, then use this same list for later candidates in the pass.
    pub fn record(&mut self, state: &State, job_id: &str, step: &str, bounds: Bounds) -> io::Result<()> {
        self.entries.push(Entry {
            job_id: job_id.into(),
            step: step.into(),
            at_utc: utc_now(),
            bounds,
        });
        if let Err(error) = self.persist(state) {
            self.entries.pop();
            return Err(error);
        }
        Ok(())
    }
}

/// Check and record a heavy step for an existing job.
pub fn check(state: &State, job_id: &str, step: &str, planned: Bounds) -> io::Result<Decision> {
    check_until(state, job_id, step, planned, false, || Ok(Duration::MAX))
}

pub(crate) fn check_until(
    state: &State,
    job_id: &str,
    step: &str,
    planned: Bounds,
    serial_gate: bool,
    remaining: impl Fn() -> io::Result<Duration>,
) -> io::Result<Decision> {
    check_with(
        state,
        job_id,
        step,
        planned,
        serial_gate.then_some(job_id),
        remaining,
        (|budget| Measurement::sample_cpu_for(state, budget), Measurement::read),
    )
}

pub(crate) fn check_with(
    state: &State,
    job_id: &str,
    step: &str,
    planned: Bounds,
    exclude_recent_job: Option<&str>,
    remaining: impl Fn() -> io::Result<Duration>,
    (mut sample, mut read): (
        impl FnMut(Duration) -> io::Result<CpuSample>,
        impl FnMut(&Path, &CpuSample) -> io::Result<Measurement>,
    ),
) -> io::Result<Decision> {
    if job_id_kind(job_id).is_none() {
        return Err(invalid("invalid admission job ID"));
    }
    state.require_job_lock_order()?;
    let budget = || {
        let budget = remaining()?;
        if budget.is_zero() {
            return Err(io::Error::new(
                io::ErrorKind::TimedOut,
                "step admission deadline exceeded",
            ));
        }
        Ok(budget)
    };
    for _ in 0..3 {
        let cpu = sample(budget()?);
        budget()?;
        let cpu = cpu?;
        let _scheduler = state.lock_while("scheduler", Duration::from_secs(30), budget)?;
        budget()?;
        if state.path(format!("jobs/{job_id}/cancel"))?.try_exists()? {
            return Ok(Decision::Cancelled);
        }
        if cpu.is_stale() {
            continue;
        }
        let measured = read(state.tmp(), &cpu)?;
        let mut recent = Recent::read(state)?;
        // A gate advances to a new suite only after the previous worker and
        // its process group have finished. The scheduler lock makes handing
        // its reservation over to the next suite atomic for other jobs.
        let replace_gate = exclude_recent_job == Some(job_id) && job_id_kind(job_id) == Some("gate");
        let old_len = recent.entries.len();
        if replace_gate {
            recent.entries.retain(|entry| entry.job_id != job_id);
        }
        let mut reservations = recent.bounds();
        if let Some(excluded) = exclude_recent_job {
            reservations.retain(|(id, _)| id != excluded);
        }
        let (reason, admission) = measured.evaluate_with_reason(planned, &reservations, 0);
        budget()?;
        if let Some(reason) = reason {
            // Peers may use the previous suite's capacity while this gate
            // waits. A refusal creates no reservation for the next suite.
            if recent.entries.len() != old_len {
                recent.persist(state)?;
            }
            return Ok(Decision::Wait(reason));
        }
        recent.record(state, job_id, step, planned)?;
        return Ok(Decision::Admitted(admission));
    }
    Ok(Decision::Wait("cpu"))
}
