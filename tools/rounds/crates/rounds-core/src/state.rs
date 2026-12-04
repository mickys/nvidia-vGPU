//! Durable local state and confined output paths.

use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::fs::{self, File, OpenOptions, TryLockError};
use std::io::{self, Read, Write};
use std::os::unix::fs::OpenOptionsExt;
use std::path::{Component, Path, PathBuf};
use std::sync::Mutex;
use std::sync::atomic::{AtomicU32, Ordering};
use std::thread::{self, ThreadId};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

static ORDERED_LOCKS: Mutex<Vec<(PathBuf, ThreadId)>> = Mutex::new(Vec::new());

static TEMP_SEQUENCE: AtomicU32 = AtomicU32::new(0);

pub fn utc_now() -> String {
    utc_at(SystemTime::now())
}

pub(crate) fn utc_at(time: SystemTime) -> String {
    let elapsed = time.duration_since(UNIX_EPOCH).unwrap_or_default();
    let unix = elapsed.as_secs();
    // Convert days since the Unix epoch to a proleptic Gregorian date.
    let days = unix / 86400 + 719468;
    let era = days / 146097;
    let day = days % 146097;
    let year = (day - day / 1460 + day / 36524 - day / 146096) / 365;
    let ordinal = day - (365 * year + year / 4 - year / 100);
    let month = (5 * ordinal + 2) / 153;
    let date = ordinal - (153 * month + 2) / 5 + 1;
    let month = if month < 10 { month + 3 } else { month - 9 };
    let year = era * 400 + year + u64::from(month <= 2);
    format!(
        "{year:04}-{month:02}-{date:02}T{:02}:{:02}:{:02}Z",
        unix / 3600 % 24,
        unix / 60 % 60,
        unix % 60
    )
}

pub(crate) fn parse_utc_seconds(value: &str) -> Option<Duration> {
    let second = value.get(17..19)?.parse::<u64>().ok()?;
    let minute = value.get(14..16)?.parse::<u64>().ok()?;
    let hour = value.get(11..13)?.parse::<u64>().ok()?;
    let date = value.get(8..10)?.parse::<u64>().ok()?;
    let month = value.get(5..7)?.parse::<u64>().ok()?;
    let year = value.get(..4)?.parse::<u64>().ok()?;
    if year < 1970
        || !(1..=12).contains(&month)
        || !(1..=31).contains(&date)
        || hour >= 24
        || minute >= 60
        || second >= 60
    {
        return None;
    }
    // Invert the March-based Gregorian conversion in utc_at.
    let year = year - u64::from(month <= 2);
    let era = year / 400;
    let year = year % 400;
    let month = if month > 2 { month - 3 } else { month + 9 };
    let ordinal = (153 * month + 2) / 5 + date - 1;
    let days = era * 146097 + year * 365 + year / 4 - year / 100 + ordinal - 719468;
    let elapsed = Duration::from_secs(days * 86400 + hour * 3600 + minute * 60 + second);
    (utc_at(UNIX_EPOCH + elapsed) == value).then_some(elapsed)
}

pub fn invalid(message: impl Into<String>) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidInput, message.into())
}

#[cfg(test)]
thread_local! {
    pub(crate) static TEST_FOREIGN_DEVICE: std::cell::RefCell<Option<PathBuf>> = const { std::cell::RefCell::new(None) };
}

fn mount_boundary(path: &Path) -> io::Error {
    io::Error::new(
        io::ErrorKind::CrossesDevices,
        format!(
            "removal blocked by filesystem mount at {}; unmount it before retrying",
            path.display()
        ),
    )
}

// Walk the whole tree before unlinking anything. Do not follow symlinks.
fn check_device(path: &Path, expected: u64, device: &impl Fn(&Path, &fs::Metadata) -> u64) -> io::Result<()> {
    let metadata = match fs::symlink_metadata(path) {
        Ok(metadata) => metadata,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(()),
        Err(error) => return Err(error),
    };
    if device(path, &metadata) != expected {
        return Err(mount_boundary(path));
    }
    if metadata.is_dir() {
        for entry in fs::read_dir(path)? {
            check_device(&entry?.path(), expected, device)?;
        }
    }
    Ok(())
}

