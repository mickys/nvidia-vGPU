//! Durable version allocation for build keys.

use crate::result::InfraEvent;
use crate::state::State;
use serde::{Deserialize, Serialize};
use std::collections::{HashMap, HashSet};
use std::fs::{self, File, OpenOptions};
use std::io::{self, Read, Seek, SeekFrom, Write};
use std::path::Path;
use std::time::{Duration, SystemTime, UNIX_EPOCH};

const FIRST_TRIAL: u16 = 20000;
const LAST_TRIAL: u16 = 65534;
const REGISTRY_PATH: &str = "state/versions.jsonl";
const DAY: u64 = 86400;
const LOCK_WAIT: Duration = Duration::from_secs(30);

#[derive(Debug)]
pub enum RegistryError {
    Exhausted { date: String },
    InvalidInput(&'static str),
    Corrupt(io::Error),
    Conflict(String),
    AllocationData(io::Error),
    Io(io::Error),
}

impl std::fmt::Display for RegistryError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::Exhausted { date } => write!(f, "version counter exhausted for {date}"),
            Self::InvalidInput(field) => write!(f, "invalid {field}"),
            Self::Conflict(reason) => f.write_str(reason),
            Self::Corrupt(error) | Self::AllocationData(error) | Self::Io(error) => error.fmt(f),
        }
    }
}

impl std::error::Error for RegistryError {}

impl From<RegistryError> for crate::work::Error {
    fn from(error: RegistryError) -> Self {
        match error {
            RegistryError::Corrupt(error) | RegistryError::AllocationData(error) => Self {
                code: 4,
                reason: error.to_string(),
                detail: None,
            },
            RegistryError::Conflict(reason) => Self {
                code: 70,
                reason,
                detail: None,
            },
            RegistryError::Io(error) => error.into(),
            refused => Self {
                code: 2,
                reason: refused.to_string(),
                detail: None,
            },
        }
    }
}

#[derive(Debug)]
pub struct AllocationResult {
    pub registry: Allocation,
    pub infra_event: Option<InfraEvent>,
}

impl From<io::Error> for RegistryError {
    fn from(error: io::Error) -> Self {
        Self::Io(error)
    }
}

#[derive(Clone, Debug, Deserialize, Eq, PartialEq, Serialize)]
pub struct Allocation {
    pub seq: u64,
    pub date: String,
    pub n: u16,
    pub key: String,
    pub tree: String,
    pub profile: String,
    pub allocated_utc: String,
}

#[derive(Debug, Serialize)]
pub struct Which {
    pub schema: &'static str,
    pub version: String,
    pub key: String,
    pub registry: Allocation,
    pub exit_code: u8,
}

#[derive(Clone, Copy, Eq, Ord, PartialEq, PartialOrd)]
struct Date {
    year: u16,
    month: u16,
    day: u16,
}

fn year_days(year: u16) -> u64 {
    365 + u64::from(year.is_multiple_of(4) && (!year.is_multiple_of(100) || year.is_multiple_of(400)))
}

fn month_days(year: u16) -> [u16; 12] {
    [
        31,
        28 + (year_days(year) - 365) as u16,
        31,
        30,
        31,
        30,
        31,
        31,
        30,
        31,
        30,
        31,
    ]
}

fn invalid(message: impl Into<Box<dyn std::error::Error + Send + Sync>>) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, message)
}

impl Date {
    fn parse(date: &str) -> io::Result<Self> {
        let parse = |start, end| date.get(start..end)?.parse::<u16>().ok();
        if let (10, Some(year), Some(month), Some(day)) = (date.len(), parse(0, 4), parse(5, 7), parse(8, 10))
            && (1970..=9999).contains(&year)
            && (1..=12).contains(&month)
            && (1..=month_days(year)[usize::from(month - 1)]).contains(&day)
        {
            let result = Self { year, month, day };
            if result.iso() == date {
                return Ok(result);
            }
        }
        Err(invalid("invalid registry date"))
    }

    fn from_epoch(seconds: u64) -> io::Result<Self> {
        let mut days = seconds / DAY;
        for year in 1970..=9999 {
            if days >= year_days(year) {
                days -= year_days(year);
                continue;
            }
            for (index, length) in month_days(year).into_iter().enumerate() {
                if days < u64::from(length) {
                    return Ok(Self {
                        year,
                        month: index as u16 + 1,
                        day: days as u16 + 1,
                    });
                }
                days -= u64::from(length);
            }
        }
        Err(invalid("UTC date is outside registry range"))
    }

