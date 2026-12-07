//! Private Git clones backed by the local bare mirror.

use crate::result::{Caller, Role};
use crate::state::{Event, Ledger, Op, State};
use crate::sys_unix::kill_group;
use serde::Serialize;
use std::ffi::{OsStr, OsString};
use std::fs;
use std::io::{self, Read, Write};
use std::os::unix::fs::MetadataExt;
use std::os::unix::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::time::{Duration, Instant};

const GIT_WAIT: Duration = Duration::from_secs(300);
pub const MIRROR: &str = "mirror/vgpu-drivers.git";

#[derive(Debug)]
pub struct Error {
    pub code: u8,
    pub reason: String,
    pub detail: Option<ErrorDetail>,
}

#[derive(Debug, Serialize)]
#[serde(untagged)]
pub enum ErrorDetail {
    KeptPaintJob {
        job_id: String,
    },
    Custody {
        findings: Vec<String>,
    },
    InvalidResult {
        path: PathBuf,
        problem: String,
    },
    Board {
        board_error: BoardErrorDetail,
    },
    External {
        step: String,
        timeout_s: Option<u64>,
    },
    Conflict {
        staged: Vec<String>,
        unstaged: Vec<String>,
        untracked: Vec<String>,
    },
}

#[derive(Debug, Serialize)]
pub struct BoardErrorDetail {
    pub card: u32,
    pub kind: &'static str,
    pub detail: String,
}

impl From<io::Error> for Error {
    fn from(error: io::Error) -> Self {
        Self {
            code: match error.kind() {
                io::ErrorKind::InvalidInput | io::ErrorKind::NotFound => 2,
                io::ErrorKind::TimedOut | io::ErrorKind::CrossesDevices => 4,
                _ => 70,
            },
            reason: error.to_string(),
            detail: (error.kind() == io::ErrorKind::TimedOut).then(|| ErrorDetail::External {
                step: "lock".into(),
                timeout_s: None,
            }),
        }
    }
}

impl Error {
    pub(crate) fn new(code: u8, reason: impl Into<String>) -> Self {
        Self {
            code,
            reason: reason.into(),
            detail: None,
        }
    }
    fn external(step: &str, reason: impl Into<String>, timeout_s: Option<u64>) -> Self {
        Self {
            detail: Some(ErrorDetail::External {
                step: step.into(),
                timeout_s,
            }),
            ..Self::new(4, reason)
        }
    }

    fn conflict(status: WorkStatus, reason: &str) -> Self {
        Self {
            detail: Some(ErrorDetail::Conflict {
                staged: status.staged,
                unstaged: status.unstaged,
                untracked: status.untracked,
            }),
            ..Self::new(6, reason)
        }
    }
}

type Result<T> = std::result::Result<T, Error>;

#[derive(Serialize)]
pub struct Started {
    schema: &'static str,
    pub path: PathBuf,
    card: u32,
    n: u32,
    base_commit: String,
    base_tree: String,
    exit_code: u8,
}

#[derive(Serialize)]
pub struct WorkStatus {
    schema: &'static str,
    pub path: PathBuf,
    base_commit: String,
    head: String,
    staged: Vec<String>,
    unstaged: Vec<String>,
    untracked: Vec<String>,
    exit_code: u8,
}

#[derive(Serialize)]
pub struct Listed {
    schema: &'static str,
    pub clones: Vec<CloneInfo>,
    exit_code: u8,
}

#[derive(Serialize)]
pub struct CloneInfo {
    pub path: PathBuf,
    card: u32,
    owner: String,
    created_utc: String,
}

pub fn parse_card(value: &str) -> Option<u32> {
    if value.starts_with('0') || value.len() > 6 || !value.bytes().all(|b| b.is_ascii_digit()) {
        return None;
    }
    value.parse().ok()
}

pub fn valid_queue_ref(value: &str) -> bool {
    value
        .strip_prefix("refs/queue/")
        .and_then(|tail| tail.split_once('/'))
        .is_some_and(|(card, n)| parse_card(card).is_some() && n.len() <= 4 && parse_card(n).is_some())
}

pub(crate) fn valid_work_id(id: &str) -> bool {
    id.split_once('-')
        .is_some_and(|(card, n)| parse_card(card).is_some() && n.len() <= 4 && parse_card(n).is_some())
}

pub fn authorize(caller: &Caller, subcommand: &str) -> Result<()> {
    if caller.role == Role::Publisher {
        return Err(Error::new(2, format!("role publisher may not call work {subcommand}")));
    }
    if caller.agent.trim().is_empty() {
        return Err(Error::new(2, "ROUNDS_AGENT is required"));
    }
    Ok(())
}

