//! Assemble a bracketed console checkpoint from the runner protocol.

use crate::collectors::visible_canvas::{Capture, Checkpoint, Launch};
use crate::runner_client::Failure;
use crate::runner_client::{Client, Transfers};
use crate::runner_session::ErrorCode;
use serde_json::{Value, json};
use std::io::{self, Read, Write};
use std::time::Instant;

pub struct CheckpointCapture {
    pub page: Value,
    pub checkpoint: Checkpoint,
    pub png: Vec<u8>,
    window: Value,
    pub metadata: Value,
}

impl CheckpointCapture {
    pub fn launch(&self, run_id: &str, webgl: u8, launch_utc: &str, invoke_utc: &str) -> Result<Launch, Failure> {
        serde_json::from_value(json!({
            "webgl":webgl,"runId":run_id,"hwnd":self.window["hwnd"].to_string(),
            "ownerPid":self.window["ownerPid"],"ownerCreatedUtc":self.window["ownerCreatedUtc"],
            "dpiAwareness":self.window["dpi_awareness"],"device":self.window["screen"]["device"],
            "launchUtc":launch_utc,"invokeUtc":invoke_utc,
        }))
        .map_err(|error| mismatch(&error.to_string()))
    }

    pub fn capture(&self) -> Capture<'_> {
        Capture {
            checkpoint: &self.checkpoint,
            png: &self.png,
        }
    }
}

pub(crate) enum CheckpointError {
    Acquisition(Failure),
    Projection(Failure),
}

impl From<Failure> for CheckpointError {
    fn from(error: Failure) -> Self {
        Self::Acquisition(error)
    }
}

impl CheckpointError {
    fn into_failure(self) -> Failure {
        match self {
            Self::Acquisition(error) | Self::Projection(error) => error,
        }
    }
}

pub fn capture<T: Read + Write>(
    client: &mut Client<T>,
    start_id: u64,
    deadline: Instant,
) -> Result<CheckpointCapture, Failure> {
    let before = observe_window(client, start_id, deadline).map_err(CheckpointError::into_failure)?;
    capture_observed(client, start_id, deadline, before).map_err(CheckpointError::into_failure)
}

pub(crate) fn observe_window<T: Read + Write>(
    client: &mut Client<T>,
    start_id: u64,
    deadline: Instant,
) -> Result<Value, CheckpointError> {
    let selector = json!({"observe":"window","start_id":start_id});
    let before = call(client, "desktop", selector.clone(), deadline, Transfers::default())?;
    if before["boot_id"] != client.hello.boot_id
        || before["session_id"] != json!(client.hello.session_ids.console)
        || client.hello.session_ids.console.is_none()
    {
        return Err(CheckpointError::Projection(mismatch(
            "window observation is outside the runner console session",
        )));
    }
    Ok(before)
}

pub(crate) fn capture_observed<T: Read + Write>(
    client: &mut Client<T>,
    start_id: u64,
    deadline: Instant,
    before: Value,
) -> Result<CheckpointCapture, CheckpointError> {
    let selector = json!({"observe":"window","start_id":start_id});
    verify_observation(&before).map_err(CheckpointError::Projection)?;
    let display = before["screen"]["device"]
        .as_str()
        .filter(|name| !name.is_empty())
        .ok_or_else(|| CheckpointError::Projection(mismatch("window observation lacks a display")))?;
    let mut png = Vec::new();
    let mut bounded = PngSink(&mut png);
    let shot = call(
        client,
        "screenshot",
        json!({"display":display}),
        deadline,
        Transfers {
            payload: Some(&mut bounded),
            ..Default::default()
        },
    )?;
    let after = call(client, "desktop", selector, deadline, Transfers::default())?;
    project(before, shot, after, png).map_err(CheckpointError::Projection)
}

fn call<T: Read + Write>(
    client: &mut Client<T>,
    op: &str,
    args: Value,
    deadline: Instant,
    transfers: Transfers<'_>,
) -> Result<Value, Failure> {
    crate::managed_browser::firefox_call(client, op, args, deadline, transfers).map_err(|error| Failure {
        code: error.code,
        message: error.message,
        detail: error.detail,
    })
}