    fn iso(self) -> String {
        format!("{:04}-{:02}-{:02}", self.year, self.month, self.day)
    }

    fn version(self, n: u16) -> String {
        format!("{}.{}.{}.{n}", self.year, self.month, self.day)
    }
}

impl Allocation {
    pub fn file_version(&self) -> io::Result<String> {
        Ok(Date::parse(&self.date)?.version(self.n))
    }

    pub fn driver_ver(&self) -> io::Result<String> {
        let date = Date::parse(&self.date)?;
        Ok(format!(
            "{:02}/{:02}/{:04},{}",
            date.month,
            date.day,
            date.year,
            date.version(self.n)
        ))
    }

    pub fn make_arg(&self) -> io::Result<String> {
        Ok(format!("WDDM_DRIVER_VER={}", self.driver_ver()?))
    }

    pub fn iso_label(&self) -> io::Result<String> {
        let date = Date::parse(&self.date)?;
        Ok(format!(
            "OSVGPU_{:04}{:02}{:02}_{}",
            date.year, date.month, date.day, self.n
        ))
    }

    pub fn source_date_epoch(&self) -> io::Result<u64> {
        let date = Date::parse(&self.date)?;
        let years = (1970..date.year).map(year_days).sum::<u64>();
        let months = month_days(date.year)[..usize::from(date.month - 1)]
            .iter()
            .copied()
            .map(u64::from)
            .sum::<u64>();
        Ok((years + months + u64::from(date.day - 1)) * DAY)
    }
}

#[derive(Default)]
struct Registry {
    records: Vec<Allocation>,
    counters: HashMap<String, u16>,
    complete_bytes: usize,
}

fn is_lower_hex(text: &str, len: usize) -> bool {
    text.len() == len && text.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}

impl Registry {
    fn read(bytes: &[u8]) -> Result<Self, RegistryError> {
        let mut registry = Self::default();
        let mut keys = HashSet::new();
        for line in bytes.split_inclusive(|byte| *byte == b'\n') {
            if !line.ends_with(b"\n") {
                break;
            }
            let record: Allocation =
                serde_json::from_slice(line).map_err(|error| RegistryError::Corrupt(invalid(error)))?;
            Date::parse(&record.date).map_err(RegistryError::Corrupt)?;
            if !is_lower_hex(&record.key, 64) {
                return Err(RegistryError::Corrupt(invalid(
                    "invalid artifact key in versions registry",
                )));
            }
            if !is_lower_hex(&record.tree, 40) {
                return Err(RegistryError::Corrupt(invalid("invalid tree ID in versions registry")));
            }
            if !crate::profile::valid_name(&record.profile) {
                return Err(RegistryError::Corrupt(invalid(
                    "invalid profile name in versions registry",
                )));
            }
            if registry.records.last().is_some_and(|last| record.date < last.date) {
                return Err(RegistryError::Corrupt(invalid("date regressed in versions registry")));
            }
            let previous = registry.counters.insert(record.date.clone(), record.n);
            let expected = previous.map_or(Some(FIRST_TRIAL), |n| n.checked_add(1));
            if record.seq != registry.records.len() as u64 + 1
                || record.n > LAST_TRIAL
                || expected != Some(record.n)
                || !keys.insert(record.key.clone())
            {
                return Err(RegistryError::Corrupt(invalid("inconsistent versions registry")));
            }
            registry.records.push(record);
            registry.complete_bytes += line.len();
        }
        Ok(registry)
    }
}

/// Production entry point. Sample UTC after obtaining the versions lock.
pub fn allocate(state: &State, key: &str, tree: &str, profile: &str) -> Result<AllocationResult, RegistryError> {
    allocate_with_clock(state, key, tree, profile, SystemTime::now, File::write)
}