pub fn start(state: &State, caller: &Caller, card: u32, queue_ref: Option<&str>) -> Result<Started> {
    authorize(caller, "start")?;
    if parse_card(&card.to_string()).is_none() || queue_ref.is_some_and(|reference| !valid_queue_ref(reference)) {
        return Err(Error::new(64, "invalid card or queue ref"));
    }
    let scheduler = state.scheduler()?;
    fs::create_dir_all(state.path("work")?)?;
    let mut next = None;
    for n in 1..=9999 {
        let id = format!("{card}-{n}");
        let path = state.path(format!("work/{id}"))?;
        if path.try_exists()? {
            continue;
        }
        let lock_path = reservation_path(state, &id)?;
        match state.lock_path(&lock_path, Duration::ZERO) {
            Ok(lock) => {
                // A drop can unlink its locked inode while we are opening it.
                // A preceding start can also publish the clone before try_lock.
                let locked = lock.metadata()?;
                match fs::metadata(&lock_path) {
                    Ok(named) if (named.dev(), named.ino()) == (locked.dev(), locked.ino()) => {}
                    Ok(_) => continue,
                    Err(error) if error.kind() == io::ErrorKind::NotFound => continue,
                    Err(error) => return Err(error.into()),
                }
                if path.try_exists()? {
                    continue;
                }
                next = Some((id, n, path, lock));
                break;
            }
            Err(error) if error.kind() == io::ErrorKind::TimedOut => continue,
            Err(error) => return Err(error.into()),
        }
    }
    let (id, n, path, _reservation) = next.ok_or_else(|| Error::new(2, "no free work clone number"))?;
    eprintln!("{}", path.display());
    let mut event = Event::path("work", &id, &path);
    event.card = Some(card);
    event.owner = Some(caller.agent.clone());
    state.ledger()?.record(&mut event, Op::Intent)?;
    drop(scheduler);
    crate::job::checkpoint("work-reserved");
    let _mirror_lock = state.lock("mirror", GIT_WAIT)?;
    let src_lock = state.lock("src-main", GIT_WAIT)?;
    let source = state.tmp().with_file_name("src");
    let (name, email) = git_identity(state)?;
    let mirror = initialize_mirror(state)?;
    git(
        &mirror,
        [
            OsStr::new("fetch"),
            OsStr::new("--no-write-fetch-head"),
            OsStr::new("--no-tags"),
            OsStr::new("--"),
            source.as_os_str(),
            OsStr::new("refs/heads/main:refs/heads/main"),
        ],
    )?;
    drop(src_lock);
    let reference = queue_ref.unwrap_or("refs/heads/main");
    let base_commit = git_text(&mirror, ["rev-parse", "--verify", &format!("{reference}^{{commit}}")])?;
    let base_tree = git_text(&mirror, ["rev-parse", "--verify", &format!("{base_commit}^{{tree}}")])?;
    fs::create_dir(&path)?;
    let cloned = (|| {
        git(
            state.tmp(),
            [
                OsStr::new("clone"),
                OsStr::new("--no-hardlinks"),
                OsStr::new("--no-checkout"),
                OsStr::new("--"),
                mirror.as_os_str(),
                path.as_os_str(),
            ],
        )?;
        for (key, value) in [
            ("user.name", name.as_str()),
            ("user.email", email.as_str()),
            ("gc.auto", "0"),
            ("remote.origin.pushurl", "rounds-no-push://"),
            ("rounds.baseCommit", &base_commit),
        ] {
            git(&path, ["config", "--local", key, value])?;
        }
        git(&path, ["checkout", "--detach", &base_commit])?;
        Ok::<(), Error>(())
    })();
    if let Err(error) = cloned {
        event.keep = Some(true);
        state.ledger()?.record(&mut event, Op::Failed)?;
        return Err(error);
    }
    crate::state::sync_tree(&path)?;
    event.bytes = Some(crate::job::directory_size(&path)?);
    state.ledger()?.record(&mut event, Op::Created)?;
    Ok(Started {
        schema: "rounds.work/1",
        path,
        card,
        n,
        base_commit,
        base_tree,
        exit_code: 0,
    })
}

pub(crate) fn reservation_path(state: &State, id: &str) -> io::Result<PathBuf> {
    if !id
        .split_once('-')
        .is_some_and(|(card, n)| parse_card(card).is_some() && n.len() <= 4 && parse_card(n).is_some())
    {
        return Err(io::Error::other("invalid work reservation ID"));
    }
    state.path(format!("state/locks/work-{id}.lock"))
}

fn initialize_mirror(state: &State) -> Result<PathBuf> {
    let path = state.path(MIRROR)?;
    let recorded = state
        .ledger()?
        .events()
        .iter()
        .rev()
        .find(|e| e.kind == "mirror" && e.id == "vgpu-drivers")
        .is_some_and(|e| e.op == Op::Created);
    if recorded {
        if git_text(&path, ["rev-parse", "--is-bare-repository"])? != "true" {
            return Err(Error::new(70, "recorded mirror is not bare"));
        }
        return Ok(path);
    }
    if path.try_exists()? {
        return Err(Error::new(2, "unpublished mirror needs coordinator recovery"));
    }
    fs::create_dir_all(state.path("mirror")?)?;
    let mut event = Event::path("mirror", "vgpu-drivers", &path);
    state.ledger()?.record(&mut event, Op::Intent)?;
    git(
        state.tmp(),
        [
            OsStr::new("init"),
            OsStr::new("--bare"),
            OsStr::new("--initial-branch=main"),
            OsStr::new("--"),
            path.as_os_str(),
        ],
    )?;
    git(&path, ["config", "--local", "gc.auto", "0"])?;
    crate::state::sync_tree(&path)?;
    event.bytes = Some(crate::job::directory_size(&path)?);
    state.ledger()?.record(&mut event, Op::Created)?;
    Ok(path)
}

