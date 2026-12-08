pub mod adapters;
pub mod browser_evidence;
pub mod dwm;
pub mod edge_activity;
pub mod file_policy;
pub mod portable;
pub mod qualification;

use rounds_core::runner_client::{Stream, send_stream};
use rounds_core::runner_proto::upload_streams;
use rounds_core::runner_session::{ErrorCode, Hello, protocol_error, refusal, response, runner_hello};
use rounds_core::runner_wire::{Frame, MAX_DATA_PAYLOAD, SCHEMA};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use std::collections::BTreeMap;
use std::io::{self, Read, Write};
use std::sync::{
    Mutex,
    atomic::{AtomicBool, Ordering},
};
use std::time::{Duration, Instant};

pub use rounds_core::runner_client::Failure;

#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
struct Request {
    #[serde(rename = "schema")]
    _schema: String,
    id: u64,
    op: String,
    args: Value,
    #[serde(rename = "timeout_ms")]
    _timeout_ms: u64,
}

#[derive(Clone, Copy, Debug, Deserialize, Serialize, PartialEq, Eq)]
#[serde(rename_all = "lowercase")]
pub enum Session {
    System,
    Interactive,
}

#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct Transfer {
    pub sha256: String,
    pub bytes: u64,
}

#[derive(Clone, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct PaintExec {
    pub expected_sha256: String,
    pub watchdog_ms: u64,
}

#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct Exec {
    pub path: String,
    pub args: Vec<String>,
    pub env: BTreeMap<String, String>,
    pub cwd: String,
    pub session: Session,
    pub stdin: Option<Transfer>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub paint: Option<PaintExec>,
}

#[derive(Clone, Copy, Debug, Deserialize, Serialize, PartialEq, Eq)]
#[serde(rename_all = "lowercase")]
pub enum Browser {
    Firefox,
    Edge,
}

#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct BrowserStart {
    pub browser: Browser,
    pub expected_sha256: String,
    pub lifetime_ms: u64,
    pub path: String,
    pub args: Vec<String>,
    pub env: BTreeMap<String, String>,
    pub cwd: String,
    pub session: Session,
    pub stdin: Option<Transfer>,
}

#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
struct BrowserTerminal {
    start_id: u64,
}

pub use rounds_core::managed_browser::{BrowserFile, BrowserLauncher, DesktopObservation};

pub struct ManagedTerminal {
    pub output: Execution,
    pub forced: bool,
    pub evidence_dir: String,
    pub evidence: Vec<BrowserFile>,
}

/// Arguments for the console screenshot operation (DESIGN §9.4.8).
#[derive(Default, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct Screenshot {
    #[serde(skip_serializing_if = "Option::is_none")]
    pub display: Option<String>,
}

pub struct Execution {
    pub pid: Option<u32>,
    pub exit_code: u32,
    pub watchdog_expired: bool,
    pub stdout: Vec<u8>,
    pub stderr: Vec<u8>,
    pub stdout_truncated: bool,
    pub stderr_truncated: bool,
}

pub struct Reply {
    pub result: Value,
    pub payload: Option<Box<dyn Read>>,
}

impl From<Value> for Reply {
    fn from(result: Value) -> Self {
        Self { result, payload: None }
    }
}

pub trait Output: Sync {
    fn chunk(&self, stream: u8, bytes: &[u8]) -> io::Result<()>;
    fn failed(&self) -> bool;
}

pub struct OutputFrames<W> {
    id: u64,
    state: Mutex<OutputState<W>>,
    failed: AtomicBool,
}

struct OutputState<W> {
    writer: W,
    streams: [Stream; 2],
    failure: Option<io::Error>,
}

impl<W: Write + Send> OutputFrames<W> {
    pub fn new(id: u64, writer: W) -> Self {
        Self {
            id,
            state: Mutex::new(OutputState {
                writer,
                streams: Default::default(),
                failure: None,
            }),
            failed: AtomicBool::new(false),
        }
    }

