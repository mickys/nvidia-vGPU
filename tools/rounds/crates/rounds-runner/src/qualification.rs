//! Firefox checkpoint and runner-side qualification helpers.

use crate::Failure;
use rounds_core::browser_checkpoint::mismatch;
use rounds_core::runner_session::ErrorCode;
use serde_json::{Value, json};

pub use rounds_core::browser_checkpoint::{CheckpointCapture, capture, window_handles};

#[derive(serde::Serialize)]
pub struct EdgeWindowReceipt {
    pub hwnd: u64,
    pub foreground_hwnd: u64,
    pub title: String,
    pub display: Value,
    pub window: [i32; 4],
    pub dpi_awareness: i32,
    pub visible: bool,
    pub minimized: bool,
    pub cloaked: bool,
}

#[cfg(test)]
#[test]
fn edge_window_receipt_contains_physical_bounds_and_dpi() {
    let receipt = json!(EdgeWindowReceipt {
        hwnd: 42,
        foreground_hwnd: 42,
        title: "Edge".into(),
        display: json!({"device":"display2","x":-1280,"y":0,"width":1280,"height":720}),
        window: [-1270, 20, -40, 660],
        dpi_awareness: 2,
        visible: true,
        minimized: false,
        cloaked: false,
    });
    assert_eq!(receipt["window"], json!([-1270, 20, -40, 660]));
    assert_eq!(receipt["dpi_awareness"], 2);
}

/// Retain the same FILETIME precision used by the independent launch receipt.
pub fn firefox_owner_created_utc(birth_filetime: u64) -> Result<String, Failure> {
    rounds_core::collectors::ci_bookmark::filetime_utc(birth_filetime)
        .ok_or_else(|| mismatch("invalid Firefox owner FILETIME"))
}

pub fn engine_sample(text: &str, firefox_gpu_pid: Option<u32>) -> Result<Value, Failure> {
    let mut rows = text.lines().filter(|line| line.starts_with('"') && line.ends_with('"'));
    let fields = |line: &str| {
        line[1..line.len() - 1]
            .split("\",\"")
            .map(str::to_owned)
            .collect::<Vec<_>>()
    };
    let headings = rows
        .next()
        .map(fields)
        .ok_or_else(|| mismatch("GPU Engine headings are absent"))?;
    let values = rows
        .next()
        .map(fields)
        .ok_or_else(|| mismatch("GPU Engine sample is absent"))?;
    let extra_row = rows.next().is_some();
    if headings.len() != values.len() || headings.len() < 2 || extra_row {
        return Err(mismatch(&format!(
            "GPU Engine sample is malformed: heading fields={}, sample fields={}, extra row={extra_row}",
            headings.len(),
            values.len()
        )));
    }
    let timestamp = &values[0];
    let mut samples = Vec::new();
    let mut other_instances = Vec::new();
    for (heading, raw) in headings.iter().zip(&values).skip(1) {
        let instance = heading
            .split_once("GPU Engine(")
            .and_then(|(_, suffix)| suffix.strip_suffix(r")\Utilization Percentage"))
            .ok_or_else(|| mismatch(&format!("unknown GPU Engine counter heading {heading:?}")))?;
        if let Some(pid) = firefox_gpu_pid {
            let counter_pid = instance
                .get(..4)
                .filter(|prefix| prefix.eq_ignore_ascii_case("pid_"))
                .and_then(|_| instance.get(4..)?.split_once('_')?.0.parse::<u32>().ok());
            if counter_pid != Some(pid) {
                if other_instances.len() < 6 {
                    other_instances.push(instance);
                }
                continue;
            }
        }
        let value = raw
            .trim()
            .parse::<f64>()
            .ok()
            .filter(|value| value.is_finite() && *value >= 0.0);
        let Some(value) = value else {
            // A wildcard rate may be unavailable when its instance changes between collections.
            let code = if firefox_gpu_pid.is_some() {
                ErrorCode::NotFound
            } else {
                ErrorCode::Io
            };
            return Err(Failure::new(
                code,
                format!("invalid GPU Engine utilization: timestamp={timestamp:?} instance={instance:?} value={raw:?}"),
            ));
        };
        samples.push(json!({"instance":instance,"value":value}));
    }
    if let Some(pid) = firefox_gpu_pid
        && samples.is_empty()
    {
        return Err(Failure::new(
            ErrorCode::NotFound,
            format!(
                "no GPU Engine utilization instances for Firefox GPU pid {pid}: timestamp={timestamp:?} other instances={other_instances:?}"
            ),
        ));
    }
    Ok(json!(samples))
}
pub fn page_record(title: &str) -> Option<Value> {
    let text = title.split_once(" G01LOG ")?.1.split_whitespace().next()?;
    let mut bytes = Vec::new();
    for (index, block) in text.as_bytes().chunks(4).enumerate() {
        if block.len() != 4 {
            return None;
        }
        let mut word = 0u32;
        let mut padding = 0;
        for &byte in block {
            let digit = match byte {
                b'A'..=b'Z' => byte - b'A',
                b'a'..=b'z' => byte - b'a' + 26,
                b'0'..=b'9' => byte - b'0' + 52,
                b'+' => 62,
                b'/' => 63,
                b'=' => {
                    padding += 1;
                    0
                }
                _ => return None,
            };
            if byte != b'=' && padding != 0 {
                return None;
            }
            word = (word << 6) | u32::from(digit);
        }
        if padding > 2 || (padding > 0 && (index + 1) * 4 != text.len()) {
            return None;
        }
        bytes.extend_from_slice(&word.to_be_bytes()[1..4 - padding]);
    }
    serde_json::from_slice::<Value>(&bytes).ok().filter(Value::is_object)
}