fn work_event(state: &State, ledger: &Ledger<'_>, path: &Path) -> Result<Event> {
    let path = state.path(path)?;
    if path.parent() != Some(state.path("work")?.as_path()) {
        return Err(Error::new(2, "path is not an exact work clone"));
    }
    let mut events = ledger.events().iter().rev();
    let event = events
        .find(|e| e.kind == "work" && e.path.as_ref() == Some(&path))
        .filter(|e| e.op == Op::Created)
        .ok_or_else(|| Error::new(2, "path is not a recorded work clone"))?;
    Ok(event.clone())
}

fn checkout(state: &State, path: &Path) -> Result<()> {
    if !state.path(path.join(".git"))?.is_dir() {
        return Err(Error::new(2, "work clone requires a private .git directory"));
    }
    Ok(())
}

pub fn status(state: &State, caller: &Caller, path: &Path) -> Result<WorkStatus> {
    authorize(caller, "status")?;
    let ledger = state.ledger()?;
    let event = work_event(state, &ledger, path)?;
    let path = event.path.unwrap();
    checkout(state, &path)?;
    inspect(&path)
}

#[cfg(target_os = "linux")]
pub(crate) fn build_tree(state: &State, input: &str) -> Result<(PathBuf, String, String)> {
    let path = absolute(OsStr::new(input))?;
    let event = work_event(state, &state.ledger()?, &path)?;
    let _reservation = state.lock_path(&reservation_path(state, &event.id)?, Duration::ZERO)?;
    checkout(state, &path)?;
    let status = inspect(&path)?;
    if !status.unstaged.is_empty() || !status.untracked.is_empty() {
        return Err(Error::conflict(status, "work clone has unstaged or untracked changes"));
    }
    let tree = git_text(&path, ["write-tree"])?;
    let mirror = state.path(MIRROR)?;
    let reference = format!("refs/wip/{}/{tree}", event.id);
    let _mirror = state.lock("mirror", GIT_WAIT)?;
    if let Ok(commit) = git_text(&mirror, ["rev-parse", "--verify", &reference]) {
        return Ok((mirror, tree, commit));
    }
    let commit = git_text(
        &path,
        [
            "commit-tree",
            &tree,
            "-p",
            &status.base_commit,
            "-m",
            "Build index tree",
        ],
    )?;
    let mut event = Event::path("wip-ref", &reference, &mirror);
    event.path = None;
    event.git_ref = Some(reference.clone());
    state.ledger()?.record(&mut event, Op::Intent)?;
    git(
        &path,
        [
            OsStr::new("push"),
            mirror.as_os_str(),
            OsStr::new(&format!("{commit}:{reference}")),
        ],
    )?;
    event.bytes = Some(0);
    state.ledger()?.record(&mut event, Op::Created)?;
    Ok((mirror, tree, commit))
}

pub(crate) fn git_identity(state: &State) -> Result<(String, String)> {
    #[derive(serde::Deserialize)]
    struct Config {
        git: Identity,
    }
    #[derive(serde::Deserialize)]
    struct Identity {
        user_name: String,
        user_email_from: String,
    }
    let config: Config = toml::from_str(include_str!("../../../config/rounds.toml"))
        .map_err(|error| Error::new(70, error.to_string()))?;
    if config.git.user_email_from != "src" {
        return Err(Error::new(70, "unsupported git.user_email_from"));
    }
    let source = state.tmp().with_file_name("src");
    let email = git_text(&source, ["config", "--local", "--get", "user.email"])?;
    if email.is_empty() || email.contains(['\n', '\r']) {
        return Err(Error::new(2, "src user.email must be configured"));
    }
    Ok((config.git.user_name, email))
}

pub(crate) fn submission(state: &State, caller: &Caller, path: &Path) -> Result<(Event, String)> {
    let event = work_event(state, &state.ledger()?, path)?;
    if event.owner.as_deref() != Some(&caller.agent) {
        return Err(Error::new(2, "work clone belongs to a different agent"));
    }
    let path = event.path.as_ref().unwrap();
    checkout(state, path)?;
    let status = inspect(path)?;
    if !status.unstaged.is_empty() || !status.untracked.is_empty() {
        let mut error = Error::conflict(status, "work clone has unstaged or untracked files");
        error.code = 2;
        if let Some(ErrorDetail::Conflict {
            unstaged, untracked, ..
        }) = &error.detail
        {
            error.reason = format!(
                "{}: {}",
                error.reason,
                unstaged.iter().chain(untracked).cloned().collect::<Vec<_>>().join(", ")
            );
        }
        return Err(error);
    }
    Ok((event, status.base_commit))
}

