//! Shared wire contract for the managed browser and its desktop observations.

use serde::{Deserialize, Serialize};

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