#[cfg(target_os = "linux")]
fn check_mounts(root: &Path, path: &Path, mounts: &[u8]) -> io::Result<()> {
    use std::os::unix::ffi::OsStrExt;

    for line in mounts.split(|byte| *byte == b'\n').filter(|line| !line.is_empty()) {
        let field = line
            .split(|byte| *byte == b' ')
            .nth(4)
            .ok_or_else(|| invalid("invalid mountinfo record"))?;
        let mut bytes = Vec::with_capacity(field.len());
        let mut rest = field;
        while let Some((&byte, tail)) = rest.split_first() {
            if byte == b'\\' {
                let (escape, after) = tail
                    .split_at_checked(3)
                    .ok_or_else(|| invalid("invalid mountinfo escape"))?;
                bytes.push(match escape {
                    b"040" => b' ',
                    b"011" => b'\t',
                    b"012" => b'\n',
                    b"134" => b'\\',
                    _ => return Err(invalid("invalid mountinfo escape")),
                });
                rest = after;
            } else {
                bytes.push(byte);
                rest = tail;
            }
        }
        let mount = Path::new(std::ffi::OsStr::from_bytes(&bytes));
        if mount != root && mount.starts_with(root) && (mount.starts_with(path) || path.starts_with(mount)) {
            return Err(mount_boundary(mount));
        }
    }
    Ok(())
}

pub struct State {
    tmp: PathBuf,
    pub(crate) recovery: crate::recovery::Registry,
    #[cfg(unix)]
    pub(crate) queue_recovered: std::sync::atomic::AtomicBool,
}

impl State {
    pub fn open(root: &Path) -> io::Result<Self> {
        Self::open_with_registry(root, crate::recovery::Registry::default())
    }

    pub fn open_with_registry(root: &Path, recovery: crate::recovery::Registry) -> io::Result<Self> {
        let root = root.canonicalize()?;
        let tmp = root.join("tmp");
        if !root.join("src/.git").exists() || !tmp.is_dir() || tmp.canonicalize()? != tmp {
            return Err(invalid("workspace requires src/.git and a real tmp directory"));
        }
        Ok(Self {
            tmp,
            recovery,
            #[cfg(unix)]
            queue_recovered: false.into(),
        })
    }

    pub fn tmp(&self) -> &Path {
        &self.tmp
    }

    /// Reject traversal and symlinks, including dangling links and links to another job.
    /// Under the cooperating-writers model, callers must keep validated directory components
    /// stable until the operation completes. A concurrent symlink swap between validation
    /// and use can escape this guard. PT-32 owns enforcement against untrusted writers.
    pub fn path(&self, path: impl AsRef<Path>) -> io::Result<PathBuf> {
        let path = path.as_ref();
        let relative = if path.is_absolute() {
            path.strip_prefix(&self.tmp)
                .map_err(|_| invalid("output is outside tmp"))?
        } else {
            path
        };
        let mut resolved = self.tmp.clone();
        for part in relative.components() {
            let Component::Normal(part) = part else {
                return Err(invalid("invalid output path component"));
            };
            resolved.push(part);
            match fs::symlink_metadata(&resolved) {
                Ok(metadata) if metadata.is_symlink() => return Err(invalid("symlink in output path")),
                Ok(_) => {}
                Err(error) if error.kind() == io::ErrorKind::NotFound => {}
                Err(error) => return Err(error),
            }
        }
        if resolved == self.tmp {
            return Err(invalid("output cannot be the tmp root"));
        }
        Ok(resolved)
    }

