#[cfg(target_os = "linux")]
mod daily;

use crate::local::{error, json_output};
#[cfg(not(target_os = "linux"))]
use rounds_core::job::Job;
use rounds_core::queue::{self, SlotBackend};
use rounds_core::result::Caller;
#[cfg(not(target_os = "linux"))]
use rounds_core::result::Status;
use rounds_core::state::{State, parse_utc_seconds};
use rounds_core::work::Error;
use serde::{Deserialize, Serialize};
use serde_json::Value;
use std::ffi::{OsStr, OsString};
use std::fs;
use std::io::{self, IsTerminal, Read, Write};
use std::os::fd::AsRawFd;
use std::os::unix::fs::{DirBuilderExt, FileTypeExt, PermissionsExt};
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Condvar, Mutex};
use std::time::{Duration, Instant};

pub(super) fn queue_command(state: &State, caller: &Caller, args: &[OsString], json: bool) -> Result<String, Error> {
    let args = args
        .iter()
        .map(|arg| arg.to_str().unwrap_or_default())
        .collect::<Vec<_>>();
    let scheduler = state.scheduler().map_err(queue_error)?;
    match args.as_slice() {
        [] | ["list"] | ["--all"] | ["list", "--all"] => {
            let all = args.contains(&"--all");
            let listing = scheduler.listing(all).map_err(queue_error)?;
            if json {
                json_output(&listing)
            } else {
                let listing = serde_json::to_value(listing).map_err(|err| error(70, err.to_string()))?;
                Ok(queue_summary(&listing))
            }
        }
        ["priority", id, value] => {
            let priority = value
                .parse::<u8>()
                .ok()
                .filter(|value| *value <= 9)
                .ok_or_else(|| error(64, "priority must be 0–9"))?;
            scheduler.priority(caller, id, priority).map_err(queue_error)?;
            Ok(String::new())
        }
        ["cancel", id] => {
            scheduler.cancel(caller, id).map_err(queue_error)?;
            Ok(String::new())
        }
        _ => Err(error(64, "invalid queue arguments")),
    }
}

fn queue_summary(listing: &Value) -> String {
    let field = |job: &Value, key: &str| job[key].as_str().unwrap_or("-").to_owned();
    let mut summary = String::new();
    for label in ["waiting", "running", "finished"] {
        for job in listing[label].as_array().into_iter().flatten() {
            let id = field(job, "job_id");
            let line = match label {
                "waiting" => format!(
                    "{id} waiting {} p{} {}\n",
                    job["queue_position"],
                    job["priority"],
                    field(&job["wait"], "last_reason")
                ),
                "running" => format!(
                    "{id} {} {} {}\n",
                    field(job, "state"),
                    field(job, "slot"),
                    field(job, "step")
                ),
                _ => format!("{id} {} {}\n", field(job, "status"), field(job, "finished_utc")),
            };
            summary.push_str(&line);
        }
    }
    summary
}

pub(super) fn is_cancel(argv: &[impl AsRef<OsStr>]) -> bool {
    matches!(argv, [queue, cancel, _] if queue.as_ref() == "queue" && cancel.as_ref() == "cancel")
}

pub(super) fn queue_error(err: io::Error) -> Error {
    let code = match err.kind() {
        io::ErrorKind::PermissionDenied => 2,
        io::ErrorKind::TimedOut => 4,
        io::ErrorKind::InvalidInput => 64,
        _ => 70,
    };
    error(code, err.to_string())
}

#[cfg(not(target_os = "linux"))]
struct Offline;

#[cfg(not(target_os = "linux"))]
impl SlotBackend for Offline {
    fn slots(&self) -> &[&str] {
        &[]
    }

    fn run(&self, _: &str, _: bool, _: &mut Job<'_>) -> io::Result<(Status, String)> {
        Err(io::Error::other("no native slot backend"))
    }
}

const REQUEST_TIMEOUT: Duration = Duration::from_secs(10);
const REQUEST_LIMIT: usize = 1024 * 1024;
const CONNECTION_LIMIT: usize = 16;
const STDERR_LIMIT: usize = 64 * 1024;

#[derive(Deserialize, Serialize)]
struct Request {
    schema: String,
    token: Option<String>,
    card: Option<u32>,
    argv: Vec<String>,
    json: bool,
    // The client opens the file with its own permissions. The daemon never
    // opens a caller-supplied path using its service account's credentials.
    #[serde(skip_serializing_if = "Option::is_none")]
    findings: Option<String>,
}

#[derive(Deserialize)]
struct RoleToken {
    role: rounds_core::result::Role,
    subject: String,
    issued_utc: String,
    expires_utc: String,
}

fn token_path(state: &State, token: &str) -> io::Result<PathBuf> {
    let digest = rounds_core::sha256(token.as_bytes())?;
    state.path(format!("state/tokens/{digest}.json"))
}

fn authenticated_caller(state: &State, token: Option<&str>, card: Option<u32>) -> Option<Caller> {
    let token = token.filter(|token| {
        token.len() == 64
            && token
                .bytes()
                .all(|byte| byte.is_ascii_hexdigit() && !byte.is_ascii_uppercase())
    })?;
    let path = token_path(state, token).ok()?;
    let metadata = fs::symlink_metadata(&path).ok()?;
    if !metadata.is_file() || metadata.permissions().mode() & 0o777 != 0o600 {
        return None;
    }
    let record: RoleToken = serde_json::from_slice(&fs::read(path).ok()?).ok()?;
    let now = std::time::UNIX_EPOCH.elapsed().ok()?;
    let issued = parse_utc_seconds(&record.issued_utc)?;
    let expires = parse_utc_seconds(&record.expires_utc)?;
    if issued > now || expires <= now || record.subject.trim().is_empty() {
        return None;
    }
    Some(Caller {
        role: record.role,
        agent: record.subject,
        card,
    })
}

#[derive(Deserialize, Serialize)]
struct Reply {
    schema: String,
    exit_code: u8,
    document: Option<Value>,
    stderr: String,
}

fn read_request(socket: &mut UnixStream, timeout: Duration) -> io::Result<Request> {
    let deadline = Instant::now() + timeout;
    let mut line = Vec::new();
    let mut buffer = [0; 4096];
    loop {
        let remaining = deadline.saturating_duration_since(Instant::now());
        if remaining.is_zero() {
            return Err(io::Error::new(io::ErrorKind::TimedOut, "socket request deadline"));
        }
        socket.set_read_timeout(Some(remaining))?;
        let read = match socket.read(&mut buffer) {
            Err(err) if err.kind() == io::ErrorKind::Interrupted => continue,
            Err(err) if matches!(err.kind(), io::ErrorKind::TimedOut | io::ErrorKind::WouldBlock) => {
                return Err(io::Error::new(io::ErrorKind::TimedOut, "socket request deadline"));
            }
            result => result?,
        };
        if read == 0 {
            return Err(io::Error::new(io::ErrorKind::UnexpectedEof, "expected newline"));
        }
        let bytes = &buffer[..read];
        let newline = bytes.iter().position(|byte| *byte == b'\n');
        let chunk = newline.map_or(bytes, |index| &bytes[..=index]);
        if line.len() + chunk.len() > REQUEST_LIMIT {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "socket request exceeds 1 MiB",
            ));
        }
        line.extend_from_slice(chunk);
        if newline.is_some() {
            return Ok(serde_json::from_slice(&line)?);
        }
    }
}