    pub fn finish(self) -> io::Result<[Stream; 2]> {
        let OutputState { streams, failure, .. } = self.state.into_inner().unwrap();
        failure.map_or(Ok(streams), Err)
    }

    pub fn into_writer(self) -> io::Result<W> {
        let OutputState { writer, failure, .. } = self.state.into_inner().unwrap();
        failure.map_or(Ok(writer), Err)
    }
}

impl<W: Write + Send> Output for OutputFrames<W> {
    fn chunk(&self, stream: u8, bytes: &[u8]) -> io::Result<()> {
        let mut state = self.state.lock().unwrap();
        let OutputState {
            writer,
            streams,
            failure,
        } = &mut *state;
        if let Some(error) = failure {
            return Err(io::Error::new(error.kind(), error.to_string()));
        }
        let Some(stream_state) = stream.checked_sub(1).and_then(|index| streams.get_mut(index as usize)) else {
            return Err(protocol_error("invalid exec stream"));
        };
        let sequence = stream_state.next_sequence();
        let result = if bytes.len() > MAX_DATA_PAYLOAD {
            Err(protocol_error("oversize exec frame"))
        } else {
            stream_state.accept(sequence, bytes).and_then(|()| {
                Frame::Data {
                    request_id: self.id,
                    stream,
                    sequence,
                    bytes: bytes.to_vec(),
                }
                .write(writer)
            })
        };
        if let Err(error) = result {
            let returned = io::Error::new(error.kind(), error.to_string());
            *failure = Some(error);
            self.failed.store(true, Ordering::Release);
            return Err(returned);
        }
        Ok(())
    }

    fn failed(&self) -> bool {
        self.failed.load(Ordering::Acquire)
    }
}

pub trait Platform {
    fn exec(
        &mut self,
        args: Exec,
        stdin: Option<Vec<u8>>,
        received: Instant,
        timeout: Duration,
        output: &dyn Output,
    ) -> Result<Execution, Failure>;
    fn browser_start(
        &mut self,
        _id: u64,
        _args: BrowserStart,
        _received: Instant,
        _timeout: Duration,
    ) -> Result<BrowserLauncher, Failure> {
        Err(bad("managed exec unavailable"))
    }
    fn browser_terminal(
        &mut self,
        _start_id: u64,
        _stop: bool,
        _received: Instant,
        _timeout: Duration,
    ) -> Result<ManagedTerminal, Failure> {
        Err(bad("managed exec unavailable"))
    }
    fn desktop_observe(
        &mut self,
        _observation: DesktopObservation,
        _received: Instant,
        _timeout: Duration,
    ) -> Result<Value, Failure> {
        Err(bad("desktop observation unavailable"))
    }
    fn terminal_session_lost(&self) -> bool {
        false
    }
    fn session_ended(&mut self) {}
    /// Open a temporary upload sink. It is finalized only after digest and
    /// size validation. Dropping the sink must abandon the upload.
    fn open_put(&mut self, path: &str) -> Result<Box<dyn Upload>, Failure>;
    fn operation(
        &mut self,
        id: u64,
        op: &str,
        args: Value,
        received: Instant,
        timeout: Duration,
    ) -> Result<Reply, Failure>;
    fn shutdown(&mut self) -> Result<(), Failure>;
    fn utc_now(&self) -> String;
    fn take_logs(&mut self) -> Vec<String> {
        Vec::new()
    }
}

pub trait Upload: Write {
    fn commit(self: Box<Self>) -> Result<(), Failure>;
}

fn bad(message: impl Into<String>) -> Failure {
    Failure::new(ErrorCode::BadRequest, message)
}

pub fn arguments<T: serde::de::DeserializeOwned>(args: Value) -> Result<T, Failure> {
    serde_json::from_value(args).map_err(|error| bad(error.to_string()))
}

