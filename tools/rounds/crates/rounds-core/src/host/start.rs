use super::{Commands, SLOTS, checked_output, command_exit, output};
use std::io;
use std::path::Path;
use std::time::{Duration, Instant};

#[derive(Debug, PartialEq, Eq)]
pub enum StartOutcome {
    Ready,
    EndedBeforeAgent,
}

#[derive(Debug, serde::Serialize)]
pub struct StartCleanup {
    pub settled_state: Option<String>,
    pub reason: Option<String>,
    pub cleanup: &'static str,
    pub done: &'static str,
    pub waited_s: u64,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
#[serde(rename_all = "kebab-case")]
pub enum StartFailureKind {
    Command,
    ReadinessDeadline,
}

#[derive(Debug)]
pub struct StartFailure {
    cause: io::Error,
    pub kind: StartFailureKind,
    pub outcome: StartCleanup,
}

impl std::fmt::Display for StartFailure {
    fn fmt(&self, formatter: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(formatter, "{}; {}", self.cause, self.outcome.done)
    }
}

impl std::error::Error for StartFailure {
    fn source(&self) -> Option<&(dyn std::error::Error + 'static)> {
        Some(&self.cause)
    }
}

fn cleanup_output(commands: &mut impl Commands, argv: &[&str]) -> io::Result<String> {
    checked_output(commands.cleanup(argv, Duration::from_secs(10))?, argv)
}

fn reconcile(commands: &mut impl Commands, domain: &str, state: Option<String>) -> StartCleanup {
    let now = Instant::now();
    let mut settled_state = state;
    let reason = match settled_state.as_deref() {
        Some("running" | "idle") | None => None,
        Some(_) => cleanup_output(commands, &["virsh", "domstate", domain, "--reason"])
            .ok()
            .map(|text| text.trim().to_owned()),
    };
    let query = ["virsh", "domstate", domain];
    if settled_state.as_deref() != Some("shut off")
        && reason
            .as_deref()
            .is_some_and(|text| text.starts_with("shut off (") && text.ends_with(')'))
        && cleanup_output(commands, &query).is_ok_and(|text| text.trim() == "shut off")
    {
        settled_state = Some("shut off".into());
    }
    if settled_state.as_deref() == Some("shut off")
        && !reason
            .as_deref()
            .is_some_and(|text| text == "shut off" || (text.starts_with("shut off (") && text.ends_with(')')))
    {
        settled_state = None;
    }
    let destroy = match (settled_state.as_deref(), reason.as_deref()) {
        (Some("paused"), Some("paused (I/O error)" | "paused (crashed)" | "paused (unknown)")) => true,
        (Some("paused" | "shut off" | "running" | "idle"), _) | (None, _) => false,
        (Some(state), Some(reason)) => reason.starts_with(&format!("{state} (")) && reason.ends_with(')'),
        _ => false,
    };
    let (cleanup, done) = if destroy {
        if cleanup_output(commands, &["virsh", "destroy", domain]).is_err() {
            ("failed", "could not destroy domain")
        } else {
            settled_state = cleanup_output(commands, &query).ok().map(|text| text.trim().to_owned());
            if settled_state.as_deref() != Some("shut off") {
                ("failed", "could not confirm domain is shut off after destroy")
            } else if super::stop::stop_tpm_after_failure(commands, domain).is_err() {
                ("failed", "could not stop TPM unit")
            } else {
                ("destroyed", "domain destroyed and TPM unit stopped")
            }
        }
    } else {
        match settled_state.as_deref() {
            Some("shut off") => match super::stop::stop_tpm_after_failure(commands, domain) {
                Ok(()) => ("tpm-stopped", "TPM unit stopped"),
                Err(_) => ("failed", "could not stop TPM unit"),
            },
            Some("running" | "idle") => ("kept-running", "TPM unit kept for the running guest"),
            _ => ("left", "TPM unit left in place because domain state is uncertain"),
        }
    };
    let settled_state =
        settled_state.filter(|state| matches!(state.as_str(), "shut off" | "running" | "idle" | "paused"));
    StartCleanup {
        settled_state,
        reason,
        cleanup,
        done,
        waited_s: now.elapsed().as_secs(),
    }
}

fn failed_start(commands: &mut impl Commands, domain: &str, cause: io::Error, kind: StartFailureKind) -> io::Error {
    let state = cleanup_output(commands, &["virsh", "domstate", domain])
        .ok()
        .map(|state| state.trim().to_owned());
    start_failure(cause, kind, reconcile(commands, domain, state))
}

fn start_failure(cause: io::Error, kind: StartFailureKind, outcome: StartCleanup) -> io::Error {
    io::Error::other(StartFailure { cause, kind, outcome })
}

/// Start parameters from the managed slot and host configuration.
pub struct StartConfig<'a> {
    pub slot: &'a str,
    pub mdev: &'a str,
    pub root: &'a Path,
    pub swtpm_root: &'a Path,
    pub agent_timeout: Duration,
}