#[cfg(test)]
fn request(state: &State, socket: UnixStream, timeout: Duration) -> io::Result<()> {
    request_with(state, socket, timeout, crate::local::dispatch)
}

#[derive(Default)]
pub(super) struct DispatchContext<'a> {
    pub job_id: Option<String>,
    pub findings: Option<&'a str>,
    pub stderr: String,
}

fn request_with(
    state: &State,
    mut socket: UnixStream,
    timeout: Duration,
    dispatch: impl FnOnce(&State, &Caller, &[OsString], &mut DispatchContext<'_>) -> Result<(String, u8), Error>,
) -> io::Result<()> {
    socket.set_nonblocking(false)?;
    socket.set_write_timeout(Some(REQUEST_TIMEOUT))?;
    let mut usage = crate::local::USAGE.into();
    let mut stderr = String::new();
    let outcome = match read_request(&mut socket, timeout) {
        Ok(request) => {
            usage = crate::local::command_usage(request.argv.first().map(String::as_str));
            let caller = authenticated_caller(state, request.token.as_deref(), request.card);
            let mut context = DispatchContext {
                job_id: target_job(&request.argv).map(str::to_owned),
                findings: request.findings.as_deref(),
                ..DispatchContext::default()
            };
            let outcome = if request.schema != "rounds.serve-request/1" {
                Err(error(64, "invalid socket request schema"))
            } else if let Some(caller) = &caller {
                let args = request.argv.iter().map(OsString::from).collect::<Vec<_>>();
                dispatch(state, caller, &args, &mut context).and_then(|(output, code)| {
                    let document = if output.is_empty() {
                        None
                    } else {
                        Some(serde_json::from_str::<Value>(&output).map_err(|err| error(70, err.to_string()))?)
                    };
                    Ok((document, code))
                })
            } else {
                Err(error(2, "invalid or missing role token"))
            };
            stderr = context.stderr;
            let code = outcome.as_ref().map_or_else(|err| err.code, |(_, code)| *code);
            let audit = match &caller {
                Some(_)
                    if code == 0
                        && (is_cancel(&request.argv)
                            || crate::local::is_host_admission_resume(&request.argv)
                            || matches!(request.argv.as_slice(), [slot, release, ..] if slot == "slot" && release == "quarantine-release")) =>
                {
                    Ok(())
                }
                Some(caller) => {
                    let document = outcome.as_ref().ok().and_then(|(doc, _)| doc.as_ref());
                    let ids = document
                        .and_then(|doc| doc.get("results"))
                        .and_then(Value::as_array)
                        .into_iter()
                        .flatten()
                        .filter_map(document_job)
                        .collect::<Vec<_>>();
                    if ids.is_empty() {
                        let id = context.job_id.as_deref().or_else(|| document.and_then(document_job));
                        state.audit(caller, id, &request.argv, code)
                    } else {
                        ids.into_iter()
                            .try_for_each(|id| state.audit(caller, Some(id), &request.argv, code))
                    }
                }
                None => state.audit_unauthenticated(context.job_id.as_deref(), &request.argv, code),
            };
            audit.map_err(Error::from).and(outcome)
        }
        Err(err) => Err(error(64, err.to_string())),
    };
    let (exit_code, document) = match outcome {
        Ok((document, code)) => (code, document),
        Err(err) => {
            let document = serde_json::to_value(crate::local::error_document(&err, &usage))?;
            stderr.push_str(&crate::local::human_error(&err, &usage));
            (err.code, Some(document))
        }
    };
    stderr.truncate(stderr.floor_char_boundary(STDERR_LIMIT));
    let mut reply = serde_json::to_vec(&Reply {
        schema: "rounds.serve-response/1".into(),
        exit_code,
        document,
        stderr,
    })?;
    reply.push(b'\n');
    socket.write_all(&reply)
}

fn document_job(document: &Value) -> Option<&str> {
    document["job_id"].as_str().or_else(|| document["gate_job"].as_str())
}

fn target_job(argv: &[String]) -> Option<&str> {
    let [cmd, action, id, ..] = argv else {
        return None;
    };
    match (cmd.as_str(), action.as_str()) {
        ("queue", "priority" | "cancel") | ("result", "show" | "diff" | "post" | "verify") | ("recover", "--retry")
            if rounds_core::result::job_id_kind(id).is_some() =>
        {
            Some(id)
        }
        _ => None,
    }
}

pub(super) fn client(root: &Path, args: &[OsString], json: bool) -> Result<(String, u8), Error> {
    let argv = client_args(root, args)?;
    let card = std::env::var_os("ROUNDS_CARD")
        .map(|card| {
            card.to_str()
                .and_then(rounds_core::work::parse_card)
                .ok_or_else(|| error(2, "invalid ROUNDS_CARD"))
        })
        .transpose()?;
    let token = std::env::var("ROUNDS_TOKEN").ok();
    let reply = exchange(
        root,
        Request {
            schema: "rounds.serve-request/1".into(),
            token,
            card,
            argv,
            json,
            findings: None,
        },
    )?;
    let output = match reply.document {
        Some(ref document) if json => command_document(document)?,
        Some(ref document) if document["schema"] != "rounds.error/1" => human_summary(document),
        _ => String::new(),
    };
    if !json
        || reply
            .document
            .as_ref()
            .is_none_or(|doc| doc["schema"] != "rounds.error/1")
    {
        eprint!("{}", reply.stderr);
    }
    Ok((output, reply.exit_code))
}

fn exchange(root: &Path, mut request: Request) -> Result<Reply, Error> {
    let socket = root.join("tmp/state/rounds.sock");
    let (_directory, address) =
        socket_address(&socket).map_err(|_| error(2, "no scheduler (rounds serve is not running)"))?;
    let mut stream =
        UnixStream::connect(address).map_err(|_| error(2, "no scheduler (rounds serve is not running)"))?;
    stream.set_write_timeout(Some(REQUEST_TIMEOUT))?;
    if let [cmd, _, options @ ..] = request.argv.as_slice()
        && cmd == "review"
        && options.len() == 4
        && let Some(path) = options
            .as_chunks::<2>()
            .0
            .iter()
            .find(|pair| pair[0] == "--findings")
            .map(|pair| &pair[1])
    {
        let mut bytes = Vec::new();
        fs::File::open(path)?.take(65537).read_to_end(&mut bytes)?;
        if bytes.len() > 65536 {
            return Err(error(2, "findings exceed 64 KiB"));
        }
        request.findings = Some(String::from_utf8(bytes).map_err(|_| error(2, "findings must be UTF-8"))?);
    }
    let mut frame = serde_json::to_vec(&request).map_err(|err| error(70, err.to_string()))?;
    frame.push(b'\n');
    if frame.len() > REQUEST_LIMIT {
        return Err(error(64, "socket request exceeds 1 MiB"));
    }
    stream.write_all(&frame)?;
    let mut line = Vec::new();
    use std::io::BufRead as _;
    if std::io::BufReader::new(stream).read_until(b'\n', &mut line)? == 0 || !line.ends_with(b"\n") {
        return Err(error(70, "incomplete socket response"));
    }
    let reply: Reply = serde_json::from_slice(&line).map_err(|err| error(70, err.to_string()))?;
    if reply.schema != "rounds.serve-response/1" {
        return Err(error(70, "invalid socket response schema"));
    }
    Ok(reply)
}

fn command_document(document: &Value) -> Result<String, Error> {
    struct Ordered<'a>(&'a Value);
    impl Serialize for Ordered<'_> {
        fn serialize<S: serde::Serializer>(&self, serializer: S) -> Result<S::Ok, S::Error> {
            use serde::ser::SerializeMap as _;
            let Some(fields) = self.0.as_object() else {
                return self.0.serialize(serializer);
            };
            let mut map = serializer.serialize_map(Some(fields.len()))?;
            for (name, value) in fields.iter().filter(|(name, _)| *name != "exit_code") {
                map.serialize_entry(name, value)?;
            }
            if let Some(code) = fields.get("exit_code") {
                map.serialize_entry("exit_code", code)?;
            }
            map.end()
        }
    }
    json_output(&Ordered(document))
}

