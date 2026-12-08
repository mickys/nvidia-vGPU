use super::Deployment;
use rounds_core::base::build::HostReply;
use rounds_core::host::StartFailureKind;
use rounds_core::job::Job;
use rounds_core::queue::{ForeignChange, JobRetirement, LeasedSlot, foreign_change};
use rounds_core::result::{Evidence, InfraEvent, Status, StepTiming};
use rounds_core::state::{State, invalid, utc_now};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use std::io;
use std::time::{Duration, Instant};

const ATTEMPTS: u32 = 3;
const START_LIMIT: Duration = Duration::from_secs(1080);
const HOST_LIMIT: Duration = Duration::from_secs(120);

#[derive(Deserialize, Serialize)]
struct Boot {
    schema: String,
    slot: String,
    attempts: Vec<Attempt>,
}

#[derive(Deserialize, Serialize)]
struct Attempt {
    attempt: u32,
    step: String,
    started_utc: String,
    class: Option<String>,
    finished_utc: Option<String>,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Class {
    Ready,
    Ended,
    Running,
    Foreign,
    Uncertain,
    Admission,
    Internal,
    Timeout,
    Reconcile,
    Destroyed,
    Failed,
}

impl Class {
    fn name(self) -> &'static str {
        match self {
            Self::Ready => "ready",
            Self::Ended => "boot-retry",
            Self::Running => "first-boot-failed",
            Self::Foreign => "foreign-change",
            Self::Uncertain => "uncertain-guest",
            Self::Admission => "admission-wait",
            Self::Internal => "internal",
            Self::Timeout => "timeout",
            Self::Reconcile | Self::Destroyed | Self::Failed => "host-command-failed",
        }
    }
}

fn classify(reply: &io::Result<HostReply>) -> Class {
    let reply = match reply {
        Ok(reply) => reply,
        Err(error) if foreign_change(error).is_some() => return Class::Foreign,
        Err(error) if error.kind() == io::ErrorKind::TimedOut => return Class::Timeout,
        Err(_) => return Class::Reconcile,
    };
    let start = &reply.data["start"];
    match (reply.exit, start["cleanup"].as_str(), start["reason"].as_str()) {
        (0, _, _) => Class::Ready,
        (3, Some("tpm-stopped"), Some("shut off (shutdown)"))
        | (1, Some("tpm-stopped"), Some("shut off (crashed)")) => Class::Ended,
        (1, Some("kept-running"), _)
            if StartFailureKind::deserialize(&start["failure_kind"]).ok()
                == Some(StartFailureKind::ReadinessDeadline) =>
        {
            Class::Running
        }
        (1, Some("tpm-stopped"), Some("shut off (destroyed)")) => Class::Foreign,
        (1, Some("destroyed"), _) => Class::Destroyed,
        (1, Some("left" | "failed"), _) => Class::Uncertain,
        (2, _, _) if !reply.data["admission"].is_null() => Class::Admission,
        (64, _, _) => Class::Internal,
        (1, _, _) if start.is_null() => Class::Reconcile,
        _ => Class::Failed,
    }
}

pub(crate) type Request<'a> = dyn FnMut(&[&str], Duration) -> io::Result<HostReply> + 'a;

fn remember_refusal(
    request: &mut Request<'_>,
    refusal: &mut Option<InfraEvent>,
    args: &[&str],
    timeout: Duration,
) -> io::Result<HostReply> {
    if let Some(refusal) = refusal {
        return Err(io::Error::new(
            io::ErrorKind::PermissionDenied,
            ForeignChange(refusal.detail.clone()),
        ));
    }
    request(args, timeout).inspect_err(|error| {
        if let Some(detail) = foreign_change(error) {
            let step = format!("host {}", args[..2].join(" "));
            *refusal = Some(event("foreign-change", &step, detail.clone(), None));
        }
    })
}

fn unfinished(boot: &Boot) -> bool {
    boot.attempts.last().is_some_and(|attempt| attempt.class.is_none())
}

fn hard_stop(request: &mut Request<'_>, slot: &str) -> bool {
    request(&["child", "stop", slot, "--hard"], HOST_LIMIT).is_ok_and(|reply| reply.exit == 0)
}

fn reconcile(request: &mut Request<'_>, slot: &str, recovering: bool) -> bool {
    let Ok(reply) = request(&["child", "status", slot], HOST_LIMIT) else {
        return false;
    };
    if reply.exit != 0 {
        return false;
    }
    match reply.data["domain_state"].as_str() {
        Some("shut off") => true,
        Some("running" | "idle") => hard_stop(request, slot),
        Some(_) if recovering => hard_stop(request, slot),
        _ => false,
    }
}

#[derive(Default)]
struct Outcome {
    attempts: u32,
    host_exit: u8,
    summary: Option<String>,
    events: Vec<InfraEvent>,
    evidence: Vec<Evidence>,
    timings: Vec<StepTiming>,
}

fn event(kind: &str, step: &str, detail: Value, evidence: Option<String>) -> InfraEvent {
    InfraEvent {
        kind: kind.into(),
        step: step.into(),
        at_utc: utc_now(),
        detail,
        evidence,
    }
}

impl Outcome {
    fn capture(
        &mut self,
        state: &State,
        request: &mut Request<'_>,
        placement: (&str, &str),
        attempt: &Attempt,
        class: Class,
        start: &Value,
    ) -> bool {
        let (job, slot) = placement;
        let n = attempt.attempt;
        let mut files = Vec::new();
        let mut preferred = None;
        let mut errors = Vec::new();
        let mut required_verified = true;
        let screenshot = start["screenshot"]
            .as_str()
            .filter(|name| matches!(*name, "screenshot.ppm" | "screenshot.png" | "screenshot.bin"));
        for filename in ["domstate.txt", "qemu-tail.txt"].into_iter().chain(screenshot) {
            let path = format!("evidence/host/start-{n}/{filename}");
            let remote = format!("/mnt/vgpu/evidence/jobs/{job}/{slot}/start-{n}/{filename}");
            let result = (|| {
                let reply = request(&["get", &remote], HOST_LIMIT)?;
                if reply.exit != 0 {
                    return Err(io::Error::other("host evidence transfer failed"));
                }
                let bytes = if let Some(text) = reply.data["contents"].as_str() {
                    text.as_bytes().to_vec()
                } else {
                    rounds_core::exchange::decode_qga_output(
                        reply.data["base64"]
                            .as_str()
                            .ok_or_else(|| invalid("missing host evidence"))?,
                    )?
                };
                let digest = rounds_core::sha256(bytes.as_slice())?;
                if reply.data["sha256"] != digest {
                    return Err(invalid("host evidence digest differs"));
                }
                state.write(format!("runs/{job}/{path}"), &bytes)?;
                Ok(Evidence {
                    path: path.clone(),
                    sha256: digest,
                    bytes: bytes.len() as u64,
                    kind: if Some(filename) == screenshot {
                        "screenshot"
                    } else {
                        "log"
                    }
                    .into(),
                })
            })();
            match result {
                Ok(evidence) => {
                    self.evidence.push(evidence);
                    preferred = Some(path.clone());
                    files.push(path);
                }
                Err(error) => {
                    required_verified &= Some(filename) == screenshot;
                    errors.push(format!("{filename}: {error}"));
                }
            }
        }
        let mut detail = json!({
            "attempt":n,"class":class.name(),"settled_state":start["settled_state"],
            "reason":start["reason"],"cleanup":start["cleanup"],"waited_s":start["waited_s"],
            "screenshot_mime":start["screenshot_mime"],"files":files
        });
        if let Some(error) = start["screenshot_error"].as_str() {
            errors.push(error.into());
        }
        if !errors.is_empty() {
            detail["capture_errors"] = json!(errors);
        }
        self.events.push(event(class.name(), &attempt.step, detail, preferred));
        required_verified
    }
}

fn start_budget(deadline: Instant) -> io::Result<Duration> {
    let remaining = deadline.saturating_duration_since(Instant::now());
    if remaining.is_zero() {
        return Err(io::Error::new(io::ErrorKind::TimedOut, "child start deadline expired"));
    }
    Ok(remaining)
}

