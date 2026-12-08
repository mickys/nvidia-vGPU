//! Shared wire contract for the managed browser and its desktop observations.

use serde::{Deserialize, Serialize};

pub const EVIDENCE_FILES: usize = 8;
pub const EVIDENCE_BYTES: u64 = 64 * 1024 * 1024;

#[derive(Debug, Deserialize, Serialize)]
pub struct BrowserFile {
    pub name: String,
    pub bytes: u64,
    pub sha256: String,
}

pub fn diagnostic_name(name: &str) -> bool {
    name.len() <= 128
        && name
            .as_bytes()
            .iter()
            .all(|c| c.is_ascii_alphanumeric() || b"-_.".contains(c))
        && (name == "chrome_debug.log"
            || name.to_ascii_lowercase().ends_with(".dmp")
            || name.ends_with(".extra")
            || (name.starts_with("firefox-gpu") && name.ends_with(".moz_log")))
}

/// Retrieve only the bounded diagnostic inventory from a managed terminal reply.
#[cfg(unix)]
pub(crate) fn download_diagnostics<T: std::io::Read + std::io::Write>(
    client: &mut crate::runner_client::Client<T>,
    terminal: &serde_json::Value,
    deadline: std::time::Instant,
) -> Vec<(BrowserFile, Vec<u8>)> {
    let Some(directory) = terminal["browser_evidence_dir"].as_str() else {
        return Vec::new();
    };
    let Ok(files) = Vec::<BrowserFile>::deserialize(&terminal["browser_evidence"]) else {
        return Vec::new();
    };
    let mut names = std::collections::BTreeSet::new();
    let mut remaining = EVIDENCE_BYTES;
    let mut captured = Vec::new();
    for file in files.into_iter().take(EVIDENCE_FILES) {
        if !diagnostic_name(&file.name) || file.bytes > remaining || !names.insert(file.name.to_ascii_lowercase()) {
            continue;
        }
        remaining -= file.bytes;
        let mut bytes = Vec::new();
        let reply = client.call_bounded(
            "get",
            serde_json::json!({"guest_path":format!(r"{directory}\{}", file.name),"max_bytes":file.bytes}),
            30_000,
            deadline,
            crate::runner_client::Transfers {
                payload: Some(&mut bytes),
                ..Default::default()
            },
        );
        if reply.is_err() {
            break;
        }
        if reply.is_ok_and(|reply| reply.is_ok())
            && bytes.len() as u64 == file.bytes
            && crate::sha256(bytes.as_slice()).is_ok_and(|sha256| sha256 == file.sha256)
        {
            captured.push((file, bytes));
        }
    }
    captured
}

/// Managed Firefox start request for a staged workload and a pinned browser.
pub fn firefox_start_request(
    path: &str,
    sha256: &str,
    lifetime_ms: u64,
    args: &[String],
    cwd: &str,
) -> serde_json::Value {
    serde_json::json!({
        "action":"start","browser":"firefox","expected_sha256":sha256,"lifetime_ms":lifetime_ms,
        "path":path,"args":args,"env":{},"cwd":cwd,"session":"interactive","stdin":null,
    })
}

/// Leave time for the runner's refusal to cross the relay before the host drops it.
pub(crate) fn firefox_call<T: std::io::Read + std::io::Write>(
    client: &mut crate::runner_client::Client<T>,
    op: &str,
    args: serde_json::Value,
    deadline: std::time::Instant,
    transfers: crate::runner_client::Transfers<'_>,
) -> Result<serde_json::Value, crate::runner_client::Refusal> {
    use std::time::Duration;
    let remaining = deadline.saturating_duration_since(std::time::Instant::now());
    let slack = (remaining / 4).min(Duration::from_secs(2));
    let budget = (remaining - slack).as_millis().min(1_800_000) as u64;
    firefox_call_bounded(client, op, args, budget, deadline, transfers)
}