/// Start a managed child. The caller must hold custody, admission and the slot lock.
pub fn start_child(
    commands: &mut impl Commands,
    config: &StartConfig<'_>,
    socket_exists: impl FnMut(&Path) -> bool,
    wait: impl FnMut(Duration),
) -> io::Result<StartOutcome> {
    if !SLOTS[1..].contains(&config.slot) {
        return Err(io::Error::other("unknown guest slot"));
    }
    let domain = format!("vgpu-round-{}", config.slot);
    let list = output(commands, &["virsh", "list", "--all", "--name"])?;
    let running = list
        .split_whitespace()
        .map(|name| output(commands, &["virsh", "domstate", name]).map(|state| (name, state)))
        .collect::<io::Result<Vec<_>>>()?;
    for (name, _) in running
        .iter()
        .filter(|(name, state)| *name != domain && state.trim() == "running")
    {
        let xml = output(commands, &["virsh", "dumpxml", name])?;
        let document = roxmltree::Document::parse(&xml).map_err(io::Error::other)?;
        if document
            .descendants()
            .any(|node| node.has_tag_name("address") && node.attribute("uuid") == Some(config.mdev))
        {
            return Err(io::Error::new(
                io::ErrorKind::PermissionDenied,
                format!("mdev in use by {name}"),
            ));
        }
    }
    start_domain(commands, config, socket_exists, wait)
}

pub(super) fn start_domain(
    commands: &mut impl Commands,
    config: &StartConfig<'_>,
    mut socket_exists: impl FnMut(&Path) -> bool,
    mut wait: impl FnMut(Duration),
) -> io::Result<StartOutcome> {
    let domain = format!("vgpu-round-{}", config.slot);
    let domstate = ["virsh", "domstate", &domain];
    if output(commands, &domstate)?.trim() != "shut off" {
        return Err(io::Error::new(
            io::ErrorKind::PermissionDenied,
            "child must be shut off",
        ));
    }
    let unit = format!("{domain}-tpm");
    let socket = format!("/run/{unit}/swtpm.sock");
    let active = ["systemctl", "is-active", "--quiet", &unit];
    if command_exit(&commands.run(&active)?, &active)? != 0 {
        let reset = ["systemctl", "reset-failed", &unit];
        command_exit(&commands.run(&reset)?, &reset)?;
        let lib = config.swtpm_root.join("usr/lib/x86_64-linux-gnu");
        let binary = config.swtpm_root.join("usr/bin/swtpm");
        let state = config.root.join("slots").join(config.slot).join("tpm-state");
        let mut argv = vec![
            "systemd-run",
            "--unit",
            &unit,
            "--uid=libvirt-qemu",
            "--gid=libvirt-qemu",
        ];
        if config.root.join(".admission").is_dir() {
            argv.extend(["-p", "Slice=machine-vgpuwork.slice"]);
        }
        let runtime = format!("RuntimeDirectory={unit}");
        let library = format!("LD_LIBRARY_PATH={}/swtpm:{}", lib.display(), lib.display());
        let tpm_state = format!("dir={},mode=0600", state.display());
        let control = format!("type=unixio,path={socket},mode=0600");
        argv.extend([
            "-p",
            &runtime,
            "-p",
            "RuntimeDirectoryMode=0750",
            "-p",
            "UMask=0077",
            "-E",
            &library,
            binary.to_str().ok_or_else(|| io::Error::other("invalid swtpm path"))?,
            "socket",
            "--tpm2",
            "--tpmstate",
            &tpm_state,
            "--ctrl",
            &control,
        ]);
        output(commands, &argv)?;
        let mut ready = false;
        for _ in 0..40 {
            if socket_exists(Path::new(&socket)) {
                ready = true;
                break;
            }
            wait(Duration::from_millis(250));
        }
        if !ready {
            return Err(io::Error::new(io::ErrorKind::TimedOut, "swtpm socket did not appear"));
        }
    }

    if let Err(cause) = output(commands, &["virsh", "start", &domain]) {
        return Err(failed_start(commands, &domain, cause, StartFailureKind::Command));
    }
    await_agent(commands, &domain, config.agent_timeout, &mut wait).map_err(|error| {
        if error.get_ref().is_some_and(|cause| cause.is::<StartFailure>()) {
            error
        } else {
            failed_start(commands, &domain, error, StartFailureKind::Command)
        }
    })
}

