use crate::Failure;
use rounds_core::collectors::dwm_soak::managed::{Dwm, ShellObservation, ShellStep};
use rounds_core::runner_session::ErrorCode;
use serde::{Deserialize, Serialize};
use std::io;
use std::time::Duration;

/// Private messages from the authenticated console worker.
#[derive(Debug, Deserialize, Serialize)]
pub enum WorkerMessage {
    Step(ShellStep),
    Finished { elapsed_ms: u64, session_id: u32 },
    Failed(String),
}

impl WorkerMessage {
    pub fn failed(context: &str, error: impl std::fmt::Display) -> Self {
        Self::Failed(format!("{context}: {error}"))
    }
}

pub fn with_worker_exit(mut error: Failure, exit_code: Option<u32>) -> Failure {
    error.detail = serde_json::json!({ "exit_code": exit_code });
    error
}

/// Take the privileged sample before acknowledging the step to the worker.
pub fn record_step(
    mut step: ShellStep,
    boot_id: &str,
    sample: impl FnOnce() -> io::Result<Vec<Dwm>>,
) -> io::Result<ShellStep> {
    step.dwm = sample()?;
    boot_id.clone_into(&mut step.at.boot_id);
    Ok(step)
}

pub fn shell_exercise<T>(
    duration_ms: u64,
    remaining: Duration,
    execute: impl FnOnce(Duration) -> Result<T, Failure>,
) -> Result<T, Failure> {
    let duration = Duration::from_millis(duration_ms);
    if duration.is_zero() || duration >= remaining {
        return Err(Failure::new(
            ErrorCode::BadRequest,
            "DWM exercise does not fit the request deadline",
        ));
    }
    execute(duration).map_err(|error| {
        if error.code == ErrorCode::NoInteractiveSession && error.detail["reason"] == "no-console-session" {
            Failure::new(ErrorCode::NotFound, "no console session")
        } else {
            error
        }
    })
}

pub fn shell_launch_budget(duration: Duration, remaining: Duration) -> Result<(), Failure> {
    if duration >= remaining {
        return Err(Failure::new(
            ErrorCode::Timeout,
            "DWM exercise no longer fits the request deadline after console readiness",
        ));
    }
    Ok(())
}

pub fn shell_receipt(
    observation: ShellObservation,
    elapsed_ms: u64,
    duration_ms: u64,
    expected_session: u32,
    active_session: Option<u32>,
) -> Result<ShellObservation, Failure> {
    if observation.session_id != expected_session {
        return Err(Failure::new(
            ErrorCode::NotFound,
            "DWM worker returned a different console session",
        ));
    }
    if active_session != Some(expected_session) {
        return Err(Failure::new(
            ErrorCode::NotFound,
            "active console changed during DWM exercise",
        ));
    }
    if elapsed_ms < duration_ms {
        return Err(invalid("DWM shell elapsed time is below the request"));
    }
    if !complete_cycles(observation.steps.iter().map(|step| (step.name.as_str(), step.ok))) {
        return Err(invalid("DWM shell receipt lacks a complete cycle"));
    }
    Ok(observation)
}

fn invalid(message: &str) -> Failure {
    Failure::new(ErrorCode::Io, message)
}

fn complete_cycles<'a>(mut steps: impl DoubleEndedIterator<Item = (&'a str, bool)>) -> bool {
    if steps.next() != Some(("begin", true)) || steps.next_back() != Some(("end", true)) {
        return false;
    }
    let mut steps = steps.peekable();
    let mut cycles = 0;
    while steps.peek().is_some() {
        for expected in ["start", "search", "settings", "drag"] {
            if steps.next().map(|(name, _)| name) != Some(expected) {
                return false;
            }
        }
        while steps.next_if(|(name, _)| *name == "drag").is_some() {}
        cycles += 1;
    }
    cycles > 0
}

pub fn start_foreground(name: &str) -> bool {
    matches!(name, "startmenuexperiencehost.exe" | "searchhost.exe")
}

pub fn search_foreground(name: &str) -> bool {
    name == "searchhost.exe"
}

pub fn settings_foreground(name: &str) -> bool {
    matches!(name, "systemsettings.exe" | "applicationframehost.exe")
}

pub fn settings_visible(name: &str, process_running: bool) -> bool {
    settings_foreground(name) && process_running
}

pub fn taskbar_response(present: bool, elapsed_ms: Option<i64>) -> i64 {
    if !present { -2 } else { elapsed_ms.unwrap_or(-1) }
}

pub fn drag_moved(dx: i32, dy: i32) -> bool {
    dx >= 45 && dy >= 25
}

#[cfg(test)]
mod tests;
