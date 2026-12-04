//! Multicall recorder and its independent cancellation worker.
use crate::exchange::{Cancellation, Exchange, rewrite_pull, rewrite_push, stdin_digest};
use crate::job::{proc_stat, processes, signal_group};
use crate::sys_unix::raise_self;
use std::collections::{BTreeMap, BTreeSet};
use std::ffi::OsString;
use std::fs::{self, File, OpenOptions, TryLockError};
use std::io::{self, BufRead, Read, Write};
use std::os::unix::fs::{MetadataExt, OpenOptionsExt};
use std::os::unix::process::{CommandExt, ExitStatusExt};
use std::path::{Path, absolute};
use std::process::{Command, Stdio};
use std::thread;
use std::time::{Duration, Instant};

const LOG: &str = "ROUNDS_RECORD_LOG";
const REAL_PATH: &str = "ROUNDS_RECORD_REAL_PATH";
const TOKEN: &str = "ROUNDS_RECORD_TOKEN";
const DEPTH: &str = "ROUNDS_RECORD_DEPTH";
const GRACE: Duration = Duration::from_secs(10);
const SCAN_INTERVAL: Duration = Duration::from_millis(100);
const COMMAND_TIMEOUT: Duration = Duration::from_secs(7260);

pub const COMMANDS: &[&str] = &[
    "virsh",
    "qemu-img",
    "mdevctl",
    "systemctl",
    "journalctl",
    "nvidia-smi",
    "swtpm",
    "systemd-run",
    "chown",
    "sha256sum",
    "nice",
    "ionice",
];

pub fn run(name: &str, args: &[OsString]) -> io::Result<u8> {
    run_with_timeout(name, args, COMMAND_TIMEOUT)
}

