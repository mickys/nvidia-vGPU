use super::*;
use serde_json::json;

const CYCLE: &[&str] = &["begin", "start", "search", "settings", "drag", "end"];

fn output(names: &[&str], session_id: u32) -> ShellObservation {
    let steps = names
        .iter()
        .enumerate()
        .map(|(index, name)| {
            serde_json::from_value(json!({
                "at":{"boot_id":"","utc":index + 21},"name":name,
                "ok":true,"detail":"","taskbar_ms":0,"dwm":[]
            }))
            .unwrap()
        })
        .collect();
    ShellObservation { session_id, steps }
}

fn validate(observation: ShellObservation, elapsed_ms: u64, console: Option<u32>) -> Result<ShellObservation, Failure> {
    shell_receipt(observation, elapsed_ms, 100, 1, console)
}

#[test]
fn shell_rejects_invalid_duration_before_readiness() {
    for ms in [0, 100, 101] {
        let failure = shell_exercise(ms, Duration::from_millis(100), |_| -> Result<(), Failure> {
            panic!("invalid exercise reached readiness")
        })
        .unwrap_err();
        assert_eq!(failure.code, ErrorCode::BadRequest);
    }
}

#[test]
fn shell_preserves_headless_not_found() {
    let failure = shell_exercise(99, Duration::from_millis(100), |_| -> Result<(), Failure> {
        let mut failure = Failure::new(ErrorCode::NoInteractiveSession, "no active console session");
        failure.detail = json!({"reason":"no-console-session"});
        Err(failure)
    })
    .unwrap_err();
    assert_eq!(failure.code, ErrorCode::NotFound);
    assert_eq!(failure.message, "no console session");
}

#[test]
fn shell_rechecks_budget_after_readiness() {
    let error = shell_exercise(99, Duration::from_millis(100), |duration| {
        shell_launch_budget(duration, Duration::from_millis(99))
    })
    .unwrap_err();
    assert_eq!(error.code, ErrorCode::Timeout);
    shell_exercise(99, Duration::from_millis(100), |duration| {
        shell_launch_budget(duration, Duration::from_millis(100))
    })
    .unwrap();
}

#[test]
fn shell_rejects_foreign_worker_session() {
    assert!(validate(output(CYCLE, 2), 100, Some(1)).is_err());
}

#[test]
fn shell_rejects_changed_active_console() {
    for active in [Some(2), None] {
        assert!(validate(output(CYCLE, 1), 100, active).is_err());
    }
}

#[test]
fn shell_requires_minimum_elapsed() {
    assert!(validate(output(CYCLE, 1), 99, Some(1)).is_err());
}

#[test]
fn shell_requires_full_cycles() {
    for names in [
        &["begin", "end"][..],
        &["begin", "start", "search", "settings", "end"],
        &["begin", "start", "search", "settings", "drag", "start", "end"],
    ] {
        assert!(validate(output(names, 1), 100, Some(1)).is_err());
    }
    let names = [
        "begin", "start", "search", "settings", "drag", "drag", "start", "search", "settings", "drag", "end",
    ];
    let receipt = validate(output(&names, 1), 100, Some(1)).unwrap();
    assert_eq!(receipt.steps.len(), names.len());
}

#[test]
fn shell_retains_failed_drag_with_step_observations() {
    let mut observation = output(CYCLE, 1);
    let mut drag = observation.steps.remove(4);
    drag.ok = false;
    drag.detail = "display 1: title bar covered".into();
    drag.taskbar_ms = Some(-1);
    let drag = record_step(drag, "boot", || {
        Ok(vec![Dwm {
            pid: 42,
            birth: 123,
            session: 1,
        }])
    })
    .unwrap();
    assert_eq!(drag.name, "drag");
    assert!(!drag.ok);
    assert_eq!(drag.detail, "display 1: title bar covered");
    assert_eq!(drag.taskbar_ms, Some(-1));
    assert_eq!((drag.dwm[0].pid, drag.dwm[0].birth, drag.dwm[0].session), (42, 123, 1));
}

#[test]
fn shell_checks_start_foreground() {
    assert!(start_foreground("startmenuexperiencehost.exe"));
    assert!(start_foreground("searchhost.exe"));
    assert!(!start_foreground("explorer.exe"));
}

#[test]
fn shell_checks_search_foreground() {
    assert!(search_foreground("searchhost.exe"));
    assert!(!search_foreground("startmenuexperiencehost.exe"));
}

#[test]
fn shell_checks_settings_foreground() {
    assert!(settings_visible("applicationframehost.exe", true));
    assert!(!settings_visible("explorer.exe", true));
}

#[test]
fn shell_checks_settings_process() {
    assert!(settings_visible("systemsettings.exe", true));
    assert!(!settings_visible("systemsettings.exe", false));
}

#[test]
fn shell_distinguishes_absent_taskbar() {
    assert_eq!(taskbar_response(false, None), -2);
}

#[test]
fn shell_distinguishes_unresponsive_taskbar() {
    assert_eq!(taskbar_response(true, None), -1);
    assert_eq!(taskbar_response(true, Some(0)), 0);
}