fn retry_start(
    step: &str,
    deadline: Instant,
    events: &mut Vec<InfraEvent>,
    mut proceed: impl FnMut(Duration) -> io::Result<bool>,
    mut start: impl FnMut(Duration) -> io::Result<io::Result<HostReply>>,
) -> io::Result<Option<io::Result<HostReply>>> {
    let mut wait: Option<usize> = None;
    loop {
        if !proceed(Duration::ZERO)? {
            return Ok(None);
        }
        let remaining = start_budget(deadline)?;
        let reply = start(remaining)?;
        if classify(&reply) != Class::Admission {
            return Ok(Some(reply));
        }

        let last_detail = &reply.as_ref().unwrap().data["admission"];
        let at = utc_now();
        if let Some(index) = wait {
            let detail = &mut events[index].detail;
            detail["last_utc"] = json!(at);
            detail["last_detail"] = last_detail.clone();
            detail["count"] = json!(detail["count"].as_u64().unwrap() + 1);
        } else {
            wait = Some(events.len());
            events.push(event(
                "admission-wait",
                step,
                json!({"first_utc":at,"last_utc":at,"count":1,"last_reason":"edi","last_detail":last_detail}),
                None,
            ));
        }
        let delay = Duration::from_secs(30).min(deadline.saturating_duration_since(Instant::now()));
        if !delay.is_zero() && !proceed(delay)? {
            return Ok(None);
        }
    }
}

fn wait_for_start(
    state: &State,
    id: &str,
    job: &Job<'_>,
    retirement: &mut Option<JobRetirement>,
    delay: Duration,
) -> io::Result<bool> {
    if delay.is_zero() {
        // Subscribe before child start so a retirement during the refusal is visible.
        drop(retirement.take());
        *retirement = JobRetirement::watch(state, id).ok();
    }
    let until = Instant::now() + delay;
    while Instant::now() < until {
        if job.cancellation_requested()? || job.host_interruption_requested()? {
            return Ok(false);
        }
        let interval = Duration::from_secs(1).min(until.saturating_duration_since(Instant::now()));
        if interval.is_zero() {
            break;
        }
        if let Some(watch) = retirement {
            match watch.wait(interval) {
                Ok(true) => break,
                Ok(false) => {}
                Err(_) => *retirement = None,
            }
        } else {
            std::thread::sleep(interval);
        }
    }
    Ok(!job.cancellation_requested()? && !job.host_interruption_requested()?)
}

pub(crate) fn start_in_job(
    state: &State,
    request: &mut Request<'_>,
    job: &mut Job<'_>,
    step: &str,
    slot: &str,
    deadline: Instant,
) -> io::Result<()> {
    let id = job.result_mut().job_id.clone();
    let mut events = Vec::new();
    let mut retirement = None;
    let result = start_lifecycle(request, step, slot, deadline, &mut events, |delay| {
        wait_for_start(state, &id, job, &mut retirement, delay)
    });
    job.result_mut().infra_events.extend(events);
    result
}

fn start_lifecycle(
    request: &mut Request<'_>,
    step: &str,
    slot: &str,
    deadline: Instant,
    events: &mut Vec<InfraEvent>,
    proceed: impl FnMut(Duration) -> io::Result<bool>,
) -> io::Result<()> {
    let reply = retry_start(step, deadline, events, proceed, |remaining| {
        Ok(request(&["child", "start", slot], remaining))
    })?
    .ok_or_else(|| io::Error::new(io::ErrorKind::Interrupted, "child start interrupted"))?;
    let reply = reply?;
    if reply.exit != 0 {
        return Err(io::Error::other(format!("host lifecycle Start failed: {reply:?}")));
    }
    Ok(())
}

fn start(
    state: &State,
    request: &mut Request<'_>,
    job: &str,
    slot: &str,
    deadline: Instant,
    mut proceed: impl FnMut(Duration) -> io::Result<bool>,
    mut host_clear: impl FnMut() -> io::Result<bool>,
) -> io::Result<(Class, Outcome)> {
    let path = format!("jobs/{job}/boot.json");
    let mut boot = Boot {
        schema: "rounds.boot/1".into(),
        slot: slot.into(),
        attempts: Vec::new(),
    };
    let mut outcome = Outcome::default();
    let journal = state.path(format!("jobs/{job}/steps.jsonl"))?;
    loop {
        let n = boot.attempts.len() as u32 + 1;
        let step = format!("child-start#{n}");
        let mut started = Instant::now();
        let reply = retry_start(&step, deadline, &mut outcome.events, &mut proceed, |_| {
            started = Instant::now();
            boot.attempts.push(Attempt {
                attempt: n,
                step: step.clone(),
                started_utc: utc_now(),
                class: None,
                finished_utc: None,
            });
            state.json(&path, &boot)?;
            let timeout = match start_budget(deadline) {
                Ok(timeout) => timeout,
                Err(error) => {
                    boot.attempts.pop();
                    return Err(error);
                }
            };
            let reply = request(
                &["child", "start", slot, "--job", job, "--attempt", &n.to_string()],
                START_LIMIT.min(timeout),
            );
            outcome.host_exit = reply.as_ref().map_or(1, |reply| reply.exit);
            if classify(&reply) == Class::Admission {
                boot.attempts.pop();
                state.json(&path, &boot)?;
            }
            Ok(reply)
        });
        let reply = match reply {
            Ok(Some(reply)) => reply,
            Ok(None) => return Ok((Class::Failed, outcome)),
            Err(error) if error.kind() == io::ErrorKind::TimedOut => {
                state.json(&path, &boot)?;
                outcome
                    .events
                    .push(event("timeout", &step, json!(error.to_string()), None));
                return Ok((Class::Failed, outcome));
            }
            Err(error) => return Err(error),
        };
        let class = classify(&reply);
        let started_utc = boot.attempts.last().unwrap().started_utc.clone();
        rounds_core::state::append(&journal, &json!({"step":step,"op":"start","ts":started_utc}))?;
        rounds_core::state::append(
            &journal,
            &json!({"step":step,"op":"end","ts":utc_now(),"exit_code":reply.as_ref().ok().map(|reply| reply.exit)}),
        )?;
        outcome.attempts = n;
        let attempt = boot.attempts.last_mut().unwrap();
        outcome.timings.push(StepTiming {
            name: step.clone(),
            started_utc,
            duration_ms: started.elapsed().as_millis() as u64,
            status: if class == Class::Ready { "pass" } else { "infra" }.into(),
        });
        let mut terminal = class;
        match class {
            Class::Ended | Class::Running => {
                let reply = reply.as_ref().unwrap();
                if !outcome.capture(state, request, (job, slot), attempt, class, &reply.data["start"]) {
                    terminal = Class::Failed;
                } else if class == Class::Running {
                    match host_clear() {
                        // The watcher records host instability. Finish with the captured evidence.
                        Err(_) => terminal = Class::Failed,
                        Ok(false) => terminal = Class::Uncertain,
                        Ok(true) if !hard_stop(request, slot) => {
                            outcome.events.push(event(
                                "host-command-failed",
                                &step,
                                json!("hard stop failed after boot timeout"),
                                None,
                            ));
                            terminal = Class::Uncertain;
                        }
                        Ok(true) => {}
                    }
                }
            }
            Class::Ready | Class::Internal | Class::Admission => {}
            _ => {
                outcome.events.push(event(
                    if class == Class::Uncertain {
                        "host-command-failed"
                    } else {
                        class.name()
                    },
                    &step,
                    match &reply {
                        Ok(reply) => reply.data.clone(),
                        Err(error) => json!(error.to_string()),
                    },
                    None,
                ));
                if matches!(class, Class::Timeout | Class::Reconcile) && !reconcile(request, slot, false) {
                    terminal = Class::Uncertain;
                }
            }
        }
        attempt.class = Some(class.name().into());
        attempt.finished_utc = Some(utc_now());
        state.json(&path, &boot)?;
        if n == ATTEMPTS || !matches!(terminal, Class::Ended | Class::Running) {
            return Ok((terminal, outcome));
        }
        if !host_clear()? {
            return Ok((terminal, outcome));
        }
    }
}

fn completion_status(class: Class) -> Status {
    match class {
        Class::Ready => Status::Pass,
        Class::Foreign | Class::Uncertain => Status::Quarantined,
        _ => Status::Infra,
    }
}