fn run_with_timeout(name: &str, args: &[OsString], timeout: Duration) -> io::Result<u8> {
    let real_path = required(REAL_PATH)?;
    let log_path = absolute(required(LOG)?)?;
    let executable = std::env::current_exe()?;
    let current = executable.metadata()?;
    let real = std::env::split_paths(&real_path)
        .map(|dir| absolute(dir.join(name)))
        .collect::<io::Result<Vec<_>>>()?
        .into_iter()
        .find(|path| {
            path.metadata().is_ok_and(|meta| {
                meta.is_file() && meta.mode() & 0o111 != 0 && (meta.dev(), meta.ino()) != (current.dev(), current.ino())
            })
        })
        .ok_or_else(|| io::Error::other(format!("no real {name} in {REAL_PATH}")))?;
    let mut log = OpenOptions::new().append(true).open(&log_path)?;
    let argv = std::iter::once(Ok(name.to_owned()))
        .chain(args.iter().map(|arg| {
            arg.to_str()
                .map(str::to_owned)
                .ok_or_else(|| io::Error::other("non-UTF-8 argv"))
        }))
        .collect::<io::Result<Vec<_>>>()?;
    let depth = match std::env::var(DEPTH) {
        Ok(value) => value.parse::<u32>().map_err(io::Error::other)?,
        Err(std::env::VarError::NotPresent) => 0,
        Err(error) => return Err(io::Error::other(error)),
    };
    let child_depth = depth
        .checked_add(1)
        .ok_or_else(|| io::Error::other("recording depth overflow"))?;
    let token = call_token()?;
    let tokens = match std::env::var_os(TOKEN) {
        Some(mut inherited) if !inherited.is_empty() => {
            inherited.push(":");
            inherited.push(&token);
            inherited
        }
        _ => OsString::from(&token),
    };
    let mut reaper_args = vec![
        "--token".into(),
        (&token).into(),
        "--log".into(),
        log_path.as_os_str().into(),
        "--depth".into(),
        depth.to_string().into(),
        "--".into(),
    ];
    reaper_args.extend(argv.iter().map(OsString::from));
    let mut exchange = Exchange {
        argv,
        call: Some(token.clone()),
        depth,
        ..Exchange::default()
    };
    rewrite_push(&mut exchange, |digest, bytes| {
        save_payload(&log_path, &token, digest, bytes)
    })?;
    let mut reaper = match reaper_command(&executable, &reaper_args)
        .env_remove(TOKEN)
        .process_group(0)
        .stdin(Stdio::piped())
        .stdout(Stdio::null())
        .stderr(Stdio::null())
        .spawn()
    {
        Ok(reaper) => reaper,
        Err(_) => {
            eprintln!("rounds recorder: reaper failed");
            return Ok(70);
        }
    };
    let mut control = reaper.stdin.take().expect("piped reaper stdin");
    let start = Instant::now();
    let result = (|| {
        let mut child = Command::new(real)
            .args(args)
            .env(DEPTH, child_depth.to_string())
            .env(TOKEN, tokens)
            .process_group(0)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .spawn()?;
        crate::job::checkpoint("recorder-before-p");
        writeln!(control, "P {}", child.id()).map_err(reaper_lost)?;
        let mut stdin = child.stdin.take().expect("piped command stdin");
        let input = thread::spawn(move || {
            let mut input = Vec::new();
            io::stdin().read_to_end(&mut input)?;
            pipe_result(stdin.write_all(&input))?;
            Ok::<_, io::Error>(stdin_digest(&input))
        });
        let stdout = child.stdout.take().expect("piped command stdout");
        let stdout = thread::spawn(move || forward(stdout, io::stdout().lock()));
        let stderr = child.stderr.take().expect("piped command stderr");
        let stderr = thread::spawn(move || forward(stderr, io::stderr().lock()));
        let status = loop {
            let status = child.try_wait()?;
            if let Some(status) = status
                && input.is_finished()
                && stdout.is_finished()
                && stderr.is_finished()
            {
                break status;
            }
            if start.elapsed() >= timeout {
                // EOF asks R to cancel all token-bearing groups and record the cancellation.
                return Err(io::Error::new(io::ErrorKind::TimedOut, "command timed out"));
            }
            thread::sleep(Duration::from_millis(10));
        };
        exchange.stdin_sha256 = Some(join_worker(input)?);
        exchange.exit = status.code();
        exchange.signal = status.signal();
        exchange.stdout = Some(join_worker(stdout)?);
        exchange.stderr = Some(join_worker(stderr)?);
        exchange.duration_ms = elapsed_ms(start);
        rewrite_pull(&mut exchange, |digest, bytes| {
            save_payload(&log_path, &token, digest, bytes)
        })?;
        append(&mut log, &exchange)?;
        crate::job::checkpoint("recorder-before-d");
        control.write_all(b"D\n").map_err(reaper_lost)?;
        Ok(status)
    })();
    drop(control);
    if !reaper.wait()?.success() {
        // A reaper failure must stop the recording even if W already appended its line.
        cancel(None, || token_groups(&token))?;
        return Err(io::Error::other("reaper lost"));
    }
    let status = result?;
    if let Some(signal) = status.signal() {
        raise_self(signal)?;
        // Rust ignores SIGPIPE in W. The fixture still records the original signal.
        return u8::try_from(128 + signal).map_err(io::Error::other);
    }
    u8::try_from(status.code().expect("exit or signal")).map_err(io::Error::other)
}

fn reaper_command(executable: &Path, args: &[OsString]) -> Command {
    let mut command = Command::new(executable);
    #[cfg(test)]
    if std::env::var_os("ROUNDS_TEST_RECORDER_WRAPPER").is_some() {
        let args = args.iter().map(|arg| arg.to_str().unwrap()).collect::<Vec<_>>();
        command
            .args(["--exact", "record::tests::reaper_child"])
            .env("ROUNDS_TEST_REAPER_ARGS", serde_json::to_string(&args).unwrap());
        return command;
    }
    command.arg("record-reaper").args(args);
    command
}

fn required(key: &str) -> io::Result<OsString> {
    std::env::var_os(key).ok_or_else(|| io::Error::other(format!("{key} is required")))
}

fn call_token() -> io::Result<String> {
    let mut bytes = [0; 8];
    File::open("/dev/urandom")?.read_exact(&mut bytes)?;
    Ok(format!("{:016x}", u64::from_be_bytes(bytes)))
}

