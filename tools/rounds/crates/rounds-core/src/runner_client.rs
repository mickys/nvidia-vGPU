//! Sequential post-hello calls and their data streams (DESIGN §9).
use crate::runner_proto::upload_streams;
use crate::runner_session::{ErrorCode, Hello, host_hello_with_events, protocol_error, request};
use crate::runner_wire::{Frame, MAX_DATA_PAYLOAD};
use serde::Deserialize;
use serde_json::Value;
use sha2::{Digest, Sha256};
use std::io::{self, Read, Write};
use std::time::{Duration, Instant};

#[derive(Debug)]
pub struct Failure {
    pub code: ErrorCode,
    pub message: String,
    pub detail: Value,
}

impl Failure {
    pub fn new(code: ErrorCode, message: impl Into<String>) -> Self {
        Self {
            code,
            message: message.into(),
            detail: Value::Null,
        }
    }
}

impl From<io::Error> for Failure {
    fn from(error: io::Error) -> Self {
        let code = match error.kind() {
            io::ErrorKind::NotFound => ErrorCode::NotFound,
            io::ErrorKind::PermissionDenied => ErrorCode::AccessDenied,
            io::ErrorKind::TimedOut => ErrorCode::Timeout,
            _ => ErrorCode::Io,
        };
        Self::new(code, error.to_string())
    }
}

#[derive(Debug, Deserialize)]
pub struct Refusal {
    pub code: ErrorCode,
    pub message: String,
    pub detail: Value,
}

#[derive(Default)]
pub struct Stream {
    sequence: u32,
    digest: Sha256,
    bytes: u64,
    ended: bool,
}

impl Stream {
    pub fn accept(&mut self, sequence: u32, bytes: &[u8]) -> io::Result<()> {
        if self.ended || self.sequence != sequence {
            return Err(protocol_error("unexpected stream sequence"));
        }
        self.ended = bytes.is_empty();
        if !self.ended {
            self.sequence = self
                .sequence
                .checked_add(1)
                .ok_or_else(|| protocol_error("stream sequence overflow"))?;
        }
        self.bytes += bytes.len() as u64;
        self.digest.update(bytes);
        Ok(())
    }

    pub fn next_sequence(&self) -> u32 {
        self.sequence
    }

    pub fn ended(&self) -> bool {
        self.ended
    }

    pub fn matches(&self, bytes: &Value, digest: &Value) -> bool {
        self.ended && bytes.as_u64() == Some(self.bytes) && digest.as_str() == Some(&self.digest())
    }

    pub fn digest(&self) -> String {
        format!("{:x}", self.digest.clone().finalize())
    }

    pub fn bytes(&self) -> u64 {
        self.bytes
    }
}

pub fn send_stream(writer: &mut impl Write, id: u64, stream: u8, input: impl Read) -> io::Result<Stream> {
    send_stream_with(writer, id, stream, input, |_| Ok(()))
}

fn send_stream_with<W: Write>(
    writer: &mut W,
    id: u64,
    stream: u8,
    mut input: impl Read,
    mut progress: impl FnMut(&mut W) -> io::Result<()>,
) -> io::Result<Stream> {
    let mut state = Stream::default();
    let mut buffer = vec![0; MAX_DATA_PAYLOAD];
    loop {
        let n = input.read(&mut buffer)?;
        let sequence = state.sequence;
        state.accept(sequence, &buffer[..n])?;
        Frame::Data {
            request_id: id,
            stream,
            sequence,
            bytes: buffer[..n].to_vec(),
        }
        .write(&mut *writer)?;
        progress(writer)?;
        if state.ended {
            return Ok(state);
        }
    }
}

type Deadline<T> = fn(&mut T, Duration) -> io::Result<()>;

/// One connection. The caller records connection errors as runner-lost.
/// An event callback can append each event to the job's runner-events.jsonl.
pub struct Client<T> {
    transport: Option<T>,
    next_id: u64,
    deadline: Option<Deadline<T>>,
    pub hello: Hello,
}

