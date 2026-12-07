use super::*;
use std::os::unix::ffi::OsStrExt;

#[cfg(not(test))]
const SCAN_WAIT: Duration = LOCK_WAIT;
#[cfg(test)]
const SCAN_WAIT: Duration = Duration::from_secs(2);

pub(super) const RETRY_STEP: &str = "wine-stop-retry";
const STOP_STEP: &str = "wineserver -k";

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct WineProcess {
    pub pid: i32,
    pub comm: String,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct WineStopDetail {
    pub reason: String,
    pub cause: String,
    pub digest: String,
    pub processes: Vec<WineProcess>,
    pub message: String,
    #[serde(default)]
    pub retries: u64,
}

impl WineStopDetail {
    pub(super) fn error(&self) -> io::Error {
        io::Error::other(format!("{}: {}", self.cause, self.message))
    }
}

#[derive(Debug, Default, Serialize)]
pub struct WineStop {
    pub ran_wineserver: bool,
    pub exit_code: Option<i32>,
    pub cause: Option<&'static str>,
    pub processes: Vec<WineProcess>,
    #[serde(skip)]
    message: String,
}

impl WineStop {
    pub(super) fn detail(&self, digest: &str, retries: u64) -> Option<WineStopDetail> {
        Some(WineStopDetail {
            reason: "wine-stop".into(),
            cause: self.cause?.into(),
            digest: digest.into(),
            processes: self.processes.clone(),
            message: self.message.clone(),
            retries,
        })
    }

    fn fail(&mut self, cause: &'static str, message: impl ToString) {
        self.cause = Some(cause);
        self.message = message.to_string();
    }
}

fn exited(error: &io::Error) -> bool {
    vanished(error) || error.raw_os_error() == Some(libc::ESRCH)
}

fn uid(status: &str) -> io::Result<u32> {
    status
        .lines()
        .find_map(|line| line.strip_prefix("Uid:"))
        .and_then(|line| line.split_whitespace().next())
        .and_then(|uid| uid.parse().ok())
        .ok_or_else(|| invalid("missing real UID in /proc status"))
}

pub(super) fn scan(prefix: &Path) -> io::Result<Vec<WineProcess>> {
    let own_uid = uid(&fs::read_to_string("/proc/self/status")?)?;
    let own_pid = std::process::id() as i32;
    let mut key = b"WINEPREFIX=".to_vec();
    key.extend_from_slice(prefix.as_os_str().as_bytes());
    let pids = fs::read_dir("/proc")?
        .filter_map(|entry| match entry {
            Ok(entry) => entry
                .file_name()
                .to_string_lossy()
                .parse::<i32>()
                .ok()
                .filter(|pid| *pid != own_pid)
                .map(Ok),
            Err(error) => Some(Err(error)),
        })
        .collect::<io::Result<Vec<_>>>()?;
    scan_environments(pids, &key, |pid| {
        let Some(stat) = proc_stat(pid)? else {
            return Ok(None);
        };
        const PF_KTHREAD: u64 = 0x0020_0000;
        if stat.zombie || stat.flags & PF_KTHREAD != 0 {
            return Ok(None);
        }
        let path = PathBuf::from(format!("/proc/{pid}"));
        let environ = match fs::read(path.join("environ")) {
            Ok(environ) => environ,
            Err(error) if exited(&error) => return Ok(None),
            Err(error) if error.raw_os_error() == Some(libc::EACCES) => {
                match fs::read_to_string(path.join("status")) {
                    Ok(status) if uid(&status)? != own_uid => return Ok(None),
                    Ok(_) => {}
                    Err(error) if exited(&error) => return Ok(None),
                    Err(error) => return Err(error),
                }
                return Err(io::Error::other(format!("{}: {error}", path.join("environ").display())));
            }
            Err(error) => return Err(io::Error::other(format!("{}: {error}", path.join("environ").display()))),
        };
        Ok(Some((stat.comm, environ)))
    })
}

fn scan_environments(
    mut pending: Vec<i32>,
    key: &[u8],
    mut read: impl FnMut(i32) -> io::Result<Option<(String, Vec<u8>)>>,
) -> io::Result<Vec<WineProcess>> {
    let mut found = Vec::new();
    let deadline = Instant::now() + Duration::from_secs(1);
    loop {
        let mut unknown = Vec::new();
        for pid in pending {
            if let Some((comm, environ)) = read(pid)? {
                if environ.is_empty() {
                    unknown.push(pid);
                } else if environ.split(|byte| *byte == 0).any(|entry| entry == key) {
                    found.push(WineProcess { pid, comm });
                }
            }
        }
        let remaining = deadline.saturating_duration_since(Instant::now());
        if unknown.is_empty() || remaining.is_zero() {
            break;
        }
        std::thread::sleep(Duration::from_millis(100).min(remaining));
        pending = unknown;
    }
    found.sort_unstable_by_key(|process| process.pid);
    Ok(found)
}

#[test]
fn empty_environments_are_retried_together() {
    let start = Instant::now();
    let key = b"WINEPREFIX=/private/test";
    let found = scan_environments(vec![1, 2, 3], key, |pid| {
        let env = if pid == 1 && start.elapsed() >= Duration::from_millis(300) {
            key.to_vec()
        } else {
            Vec::new()
        };
        Ok(Some(("fixture".into(), env)))
    })
    .unwrap();
    assert_eq!(found.iter().map(|process| process.pid).collect::<Vec<_>>(), [1]);
    assert!(start.elapsed() < Duration::from_secs(2));
}

fn poll(prefix: &Path, report: &mut WineStop) -> bool {
    let start = Instant::now();
    loop {
        match scan(prefix) {
            Ok(processes) => report.processes = processes,
            Err(error) => {
                report.fail("scan-error", error);
                return false;
            }
        }
        if report.processes.is_empty() || start.elapsed() >= SCAN_WAIT {
            return report.processes.is_empty();
        }
        std::thread::sleep(POLL.min(SCAN_WAIT.saturating_sub(start.elapsed())));
    }
}

/// Match the build view, where Wine 11 cannot see the host's runtime directory
/// and uses the job's TMPDIR for its server socket.
pub(super) fn private_server(program: &Path, scratch: &Path) -> Command {
    let mut command = Command::new("/usr/bin/bwrap");
    command
        .args(["--die-with-parent", "--ro-bind", "/", "/", "--bind"])
        .arg(scratch)
        .arg(scratch)
        .args(["--tmpfs", "/run/user", "--"])
        .arg(program);
    command
}

/// Stop Wine for an existing job scratch directory. The caller owns the job
/// lock and may remove scratch only after this report has no failure cause.
pub(super) fn stop_wine(
    state: &State,
    paths: &JobPaths,
    digest: &str,
    job_id: &str,
    journal: &Path,
) -> io::Result<WineStop> {
    attempt(state, paths, digest, job_id, journal, STOP_STEP)
}

pub(super) fn attempt(
    state: &State,
    paths: &JobPaths,
    digest: &str,
    job_id: &str,
    journal: &Path,
    name: &str,
) -> io::Result<WineStop> {
    let mut report = WineStop::default();
    let scratch = &paths.scratch;
    let prefix = state.path(scratch.join("wine"))?;
    if !prefix.try_exists()? {
        return Ok(report);
    }
    report.processes = match scan(&prefix) {
        Ok(processes) => processes,
        Err(error) => {
            report.fail("scan-error", error);
            return Ok(report);
        }
    };
    if report.processes.is_empty() {
        return Ok(report);
    }
    let program = (|| {
        if digest.len() != 64 || !digest.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b)) {
            return Err(invalid("invalid Wine toolchain digest"));
        }
        let toolchains = state.path("toolchain")?;
        state.path(toolchains.join(digest))?;
        crate::toolchain::Verified::open_inventory(&toolchains, digest)?.program("wineserver")
    })();
    let server = match program {
        Ok(server) => server,
        Err(error) => {
            if !poll(&prefix, &mut report) && report.cause.is_none() {
                report.fail("toolchain-unverified", error);
            }
            return Ok(report);
        }
    };
    let journal = state.path(journal)?;
    let index = read_lines::<Step>(&journal)?
        .iter()
        .filter(|s| s.op == StepOp::Spawning)
        .count();
    let marker = format!("{job_id}:{name}:{index}");
    let mut entry = Step {
        step: name.into(),
        ts: utc_now(),
        op: StepOp::Spawning,
        marker: Some(marker.clone()),
        process: None,
        exit_code: None,
    };
    append(&journal, &entry)?;
    let child = private_server(&server, scratch)
        .arg("-k")
        .env_clear()
        .env("ROUNDS_STEP", &marker)
        .env("WINEPREFIX", &prefix)
        .env("HOME", scratch.join("home"))
        .env("TMPDIR", scratch.join("tmp"))
        .current_dir(scratch)
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::null())
        .process_group(0)
        .spawn();
    match child {
        Err(error) => {
            if !poll(&prefix, &mut report) && report.cause.is_none() {
                report.fail("toolchain-unverified", error);
            }
        }
        Ok(mut child) => {
            report.ran_wineserver = true;
            checkpoint("wine-spawned");
            let status = (|| {
                let pid = i32::try_from(child.id()).map_err(io::Error::other)?;
                entry.op = StepOp::Start;
                entry.ts = utc_now();
                entry.process = proc_starttime(pid)?.map(|starttime| Process {
                    pgid: pid,
                    pid,
                    starttime,
                });
                append(&journal, &entry)?;
                let start = Instant::now();
                loop {
                    if let Some(status) = child.try_wait()? {
                        if marked_groups(&marker)?.contains(&pid) {
                            stop_empty_group(pid)?;
                        }
                        return Ok::<_, io::Error>(Some(status));
                    }
                    if start.elapsed() >= LOCK_WAIT {
                        stop_child(&mut child, false)?;
                        return Ok(None);
                    }
                    std::thread::sleep(POLL);
                }
            })();
            match status {
                Err(error) => {
                    if child.try_wait()?.is_none() {
                        stop_child(&mut child, false)?;
                    }
                    return Err(error);
                }
                Ok(None) => report.fail("kill-timeout", "wineserver -k timed out"),
                Ok(Some(status)) => {
                    report.exit_code = status.code();
                    entry.exit_code = Some(serde_json::json!(status.code()));
                    if !poll(&prefix, &mut report) && report.cause.is_none() {
                        report.fail("server-alive", "processes still carry the Wine prefix");
                    }
                }
            }
        }
    }
    // A build stop is complete only once its prefix has drained.
    if job_id_kind(job_id) == Some("build") && report.cause.is_some() {
        return Ok(report);
    }
    entry.op = StepOp::End;
    entry.ts = utc_now();
    entry.marker = None;
    entry.process = None;
    append(&journal, &entry)?;
    Ok(report)
}

pub(super) fn stop_unfinished(journal: &Path) -> io::Result<()> {
    let steps: Vec<Step> = read_lines(journal)?;
    stop_active_steps(
        &steps
            .into_iter()
            .filter(|step| matches!(step.step.as_str(), STOP_STEP | RETRY_STEP))
            .collect::<Vec<_>>(),
        &mut Vec::new(),
        |_| Ok(()),
    )
}