fn elapsed_ms(start: Instant) -> u64 {
    u64::try_from(start.elapsed().as_millis()).unwrap_or(u64::MAX)
}

fn append(log: &mut File, exchange: &Exchange) -> io::Result<()> {
    let mut line = serde_json::to_vec(exchange)?;
    line.push(b'\n');
    if log.write(&line)? != line.len() {
        return Err(io::Error::new(io::ErrorKind::WriteZero, "incomplete fixture line"));
    }
    log.sync_data()
}

fn reaper_lost(_: io::Error) -> io::Error {
    io::Error::other("reaper lost")
}

fn pipe_result(result: io::Result<()>) -> io::Result<()> {
    match result {
        Err(error) if error.kind() == io::ErrorKind::BrokenPipe => Ok(()),
        result => result,
    }
}

fn forward(mut source: impl Read, mut target: impl Write) -> io::Result<String> {
    let mut output = Vec::new();
    let mut chunk = [0; 8192];
    loop {
        let count = source.read(&mut chunk)?;
        if count == 0 {
            break;
        }
        output.extend_from_slice(&chunk[..count]);
        if let Err(error) = target.write_all(&chunk[..count]).and_then(|()| target.flush()) {
            pipe_result(Err(error))?;
            break; // Close the read side so the real command observes EPIPE too.
        }
    }
    String::from_utf8(output).map_err(io::Error::other)
}

fn join_worker<T>(worker: thread::JoinHandle<io::Result<T>>) -> io::Result<T> {
    worker
        .join()
        .map_err(|_| io::Error::other("recorder I/O worker panicked"))?
}

fn save_payload(log: &Path, token: &str, digest: &str, bytes: &[u8]) -> io::Result<()> {
    let dir = log
        .parent()
        .ok_or_else(|| io::Error::other("missing fixture directory"))?
        .join("payloads");
    fs::create_dir_all(&dir)?;
    let lock = File::open(&dir)?;
    let deadline = Instant::now() + GRACE;
    loop {
        match lock.try_lock() {
            Ok(()) => break,
            Err(TryLockError::WouldBlock) if Instant::now() < deadline => thread::sleep(SCAN_INTERVAL),
            Err(error) => return Err(io::Error::other(error)),
        }
    }
    // A saver holds this directory lock from creation through rename. Any
    // recorder temporary file visible under the lock is from an aborted save.
    for entry in fs::read_dir(&dir)? {
        let entry = entry?;
        let name = entry.file_name();
        let parts = name.as_encoded_bytes().split(|byte| *byte == b'.').collect::<Vec<_>>();
        let is_hex =
            |part: &[u8], len| part.len() == len && part.iter().all(|byte| matches!(byte, b'0'..=b'9' | b'a'..=b'f'));
        if let [b"", digest, token, b"tmp"] = parts.as_slice()
            && is_hex(digest, 64)
            && is_hex(token, 16)
            && entry.file_type()?.is_file()
        {
            fs::remove_file(entry.path())?;
        }
    }
    let path = dir.join(digest);
    if path.try_exists()? {
        if crate::sha256_file(&path)? == digest {
            return lock.sync_all();
        }
        return Err(io::Error::other("existing payload digest mismatch"));
    }
    let temp = dir.join(format!(".{digest}.{token}.tmp"));
    let mut file = OpenOptions::new()
        .write(true)
        .create_new(true)
        .mode(0o600)
        .open(&temp)?;
    file.write_all(bytes)?;
    file.sync_all()?;
    crate::job::checkpoint("recorder-before-payload-rename");
    fs::rename(&temp, path)?;
    lock.sync_all()
}