fn human_summary(document: &Value) -> String {
    if let Some(results) = document["results"].as_array() {
        return results.iter().map(human_summary).collect();
    }
    if document["schema"] == "rounds.pending/1" {
        return format!(
            "{} {}\n",
            document["job_id"].as_str().unwrap_or_default(),
            document["state"].as_str().unwrap_or_default()
        );
    }
    match document["schema"].as_str() {
        Some("rounds.queue/1") => return queue_summary(document),
        Some("rounds.work-list/1") => {
            return document["clones"]
                .as_array()
                .into_iter()
                .flatten()
                .filter_map(|entry| entry["path"].as_str())
                .map(|path| format!("{path}\n"))
                .collect();
        }
        Some("rounds.work-status/1") => {
            let count = |field| document[field].as_array().map_or(0, Vec::len);
            let path = document["path"].as_str().unwrap_or_default();
            let head = document["head"].as_str().unwrap_or_default();
            return format!(
                "{path}: HEAD {head}, {} staged, {} unstaged, {} untracked\n",
                count("staged"),
                count("unstaged"),
                count("untracked")
            );
        }
        Some("rounds.work-drop/1") => return format!("dropped {}\n", document["path"].as_str().unwrap_or_default()),
        Some("rounds.review-list/1") => {
            return document["reviews"]
                .as_array()
                .into_iter()
                .flatten()
                .filter_map(|entry| entry["review_id"].as_str())
                .map(|id| format!("{id}\n"))
                .collect();
        }
        Some("rounds.version/1") => {
            let version = document["crate_version"].as_str().unwrap_or_default();
            let tool = document["tool_id"].as_str().unwrap_or("dev");
            return format!("rounds {version} ({tool})\n");
        }
        Some("rounds.which/1") => return format!("{}\n", document["registry"]),
        Some("rounds.gc/1") => {
            if let Some(bytes) = document["bytes"].as_object() {
                return bytes
                    .iter()
                    .map(|(category, value)| format!("{category}\t{value}\n"))
                    .collect();
            }
        }
        Some("rounds.queue-refs/1") => {
            if let Some(refs) = document["refs"].as_array() {
                return refs
                    .iter()
                    .map(|entry| {
                        let record = &entry["record"];
                        let field = |key| record[key].as_str().unwrap_or("-");
                        let verdict = entry["latest_review"]["verdict"].as_str().unwrap_or("-");
                        let merge = entry["merge_status"].as_str().unwrap_or("-");
                        let native = entry["native"]
                            .as_array()
                            .into_iter()
                            .flatten()
                            .map(|job| job["status"].as_str().unwrap_or("-"))
                            .collect::<Vec<_>>()
                            .join(",");
                        let native = if native.is_empty() { "-" } else { &native };
                        format!(
                            "{} {} gate {} review {verdict} native {native} merge {merge}\n",
                            field("ref"),
                            field("state"),
                            field("gate_job")
                        )
                    })
                    .collect();
            }
        }
        Some("rounds.custody-show/1") => {
            return if let Some(agent) = document["custody"]["agent"].as_str() {
                format!(
                    "Custody taken by {agent} (Edi seq {})\n",
                    document["custody"]["edi_seq"]
                )
            } else {
                "Custody not taken\n".into()
            };
        }
        Some("rounds.status/1") => {
            if let Some(attention) = document["attention"].as_array() {
                if attention.is_empty() {
                    return "No entries need attention\n".into();
                }
                return attention
                    .iter()
                    .map(|entry| {
                        let text = |name| entry[name].as_str().unwrap_or_default();
                        let line = format!("{} {} {}", text("kind"), text("id"), text("reason"));
                        match entry["detail"]["message"].as_str().filter(|_| text("kind") == "slot") {
                            Some(message) => format!("{line}: {message}\n"),
                            None => format!("{line}\n"),
                        }
                    })
                    .collect();
            }
        }
        _ => {}
    }
    #[cfg(target_os = "linux")]
    if let Some(slots) = document["slots"].as_array() {
        return slots.iter().map(crate::run::managed::slot_summary).collect();
    }
    #[cfg(target_os = "linux")]
    if document["domain_state"].is_string() {
        return crate::run::managed::slot_summary(document);
    }
    for field in ["summary", "message", "path", "reference", "review_id", "outcome"] {
        if let Some(text) = document[field].as_str() {
            return format!("{text}\n");
        }
    }
    json_output(document).unwrap_or_default()
}