fn drain(
    transport: &mut impl Read,
    id: u64,
    stream: u8,
    limit: u64,
    mut sink: impl Write,
    deadline: Option<(Instant, Duration)>,
) -> io::Result<Result<Stream, Failure>> {
    let mut state = Stream::default();
    let mut failure = None;
    while !state.ended() {
        let Some(Frame::Data {
            request_id,
            stream: received_stream,
            sequence,
            bytes,
        }) = Frame::read(&mut *transport)?
        else {
            return Err(protocol_error("expected upload frame"));
        };
        if request_id != id || stream != received_stream {
            return Err(protocol_error("wrong upload id or stream"));
        }
        state.accept(sequence, &bytes)?;
        if let Some((received, timeout)) = deadline
            && received.elapsed() >= timeout
        {
            failure.get_or_insert_with(|| Failure::new(ErrorCode::Timeout, "upload deadline expired"));
        }
        if state.bytes() > limit {
            failure.get_or_insert_with(|| Failure::new(ErrorCode::DigestMismatch, "upload exceeds declared length"));
        }
        if failure.is_none() {
            failure = sink.write_all(&bytes).err().map(Failure::from);
        }
    }
    Ok(failure.map_or(Ok(state), Err))
}

fn checked_upload(state: Result<Stream, Failure>, expected: Transfer) -> Result<Stream, Failure> {
    let state = state?;
    if state.digest() != expected.sha256 || state.bytes() != expected.bytes {
        return Err(Failure::new(
            ErrorCode::DigestMismatch,
            "upload digest or length differs",
        ));
    }
    Ok(state)
}

fn upload_deadline(received: Instant, timeout: Duration) -> Result<(), Failure> {
    if received.elapsed() >= timeout {
        return Err(Failure::new(ErrorCode::Timeout, "upload deadline expired"));
    }
    Ok(())
}

fn put(
    transport: &mut impl Read,
    platform: &mut impl Platform,
    id: u64,
    args: Result<Value, Failure>,
    received: Instant,
    timeout: Duration,
) -> io::Result<Result<Value, Failure>> {
    const LIMIT: u64 = 2 * 1024 * 1024 * 1024;
    #[derive(Deserialize, Serialize)]
    #[serde(deny_unknown_fields)]
    struct Put {
        guest_path: String,
        sha256: String,
        bytes: u64,
    }
    let prepared = args.and_then(arguments::<Put>).and_then(|args| {
        if args.bytes > LIMIT {
            return Err(Failure::new(ErrorCode::TooLarge, "put exceeds 2 GiB"));
        }
        let upload = platform.open_put(&args.guest_path)?;
        Ok((
            Transfer {
                sha256: args.sha256,
                bytes: args.bytes,
            },
            upload,
        ))
    });
    let (expected, mut upload) = match prepared {
        Ok(prepared) => prepared,
        Err(error) => {
            let _ = drain(transport, id, 0, 0, io::sink(), None)?;
            return Ok(Err(error));
        }
    };
    let state = drain(transport, id, 0, expected.bytes, &mut upload, Some((received, timeout)))?;
    Ok(upload_deadline(received, timeout)
        .and_then(|()| checked_upload(state, expected))
        .and_then(|state| {
            upload.commit()?;
            Ok(json!({"sha256": state.digest(), "bytes": state.bytes()}))
        }))
}