pub fn reaper_entry(args: &[OsString]) -> u8 {
    if required(LOG).is_err() || required(REAL_PATH).is_err() {
        return 64;
    }
    let [
        token_flag,
        token,
        log_flag,
        log,
        depth_flag,
        depth,
        separator,
        argv @ ..,
    ] = args
    else {
        return 64;
    };
    let Some(token) = token.to_str().filter(|token| {
        token.len() == 16
            && token
                .bytes()
                .all(|byte| byte.is_ascii_digit() || (b'a'..=b'f').contains(&byte))
    }) else {
        return 64;
    };
    let Some(depth) = depth.to_str().and_then(|depth| depth.parse().ok()) else {
        return 64;
    };
    let Some(argv) = argv
        .iter()
        .map(|arg| arg.to_str().map(str::to_owned))
        .collect::<Option<Vec<_>>>()
    else {
        return 64;
    };
    let path = Path::new(log);
    if token_flag != "--token"
        || log_flag != "--log"
        || depth_flag != "--depth"
        || separator != "--"
        || !argv.first().is_some_and(|name| COMMANDS.contains(&name.as_str()))
        || absolute(required(LOG).expect("checked above")).as_deref().ok() != Some(path)
    {
        return 64;
    }
    match reap(io::stdin().lock(), token, path, depth, argv, || token_groups(token)) {
        Ok(()) => 0,
        Err(_) => 70,
    }
}

fn reap(
    input: impl BufRead,
    token: &str,
    log: &Path,
    depth: u32,
    argv: Vec<String>,
    scan: impl FnMut() -> io::Result<BTreeMap<i32, Vec<i32>>>,
) -> io::Result<()> {
    let start = Instant::now();
    let mut pgid = None;
    for line in input.lines() {
        let line = line?;
        if line == "D" {
            return Ok(());
        }
        if let Some(group) = line.strip_prefix("P ") {
            pgid = group.parse::<i32>().ok().filter(|group| *group > 1);
        }
    }
    let mut cancelled = cancel(pgid, scan)?;
    cancelled.units = units(&argv);
    for line in io::BufReader::new(File::open(log)?).lines() {
        let line = line?;
        // A concurrent short write is a session failure, but it does not prove W completed.
        if serde_json::from_str::<serde_json::Value>(&line).is_ok_and(|value| value["call"].as_str() == Some(token)) {
            return Ok(());
        }
    }
    let mut exchange = Exchange {
        argv,
        depth,
        call: Some(token.into()),
        cancelled: Some(cancelled),
        duration_ms: elapsed_ms(start),
        ..Exchange::default()
    };
    rewrite_push(&mut exchange, |digest, bytes| save_payload(log, token, digest, bytes))?;
    append(&mut OpenOptions::new().append(true).open(log)?, &exchange)
}

fn units(argv: &[String]) -> Vec<String> {
    if argv.first().map(String::as_str) != Some("systemd-run") {
        return Vec::new();
    }
    let mut args = argv.iter().skip(1);
    while let Some(arg) = args.next() {
        match arg.as_str() {
            "--" | "-" => break,
            "--unit" | "-u" => {
                if let Some(unit) = args.next() {
                    return vec![unit.clone()];
                }
                break;
            }
            // These options can take a separate argument in the recorded old route.
            "-p" | "--property" | "-E" | "--setenv" | "--uid" | "--gid" | "--slice" => {
                args.next();
            }
            _ if !arg.starts_with('-') => break,
            _ => {
                if let Some(unit) = arg.strip_prefix("--unit=") {
                    return vec![unit.into()];
                }
            }
        }
    }
    vec!["<unnamed>".into()]
}

fn token_groups(token: &str) -> io::Result<BTreeMap<i32, Vec<i32>>> {
    let mut groups = BTreeMap::<i32, Vec<i32>>::new();
    for stat in processes()? {
        if stat.zombie || stat.pgid <= 1 {
            continue;
        }
        let env = match fs::read(format!("/proc/{}/environ", stat.pid)) {
            Ok(env) => env,
            Err(error)
                if matches!(error.kind(), io::ErrorKind::NotFound | io::ErrorKind::PermissionDenied)
                    || error.raw_os_error() == Some(libc::ESRCH) =>
            {
                continue;
            }
            Err(error) => return Err(error),
        };
        if env.split(|byte| *byte == 0).any(|entry| {
            entry.strip_prefix(b"ROUNDS_RECORD_TOKEN=").is_some_and(|tokens| {
                tokens
                    .split(|byte| *byte == b':')
                    .any(|value| value == token.as_bytes())
            })
        }) && proc_stat(stat.pid)?
            .is_some_and(|current| !current.zombie && current.starttime == stat.starttime && current.pgid == stat.pgid)
        {
            groups.entry(stat.pgid).or_default().push(stat.pid);
        }
    }
    Ok(groups)
}

