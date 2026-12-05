//! Edge diagnostic for the managed desktop activity result (§9.4.9).
use crate::{Failure, arguments};
use rounds_core::edge_desktop::SystemInfo;
use rounds_core::runner_session::ErrorCode;
use serde::Deserialize;
use serde_json::Value;
use std::io::{self, BufRead, BufReader, Read, Write};
use std::time::{Duration, Instant};

#[cfg(windows)]
#[allow(unsafe_code)]
pub mod win32;

const COMMAND: &[u8] = b"{\"id\":1,\"method\":\"SystemInfo.getInfo\"}\0";
const MAX_REPLY_BYTES: u64 = 256 * 1024;
const MAX_WAIT: Duration = Duration::from_secs(15);

#[derive(Deserialize)]
#[serde(tag = "observe", rename_all = "lowercase", deny_unknown_fields)]
enum Request {
    Activity { start_id: u64 },
}

/// Owned by one verified managed Edge launch. Dropping the launch drops the
/// channel. Cache a successful diagnostic for subsequent activity snapshots.
pub struct EdgeActivity<Channel> {
    start_id: u64,
    channel: Channel,
    attempted: bool,
    result: Option<Value>,
}

impl<Channel> EdgeActivity<Channel> {
    pub fn new(start_id: u64, channel: Channel) -> Self {
        Self {
            start_id,
            channel,
            attempted: false,
            result: None,
        }
    }

    /// Enrich the activity result from the same managed launch. The worker
    /// provides the existing boot, session, process and activity observations.
    pub fn observe(
        &mut self,
        args: Value,
        mut activity: Value,
        deadline: Instant,
        collect: impl FnOnce(&mut Channel, Instant) -> Result<Value, Failure>,
    ) -> Result<Value, Failure> {
        let Request::Activity { start_id } = arguments(args)?;
        if start_id != self.start_id {
            return Err(Failure::new(ErrorCode::BadRequest, "Edge activity start ID mismatch"));
        }
        let fields = activity
            .as_object_mut()
            .ok_or_else(|| Failure::new(ErrorCode::Internal, "invalid Edge activity observation"))?;
        if deadline <= Instant::now() {
            return Err(Failure::new(ErrorCode::Timeout, "Edge activity deadline expired"));
        }
        if self.result.is_none() {
            // A partial request cannot be retried on an uncertain CDP stream.
            if std::mem::replace(&mut self.attempted, true) {
                return Err(Failure::new(
                    ErrorCode::ToolFailed,
                    "Edge diagnostic query already attempted",
                ));
            }
            let result = collect(&mut self.channel, deadline.min(Instant::now() + MAX_WAIT))?;
            if !result["gpu"].is_object() {
                return Err(Failure::new(
                    ErrorCode::ToolFailed,
                    "Edge SystemInfo result has no GPU object",
                ));
            }
            self.result = Some(result);
        }
        let system_info = SystemInfo {
            start_id,
            result: self.result.as_ref().unwrap().clone(),
        };
        fields.insert(
            "system_info".into(),
            serde_json::to_value(system_info).map_err(io::Error::other)?,
        );
        Ok(activity)
    }
}

/// Chromium uses NUL-delimited JSON on the launch-owned DevTools pipes.
pub fn query(mut input: impl Write, output: impl Read) -> Result<Value, Failure> {
    input.write_all(COMMAND)?;
    input.flush()?;
    let mut output = BufReader::new(output.take(MAX_REPLY_BYTES + 1));
    let mut frame = Vec::new();
    let mut total = 0;
    loop {
        frame.clear();
        total += output.read_until(0, &mut frame)? as u64;
        if total > MAX_REPLY_BYTES {
            return Err(Failure::new(ErrorCode::TooLarge, "Edge DevTools reply exceeds 256 KiB"));
        }
        if frame.pop() != Some(0) {
            return Err(Failure::new(ErrorCode::ToolFailed, "Edge DevTools reply incomplete"));
        }
        let message: Value =
            serde_json::from_slice(&frame).map_err(|error| Failure::new(ErrorCode::ToolFailed, error.to_string()))?;
        if message.get("id").is_none() && message["method"].is_string() {
            continue;
        }
        if message["id"].as_u64() == Some(1) && message.get("error").is_none() && message["result"].is_object() {
            return Ok(message["result"].clone());
        }
        return Err(Failure::new(ErrorCode::ToolFailed, "invalid Edge SystemInfo reply"));
    }
}

#[cfg(test)]
mod tests;