fn inspect(path: &Path) -> Result<WorkStatus> {
    let mut status = WorkStatus {
        schema: "rounds.work-status/1",
        path: path.into(),
        base_commit: git_text(path, ["config", "--local", "--get", "rounds.baseCommit"])?,
        head: git_text(path, ["rev-parse", "HEAD"])?,
        staged: Vec::new(),
        unstaged: Vec::new(),
        untracked: Vec::new(),
        exit_code: 0,
    };
    let output = git(
        path,
        [
            "--no-optional-locks",
            "status",
            "--porcelain=v1",
            "--no-renames",
            "--untracked-files=all",
            "-z",
        ],
    )?;
    for item in output.split(|b| *b == 0).filter(|s| !s.is_empty()) {
        if item.len() < 4 || item[2] != b' ' {
            return Err(Error::new(70, "invalid porcelain status record"));
        }
        let name = String::from_utf8_lossy(&item[3..]);
        if &item[..2] == b"??" {
            status.untracked.push(name.into_owned());
        } else {
            if item[0] != b' ' {
                status.staged.push(name.to_string());
            }
            if item[1] != b' ' {
                status.unstaged.push(name.into_owned());
            }
        }
    }
    Ok(status)
}

/// Only inspect ledger-owned clones with a PT-15 reservation. Keep local
/// commits, stash and index changes unless the existing checkout has no work
/// to lose. Done-card eligibility and the removal journal belong to GC.
pub(crate) fn gc_clean(state: &State, entry: &Event) -> bool {
    let inspect_clean = || -> Result<bool> {
        let path = crate::gc::checked_path(state, entry)?;
        let card = entry.id.split_once('-').and_then(|(card, _)| parse_card(card));
        if card.is_none()
            || entry.card != card
            || entry.owner.as_deref().is_none_or(str::is_empty)
            || !fs::symlink_metadata(reservation_path(state, &entry.id)?)?.is_file()
        {
            return Ok(false);
        }
        checkout(state, &path)?;
        let status = inspect(&path)?;
        let origin = git_text(&path, ["rev-parse", "refs/remotes/origin/main"])?;
        let local = git_text(
            &path,
            [
                "for-each-ref",
                "--format=%(refname) %(objectname)",
                "refs/stash",
                "refs/heads",
                "refs/tags",
            ],
        )?;
        Ok(status.head == status.base_commit
            && status.staged.is_empty()
            && status.unstaged.is_empty()
            && status.untracked.is_empty()
            && local
                .lines()
                .all(|line| line.strip_prefix("refs/heads/main ") == Some(&origin)))
    };
    inspect_clean().unwrap_or(false)
}

pub fn list(state: &State, caller: &Caller) -> Result<Listed> {
    authorize(caller, "list")?;
    let ledger = state.ledger()?;
    let mut clones = Vec::new();
    for (_, event) in ledger
        .latest()
        .into_iter()
        .filter(|(_, e)| e.kind == "work" && e.op == Op::Created)
    {
        let path = event
            .path
            .ok_or_else(|| Error::new(70, "work path missing from ledger"))?;
        state.path(&path)?;
        clones.push(CloneInfo {
            path,
            card: event
                .card
                .ok_or_else(|| Error::new(70, "work card missing from ledger"))?,
            owner: event
                .owner
                .ok_or_else(|| Error::new(70, "work owner missing from ledger"))?,
            created_utc: event.ts,
        });
    }
    Ok(Listed {
        schema: "rounds.work-list/1",
        clones,
        exit_code: 0,
    })
}

#[derive(Serialize)]
pub struct Dropped {
    schema: &'static str,
    pub path: PathBuf,
    card: u32,
    n: u32,
    discarded: bool,
    removed_bytes: u64,
    exit_code: u8,
}

pub fn drop_clone(state: &State, caller: &Caller, path: &Path, discard: bool) -> Result<Dropped> {
    authorize(caller, "drop")?;
    let scheduler = state.scheduler()?;
    let mut event = work_event(state, &state.ledger()?, path)?;
    if event.owner.as_deref() != Some(&caller.agent) && caller.role != Role::Coordinator {
        return Err(Error::new(2, "only the clone owner or coordinator may drop it"));
    }
    let path = event.path.clone().unwrap();
    let (card, n) = event
        .id
        .split_once('-')
        .and_then(|(card, n)| Some((parse_card(card)?, parse_card(n)?)))
        .ok_or_else(|| Error::new(70, "invalid work clone ledger ID"))?;
    let lock_path = reservation_path(state, &event.id)?;
    let _reservation = state.lock_path(&lock_path, Duration::ZERO)?;
    drop(scheduler);
    crate::job::checkpoint("work-drop-check");
    let conflict = drop_conflict(state, &path, card);
    let discarded = match conflict {
        Ok(()) => false,
        Err(error) if discard && error.code == 6 => true,
        Err(error) => return Err(error),
    };
    state.check_removal(&path)?;
    let bytes = crate::job::directory_size(&path)?;
    state.ledger()?.record(&mut event, Op::Removing)?;
    crate::job::checkpoint("work-drop-removal");
    state.remove(&path)?;
    event.bytes = Some(bytes);
    state.ledger()?.record_removed(&mut event)?;
    state.remove(lock_path)?;
    Ok(Dropped {
        schema: "rounds.work-drop/1",
        path,
        card,
        n,
        discarded,
        removed_bytes: bytes,
        exit_code: 0,
    })
}