impl Deployment<'_> {
    pub(super) fn execute_child(&self, slots: &[LeasedSlot], job: &mut Job<'_>) -> io::Result<(Status, String)> {
        let [lease] = slots else {
            return Err(invalid("child operation requires one slot lease"));
        };
        let since = job.slot_journal_since(&lease.slot).to_owned();
        let mut stop_fault = None;
        let request = &mut |args: &[&str], timeout| match args {
            ["child", "reset", slot, released_utc] => self.settings.edi.mutate_child(
                self.state,
                slot,
                "reset",
                Some(*released_utc).filter(|time| !time.is_empty()),
                timeout,
            ),
            ["child", "stop", slot, modes @ ..] => {
                let reply =
                    self.settings
                        .edi
                        .stop_request(self.state, slot, &since, modes.first().copied(), timeout)?;
                if reply.exit == 2 && !reply.data["stop_fault"].is_null() {
                    stop_fault = Some(serde_json::from_value(reply.data["stop_fault"].clone())?);
                }
                Ok(reply)
            }
            ["child", ..] => self.settings.edi.child_request(self.state, &lease.slot, args, timeout),
            _ => self.settings.edi.request(args, &[], timeout),
        };
        let doc = job.result_mut();
        if doc.request["slot"] != lease.slot {
            return Err(invalid("child request does not match the slot lease"));
        }
        let option = match &doc.request["option"] {
            Value::Null => None,
            Value::String(option) if matches!(option.as_str(), "--hard" | "--require-clean") => Some(option.clone()),
            _ => return Err(invalid("invalid child stop option")),
        };
        let result = match doc.request["action"].as_str() {
            Some("start") => start_leased(self.state, request, lease, job),
            Some("reset") => child_leased(request, lease, job, "reset", |request, id, slot, job| {
                let exit = reset_child(self.state, request, id, slot, job)?;
                Ok((
                    one_step_class(exit),
                    Outcome {
                        host_exit: exit,
                        attempts: 1,
                        ..Outcome::default()
                    },
                ))
            }),
            Some("stop") => child_leased(request, lease, job, "stop", |request, _, slot, _| {
                Ok(stop_child(request, slot, option.as_deref()))
            }),
            _ => Err(invalid("invalid child action")),
        };
        if let Some(fault) = stop_fault {
            job.record_stop_fault(fault)?;
            crate::runner_check::capture_stop_veto(self.state, &lease.slot, job)?;
        }
        result
    }
}

fn reset_child(state: &State, request: &mut Request<'_>, id: &str, slot: &str, job: &mut Job<'_>) -> io::Result<u8> {
    let journal = state.path(format!("jobs/{id}/steps.jsonl"))?;
    let step = "child-reset";
    let started_utc = utc_now();
    let started = Instant::now();
    rounds_core::state::append(&journal, &json!({"step":step,"op":"start","ts":started_utc}))?;
    job.catch_up_host_journal()?;
    let release = job.audit_slot_reset(slot)?;
    let reply = request(
        &["child", "reset", slot, release.as_deref().unwrap_or("")],
        Duration::from_secs(300),
    );
    let exit = reply.as_ref().ok().map(|reply| reply.exit);
    let ok = exit == Some(0);
    rounds_core::state::append(
        &journal,
        &json!({"step":step,"op":"end","ts":utc_now(),"exit_code":exit}),
    )?;
    if ok {
        job.record_slot_reset(slot);
    } else {
        let detail = match reply {
            Ok(reply) => json!(reply.error.or(reply.refused_reason)),
            Err(error) => json!(error.to_string()),
        };
        job.result_mut()
            .infra_events
            .push(event("host-command-failed", step, detail, None));
    }
    job.result_mut().timings.steps.push(StepTiming {
        name: step.into(),
        started_utc,
        duration_ms: started.elapsed().as_millis() as u64,
        status: if ok { "pass" } else { "infra" }.into(),
    });
    Ok(exit.unwrap_or(1))
}

pub(crate) fn start_leased(
    state: &State,
    request: &mut Request<'_>,
    lease: &LeasedSlot,
    job: &mut Job<'_>,
) -> io::Result<(Status, String)> {
    child_leased(request, lease, job, "start", |request, id, slot, job| {
        let reset_exit = if lease.reset && !job.cancellation_requested()? {
            reset_child(state, request, id, slot, job)?
        } else {
            0
        };
        let (class, outcome) = if reset_exit == 0 {
            let deadline = Instant::now() + START_LIMIT * ATTEMPTS;
            let mut retirement = None;
            start(
                state,
                request,
                id,
                slot,
                deadline,
                |delay| wait_for_start(state, id, job, &mut retirement, delay),
                || {
                    job.catch_up_host_journal()?;
                    Ok(!job.host_interruption_requested()?)
                },
            )?
        } else {
            (
                Class::Failed,
                Outcome {
                    host_exit: reset_exit,
                    ..Outcome::default()
                },
            )
        };
        Ok((class, outcome))
    })
}

fn one_step_class(exit: u8) -> Class {
    match exit {
        0 => Class::Ready,
        64 => Class::Internal,
        _ => Class::Failed,
    }
}

fn stop_child(request: &mut Request<'_>, slot: &str, option: Option<&str>) -> (Class, Outcome) {
    let mut args = vec!["child", "stop", slot];
    args.extend(option);
    let hard = option == Some("--hard");
    let limit = if hard { HOST_LIMIT } else { Duration::from_secs(300) };
    let reply = request(&args, limit);
    let exit = reply.as_ref().map_or(1, |reply| reply.exit);
    let mut outcome = Outcome {
        host_exit: exit,
        attempts: 1,
        ..Outcome::default()
    };
    if reply.as_ref().err().and_then(foreign_change).is_some() {
        return (Class::Foreign, outcome);
    }
    let class = if hard && exit == 1 {
        Class::Uncertain
    } else {
        one_step_class(exit)
    };
    if let Ok(reply) = &reply
        && exit == 0
    {
        outcome.summary = reply.data["message"].as_str().map(str::to_owned);
    }
    if exit != 0 {
        let timed_out = reply.as_ref().is_err_and(|err| err.kind() == io::ErrorKind::TimedOut);
        let detail = match reply {
            Ok(reply) => json!(reply.refused_reason.or(reply.error)),
            Err(err) => json!(err.to_string()),
        };
        let kind = if timed_out { "timeout" } else { "host-command-failed" };
        outcome.events.push(event(kind, "host child stop", detail, None));
    }
    (class, outcome)
}

fn child_leased(
    request: &mut Request<'_>,
    lease: &LeasedSlot,
    job: &mut Job<'_>,
    action: &str,
    run: impl FnOnce(&mut Request<'_>, &str, &str, &mut Job<'_>) -> io::Result<(Class, Outcome)>,
) -> io::Result<(Status, String)> {
    let slot = &lease.slot;
    let id = job.result_mut().job_id.clone();
    job.record_resource(rounds_core::recovery::Resource {
        kind: "host-step".into(),
        slot: slot.clone(),
        since_utc: utc_now(),
    })?;
    let mut refusal = None;
    let request = &mut |args: &[&str], timeout| remember_refusal(request, &mut refusal, args, timeout);
    let (mut class, mut outcome) = run(request, &id, slot, job)?;
    let guard_refused = refusal.is_some();
    if let Some(refusal) = refusal {
        class = Class::Foreign;
        outcome.host_exit = 2;
        outcome.events.retain(|event| event.kind != "foreign-change");
        outcome.events.push(refusal);
    }
    job.release_resource("host-step", slot)?;
    let result = job.result_mut();
    let status = completion_status(class);
    let after = match class {
        Class::Foreign if guard_refused => "unknown",
        Class::Ready if action == "start" => "running",
        Class::Ready => "shut off",
        Class::Ended | Class::Running | Class::Foreign | Class::Timeout | Class::Reconcile | Class::Destroyed => {
            "shut off"
        }
        _ => "unknown",
    };
    result.block.insert(
        "child".into(),
        json!({
            "slot":slot,"action":action,"domain_state_before":"unknown","domain_state_after":after,
            "attempts":outcome.attempts,"host_exit":outcome.host_exit,"runner_check":null
        }),
    );
    result.infra_events.extend(outcome.events);
    result.evidence.extend(outcome.evidence);
    result.timings.steps.extend(outcome.timings);
    Ok((status, outcome.summary.unwrap_or_else(|| class.name().into())))
}

pub(crate) struct BootRecovery;

