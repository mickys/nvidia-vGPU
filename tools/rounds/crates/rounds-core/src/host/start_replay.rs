use super::*;
use crate::exchange::Exchange;
use serde_json::Value;
use std::cell::{Cell, RefCell};

const DOMAIN: &str = "vgpu-round-c04";

struct Fake<'a> {
    clock: &'a Cell<Instant>,
    trace: &'a RefCell<std::slice::Iter<'a, Value>>,
}

impl Commands for Fake<'_> {
    fn run(&mut self, argv: &[&str]) -> io::Result<Exchange> {
        panic!("unbounded command {argv:?}");
    }

    fn run_with_timeout(&mut self, argv: &[&str], timeout: Duration) -> io::Result<Exchange> {
        let row = self.trace.borrow_mut().next().expect("unexpected command");
        assert_eq!(row[0], serde_json::json!(argv));
        assert_eq!(timeout, Duration::from_secs(row[1].as_u64().unwrap()));
        let (exit, stdout) = match &row[2] {
            Value::String(state) if state == "timeout" => {
                self.clock.set(self.clock.get() + timeout);
                return Err(io::Error::from(io::ErrorKind::TimedOut));
            }
            Value::String(state) => (0, state.as_str()),
            Value::Bool(true) => (0, r#"{"return":{}}"#),
            _ => (1, ""),
        };
        Ok(Exchange {
            exit: Some(exit),
            stdout: Some(stdout.into()),
            ..Exchange::default()
        })
    }
}

fn replay(name: &str, check: impl FnOnce(&mut Fake<'_>, &mut Timing<'_>, &Value)) {
    let fixtures: Value = serde_json::from_str(include_str!(
        "../../../../tests/fixtures/host/pt18-c525-legacy-fake.json"
    ))
    .unwrap();
    let case = &fixtures[name];
    let trace = RefCell::new(case["trace"].as_array().unwrap().iter());
    let start = Instant::now();
    let clock = Cell::new(start);
    let mut fake = Fake {
        clock: &clock,
        trace: &trace,
    };
    let mut wait = |duration| {
        let row = trace.borrow_mut().next().expect("unexpected wait");
        assert_eq!(row[0], "wait", "{name}");
        assert_eq!(duration, Duration::from_secs(row[1].as_u64().unwrap()), "{name}");
        clock.set(clock.get() + duration);
    };
    let mut timing = Timing {
        now: &|| clock.get(),
        wait: &mut wait,
    };
    check(&mut fake, &mut timing, case);
    assert_eq!(trace.borrow().len(), 0, "{name}");
    assert_eq!(
        (clock.get() - start).as_secs(),
        case["elapsed"].as_u64().unwrap(),
        "{name}"
    );
}

fn cleanup(name: &str, expected: &str) {
    replay(name, |fake, timing, case| {
        let mut deadline = None;
        if let Some(state) = case["transition"].as_str() {
            wait_transition(fake, DOMAIN, state.into(), &mut deadline, timing);
        }
        let outcome = reconcile(fake, DOMAIN, deadline, timing);
        assert_eq!(outcome.cleanup, expected, "{name}");
        assert_eq!(
            outcome.settled_state.as_deref(),
            case["state"]
                .as_str()
                .filter(|state| matches!(*state, "shut off" | "running" | "idle" | "paused")),
            "{name}"
        );
        let reason = case["reason"]
            .as_str()
            .filter(|reason| *reason != "paused (reason unreadable)" && name != "off_without_reason");
        assert_eq!(outcome.reason.as_deref(), reason, "{name}");
    });
}

#[test]
fn failed_start_state_reads_are_bounded() {
    cleanup("retry_initial", "tpm-stopped");
    cleanup("unreadable", "left");
}

#[test]
fn failed_start_shutdown_grace_is_shared_and_counts_command_time() {
    cleanup("shutdown", "tpm-stopped");
    cleanup("pause_then_shutdown", "tpm-stopped");
    cleanup("shutdown_deadline", "destroyed");
}

#[test]
fn failed_start_tpm_requires_off_confirmation() {
    cleanup("off_at_reason", "tpm-stopped");
    cleanup("off_without_reason", "tpm-stopped");
    cleanup("not_off_after_destroy", "left");
    cleanup("destroy_pmsuspended", "destroyed");
    cleanup("destroy_preserved", "destroyed");
}

#[test]
fn failed_start_preserves_foreign_or_unreadable_pause() {
    for name in [
        "operator_pause",
        "libvirt_pause",
        "pause_reason_error",
        "pause_reason_timeout",
    ] {
        cleanup(name, "left");
    }
}

#[test]
fn failed_start_conflicting_non_pause_reason_leaves_guest_and_tpm() {
    // The strict trace allows only state and reason reads. A destroy or TPM stop fails the replay.
    cleanup("conflicting_non_pause_reason", "left");
}

#[test]
fn failed_start_readiness_survives_read_errors_and_transient_pause() {
    for name in ["readiness_recovers", "readiness_deadline", "readiness_keeps_running"] {
        replay(name, |fake, timing, case| {
            let result = await_agent(
                fake,
                DOMAIN,
                Duration::from_secs(case["budget"].as_u64().unwrap()),
                timing,
            );
            if case["ready"] == true {
                assert_eq!(result.unwrap(), StartOutcome::Ready);
            } else {
                let error = result.unwrap_err();
                let failure = error.get_ref().unwrap().downcast_ref::<StartFailure>().unwrap();
                assert_eq!(failure.kind, StartFailureKind::ReadinessDeadline);
                assert_eq!(failure.outcome.cleanup, "kept-running");
                assert_eq!(failure.outcome.settled_state.as_deref(), Some("running"));
            }
        });
    }
}
