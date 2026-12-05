//! DWM acquisition and judging in the ordinary qualification dispatcher.
use super::{Capture, CollectorKind, Custody, Input, Judgment, Outcome, Request, SealedInput};
use crate::collectors::dwm_soak::{UMD, managed::*};
use crate::result::{BinaryRole, Evidence};
use crate::runner_client::{Client, Transfers};
use serde::Deserialize;
use serde_json::{Value, json};
use std::io::{self, Read, Write};
use std::time::{Duration, Instant};

use crate::run::{Child, Package, binding_budget, invalid, response};

use crate::managed_browser::DesktopObservation;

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
        selector: DesktopObservation,
        deadline: Instant,
    ) -> io::Result<S> {
        let reply = response(self.runner.call_until(
            "desktop",
            serde_json::to_value(selector)?,
            binding_budget(Instant::now(), deadline)?,
            deadline,
        ))?;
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
    let mut stdout = Vec::new();
    let budget = binding_budget(Instant::now(), deadline)?.min(30_000);
    let reply = response(runner.call_with_transfers_until(
        "exec",
        json!({"path": runner_path, "args": [helper], "cwd": cwd,
               "session": "system", "env": {}, "stdin": null}),
        budget,
        deadline,
        Transfers {
            stdout: Some(&mut stdout),
            ..Transfers::default()
        },
    ))?;
    if reply["exit_code"] != 0 || reply["stdout_truncated"] != false {
        return Err(io::Error::other(format!("runner DWM helper {helper} failed")));
    }
    serde_json::from_slice(&stdout).map_err(io::Error::from)
}

#[derive(Deserialize)]
struct Adapter {
    instance_id: String,
    luid: Option<String>,
    luid_error: Value,
}

fn adapter_luid(value: Value, instance: &str) -> Option<u64> {
    let adapters: Vec<Adapter> = serde_json::from_value(value.get("adapters")?.clone()).ok()?;
    let mut matched = adapters
        .iter()
        .filter(|adapter| adapter.instance_id.eq_ignore_ascii_case(instance));
    let entry = matched.next()?;
    if matched.next().is_some() || !entry.luid_error.is_null() {
        return None;
    }
    let (high, low) = entry.luid.as_deref()?.split_once(':')?;
    if high.len() != 8 || low.len() != 8 {
        return None;
    }
    Some((u64::from(u32::from_str_radix(high, 16).ok()?) << 32) | u64::from(u32::from_str_radix(low, 16).ok()?))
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
    let receipt = collect(&mut console, duration(&request.manifest.args)?, request.deadline)?;
    let adapter_reply = response(runner.call_until(
        "adapters",
        json!({}),
        binding_budget(Instant::now(), request.deadline)?,
        request.deadline,
    ));
    // A failed measurement still publishes the independently completed bracket.
    let bytes = serde_json::to_vec(&json!({"receipt":receipt, "adapters":adapter_reply.as_ref().ok(),
        "adapter_error":adapter_reply.err().map(|error| error.to_string())}))?;
    let inventory = Evidence {
        path: format!("evidence/tests/{}/qualification/dwm-soak.json", request.custody.test),
        bytes: bytes.len() as u64,
        sha256: crate::sha256(bytes.as_slice())?,
        kind: "capture".into(),
    };
    Ok(Capture {
        plan: request.plan,
        custody: request.custody.clone(),
        workload: None,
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
    receipt: Receipt,
    adapters: Value,
    adapter_error: Option<String>,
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
        .filter(|s| !s.is_empty())
        .ok_or_else(|| invalid("missing installed DWM package version"))?;
    if let Some(error) = captured.adapter_error {
        return Err(io::Error::other(error));
    }
    let install = Installation {
        boot_id: &request.custody.boot,
        device_instance: &child.instance_id,
        driver_version: version,
        adapter_luid: adapter_luid(captured.adapters, &child.instance_id),
        umd: &Module {
            path: path.into(),
            sha256: binary.expected_sha256.clone(),
        },
    };
    let verdict = judge_receipt(&captured.receipt, &install)?;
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