/// Upload and download files can be passed as readers and writers without
/// accumulating entire transfers in memory.
#[derive(Default)]
pub struct Transfers<'a> {
    pub upload: Option<&'a mut dyn Read>,
    pub payload: Option<&'a mut dyn Write>,
    pub stdout: Option<&'a mut dyn Write>,
    pub stderr: Option<&'a mut dyn Write>,
}

impl<T: Read + Write> Client<T> {
    pub fn connect(transport: T, tool_id: &str, event: impl FnMut(Value) -> io::Result<()>) -> io::Result<Self> {
        Self::connect_inner(transport, tool_id, None, event)
    }

    /// The hook arms one absolute transport deadline for hello and for every
    /// subsequent call. Upload progress extends the deadline as needed.
    pub fn connect_with_deadlines(
        transport: T,
        tool_id: &str,
        deadline: fn(&mut T, Duration) -> io::Result<()>,
        event: impl FnMut(Value) -> io::Result<()>,
    ) -> io::Result<Self> {
        Self::connect_inner(transport, tool_id, Some(deadline), event)
    }

    fn connect_inner(
        mut transport: T,
        tool_id: &str,
        deadline: Option<Deadline<T>>,
        event: impl FnMut(Value) -> io::Result<()>,
    ) -> io::Result<Self> {
        if let Some(deadline) = deadline {
            deadline(&mut transport, Duration::from_secs(150))?;
        }
        let hello = host_hello_with_events(&mut transport, tool_id, event)?;
        Ok(Self {
            transport: Some(transport),
            next_id: 1,
            deadline,
            hello,
        })
    }

    #[cfg(unix)]
    pub(crate) fn is_closed(&self) -> bool {
        self.transport.is_none()
    }

    /// Calls any §9.4 op with its wire args. A remote refusal preserves the
    /// session. I/O and protocol errors discard it, and are never retried.
    pub fn call(
        &mut self,
        op: &str,
        args: Value,
        timeout_ms: u64,
        transfers: Transfers<'_>,
        event: impl FnMut(Value) -> io::Result<()>,
    ) -> io::Result<Result<Value, Refusal>> {
        self.call_inner(op, args, timeout_ms, transfers, None, event)
    }

    pub(crate) fn call_with_limit(
        &mut self,
        op: &str,
        args: Value,
        timeout_ms: u64,
        deadline: Instant,
    ) -> io::Result<Result<Value, Refusal>> {
        self.call_bounded(op, args, timeout_ms, deadline, Transfers::default())
    }

    pub fn next_request_id(&self) -> u64 {
        self.next_id
    }

    pub fn call_bounded(
        &mut self,
        op: &str,
        args: Value,
        timeout_ms: u64,
        deadline: Instant,
        transfers: Transfers<'_>,
    ) -> io::Result<Result<Value, Refusal>> {
        self.call_inner(op, args, timeout_ms, transfers, Some(deadline), |_| Ok(()))
    }

    /// Calls a binding operation within the shared step deadline, including
    /// request transmission and the normal relay grace period.
    #[cfg(unix)]
    pub(crate) fn call_until(
        &mut self,
        op: &str,
        args: Value,
        timeout_ms: u64,
        deadline: Instant,
    ) -> io::Result<Result<Value, Refusal>> {
        self.call_with_limit(op, args, timeout_ms, deadline)
    }

    #[cfg(unix)]
    pub(crate) fn call_with_transfers_until(
        &mut self,
        op: &str,
        args: Value,
        timeout_ms: u64,
        deadline: Instant,
        transfers: Transfers<'_>,
    ) -> io::Result<Result<Value, Refusal>> {
        self.call_bounded(op, args, timeout_ms, deadline, transfers)
    }

