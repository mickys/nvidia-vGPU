use super::*;
use serde_json::json;

const CYCLE: &[&str] = &["begin", "start", "search", "settings", "drag", "end"];

fn output(names: &[&str], elapsed: u64, session: u32) -> Execution {
    let steps = names.iter().enumerate().map(|(index, name)| {
        json!({"at":{"boot_id":"","utc":index + 1},"name":name,"ok":true,"detail":"","taskbar_ms":0,"dwm":[]})
    }).collect::<Vec<_>>();
    Execution {
        exit_code: 0,
        watchdog_expired: false,
        stdout: serde_json::to_vec(&json!({"elapsed_ms":elapsed, "observation":{"session_id":session,"steps":steps}}))
            .unwrap(),
        stderr: Vec::new(),
        stdout_truncated: false,
        stderr_truncated: false,
    }
}

fn validate(output: &Execution, console: Option<u32>) -> Result<ShellObservation, Failure> {
    shell_receipt(output, 100, 1, console, "boot")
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
fn shell_rejects_truncated_receipt() {
    let mut output = output(CYCLE, 100, 1);
    output.stdout_truncated = true;
    assert!(validate(&output, Some(1)).is_err());
}

#[test]
fn shell_rejects_failed_worker() {
    let mut output = output(CYCLE, 100, 1);
    output.exit_code = 1;
    assert!(validate(&output, Some(1)).is_err());
}

#[test]
fn shell_rejects_malformed_receipt() {
    let mut output = output(CYCLE, 100, 1);
    output.stdout = b"{".to_vec();
    let failure = validate(&output, Some(1)).unwrap_err();
    assert!(failure.message.contains("EOF"), "{}", failure.message);
}

#[test]
fn shell_rejects_foreign_worker_session() {
    assert!(validate(&output(CYCLE, 100, 2), Some(1)).is_err());
}

#[test]
fn shell_rejects_changed_active_console() {
    for active in [Some(2), None] {
        assert!(validate(&output(CYCLE, 100, 1), active).is_err());
    }
}

#[test]
fn shell_requires_minimum_elapsed() {
    assert!(validate(&output(CYCLE, 99, 1), Some(1)).is_err());
}

#[test]
fn shell_requires_full_cycles() {
    for names in [
        &["begin", "end"][..],
        &["begin", "start", "search", "settings", "end"],
        &["begin", "start", "search", "settings", "drag", "start", "end"],
    ] {
        assert!(validate(&output(names, 100, 1), Some(1)).is_err());
    }
    let names = [
        "begin", "start", "search", "settings", "drag", "drag", "start", "search", "settings", "drag", "end",
    ];
    let receipt = validate(&output(&names, 100, 1), Some(1)).unwrap();
    assert_eq!(receipt.steps.len(), names.len());
    assert!(receipt.steps.iter().all(|step| step.at.boot_id == "boot"));
}

#[test]
fn shell_retains_failed_drag_with_step_observations() {
    let mut output = output(CYCLE, 100, 1);
    let mut worker: serde_json::Value = serde_json::from_slice(&output.stdout).unwrap();
    let drag = &mut worker["observation"]["steps"][4];
    drag["ok"] = json!(false);
    drag["detail"] = json!("display 1: title bar covered");
    drag["taskbar_ms"] = json!(-1);
    drag["dwm"] = json!([{"pid": 42, "birth": 123, "session": 1}]);
    output.stdout = serde_json::to_vec(&worker).unwrap();

    let receipt = validate(&output, Some(1)).unwrap();
    let drag = &receipt.steps[4];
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
fn silent_shell_exit_has_diagnostic_and_status() {
    let mut output = output(CYCLE, 100, 1);
    output.exit_code = 0xc0000005;
    output.stdout.clear();
    let failure = validate(&output, Some(1)).unwrap_err();
    assert_eq!(failure.code, ErrorCode::ToolFailed);
    assert_eq!(failure.detail["exit_code"], 0xc0000005_u32);
    assert_eq!(failure.message, "DWM shell worker exited without diagnostic output");
}