fn allocate_with_clock(
    state: &State,
    key: &str,
    tree: &str,
    profile: &str,
    now: impl FnOnce() -> SystemTime,
    append: impl FnOnce(&mut File, &[u8]) -> io::Result<usize>,
) -> Result<AllocationResult, RegistryError> {
    if !is_lower_hex(key, 64) {
        return Err(RegistryError::InvalidInput("artifact key"));
    }
    if !is_lower_hex(tree, 40) {
        return Err(RegistryError::InvalidInput("tree ID"));
    }
    if !crate::profile::valid_name(profile) {
        return Err(RegistryError::InvalidInput("profile name"));
    }

    let _lock = state.lock("versions", LOCK_WAIT)?;
    let path = state.path(REGISTRY_PATH)?;
    let mut file = OpenOptions::new()
        .create(true)
        .read(true)
        .write(true)
        .truncate(false)
        .open(&path)?;
    let mut bytes = Vec::new();
    file.read_to_end(&mut bytes)?;
    let registry = Registry::read(&bytes)?;
    if let Some(record) = registry.records.iter().find(|record| record.key == key) {
        if record.tree != tree || record.profile != profile {
            return Err(RegistryError::Conflict(format!(
                "artifact key {key} has registered tree {} and profile {}; requested tree {tree} and profile {profile}",
                record.tree, record.profile
            )));
        }
        sync_registry(&path, &file)?;
        return Ok(AllocationResult {
            registry: record.clone(),
            infra_event: None,
        });
    }
    let epoch = now()
        .duration_since(UNIX_EPOCH)
        .map_err(|error| RegistryError::AllocationData(invalid(error)))?
        .as_secs();
    let utc_date = Date::from_epoch(epoch).map_err(RegistryError::AllocationData)?.iso();
    let date = registry
        .counters
        .keys()
        .max()
        .filter(|date| **date > utc_date)
        .unwrap_or(&utc_date)
        .clone();
    let n = registry
        .counters
        .get(&date)
        .map_or(Some(FIRST_TRIAL), |n| n.checked_add(1))
        .filter(|n| *n <= LAST_TRIAL)
        .ok_or_else(|| RegistryError::Exhausted { date: date.clone() })?;
    let seconds = epoch % DAY;
    let record = Allocation {
        seq: registry.records.len() as u64 + 1,
        allocated_utc: format!(
            "{utc_date}T{:02}:{:02}:{:02}Z",
            seconds / 3600,
            seconds / 60 % 60,
            seconds % 60
        ),
        date,
        n,
        key: key.to_owned(),
        tree: tree.to_owned(),
        profile: profile.to_owned(),
    };
    let mut line = serde_json::to_vec(&record).map_err(|error| RegistryError::AllocationData(invalid(error)))?;
    line.push(b'\n');
    // Only an incomplete, uncommitted tail can be removed. A reader can see
    // either the previous record set or the full new line.
    if registry.complete_bytes != bytes.len() {
        file.set_len(registry.complete_bytes as u64)?;
        file.seek(SeekFrom::Start(registry.complete_bytes as u64))?;
    }
    if append(&mut file, &line)? != line.len() {
        return Err(io::Error::new(io::ErrorKind::WriteZero, "short version registry append").into());
    }
    sync_registry(&path, &file)?;
    let infra_event = (utc_date != record.date).then(|| InfraEvent {
        kind: "clock-behind-registry".into(),
        at_utc: record.allocated_utc.clone(),
        step: "allocate-version".into(),
        detail: serde_json::json!({"utc_date": utc_date, "registry_date": record.date}),
        evidence: None,
    });
    Ok(AllocationResult {
        registry: record,
        infra_event,
    })
}

fn sync_registry(path: &Path, file: &File) -> io::Result<()> {
    file.sync_all()?;
    let state = path.parent().expect("registry has a state directory");
    File::open(state)?.sync_all()?;
    File::open(state.parent().expect("state has a tmp directory"))?.sync_all()
}