fn drop_conflict(state: &State, path: &Path, card: u32) -> Result<()> {
    checkout(state, path)?;
    let status = inspect(path)?;
    if !status.unstaged.is_empty() || !status.untracked.is_empty() {
        return Err(Error::conflict(status, "work clone contains unsubmitted changes"));
    }
    if status.head != status.base_commit || !status.staged.is_empty() {
        let tree = git_text(path, ["write-tree"])?;
        let _mirror = state.lock("mirror", GIT_WAIT)?;
        let mirror = state.path(MIRROR)?;
        let submitted = crate::handoff::has_submission(state, &mirror, card, &tree)?;
        if !submitted {
            return Err(Error::conflict(status, "work clone contains an unsubmitted tree"));
        }
    }
    Ok(())
}

/// Return the first missing tree while keeping both lookups in one mirror snapshot.
pub(crate) fn missing_tree<'a>(
    state: &State,
    tree: &'a str,
    base_tree: Option<&'a str>,
) -> io::Result<Option<&'a str>> {
    state.require_job_lock_order()?;
    let _mirror = state.lock("mirror", GIT_WAIT)?;
    let path = state.path(MIRROR)?;
    for tree in std::iter::once(tree).chain(base_tree) {
        if !tree_exists(&path, tree)? {
            return Ok(Some(tree));
        }
    }
    Ok(None)
}

fn tree_exists(path: &Path, tree: &str) -> io::Result<bool> {
    if tree.len() != 40 || !tree.bytes().all(|byte| byte.is_ascii_hexdigit()) {
        return Err(crate::state::invalid("invalid resolved tree"));
    }
    if !path.try_exists()? {
        return Ok(false);
    }
    match git(path, ["cat-file", "-e", &format!("{tree}^{{tree}}")]) {
        Ok(_) => Ok(true),
        Err(error) if error.reason.starts_with("git failed:") => Ok(false),
        Err(error) => Err(io::Error::other(error.reason)),
    }
}

pub(crate) fn git_text<I, S>(cwd: &Path, args: I) -> Result<String>
where
    I: IntoIterator<Item = S>,
    S: AsRef<OsStr>,
{
    String::from_utf8(git(cwd, args)?)
        .map(|s| s.trim_end_matches('\n').to_owned())
        .map_err(|error| Error::new(70, error.to_string()))
}

fn reader<T: Read>(mut pipe: T) -> io::Result<Vec<u8>> {
    let mut output = Vec::new();
    pipe.read_to_end(&mut output)?;
    Ok(output)
}

pub fn git<I, S>(cwd: &Path, args: I) -> Result<Vec<u8>>
where
    I: IntoIterator<Item = S>,
    S: AsRef<OsStr>,
{
    git_with_input(cwd, args, Stdio::null(), None)
}

pub(crate) fn git_with_input<I, S>(cwd: &Path, args: I, stdin: Stdio, input: Option<Vec<u8>>) -> Result<Vec<u8>>
where
    I: IntoIterator<Item = S>,
    S: AsRef<OsStr>,
{
    run_git(cwd, args, stdin, input, None, GIT_WAIT)
}

#[derive(Clone, Copy, Default)]
pub(crate) struct GitDeadline(Option<Instant>);

impl GitDeadline {
    pub(crate) fn after(budget: Duration) -> Self {
        Self(Some(Instant::now() + budget))
    }

    pub(crate) fn remaining(self) -> Duration {
        self.0
            .map_or(GIT_WAIT, |deadline| deadline.saturating_duration_since(Instant::now()))
    }

    pub(crate) fn git<I, S>(self, repo: &Path, args: I) -> Result<Vec<u8>>
    where
        I: IntoIterator<Item = S>,
        S: AsRef<OsStr>,
    {
        self.with_input(repo, args, None)
    }

    pub(crate) fn text<I, S>(self, repo: &Path, args: I) -> Result<String>
    where
        I: IntoIterator<Item = S>,
        S: AsRef<OsStr>,
    {
        Ok(String::from_utf8(self.git(repo, args)?)
            .map_err(io::Error::other)?
            .trim_end()
            .into())
    }