fn client_args(root: &Path, args: &[OsString]) -> Result<Vec<String>, Error> {
    let mut argv = args
        .iter()
        .map(|arg| {
            arg.to_str()
                .map(str::to_owned)
                .ok_or_else(|| error(64, "arguments must be UTF-8"))
        })
        .collect::<Result<Vec<_>, _>>()?;
    let cwd = std::env::current_dir()?;
    let absolute = |arg: &mut String| -> Result<(), Error> {
        if !Path::new(arg).is_absolute() {
            *arg = cwd
                .join(arg.as_str())
                .into_os_string()
                .into_string()
                .map_err(|_| error(64, "path must be UTF-8"))?;
        }
        Ok(())
    };
    let absolute_tree = |arg: &mut String| -> Result<(), Error> {
        if arg == "." || arg.starts_with("./") {
            absolute(arg)?;
        }
        Ok(())
    };
    match argv.as_mut_slice() {
        [cmd, sub, path, ..] if cmd == "work" && matches!(sub.as_str(), "status" | "drop") => absolute(path)?,
        [cmd, sub] if cmd == "work" && sub == "status" => {
            let mut path = ".".into();
            absolute(&mut path)?;
            argv.push(path);
        }
        [cmd, flag, base, tree, ..] if cmd == "build" && flag == "--compare" => {
            absolute_tree(base)?;
            absolute_tree(tree)?;
        }
        [cmd, tree, ..] if matches!(cmd.as_str(), "build" | "run") => absolute_tree(tree)?,
        _ => {}
    }
    if let [cmd, sub, staging, flag, list, ..] = argv.as_mut_slice()
        && cmd == "toolchain"
        && sub == "import"
        && flag == "--system-list"
    {
        absolute(staging)?;
        absolute(list)?;
    }
    let path_start = match argv.first().map(String::as_str) {
        Some("submit") => Some(1),
        Some("gen") if argv.get(1).is_some_and(|name| name != "list") => Some(2),
        Some("nvos") if argv.get(1..3).is_some_and(|sub| sub == ["catalog", "generate"]) => Some(3),
        _ => None,
    };
    if let Some(start) = path_start {
        if let Some(index) = argv[start..].iter().position(|arg| arg == "--path") {
            if let Some(path) = argv.get_mut(start + index + 1) {
                absolute(path)?;
            }
        } else {
            let mut path = ".".to_owned();
            if argv[0] == "submit" {
                let work = root.join("tmp/work");
                if let Some(clone) = cwd.ancestors().find(|ancestor| ancestor.parent() == Some(&work)) {
                    path = clone.to_string_lossy().into_owned();
                }
            }
            absolute(&mut path)?;
            argv.extend(["--path".into(), path]);
        }
    }
    Ok(argv)
}

pub(super) fn serve(state: &State) -> Result<String, Error> {
    let stop = std::sync::Arc::new(std::sync::atomic::AtomicBool::new(false));
    if io::stdin().is_terminal() {
        let stop = stop.clone();
        std::thread::spawn(move || {
            let _ = io::copy(&mut io::stdin().lock(), &mut io::sink());
            stop.store(true, std::sync::atomic::Ordering::Release);
        });
    }
    serve_until(state, || stop.load(std::sync::atomic::Ordering::Acquire))
}

fn serve_until(state: &State, shutdown: impl Fn() -> bool) -> Result<String, Error> {
    #[cfg(target_os = "linux")]
    let daily = daily::Daily::installed()?;
    #[cfg(target_os = "linux")]
    let backend = super::run::DaemonBackend {
        state,
        build: daily.as_ref().and_then(|daily| daily.build.as_ref()),
        gate_jobs: daily.as_ref().map_or(1, |daily| daily.gate_jobs),
    };
    #[cfg(not(target_os = "linux"))]
    let backend = Offline;
    serve_with_backend(state, &backend, shutdown, || {
        #[cfg(target_os = "linux")]
        if let Some(daily) = &daily {
            daily.tick(state, std::time::SystemTime::now());
        }
    })
}

#[derive(Default)]
struct Drain {
    requested: AtomicBool,
    outcome: Mutex<Option<Result<usize, String>>>,
    finished: Condvar,
}

impl Drain {
    fn stop(&self, caller: &Caller, waiting: &AtomicBool) -> Result<(String, u8), Error> {
        use rounds_core::result::Role;
        if !matches!(caller.role, Role::Coordinator | Role::Owner) {
            return Err(error(2, "serve stop requires coordinator"));
        }
        waiting.store(true, Ordering::Release);
        if self.requested.swap(true, Ordering::AcqRel) {
            waiting.store(false, Ordering::Release);
            return Err(error(2, "scheduler is draining"));
        }
        let outcome = self
            .finished
            .wait_while(self.outcome.lock().unwrap(), |outcome| outcome.is_none())
            .unwrap();
        let drained = outcome.as_ref().unwrap().as_ref().map_err(|reason| error(70, reason))?;
        Ok((
            json_output(&serde_json::json!({
                "schema": "rounds.serve-stop/1", "drained_jobs": drained, "exit_code": 0
            }))?,
            0,
        ))
    }
}