    pub fn lock(&self, name: &str, wait: Duration) -> io::Result<StateLock> {
        if name.is_empty() || !name.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-') {
            return Err(invalid("invalid lock name"));
        }
        self.lock_path(&self.path(format!("state/locks/{name}.lock"))?, wait)
    }

    /// One nonblocking attempt at the lock shared by import, recovery and GC.
    /// A caller must keep the returned file open while accessing toolchain state.
    pub fn try_toolchain_lock(&self) -> io::Result<Option<StateLock>> {
        match self.lock("toolchain", Duration::ZERO) {
            Ok(lock) => Ok(Some(lock)),
            Err(error) if error.kind() == io::ErrorKind::TimedOut => Ok(None),
            Err(error) => Err(error),
        }
    }

    pub fn lock_path(&self, path: &Path, wait: Duration) -> io::Result<StateLock> {
        let path = self.path(path)?;
        fs::create_dir_all(parent(&path)?)?;
        let file = open_state(&path)?;
        Self::lock_file(file, &path, wait)
    }

    pub(crate) fn lock_existing_path(&self, path: &Path) -> io::Result<StateLock> {
        let path = self.path(path)?;
        let file = OpenOptions::new()
            .read(true)
            .write(true)
            .custom_flags(libc::O_NOFOLLOW)
            .open(&path)?;
        Self::lock_file(file, &path, Duration::ZERO)
    }

    /// Reject waits from a caller already holding a lock that could invert the order.
    pub(crate) fn require_job_lock_order(&self) -> io::Result<()> {
        let directory = self.tmp.join("state/locks");
        let caller = thread::current().id();
        if let Some((path, _)) = ORDERED_LOCKS
            .lock()
            .unwrap()
            .iter()
            .find(|(path, owner)| *owner == caller && path.parent() == Some(directory.as_path()))
        {
            return Err(io::Error::other(format!(
                "job operation while holding {}",
                path.display()
            )));
        }
        Ok(())
    }

    fn lock_file(file: File, path: &Path, wait: Duration) -> io::Result<StateLock> {
        let started = Instant::now();
        loop {
            match file.try_lock() {
                Ok(()) => {
                    let name = path.file_name().and_then(|name| name.to_str()).unwrap_or_default();
                    let tracked = (matches!(
                        name,
                        "scheduler.lock"
                            | "mirror.lock"
                            | "toolchain.lock"
                            | "src-main.lock"
                            | "versions.lock"
                            | "ledger.lock"
                    ) || ["artifact-", "post-", "work-"]
                        .iter()
                        .any(|prefix| name.starts_with(prefix)))
                        && path.parent().is_some_and(|parent| parent.ends_with("state/locks"));
                    let owner = tracked.then(|| (path.to_path_buf(), thread::current().id()));
                    if let Some(owner) = &owner {
                        ORDERED_LOCKS.lock().unwrap().push(owner.clone());
                    }
                    return Ok(StateLock(file, owner));
                }
                Err(TryLockError::WouldBlock) if started.elapsed() < wait => {
                    std::thread::sleep(Duration::from_millis(20));
                }
                Err(TryLockError::WouldBlock) => {
                    return Err(io::Error::new(
                        io::ErrorKind::TimedOut,
                        format!("lock {}", path.display()),
                    ));
                }
                Err(TryLockError::Error(error)) => return Err(error),
            }
        }
    }

    pub fn write(&self, path: impl AsRef<Path>, data: &[u8]) -> io::Result<()> {
        let path = self.path(path)?;
        let parent = parent(&path)?;
        let name = path.file_name().unwrap().to_string_lossy();
        let pid = std::process::id();
        fs::create_dir_all(parent)?;
        let (temp, mut file) = loop {
            let nonce = TEMP_SEQUENCE.fetch_add(1, Ordering::Relaxed);
            let temp = parent.join(format!("{name}.tmp.{pid}.{nonce:08x}"));
            match OpenOptions::new().write(true).create_new(true).open(&temp) {
                Ok(file) => break (temp, file),
                Err(error) if error.kind() == io::ErrorKind::AlreadyExists => {}
                Err(error) => return Err(error),
            }
        };
        let publish = file.write_all(data).and_then(|()| {
            crate::job::checkpoint("atomic-before-sync");
            file.sync_all()?;
            crate::job::checkpoint("atomic-before-rename");
            fs::rename(&temp, &path)
        });
        if let Err(error) = publish {
            let _ = fs::remove_file(&temp);
            return Err(error);
        }
        crate::job::checkpoint("atomic-after-rename");
        File::open(parent)?.sync_all()
    }

    pub fn json(&self, path: impl AsRef<Path>, value: &impl Serialize) -> io::Result<()> {
        let mut data = serde_json::to_vec_pretty(value)?;
        data.push(b'\n');
        self.write(path, &data)
    }

    pub(crate) fn check_removal(&self, path: &Path) -> io::Result<()> {
        let path = self.path(path)?;
        if path == self.tmp {
            return Err(invalid("refusing to remove the workspace tmp root"));
        }
        #[cfg(target_os = "linux")]
        {
            // Bind mounts can have the same st_dev as their parent.
            let mounts = fs::read("/proc/self/mountinfo")?;
            check_mounts(&self.tmp, &path, &mounts)?;
        }
        use std::os::unix::fs::MetadataExt;
        check_device(&path, fs::metadata(&self.tmp)?.dev(), &|_path, metadata| {
            #[cfg(test)]
            if TEST_FOREIGN_DEVICE.with(|path| path.borrow().as_deref() == Some(_path)) {
                return metadata.dev().wrapping_add(1);
            }
            metadata.dev()
        })
    }

    pub fn remove(&self, path: impl AsRef<Path>) -> io::Result<()> {
        let path = self.path(path)?;
        self.check_removal(&path)?;
        let removed = match fs::symlink_metadata(&path) {
            Ok(meta) if meta.is_dir() => fs::remove_dir_all(&path),
            Ok(_) => fs::remove_file(&path),
            Err(error) => Err(error),
        };
        match removed {
            Ok(()) => File::open(parent(&path)?)?.sync_all(),
            Err(error) if error.kind() == io::ErrorKind::NotFound && !path.try_exists()? => Ok(()),
            Err(error) => Err(error),
        }
    }

    pub fn publish(&self, partial: &Path, destination: &Path, lock: &StateLock) -> io::Result<bool> {
        let _publication_lock = lock;
        let partial = self.path(partial)?;
        let destination = self.path(destination)?;
        if destination.try_exists()? {
            self.remove(partial)?;
            return Ok(false);
        }
        sync_tree(&partial)?;
        fs::rename(&partial, &destination)?;
        File::open(parent(&destination)?)?.sync_all()?;
        if parent(&partial)? != parent(&destination)? {
            File::open(parent(&partial)?)?.sync_all()?;
        }
        Ok(true)
    }

    /// Last recorded size by workspace category. Until removal is durable, the
    /// preceding created size still counts, including for a kept failed job.
    pub fn usage_by_category(&self) -> io::Result<BTreeMap<&'static str, u64>> {
        let mut totals: BTreeMap<_, u64> = [
            "mirror",
            "work",
            "artifacts",
            "artifacts/references",
            "toolchain",
            "nvos-inputs",
            "tool",
            "cache",
            "jobs",
            "runs",
            "state",
            "rehearsal",
        ]
        .into_iter()
        .map(|category| (category, 0))
        .collect();
        let mut objects = BTreeMap::new();
        for event in self.ledger_snapshot()? {
            let key = (event.kind, event.id);
            match event.op {
                Op::Created => {
                    if let (Some(path), Some(bytes)) = (event.path, event.bytes) {
                        objects.insert(key, (path, bytes));
                    }
                }
                Op::Removed | Op::Failed if event.keep != Some(true) => {
                    objects.remove(&key);
                }
                _ => {}
            }
        }
        for (path, bytes) in objects.into_values() {
            let relative = path.strip_prefix(&self.tmp).unwrap_or(&path);
            if relative
                .components()
                .any(|component| !matches!(component, Component::Normal(_)))
            {
                continue;
            }
            let category = if relative.starts_with("artifacts/references") {
                Some("artifacts/references")
            } else {
                relative.iter().next().and_then(|part| part.to_str())
            };
            if let Some(total) = category.and_then(|category| totals.get_mut(category)) {
                *total = total.saturating_add(bytes);
            }
        }
        Ok(totals)
    }

    pub(crate) fn ledger_snapshot(&self) -> io::Result<Vec<Event>> {
        read_lines(&self.path("state/ledger.jsonl")?)
    }

    pub fn ledger(&self) -> io::Result<Ledger<'_>> {
        let lock = self.lock("ledger", Duration::from_secs(30))?;
        let path = self.path("state/ledger.jsonl")?;
        let events = self.ledger_snapshot()?;
        Ok(Ledger {
            path,
            events,
            _lock: lock,
            state: self,
        })
    }

    pub fn audit(
        &self,
        caller: &crate::result::Caller,
        job_id: Option<&str>,
        argv: &[String],
        exit_code: u8,
    ) -> io::Result<()> {
        self.audit_command(caller, job_id, argv, exit_code, None)
    }

    pub(crate) fn audit_command(
        &self,
        caller: &crate::result::Caller,
        job_id: Option<&str>,
        argv: &[String],
        exit_code: u8,
        cancelled: Option<&str>,
    ) -> io::Result<()> {
        #[derive(Serialize)]
        struct Audit<'a> {
            ts: String,
            role: crate::result::Role,
            agent: &'a str,
            card: Option<u32>,
            job_id: Option<&'a str>,
            argv: &'a [String],
            exit_code: u8,
            #[serde(skip_serializing_if = "Option::is_none")]
            cancelled: Option<&'a str>,
        }
        let _lock = self.lock("ledger", Duration::from_secs(30))?;
        append(
            &self.path("state/audit.jsonl")?,
            &Audit {
                ts: utc_now(),
                role: caller.role,
                agent: &caller.agent,
                card: caller.card,
                job_id,
                argv,
                exit_code,
                cancelled,
            },
        )
    }
}