fn await_agent(
    commands: &mut impl Commands,
    domain: &str,
    timeout: Duration,
    mut wait: impl FnMut(Duration),
) -> io::Result<StartOutcome> {
    let domstate = ["virsh", "domstate", domain];
    let deadline = Instant::now() + timeout;
    while Instant::now() < deadline {
        let remaining = deadline
            .saturating_duration_since(Instant::now())
            .min(Duration::from_secs(5));
        if remaining.is_zero() {
            break;
        }
        // virsh takes whole seconds. The command runner enforces the finer deadline.
        let budget = remaining.as_millis().div_ceil(1000).max(1).to_string();
        let ping = [
            "virsh",
            "qemu-agent-command",
            domain,
            "--timeout",
            &budget,
            r#"{"execute": "guest-ping"}"#,
        ];
        match commands.run_with_timeout(&ping, remaining) {
            Ok(reply) if command_exit(&reply, &ping)? == 0 => {
                let body: serde_json::Value = serde_json::from_str(reply.stdout.as_deref().unwrap_or_default())?;
                if body.get("return").is_some() && Instant::now() <= deadline {
                    return Ok(StartOutcome::Ready);
                }
            }
            Ok(_) => {}
            Err(error) if error.kind() == io::ErrorKind::TimedOut => {}
            Err(error) => return Err(error),
        }
        let state = output(commands, &domstate)?;
        if matches!(state.trim(), "running" | "idle") {
            wait(Duration::from_secs(2).min(deadline.saturating_duration_since(Instant::now())));
            continue;
        }
        let state = state.trim();
        let confirmed = if state == "shut off" {
            let second = output(commands, &domstate)?;
            (second.trim() == state).then(|| state.to_owned())
        } else {
            Some(state.to_owned())
        };
        let outcome = reconcile(commands, domain, confirmed);
        if outcome.cleanup == "tpm-stopped" && outcome.reason.as_deref() == Some("shut off (shutdown)") {
            return Ok(StartOutcome::EndedBeforeAgent);
        }
        let detail = outcome.reason.as_deref().unwrap_or(state);
        return Err(start_failure(
            io::Error::other(format!("{domain}: {detail}")),
            StartFailureKind::Command,
            outcome,
        ));
    }
    Err(failed_start(
        commands,
        domain,
        io::Error::new(io::ErrorKind::TimedOut, "guest agent did not respond"),
        StartFailureKind::ReadinessDeadline,
    ))
}