fn managed_exec(
    transport: &mut (impl Read + Write + Send),
    platform: &mut impl Platform,
    id: u64,
    mut args: Value,
    valid_envelope: bool,
    received: Instant,
    timeout: Duration,
) -> io::Result<Result<Value, Failure>> {
    if upload_streams("exec", &args).is_some() {
        let _ = drain(transport, id, 3, 0, io::sink(), None)?;
        return Ok(Err(bad("managed exec does not accept stdin uploads")));
    }
    if !valid_envelope {
        return Ok(Err(bad("invalid exec envelope")));
    }
    if let Err(failure) = upload_deadline(received, timeout) {
        return Ok(Err(failure));
    }
    let action = args.as_object_mut().and_then(|args| args.remove("action"));
    match action.as_ref().and_then(Value::as_str) {
        Some("start") => Ok(arguments::<BrowserStart>(args).and_then(|args| {
            if args.session != Session::Interactive
                || args.lifetime_ms == 0
                || args.stdin.is_some()
                || args.expected_sha256.len() != 64
                || !args.expected_sha256.bytes().all(|byte| byte.is_ascii_hexdigit())
            {
                return Err(bad("invalid managed browser start"));
            }
            let valid_args = match args.browser {
                Browser::Firefox => {
                    matches!(args.args.as_slice(), [url] if url.starts_with("file:///") && !url.contains('\0'))
                }
                Browser::Edge => rounds_core::edge_desktop::valid_launch_args(&args.args),
            };
            // Only the runner supplies browser process environment and policy.
            if !args.env.is_empty() || !valid_args {
                return Err(bad("expected one local browser workload URL"));
            }
            platform
                .browser_start(id, args, received, timeout)
                .map(|launcher| json!(launcher))
        })),
        Some(action @ ("wait" | "stop")) => {
            let terminal = arguments::<BrowserTerminal>(args).and_then(|args| {
                if args.start_id == 0 || args.start_id >= id {
                    return Err(bad("invalid managed start ID"));
                }
                platform.browser_terminal(args.start_id, action == "stop", received, timeout)
            });
            if platform.terminal_session_lost() {
                return Err(io::Error::new(
                    io::ErrorKind::BrokenPipe,
                    "host disconnected during managed exec",
                ));
            }
            let ManagedTerminal {
                output,
                forced,
                evidence_dir,
                evidence,
            } = match terminal {
                Ok(result) => result,
                Err(failure) => return Ok(Err(failure)),
            };
            let frames = OutputFrames::new(id, transport);
            for (stream, bytes) in [(1, &output.stdout), (2, &output.stderr)] {
                for chunk in bytes.chunks(MAX_DATA_PAYLOAD) {
                    frames.chunk(stream, chunk)?;
                }
                frames.chunk(stream, &[])?;
            }
            let [stdout, stderr] = frames.finish()?;
            Ok(Ok(json!({
                "exit_code": output.exit_code, "forced": forced,
                "browser_evidence_dir": evidence_dir, "browser_evidence": evidence,
                "stdout_sha256": stdout.digest(), "stdout_bytes": stdout.bytes(), "stdout_truncated": output.stdout_truncated,
                "stderr_sha256": stderr.digest(), "stderr_bytes": stderr.bytes(), "stderr_truncated": output.stderr_truncated,
                "duration_ms": received.elapsed().as_millis() as u64,
            })))
        }
        _ => Ok(Err(bad("invalid managed exec action"))),
    }
}