fn parent(path: &Path) -> io::Result<&Path> {
    path.parent().ok_or_else(|| invalid("path has no parent"))
}

pub(crate) fn sync_tree(path: &Path) -> io::Result<()> {
    let metadata = fs::symlink_metadata(path)?;
    if metadata.is_dir() {
        for entry in fs::read_dir(path)? {
            sync_tree(&entry?.path())?;
        }
    } else if !metadata.is_file() {
        return Ok(());
    }
    File::open(path)?.sync_all()
}

fn open_state(path: &Path) -> io::Result<File> {
    OpenOptions::new()
        .read(true)
        .write(true)
        .create(true)
        .truncate(false)
        .custom_flags(libc::O_NOFOLLOW)
        .open(path)
}

pub fn read_lines<T: serde::de::DeserializeOwned>(path: &Path) -> io::Result<Vec<T>> {
    let data = match fs::read(path) {
        Ok(data) => data,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(Vec::new()),
        Err(error) => return Err(error),
    };
    data.split_inclusive(|&byte| byte == b'\n')
        .filter(|line| line.ends_with(b"\n"))
        .map(|line| serde_json::from_slice(line).map_err(io::Error::from))
        .collect()
}

/// Call while holding the corresponding append lock.
pub fn append(path: &Path, value: &impl Serialize) -> io::Result<()> {
    let mut line = serde_json::to_vec(value)?;
    line.push(b'\n');
    let mut file = open_state(path)?;
    let mut old = Vec::new();
    file.read_to_end(&mut old)?;
    let complete = old.iter().rposition(|&byte| byte == b'\n').map_or(0, |index| index + 1);
    if complete != old.len() {
        file.set_len(complete as u64)?;
        std::io::Seek::seek(&mut file, std::io::SeekFrom::Start(complete as u64))?;
    }
    if file.write(&line)? != line.len() {
        return Err(io::Error::new(io::ErrorKind::WriteZero, "incomplete JSONL write"));
    }
    file.sync_all()?;
    File::open(parent(path)?)?.sync_all()
}