pub(crate) fn firefox_call_bounded<T: std::io::Read + std::io::Write>(
    client: &mut crate::runner_client::Client<T>,
    op: &str,
    args: serde_json::Value,
    budget: u64,
    deadline: std::time::Instant,
    transfers: crate::runner_client::Transfers<'_>,
) -> Result<serde_json::Value, crate::runner_client::Refusal> {
    use crate::{runner_client::Refusal, runner_session::ErrorCode};
    use std::io::ErrorKind;
    let remaining = deadline.saturating_duration_since(std::time::Instant::now());
    let selector = args["observe"]
        .as_str()
        .or_else(|| args["action"].as_str())
        .unwrap_or("");
    let operation = format!("{op} {selector}");
    let operation = operation.trim_end();
    let timeout = |message: &str| {
        format!(
            "{message}: firefox {operation} after {} ms (runner budget {budget} ms)",
            remaining.as_millis()
        )
    };
    if budget == 0 {
        return Err(Refusal {
            code: ErrorCode::Timeout,
            message: timeout("runner operation deadline expired"),
            detail: serde_json::Value::Null,
        });
    }
    client
        .call_bounded(op, args, budget, deadline, transfers)
        .map_err(|error| {
            let (code, message) = match error.kind() {
                ErrorKind::TimedOut => (ErrorCode::Timeout, timeout(&error.to_string())),
                ErrorKind::InvalidData => (ErrorCode::ProtocolMismatch, error.to_string()),
                _ => (ErrorCode::Io, error.to_string()),
            };
            Refusal {
                code,
                message,
                detail: serde_json::Value::Null,
            }
        })?
        .map_err(|mut refusal| {
            if refusal.code == ErrorCode::Timeout {
                refusal.message = format!("{}: firefox {operation} (runner budget {budget} ms)", refusal.message);
            }
            refusal
        })
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct BrowserLauncher {
    pub session_id: u32,
    pub image: String,
    pub pid: u32,
    pub birth_filetime: u64,
}

#[derive(Clone, Debug, Deserialize, Serialize, PartialEq, Eq)]
#[serde(tag = "observe", rename_all = "lowercase", deny_unknown_fields)]
pub enum DesktopObservation {
    Processes {
        start_id: u64,
    },
    Modules {
        start_id: u64,
        pid: u32,
        birth_filetime: u64,
    },
    Activity {
        start_id: u64,
    },
    Window {
        start_id: u64,
    },
    Invoke {
        start_id: u64,
        hwnd: u64,
    },
    #[serde(rename = "display-workload")]
    DisplayWorkload {
        session_id: u32,
        instance_id: String,
        workload: crate::desktop_qualification::Workload,
    },
    #[serde(rename = "dwm-shell")]
    DwmShell {
        duration_ms: u64,
    },
    #[serde(rename = "dwm-end")]
    DwmEnd {
        instance_id: String,
        boot_start: u64,
    },
    #[serde(rename = "window-drag")]
    WindowDrag {
        method: crate::qualification::DragMethod,
        settle_ms: u32,
    },
    #[serde(rename = "flip-arm")]
    FlipArm {
        arm: crate::qualification::FlipArm,
    },
    #[serde(rename = "flip-logon")]
    FlipLogon,
    #[serde(rename = "flip-diagnostics")]
    FlipDiagnostics {
        instance_id: String,
        boot_start: u64,
        settle_ms: u32,
    },
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct ObservationStamp {
    pub boot_id: String,
    pub session_id: u32,
    pub utc: String,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct ObservedProcess {
    pub pid: u32,
    pub parent: u32,
    pub birth_filetime: u64,
    pub image: String,
    pub role: String,
    pub command: String,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct ObservedLauncher {
    #[serde(flatten)]
    pub identity: BrowserLauncher,
    pub parent: u32,
    pub role: String,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct BrowserProcesses {
    pub launcher: ObservedLauncher,
    pub root: ObservedProcess,
    pub related: Vec<ObservedProcess>,
    pub profile: String,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct ProcessObservation {
    #[serde(flatten)]
    pub stamp: ObservationStamp,
    #[serde(flatten)]
    pub processes: BrowserProcesses,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct ModuleSignature {
    pub valid: bool,
    pub signer: Option<String>,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct MappedModule {
    pub path: String,
    pub base: u64,
    pub size: u32,
    pub sha256: String,
    pub signature: ModuleSignature,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct ModuleObservation {
    #[serde(flatten)]
    pub stamp: ObservationStamp,
    pub process: ObservedProcess,
    pub modules: Vec<MappedModule>,
}

#[derive(Clone, Debug, Deserialize, Serialize, PartialEq, Eq)]
pub struct Monitor {
    pub device: String,
    pub x: i32,
    pub y: i32,
    pub width: i32,
    pub height: i32,
}

#[derive(Clone, Debug, Deserialize, Serialize, PartialEq, Eq)]
pub struct DxgiOutput {
    pub device: String,
    pub desktop: [i32; 4],
    pub attached: bool,
    pub rotation: u32,
}

#[derive(Clone, Debug, Deserialize, Serialize, PartialEq, Eq)]
pub struct DxgiAdapter {
    pub description: String,
    pub vendor: u32,
    pub device: u32,
    pub luid: String,
    pub software: bool,
    pub displays: Vec<DxgiOutput>,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct EngineCounter {
    pub instance: String,
    pub value: f64,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct ActivityObservation {
    #[serde(flatten)]
    pub stamp: ObservationStamp,
    pub display: Monitor,
    pub dxgi: Vec<DxgiAdapter>,
    pub processes: BrowserProcesses,
    pub gpu_engine: Vec<EngineCounter>,
    pub engine_utc: String,
}

#[derive(Deserialize, Serialize)]
pub struct DragSample {
    pub boot_id: String,
    pub session_id: u32,
    pub attempt: crate::qualification::DragAttempt,
}

#[derive(Deserialize, Serialize)]
pub struct FlipArmSample {
    pub arm: crate::qualification::FlipArm,
}

#[derive(Deserialize, Serialize)]
pub struct FlipLogonSample {
    pub boot_id: String,
    pub user: Option<String>,
    pub processes: Vec<FlipProcess>,
}

#[derive(Deserialize, Serialize)]
pub struct FlipProcess {
    pub pid: u32,
    pub session: u32,
    pub image: String,
}

#[derive(Deserialize, Serialize)]
pub struct FlipSample {
    pub boot_id: String,
    pub instance_id: String,
    pub diagnostics: crate::qualification::FlipDiagnostics,
}
