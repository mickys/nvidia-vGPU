use super::Deployment;
use rounds_core::base::build::HostReply;
use rounds_core::job::Job;
use rounds_core::queue::LeasedSlot;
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
            Self::Reconcile | Self::Failed => "host-command-failed",
        }
    }
}

fn classify(reply: &io::Result<HostReply>) -> Class {
    let reply = match reply {
        Ok(reply) => reply,
        Err(error) if error.kind() == io::ErrorKind::TimedOut => return Class::Timeout,
        Err(_) => return Class::Reconcile,
    };
    let start = &reply.data["start"];
    match (reply.exit, start["cleanup"].as_str(), start["reason"].as_str()) {
        (0, _, _) => Class::Ready,
        (3, Some("tpm-stopped"), Some("shut off (shutdown)"))
        | (1, Some("tpm-stopped"), Some("shut off (crashed)")) => Class::Ended,
        (1, Some("kept-running"), _) => Class::Running,
        (1, Some("tpm-stopped"), Some("shut off (destroyed)")) => Class::Foreign,
        (1, Some("left" | "failed"), _) => Class::Uncertain,
        (2, _, _) if !reply.data["admission"].is_null() => Class::Admission,
        (64, _, _) => Class::Internal,
        (1, _, _) if start.is_null() => Class::Reconcile,
        _ => Class::Failed,
    }
}

type Request<'a> = dyn FnMut(&[&str], Duration) -> io::Result<HostReply> + 'a;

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
    ) {
        let (job, slot) = placement;
        let n = attempt.attempt;
        let mut files = Vec::new();
        let mut preferred = None;
        let mut errors = Vec::new();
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
                    if filename != "domstate.txt" {
                        preferred = Some(path.clone());
                    }
                    files.push(path);
                }
                Err(error) => errors.push(format!("{filename}: {error}")),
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
    }
}

fn start(
    state: &State,
    request: &mut Request<'_>,
    job: &str,
    slot: &str,
    mut proceed: impl FnMut(Duration) -> io::Result<bool>,
) -> io::Result<(Class, Outcome)> {
    let path = format!("jobs/{job}/boot.json");
    let mut boot = Boot {
        schema: "rounds.boot/1".into(),
        slot: slot.into(),
        attempts: Vec::new(),
    };
    let mut outcome = Outcome::default();
    let journal = state.path(format!("jobs/{job}/steps.jsonl"))?;
    let mut admission_wait = false;
    while proceed(Duration::ZERO)? {
        let n = boot.attempts.len() as u32 + 1;
        let step = format!("child-start#{n}");
        let started_utc = utc_now();
        let started = Instant::now();
        boot.attempts.push(Attempt {
            attempt: n,
            step: step.clone(),
            started_utc: started_utc.clone(),
            class: None,
            finished_utc: None,
        });
        state.json(&path, &boot)?;
        let reply = request(
            &["child", "start", slot, "--job", job, "--attempt", &n.to_string()],
            START_LIMIT,
        );
        let class = classify(&reply);
        outcome.host_exit = reply.as_ref().map_or(1, |reply| reply.exit);
        if class == Class::Admission {
            boot.attempts.pop();
            state.json(&path, &boot)?;
            if !admission_wait {
                outcome
                    .events
                    .push(event(class.name(), &step, json!({"last_reason":"edi"}), None));
                admission_wait = true;
            }
            if proceed(Duration::from_secs(30))? {
                continue;
            }
            return Ok((Class::Failed, outcome));
        }
        admission_wait = false;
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
                outcome.capture(state, request, (job, slot), attempt, class, &reply.data["start"]);
                if class == Class::Running && !hard_stop(request, slot) {
                    outcome.events.push(event(
                        "host-command-failed",
                        &step,
                        json!("hard stop failed after boot timeout"),
                        None,
                    ));
                    terminal = Class::Uncertain;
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
    }
    Ok((Class::Failed, outcome))
}

fn completion_status(class: Class) -> Status {
    match class {
        Class::Ready => Status::Pass,
        Class::Foreign | Class::Uncertain => Status::Quarantined,
        _ => Status::Infra,
    }
}

impl Deployment<'_> {
    pub(super) fn execute_start(&self, slots: &[LeasedSlot], job: &mut Job<'_>) -> io::Result<(Status, String)> {
        let [lease] = slots else {
            return Err(invalid("child start requires one slot lease"));
        };
        let slot = &lease.slot;
        let id = job.result_mut().job_id.clone();
        let mut request = |args: &[&str], timeout| self.settings.edi.request(args, &[], timeout);
        job.record_resource(rounds_core::recovery::Resource {
            kind: "host-step".into(),
            slot: slot.clone(),
            since_utc: utc_now(),
        })?;
        let deadline = Instant::now() + START_LIMIT * ATTEMPTS;
        let (class, outcome) = start(self.state, &mut request, &id, slot, |delay| {
            let until = Instant::now() + delay;
            while Instant::now() < until {
                if Instant::now() >= deadline || job.cancellation_requested()? {
                    return Ok(false);
                }
                std::thread::sleep(Duration::from_secs(1).min(until.saturating_duration_since(Instant::now())));
            }
            Ok(!job.cancellation_requested()?)
        })?;
        job.release_resource("host-step", slot)?;
        let result = job.result_mut();
        let status = completion_status(class);
        let after = match class {
            Class::Ready => "running",
            Class::Ended | Class::Running | Class::Foreign | Class::Timeout | Class::Reconcile => "shut off",
            _ => "unknown",
        };
        result.block.insert(
            "child".into(),
            json!({
                "slot":slot,"action":"start","domain_state_before":"unknown","domain_state_after":after,
                "attempts":outcome.attempts,"host_exit":outcome.host_exit,"runner_check":null
            }),
        );
        result.infra_events.extend(outcome.events);
        result.evidence.extend(outcome.evidence);
        result.timings.steps.extend(outcome.timings);
        Ok((status, class.name().into()))
    }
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
        let stopped = Deployment::load(ctx.state).is_ok_and(|deployment| {
            reconcile(
                &mut |args, timeout| deployment.settings.edi.request(args, &[], timeout),
                &resource.slot,
                true,
            )
        });
        Ok(HookOutcome {
            quarantine: (!stopped).then(|| "uncertain-guest".into()),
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
            |_| Ok(true),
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
            |_| Ok(true),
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
            |_| Ok(true),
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
            (1, "kept-running", "running", "", "first-boot-failed"),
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
    fn admission_refusal_reuses_attempt_one() {
        let fixture = Fixture::new("admission");
        let mut starts = 0;
        let (class, outcome) = start(
            &fixture.1,
            &mut |args, _| {
                assert_eq!(args, ["child", "start", "c04", "--job", JOB, "--attempt", "1"]);
                starts += 1;
                Ok(if starts == 1 {
                    reply(2, json!({"admission":{}}))
                } else {
                    reply(0, Value::Null)
                })
            },
            JOB,
            "c04",
            |_| Ok(true),
        )
        .unwrap();
        assert_eq!(class.name(), "ready");
        assert_eq!(outcome.attempts, 1);
        assert_eq!(outcome.events.len(), 1);
        assert_eq!(outcome.events[0].kind, "admission-wait");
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
            |_| Ok(true),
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
            |_| Ok(true),
        )
        .unwrap();
        assert_eq!(stops, 1);
    }
}
