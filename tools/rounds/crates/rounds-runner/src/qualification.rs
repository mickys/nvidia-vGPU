//! Assemble a bracketed console checkpoint from the runner protocol.

use crate::Failure;
use rounds_core::collectors::visible_canvas::{Capture, Checkpoint, Launch};
use rounds_core::runner_client::{Client, Transfers};
use rounds_core::runner_session::ErrorCode;
use serde_json::{Value, json};
use std::io::{self, Read, Write};
use std::time::Instant;

pub struct CheckpointCapture {
    pub page: Value,
    pub checkpoint: Checkpoint,
    pub png: Vec<u8>,
    window: Value,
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

pub fn capture<T: Read + Write>(
    client: &mut Client<T>,
    start_id: u64,
    deadline: Instant,
) -> Result<CheckpointCapture, Failure> {
    let selector = json!({"observe":"window","start_id":start_id});
    let before = call(client, "desktop", selector.clone(), deadline, Transfers::default())?;
    if before["boot_id"] != client.hello.boot_id
        || before["session_id"] != json!(client.hello.session_ids.console)
        || client.hello.session_ids.console.is_none()
    {
        return Err(mismatch("window observation is outside the runner console session"));
    }
    verify_observation(&before)?;
    let display = before["screen"]["device"]
        .as_str()
        .filter(|name| !name.is_empty())
        .ok_or_else(|| mismatch("window observation lacks a display"))?;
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
    project(before, shot, after, png)
}

fn call<T: Read + Write>(
    client: &mut Client<T>,
    op: &str,
    args: Value,
    deadline: Instant,
    transfers: Transfers<'_>,
) -> Result<Value, Failure> {
    let timeout = deadline.saturating_duration_since(Instant::now()).as_millis() as u64;
    if timeout == 0 {
        return Err(Failure::new(ErrorCode::Timeout, "checkpoint deadline expired"));
    }
    client
        .call_bounded(op, args, timeout, deadline, transfers)?
        .map_err(|error| Failure {
            code: error.code,
            message: error.message,
            detail: error.detail,
        })
}

struct PngSink<'a>(&'a mut Vec<u8>);
impl Write for PngSink<'_> {
    fn write(&mut self, data: &[u8]) -> io::Result<usize> {
        if (self.0.len() + data.len()) as u64 > rounds_core::png::MAX_BYTES {
            return Err(io::Error::other("screenshot exceeds the runner PNG limit"));
        }
        self.0.write(data)
    }

    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

fn mismatch(message: &str) -> Failure {
    Failure::new(ErrorCode::Io, message)
}

pub fn window_handles(hwnd: u64) -> Value {
    json!({"hwnd":hwnd,"foregroundHwnd":hwnd})
}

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

fn project(mut before: Value, shot: Value, mut after: Value, png: Vec<u8>) -> Result<CheckpointCapture, Failure> {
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
    let (width, height) = rounds_core::png::dimensions(&png)?;
    if shot["format"] != "png"
        || shot["width"] != width
        || shot["height"] != height
        || shot["width"] != before["screen"]["width"]
        || shot["height"] != before["screen"]["height"]
    {
        return Err(mismatch("screenshot does not match the observed display"));
    }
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
    })
}

pub fn engine_sample(text: &str) -> Result<Value, Failure> {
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
    if headings.len() != values.len() || headings.len() < 2 || rows.next().is_some() {
        return Err(mismatch("GPU Engine sample is malformed"));
    }
    let mut samples = Vec::new();
    for (heading, value) in headings.into_iter().zip(values).skip(1) {
        let start = heading
            .find("GPU Engine(")
            .ok_or_else(|| mismatch("unknown GPU Engine counter"))?;
        let instance = heading[start + "GPU Engine(".len()..]
            .strip_suffix(r")\Utilization Percentage")
            .ok_or_else(|| mismatch("unknown GPU Engine counter"))?;
        let value: f64 = value.parse().map_err(|_| mismatch("invalid GPU Engine utilization"))?;
        if !value.is_finite() || value < 0.0 {
            return Err(mismatch("invalid GPU Engine utilization"));
        }
        samples.push(json!({"instance":instance,"value":value}));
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