pub fn which(state: &State, version: &str) -> io::Result<Option<Which>> {
    let bytes = match fs::read(state.path(REGISTRY_PATH)?) {
        Ok(bytes) => bytes,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(None),
        Err(error) => return Err(error),
    };
    for record in Registry::read(&bytes).map_err(invalid)?.records {
        if record.file_version()? == version {
            return Ok(Some(Which {
                schema: "rounds.which/1",
                version: version.to_owned(),
                key: record.key.clone(),
                registry: record,
                exit_code: 0,
            }));
        }
    }
    Ok(None)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::path::PathBuf;
    use std::process::{Child, Command};
    use std::sync::atomic::{AtomicUsize, Ordering};
    use std::thread;
    use std::time::Instant;

    const DATE: u64 = 1796256000;
    const CHILD: &str = "versions::tests::registry_child";
    const TREE: &str = "0123456789012345678901234567890123456789";
    const TEST_WAIT: Duration = Duration::from_secs(5);

    struct TestRoot(PathBuf);

    impl TestRoot {
        fn new() -> Self {
            static NEXT: AtomicUsize = AtomicUsize::new(0);
            let root = Self(std::env::temp_dir().join(format!(
                "versions-{}-{}",
                std::process::id(),
                NEXT.fetch_add(1, Ordering::Relaxed)
            )));
            fs::create_dir_all(root.0.join("src/.git")).unwrap();
            fs::create_dir_all(root.0.join("tmp/state")).unwrap();
            root
        }

        fn state(&self) -> State {
            State::open(&self.0).unwrap()
        }
    }

    impl Drop for TestRoot {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }

    fn key(value: &str) -> String {
        crate::sha256(value.as_bytes()).unwrap()
    }

    fn at(state: &State, label: &str, epoch: u64) -> Result<Allocation, RegistryError> {
        allocate_with_clock(
            state,
            &key(label),
            TREE,
            "default",
            || UNIX_EPOCH + Duration::from_secs(epoch),
            File::write,
        )
        .map(|result| {
            assert!(
                result.infra_event.is_none(),
                "unexpected event: {:?}",
                result.infra_event
            );
            result.registry
        })
    }

    #[test]
    fn reuse_rollover_formats_and_order() {
        let root = TestRoot::new();
        let state = root.state();
        let first = at(&state, "one", DATE + DAY - 1).unwrap();
        let second = at(&state, "two", DATE + DAY - 1).unwrap();
        let next = at(&state, "three", DATE + DAY).unwrap();
        assert_eq!(at(&state, "one", DATE + DAY).unwrap(), first);
        let path = state.path(REGISTRY_PATH).unwrap();
        let before = fs::read(&path).unwrap();
        for (tree, profile) in [("a".repeat(40).as_str(), "default"), (TREE, "other")] {
            let error: crate::work::Error = allocate(&state, &first.key, tree, profile).unwrap_err().into();
            assert_eq!(error.code, 70);
            assert_eq!(fs::read(&path).unwrap(), before);
        }
        assert_eq!((first.n, second.n, next.n), (20000, 20001, 20000));
        assert_eq!(first.allocated_utc, "2026-12-03T23:59:59Z");
        assert_eq!(first.make_arg().unwrap(), "WDDM_DRIVER_VER=12/03/2026,2026.12.3.20000");
        assert_eq!(first.source_date_epoch().unwrap(), DATE);
        let label = first.iso_label().unwrap();
        assert_eq!(label, "OSVGPU_20261203_20000");
        assert!(label.len() <= 32);
        let version = first.file_version().unwrap();
        let found = which(&state, &version).unwrap().unwrap();
        assert_eq!(found.registry, first);
        assert_eq!(found.key, key("one"));
        assert!(which(&state, "2026.12.03.20000").unwrap().is_none());

        // For equally ranked packages Windows compares the calendar date,
        // followed by the numeric version tuple on a date tie.
        let ranking = |record: &Allocation| (Date::parse(&record.date).unwrap(), record.n);
        assert!(ranking(&next) > ranking(&second));
        assert!(ranking(&second) > ranking(&first));
    }

    #[test]
    fn exhausts_without_wrap_or_consuming_another_dates_counter() {
        let root = TestRoot::new();
        let state = root.state();
        let mut bytes = Vec::new();
        for n in FIRST_TRIAL..LAST_TRIAL {
            let allocation = Allocation {
                seq: u64::from(n - FIRST_TRIAL) + 1,
                n,
                key: key(&n.to_string()),
                date: "2026-12-03".to_owned(),
                tree: TREE.to_owned(),
                profile: "default".to_owned(),
                allocated_utc: "2026-12-03T00:00:00Z".to_owned(),
            };
            serde_json::to_writer(&mut bytes, &allocation).unwrap();
            bytes.push(b'\n');
        }
        let path = state.path(REGISTRY_PATH).unwrap();
        fs::write(&path, bytes).unwrap();
        let limit = at(&state, "limit", DATE).unwrap();
        assert_eq!(limit.n, 65534);
        let committed = fs::read(&path).unwrap();
        let err: crate::work::Error = at(&state, "overflow", DATE).unwrap_err().into();
        assert_eq!(err.code, 2);
        assert_eq!(err.reason, "version counter exhausted for 2026-12-03");
        assert_eq!(at(&state, "limit", DATE).unwrap(), limit);
        assert_eq!(fs::read(&path).unwrap(), committed);
        let invalid = Allocation {
            seq: limit.seq + 1,
            n: 65535,
            key: key("invalid"),
            ..limit
        };
        let mut corrupt = committed;
        serde_json::to_writer(&mut corrupt, &invalid).unwrap();
        corrupt.push(b'\n');
        assert!(Registry::read(&corrupt).is_err());
        assert_eq!(at(&state, "tomorrow", DATE + DAY).unwrap().n, 20000);
    }

    #[test]
    fn leap_day_round_trips() {
        for (epoch, expected) in [(0, "1970-01-01"), (951782400, "2000-02-29"), (4107542400, "2100-03-01")] {
            let date = Date::from_epoch(epoch).unwrap().iso();
            assert_eq!(date, expected);
            let record = Allocation {
                date,
                seq: 1,
                n: FIRST_TRIAL,
                key: String::new(),
                tree: String::new(),
                profile: String::new(),
                allocated_utc: String::new(),
            };
            assert_eq!(record.source_date_epoch().unwrap(), epoch);
        }
    }

    #[test]
    fn backwards_clock_preserves_ranking_and_reports_wall_time() {
        let root = TestRoot::new();
        let state = root.state();
        let first = at(&state, "first", DATE + DAY).unwrap();
        let result = allocate_with_clock(
            &state,
            &key("second"),
            TREE,
            "default",
            || UNIX_EPOCH + Duration::from_secs(DATE + 42),
            File::write,
        )
        .unwrap();
        assert_eq!(result.registry.date, first.date);
        assert_eq!(result.registry.n, first.n + 1);
        assert_eq!(result.registry.allocated_utc, "2026-12-03T00:00:42Z");
        assert_eq!(result.registry.source_date_epoch().unwrap(), DATE + DAY);
        let event = result.infra_event.unwrap();
        assert_eq!(event.kind, "clock-behind-registry");
        assert_eq!(event.at_utc, result.registry.allocated_utc);
        assert_eq!(
            event.detail,
            serde_json::json!({
                "utc_date": "2026-12-03", "registry_date": "2026-12-04"
            })
        );
    }

    #[test]
    fn lookup_rejects_duplicate_keys_and_sequence_gaps() {
        let root = TestRoot::new();
        let state = root.state();
        let first = at(&state, "first", DATE).unwrap();
        let mut second = at(&state, "second", DATE).unwrap();
        let path = state.path(REGISTRY_PATH).unwrap();
        second.key.clone_from(&first.key);
        let check = |second: &Allocation| {
            let mut bytes = serde_json::to_vec(&first).unwrap();
            bytes.push(b'\n');
            serde_json::to_writer(&mut bytes, second).unwrap();
            bytes.push(b'\n');
            fs::write(&path, bytes).unwrap();
            assert_eq!(
                which(&state, &first.file_version().unwrap()).unwrap_err().kind(),
                io::ErrorKind::InvalidData
            );
        };
        check(&second);
        second.key = key("second");
        second.seq += 1;
        check(&second);
    }

    fn rejects_corrupt_record(change: impl FnOnce(&mut Allocation)) {
        let root = TestRoot::new();
        let state = root.state();
        let first = at(&state, "first", DATE).unwrap();
        let mut second = at(&state, "second", DATE + DAY).unwrap();
        change(&mut second);

        let mut bytes = serde_json::to_vec(&first).unwrap();
        bytes.push(b'\n');
        serde_json::to_writer(&mut bytes, &second).unwrap();
        bytes.push(b'\n');
        let path = state.path(REGISTRY_PATH).unwrap();
        fs::write(&path, &bytes).unwrap();

        let lookup = which(&state, &first.file_version().unwrap());
        let allocation = allocate(&state, &key("third"), TREE, "default");
        assert!(
            matches!(&lookup, Err(error) if error.kind() == io::ErrorKind::InvalidData),
            "lookup accepted a corrupt registry: {lookup:?}"
        );
        let error = allocation.unwrap_err();
        assert!(matches!(error, RegistryError::Corrupt(_)), "{error:?}");
        let error: crate::work::Error = error.into();
        assert_eq!(error.code, 4);
        assert_eq!(fs::read(path).unwrap(), bytes);
    }

    #[test]
    fn rejects_invalid_registry_key() {
        rejects_corrupt_record(|record| record.key = "A".repeat(64));
        rejects_corrupt_record(|record| record.key = "a".repeat(63));
    }

    #[test]
    fn rejects_invalid_registry_tree() {
        rejects_corrupt_record(|record| record.tree = "b".repeat(39));
        rejects_corrupt_record(|record| record.tree = "B".repeat(40));
    }

    #[test]
    fn rejects_invalid_registry_profile() {
        rejects_corrupt_record(|record| record.profile = "1profile".to_owned());
    }

    #[test]
    fn rejects_regressing_registry_date() {
        rejects_corrupt_record(|record| record.date = "2026-12-02".to_owned());
    }

    #[test]
    fn invalid_identity_never_creates_registry() {
        let root = TestRoot::new();
        let state = root.state();
        let valid = key("valid");
        for (key, tree, profile, field) in [
            ("abc", TREE, "default", "artifact key"),
            (&"A".repeat(64), TREE, "default", "artifact key"),
            (&valid, "not-a-tree", "default", "tree ID"),
            (&valid, TREE, "default\n", "profile name"),
            (&valid, TREE, "1profile", "profile name"),
            (&valid, TREE, &"x".repeat(41), "profile name"),
        ] {
            assert!(matches!(allocate(&state, key, tree, profile),
                Err(RegistryError::InvalidInput(actual)) if actual == field));
        }
        assert!(!state.path(REGISTRY_PATH).unwrap().exists());
    }

    struct Writer(Child);

    impl Drop for Writer {
        fn drop(&mut self) {
            if matches!(self.0.try_wait(), Ok(None)) {
                let _ = self.0.kill();
                let _ = self.0.wait();
            }
        }
    }

    fn child(root: &TestRoot, label: &str) -> Writer {
        Writer(
            Command::new(std::env::current_exe().unwrap())
                .args(["--exact", CHILD])
                .env("PT06_TEST_ROOT", &root.0)
                .env("PT06_TEST_KEY", label)
                .spawn()
                .unwrap(),
        )
    }

    fn await_marker(path: &Path) -> bool {
        let start = Instant::now();
        while !path.exists() && start.elapsed() < TEST_WAIT {
            thread::sleep(Duration::from_millis(5));
        }
        path.exists()
    }

    fn wait(writer: &mut Writer) -> bool {
        let start = Instant::now();
        loop {
            if let Some(status) = writer.0.try_wait().unwrap() {
                return status.success();
            }
            assert!(start.elapsed() < TEST_WAIT, "child did not finish");
            thread::sleep(Duration::from_millis(5));
        }
    }

    #[test]
    fn registry_child() {
        let Some(root) = std::env::var_os("PT06_TEST_ROOT") else {
            return;
        };
        let state = State::open(Path::new(&root)).unwrap();
        let label = std::env::var("PT06_TEST_KEY").unwrap();
        let gate = |name| state.tmp().join(name);
        if label == "second" {
            // The first writer has already read the registry and cannot append
            // until released. Probe its lock immediately, without a timing guess.
            let conflict = state.lock("versions", Duration::ZERO).unwrap_err();
            assert_eq!(conflict.kind(), io::ErrorKind::TimedOut);
            fs::write(gate("contended"), "").unwrap();
            at(&state, &label, DATE).unwrap();
            return;
        }
        allocate_with_clock(
            &state,
            &key(&label),
            TREE,
            "default",
            || UNIX_EPOCH + Duration::from_secs(DATE),
            |file, line| {
                if label == "interrupted" {
                    file.write_all(&line[..line.len() / 2])?;
                    file.sync_all()?;
                    fs::write(gate("partial-written"), "")?;
                    thread::sleep(TEST_WAIT);
                    return Err(io::Error::other("parent did not kill writer"));
                }
                fs::write(gate("ready"), "")?;
                assert!(await_marker(&gate("release")), "first writer was not released");
                file.write(line)
            },
        )
        .unwrap();
    }

    #[test]
    fn concurrent_processes_allocate_distinct_versions() {
        let root = TestRoot::new();
        let state = root.state();
        let mut first = child(&root, "first");
        assert!(await_marker(&state.tmp().join("ready")));
        let mut second = child(&root, "second");
        let start = Instant::now();
        while !state.tmp().join("contended").exists() {
            assert!(
                second.0.try_wait().unwrap().is_none(),
                "second writer did not see the lock held"
            );
            assert!(start.elapsed() < TEST_WAIT, "second writer did not report contention");
            thread::sleep(Duration::from_millis(5));
        }
        fs::write(state.tmp().join("release"), "").unwrap();
        assert!(wait(&mut first));
        assert!(wait(&mut second));
        let bytes = fs::read(state.path(REGISTRY_PATH).unwrap()).unwrap();
        let registry = Registry::read(&bytes).unwrap();
        assert_eq!(
            registry.records.iter().map(|record| record.n).collect::<Vec<_>>(),
            [20000, 20001]
        );
        assert_eq!(registry.complete_bytes, bytes.len());
    }

    #[test]
    fn kill_during_short_append_preserves_records_and_allows_retry() {
        let root = TestRoot::new();
        let state = root.state();
        let before = at(&state, "committed", DATE).unwrap();
        let mut writer = child(&root, "interrupted");
        assert!(await_marker(&state.tmp().join("partial-written")));
        writer.0.kill().unwrap();
        assert!(!wait(&mut writer));
        let found = which(&state, &before.file_version().unwrap()).unwrap().unwrap();
        assert_eq!(found.registry, before);
        assert_eq!(at(&state, "retry", DATE).unwrap().n, 20001);
        let bytes = fs::read(state.path(REGISTRY_PATH).unwrap()).unwrap();
        let registry = Registry::read(&bytes).unwrap();
        assert_eq!(registry.complete_bytes, bytes.len());
        assert_eq!(registry.records.len(), 2);
    }

    #[test]
    fn conflict_names_key_and_both_pairs() {
        let root = TestRoot::new();
        let state = root.state();
        let first = at(&state, "one", DATE).unwrap();
        let other = "a".repeat(40);
        let error: crate::work::Error = allocate(&state, &first.key, &other, "other").unwrap_err().into();
        assert_eq!(error.code, 70);
        for part in [
            first.key,
            format!("tree {TREE} and profile default"),
            format!("tree {other} and profile other"),
        ] {
            assert!(error.reason.contains(&part), "{part} missing from {}", error.reason);
        }
    }

    #[test]
    fn clock_outside_registry_range_is_infra() {
        let root = TestRoot::new();
        let state = root.state();
        at(&state, "one", DATE).unwrap();
        let path = state.path(REGISTRY_PATH).unwrap();
        let before = fs::read(&path).unwrap();
        for clock in [
            UNIX_EPOCH - Duration::from_secs(1),
            UNIX_EPOCH + Duration::from_secs(253_402_300_800),
        ] {
            let error = allocate_with_clock(&state, &key("two"), TREE, "default", || clock, File::write).unwrap_err();
            assert!(matches!(error, RegistryError::AllocationData(_)), "{error:?}");
            let error: crate::work::Error = error.into();
            assert_eq!(error.code, 4);
            assert_eq!(fs::read(&path).unwrap(), before);
        }
    }

    #[test]
    fn append_io_error_is_internal() {
        let root = TestRoot::new();
        let state = root.state();
        at(&state, "one", DATE).unwrap();
        let clock = || UNIX_EPOCH + Duration::from_secs(DATE);
        let path = state.path(REGISTRY_PATH).unwrap();
        let before = fs::read(&path).unwrap();
        let error = allocate_with_clock(&state, &key("two"), TREE, "default", clock, |_, _| {
            Err(io::Error::other("injected registry append failure"))
        })
        .unwrap_err();
        assert!(matches!(error, RegistryError::Io(_)), "{error:?}");
        let error: crate::work::Error = error.into();
        assert_eq!(error.code, 70);
        assert!(error.reason.contains("injected registry append failure"));
        assert_eq!(fs::read(&path).unwrap(), before);
    }
}
