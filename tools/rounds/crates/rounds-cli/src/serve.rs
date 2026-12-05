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
                Ok(summary)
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

#[derive(Deserialize)]
struct Request {
    schema: String,
    token: Option<String>,
    card: Option<u32>,
    argv: Vec<String>,
    #[serde(rename = "json")]
    _json: bool,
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

#[derive(Serialize)]
struct Reply {
    schema: &'static str,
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

fn request(state: &State, mut socket: UnixStream, timeout: Duration) -> io::Result<()> {
    socket.set_nonblocking(false)?;
    socket.set_write_timeout(Some(REQUEST_TIMEOUT))?;
    let mut usage = crate::local::USAGE.into();
    let outcome = match read_request(&mut socket, timeout) {
        Ok(request) => {
            usage = crate::local::command_usage(request.argv.first().map(String::as_str));
            let caller = authenticated_caller(state, request.token.as_deref(), request.card);
            let job_id = match request.argv.as_slice() {
                [queue, action, id, ..]
                    if queue == "queue"
                        && matches!(action.as_str(), "priority" | "cancel")
                        && rounds_core::result::job_id_kind(id).is_some() =>
                {
                    Some(id.as_str())
                }
                _ => None,
            };
            let outcome = if request.schema != "rounds.serve-request/1" {
                Err(error(64, "invalid socket request schema"))
            } else if let Some(caller) = &caller {
                match request.argv.as_slice() {
                    [command, rest @ ..] if command == "queue" => {
                        let args = rest.iter().map(OsString::from).collect::<Vec<_>>();
                        queue_command(state, caller, &args, true)
                    }
                    [command] if command == "status" => super::local::socket_status(state, caller),
                    _ => Err(error(64, "unsupported socket command")),
                }
            } else {
                Err(error(2, "invalid or missing role token"))
            };
            let code = outcome.as_ref().map_or_else(|err| err.code, |_| 0);
            let audit = match &caller {
                Some(_) if code == 0 && is_cancel(&request.argv) => Ok(()),
                Some(caller) => state.audit(caller, job_id, &request.argv, code),
                None => state.audit_unauthenticated(job_id, &request.argv, code),
            };
            audit.map_err(Error::from).and(outcome)
        }
        Err(err) => Err(error(64, err.to_string())),
    };
    let (exit_code, document, stderr) = match outcome {
        Ok(output) if output.is_empty() => (0, None, String::new()),
        Ok(output) => (0, Some(serde_json::from_str(&output)?), String::new()),
        Err(err) => {
            let document = serde_json::to_value(crate::local::error_document(&err, &usage))?;
            let mut stderr = crate::local::human_error(&err, &usage);
            stderr.truncate(stderr.floor_char_boundary(STDERR_LIMIT));
            (err.code, Some(document), stderr)
        }
    };
    let mut reply = serde_json::to_vec(&Reply {
        schema: "rounds.serve-response/1",
        exit_code,
        document,
        stderr,
    })?;
    reply.push(b'\n');
    socket.write_all(&reply)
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
        build: daily.as_ref().map(|daily| &daily.build),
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

fn serve_with_backend(
    state: &State,
    backend: &impl SlotBackend,
    shutdown: impl Fn() -> bool,
    tick: impl Fn() + Sync,
) -> Result<String, Error> {
    let _lock = state.lock("serve", Duration::ZERO).map_err(|err| {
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
    let result = std::thread::scope(|scope| {
        listener.set_nonblocking(true)?;
        let mut connections = Vec::new();
        let stopping = std::sync::Arc::new(std::sync::atomic::AtomicBool::new(false));
        let mut retry = None::<std::thread::ScopedJoinHandle<'_, ()>>;
        let mut next_retry_scan = Instant::now();
        let mut next_daily_scan = Instant::now();
        let mut daily = None::<std::thread::ScopedJoinHandle<'_, ()>>;
        let scheduled = queue::schedule(state, backend, &shutdown, || {
            if shutdown() {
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
                    if let Err(err) =
                        super::result::retry_posts(state, || stopping.load(std::sync::atomic::Ordering::Acquire))
                    {
                        eprintln!("card post retry: {}", err.reason);
                    }
                }));
            }
            connections.retain(|worker: &std::thread::ScopedJoinHandle<'_, ()>| !worker.is_finished());
            while connections.len() < CONNECTION_LIMIT {
                match listener.accept() {
                    Ok((socket, _)) => connections.push(scope.spawn(move || {
                        if let Err(err) = request(state, socket, REQUEST_TIMEOUT) {
                            eprintln!("error: socket request: {err}");
                        }
                    })),
                    Err(err) if err.kind() == io::ErrorKind::WouldBlock => break,
                    Err(err) => return Err(err),
                }
            }
            Ok(true)
        });
        stopping.store(true, std::sync::atomic::Ordering::Release);
        scheduled
    });
    drop(listener);
    state.remove(path)?;
    result.map_err(queue_error)?;
    Ok(String::new())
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