fn serve_with_backend(
    state: &State,
    backend: &impl SlotBackend,
    shutdown: impl Fn() -> bool,
    tick: impl Fn() + Sync,
) -> Result<String, Error> {
    let lock = state.lock("serve", Duration::ZERO).map_err(|err| {
        if err.kind() == io::ErrorKind::TimedOut {
            error(2, "serve lock held")
        } else {
            queue_error(err)
        }
    })?;
    {
        let scheduler = state.scheduler().map_err(queue_error)?;
        for (id, err) in scheduler.recovery_errors {
            eprintln!("internal: recovery of {id}: {err}");
        }
    }
    let path = state.path("state/rounds.sock")?;
    match fs::symlink_metadata(&path) {
        Ok(meta) if meta.file_type().is_socket() => state.remove(&path)?,
        Ok(_) => return Err(error(70, "rounds.sock is not a socket")),
        Err(err) if err.kind() == io::ErrorKind::NotFound => (),
        Err(err) => return Err(err.into()),
    }
    let listener = bind_private(&path)?;
    let drain = Drain::default();
    std::thread::scope(|scope| {
        listener.set_nonblocking(true)?;
        let mut connections: Vec<(std::thread::ScopedJoinHandle<'_, ()>, Arc<AtomicBool>)> = Vec::new();
        let stopping = Arc::new(AtomicBool::new(false));
        let mut retry = None::<std::thread::ScopedJoinHandle<'_, ()>>;
        let mut next_retry_scan = Instant::now();
        let mut next_daily_scan = Instant::now();
        let mut daily = None::<std::thread::ScopedJoinHandle<'_, ()>>;
        let scheduled = queue::schedule(state, backend, &|| false, || {
            if shutdown() || drain.requested.load(Ordering::Acquire) {
                return Ok(false);
            }
            if Instant::now() >= next_daily_scan && daily.as_ref().is_none_or(|worker| worker.is_finished()) {
                next_daily_scan = Instant::now() + Duration::from_secs(10);
                daily = Some(scope.spawn(&tick));
            }
            if Instant::now() >= next_retry_scan && retry.as_ref().is_none_or(|worker| worker.is_finished()) {
                next_retry_scan = Instant::now() + Duration::from_secs(10);
                let stopping = stopping.clone();
                retry = Some(scope.spawn(move || {
                    if let Err(err) = super::result::retry_posts(state, || stopping.load(Ordering::Acquire)) {
                        eprintln!("card post retry: {}", err.reason);
                    }
                }));
            }
            connections.retain(|(worker, _)| !worker.is_finished());
            while connections.len() < CONNECTION_LIMIT {
                match listener.accept() {
                    Ok((socket, _)) => {
                        let waiting = Arc::new(AtomicBool::new(false));
                        let worker_waiting = waiting.clone();
                        let drain = &drain;
                        let worker = scope.spawn(move || {
                            let dispatch =
                                |state: &State,
                                 caller: &Caller,
                                 args: &[OsString],
                                 context: &mut DispatchContext<'_>| {
                                    if args == ["serve", "stop"] {
                                        drain.stop(caller, &worker_waiting)
                                    } else if drain.requested.load(Ordering::Acquire) {
                                        Err(error(2, "scheduler is draining"))
                                    } else {
                                        crate::local::dispatch(state, caller, args, context)
                                    }
                                };
                            if let Err(err) = request_with(state, socket, REQUEST_TIMEOUT, dispatch) {
                                eprintln!("error: socket request: {err}");
                            }
                        });
                        connections.push((worker, waiting));
                    }
                    Err(err) if err.kind() == io::ErrorKind::WouldBlock => break,
                    Err(err) => return Err(err),
                }
            }
            Ok(true)
        });
        stopping.store(true, Ordering::Release);
        drain.requested.store(true, Ordering::Release);
        drop(listener);
        let removed = state.remove(path);
        for (worker, waiting) in connections {
            if !waiting.load(Ordering::Acquire) && worker.join().is_err() {
                eprintln!("internal: socket connection worker panicked");
            }
        }
        if let Some(worker) = retry {
            let _ = worker.join();
        }
        if let Some(worker) = daily {
            let _ = worker.join();
        }
        drop(lock);
        let outcome = scheduled.and_then(|count| removed.map(|()| count));
        *drain.outcome.lock().unwrap() = Some(outcome.as_ref().copied().map_err(ToString::to_string));
        drain.finished.notify_all();
        outcome.map(|_| String::new()).map_err(queue_error)
    })
}

fn socket_address(path: &Path) -> io::Result<(fs::File, PathBuf)> {
    let directory = fs::File::open(path.parent().ok_or_else(|| io::Error::other("no socket parent"))?)?;
    let address = PathBuf::from(format!("/proc/self/fd/{}", directory.as_raw_fd()))
        .join(path.file_name().ok_or_else(|| io::Error::other("no socket name"))?);
    Ok((directory, address))
}

