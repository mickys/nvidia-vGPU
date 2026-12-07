use crate::{Execution, Failure};
use rounds_core::collectors::dwm_soak::managed::ShellObservation;
use rounds_core::runner_session::ErrorCode;
use serde::{Deserialize, Serialize};
use std::io;
use std::time::Duration;

/// Private reply from the interactive worker. Elapsed time is measured by its monotonic clock.
#[derive(Debug, Deserialize, Serialize)]
pub struct WorkerReceipt {
    pub elapsed_ms: u64,
    pub observation: ShellObservation,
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
    output: &Execution,
    duration_ms: u64,
    expected_session: u32,
    active_session: Option<u32>,
    boot_id: &str,
) -> Result<ShellObservation, Failure> {
    if output.exit_code != 0 || output.stdout_truncated {
        let mut failure = crate::portable::tool_failed(output);
        if failure.message.trim().is_empty() {
            failure.message = if output.stdout_truncated {
                "DWM shell worker stdout was truncated"
            } else {
                "DWM shell worker exited without diagnostic output"
            }
            .into();
        }
        return Err(failure);
    }
    let WorkerReceipt {
        elapsed_ms,
        mut observation,
    } = serde_json::from_slice(&output.stdout).map_err(io::Error::other)?;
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
    for step in &mut observation.steps {
        boot_id.clone_into(&mut step.at.boot_id);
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