#[test]
fn shell_requires_horizontal_drag_displacement() {
    assert!(drag_moved(45, 25));
    assert!(!drag_moved(44, 25));
}

#[test]
fn shell_requires_vertical_drag_displacement() {
    assert!(drag_moved(45, 25));
    assert!(!drag_moved(45, 24));
}

#[test]
fn shell_stamps_exact_system_sample_when_user_cannot_query_dwm() {
    // The old worker lookup fails under the console user token. The step
    // message contains just shell measurements and needs no DWM process access.
    let old_user_lookup = || -> io::Result<Vec<Dwm>> { Err(io::Error::from_raw_os_error(5)) };
    assert_eq!(old_user_lookup().unwrap_err().raw_os_error(), Some(5));
    let step = output(CYCLE, 1).steps.remove(0);
    let message = serde_json::to_vec(&WorkerMessage::Step(step)).unwrap();
    let WorkerMessage::Step(step) = serde_json::from_slice(&message).unwrap() else {
        panic!("expected worker step")
    };
    let step = record_step(step, "boot", || {
        Ok(vec![Dwm {
            pid: 42,
            birth: 11_000_007,
            session: 1,
        }])
    })
    .unwrap();
    assert_eq!(
        serde_json::to_value(step).unwrap(),
        json!({
            "at":{"boot_id":"boot","utc":21},"name":"begin",
            "ok":true,"detail":"","taskbar_ms":0,
            "dwm":[{"pid":42,"birth":11_000_007,"session":1}]
        })
    );
}

#[test]
fn shell_propagates_system_sample_failure() {
    let step = output(CYCLE, 1).steps.remove(0);
    let error = record_step(step, "boot", || Err(io::Error::other("process query failed"))).unwrap_err();
    assert_eq!(error.to_string(), "process query failed");
}

fn judged_sample(sample: Vec<Dwm>) -> Vec<String> {
    use rounds_core::collectors::dwm_soak::managed::{Installation, Module, Receipt, judge_receipt};

    let dwm = || Dwm {
        pid: 42,
        birth: 11,
        session: 1,
    };
    let mut sample = Some(sample);
    let steps = output(CYCLE, 1)
        .steps
        .into_iter()
        .map(|step| {
            let processes = if step.name == "start" {
                sample.take().unwrap()
            } else {
                vec![dwm()]
            };
            record_step(step, "boot", || Ok(processes)).unwrap()
        })
        .collect::<Vec<_>>();
    let umd = Module {
        path: r"C:\DriverStore\osvgpu-wddm-umd.dll".into(),
        sha256: "a".repeat(64),
    };
    let receipt: Receipt = serde_json::from_value(json!({
        "boot_start": {"boot_id":"boot","utc":10},
        "logon": {"at":{"boot_id":"boot","utc":20},"dwm":[dwm()]},
        "steps": steps,
        "end": {
            "at":{"boot_id":"boot","utc":30},"device_instance":"PCI",
            "driver_version":"version","problem_code":0,
            "dwm":[{"dwm":dwm(),"modules":[umd],"adapters":{"5":{"committed":100,"engine_time":200}}}],
            "application_faults":[],"system_faults":[],"live_kernel_reports":[]
        }
    }))
    .unwrap();
    judge_receipt(
        &receipt,
        &Installation {
            boot_id: "boot",
            device_instance: "PCI",
            driver_version: "version",
            adapter_luid: Some(5),
            umd: &umd,
        },
    )
    .unwrap()
    .problems
}

#[test]
fn shell_judge_detects_same_pid_with_new_birth_at_one_step() {
    assert!(
        judged_sample(vec![Dwm {
            pid: 42,
            birth: 11,
            session: 1
        }])
        .is_empty()
    );
    let problems = judged_sample(vec![Dwm {
        pid: 42,
        birth: 22,
        session: 1,
    }]);
    assert!(
        problems
            .iter()
            .any(|message| message.starts_with("dwm did not stay one process")),
        "{problems:?}"
    );
}

#[test]
fn shell_judge_detects_missing_dwm_at_one_step() {
    let problems = judged_sample(vec![]);
    assert!(
        problems
            .iter()
            .any(|message| message.starts_with("0 dwm processes at start")),
        "{problems:?}"
    );
}

#[test]
fn worker_failure_frame_keeps_context_and_message() {
    let message = WorkerMessage::failed("panic", "first shell step");
    let bytes = serde_json::to_vec(&message).unwrap();
    let WorkerMessage::Failed(detail) = serde_json::from_slice(&bytes).unwrap() else {
        panic!("expected worker failure");
    };
    assert_eq!(detail, "panic: first shell step");
}

#[test]
fn pipe_failure_keeps_observed_worker_exit_code() {
    let failure = || Failure::new(ErrorCode::Io, "read --dwm-shell-worker pipe: unexpected EOF");
    let exited = with_worker_exit(failure(), Some(0xc0000005));
    assert_eq!(exited.detail["exit_code"], 0xc0000005u32);
    assert_eq!(exited.code, ErrorCode::Io);
    assert_eq!(exited.message, failure().message);
    assert_eq!(
        with_worker_exit(failure(), None).detail,
        serde_json::json!({"exit_code": null})
    );
}