    pub(crate) fn with_input<I, S>(self, repo: &Path, args: I, input: Option<Vec<u8>>) -> Result<Vec<u8>>
    where
        I: IntoIterator<Item = S>,
        S: AsRef<OsStr>,
    {
        let timeout = self.remaining();
        if timeout.is_zero() {
            return Err(Error::external("--batch combine", "batch combine timed out", Some(300)));
        }
        let stdin = if input.is_some() { Stdio::piped() } else { Stdio::null() };
        run_git(repo, args, stdin, input, None, timeout)
    }
}

pub(crate) fn git_ls_remote(cwd: &Path, url: &str, reference: &str) -> Result<Vec<u8>> {
    run_git(
        cwd,
        ["ls-remote", "--exit-code", "--refs", "--", url, reference],
        Stdio::null(),
        None,
        Some("git ls-remote"),
        Duration::from_secs(120),
    )
}

pub(crate) fn git_push(cwd: &Path, remote: &str, commit: &str, expected: &str, stdin: Stdio) -> Result<Vec<u8>> {
    run_git(
        cwd,
        [
            "-c",
            &format!("remote.{remote}.mirror=false"),
            "push",
            &format!("--force-with-lease=refs/heads/main:{expected}"),
            "--no-follow-tags",
            "--",
            remote,
            &format!("{commit}:refs/heads/main"),
        ],
        stdin,
        None,
        Some("git push"),
        Duration::from_secs(120),
    )
}

fn run_git<I, S>(
    cwd: &Path,
    args: I,
    stdin: Stdio,
    input: Option<Vec<u8>>,
    network_step: Option<&str>,
    timeout: Duration,
) -> Result<Vec<u8>>
where
    I: IntoIterator<Item = S>,
    S: AsRef<OsStr>,
{
    let network = network_step.is_some();
    let args: Vec<_> = args.into_iter().collect();
    let step = network_step.map_or_else(
        || {
            args.iter()
                .map(AsRef::as_ref)
                .find(|arg| !arg.as_encoded_bytes().starts_with(b"-"))
                .map_or_else(|| "git".into(), |arg| format!("git {}", arg.to_string_lossy()))
        },
        str::to_owned,
    );
    let mut command = Command::new("/usr/bin/git");
    command
        .current_dir(cwd)
        .env_clear()
        .env("PATH", "/usr/bin:/bin")
        .env("LC_ALL", "C")
        .env("GIT_CONFIG_NOSYSTEM", "1")
        .env("GIT_CONFIG_GLOBAL", "/dev/null")
        .env("GIT_TERMINAL_PROMPT", "0")
        .env("GIT_ALLOW_PROTOCOL", if network { "file:https:ssh" } else { "file" });
    if network {
        for name in ["HOME", "SSH_AUTH_SOCK"] {
            if let Some(value) = std::env::var_os(name) {
                command.env(name, value);
            }
        }
        command.env("GIT_SSH_COMMAND", "ssh -o BatchMode=yes");
    }
    let mut child = command
        .args([
            "-c",
            "core.hooksPath=/dev/null",
            "-c",
            "core.fsmonitor=false",
            "-c",
            "gc.auto=0",
            "-c",
            "maintenance.auto=false",
            "-c",
            "init.templateDir=",
        ])
        .args(args)
        .process_group(0)
        .stdin(stdin)
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|error| Error::external(&step, format!("start git: {error}"), None))?;
    let writer = input.map(|bytes| {
        let mut pipe = child.stdin.take().unwrap();
        std::thread::spawn(move || pipe.write_all(&bytes))
    });
    let stdout = child.stdout.take().unwrap();
    let stderr = child.stderr.take().unwrap();
    let out = std::thread::spawn(move || reader(stdout));
    let err = std::thread::spawn(move || reader(stderr));
    let started = Instant::now();
    let status = loop {
        if let Some(status) = child.try_wait()? {
            break status;
        }
        if started.elapsed() >= timeout {
            crate::job::stop_child(&mut child, true)?;
            return Err(Error::external(&step, "git timed out", Some(timeout.as_secs())));
        }
        std::thread::sleep(Duration::from_millis(20));
    };
    let group = i32::try_from(child.id()).map_err(io::Error::other)?;
    match kill_group(group, libc::SIGKILL) {
        Ok(()) => return Err(Error::external(&step, "git left child processes behind", None)),
        Err(error) if error.raw_os_error() == Some(libc::ESRCH) => {}
        Err(error) => return Err(error.into()),
    }
    let stderr = err.join().map_err(|_| Error::new(70, "git stderr reader panicked"))??;
    let stdout = out.join().map_err(|_| Error::new(70, "git stdout reader panicked"))??;
    if let Some(writer) = writer {
        let result = writer.join().map_err(|_| Error::new(70, "git stdin writer panicked"))?;
        if status.success() {
            result?;
        }
    }
    if status.success() {
        Ok(stdout)
    } else {
        Err(Error::external(
            &step,
            format!("git failed: {}", String::from_utf8_lossy(&stderr).trim()),
            None,
        ))
    }
}