pub fn verify_pin(
    browser: crate::Browser,
    requested: &str,
    canonical: &str,
    image_name: &str,
    expected: &str,
    actual: &str,
) -> Result<(), Failure> {
    let name = match browser {
        crate::Browser::Firefox => "firefox.exe",
        crate::Browser::Edge => "msedge.exe",
    };
    if !requested.eq_ignore_ascii_case(canonical)
        || !image_name.eq_ignore_ascii_case(name)
        || !actual.eq_ignore_ascii_case(expected)
    {
        return Err(Failure::new(
            ErrorCode::DigestMismatch,
            "installed browser pin mismatch",
        ));
    }
    Ok(())
}

pub fn verify_mozilla(valid: bool, signer: Option<&str>) -> Result<(), Failure> {
    if !valid || signer != Some("Mozilla Corporation") {
        return Err(Failure::new(
            ErrorCode::AccessDenied,
            "Firefox binary validation failed",
        ));
    }
    Ok(())
}

/// A foreground window can disappear between enumeration and inspection.
pub fn window_api_error(operation: &str, error: std::io::Error) -> Failure {
    let code = if error.raw_os_error() == Some(1400) {
        ErrorCode::NotFound
    } else {
        ErrorCode::Io
    };
    Failure::new(code, format!("{operation}: {error}"))
}

#[test]
fn invalid_window_is_retryable_but_other_win32_errors_are_not() {
    let gone = window_api_error("GetWindowThreadProcessId", std::io::Error::from_raw_os_error(1400));
    assert_eq!(gone.code, ErrorCode::NotFound);
    assert!(gone.message.starts_with("GetWindowThreadProcessId:"));
    let denied = window_api_error("GetWindowRect", std::io::Error::from_raw_os_error(5));
    assert_eq!(denied.code, ErrorCode::Io);
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FirefoxWindowAction {
    Wait,
    Restore,
    MoveToPrimary,
    Use,
}

pub fn firefox_window_action(
    browser_window: bool,
    visible: bool,
    cloaked: bool,
    minimized: bool,
    [left, top, right, bottom]: [i32; 4],
    on_monitor: bool,
) -> FirefoxWindowAction {
    use FirefoxWindowAction::*;
    if !browser_window || !visible || cloaked {
        Wait
    } else if minimized {
        Restore
    } else if left >= right || top >= bottom {
        Wait
    } else if !on_monitor {
        MoveToPrimary
    } else {
        Use
    }
}

#[test]
fn firefox_window_recovery_never_promotes_helpers_or_hidden_windows() {
    use FirefoxWindowAction::*;
    let normal = [0, 0, 1024, 768];
    let offscreen = [-32000, -32000, -31800, -31800];
    assert_eq!(firefox_window_action(false, true, false, false, normal, true), Wait);
    assert_eq!(firefox_window_action(true, false, false, false, normal, true), Wait);
    assert_eq!(firefox_window_action(true, true, true, false, normal, true), Wait);
    assert_eq!(firefox_window_action(true, true, false, false, [0; 4], false), Wait);
    assert_eq!(firefox_window_action(true, true, false, true, offscreen, true), Restore);
    assert_eq!(
        firefox_window_action(true, true, false, false, offscreen, false),
        MoveToPrimary
    );
    assert_eq!(firefox_window_action(true, true, false, false, normal, true), Use);
}

pub fn verify_window_owner(
    actual_pid: u32,
    actual_birth: u64,
    root_pid: u32,
    root_birth: u64,
    live: bool,
) -> Result<(), Failure> {
    if actual_pid != root_pid || actual_birth != root_birth || !live {
        return Err(Failure::new(
            ErrorCode::NotFound,
            "window owner birth changed or exited",
        ));
    }
    Ok(())
}

pub fn fresh_profile(path: &std::path::Path) -> Result<(), Failure> {
    std::fs::create_dir(path)?;
    Ok(())
}

/// Firefox's strict module receipt measures only the two bound package DLLs.
pub fn firefox_package_module(name: &std::ffi::OsStr) -> bool {
    ["osvgpu-wddm-umd.dll", "osvgpu-shader-compiler.dll"]
        .iter()
        .any(|expected| name.eq_ignore_ascii_case(expected))
}

pub fn fresh_firefox_profile(path: &std::path::Path) -> Result<(), Failure> {
    use std::io::Write as _;
    fresh_profile(path)?;
    std::fs::OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(path.join("user.js"))?
        .write_all(
            br#"user_pref("browser.aboutwelcome.enabled", false);
user_pref("browser.preonboarding.enabled", false);
user_pref("termsofuse.bypassNotification", true);
user_pref("startup.homepage_override.mstone", "ignore");
user_pref("datareporting.policy.dataSubmissionPolicyBypassNotification", true);
user_pref("datareporting.policy.dataSubmissionEnabled", false);
user_pref("browser.shell.checkDefaultBrowser", false);
user_pref("toolkit.telemetry.reportingpolicy.firstRun", false);
"#,
        )?;
    Ok(())
}