fn exec(
    transport: &mut (impl Read + Write + Send),
    platform: &mut impl Platform,
    id: u64,
    args: Value,
    valid_envelope: bool,
    received: Instant,
    timeout: Duration,
) -> io::Result<Result<Value, Failure>> {
    const LIMIT: u64 = 64 * 1024 * 1024;
    let stdin_present = upload_streams("exec", &args).is_some();
    let has_stdin_key = args.get("stdin").is_some();
    let mut args = match arguments::<Exec>(args) {
        Ok(args) if valid_envelope && has_stdin_key => args,
        result => {
            if stdin_present {
                let _ = drain(transport, id, 3, 0, io::sink(), None)?;
            }
            return Ok(Err(result
                .err()
                .unwrap_or_else(|| bad("invalid exec envelope or stdin"))));
        }
    };
    let stdin = match args.stdin.take() {
        Some(expected) if expected.bytes > LIMIT => {
            let _ = drain(transport, id, 3, 0, io::sink(), None)?;
            return Ok(Err(Failure::new(ErrorCode::TooLarge, "stdin exceeds 64 MiB")));
        }
        Some(expected) => {
            let mut bytes = Vec::new();
            let state = drain(transport, id, 3, expected.bytes, &mut bytes, Some((received, timeout)))?;
            if let Err(error) = upload_deadline(received, timeout).and_then(|()| checked_upload(state, expected)) {
                return Ok(Err(error));
            }
            Some(bytes)
        }
        None => None,
    };
    if let Err(error) = upload_deadline(received, timeout) {
        return Ok(Err(error));
    }
    let paint = args.paint.clone();
    if let Some(paint) = &paint
        && (args.session != Session::Interactive
            || stdin.is_some()
            || args.args.len() != 3
            || args.args[0].is_empty()
            || !args.args[1].parse::<u64>().is_ok_and(|ms| (1..=60_000).contains(&ms))
            || !(1..=120_000).contains(&paint.watchdog_ms)
            || paint.expected_sha256.len() != 64
            || !paint.expected_sha256.bytes().all(|byte| byte.is_ascii_hexdigit())
            || Duration::from_millis(paint.watchdog_ms) > timeout.saturating_sub(received.elapsed()))
    {
        return Ok(Err(bad("invalid paint execution binding")));
    }
    let frames = OutputFrames::new(id, transport);
    let output = platform.exec(args, stdin, received, timeout, &frames);
    let [stdout, stderr] = frames.finish()?;
    let output = match output {
        Ok(output) => output,
        Err(error) => return Ok(Err(error)),
    };
    if !stdout.ended() || !stderr.ended() {
        return Err(protocol_error("exec completed without ending output streams"));
    }
    let mut reply = json!({
        "exit_code": output.exit_code,
        "stdout_sha256": stdout.digest(), "stdout_bytes": stdout.bytes(), "stdout_truncated": output.stdout_truncated,
        "stderr_sha256": stderr.digest(), "stderr_bytes": stderr.bytes(), "stderr_truncated": output.stderr_truncated,
        "duration_ms": received.elapsed().as_millis() as u64,
    });
    if let Some(paint) = paint {
        reply["paint"] = json!({
            "task_result":0,"launched":true,"exit_code":output.exit_code,
            "watchdog_expired":output.watchdog_expired,"worker_error":false,"image_sha256":paint.expected_sha256,
        });
    }
    Ok(Ok(reply))
}

// A payload read failure can still be reported over a healthy transport.
struct PayloadReader {
    source: Box<dyn Read>,
    error: Option<Failure>,
    received: Instant,
    timeout: Duration,
}

impl Read for PayloadReader {
    fn read(&mut self, buffer: &mut [u8]) -> io::Result<usize> {
        loop {
            if let Err(error) = upload_deadline(self.received, self.timeout) {
                self.error = Some(Failure::new(error.code, "payload deadline expired"));
                return Ok(0);
            }
            match self.source.read(buffer) {
                Err(error) if error.kind() == io::ErrorKind::Interrupted => continue,
                Err(error) => {
                    self.error = Some(Failure::new(ErrorCode::Io, error.to_string()));
                    return Ok(0);
                }
                result => return result,
            }
        }
    }
}

fn send_reply(
    transport: &mut impl Write,
    id: u64,
    reply: Reply,
    received: Instant,
    timeout: Duration,
) -> io::Result<Result<Value, Failure>> {
    let Reply { mut result, payload } = reply;
    if let Some(source) = payload {
        let mut reader = PayloadReader {
            source,
            error: None,
            received,
            timeout,
        };
        let data = send_stream(transport, id, 0, &mut reader)?;
        if let Some(error) = reader.error {
            return Ok(Err(error));
        }
        result["sha256"] = json!(data.digest());
        result["bytes"] = json!(data.bytes());
    }
    Ok(Ok(result))
}

pub fn event(event: &str, at_utc: &str, id: Option<u64>, fields: Value) -> Frame {
    let mut fields = fields.as_object().cloned().unwrap_or_default();
    fields.extend([
        ("schema".into(), json!(SCHEMA)),
        ("event".into(), json!(event)),
        ("at_utc".into(), json!(at_utc)),
        ("id".into(), json!(id)),
    ]);
    Frame::Event(Value::Object(fields))
}

