//! DWM acquisition and judging in the ordinary qualification dispatcher.
use super::{Capture, CollectorKind, Custody, Input, Judgment, Outcome, Request, SealedInput};
use crate::collectors::dwm_soak::{UMD, managed::*};
use crate::result::{BinaryRole, Evidence};
use crate::runner_client::{Client, Refusal, Transfers};
use crate::runner_session::ErrorCode;
use serde::Deserialize;
use serde_json::{Value, json};
use std::io::{self, Read, Write};
use std::time::{Duration, Instant};

use crate::run::{Child, Package, binding_budget, invalid};

use crate::managed_browser::DesktopObservation;

#[derive(Debug)]
struct StepFailure {
    step: &'static str,
    refusal: Refusal,
}

impl std::fmt::Display for StepFailure {
    fn fmt(&self, out: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(out, "{}: {:?}", self.step, self.refusal.code)?;
        if let Some(code) = self.refusal.detail["exit_code"].as_u64() {
            write!(out, " (exit code {code}, {code:#010x})")?;
        }
        let message = self.refusal.message.trim();
        if message.is_empty() {
            write!(out, ": no diagnostic output")
        } else {
            write!(out, ": {message}")
        }
    }
}

impl std::error::Error for StepFailure {}

fn step_response(step: &'static str, reply: io::Result<Result<Value, Refusal>>) -> io::Result<Value> {
    reply?.map_err(|refusal| step_error(step, refusal))
}

fn step_error(step: &'static str, refusal: Refusal) -> io::Error {
    let kind = if refusal.code == ErrorCode::Timeout {
        io::ErrorKind::TimedOut
    } else {
        io::ErrorKind::Other
    };
    io::Error::new(kind, StepFailure { step, refusal })
}

fn acquisition_failure(error: io::Error) -> Judgment {
    let mut judgment = Judgment::new(Outcome::Infra, error.to_string());
    if let Some(failure) = error.get_ref().and_then(|source| source.downcast_ref::<StepFailure>()) {
        judgment.detail = json!({
            "step": failure.step,
            "code": failure.refusal.code,
            "exit_code": failure.refusal.detail["exit_code"],
            "runner_detail": failure.refusal.detail,
        });
    }
    judgment
}

struct RunnerConsole<'a, T> {
    runner: &'a mut Client<T>,
    custody: &'a Custody,
    runner_path: &'a str,
    instance_id: &'a str,
    boot_start: u64,
}

impl<T: Read + Write> RunnerConsole<'_, T> {
    fn verify_stamp(&self, stamp: &Stamp) -> io::Result<()> {
        if stamp.boot_id != self.custody.boot || stamp.boot_id != self.runner.hello.boot_id || stamp.utc == 0 {
            return Err(invalid("DWM observation is not for the bound runner boot"));
        }
        Ok(())
    }

    fn observe<S: serde::de::DeserializeOwned>(
        &mut self,
        step: &'static str,
        selector: DesktopObservation,
        deadline: Instant,
    ) -> io::Result<S> {
        let reply = step_response(
            step,
            self.runner.call_until(
                "desktop",
                serde_json::to_value(selector)?,
                binding_budget(Instant::now(), deadline)?,
                deadline,
            ),
        )?;
        serde_json::from_value(reply).map_err(io::Error::from)
    }
}

impl<T: Read + Write> Console for RunnerConsole<'_, T> {
    fn boot_start(&mut self, deadline: Instant) -> io::Result<Stamp> {
        let stamp: Stamp = runner_sample(self.runner, self.runner_path, "--dwm-boot-time", deadline)?;
        self.verify_stamp(&stamp)?;
        self.boot_start = stamp.utc;
        Ok(stamp)
    }

    fn logon(&mut self, deadline: Instant) -> io::Result<Logon> {
        let sample: Logon = runner_sample(self.runner, self.runner_path, "--dwm-logon-sample", deadline)?;
        self.verify_stamp(&sample.at)?;
        Ok(sample)
    }

    fn exercise(&mut self, duration: Duration, deadline: Instant) -> io::Result<Vec<ShellStep>> {
        let observation: ShellObservation = self.observe(
            "DwmShell",
            DesktopObservation::DwmShell {
                duration_ms: duration.as_millis() as u64,
            },
            deadline,
        )?;
        if observation.session_id != self.custody.console_session {
            return Err(invalid("DWM shell sample is outside the bound console session"));
        }
        Ok(observation.steps)
    }

    fn end(&mut self, deadline: Instant) -> io::Result<End> {
        self.observe(
            "DwmEnd",
            DesktopObservation::DwmEnd {
                instance_id: self.instance_id.into(),
                boot_start: self.boot_start,
            },
            deadline,
        )
    }
}

pub(super) fn runner_sample<T: Read + Write, Sample: serde::de::DeserializeOwned>(
    runner: &mut Client<T>,
    runner_path: &str,
    helper: &str,
    deadline: Instant,
) -> io::Result<Sample> {
    let cwd = runner_path
        .rsplit_once('\\')
        .ok_or_else(|| invalid("invalid bound runner path"))?
        .0;
    let step = match helper {
        "--dwm-boot-time" => "boot-time sample",
        "--dwm-logon-sample" => "logon sample",
        _ => return Err(invalid("unknown DWM helper")),
    };
    let mut stdout = Vec::new();
    let mut stderr = Vec::new();
    let budget = binding_budget(Instant::now(), deadline)?.min(30_000);
    let reply = step_response(
        step,
        runner.call_with_transfers_until(
            "exec",
            json!({"path": runner_path, "args": [helper], "cwd": cwd,
               "session": "system", "env": {}, "stdin": null}),
            budget,
            deadline,
            Transfers {
                stdout: Some(&mut stdout),
                stderr: Some(&mut stderr),
                ..Transfers::default()
            },
        ),
    )?;
    if reply["exit_code"] != 0 || reply["stdout_truncated"] != false {
        let message = if reply["stdout_truncated"] == true {
            "runner helper stdout was truncated".into()
        } else {
            let bytes = if stderr.is_empty() { &stdout } else { &stderr };
            String::from_utf8_lossy(&bytes[..bytes.len().min(4096)]).into_owned()
        };
        return Err(step_error(
            step,
            Refusal {
                code: ErrorCode::ToolFailed,
                message,
                detail: json!({"exit_code":reply["exit_code"]}),
            },
        ));
    }
    serde_json::from_slice(&stdout).map_err(io::Error::from)
}