impl rounds_core::recovery::RecoveryHook for BootRecovery {
    fn kind(&self) -> &'static str {
        "host-step"
    }

    fn recover(
        &self,
        job: &rounds_core::job::JobRecord,
        resource: &rounds_core::recovery::Resource,
        ctx: &mut rounds_core::recovery::RecoveryCtx<'_>,
    ) -> io::Result<rounds_core::recovery::HookOutcome> {
        use rounds_core::recovery::HookOutcome;
        let path = ctx.state.path(format!("jobs/{}/boot.json", job.spec.job_id))?;
        let bytes = match std::fs::read(path) {
            Ok(bytes) => bytes,
            Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(HookOutcome::default()),
            Err(error) => return Err(error),
        };
        let boot: Boot = serde_json::from_slice(&bytes)?;
        if boot.schema != "rounds.boot/1" || boot.slot != resource.slot {
            return Err(invalid("invalid boot recovery record"));
        }
        if !unfinished(&boot) {
            return Ok(HookOutcome::default());
        }
        let mut refusal = None;
        let stopped = Deployment::load(ctx.state).is_ok_and(|deployment| {
            let request = &mut |args: &[&str], timeout| {
                deployment
                    .settings
                    .edi
                    .child_request(ctx.state, &resource.slot, args, timeout)
            };
            reconcile(
                &mut |args, timeout| remember_refusal(request, &mut refusal, args, timeout),
                &resource.slot,
                true,
            )
        });
        Ok(HookOutcome {
            quarantine: (!stopped).then(|| {
                if refusal.is_some() {
                    "foreign-change"
                } else {
                    "uncertain-guest"
                }
                .into()
            }),
            infra_events: refusal.into_iter().collect(),
            ..HookOutcome::default()
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;

    const JOB: &str = "child-20261204T180000Z-00000001";

    struct Fixture(std::path::PathBuf, State);

    impl Fixture {
        fn new(name: &str) -> Self {
            let root = std::env::temp_dir().join(format!("pt27-{name}-{}", std::process::id()));
            fs::create_dir_all(root.join("src/.git")).unwrap();
            fs::create_dir_all(root.join("tmp")).unwrap();
            let state = State::open(&root).unwrap();
            Self(root, state)
        }

        fn boot(&self) -> Boot {
            serde_json::from_slice(&fs::read(self.1.path(format!("jobs/{JOB}/boot.json")).unwrap()).unwrap()).unwrap()
        }
    }

    impl Drop for Fixture {
        fn drop(&mut self) {
            fs::remove_dir_all(&self.0).unwrap();
        }
    }

    fn reply(exit: u8, data: Value) -> HostReply {
        HostReply {
            exit,
            data,
            refused_reason: None,
            error: None,
        }
    }

    fn failed(exit: u8, cleanup: &str, state: &str, reason: &str) -> HostReply {
        reply(
            exit,
            json!({"start":{
                "cleanup":cleanup,"settled_state":state,"reason":reason,"waited_s":900
            }}),
        )
    }

    fn evidence(path: &str) -> HostReply {
        let data = path.rsplit('/').next().unwrap();
        reply(
            0,
            json!({"contents":data,"sha256":rounds_core::sha256(data.as_bytes()).unwrap()}),
        )
    }

    #[test]
    fn stop_timeout_quarantines_only_a_hard_stop() {
        for (option, limit, expected) in [
            ("--hard", Duration::from_secs(120), Status::Quarantined),
            ("--require-clean", Duration::from_secs(300), Status::Infra),
        ] {
            let (class, outcome) = stop_child(
                &mut |args, timeout| {
                    assert_eq!(args, ["child", "stop", "c04", option]);
                    assert_eq!(timeout, limit);
                    Err(io::Error::new(io::ErrorKind::TimedOut, "deadline"))
                },
                "c04",
                Some(option),
            );
            assert_eq!(completion_status(class), expected);
            assert_eq!(outcome.events[0].kind, "timeout");
        }
    }

    #[test]
    fn host_command_failures_that_leave_the_guest_running_do_not_retry() {
        use rounds_core::exchange::Exchange;
        use rounds_core::host::{Commands, StartConfig, start_child};

        struct FailedBoot {
            fault: &'static str,
            started: bool,
        }

        impl Commands for FailedBoot {
            fn run(&mut self, args: &[&str]) -> io::Result<Exchange> {
                let (exit, stdout) = match args {
                    ["virsh", "list", ..] => (0, ""),
                    ["virsh", "domstate", _] if self.started => (0, "running"),
                    ["virsh", "domstate", _] => (0, "shut off"),
                    ["systemctl", "is-active", ..] => (0, ""),
                    ["virsh", "start", _] => {
                        self.started = true;
                        (i32::from(self.fault == "virsh"), "")
                    }
                    ["virsh", "qemu-agent-command", ..] if self.fault == "transport" => {
                        return Err(io::Error::new(io::ErrorKind::BrokenPipe, "agent transport failed"));
                    }
                    ["virsh", "qemu-agent-command", ..] if self.fault == "json" => (0, "not json"),
                    _ => panic!("unexpected host-side command {args:?}"),
                };
                Ok(Exchange {
                    exit: Some(exit),
                    stdout: Some(stdout.into()),
                    ..Exchange::default()
                })
            }
        }

        for fault in ["virsh", "transport", "json"] {
            let fixture = Fixture::new(fault);
            let host_reply = crate::host::start_wire_fixture(start_child(
                &mut FailedBoot { fault, started: false },
                &StartConfig {
                    slot: "c04",
                    root: &fixture.0,
                    mdev: "unused",
                    swtpm_root: &fixture.0,
                    agent_timeout: Duration::from_secs(5),
                },
                |_| panic!("unexpected TPM setup"),
                |_| panic!("unexpected agent wait"),
            ));
            assert_eq!(host_reply.exit, 1);
            assert_eq!(host_reply.data["start"]["cleanup"], "kept-running");
            assert_eq!(host_reply.data["start"]["failure_kind"], "command");
            let mut first = Some(host_reply);
            let (class, outcome) = start(
                &fixture.1,
                &mut |args, _| match args {
                    ["child", "start", "c04", "--job", JOB, "--attempt", "1"] => Ok(first.take().unwrap()),
                    _ => panic!("{fault}: unexpected host call {args:?}"),
                },
                JOB,
                "c04",
                Instant::now() + START_LIMIT * ATTEMPTS,
                |_| Ok(true),
                || Ok(true),
            )
            .unwrap();
            assert_eq!(completion_status(class), Status::Infra);
            assert_eq!(outcome.attempts, 1);
            assert_eq!(outcome.events[0].kind, "host-command-failed");
        }
    }

    #[test]
    fn crashed_boot_retries_after_verified_evidence() {
        check_shut_off_boot("crashed", Class::Ready, 2, "boot-retry");
    }

    #[test]
    fn destroyed_boot_quarantines_without_retry() {
        check_shut_off_boot("destroyed", Class::Foreign, 1, "foreign-change");
    }

    fn check_shut_off_boot(reason: &str, expected: Class, attempts: u32, event_kind: &str) {
        use rounds_core::exchange::Exchange;
        use rounds_core::host::{Commands, StartConfig, start_child};

        struct ShutOffBoot<'a>(&'a str);

        impl Commands for ShutOffBoot<'_> {
            fn run(&mut self, args: &[&str]) -> io::Result<Exchange> {
                let (exit, stdout) = match args {
                    ["virsh", "domstate", _, "--reason"] => (0, self.0),
                    ["virsh", "domstate", _] => (0, "shut off"),
                    ["virsh", "list", ..]
                    | ["virsh", "start", _]
                    | ["systemctl", "is-active", ..]
                    | ["systemctl", "stop" | "reset-failed", _] => (0, ""),
                    ["virsh", "qemu-agent-command", ..] => (1, ""),
                    _ => panic!("unexpected host-side command {args:?}"),
                };
                Ok(Exchange {
                    exit: Some(exit),
                    stdout: Some(stdout.into()),
                    ..Exchange::default()
                })
            }
        }

        let fixture = Fixture::new(reason);
        let reason = format!("shut off ({reason})");
        let host_reply = crate::host::start_wire_fixture(start_child(
            &mut ShutOffBoot(&reason),
            &StartConfig {
                slot: "c04",
                root: &fixture.0,
                mdev: "unused",
                swtpm_root: &fixture.0,
                agent_timeout: Duration::from_secs(5),
            },
            |_| panic!("unexpected TPM setup"),
            |_| panic!("unexpected agent wait"),
        ));
        assert_eq!(host_reply.exit, 1);
        assert_eq!(host_reply.data["start"]["cleanup"], "tpm-stopped");
        assert_eq!(host_reply.data["start"]["reason"], reason);

        let mut first = Some(host_reply);
        let (class, outcome) = start(
            &fixture.1,
            &mut |args, _| {
                Ok(match args {
                    ["child", "start", "c04", "--job", JOB, "--attempt", "1"] => first.take().unwrap(),
                    ["get", path] if attempts == 2 && path.contains("/start-1/") => evidence(path),
                    ["child", "start", "c04", "--job", JOB, "--attempt", "2"] if attempts == 2 => {
                        for name in ["domstate.txt", "qemu-tail.txt"] {
                            let path = fixture
                                .1
                                .path(format!("runs/{JOB}/evidence/host/start-1/{name}"))
                                .unwrap();
                            assert_eq!(fs::read_to_string(path).unwrap(), name);
                        }
                        reply(0, Value::Null)
                    }
                    _ => panic!("unexpected host call {args:?}"),
                })
            },
            JOB,
            "c04",
            Instant::now() + START_LIMIT * ATTEMPTS,
            |_| Ok(true),
            || Ok(true),
        )
        .unwrap();
        assert_eq!(class.name(), expected.name());
        assert_eq!(completion_status(class), completion_status(expected));
        assert_eq!(outcome.attempts, attempts);
        assert_eq!(outcome.events.len(), 1);
        assert_eq!(outcome.events[0].kind, event_kind);
    }

    #[test]
    fn missing_required_evidence_prevents_retry_and_preserves_verified_files() {
        for missing in ["domstate.txt", "qemu-tail.txt"] {
            let fixture = Fixture::new(missing);
            let (class, outcome) = start(
                &fixture.1,
                &mut |args, _| {
                    Ok(match args {
                        ["child", "start", "c04", "--job", JOB, "--attempt", "1"] => {
                            failed(3, "tpm-stopped", "shut off", "shut off (shutdown)")
                        }
                        ["get", path] if path.ends_with(missing) && missing == "domstate.txt" => reply(1, Value::Null),
                        ["get", path] if path.ends_with(missing) => {
                            reply(0, json!({"contents":"corrupted","sha256":"wrong"}))
                        }
                        ["get", path] => evidence(path),
                        _ => panic!("retried without required evidence: {args:?}"),
                    })
                },
                JOB,
                "c04",
                Instant::now() + START_LIMIT * ATTEMPTS,
                |_| Ok(true),
                || Ok(true),
            )
            .unwrap();
            assert_eq!(completion_status(class), Status::Infra);
            assert_eq!(outcome.attempts, 1);
            assert_eq!(outcome.evidence.len(), 1);
            let event = &outcome.events[0];
            assert_eq!(event.evidence.as_ref(), Some(&outcome.evidence[0].path));
            assert!(event.detail["capture_errors"][0].as_str().unwrap().starts_with(missing));
        }
    }

    #[test]
    fn optional_screenshot_failure_allows_retry() {
        let fixture = Fixture::new("optional-screenshot");
        let (class, outcome) = start(
            &fixture.1,
            &mut |args, _| {
                Ok(match args {
                    ["child", "start", "c04", "--job", JOB, "--attempt", "1"] => {
                        let mut failure = failed(1, "kept-running", "running", "");
                        failure.data["start"]["failure_kind"] = json!(StartFailureKind::ReadinessDeadline);
                        failure.data["start"]["screenshot"] = json!("screenshot.png");
                        failure
                    }
                    ["get", path] if path.ends_with("screenshot.png") => reply(1, Value::Null),
                    ["get", path] => evidence(path),
                    ["child", "stop", "c04", "--hard"] | ["child", "start", "c04", "--job", JOB, "--attempt", "2"] => {
                        reply(0, Value::Null)
                    }
                    _ => panic!("unexpected host call {args:?}"),
                })
            },
            JOB,
            "c04",
            Instant::now() + START_LIMIT * ATTEMPTS,
            |_| Ok(true),
            || Ok(true),
        )
        .unwrap();
        assert_eq!(completion_status(class), Status::Pass);
        assert_eq!(outcome.attempts, 2);
        assert_eq!(outcome.evidence.len(), 2);
        assert!(
            outcome.events[0].detail["capture_errors"][0]
                .as_str()
                .unwrap()
                .starts_with("screenshot.png")
        );
    }

    #[test]
    fn needs_reset_lease_replaces_stale_child_before_any_start() {
        for reset_exit in [0, 1] {
            let fixture = Fixture::new(if reset_exit == 0 { "reset-pass" } else { "reset-fail" });
            let mut spec: rounds_core::result::Document =
                serde_json::from_str(include_str!("../../../../../tests/fixtures/results/run.json")).unwrap();
            spec.timings.steps.clear();
            spec.infra_events.clear();
            let mut job = fixture.1.scheduler().unwrap().create_admitted(spec).unwrap();
            let id = job.result_mut().job_id.clone();
            fixture
                .1
                .json(
                    "state/slots/c04.json",
                    &json!({
                        "schema":"rounds.slot/1", "slot":"c04", "state":"leased", "lease_job":id,
                        "leased_utc":utc_now(), "updated_utc":utc_now(),
                    }),
                )
                .unwrap();
            let lease = LeasedSlot {
                slot: "c04".into(),
                reset: true,
            };
            let mut stale = true;
            let (status, _) = start_leased(
                &fixture.1,
                &mut |args, timeout| {
                    Ok(match args {
                        ["child", "reset", "c04", ""] => {
                            assert!(stale);
                            assert_eq!(timeout, Duration::from_secs(300));
                            assert!(!fixture.1.path(format!("jobs/{id}/boot.json")).unwrap().exists());
                            stale = reset_exit != 0;
                            reply(reset_exit, Value::Null)
                        }
                        ["child", "start", "c04", "--job", _, "--attempt", "1"] => {
                            assert!(!stale, "stale child must never boot");
                            reply(0, Value::Null)
                        }
                        _ => panic!("unexpected host call {args:?}"),
                    })
                },
                &lease,
                &mut job,
            )
            .unwrap();
            let result = job.result_mut();
            assert_eq!(result.timings.steps[0].name, "child-reset");
            if reset_exit == 0 {
                assert_eq!(status, Status::Pass);
                assert_eq!(result.timings.steps[1].name, "child-start#1");
            } else {
                assert_eq!(status, Status::Infra);
                assert_eq!(result.block["child"]["attempts"], 0);
                assert_eq!(result.infra_events[0].step, "child-reset");
            }
        }
    }

    #[test]
    fn exit_three_retries_and_records_the_failure() {
        let fixture = Fixture::new("exit-three");
        let (class, outcome) = start(
            &fixture.1,
            &mut |args, _| {
                Ok(match args {
                    ["child", "start", "c04", "--job", JOB, "--attempt", "1"] => {
                        failed(3, "tpm-stopped", "shut off", "shut off (shutdown)")
                    }
                    ["child", "start", "c04", "--job", JOB, "--attempt", "2"] => reply(0, Value::Null),
                    ["get", path] if path.contains("/start-1/") => evidence(path),
                    _ => panic!("unexpected host call {args:?}"),
                })
            },
            JOB,
            "c04",
            Instant::now() + START_LIMIT * ATTEMPTS,
            |_| Ok(true),
            || Ok(true),
        )
        .unwrap();
        assert_eq!(class.name(), "ready");
        assert_eq!(outcome.attempts, 2);
        assert_eq!(outcome.events.len(), 1);
        assert_eq!(outcome.events[0].kind, "boot-retry");
        assert_eq!(
            outcome.events[0].evidence.as_deref(),
            Some("evidence/host/start-1/qemu-tail.txt")
        );
        assert_eq!(outcome.events[0].detail["files"].as_array().unwrap().len(), 2);
        assert_eq!(fixture.boot().attempts[1].class.as_deref(), Some("ready"));
    }

    #[test]
    fn running_timeout_captures_screenshot_before_stop_and_then_retries() {
        let fixture = Fixture::new("running");
        let mut captured = false;
        let mut stopped = false;
        let (class, outcome) = start(
            &fixture.1,
            &mut |args, limit| {
                Ok(match args {
                    ["child", "start", "c04", "--job", JOB, "--attempt", "1"] => {
                        assert_eq!(limit, Duration::from_secs(1080));
                        let mut reply = failed(1, "kept-running", "running", "running (booted)");
                        reply.data["start"]["failure_kind"] = json!(StartFailureKind::ReadinessDeadline);
                        reply.data["start"]["screenshot"] = json!("screenshot.png");
                        reply.data["start"]["screenshot_mime"] = json!("image/png");
                        reply
                    }
                    ["child", "start", "c04", "--job", JOB, "--attempt", "2"] if stopped => reply(0, Value::Null),
                    ["get", path] if path.ends_with("screenshot.png") => {
                        captured = true;
                        let data = [137, 80, 78, 71];
                        reply(
                            0,
                            json!({
                                "base64":rounds_core::exchange::encode_qga_output(&data),
                                "sha256":rounds_core::sha256(data.as_slice()).unwrap()
                            }),
                        )
                    }
                    ["get", path] if path.contains("/start-1/") => evidence(path),
                    ["child", "stop", "c04", "--hard"] if captured && !stopped => {
                        stopped = true;
                        reply(0, Value::Null)
                    }
                    _ => panic!("unexpected host call {args:?}"),
                })
            },
            JOB,
            "c04",
            Instant::now() + START_LIMIT * ATTEMPTS,
            |_| Ok(true),
            || Ok(true),
        )
        .unwrap();
        assert_eq!(class.name(), "ready");
        assert!(stopped);
        assert_eq!(outcome.events.len(), 1);
        assert_eq!(outcome.events[0].kind, "first-boot-failed");
        let path = outcome.events[0].evidence.as_ref().unwrap();
        assert_eq!(path, "evidence/host/start-1/screenshot.png");
        assert_eq!(
            fs::read(fixture.1.path(format!("runs/{JOB}/{path}")).unwrap()).unwrap(),
            [137, 80, 78, 71]
        );
    }

    #[test]
    fn exhaustion_returns_infra_with_evidence_for_every_attempt() {
        let fixture = Fixture::new("exhausted");
        let mut starts = 0;
        let (class, outcome) = start(
            &fixture.1,
            &mut |args, _| {
                Ok(match args {
                    ["child", "start", "c04", "--job", JOB, "--attempt", attempt] => {
                        starts += 1;
                        assert_eq!(*attempt, starts.to_string());
                        assert!(starts <= 3, "retried after exhausting all three attempts");
                        failed(3, "tpm-stopped", "shut off", "shut off (shutdown)")
                    }
                    ["get", path] => evidence(path),
                    _ => panic!("unexpected host call {args:?}"),
                })
            },
            JOB,
            "c04",
            Instant::now() + START_LIMIT * ATTEMPTS,
            |_| Ok(true),
            || Ok(true),
        )
        .unwrap();
        assert_eq!(completion_status(class), Status::Infra);
        assert_eq!(starts, 3);
        assert_eq!(outcome.attempts, 3);
        assert_eq!(outcome.events.len(), 3);
        assert_eq!(outcome.evidence.len(), 6);
        for (index, event) in outcome.events.iter().enumerate() {
            assert_eq!(event.kind, "boot-retry");
            assert_eq!(event.detail["attempt"], index + 1);
            assert_eq!(
                event.evidence,
                Some(format!("evidence/host/start-{}/qemu-tail.txt", index + 1))
            );
        }
        assert_eq!(fixture.boot().attempts.len(), 3);
    }

    #[test]
    fn reply_classification_uses_cleanup_and_reason() {
        for (exit, cleanup, state, reason, want) in [
            (3, "tpm-stopped", "shut off", "shut off (shutdown)", "boot-retry"),
            (1, "tpm-stopped", "shut off", "shut off (crashed)", "boot-retry"),
            (1, "kept-running", "running", "", "host-command-failed"),
            (1, "tpm-stopped", "shut off", "shut off (destroyed)", "foreign-change"),
            (1, "tpm-stopped", "shut off", "shut off (failed)", "host-command-failed"),
            (1, "destroyed", "shut off", "paused (crashed)", "host-command-failed"),
            (1, "left", "shut off", "", "uncertain-guest"),
            (1, "failed", "running", "", "uncertain-guest"),
            (2, "", "", "", "host-command-failed"),
            (64, "", "", "", "internal"),
        ] {
            assert_eq!(classify(&Ok(failed(exit, cleanup, state, reason))).name(), want);
        }
    }

    #[test]
    fn retired_job_wakes_all_capacity_waiters_before_timer() {
        let fixture = Fixture::new("capacity-retirement");
        let mut draft: rounds_core::result::Document =
            serde_json::from_str(include_str!("../../../../../tests/fixtures/results/build.json")).unwrap();
        draft.evidence.clear();
        let other_job = fixture.1.scheduler().unwrap().create_admitted(draft).unwrap();
        for name in ["first", "second"] {
            fs::create_dir(fixture.1.path(format!("jobs/{name}")).unwrap()).unwrap();
        }
        let first = JobRetirement::watch(&fixture.1, "first").unwrap();
        let second = JobRetirement::watch(&fixture.1, "second").unwrap();
        let timeout = Duration::from_millis(1);
        assert!(!first.wait(timeout).unwrap());
        assert!(!second.wait(timeout).unwrap());
        other_job.finish(Status::Infra, "fake job ended").unwrap();
        assert!(
            first.wait(timeout).unwrap(),
            "first waiting start missed job retirement"
        );
        assert!(
            second.wait(timeout).unwrap(),
            "second waiting start missed job retirement"
        );
    }

    #[test]
    fn xid_at_failed_boot_boundary_quarantines_before_retry() {
        check_failed_boot_journal("retry-xid", false, BoundaryResult::Xid);
    }

    #[test]
    fn readiness_timeout_xid_captures_and_quarantines_before_hard_stop() {
        check_failed_boot_journal("readiness-xid", true, BoundaryResult::Xid);
    }

    #[test]
    fn readiness_timeout_without_xid_captures_stops_and_retries() {
        check_failed_boot_journal("readiness-clear", true, BoundaryResult::Clear);
    }

    #[test]
    fn readiness_timeout_journal_failure_finishes_as_host_instability() {
        check_failed_boot_journal("readiness-journal-error", true, BoundaryResult::Error);
    }

    #[derive(Clone, Copy, PartialEq, Eq)]
    enum BoundaryResult {
        Clear,
        Xid,
        Error,
    }

    fn check_failed_boot_journal(name: &str, readiness_timeout: bool, boundary_result: BoundaryResult) {
        use rounds_core::host::xid::{Feed, Row};
        use rounds_core::job::{JobRecord, Measurement};
        use rounds_core::queue::{SlotBackend, run_local_with};
        use rounds_core::result::{Document, Pending};
        use std::collections::{BTreeMap, VecDeque};
        use std::sync::{
            Arc,
            atomic::{AtomicU32, Ordering},
        };

        const MDEV: &str = "d09191a1-9f2a-4b1e-aa85-1eb870637d73";
        const XID: &str = "NVRM: Xid (PCI:0000:01:00): 43, pid=123";
        struct Journal {
            slots: BTreeMap<String, String>,
            boundary: Arc<AtomicU32>,
            boundary_result: BoundaryResult,
            rows: VecDeque<Row>,
        }
        impl Feed for Journal {
            fn begin_boundary(&mut self) -> io::Result<()> {
                let (message, historical) = match self.boundary.fetch_add(1, Ordering::SeqCst) + 1 {
                    1 => (format!("nvidia-vgpu-mgr[123]: started {MDEV}"), true),
                    2 if self.boundary_result == BoundaryResult::Xid => (XID.into(), false),
                    2 if self.boundary_result == BoundaryResult::Error => {
                        return Err(io::Error::other("fake journal disconnected"));
                    }
                    _ => return Ok(()),
                };
                self.rows.push_back(Row {
                    message,
                    historical,
                    timestamp_us: None,
                });
                Ok(())
            }
            fn boundary_reached(&self) -> bool {
                self.rows.is_empty()
            }
            fn slots(&self) -> &BTreeMap<String, String> {
                &self.slots
            }
            fn next(&mut self) -> io::Result<Option<Row>> {
                Ok(self.rows.pop_front())
            }
        }

        struct Backend<'a> {
            state: &'a State,
            boundary: Arc<AtomicU32>,
            readiness_timeout: bool,
            boundary_result: BoundaryResult,
        }
        impl SlotBackend for Backend<'_> {
            fn slots(&self) -> &[&str] {
                &["c04"]
            }
            fn supports(&self, kind: &str) -> bool {
                kind == "child"
            }
            fn journal(&self, _: &str) -> io::Result<Option<Box<dyn Feed>>> {
                Ok(Some(Box::new(Journal {
                    slots: [("c04".into(), MDEV.into())].into(),
                    boundary: Arc::clone(&self.boundary),
                    boundary_result: self.boundary_result,
                    rows: VecDeque::new(),
                })))
            }
            fn run(&self, _: &str, _: bool, _: &mut Job<'_>) -> io::Result<(Status, String)> {
                unreachable!()
            }
            fn execute(&self, slots: &[LeasedSlot], job: &mut Job<'_>) -> io::Result<(Status, String)> {
                let mut stopped = false;
                let result = start_leased(
                    self.state,
                    &mut |args, _| {
                        Ok(match args {
                            ["child", "start", "c04", "--job", JOB, "--attempt", "1"] if self.readiness_timeout => {
                                let mut reply = failed(1, "kept-running", "running", "running (booted)");
                                reply.data["start"]["failure_kind"] = json!(StartFailureKind::ReadinessDeadline);
                                reply.data["start"]["screenshot"] = json!("screenshot.png");
                                reply.data["start"]["screenshot_mime"] = json!("image/png");
                                reply
                            }
                            ["child", "start", "c04", "--job", JOB, "--attempt", "1"] => {
                                failed(3, "tpm-stopped", "shut off", "shut off (shutdown)")
                            }
                            ["get", path] if path.contains("/start-1/") => evidence(path),
                            ["child", "stop", "c04", "--hard"]
                                if self.boundary_result == BoundaryResult::Clear && !stopped =>
                            {
                                assert_eq!(
                                    self.boundary.load(Ordering::SeqCst),
                                    2,
                                    "hard stop preceded the Xid sample"
                                );
                                assert!(
                                    self.state
                                        .path(format!("runs/{JOB}/evidence/host/start-1/screenshot.png"))
                                        .unwrap()
                                        .is_file()
                                );
                                stopped = true;
                                reply(0, Value::Null)
                            }
                            ["child", "start", "c04", "--job", JOB, "--attempt", "2"]
                                if self.boundary_result == BoundaryResult::Clear && stopped =>
                            {
                                assert_eq!(self.boundary.load(Ordering::SeqCst), 3, "retry preceded the Xid sample");
                                reply(0, Value::Null)
                            }
                            _ => panic!("unexpected host call {args:?}"),
                        })
                    },
                    &slots[0],
                    job,
                );
                if self.boundary_result == BoundaryResult::Error && result.is_ok() {
                    let boot: Boot =
                        serde_json::from_slice(&fs::read(self.state.path(format!("jobs/{JOB}/boot.json"))?)?)?;
                    assert_eq!(boot.attempts.len(), 1);
                    assert_eq!(boot.attempts[0].class.as_deref(), Some("first-boot-failed"));
                    assert!(boot.attempts[0].finished_utc.is_some());
                }
                result
            }
        }

        let fixture = Fixture::new(name);
        let state = &fixture.1;
        state.json("state/custody.json", &json!({})).unwrap();
        let mut draft: Document =
            serde_json::from_str(include_str!("../../../../../tests/fixtures/results/build.json")).unwrap();
        draft.kind = "child".into();
        draft.job_id = JOB.into();
        draft.request = json!({"action":"start","slot":"c04"});
        let result = run_local_with(
            state,
            &Backend {
                state,
                boundary: Arc::new(AtomicU32::new(0)),
                readiness_timeout,
                boundary_result,
            },
            Pending::from(&draft),
            None,
            || {
                Ok((
                    state.scheduler()?,
                    Some(Measurement {
                        cpu_percent: 5.0,
                        cpus: 32,
                        total_memory: 128 << 30,
                        available_memory: 100 << 30,
                        free_bytes: 500 << 30,
                    }),
                ))
            },
            || panic!("fixture unexpectedly refused local admission"),
        )
        .unwrap();
        if readiness_timeout {
            let failure = &result.infra_events[0];
            assert_eq!(failure.kind, "first-boot-failed");
            assert_eq!(failure.detail["files"].as_array().unwrap().len(), 3);
            assert_eq!(
                failure.evidence.as_deref(),
                Some("evidence/host/start-1/screenshot.png")
            );
        }
        let slot: Value =
            serde_json::from_slice(&fs::read(state.path("state/slots/c04.json").unwrap()).unwrap()).unwrap();
        if boundary_result == BoundaryResult::Error {
            assert_eq!(result.status, Status::Infra);
            assert_eq!(result.summary, "host-instability");
            assert_eq!(result.block["child"]["attempts"], 1);
            assert!(result.infra_events.iter().any(|event| event.kind == "host-instability"));
            assert!(result.evidence.iter().any(|evidence| evidence.kind == "screenshot"));
            let published: Document =
                serde_json::from_slice(&fs::read(state.path(format!("runs/{JOB}/result.json")).unwrap()).unwrap())
                    .unwrap();
            assert_eq!(published.status, Status::Infra);
            let record: JobRecord =
                serde_json::from_slice(&fs::read(state.path(format!("runs/{JOB}/logs/job.json")).unwrap()).unwrap())
                    .unwrap();
            assert!(record.resources.is_empty());
            assert_eq!(slot["state"], "needs-reset");
            assert!(slot["lease_job"].is_null());
            return;
        }
        if boundary_result == BoundaryResult::Clear {
            assert_eq!(result.status, Status::Pass);
            assert_eq!(result.block["child"]["attempts"], 2);
            assert_ne!(slot["state"], "quarantined");
            return;
        }
        assert_eq!(result.status, Status::Quarantined);
        assert_eq!(result.summary, "xid");
        assert_eq!(result.block["child"]["attempts"], 1);
        let journal = result.evidence.iter().find(|row| row.kind == "journal").unwrap();
        assert_eq!(
            fs::read_to_string(state.path(format!("runs/{JOB}/{}", journal.path)).unwrap()).unwrap(),
            XID,
        );
        assert_eq!(slot["state"], "quarantined");
        assert_eq!(slot["quarantine"]["xid"], 43);
    }

    #[test]
    fn admission_refusal_reuses_attempt_one() {
        let fixture = Fixture::new("admission");
        let mut starts = 0;
        let first = json!({"failed_conditions":["mem_available"],"mem_available_kib":7 << 20});
        let latest = json!({"failed_conditions":["gpu_free"],"gpu_free_mib":512});
        let (class, outcome) = start(
            &fixture.1,
            &mut |args, _| {
                assert_eq!(args, ["child", "start", "c04", "--job", JOB, "--attempt", "1"]);
                starts += 1;
                Ok(match starts {
                    1 => reply(2, json!({"admission":first})),
                    2 => reply(2, json!({"admission":latest})),
                    _ => reply(0, json!({"admission":{"gpu_free_mib":2048}})),
                })
            },
            JOB,
            "c04",
            Instant::now() + START_LIMIT * ATTEMPTS,
            |_| Ok(true),
            || Ok(true),
        )
        .unwrap();
        assert_eq!(class.name(), "ready");
        assert_eq!(outcome.attempts, 1);
        assert_eq!(outcome.events.len(), 1);
        let event = &outcome.events[0];
        assert_eq!(event.kind, "admission-wait");
        assert_eq!(event.step, "child-start#1");
        assert_eq!(event.detail["last_reason"], "edi");
        assert_eq!(event.detail["last_detail"], latest);
        assert_eq!(event.detail["count"], 2);
        assert!(event.detail["first_utc"].as_str().unwrap() <= event.detail["last_utc"].as_str().unwrap());
    }

    #[test]
    fn snapshot_and_restart_start_wait_for_edi_admission() {
        for step in ["snapshot-start", "restart-start"] {
            let mut starts = 0;
            let mut waits = Vec::new();
            let mut events = Vec::new();
            let admission = json!({"failed_conditions":["cpu_quota"]});
            start_lifecycle(
                &mut |args, remaining| {
                    assert_eq!(args, ["child", "start", "c01"]);
                    assert!(remaining <= Duration::from_secs(60));
                    starts += 1;
                    Ok(if starts == 1 {
                        reply(2, json!({"admission":admission}))
                    } else {
                        reply(0, json!({}))
                    })
                },
                step,
                "c01",
                Instant::now() + Duration::from_secs(60),
                &mut events,
                |delay| {
                    if !delay.is_zero() {
                        waits.push(delay);
                    }
                    Ok(true)
                },
            )
            .unwrap();
            assert_eq!(starts, 2);
            assert_eq!(waits, [Duration::from_secs(30)]);
            assert_eq!(events.len(), 1);
            assert_eq!(events[0].kind, "admission-wait");
            assert_eq!(events[0].step, step);
            assert_eq!(events[0].detail["last_detail"], admission);
        }
    }

    #[test]
    fn job_start_non_admission_refusal_does_not_wait() {
        let mut starts = 0;
        let mut events = Vec::new();
        let error = start_lifecycle(
            &mut |_, _| {
                starts += 1;
                Ok(reply(2, json!({"admission":null})))
            },
            "restart-start",
            "c01",
            Instant::now() + Duration::from_secs(60),
            &mut events,
            |delay| {
                assert!(delay.is_zero(), "non-admission refusal must fail the step immediately");
                Ok(true)
            },
        )
        .unwrap_err();
        assert_eq!(starts, 1);
        assert!(events.is_empty());
        assert_eq!(error.kind(), io::ErrorKind::Other);
        assert!(error.to_string().contains("host lifecycle Start failed"));
    }

    #[test]
    fn job_start_admission_wait_is_bounded_by_deadline() {
        let budget = Duration::from_millis(100);
        let mut starts = 0;
        let mut events = Vec::new();
        let error = start_lifecycle(
            &mut |_, remaining| {
                starts += 1;
                assert!(!remaining.is_zero() && remaining <= budget);
                Ok(reply(2, json!({"admission":{"failed_conditions":["cpu_quota"]}})))
            },
            "restart-start",
            "c01",
            Instant::now() + budget,
            &mut events,
            |delay| {
                assert!(delay <= budget);
                std::thread::sleep(delay);
                Ok(true)
            },
        )
        .unwrap_err();
        assert_eq!(starts, 1);
        assert_eq!(error.kind(), io::ErrorKind::TimedOut);
        assert_eq!(events.len(), 1);
        assert_eq!(events[0].kind, "admission-wait");
    }

    #[test]
    fn capacity_wait_expires_without_another_start() {
        let refusal = json!({"failed_conditions":["gpu_free"],"gpu_free_mib":512});
        for admitted in [false, true] {
            let fixture = Fixture::new(if admitted {
                "capacity-deadline"
            } else {
                "expired-before-start"
            });
            let deadline = Instant::now()
                + if admitted {
                    Duration::from_secs(1)
                } else {
                    Duration::ZERO
                };
            let mut starts = 0;
            let (class, outcome) = start(
                &fixture.1,
                &mut |args, limit| {
                    assert!(!limit.is_zero() && limit <= Duration::from_secs(1));
                    starts += 1;
                    assert!(admitted && starts == 1, "start at or after deadline: {args:?}");
                    Ok(reply(2, json!({"admission":refusal})))
                },
                JOB,
                "c04",
                deadline,
                |delay| {
                    std::thread::sleep(delay);
                    Ok(true)
                },
                || Ok(true),
            )
            .unwrap();
            assert_eq!(completion_status(class), Status::Infra);
            assert_eq!(starts, usize::from(admitted));
            assert_eq!(outcome.attempts, 0);
            assert!(fixture.boot().attempts.is_empty());
            assert_eq!(outcome.events.last().unwrap().kind, "timeout");
            assert_eq!(outcome.events.last().unwrap().step, "child-start#1");
            assert_eq!(outcome.events.len(), 1 + usize::from(admitted));
            if admitted {
                assert_eq!(outcome.events[0].detail["last_detail"], refusal);
            }
        }
    }

    #[test]
    fn host_usage_failure_publishes_internal_exit() {
        let fixture = Fixture::new("host-usage");
        let mut spec: rounds_core::result::Document =
            serde_json::from_str(include_str!("../../../../../tests/fixtures/results/build.json")).unwrap();
        spec.kind = "child".into();
        spec.job_id = JOB.into();
        spec.request = json!({"action":"start","slot":"c04"});
        spec.block.clear();
        spec.evidence.clear();
        spec.infra_events.clear();
        spec.timings.steps.clear();
        spec.block.insert("child".into(), json!({}));
        let mut job = fixture.1.scheduler().unwrap().create_admitted(spec).unwrap();
        let lease = LeasedSlot {
            slot: "c04".into(),
            reset: false,
        };
        let (status, summary) = start_leased(
            &fixture.1,
            &mut |args, _| {
                assert_eq!(&args[..3], ["child", "start", "c04"]);
                Ok(reply(64, Value::Null))
            },
            &lease,
            &mut job,
        )
        .unwrap();
        let result = job.finish(status, &summary).unwrap();
        let published: Value = serde_json::from_slice(
            &fs::read(fixture.1.path(format!("runs/{}/result.json", result.job_id)).unwrap()).unwrap(),
        )
        .unwrap();
        assert_eq!(published["exit_code"], 70);
        assert_eq!(published["summary"], "internal");
    }

    #[test]
    fn guarded_boot_refusal_quarantines_without_retry_or_cleanup() {
        for reset in [false, true] {
            let fixture = Fixture::new(if reset { "guard-reset" } else { "guard-start" });
            let mut spec: rounds_core::result::Document =
                serde_json::from_str(include_str!("../../../../../tests/fixtures/results/build.json")).unwrap();
            spec.kind = "child".into();
            spec.job_id = JOB.into();
            spec.request = json!({"action":"start","slot":"c04"});
            spec.block.clear();
            spec.evidence.clear();
            spec.infra_events.clear();
            spec.timings.steps.clear();
            spec.block.insert("child".into(), json!({}));
            let mut job = fixture.1.scheduler().unwrap().create_admitted(spec).unwrap();
            fixture
                .1
                .json(
                    "state/slots/c04.json",
                    &json!({
                        "schema":"rounds.slot/1", "slot":"c04", "state":"leased", "lease_job":JOB,
                        "leased_utc":utc_now(), "updated_utc":utc_now(),
                    }),
                )
                .unwrap();
            let lease = LeasedSlot {
                slot: "c04".into(),
                reset,
            };
            let detail = json!({"expected":"prior","observed":"foreign"});
            let mut calls = 0;
            let (status, summary) = start_leased(
                &fixture.1,
                &mut |args, _| {
                    calls += 1;
                    assert_eq!(&args[..3], ["child", if reset { "reset" } else { "start" }, "c04"]);
                    Err(io::Error::new(
                        io::ErrorKind::PermissionDenied,
                        ForeignChange(detail.clone()),
                    ))
                },
                &lease,
                &mut job,
            )
            .unwrap();
            assert_eq!(calls, 1);
            let result = job.finish(status, &summary).unwrap();
            assert_eq!(result.status, Status::Quarantined);
            assert_eq!(result.exit_code, 5);
            assert_eq!(result.block["child"]["host_exit"], 2);
            assert_eq!(result.block["child"]["domain_state_after"], "unknown");
            assert!(
                result
                    .infra_events
                    .iter()
                    .any(|event| event.kind == "foreign-change" && event.detail == detail)
            );
        }
    }

    #[test]
    fn transport_timeout_checks_state_and_hard_stops_without_retrying() {
        let fixture = Fixture::new("transport");
        let mut stops = 0;
        let (class, outcome) = start(
            &fixture.1,
            &mut |args, _| match args {
                ["child", "start", "c04", "--job", JOB, "--attempt", "1"] => {
                    Err(io::Error::new(io::ErrorKind::TimedOut, "fake timeout"))
                }
                ["child", "status", "c04"] => Ok(reply(0, json!({"domain_state":"running"}))),
                ["child", "stop", "c04", "--hard"] => {
                    stops += 1;
                    Ok(reply(0, Value::Null))
                }
                _ => panic!("unexpected host call {args:?}"),
            },
            JOB,
            "c04",
            Instant::now() + START_LIMIT * ATTEMPTS,
            |_| Ok(true),
            || Ok(true),
        )
        .unwrap();
        assert_eq!(completion_status(class), Status::Infra);
        assert_eq!(stops, 1);
        assert_eq!(outcome.events[0].kind, "timeout");
    }
    #[test]
    fn interrupted_second_attempt_reconciles_the_domain() {
        let fixture = Fixture::new("recover");
        let path = format!("jobs/{JOB}/boot.json");
        let mut stops = 0;
        let _ = start(
            &fixture.1,
            &mut |args, _| match args {
                ["child", "start", "c04", "--job", JOB, "--attempt", "1"] => {
                    Ok(failed(3, "tpm-stopped", "shut off", "shut off (shutdown)"))
                }
                ["get", path] => Ok(evidence(path)),
                ["child", "start", "c04", "--job", JOB, "--attempt", "2"] => {
                    let boot = fixture.boot();
                    assert_eq!(boot.attempts.len(), 2);
                    assert!(unfinished(&boot));
                    assert_eq!(boot.attempts[0].class.as_deref(), Some("boot-retry"));
                    let bytes = fs::read(fixture.1.path(&path).unwrap()).unwrap();
                    let reopened: Boot = serde_json::from_slice(&bytes).unwrap();
                    if unfinished(&reopened) {
                        assert!(reconcile(
                            &mut |args, _| Ok(match args {
                                ["child", "status", "c04"] => reply(0, json!({"domain_state":"running"})),
                                ["child", "stop", "c04", "--hard"] => {
                                    stops += 1;
                                    reply(0, Value::Null)
                                }
                                _ => panic!("unexpected recovery call {args:?}"),
                            }),
                            "c04",
                            true
                        ));
                    }
                    Ok(reply(0, Value::Null))
                }
                _ => panic!("unexpected host call {args:?}"),
            },
            JOB,
            "c04",
            Instant::now() + START_LIMIT * ATTEMPTS,
            |_| Ok(true),
            || Ok(true),
        )
        .unwrap();
        assert_eq!(stops, 1);
    }
}
