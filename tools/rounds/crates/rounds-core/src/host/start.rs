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

impl StartCleanup {
    // DESIGN §16.2 classifies this as exit 3 (boot-retry). The legacy
    // vgpu_rounds.py _raise_failed_start likewise reports DomainEnded,
    // including when _await_agent first confirms shutdown at the deadline.
    fn clean_shutdown(&self) -> bool {
        self.cleanup == "tpm-stopped" && self.reason.as_deref() == Some("shut off (shutdown)")
    }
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

const STATE_INTERVAL: Duration = Duration::from_secs(2);
const SHUTDOWN_GRACE: Duration = Duration::from_secs(30);

struct Timing<'a> {
    now: &'a dyn Fn() -> Instant,
    wait: &'a mut dyn FnMut(Duration),
}

fn poll_state(commands: &mut impl Commands, domain: &str) -> Option<String> {
    cleanup_output(commands, &["virsh", "domstate", domain])
        .ok()
        .map(|state| state.trim().to_owned())
        .filter(|state| !state.is_empty())
}

fn read_state(commands: &mut impl Commands, domain: &str, timing: &mut Timing<'_>) -> Option<String> {
    for attempt in 0..3 {
        if attempt != 0 {
            (timing.wait)(STATE_INTERVAL);
        }
        if let Some(state) = poll_state(commands, domain) {
            return Some(state);
        }
    }
    None
}

fn wait_transition(
    commands: &mut impl Commands,
    domain: &str,
    mut state: String,
    shutdown_deadline: &mut Option<Instant>,
    timing: &mut Timing<'_>,
) -> String {
    // Start the grace on the first observation of shutdown, even after a transient pause.
    let transient_deadline = (timing.now)() + STATE_INTERVAL;
    while !matches!(state.as_str(), "shut off" | "running" | "idle") {
        let deadline = if state == "in shutdown" {
            *shutdown_deadline.get_or_insert_with(|| (timing.now)() + SHUTDOWN_GRACE)
        } else {
            transient_deadline
        };
        let remaining = deadline.saturating_duration_since((timing.now)());
        if remaining.is_zero() {
            break;
        }
        (timing.wait)(STATE_INTERVAL.min(remaining));
        if let Some(observed) = poll_state(commands, domain) {
            state = observed;
            if state != "in shutdown" {
                break;
            }
        }
    }
    state
}

fn reconcile(
    commands: &mut impl Commands,
    domain: &str,
    mut shutdown_deadline: Option<Instant>,
    timing: &mut Timing<'_>,
) -> StartCleanup {
    let started = (timing.now)();
    let mut settled_state = read_state(commands, domain, timing);
    if settled_state.as_deref() == Some("in shutdown")
        && shutdown_deadline.is_none_or(|deadline| (timing.now)() < deadline)
    {
        wait_transition(
            commands,
            domain,
            settled_state.take().expect("observed shutdown"),
            &mut shutdown_deadline,
            timing,
        );
        settled_state = read_state(commands, domain, timing);
    }
    let reason = match settled_state.as_deref() {
        Some("running" | "idle") | None => None,
        Some(_) => cleanup_output(commands, &["virsh", "domstate", domain, "--reason"])
            .ok()
            .map(|text| text.trim().to_owned())
            .filter(|text| !text.is_empty()),
    };
    if settled_state.as_deref() != Some("shut off")
        && reason
            .as_deref()
            .is_some_and(|text| text.starts_with("shut off (") && text.ends_with(')'))
        && poll_state(commands, domain).as_deref() == Some("shut off")
    {
        settled_state = Some("shut off".into());
    }
    if settled_state.as_deref() == Some("shut off")
        && reason
            .as_deref()
            .is_some_and(|text| text != "shut off" && !(text.starts_with("shut off (") && text.ends_with(')')))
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
            settled_state = read_state(commands, domain, timing);
            if settled_state.as_deref() != Some("shut off") {
                ("left", "could not confirm domain is shut off after destroy")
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
        waited_s: ((timing.now)() - started).as_secs(),
    }
}

fn failed_start(
    commands: &mut impl Commands,
    domain: &str,
    cause: io::Error,
    kind: StartFailureKind,
    timing: &mut Timing<'_>,
) -> io::Error {
    start_failure(cause, kind, reconcile(commands, domain, None, timing))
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

    let mut timing = Timing {
        now: &Instant::now,
        wait: &mut wait,
    };
    if let Err(cause) = output(commands, &["virsh", "start", &domain]) {
        return Err(failed_start(
            commands,
            &domain,
            cause,
            StartFailureKind::Command,
            &mut timing,
        ));
    }
    await_agent(commands, &domain, config.agent_timeout, &mut timing).map_err(|error| {
        if error.get_ref().is_some_and(|cause| cause.is::<StartFailure>()) {
            error
        } else {
            failed_start(commands, &domain, error, StartFailureKind::Command, &mut timing)
        }
    })
}

fn await_agent(
    commands: &mut impl Commands,
    domain: &str,
    timeout: Duration,
    timing: &mut Timing<'_>,
) -> io::Result<StartOutcome> {
    let deadline = (timing.now)() + timeout;
    while (timing.now)() < deadline {
        let remaining = deadline
            .saturating_duration_since((timing.now)())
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
                if body.get("return").is_some() && (timing.now)() <= deadline {
                    return Ok(StartOutcome::Ready);
                }
            }
            Ok(_) => {}
            Err(error) if error.kind() == io::ErrorKind::TimedOut => {}
            Err(error) => return Err(error),
        }
        if (timing.now)() >= deadline {
            break;
        }
        let state = poll_state(commands, domain);
        let mut shutdown_deadline = None;
        let state = state.map(|state| wait_transition(commands, domain, state, &mut shutdown_deadline, timing));
        let Some(state) = state.filter(|state| !matches!(state.as_str(), "running" | "idle")) else {
            let remaining = deadline.saturating_duration_since((timing.now)());
            if !remaining.is_zero() {
                (timing.wait)(STATE_INTERVAL.min(remaining));
            }
            continue;
        };
        // Cleanup inherits the same deadline if readiness polling already waited for shutdown.
        let outcome = reconcile(commands, domain, shutdown_deadline, timing);
        if outcome.clean_shutdown() {
            return Ok(StartOutcome::EndedBeforeAgent);
        }
        let detail = outcome.reason.as_deref().unwrap_or(&state);
        return Err(start_failure(
            io::Error::other(format!("{domain}: {detail}")),
            StartFailureKind::Command,
            outcome,
        ));
    }
    let outcome = reconcile(commands, domain, None, timing);
    if outcome.clean_shutdown() {
        return Ok(StartOutcome::EndedBeforeAgent);
    }
    Err(start_failure(
        io::Error::new(io::ErrorKind::TimedOut, "guest agent did not respond"),
        StartFailureKind::ReadinessDeadline,
        outcome,
    ))
}

#[cfg(test)]
#[path = "start_replay.rs"]
mod tests;