fn cancel(
    pgid: Option<i32>,
    mut scan: impl FnMut() -> io::Result<BTreeMap<i32, Vec<i32>>>,
) -> io::Result<Cancellation> {
    let mut cancelled = Cancellation {
        cause: "wrapper-ended".into(),
        pgid,
        term_sent: false,
        kill_sent: false,
        survivors: Vec::new(),
        units: Vec::new(),
    };
    let mut termed = BTreeSet::new();
    let mut last_known = BTreeMap::new();
    let deadline = Instant::now() + GRACE;
    while Instant::now() < deadline {
        if let Ok(groups) = scan() {
            for group in groups.keys().copied() {
                if termed.insert(group) {
                    cancelled.term_sent |= signal_group(group, libc::SIGTERM)?;
                }
            }
            last_known = groups;
        }
        thread::sleep(SCAN_INTERVAL);
    }
    let deadline = Instant::now() + GRACE;
    loop {
        if let Ok(groups) = scan() {
            last_known = groups;
            if last_known.is_empty() || Instant::now() >= deadline {
                break;
            }
            for group in last_known.keys().copied() {
                cancelled.kill_sent |= signal_group(group, libc::SIGKILL)?;
            }
        } else if Instant::now() >= deadline {
            // Preserve the last observation for the cancellation line. A failed
            // scan cannot authorize a signal to any of those groups.
            break;
        }
        thread::sleep(SCAN_INTERVAL);
    }
    cancelled.survivors = last_known.into_values().flatten().collect();
    cancelled.survivors.sort_unstable();
    Ok(cancelled)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::unix::fs::symlink;
    use std::path::PathBuf;
    use std::process::Child;
    use std::sync::atomic::{AtomicUsize, Ordering};

    #[test]
    fn reaper_child() {
        let Ok(args) = std::env::var("ROUNDS_TEST_REAPER_ARGS") else {
            return;
        };
        let args: Vec<String> = serde_json::from_str(&args).unwrap();
        let args = args.into_iter().map(OsString::from).collect::<Vec<_>>();
        assert_eq!(reaper_entry(&args), 0);
    }

    #[test]
    fn wrapper_child() {
        let Ok(mode) = std::env::var("ROUNDS_TEST_RECORDER_WRAPPER") else {
            return;
        };
        if mode == "recorder-before-payload-rename" {
            let log = PathBuf::from(required(LOG).unwrap());
            save_payload(&log, "0123456789abcdef", &stdin_digest(b"abc"), b"abc").unwrap();
            panic!("payload save passed checkpoint");
        }
        let (name, args, timeout) = match mode.as_str() {
            "recorder-before-p" | "ionice" => {
                let (name, next) = if mode == "recorder-before-p" {
                    ("nice", "ionice")
                } else {
                    ("ionice", "qemu-img")
                };
                let args = vec![
                    "-u".into(),
                    "ROUNDS_TEST_CHECKPOINT".into(),
                    format!("ROUNDS_TEST_RECORDER_WRAPPER={next}").into(),
                    std::env::current_exe().unwrap().into_os_string(),
                    "--exact".into(),
                    "record::tests::wrapper_child".into(),
                ];
                (name, args, COMMAND_TIMEOUT)
            }
            "qemu-img" => (
                "qemu-img",
                vec![
                    "-c".into(),
                    "printf ready > \"$ROUNDS_TEST_READY\"; exec /bin/sleep 15".into(),
                ],
                COMMAND_TIMEOUT,
            ),
            "recorder-before-d" => ("qemu-img", vec!["-c".into(), "exit 0".into()], COMMAND_TIMEOUT),
            "timeout" => (
                "qemu-img",
                vec!["-c".into(), "exec /bin/sleep 15".into()],
                Duration::from_millis(100),
            ),
            _ => panic!("unexpected mode {mode}"),
        };
        let result = run_with_timeout(name, &args, timeout);
        match mode.as_str() {
            "timeout" => assert_eq!(result.unwrap_err().kind(), io::ErrorKind::TimedOut),
            "ionice" | "qemu-img" => assert_eq!(result.unwrap(), 0),
            _ => panic!("wrapper passed checkpoint: {result:?}"),
        }
    }

    struct Fixture {
        root: PathBuf,
        log: PathBuf,
        marker: PathBuf,
        wrapper: Child,
    }

    impl Fixture {
        fn start(mode: &str) -> Self {
            static NEXT: AtomicUsize = AtomicUsize::new(0);
            let root = std::env::temp_dir().join(format!(
                "pt18-record-checkpoint-{}-{}",
                std::process::id(),
                NEXT.fetch_add(1, Ordering::Relaxed)
            ));
            fs::create_dir(&root).unwrap();
            symlink("/bin/sh", root.join("qemu-img")).unwrap();
            symlink("/usr/bin/env", root.join("nice")).unwrap();
            symlink("/usr/bin/env", root.join("ionice")).unwrap();
            let log = root.join("fixture.jsonl");
            let marker = root.join("checkpoint");
            fs::write(&log, "{}\n").unwrap();
            let wrapper = Command::new(std::env::current_exe().unwrap())
                .args(["--exact", "record::tests::wrapper_child", "--nocapture"])
                .env("ROUNDS_TEST_RECORDER_WRAPPER", mode)
                .env("ROUNDS_TEST_CHECKPOINT", mode)
                .env("ROUNDS_TEST_MARKER", &marker)
                .env("ROUNDS_TEST_READY", root.join("ready"))
                .env(LOG, &log)
                .env(REAL_PATH, &root)
                .env_remove(TOKEN)
                .env_remove(DEPTH)
                .stdin(Stdio::null())
                .stdout(Stdio::null())
                .process_group(0)
                .spawn()
                .unwrap();
            Self {
                root,
                log,
                marker,
                wrapper,
            }
        }

        fn kill_at_checkpoint(&mut self, stage: &str) {
            wait_for(|| (fs::read_to_string(&self.marker).ok().as_deref() == Some(stage)).then_some(()));
            self.wrapper.kill().unwrap();
            assert_eq!(self.wrapper.wait().unwrap().signal(), Some(libc::SIGKILL));
        }

        fn lines(&self) -> Vec<Exchange> {
            fs::read_to_string(&self.log)
                .unwrap()
                .lines()
                .skip(1)
                .filter_map(|line| serde_json::from_str(line).ok())
                .collect()
        }
    }

    impl Drop for Fixture {
        fn drop(&mut self) {
            let _ = self.wrapper.kill();
            let _ = self.wrapper.wait();
            fs::remove_dir_all(&self.root).unwrap();
        }
    }

    fn wait_for<T>(mut predicate: impl FnMut() -> Option<T>) -> T {
        let deadline = Instant::now() + 2 * GRACE + Duration::from_secs(3);
        loop {
            if let Some(result) = predicate() {
                return result;
            }
            assert!(Instant::now() < deadline, "recorder checkpoint timed out");
            thread::sleep(Duration::from_millis(10));
        }
    }

    #[test]
    fn wrapper_killed_after_spawn_before_p_is_reaped() {
        let mut fixture = Fixture::start("recorder-before-p");
        wait_for(|| (fs::read_to_string(fixture.root.join("ready")).ok().as_deref() == Some("ready")).then_some(()));
        fixture.kill_at_checkpoint("recorder-before-p");
        let mut lines = wait_for(|| {
            let lines = fixture.lines();
            (lines.len() >= 3).then_some(lines)
        });
        lines.sort_by_key(|line| line.depth);
        assert_eq!(lines.iter().map(|line| line.depth).collect::<Vec<_>>(), [0, 1, 2]);
        for line in lines {
            let cancelled = line.cancelled.unwrap();
            if line.depth == 0 {
                assert_eq!(cancelled.pgid, None);
                assert!(cancelled.term_sent);
            }
            assert!(cancelled.survivors.is_empty());
            assert!(token_groups(line.call.as_deref().unwrap()).unwrap().is_empty());
        }
    }

    #[test]
    fn reaper_scans_through_empty_results_and_retries_scan_errors() {
        let start = Instant::now();
        let mut term_scans = 0;
        let mut kill_scans = 0;
        let cancelled = cancel(Some(2), || {
            let scans = if start.elapsed() < GRACE {
                &mut term_scans
            } else {
                &mut kill_scans
            };
            *scans += 1;
            if *scans == 1 {
                return Err(io::Error::other("transient proc scan failure"));
            }
            Ok(BTreeMap::new())
        })
        .unwrap();
        assert!(term_scans > 2);
        assert!(kill_scans >= 2);
        assert!(!cancelled.term_sent && !cancelled.kill_sent);
        assert!(cancelled.survivors.is_empty());
    }

    #[test]
    fn next_payload_save_removes_temporary_file_left_by_killed_recorder() {
        let stage = "recorder-before-payload-rename";
        let mut fixture = Fixture::start(stage);
        fixture.kill_at_checkpoint(stage);
        let dir = fixture.root.join("payloads");
        let digest = stdin_digest(b"abc");
        let abandoned = dir.join(format!(".{digest}.0123456789abcdef.tmp"));
        assert_eq!(fs::read(&abandoned).unwrap(), b"abc");
        assert!(!dir.join(&digest).exists());
        let published = dir.join(stdin_digest(b"existing"));
        fs::write(&published, b"existing").unwrap();
        let unrelated = dir.join(".unrelated.tmp");
        fs::write(&unrelated, b"keep").unwrap();

        save_payload(&fixture.log, "fedcba9876543210", &digest, b"abc").unwrap();

        assert!(!abandoned.exists(), "stale payload temp survived the next save");
        assert_eq!(fs::read(dir.join(digest)).unwrap(), b"abc");
        assert_eq!(fs::read(published).unwrap(), b"existing");
        assert_eq!(fs::read(unrelated).unwrap(), b"keep");
    }

    #[test]
    fn reaper_terms_a_carrier_first_seen_after_two_seconds() {
        // v7.3 r8, 9.8 step 4 test 1: a carrier whose environ reads empty at first is signalled once it shows.
        let spawn = || Command::new("/bin/sleep").arg("30").process_group(0).spawn().unwrap();
        let (mut early, mut late) = (spawn(), spawn());
        let group = |child: &Child| i32::try_from(child.id()).unwrap();
        let (early_group, late_group) = (group(&early), group(&late));
        let live = |pgid: i32| proc_stat(pgid).unwrap().is_some_and(|stat| !stat.zombie);
        let start = Instant::now();
        let cancelled = cancel(None, || {
            let mut groups = BTreeMap::new();
            if live(early_group) {
                groups.insert(early_group, vec![early_group]);
            }
            if start.elapsed() >= Duration::from_secs(2) && live(late_group) {
                groups.insert(late_group, vec![late_group]);
            }
            Ok(groups)
        })
        .unwrap();
        assert!(start.elapsed() >= GRACE);
        assert_eq!(early.wait().unwrap().signal(), Some(libc::SIGTERM));
        assert_eq!(late.wait().unwrap().signal(), Some(libc::SIGTERM));
        assert!(cancelled.term_sent && !cancelled.kill_sent && cancelled.survivors.is_empty());
    }

    fn cancellation_line_after_persistent_scan_failure(carrier: bool) {
        let token = if carrier {
            "0000000000000001"
        } else {
            "0000000000000000"
        };
        let log = std::env::temp_dir().join(format!("pt18-scan-failure-{}-{token}.jsonl", std::process::id()));
        fs::write(&log, "{}\n").unwrap();
        let mut child = carrier.then(|| Command::new("/bin/sleep").arg("30").process_group(0).spawn().unwrap());
        let pid = child.as_ref().map(|child| i32::try_from(child.id()).unwrap());
        let mut last_known = BTreeMap::new();
        if let Some(pid) = pid {
            last_known.insert(pid, vec![pid]);
        }
        let start = Instant::now();
        let result = reap(&b""[..], token, &log, 0, vec!["qemu-img".into()], || {
            if !last_known.is_empty() {
                return Ok(std::mem::take(&mut last_known));
            }
            Err(io::Error::other("scan failed"))
        });
        let lines = fs::read_to_string(&log).unwrap();
        fs::remove_file(&log).unwrap();
        if let Some(child) = &mut child {
            let status = child.try_wait().unwrap().unwrap_or_else(|| {
                child.kill().unwrap();
                child.wait().unwrap()
            });
            assert_eq!(status.signal(), Some(libc::SIGTERM));
        }
        result.unwrap();
        assert!(start.elapsed() >= 2 * GRACE);
        let mut lines = lines.lines().skip(1);
        let line: Exchange = serde_json::from_str(lines.next().unwrap()).unwrap();
        assert!(lines.next().is_none());
        assert_eq!(line.call.as_deref(), Some(token));
        let cancelled = line.cancelled.unwrap();
        assert_eq!(cancelled.cause, "wrapper-ended");
        assert_eq!(cancelled.survivors, pid.into_iter().collect::<Vec<_>>());
        assert_eq!(cancelled.term_sent, carrier);
        assert!(!cancelled.kill_sent);
    }

    #[test]
    fn persistent_scan_failure_records_last_known_carrier() {
        cancellation_line_after_persistent_scan_failure(true);
    }

    #[test]
    fn persistent_scan_failure_records_cancellation_without_known_carriers() {
        cancellation_line_after_persistent_scan_failure(false);
    }

    #[test]
    fn units_ignores_started_command_options() {
        let argv = ["systemd-run", "--quiet", "program", "--unit", "foreign"].map(str::to_owned);
        assert_eq!(units(&argv), ["<unnamed>"]);
        let argv = ["systemd-run", "-p", "Slice=fixture.slice", "--unit=fixture", "program"].map(str::to_owned);
        assert_eq!(units(&argv), ["fixture"]);
    }

    #[test]
    fn wrapper_killed_after_append_before_d_does_not_duplicate() {
        let mut fixture = Fixture::start("recorder-before-d");
        // Find R before killing W so the duplicate check observes R's completed run.
        wait_for(|| (fs::read_to_string(&fixture.marker).ok().as_deref() == Some("recorder-before-d")).then_some(()));
        let lines = fixture.lines();
        assert_eq!(lines.len(), 1);
        let token = lines[0].call.as_deref().unwrap();
        let reaper = wait_for(|| {
            processes().unwrap().into_iter().find(|stat| {
                !stat.zombie
                    && fs::read(format!("/proc/{}/environ", stat.pid)).is_ok_and(|env| {
                        env.split(|byte| *byte == 0).any(|entry| {
                            entry.starts_with(b"ROUNDS_TEST_REAPER_ARGS=")
                                && entry.windows(token.len()).any(|window| window == token.as_bytes())
                        })
                    })
            })
        });
        fixture.kill_at_checkpoint("recorder-before-d");
        wait_for(|| {
            proc_stat(reaper.pid)
                .unwrap()
                .is_none_or(|current| current.zombie || current.starttime != reaper.starttime)
                .then_some(())
        });
        let lines = fixture.lines();
        assert_eq!(lines.len(), 1);
        assert_eq!(lines[0].exit, Some(0));
    }

    #[test]
    fn recorder_deadline_writes_cancellation() {
        let mut fixture = Fixture::start("timeout");
        assert!(fixture.wrapper.wait().unwrap().success());
        let lines = fixture.lines();
        assert_eq!(lines.len(), 1);
        let cancelled = lines[0].cancelled.as_ref().unwrap();
        assert!(cancelled.pgid.is_some());
        assert!(cancelled.survivors.is_empty());
        assert!(token_groups(lines[0].call.as_deref().unwrap()).unwrap().is_empty());
    }
}