// Use an absolute path for user selections, even if they were typed relative to the work clone.
pub fn absolute(path: &OsStr) -> io::Result<PathBuf> {
    let path = PathBuf::from(path);
    if path.is_absolute() {
        Ok(path)
    } else if path == OsString::from(".").as_os_str() {
        std::env::current_dir()
    } else {
        Ok(std::env::current_dir()?.join(path))
    }
}

impl WorkStatus {
    pub fn summary(&self) -> String {
        format!(
            "{}: HEAD {}, {} staged, {} unstaged, {} untracked",
            self.path.display(),
            self.head,
            self.staged.len(),
            self.unstaged.len(),
            self.untracked.len()
        )
    }
}

pub fn mirror_main_tree(state: &State) -> Result<Option<String>> {
    let mirror = state.path(MIRROR)?;
    if !mirror.try_exists()? {
        return Ok(None);
    }
    git_text(&mirror, ["rev-parse", "--verify", "refs/heads/main^{tree}"]).map(Some)
}

pub(crate) fn gc_main(state: &State) -> Result<Option<(String, String)>> {
    let mirror = state.path(MIRROR)?;
    if !mirror.try_exists()? {
        return Ok(None);
    }
    let value = git_text(&mirror, ["rev-parse", "--verify", "refs/heads/main"]).ok();
    let Some(commit) = value else { return Ok(None) };
    let tree = git_text(&mirror, ["rev-parse", "--verify", &format!("{commit}^{{tree}}")])?;
    Ok(Some((commit, tree)))
}

pub(crate) fn gc_main_from_files(state: &State) -> io::Result<Option<String>> {
    let loose = state.path(format!("{MIRROR}/refs/heads/main"))?;
    match fs::read_to_string(loose) {
        Ok(value) => return Ok(Some(value.trim().into())),
        Err(error) if error.kind() == io::ErrorKind::NotFound => {}
        Err(error) => return Err(error),
    }
    let packed = state.path(format!("{MIRROR}/packed-refs"))?;
    match fs::read_to_string(packed) {
        Ok(value) => Ok(value
            .lines()
            .find_map(|line| line.strip_suffix(" refs/heads/main"))
            .map(str::to_owned)),
        Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(None),
        Err(error) => Err(error),
    }
}

pub(crate) fn gc_mirror_locked(state: &State) -> Result<()> {
    let mirror = state.path(MIRROR)?;
    if state
        .ledger_snapshot()?
        .iter()
        .rev()
        .find(|entry| entry.kind == "mirror" && entry.id == "vgpu-drivers")
        .is_some_and(|entry| entry.op == Op::Created && entry.path.as_deref() == Some(mirror.as_path()))
        && mirror.try_exists()?
    {
        git(&mirror, ["gc", "--prune=now"])?;
    }
    Ok(())
}

pub(crate) fn validate_ledger_ref(reference: &str) -> io::Result<()> {
    let wip = reference
        .strip_prefix("refs/wip/")
        .and_then(|tail| tail.split_once('/'))
        .is_some_and(|(clone, tree)| {
            valid_work_id(clone)
                && tree.len() == 40
                && tree.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
        });
    if !valid_queue_ref(reference) && !wip {
        return Err(crate::state::invalid("invalid ledger ref"));
    }
    Ok(())
}

pub(crate) fn gc_delete_refs<'a>(state: &State, refs: impl Iterator<Item = &'a str>) -> io::Result<()> {
    let mut input = String::new();
    for reference in refs {
        validate_ledger_ref(reference)?;
        input.push_str("delete ");
        input.push_str(reference);
        input.push('\n');
    }
    let mirror = state.path(MIRROR)?;
    if input.is_empty() || !mirror.try_exists()? {
        return Ok(());
    }
    let mut command = Command::new("/usr/bin/git");
    command
        .current_dir(mirror)
        .env_clear()
        .env("PATH", "/usr/bin:/bin")
        .env("GIT_CONFIG_NOSYSTEM", "1")
        .env("GIT_CONFIG_GLOBAL", "/dev/null")
        .env("GIT_ALLOW_PROTOCOL", "file")
        .args(["-c", "core.hooksPath=/dev/null", "update-ref", "--stdin"]);
    let step = crate::exchange::process::run(
        command,
        vec!["git update-ref --stdin".into()],
        input.as_bytes(),
        Duration::from_secs(30),
    )?;
    if step.exit != Some(0) {
        return Err(io::Error::other(step.stderr.unwrap_or_default()));
    }
    Ok(())
}