/// Deserialize a field that may be omitted, but must have its declared type when present.
pub(crate) fn optional_field<'de, D, T>(deserializer: D) -> Result<Option<T>, D::Error>
where
    D: serde::Deserializer<'de>,
    T: Deserialize<'de>,
{
    T::deserialize(deserializer).map(Some)
}

#[derive(Clone, Copy, Debug, Deserialize, Eq, PartialEq, Serialize)]
#[serde(rename_all = "kebab-case")]
pub enum Op {
    Intent,
    Created,
    Removing,
    Removed,
    Failed,
    CardDone,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct Event {
    pub seq: u64,
    pub ts: String,
    pub op: Op,
    pub kind: String,
    pub id: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub path: Option<PathBuf>,
    #[serde(rename = "ref", skip_serializing_if = "Option::is_none")]
    pub git_ref: Option<String>,
    #[serde(
        default,
        deserialize_with = "optional_field",
        skip_serializing_if = "Option::is_none"
    )]
    pub spec: Option<serde_json::Value>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub keep: Option<bool>,
    #[serde(
        default,
        deserialize_with = "optional_field",
        skip_serializing_if = "Option::is_none"
    )]
    pub detail: Option<crate::job::WineStopDetail>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub bytes: Option<u64>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub card: Option<u32>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub owner: Option<String>,
    #[serde(default, skip_serializing_if = "is_zero")]
    pub boundary: u64,
}

fn is_zero(value: &u64) -> bool {
    *value == 0
}

impl Event {
    /// Older card-done entries cover no ledger entry.
    pub fn card_done_boundary(&self) -> u64 {
        self.boundary
    }