fn duration(args: &[String]) -> io::Result<Duration> {
    let seconds = match args {
        [] => 180,
        [flag, seconds] if flag == "--seconds" => seconds.parse::<u32>().map_err(io::Error::other)?,
        _ => return Err(invalid("invalid DWM soak arguments")),
    };
    Ok(Duration::from_secs(u64::from(seconds)))
}

pub(super) fn acquire<T: Read + Write>(
    runner: &mut Client<T>,
    request: &Request<'_>,
    child: &Child,
) -> io::Result<Capture> {
    let mut console = RunnerConsole {
        runner,
        custody: request.custody,
        runner_path: &child.runner_path,
        instance_id: &child.instance_id,
        boot_start: 0,
    };
    let mut receipt = Bracket::default();
    let mut workload = duration(&request.manifest.args)
        .and_then(|duration| collect(&mut console, duration, request.deadline, &mut receipt))
        .err()
        .map(acquisition_failure);
    let adapter_reply = if workload.is_none() {
        binding_budget(Instant::now(), request.deadline).and_then(|budget| {
            step_response(
                "adapter inventory",
                runner.call_until("adapters", json!({}), budget, request.deadline),
            )
        })
    } else {
        Ok(Value::Null)
    };
    let (adapters, adapter_error) = match adapter_reply {
        Ok(adapters) => (Some(adapters), None),
        Err(error) => {
            let text = error.to_string();
            workload = Some(acquisition_failure(error));
            (None, Some(text))
        }
    };
    // Publish the verified observations even if acquisition could not complete.
    let bytes = serde_json::to_vec(&json!({
        "receipt": receipt,
        "acquisition_error": workload,
        "adapters": adapters,
        "adapter_error": adapter_error,
    }))?;
    let inventory = Evidence {
        path: format!("evidence/tests/{}/qualification/dwm-soak.json", request.custody.test),
        bytes: bytes.len() as u64,
        sha256: crate::sha256(bytes.as_slice())?,
        kind: "capture".into(),
    };
    Ok(Capture {
        plan: request.plan,
        custody: request.custody.clone(),
        workload,
        inputs: vec![Input {
            custody: request.custody.clone(),
            inventory,
            bytes,
            collectors: vec![CollectorKind::DwmSoak],
        }],
        exec: None,
    })
}

#[derive(Deserialize)]
struct Captured {
    receipt: Value,
    acquisition_error: Option<AcquisitionError>,
    adapters: Value,
    adapter_error: Option<String>,
}

#[derive(Deserialize)]
struct AcquisitionError {
    reason: String,
    detail: Value,
}

pub(super) fn judge(
    request: &Request<'_>,
    child: &Child,
    package: &Package,
    inputs: &[SealedInput<'_>],
) -> io::Result<Judgment> {
    let [input] = inputs else {
        return Err(invalid("expected one DWM soak receipt"));
    };
    let captured: Captured = serde_json::from_slice(input.bytes)?;
    if let Some(error) = captured.acquisition_error {
        return Ok(Judgment {
            outcome: Outcome::Infra,
            reason: error.reason,
            detail: error.detail,
        });
    }
    let receipt: Receipt = serde_json::from_value(captured.receipt)?;
    let mut matches = request.binding.binaries.iter().filter_map(|binary| {
        let path = binary.guest_path.as_deref()?;
        let (_, file) = path.rsplit_once('\\')?;
        (binary.role == BinaryRole::Umd && binary.r#match && file.eq_ignore_ascii_case(UMD)).then_some((binary, path))
    });
    let (binary, path) = matches
        .next()
        .ok_or_else(|| invalid("missing installed DWM UMD binding"))?;
    if matches.next().is_some() {
        return Err(invalid("ambiguous installed DWM UMD binding"));
    }
    let version = package.artifact.versions["driver_ver"]
        .as_str()
        .map(crate::windows_version::driver_version_token)
        .filter(|s| !s.is_empty())
        .ok_or_else(|| invalid("missing installed DWM package version"))?;
    if let Some(error) = captured.adapter_error {
        return Err(io::Error::other(error));
    }
    let install = Installation {
        boot_id: &request.custody.boot,
        device_instance: &child.instance_id,
        driver_version: version,
        adapter_luid: crate::desktop_qualification::adapter_luid(&captured.adapters, &child.instance_id),
        umd: &Module {
            path: path.into(),
            sha256: binary.expected_sha256.clone(),
        },
    };
    let verdict = judge_receipt(&receipt, &install)?;
    let (outcome, reason) = if verdict.problems.is_empty() {
        (Outcome::Pass, "DWM soak passed")
    } else {
        (Outcome::Fail, "DWM soak failed")
    };
    Ok(Judgment {
        outcome,
        reason: reason.into(),
        detail: json!({"problems":verdict.problems, "other_faults":verdict.other_faults}),
    })
}