fn bind_private(path: &Path) -> io::Result<UnixListener> {
    // Bind inside a private directory so the socket is never visible with
    // broader permissions. Rename publishes the already-listening inode.
    let directory = path.with_extension(format!("sock.tmp.{}.{:08x}", std::process::id(), 0));
    let temporary = directory.join("rounds.sock");
    // All binders hold the serve lock. A reused PID can inherit this directory
    // after a kill. Remove only the expected socket and the empty directory.
    match fs::symlink_metadata(&directory) {
        Ok(meta) if meta.is_dir() => {
            match fs::symlink_metadata(&temporary) {
                Ok(meta) if meta.file_type().is_socket() => fs::remove_file(&temporary)?,
                Ok(_) => return Err(io::Error::other("unexpected file in socket staging directory")),
                Err(err) if err.kind() == io::ErrorKind::NotFound => (),
                Err(err) => return Err(err),
            }
            fs::remove_dir(&directory)?;
        }
        Ok(_) => return Err(io::Error::other("socket staging path is not a directory")),
        Err(err) if err.kind() == io::ErrorKind::NotFound => (),
        Err(err) => return Err(err),
    }
    fs::DirBuilder::new().mode(0o700).create(&directory)?;
    let result = (|| {
        let (_directory, address) = socket_address(&temporary)?;
        let listener = UnixListener::bind(address)?;
        fs::set_permissions(&temporary, fs::Permissions::from_mode(0o600))?;
        fs::rename(&temporary, path)?;
        Ok(listener)
    })();
    if result.is_err() && temporary.exists() {
        fs::remove_file(temporary)?;
    }
    fs::remove_dir(directory)?;
    result
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicBool, Ordering};

    const FIXTURE_TIMEOUT: Duration = Duration::from_secs(30);

    const WORKER_TOKEN: &str = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    const COORDINATOR_TOKEN: &str = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";

    fn write_token(state: &State, token: &str, role: &str, expires: &str) {
        use std::os::unix::fs::OpenOptionsExt;
        let path = token_path(state, token).unwrap();
        fs::create_dir_all(path.parent().unwrap()).unwrap();
        let file = fs::OpenOptions::new()
            .write(true)
            .create_new(true)
            .mode(0o600)
            .open(path)
            .unwrap();
        serde_json::to_writer(
            file,
            &serde_json::json!({
                "role": role, "subject": "fixture", "issued_utc": "2000-01-01T00:00:00Z", "expires_utc": expires,
            }),
        )
        .unwrap();
    }

    #[test]
    fn serve_refuses_unauthenticated_callers() {
        let (root, state) = review2_state("auth");
        write_token(&state, COORDINATOR_TOKEN, "coordinator", "2001-01-01T00:00:00Z");
        let bad_token = "c".repeat(64);
        for token in [None, Some(bad_token.as_str()), Some(COORDINATOR_TOKEN)] {
            let reply = socket_call(&state, token, &["queue", "list"], false);
            assert_eq!(reply["exit_code"], 2);
            assert!(
                reply["stderr"]
                    .as_str()
                    .unwrap()
                    .contains("invalid or missing role token")
            );
        }
        let path = token_path(&state, WORKER_TOKEN).unwrap();
        fs::set_permissions(path, fs::Permissions::from_mode(0o644)).unwrap();
        assert_eq!(
            socket_call(&state, Some(WORKER_TOKEN), &["queue", "list"], false)["exit_code"],
            2
        );
        let audit = fs::read_to_string(state.path("state/audit.jsonl").unwrap()).unwrap();
        assert_eq!(audit.lines().count(), 4);
        for line in audit.lines() {
            let entry: Value = serde_json::from_str(line).unwrap();
            assert!(entry["role"].is_null());
            assert!(entry["agent"].is_null());
            assert_eq!(entry["exit_code"], 2);
        }
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn serve_authorizes_the_token_role() {
        let (root, state) = review2_state("roles");
        write_token(&state, COORDINATOR_TOKEN, "coordinator", "9999-01-01T00:00:00Z");
        let command = ["queue", "priority", "build-20261204T000000Z-00000000", "3"];
        assert_eq!(
            socket_call(&state, Some(WORKER_TOKEN), &["queue", "list"], false)["exit_code"],
            0
        );
        let refused = socket_call(&state, Some(WORKER_TOKEN), &command, false);
        assert_eq!(refused["exit_code"], 2);
        assert!(
            refused["stderr"]
                .as_str()
                .unwrap()
                .contains("queue priority requires coordinator")
        );
        let authorized = socket_call(&state, Some(COORDINATOR_TOKEN), &command, false);
        assert_eq!(authorized["exit_code"], 2);
        assert!(authorized["stderr"].as_str().unwrap().contains("job is not waiting"));
        let forged = socket_call(&state, Some(WORKER_TOKEN), &command, true);
        assert_eq!(forged, refused);

        let audit = fs::read_to_string(state.path("state/audit.jsonl").unwrap()).unwrap();
        let entry: Value = serde_json::from_str(audit.lines().last().unwrap()).unwrap();
        assert_eq!(entry["role"], "worker");
        assert_eq!(entry["agent"], "fixture");
        assert_eq!(entry["card"], 503);
        assert!(!audit.contains(WORKER_TOKEN));
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn serve_dispatch_uses_token_permissions_for_worker_reviewer_and_coordinator() {
        let (root, state) = review2_state("dispatch-roles");
        let reviewer = "c".repeat(64);
        write_token(&state, &reviewer, "reviewer", "9999-01-01T00:00:00Z");
        write_token(&state, COORDINATOR_TOKEN, "coordinator", "9999-01-01T00:00:00Z");

        assert_eq!(
            socket_call(&state, Some(WORKER_TOKEN), &["work", "list"], true)["exit_code"],
            0
        );
        let job = ["run", "main", "--tests", "fixture", "--slot", "c04"];
        let worker = socket_call(&state, Some(WORKER_TOKEN), &job, true);
        assert!(
            worker["stderr"]
                .as_str()
                .unwrap()
                .contains("require the coordinator role")
        );
        let coordinator = socket_call(&state, Some(COORDINATOR_TOKEN), &job, false);
        assert!(coordinator["stderr"].as_str().unwrap().contains("custody not taken"));

        let review = [
            "review",
            "refs/queue/474/1",
            "--verdict",
            "accepted",
            "--findings",
            "/unreadable",
        ];
        assert_eq!(socket_call(&state, Some(WORKER_TOKEN), &review, true)["exit_code"], 2);
        let allowed = socket_call(&state, Some(&reviewer), &review, false);
        assert_eq!(allowed["document"]["reason"], "missing review findings attachment");
        assert_eq!(
            socket_call(
                &state,
                Some(&reviewer),
                &["result", "show", "run-20261206T150000Z-00000001"],
                false
            )["exit_code"],
            2
        );
        assert_eq!(
            socket_call(&state, Some(&reviewer), &["merge", "--bad"], false)["exit_code"],
            2
        );
        assert_eq!(
            socket_call(&state, Some(COORDINATOR_TOKEN), &["merge", "--bad"], false)["exit_code"],
            64
        );
        assert_eq!(
            socket_call(&state, Some(COORDINATOR_TOKEN), &["host", "--stdin-argv"], false)["exit_code"],
            2
        );
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn serve_correlates_pending_and_finished_jobs_with_token_subject() {
        let (root, state) = review2_state("dispatch-audit");
        let id = "run-20261206T150000Z-00000001";
        for (tail, schema, code) in [
            (&["--no-wait"][..], "rounds.pending/1", 7),
            (&[][..], "rounds.result/1", 1),
        ] {
            let argv = ["run", "main", "--tests", "fixture"]
                .into_iter()
                .chain(tail.iter().copied())
                .collect::<Vec<_>>();
            let frame = serde_json::json!({
                "schema":"rounds.serve-request/1","token":WORKER_TOKEN,"card":474,"json":true,"argv":argv
            });
            let expected = serde_json::json!({"schema":schema,"job_id":id,"exit_code":code});
            let (mut client, server) = UnixStream::pair().unwrap();
            writeln!(client, "{frame}").unwrap();
            request_with(&state, server, FIXTURE_TIMEOUT, |_, caller, args, _| {
                assert_eq!(caller.role, rounds_core::result::Role::Worker);
                assert_eq!(caller.agent, "fixture");
                assert_eq!(caller.card, Some(474));
                assert_eq!(args.iter().map(|arg| arg.to_str().unwrap()).collect::<Vec<_>>(), argv);
                Ok((json_output(&expected)?, code))
            })
            .unwrap();
            let reply: Value = serde_json::from_reader(client).unwrap();
            assert_eq!(reply["document"], expected);
            assert_eq!(reply["exit_code"], code);
        }
        let audit = fs::read_to_string(state.path("state/audit.jsonl").unwrap()).unwrap();
        assert_eq!(audit.lines().count(), 2);
        for (line, code) in audit.lines().zip([7, 1]) {
            let entry: Value = serde_json::from_str(line).unwrap();
            assert_eq!(entry["role"], "worker");
            assert_eq!(entry["agent"], "fixture");
            assert_eq!(entry["card"], 474);
            assert_eq!(entry["job_id"], id);
            assert_eq!(entry["exit_code"], code);
        }
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn serve_token_paths_do_not_disclose_the_bearer() {
        let (root, state) = review2_state("token-path");
        let tokens = state.path("state/tokens").unwrap();
        for entry in fs::read_dir(tokens).unwrap() {
            let path = entry.unwrap().path();
            assert!(!path.to_string_lossy().contains(WORKER_TOKEN));
        }
        assert_eq!(
            socket_call(&state, Some(WORKER_TOKEN), &["queue", "list"], false)["exit_code"],
            0
        );
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn serve_audits_targeted_jobs_and_unsupported_schema() {
        use rounds_core::result::{Document, Pending};

        let (root, state) = review2_state("job-audit");
        write_token(&state, COORDINATOR_TOKEN, "coordinator", "9999-01-01T00:00:00Z");
        let fixture: Document =
            serde_json::from_str(include_str!("../../../tests/fixtures/results/build.json")).unwrap();
        let pending = Pending::from(&fixture);
        let id = pending.job_id.clone();
        state.scheduler().unwrap().submit(pending, None).unwrap();

        let priority = ["queue", "priority", &id, "3"];
        assert_eq!(
            socket_call(&state, Some(COORDINATOR_TOKEN), &priority, false)["exit_code"],
            0
        );
        assert_eq!(
            socket_call(&state, Some(WORKER_TOKEN), &priority, false)["exit_code"],
            2
        );
        assert_eq!(socket_call(&state, None, &priority, false)["exit_code"], 2);
        let reply = socket_frame(
            &state,
            serde_json::json!({
                "schema": "unsupported", "json": true, "argv": priority, "card": 503, "token": COORDINATOR_TOKEN,
            }),
        );
        assert_eq!(reply["exit_code"], 64);
        assert_eq!(
            socket_call(&state, Some(COORDINATOR_TOKEN), &["queue", "cancel", &id], false)["exit_code"],
            0
        );

        let audit = fs::read_to_string(state.path("state/audit.jsonl").unwrap()).unwrap();
        let entries: Vec<Value> = audit.lines().map(|line| serde_json::from_str(line).unwrap()).collect();
        assert_eq!(entries.len(), 5);
        for (entry, code) in entries.iter().zip([0, 2, 2, 64, 0]) {
            assert_eq!(entry["job_id"], id);
            assert_eq!(entry["exit_code"], code);
        }
        assert_eq!(entries[3]["argv"], serde_json::json!(priority));
        assert_eq!(entries[3]["role"], "coordinator");
        assert_eq!(entries[3]["agent"], "fixture");
        assert_eq!(entries[3]["card"], 503);
        assert_eq!(entries[4]["cancelled"], "waiting");
        fs::remove_dir_all(root).unwrap();
    }

    fn socket_call(state: &State, token: Option<&str>, argv: &[&str], forged: bool) -> Value {
        let mut frame = serde_json::json!({
            "schema": "rounds.serve-request/1", "json": true, "argv": argv, "card": 503,
        });
        if let Some(token) = token {
            frame["token"] = serde_json::json!(token);
        }
        if forged {
            frame["caller"] = serde_json::json!({"role": "coordinator", "agent": "spoofed", "card": null});
        }
        socket_frame(state, frame)
    }

    fn socket_frame(state: &State, frame: Value) -> Value {
        let (mut client, server) = UnixStream::pair().unwrap();
        writeln!(client, "{frame}").unwrap();
        request(state, server, FIXTURE_TIMEOUT).unwrap();
        serde_json::from_reader(client).unwrap()
    }

    #[test]
    fn private_single_socket_serves_queue_and_shuts_down() {
        let root = std::env::temp_dir().join(format!("rounds-socket-{}", std::process::id()));
        fs::create_dir_all(root.join("src/.git")).unwrap();
        fs::create_dir(root.join("tmp")).unwrap();
        let state = State::open(&root).unwrap();
        write_token(&state, WORKER_TOKEN, "worker", "9999-01-01T00:00:00Z");
        let path = state.path("state/rounds.sock").unwrap();
        let stop = AtomicBool::new(false);
        std::thread::scope(|scope| {
            let daemon = scope.spawn(|| serve_until(&state, || stop.load(Ordering::Acquire)));
            let checked = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                let deadline = Instant::now() + FIXTURE_TIMEOUT;
                while !path.exists() && !daemon.is_finished() && Instant::now() < deadline {
                    std::thread::sleep(Duration::from_millis(10));
                }
                assert_eq!(fs::metadata(&path).unwrap().permissions().mode() & 0o777, 0o600);
                assert_eq!(serve_until(&state, || true).unwrap_err().code, 2);
                let (_directory, address) = socket_address(&path).unwrap();
                let mut slow = UnixStream::connect(&address).unwrap();
                slow.write_all(b"{").unwrap();
                let mut socket = UnixStream::connect(address).unwrap();
                socket.set_read_timeout(Some(FIXTURE_TIMEOUT)).unwrap();
                socket
                    .write_all(
                        br#"{"schema":"rounds.serve-request/1","json":false,"token":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","argv":["queue","list","--all"]}
"#,
                    )
                    .unwrap();
                let reply: Value = serde_json::from_reader(socket).unwrap();
                assert_eq!(reply["schema"], "rounds.serve-response/1");
                assert_eq!(reply["exit_code"], 0);
                assert_eq!(
                    reply["document"],
                    serde_json::json!({"schema":"rounds.queue/1","waiting":[],"running":[],"finished":[]})
                );
            }));
            stop.store(true, Ordering::Release);
            daemon.join().unwrap().unwrap();
            checked.unwrap();
        });
        assert!(!path.exists());
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn serve_stop_requires_coordinator_and_releases_the_listener_before_reply() {
        let (root, state) = review2_state("dispatch-stop");
        write_token(&state, COORDINATOR_TOKEN, "coordinator", "9999-01-01T00:00:00Z");
        let socket = state.path("state/rounds.sock").unwrap();
        let stop = AtomicBool::new(false);
        std::thread::scope(|scope| {
            let daemon = scope.spawn(|| serve_until(&state, || stop.load(Ordering::Acquire)));
            let checked = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                let deadline = Instant::now() + FIXTURE_TIMEOUT;
                while !socket.exists() && !daemon.is_finished() && Instant::now() < deadline {
                    std::thread::sleep(Duration::from_millis(10));
                }
                let stop_request = |token: &str| {
                    exchange(
                        &root,
                        Request {
                            schema: "rounds.serve-request/1".into(),
                            token: Some(token.into()),
                            card: Some(474),
                            argv: ["serve".into(), "stop".into()].to_vec(),
                            json: true,
                            findings: None,
                        },
                    )
                    .unwrap()
                };
                assert_eq!(stop_request(WORKER_TOKEN).exit_code, 2);
                assert!(socket.exists());
                let stopped = stop_request(COORDINATOR_TOKEN);
                assert_eq!(stopped.exit_code, 0);
                assert_eq!(
                    stopped.document.unwrap(),
                    serde_json::json!({
                        "schema":"rounds.serve-stop/1", "drained_jobs":0, "exit_code":0
                    })
                );
                assert!(!socket.exists());
                assert!(state.lock("serve", Duration::ZERO).is_ok());
            }));
            stop.store(true, Ordering::Release);
            daemon.join().unwrap().unwrap();
            checked.unwrap();
        });
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn framing_counts_newline_and_replies_on_timeout() {
        let root = std::env::temp_dir().join(format!("rounds-framing-{}", std::process::id()));
        fs::create_dir_all(root.join("src/.git")).unwrap();
        fs::create_dir(root.join("tmp")).unwrap();
        let state = State::open(&root).unwrap();
        write_token(&state, WORKER_TOKEN, "worker", "9999-01-01T00:00:00Z");
        let command = br#"{"schema":"rounds.serve-request/1","json":true,"token":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","argv":["bogus"]}"#;
        for (frame, audited) in [
            (None, false),
            (Some((REQUEST_LIMIT, false)), false),
            (Some((REQUEST_LIMIT + 1, true)), false),
            (Some((REQUEST_LIMIT, true)), true),
        ] {
            let (mut client, server) = UnixStream::pair().unwrap();
            let timeout = if frame.is_none() {
                Duration::from_millis(50)
            } else {
                FIXTURE_TIMEOUT
            };
            std::thread::scope(|scope| {
                let worker = scope.spawn(|| request(&state, server, timeout));
                if let Some((length, newline)) = frame {
                    let mut line = command.to_vec();
                    line.resize(length, b' ');
                    if newline {
                        line[length - 1] = b'\n';
                    }
                    client.write_all(&line).unwrap();
                    client.shutdown(std::net::Shutdown::Write).unwrap();
                }
                client.set_read_timeout(Some(FIXTURE_TIMEOUT)).unwrap();
                let mut reply = String::new();
                let read = client.read_to_string(&mut reply);
                drop(client);
                read.unwrap();
                assert_eq!(reply.lines().count(), 1);
                let reply: Value = serde_json::from_str(&reply).unwrap();
                assert_eq!(reply["schema"], "rounds.serve-response/1");
                assert_eq!(reply["exit_code"], 64);
                assert_eq!(reply["document"]["schema"], "rounds.error/1");
                worker.join().unwrap().unwrap();
            });
            assert_eq!(state.path("state/audit.jsonl").unwrap().exists(), audited);
        }
        fs::remove_dir_all(root).unwrap();
    }

    fn review2_state(name: &str) -> (PathBuf, State) {
        let root = std::env::temp_dir().join(format!("rounds-{name}-{}", std::process::id()));
        fs::create_dir_all(root.join("src/.git")).unwrap();
        fs::create_dir_all(root.join("tmp")).unwrap();
        let state = State::open(&root).unwrap();
        write_token(&state, WORKER_TOKEN, "worker", "9999-01-01T00:00:00Z");
        (root, state)
    }

    const REVIEW2_LIST: &[u8] = br#"{"schema":"rounds.serve-request/1","json":true,"token":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","argv":["queue","list"]}
"#;

    /// 4.16: at most 16 connections at a time; the 17th waits in the backlog
    /// until a worker frees up.
    #[test]
    fn review2_connection_cap_is_sixteen() {
        let (root, state) = review2_state("cap");
        let path = state.path("state/rounds.sock").unwrap();
        let stop = AtomicBool::new(false);
        std::thread::scope(|scope| {
            let daemon = scope.spawn(|| serve_until(&state, || stop.load(Ordering::Acquire)));
            let checked = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                let deadline = Instant::now() + FIXTURE_TIMEOUT;
                while !path.exists() && !daemon.is_finished() && Instant::now() < deadline {
                    std::thread::sleep(Duration::from_millis(10));
                }
                let (_directory, address) = socket_address(&path).unwrap();
                let mut stalled = Vec::new();
                for _ in 0..16 {
                    let mut client = UnixStream::connect(&address).unwrap();
                    client.write_all(b"{").unwrap();
                    stalled.push(client);
                }
                // Let the accept loop take all sixteen.
                std::thread::sleep(Duration::from_millis(500));
                let mut extra = UnixStream::connect(&address).unwrap();
                extra.write_all(REVIEW2_LIST).unwrap();
                extra.set_read_timeout(Some(Duration::from_millis(1500))).unwrap();
                let mut byte = [0; 1];
                let early = extra.read(&mut byte);
                assert!(early.is_err(), "17th connection answered while 16 were busy: {early:?}");
                drop(stalled.pop());
                extra.set_read_timeout(Some(FIXTURE_TIMEOUT)).unwrap();
                let mut reply = String::new();
                extra.read_to_string(&mut reply).unwrap();
                let reply: Value = serde_json::from_str(&reply).unwrap();
                assert_eq!(reply["exit_code"], 0);
                drop(stalled);
            }));
            stop.store(true, Ordering::Release);
            daemon.join().unwrap().unwrap();
            checked.unwrap();
        });
        fs::remove_dir_all(root).unwrap();
    }

    /// 4.16: the 10 s request deadline is absolute; a client that trickles
    /// bytes without a newline cannot hold a worker past it.
    #[test]
    fn review2_deadline_is_absolute_under_trickle() {
        let (root, state) = review2_state("trickle");
        let (mut client, server) = UnixStream::pair().unwrap();
        let started = Instant::now();
        std::thread::scope(|scope| {
            let worker = scope.spawn(|| request(&state, server, Duration::from_millis(300)));
            let mut writer = client.try_clone().unwrap();
            scope.spawn(move || {
                let _ = writer.write_all(b"{");
                for _ in 0..40 {
                    std::thread::sleep(Duration::from_millis(50));
                    if writer.write_all(b" ").is_err() {
                        return;
                    }
                }
                let _ = writer.shutdown(std::net::Shutdown::Write);
            });
            client.set_read_timeout(Some(FIXTURE_TIMEOUT)).unwrap();
            let mut reply = String::new();
            client.read_to_string(&mut reply).unwrap();
            let elapsed = started.elapsed();
            let reply: Value = serde_json::from_str(&reply).unwrap();
            assert_eq!(reply["exit_code"], 64);
            assert!(
                elapsed < Duration::from_millis(1200),
                "deadline not absolute: {elapsed:?}"
            );
            let _ = worker.join().unwrap();
        });
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn review2_bind_leftover_staging_dir() {
        let (root, state) = review2_state("bindleft");
        let socket = state.path("state/rounds.sock").unwrap();
        let own = socket.with_extension(format!("sock.tmp.{}.{:08x}", std::process::id(), 0));
        fs::create_dir_all(socket.parent().unwrap()).unwrap();
        for socket_left_behind in [false, true] {
            fs::create_dir(&own).unwrap();
            if socket_left_behind {
                let (_directory, address) = socket_address(&own.join("rounds.sock")).unwrap();
                drop(UnixListener::bind(address).unwrap());
            }
            serve_until(&state, || socket.exists()).unwrap();
            assert!(!own.exists());
            assert!(!socket.exists());
        }
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn socket_usage_matches_cli() {
        let (root, state) = review2_state("usage");
        assert!(crate::COMMAND_HELP.iter().any(|line| line.starts_with("rounds queue ")));
        assert!(crate::COMMAND_HELP.contains(&"rounds serve"));
        for (argv, usage) in [
            (["result", "invalid"], crate::result::USAGE),
            (
                ["queue", "invalid"],
                concat!(
                    "rounds queue [list] [--all] | priority <job> <0-9> | cancel <job>\n",
                    "rounds queue refs [--card <card>] [--all]",
                ),
            ),
        ] {
            let (mut client, server) = UnixStream::pair().unwrap();
            let frame = serde_json::json!({
                "schema": "rounds.serve-request/1",
                "json": true,
                "token": WORKER_TOKEN,
                "argv": argv,
            });
            writeln!(client, "{frame}").unwrap();
            request(&state, server, FIXTURE_TIMEOUT).unwrap();
            let reply: Value = serde_json::from_reader(client).unwrap();
            assert_eq!(reply["exit_code"], 64);
            assert_eq!(reply["document"]["usage"], usage);
            assert_eq!(reply["stderr"], format!("usage: {usage}\n"));
        }
        fs::remove_dir_all(root).unwrap();
    }
}