#[cfg(unix)]
pub(crate) fn diagnostic_screenshot<T: Read + Write>(
    client: &mut Client<T>,
    deadline: Instant,
) -> Result<Vec<u8>, Failure> {
    let mut png = Vec::new();
    let shot = call(
        client,
        "screenshot",
        json!({}),
        deadline,
        Transfers {
            payload: Some(&mut PngSink(&mut png)),
            ..Default::default()
        },
    )?;
    let (width, height) = crate::png::dimensions(&png)?;
    if shot["format"] != "png" || shot["width"] != width || shot["height"] != height {
        return Err(mismatch("invalid diagnostic screenshot dimensions"));
    }
    Ok(png)
}

struct PngSink<'a>(&'a mut Vec<u8>);
impl Write for PngSink<'_> {
    fn write(&mut self, data: &[u8]) -> io::Result<usize> {
        if (self.0.len() + data.len()) as u64 > crate::png::MAX_BYTES {
            return Err(io::Error::other("screenshot exceeds the runner PNG limit"));
        }
        self.0.write(data)
    }

    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

pub fn mismatch(message: &str) -> Failure {
    Failure::new(ErrorCode::Io, message)
}

pub fn window_handles(hwnd: u64) -> Value {
    json!({"hwnd":hwnd,"foregroundHwnd":hwnd})
}

fn verify_observation(observation: &Value) -> Result<(), Failure> {
    if observation["visible"] != true
        || observation["minimized"] != false
        || observation["cloaked"] != false
        || observation["hwnd"].as_u64().is_none_or(|hwnd| hwnd == 0)
        || observation["hwnd"] != observation["foregroundHwnd"]
        || observation["birth_filetime"].as_u64().is_none()
    {
        return Err(mismatch("window is not a verified foreground browser"));
    }
    Ok(())
}

pub(crate) fn project(
    mut before: Value,
    shot: Value,
    mut after: Value,
    png: Vec<u8>,
) -> Result<CheckpointCapture, Failure> {
    let page = before["page"].clone();
    if !page.is_object() || after["page"] != page {
        return Err(mismatch("page checkpoint changed during capture"));
    }
    if before["boot_id"].as_str().is_none()
        || before["session_id"].as_u64().is_none()
        || ["boot_id", "session_id"]
            .iter()
            .any(|key| before[key] != shot[key] || before[key] != after[key])
    {
        return Err(mismatch("checkpoint capture crossed boot or console session"));
    }
    verify_observation(&after)?;
    if [
        "hwnd",
        "ownerPid",
        "birth_filetime",
        "title",
        "window",
        "canvas",
        "screen",
        "dpi_awareness",
    ]
    .iter()
    .any(|key| before[key] != after[key])
    {
        return Err(mismatch("window identity or geometry changed during capture"));
    }
    let (width, height) = crate::png::dimensions(&png)?;
    if shot["format"] != "png"
        || shot["width"] != width
        || shot["height"] != height
        || shot["width"] != before["screen"]["width"]
        || shot["height"] != before["screen"]["height"]
    {
        return Err(mismatch("screenshot does not match the observed display"));
    }
    let metadata = json!({"before":before,"screenshot":shot,"after":after});
    let window = before.clone();
    // The retained canvas collector uses decimal HWND strings.
    for observation in [&mut before, &mut after] {
        for key in ["hwnd", "foregroundHwnd"] {
            observation[key] = json!(observation[key].to_string());
        }
    }
    before["titleMatches"] = json!(true);
    after["titleMatches"] = json!(true);
    let checkpoint = serde_json::from_value(json!({
        "sha256":shot["sha256"],"page":page,"before":before,"after":after,
        "captureStartUtc":shot["capture_start_utc"],"captureEndUtc":shot["capture_end_utc"],
    }))
    .map_err(|error| mismatch(&error.to_string()))?;
    Ok(CheckpointCapture {
        page,
        checkpoint,
        png,
        window,
        metadata,
    })
}