pub(crate) fn recover_ref(state: &State, reference: &str, remove: bool) -> io::Result<bool> {
    validate_ledger_ref(reference)?;
    let mirror = state.path(MIRROR)?;
    if !mirror.try_exists()? {
        return Ok(false);
    }
    let refs = git_text(&mirror, ["for-each-ref", "--format=%(refname)", reference])
        .map_err(|error| io::Error::other(error.reason))?;
    let exists = refs.lines().any(|name| name == reference);
    if exists && remove {
        git(&mirror, ["update-ref", "-d", reference]).map_err(|error| io::Error::other(error.reason))?;
    }
    Ok(exists)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ledger_remains_available_during_work_operations() {
        let test_name = "work::tests::ledger_remains_available_during_work_operations";
        if let Some(root) = std::env::var_os("ROUNDS_TEST_WORK_ROOT") {
            let state = State::open(Path::new(&root)).unwrap();
            let checkpoint = std::env::var("ROUNDS_TEST_CHECKPOINT").unwrap();
            if checkpoint == "work-reserved" {
                start(&state, &caller(), 457, None).unwrap();
            } else {
                drop_clone(&state, &caller(), &state.path("work/457-1").unwrap(), false).unwrap();
            }
            return;
        }
        let root = std::env::temp_dir().join(format!("rounds-work-lock-{}", std::process::id()));
        fs::create_dir(&root).unwrap();
        struct Fixture(PathBuf);
        impl Drop for Fixture {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        let fixture = Fixture(root);
        fs::create_dir(fixture.0.join("tmp")).unwrap();
        let source = fixture.0.join("src");
        fs::create_dir(&source).unwrap();
        git(&source, ["init", "-b", "main"]).unwrap();
        git(&source, ["config", "user.name", "test"]).unwrap();
        git(&source, ["config", "user.email", "test@example.invalid"]).unwrap();
        git(&source, ["commit", "--allow-empty", "-m", "fixture"]).unwrap();

        let state = State::open(&fixture.0).unwrap();
        let marker = state.path("checkpoint").unwrap();
        for (stage, expected) in [("work-reserved", 0), ("work-drop-check", 1), ("work-drop-removal", 0)] {
            let mut child = Command::new(std::env::current_exe().unwrap())
                .args(["--exact", test_name])
                .env("ROUNDS_TEST_WORK_ROOT", &fixture.0)
                .env("ROUNDS_TEST_CHECKPOINT", stage)
                .env("ROUNDS_TEST_MARKER", &marker)
                .stdout(Stdio::null())
                .stderr(Stdio::null())
                .spawn()
                .unwrap();
            let deadline = Instant::now() + Duration::from_secs(5);
            while fs::read_to_string(&marker).as_deref().ok() != Some(stage)
                && Instant::now() < deadline
                && child.try_wait().unwrap().is_none()
            {
                std::thread::sleep(Duration::from_millis(10));
            }
            let reached = fs::read_to_string(&marker).as_deref().ok() == Some(stage);
            let unlocked = state.lock("ledger", Duration::ZERO).is_ok();
            let listed = (reached && unlocked).then(|| list(&state, &caller()));
            let _ = child.kill();
            child.wait().unwrap();
            assert!(reached, "{stage}");
            assert!(unlocked, "{stage}: work held the ledger");
            assert_eq!(listed.unwrap().unwrap().clones.len(), expected, "{stage}");
            fs::remove_file(&marker).unwrap();
            if stage == "work-reserved" {
                start(&state, &caller(), 457, None).unwrap();
            }
        }
    }

    #[test]
    fn work_drop_mount_refused_before_removing() {
        let root = std::env::temp_dir().join(format!("rounds-work-mount-{}", std::process::id()));
        fs::create_dir(&root).unwrap();
        struct Fixture(PathBuf);
        impl Drop for Fixture {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        let fixture = Fixture(root);
        fs::create_dir(fixture.0.join("tmp")).unwrap();
        let source = fixture.0.join("src");
        fs::create_dir(&source).unwrap();
        git(&source, ["init", "-b", "main"]).unwrap();
        git(&source, ["config", "user.name", "test"]).unwrap();
        git(&source, ["config", "user.email", "test@example.invalid"]).unwrap();
        git(&source, ["commit", "--allow-empty", "-m", "fixture"]).unwrap();
        let state = State::open(&fixture.0).unwrap();
        let path = start(&state, &caller(), 457, None).unwrap().path;
        let mount = path.join(".git");
        crate::state::TEST_FOREIGN_DEVICE.with(|device| device.replace(Some(mount.clone())));
        let result = drop_clone(&state, &caller(), &path, false);
        crate::state::TEST_FOREIGN_DEVICE.with(|device| device.replace(None));

        let error = result.err().expect("work drop must refuse the mount");
        assert_eq!(error.code, 4);
        assert!(mount.exists());
        let event = Event::path("work", "457-1", &path);
        assert_eq!(state.ledger().unwrap().current(&event).unwrap().op, Op::Created);
        drop_clone(&state, &caller(), &path, false).unwrap();
        assert!(!path.exists());
    }

    fn caller() -> Caller {
        Caller {
            role: Role::Worker,
            agent: "fixture".into(),
            card: Some(457),
        }
    }
}