    #[cfg(unix)]
    pub(crate) fn call_within(
        &mut self,
        op: &str,
        args: Value,
        deadline: Instant,
        transfers: Transfers<'_>,
    ) -> io::Result<Result<Value, Refusal>> {
        let remaining = deadline.saturating_duration_since(Instant::now()).as_millis() as u64;
        if remaining == 0 {
            return Err(io::Error::from(io::ErrorKind::TimedOut));
        }
        self.call_inner(op, args, remaining, transfers, Some(deadline), |_| Ok(()))
    }

    fn call_inner(
        &mut self,
        op: &str,
        args: Value,
        timeout_ms: u64,
        transfers: Transfers<'_>,
        limit: Option<Instant>,
        mut event: impl FnMut(Value) -> io::Result<()>,
    ) -> io::Result<Result<Value, Refusal>> {
        let mut transport = self
            .transport
            .take()
            .ok_or_else(|| protocol_error("runner session closed"))?;
        let id = self.next_id;
        self.next_id = id
            .checked_add(1)
            .ok_or_else(|| protocol_error("request id exhausted"))?;
        let upload = upload_streams(op, &args);
        let expected = match op {
            "exec" if args["action"] == "start" => [false; 3],
            "exec" => [false, true, true],
            "eventlog" if args["action"] == "ci-bookmark" => [false; 3],
            "get" | "eventlog" | "ringlog" | "screenshot" => [true, false, false],
            "trace" if matches!(args["action"].as_str(), Some("stop" | "d3d-probe" | "upload-export")) => {
                [true, false, false]
            }
            "registry_get" if args["action"] == "binary-capture" => [true, false, false],
            "device" if args["action"] == "wddm-pnp" => [true, false, false],
            _ => [false; 3],
        };
        if upload.is_some() != transfers.upload.is_some() {
            self.next_id = id;
            self.transport = Some(transport);
            return Err(io::Error::new(io::ErrorKind::InvalidInput, "upload source mismatch"));
        }
        let budget = Duration::from_millis(timeout_ms);
        let grace = Duration::from_secs(30);
        let arm_for = |transport: &mut T, duration: Duration| {
            let duration = limit.map_or(duration, |limit| {
                duration.min(limit.saturating_duration_since(Instant::now()))
            });
            if duration.is_zero() {
                return Err(io::Error::new(
                    io::ErrorKind::TimedOut,
                    "runner operation deadline expired",
                ));
            }
            if let Some(deadline) = self.deadline {
                deadline(transport, duration)?;
            }
            Ok(())
        };
        arm_for(&mut transport, budget + grace)?;
        request(id, op, args, timeout_ms).write(&mut transport)?;
        let sent = Instant::now();
        let arm = |transport: &mut T| arm_for(transport, budget.saturating_sub(sent.elapsed()) + grace);
        arm(&mut transport)?;
        let uploaded = if let (Some(stream), Some(source)) = (upload, transfers.upload) {
            Some(send_stream_with(&mut transport, id, stream, source, arm)?)
        } else {
            None
        };
        transport.flush()?;
        if uploaded.is_some() {
            arm(&mut transport)?;
        }
        let mut sinks = [transfers.payload, transfers.stdout, transfers.stderr];
        let mut streams: [Stream; 3] = Default::default();
        let reply = loop {
            match Frame::read(&mut transport)? {
                Some(Frame::Event(value)) => event(value)?,
                Some(Frame::Data {
                    request_id,
                    stream,
                    sequence,
                    bytes,
                }) if request_id == id && expected.get(stream as usize) == Some(&true) => {
                    let stream = stream as usize;
                    streams[stream].accept(sequence, &bytes)?;
                    if let Some(sink) = &mut sinks[stream] {
                        sink.write_all(&bytes)?;
                    }
                }
                Some(Frame::Response(value)) if value["id"] == id => break value,
                None => return Err(io::Error::new(io::ErrorKind::UnexpectedEof, "runner response missing")),
                _ => return Err(protocol_error("unexpected runner frame")),
            }
        };
        let result = match reply["ok"].as_bool() {
            Some(true) if reply["result"].is_object() => {
                let result = reply["result"].clone();
                if op == "put" && !uploaded.is_some_and(|stream| stream.matches(&result["bytes"], &result["sha256"])) {
                    return Err(protocol_error("runner put length or digest mismatch"));
                }
                for (index, (bytes, digest)) in [
                    ("bytes", "sha256"),
                    ("stdout_bytes", "stdout_sha256"),
                    ("stderr_bytes", "stderr_sha256"),
                ]
                .into_iter()
                .enumerate()
                {
                    if expected[index] && !streams[index].matches(&result[bytes], &result[digest]) {
                        return Err(protocol_error("runner stream length or digest mismatch"));
                    }
                }
                Ok(result)
            }
            Some(false) => {
                let refusal: Refusal = serde_json::from_value(reply["error"].clone()).map_err(protocol_error)?;
                if op == "exec"
                    && refusal.detail.get("paint").is_some()
                    && streams.iter().any(|stream| stream.sequence != 0 || stream.ended())
                {
                    return Err(protocol_error(format!(
                        "paint refusal conflicts with output streams: {refusal:?}"
                    )));
                }
                Err(refusal)
            }
            _ => return Err(protocol_error("invalid runner response")),
        };
        if op == "power" && result.is_ok() {
            while let Ok(Some(frame)) = Frame::read(&mut transport) {
                if let Frame::Event(value) = frame {
                    event(value)?;
                }
            }
        } else {
            self.transport = Some(transport);
        }
        Ok(result)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::runner_session::{PROTOCOL, SessionIds, WorkVolume, response};
    use serde_json::json;

    struct Transcript(io::Cursor<Vec<u8>>);

    impl Read for Transcript {
        fn read(&mut self, data: &mut [u8]) -> io::Result<usize> {
            self.0.read(data)
        }
    }

    impl Write for Transcript {
        fn write(&mut self, bytes: &[u8]) -> io::Result<usize> {
            Ok(bytes.len())
        }

        fn flush(&mut self) -> io::Result<()> {
            Ok(())
        }
    }

    #[test]
    fn ci_bookmark_has_no_stream_and_ci_export_requires_verified_stream_zero() {
        let bookmark = json!({"boot_id":"boot","record":101,"utc":"2026-11-19T19:44:25Z"});
        let evtx = b"fixture EVTX";
        let mut bytes = Vec::new();
        for frame in [
            response(1, bookmark.clone()),
            Frame::Data {
                request_id: 2,
                stream: 0,
                sequence: 0,
                bytes: evtx.to_vec(),
            },
            Frame::Data {
                request_id: 2,
                stream: 0,
                sequence: 1,
                bytes: Vec::new(),
            },
            response(
                2,
                json!({"bytes":evtx.len(),"sha256":crate::sha256(&evtx[..]).unwrap()}),
            ),
            response(3, json!({})),
        ] {
            frame.write(&mut bytes).unwrap();
        }
        let mut client = Client {
            transport: Some(Transcript(io::Cursor::new(bytes))),
            next_id: 1,
            deadline: None,
            hello: Hello {
                protocol: PROTOCOL,
                runner_tool_id: "fixture".into(),
                runner_sha256: "fixture".into(),
                windows_build: "fixture".into(),
                boot_id: "boot".into(),
                session_ids: SessionIds { console: None },
                work_volume: WorkVolume::W,
            },
        };
        let request = |action| json!({"action":action});
        let reply = client
            .call("eventlog", request("ci-bookmark"), 30_000, Transfers::default(), |_| {
                Ok(())
            })
            .unwrap()
            .unwrap();
        assert_eq!(reply, bookmark);
        let mut received = Vec::new();
        client
            .call(
                "eventlog",
                request("ci-export"),
                30_000,
                Transfers {
                    payload: Some(&mut received),
                    ..Transfers::default()
                },
                |_| Ok(()),
            )
            .unwrap()
            .unwrap();
        assert_eq!(received, evtx);
        assert!(
            client
                .call("eventlog", request("ci-export"), 30_000, Transfers::default(), |_| Ok(
                    ()
                ))
                .is_err()
        );
    }
}