    /// Under the cooperating-writers model, callers must keep validated directory components
    /// stable until the operation completes. A concurrent symlink swap between validation
    /// and use can escape this guard. PT-32 owns enforcement against untrusted writers.
    pub fn path(kind: &str, id: &str, path: &Path) -> Self {
        Self {
            seq: 0,
            ts: String::new(),
            op: Op::Intent,
            kind: kind.into(),
            id: id.into(),
            path: Some(path.into()),
            git_ref: None,
            spec: None,
            keep: None,
            detail: None,
            bytes: None,
            card: None,
            owner: None,
            boundary: 0,
        }
    }
}

/// An exclusive state lock. Unlock the open description even if a concurrent
/// fork inherited it before the child's close-on-exec ran.
#[derive(Debug)]
pub struct StateLock(File, Option<(PathBuf, ThreadId)>);

impl Drop for StateLock {
    fn drop(&mut self) {
        let _ = self.0.unlock();
        if let Some(owner) = &self.1 {
            ORDERED_LOCKS.lock().unwrap().retain(|held| held != owner);
        }
    }
}

impl StateLock {
    pub(crate) fn metadata(&self) -> io::Result<fs::Metadata> {
        self.0.metadata()
    }

    pub(crate) fn inherited_file(&self) -> io::Result<File> {
        self.0.try_clone()
    }
}

pub struct Ledger<'a> {
    path: PathBuf,
    events: Vec<Event>,
    _lock: StateLock,
    state: &'a State,
}

impl Ledger<'_> {
    pub fn events(&self) -> &[Event] {
        &self.events
    }

    pub fn latest(&self) -> BTreeMap<(String, String), Event> {
        self.events
            .iter()
            .map(|event| ((event.kind.clone(), event.id.clone()), event.clone()))
            .collect()
    }

    pub(crate) fn current(&self, event: &Event) -> Option<&Event> {
        self.events
            .iter()
            .rev()
            .find(|current| current.kind == event.kind && current.id == event.id)
    }

    pub(crate) fn record_removed(&mut self, event: &mut Event) -> io::Result<()> {
        if self
            .current(event)
            .is_some_and(|current| current.op == Op::Removing && current.seq == event.seq)
        {
            self.record(event, Op::Removed)?;
        }
        Ok(())
    }

    pub fn record(&mut self, event: &mut Event, op: Op) -> io::Result<()> {
        if let Some(path) = &event.path {
            self.state.path(path)?;
        }
        event.seq = self.events.last().map_or(1, |last| last.seq + 1);
        if op != Op::CardDone {
            event.ts = utc_now();
        }
        event.op = op;
        if op != Op::Intent {
            event.spec = None;
        }
        if op != Op::Failed {
            event.keep = None;
            event.detail = None;
        }
        if !matches!(op, Op::Created | Op::Removed) {
            event.bytes = None;
        }
        append(&self.path, event)?;
        self.events.push(event.clone());
        Ok(())
    }
}

#[cfg(test)]
#[test]
fn ledger_reader_defaults_absent_boundary_and_retries() {
    let line = serde_json::json!({
        "seq": 1, "ts": "now", "op": "card-done", "kind": "card", "id": "476", "added": {}
    });
    let event: Event = serde_json::from_value(line).unwrap();
    assert_eq!(event.boundary, 0);
    assert!(event.detail.is_none());
    let line = serde_json::json!({
        "seq": 2, "ts": "now", "op": "failed", "kind": "job", "id": "fixture", "keep": true,
        "detail": {"reason": "wine-stop", "cause": "timeout", "digest": "fixture", "processes": [], "message": "fixture"}
    });
    let event: Event = serde_json::from_value(line).unwrap();
    assert_eq!(event.detail.unwrap().retries, 0);
}

#[cfg(all(test, target_os = "linux"))]
#[test]
fn mountinfo_rejects_same_device_binds_under_or_above_removal() {
    let root = Path::new("/workspace/tmp");
    let target = root.join("runs/job name");
    for mount in [
        "/workspace/tmp/runs",
        r"/workspace/tmp/runs/job\040name",
        r"/workspace/tmp/runs/job\040name/nested",
    ] {
        let mounts = format!("11 10 1:1 / {mount} rw - ext4 /dev/test rw\n");
        assert_eq!(
            check_mounts(root, &target, mounts.as_bytes()).unwrap_err().kind(),
            io::ErrorKind::CrossesDevices
        );
    }
    let unrelated = br"12 10 1:1 / /workspace/tmp/runs/job\040name-extra rw - ext4 /dev/test rw";
    check_mounts(root, &target, unrelated).unwrap();
}