pub fn serve(
    transport: &mut (impl Read + Write + Send),
    hello: &Hello,
    platform: &mut impl Platform,
) -> io::Result<()> {
    let result = serve_inner(transport, hello, platform);
    platform.session_ended();
    if let Err(error) = &result
        && error.kind() == io::ErrorKind::InvalidData
    {
        let _ = event(
            "session-closing",
            &platform.utc_now(),
            None,
            json!({
                "reason": "protocol-error", "detail": error.to_string(),
            }),
        )
        .write(transport);
    }
    result
}

fn serve_inner(
    transport: &mut (impl Read + Write + Send),
    hello: &Hello,
    platform: &mut impl Platform,
) -> io::Result<()> {
    if !runner_hello(transport, hello)? {
        return Ok(());
    }
    let mut next = 1u64;
    while let Some(frame) = Frame::read(&mut *transport)? {
        let Frame::Request(value) = frame else {
            return Err(protocol_error("expected request"));
        };
        let received = Instant::now();
        if value["id"] != next || value["op"] == "hello" {
            return Err(protocol_error("unexpected request id or repeated hello"));
        }
        let timeout = value["timeout_ms"]
            .as_u64()
            .map(Duration::from_millis)
            .ok_or_else(|| protocol_error("missing or invalid request timeout_ms"))?;
        let envelope = serde_json::from_value::<Request>(value.clone());
        let reply = match (&envelope, value["op"].as_str()) {
            (request, Some("put")) => put(
                transport,
                platform,
                next,
                request.as_ref().map(|r| r.args.clone()).map_err(|e| bad(e.to_string())),
                received,
                timeout,
            )?,
            (request, Some("exec")) if value["args"].get("action").is_some() => managed_exec(
                transport,
                platform,
                next,
                value["args"].clone(),
                request.is_ok(),
                received,
                timeout,
            )?,
            (request, Some("exec")) => exec(
                transport,
                platform,
                next,
                value["args"].clone(),
                request.is_ok(),
                received,
                timeout,
            )?,
            (Ok(request), _) if request.args.is_object() => match (request.op.as_str(), &request.args) {
                ("power", args) if *args == json!({"action": "shutdown"}) => {
                    response(request.id, json!({"accepted": true})).write(&mut *transport)?;
                    transport.flush()?;
                    // The host can close its transport immediately after accepting the response.
                    let closing = event(
                        "session-closing",
                        &platform.utc_now(),
                        Some(next),
                        json!({"reason":"power", "detail":null}),
                    )
                    .write(&mut *transport);
                    let shutdown = platform.shutdown();
                    closing?;
                    if let Err(error) = shutdown {
                        event(
                            "log",
                            &platform.utc_now(),
                            Some(next),
                            json!({"level":"error", "message":error.message}),
                        )
                        .write(&mut *transport)?;
                    }
                    return transport.flush();
                }
                ("power", _) => Err(bad("expected power action shutdown")),
                ("screenshot", args) if let Err(failure) = arguments::<Screenshot>(args.clone()) => Err(failure),
                ("desktop", args) if args.get("observe").is_some() => arguments::<DesktopObservation>(args.clone())
                    .and_then(|observation| platform.desktop_observe(observation, received, timeout)),
                (op, _) => match platform.operation(next, op, request.args.clone(), received, timeout) {
                    Ok(reply) => send_reply(transport, next, reply, received, timeout)?,
                    Err(error) => Err(error),
                },
            },
            _ => Err(bad("invalid request envelope")),
        };
        for message in platform.take_logs() {
            event(
                "log",
                &platform.utc_now(),
                Some(next),
                json!({"level":"warn","message":message}),
            )
            .write(&mut *transport)?;
        }
        match reply {
            Ok(result) => response(next, result),
            Err(error) => refusal(next, error.code, &error.message, error.detail),
        }
        .write(&mut *transport)?;
        transport.flush()?;
        next = next
            .checked_add(1)
            .ok_or_else(|| protocol_error("request id exhausted"))?;
    }
    Ok(())
}
