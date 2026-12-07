//! One-shot paint dispatch and recovery under the job's slot lease.
use crate::collectors::desktop_paint_recovery::{ProbeJudgment, ProbeOutput, ProbeStatus, judge_probe};
use crate::state::{State, append};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use std::collections::BTreeMap;
use std::io;
use std::path::Path;

mod wire;
pub use wire::WireRunner;
pub(crate) use wire::bind;

#[derive(Clone, Debug, Deserialize, Eq, PartialEq, Serialize)]
pub struct Custody {
    pub slot: String,
    pub lease: String,
    pub child: String,
}

#[derive(Clone, Debug, Deserialize, Eq, PartialEq, Serialize)]
pub struct Attempt {
    pub test: String,
    pub custody: Custody,
    pub image: String,
    pub image_sha256: String,
    pub display: String,
    pub output: String,
    pub budget_ms: u64,
    pub watchdog_ms: u64,
    pub deadline_ms: u64,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub wire: Option<wire::Identity>,
}

impl Attempt {
    pub fn argv(&self) -> [String; 3] {
        [
            self.display.clone(),
            self.budget_ms.to_string(),
            format!("{}\\result.frames", self.output),
        ]
    }
}

#[derive(Clone, Debug, Deserialize, Eq, PartialEq, Serialize)]
pub struct FileReceipt {
    pub bytes: u64,
    pub sha256: String,
}

impl FileReceipt {
    fn verifies(&self, bytes: &[u8]) -> io::Result<bool> {
        Ok(self.bytes == bytes.len() as u64 && self.sha256 == crate::sha256(bytes)?)
    }
}

/// A present directory with no files is distinct from confirmed absence.
#[derive(Clone, Debug, Deserialize, Eq, PartialEq, Serialize)]
pub enum Inventory {
    Absent,
    Present(Option<FileReceipt>),
}

#[derive(Clone, Debug, Deserialize, Eq, PartialEq, Serialize)]
pub struct Receipt {
    pub task_result: i64,
    pub launched: bool,
    pub exit_code: Option<i64>,
    pub watchdog_expired: bool,
    pub worker_error: bool,
    pub image_sha256: Option<String>,
    pub stdout: Option<FileReceipt>,
    pub stderr: Option<FileReceipt>,
}

/// Calls are bound to the exact attempt and its absolute deadline.
/// Inventory adapters reject unexpected names, links and malformed receipts.
pub trait Runner {
    fn now_ms(&self) -> u64;
    fn custody(&mut self, attempt: &Attempt) -> io::Result<Custody>;
    fn validate(&mut self, attempt: &mut Attempt) -> io::Result<()>;
    fn exec(
        &mut self,
        attempt: &Attempt,
        streams: &mut dyn FnMut(usize, &[u8]) -> io::Result<()>,
    ) -> io::Result<Receipt>;
    fn inventory(&mut self, attempt: &Attempt) -> io::Result<Inventory>;
    fn pull_frames(&mut self, attempt: &Attempt, receipt: &FileReceipt) -> io::Result<Vec<u8>>;
    fn remove(&mut self, attempt: &Attempt) -> io::Result<()>;
}

pub type Reconnect = dyn Fn(&Attempt) -> io::Result<Box<dyn Runner>> + Send + Sync;

#[derive(Clone, Debug, Deserialize, Eq, PartialEq, Serialize)]
struct Entry {
    attempt: Attempt,
    inventory: Option<Inventory>,
    receipt: Option<Receipt>,
    pull_retries: u8,
    remove_retries: u8,
    judgment_sha256: Option<String>,
    removed: bool,
    #[serde(skip)]
    retained: bool,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(crate) enum Disposition {
    None,
    Unresolved,
    Removed,
    Retained,
}

impl Disposition {
    pub(crate) fn is_terminal(self) -> bool {
        matches!(self, Self::Removed | Self::Retained)
    }
}

fn invalid(message: &str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, message)
}

fn entries(path: &Path) -> io::Result<BTreeMap<String, Entry>> {
    let bytes = match std::fs::read(path) {
        Ok(bytes) => bytes,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(BTreeMap::new()),
        Err(error) => return Err(error),
    };
    if !bytes.windows(b"\"paint\"".len()).any(|window| window == b"\"paint\"") {
        return Ok(BTreeMap::new());
    }
    if !bytes.ends_with(b"\n") {
        return Err(invalid("torn steps journal"));
    }
    let mut entries = BTreeMap::<String, Entry>::new();
    for line in bytes[..bytes.len() - 1].split(|byte| *byte == b'\n') {
        let line: Value = serde_json::from_slice(line)?;
        if line["step"] == "paint" {
            let mut entry: Entry = serde_json::from_value(line["paint"].clone())?;
            entry.retained = line["op"] == "retained";
            let prior = entries.get(&entry.attempt.test);
            let valid = match (line["op"].as_str(), prior) {
                (Some("start"), None) => {
                    line["argv"] == serde_json::to_value(entry.attempt.argv())?
                        && line["prelaunch_inventory"] == serde_json::to_value(Inventory::Absent)?
                        && entry.inventory.is_none()
                        && entry.receipt.is_none()
                        && entry.judgment_sha256.is_none()
                        && entry.pull_retries == 0
                        && entry.remove_retries == 0
                        && !entry.removed
                }
                (Some("retry" | "end" | "retained"), Some(prior)) => {
                    !prior.removed
                        && !prior.retained
                        && entry.attempt == prior.attempt
                        && prior
                            .inventory
                            .as_ref()
                            .is_none_or(|value| entry.inventory.as_ref() == Some(value))
                        && prior
                            .receipt
                            .as_ref()
                            .is_none_or(|value| entry.receipt.as_ref() == Some(value))
                        && prior
                            .judgment_sha256
                            .as_ref()
                            .is_none_or(|value| entry.judgment_sha256.as_ref() == Some(value))
                        && (prior.pull_retries..=1).contains(&entry.pull_retries)
                        && (prior.remove_retries..=1).contains(&entry.remove_retries)
                        && entry.removed == (line["op"] == "end")
                        && (!entry.removed || prior.judgment_sha256.is_some())
                        && (!entry.retained
                            || (prior.inventory.is_some()
                                && prior.receipt.is_some()
                                && entry.judgment_sha256.is_some()
                                && entry.pull_retries == prior.pull_retries
                                && entry.remove_retries == 0))
                }
                _ => false,
            };
            if !valid_test(&entry.attempt.test) || !valid {
                return Err(invalid("invalid paint journal transition"));
            }
            entries.insert(entry.attempt.test.clone(), entry);
        }
    }
    Ok(entries)
}

fn valid_test(test: &str) -> bool {
    !test.is_empty()
        && test
            .bytes()
            .all(|byte| byte.is_ascii_alphanumeric() || matches!(byte, b'-' | b'_'))
}

pub(crate) fn evidence_path(journal: &Path, test: &str, name: &str) -> std::path::PathBuf {
    let parent = journal.parent().expect("journal parent");
    let run = if parent.ends_with("logs") {
        parent.parent().expect("run directory").to_owned()
    } else {
        parent
            .parent()
            .expect("jobs directory")
            .with_file_name("runs")
            .join(parent.file_name().expect("job ID"))
    };
    run.join("evidence").join("tests").join(test).join("paint").join(name)
}

pub(crate) fn evidence(journal: &Path) -> io::Result<Vec<crate::result::Evidence>> {
    let mut evidence = Vec::new();
    for test in entries(journal)?.into_keys() {
        for name in [
            "stdout.log",
            "stderr.log",
            "result.frames",
            "judgment.json",
            "infra.json",
            "readback.json",
        ] {
            let path = evidence_path(journal, &test, name);
            if path.try_exists()? {
                evidence.push(crate::result::Evidence {
                    path: format!("evidence/tests/{test}/paint/{name}"),
                    sha256: crate::sha256_file(&path)?,
                    bytes: path.metadata()?.len(),
                    kind: "log".into(),
                });
            }
        }
    }
    Ok(evidence)
}

fn verified_judgment(journal: &Path, entry: &Entry) -> io::Result<bool> {
    let (Some(digest), Some(receipt), Some(inventory)) = (&entry.judgment_sha256, &entry.receipt, &entry.inventory)
    else {
        return Ok(false);
    };
    let frame_receipt = match inventory {
        Inventory::Present(receipt) => receipt.as_ref(),
        Inventory::Absent => None,
    };
    for (name, proof) in [
        ("stdout.log", receipt.stdout.as_ref()),
        ("stderr.log", receipt.stderr.as_ref()),
        ("result.frames", frame_receipt),
    ] {
        verified_file(&evidence_path(journal, &entry.attempt.test, name), proof)?;
    }
    let bytes = std::fs::read(evidence_path(journal, &entry.attempt.test, "judgment.json"))?;
    let judgment: Value = serde_json::from_slice(&bytes)?;
    Ok(judgment["cleanup_allowed"] == true && crate::sha256(bytes.as_slice())? == *digest)
}

pub(crate) fn disposition(path: &Path) -> io::Result<Disposition> {
    let entries = entries(path)?;
    if entries.is_empty() {
        return Ok(Disposition::None);
    }
    let mut disposition = Disposition::Removed;
    for entry in entries.values() {
        if entry.retained && verified_failed_digest(path, entry)?.is_some() {
            disposition = Disposition::Retained;
        } else if !entry.removed || !verified_judgment(path, entry)? {
            return Ok(Disposition::Unresolved);
        }
    }
    Ok(disposition)
}

fn record(path: &Path, op: &str, entry: &Entry) -> io::Result<()> {
    let mut line = json!({"step":"paint", "op":op, "ts":crate::state::utc_now(), "paint":entry});
    if op == "start" {
        line["argv"] = json!(entry.attempt.argv());
        line["prelaunch_inventory"] = json!(Inventory::Absent);
    }
    append(path, &line)
}

fn guard(runner: &mut dyn Runner, attempt: &Attempt) -> io::Result<()> {
    if runner.now_ms() >= attempt.deadline_ms || runner.custody(attempt)? != attempt.custody {
        return Err(invalid("paint deadline or custody changed"));
    }
    if runner.now_ms() >= attempt.deadline_ms {
        return Err(invalid("paint deadline expired during custody check"));
    }
    Ok(())
}

#[derive(Debug)]
pub struct DispatchOutcome {
    pub qualification_exit_code: u8,
    pub launched: bool,
}

pub(crate) fn dispatch(
    state: &State,
    journal: &Path,
    mut attempt: Attempt,
    runner: &mut dyn Runner,
) -> io::Result<DispatchOutcome> {
    let old = entries(journal)?;
    if old.contains_key(&attempt.test) || disposition(journal)? == Disposition::Unresolved {
        return Err(invalid("paint already started or unresolved"));
    }
    if !valid_test(&attempt.test)
        || attempt.custody.lease.is_empty()
        || attempt.custody.child.is_empty()
        || attempt.image.is_empty()
        || attempt.output.is_empty()
        || attempt.image_sha256.len() != 64
        || !attempt.image_sha256.bytes().all(|byte| byte.is_ascii_hexdigit())
        || !(1..=60_000).contains(&attempt.budget_ms)
        || !(1..=120_000).contains(&attempt.watchdog_ms)
        || attempt.watchdog_ms > attempt.deadline_ms.saturating_sub(runner.now_ms())
    {
        return Err(invalid("invalid paint dispatch binding"));
    }
    guard(runner, &attempt)?;
    runner.validate(&mut attempt)?;
    guard(runner, &attempt)?;
    if runner.inventory(&attempt)? != Inventory::Absent {
        return Err(invalid("paint output already exists"));
    }
    if attempt.watchdog_ms > attempt.deadline_ms.saturating_sub(runner.now_ms()) {
        return Err(invalid("paint watchdog exceeds remaining deadline"));
    }
    let mut entry = Entry {
        attempt,
        inventory: None,
        receipt: None,
        pull_retries: 0,
        remove_retries: 0,
        judgment_sha256: None,
        removed: false,
        retained: false,
    };
    record(journal, "start", &entry)?;
    guard(runner, &entry.attempt)?;
    let result = execute(state, journal, &mut entry, runner);
    if let Err(error) = &result {
        state.json(
            evidence_path(journal, &entry.attempt.test, "infra.json"),
            &json!({"error":error.to_string()}),
        )?;
    }
    result
}

fn execute(state: &State, journal: &Path, entry: &mut Entry, runner: &mut dyn Runner) -> io::Result<DispatchOutcome> {
    let receipt = runner.exec(&entry.attempt, &mut |stream, bytes| {
        let name = match stream {
            1 => "stdout.log",
            2 => "stderr.log",
            _ => return Err(invalid("unexpected paint stream")),
        };
        // The adapter publishes a cumulative snapshot of each bounded stream.
        state.write(evidence_path(journal, &entry.attempt.test, name), bytes)
    })?;
    let launched = receipt.launched;
    entry.receipt = Some(receipt);
    record(journal, "retry", entry)?;
    guard(runner, &entry.attempt)?;
    entry.inventory = Some(runner.inventory(&entry.attempt)?);
    record(journal, "retry", entry)?;
    Ok(DispatchOutcome {
        qualification_exit_code: judge(state, journal, entry, runner, false)?,
        launched,
    })
}

fn verified_file(path: &Path, receipt: Option<&FileReceipt>) -> io::Result<bool> {
    match (receipt, std::fs::read(path)) {
        (Some(receipt), Ok(bytes)) if receipt.verifies(&bytes)? => Ok(true),
        (None, Err(error)) if error.kind() == io::ErrorKind::NotFound => Ok(false),
        _ => Err(invalid("unverified paint evidence")),
    }
}

fn frames(
    state: &State,
    journal: &Path,
    entry: &mut Entry,
    runner: &mut dyn Runner,
    recovering: bool,
) -> io::Result<Option<Vec<u8>>> {
    let Some(Inventory::Present(Some(receipt))) = entry.inventory.clone() else {
        return Ok(None);
    };
    let path = evidence_path(journal, &entry.attempt.test, "result.frames");
    match std::fs::read(&path) {
        Ok(bytes) if receipt.verifies(&bytes)? => return Ok(Some(bytes)),
        Ok(_) => return Err(invalid("published paint frames changed")),
        Err(error) if error.kind() == io::ErrorKind::NotFound => {}
        Err(error) => return Err(error),
    }
    guard(runner, &entry.attempt)?;
    let bytes = if recovering {
        retry_pull(journal, entry, runner, &receipt)?
    } else {
        match runner.pull_frames(&entry.attempt, &receipt) {
            Ok(bytes) => bytes,
            Err(error) if matches!(error.kind(), io::ErrorKind::Interrupted | io::ErrorKind::UnexpectedEof) => {
                retry_pull(journal, entry, runner, &receipt)?
            }
            Err(error) => return Err(error),
        }
    };
    if !receipt.verifies(&bytes)? {
        return Err(invalid("paint frames digest or length changed"));
    }
    state.write(path, &bytes)?;
    Ok(Some(bytes))
}

fn retry_pull(
    journal: &Path,
    entry: &mut Entry,
    runner: &mut dyn Runner,
    receipt: &FileReceipt,
) -> io::Result<Vec<u8>> {
    guard(runner, &entry.attempt)?;
    if entry.pull_retries != 0 || Some(runner.inventory(&entry.attempt)?) != entry.inventory {
        return Err(invalid("paint pull retry exhausted or inventory changed"));
    }
    entry.pull_retries += 1;
    record(journal, "retry", entry)?;
    guard(runner, &entry.attempt)?;
    runner.pull_frames(&entry.attempt, receipt)
}

fn judge(
    state: &State,
    journal: &Path,
    entry: &mut Entry,
    runner: &mut dyn Runner,
    recovering: bool,
) -> io::Result<u8> {
    let receipt = entry
        .receipt
        .as_ref()
        .ok_or_else(|| invalid("missing paint terminal receipt"))?;
    if !matches!(receipt.task_result, 0 | 1) {
        return Err(invalid("unconfirmed paint action"));
    }
    let frames = frames(state, journal, entry, runner, recovering)?;
    // Check custody before leaving a published judgment that offline recovery can trust.
    guard(runner, &entry.attempt)?;
    let judgment = replay_judgment(journal, entry, frames.as_deref())?;
    let bytes = serde_json::to_vec(&judgment)?;
    state.write(evidence_path(journal, &entry.attempt.test, "judgment.json"), &bytes)?;
    if judgment.cleanup_allowed {
        entry.judgment_sha256 = Some(crate::sha256(bytes.as_slice())?);
        record(journal, "retry", entry)?;
        remove(journal, entry, runner, false)?;
    } else if let Some(digest) = verified_failed_digest(journal, entry)? {
        retain(journal, entry, digest)?;
    }
    Ok(judgment.qualification_exit_code)
}

fn replay_judgment(journal: &Path, entry: &Entry, frames: Option<&[u8]>) -> io::Result<ProbeJudgment> {
    let receipt = entry
        .receipt
        .as_ref()
        .ok_or_else(|| invalid("missing paint terminal receipt"))?;
    let stream = |name, proof| verified_file(&evidence_path(journal, &entry.attempt.test, name), proof);
    judge_probe(
        receipt.task_result,
        ProbeStatus {
            launched: receipt.launched,
            process_status: receipt.exit_code,
            watchdog_expired: receipt.watchdog_expired,
            probe_error: receipt.worker_error,
            identity_matches: receipt.image_sha256.as_deref() == Some(&entry.attempt.image_sha256),
        },
        ProbeOutput {
            frames,
            stdout_present: stream("stdout.log", receipt.stdout.as_ref())?,
            stderr_present: stream("stderr.log", receipt.stderr.as_ref())?,
        },
    )
}

fn verified_failed_digest(journal: &Path, entry: &Entry) -> io::Result<Option<String>> {
    if entry.remove_retries != 0 {
        return Ok(None);
    }
    let Some(Receipt {
        task_result: 0,
        launched: true,
        ..
    }) = &entry.receipt
    else {
        return Ok(None);
    };
    let Some(Inventory::Present(Some(proof))) = &entry.inventory else {
        return Ok(None);
    };
    let frames = std::fs::read(evidence_path(journal, &entry.attempt.test, "result.frames"))?;
    if !proof.verifies(&frames)? {
        return Err(invalid("unverified paint frames"));
    }
    let judgment = replay_judgment(journal, entry, Some(&frames))?;
    if judgment.cleanup_allowed || judgment.retention_reason.is_some() {
        return Ok(None);
    }
    let bytes = std::fs::read(evidence_path(journal, &entry.attempt.test, "judgment.json"))?;
    if bytes != serde_json::to_vec(&judgment)? {
        return Err(invalid("published paint judgment differs from replay"));
    }
    let digest = crate::sha256(bytes.as_slice())?;
    if entry
        .judgment_sha256
        .as_ref()
        .is_some_and(|expected| expected != &digest)
    {
        return Err(invalid("unverified paint judgment digest"));
    }
    Ok(Some(digest))
}

fn retain(journal: &Path, entry: &mut Entry, digest: String) -> io::Result<()> {
    entry.retained = true;
    entry.judgment_sha256 = Some(digest);
    record(journal, "retained", entry)
}

fn remove(journal: &Path, entry: &mut Entry, runner: &mut dyn Runner, recovering: bool) -> io::Result<()> {
    if entry.inventory.is_none() || !verified_judgment(journal, entry)? {
        return Err(invalid("paint cleanup intent has no verified judgment"));
    }
    guard(runner, &entry.attempt)?;
    let observed = runner.inventory(&entry.attempt)?;
    guard(runner, &entry.attempt)?;
    if observed != Inventory::Absent || !recovering {
        if Some(observed) != entry.inventory || entry.remove_retries != 0 {
            return Err(invalid("paint removal retry exhausted or inventory changed"));
        }
        if &Inventory::Absent != entry.inventory.as_ref().expect("verified cleanup intent has inventory") {
            if recovering {
                entry.remove_retries += 1;
                record(journal, "retry", entry)?;
            }
            runner.remove(&entry.attempt)?;
            guard(runner, &entry.attempt)?;
            if runner.inventory(&entry.attempt)? != Inventory::Absent {
                return Err(invalid("paint removal did not confirm absence"));
            }
        }
    }
    guard(runner, &entry.attempt)?;
    entry.removed = true;
    record(journal, "end", entry)
}

pub(crate) fn recover(
    state: &State,
    journal: &Path,
    slot: &str,
    job: &str,
    reconnect: Option<&Reconnect>,
) -> io::Result<()> {
    for mut entry in entries(journal)?
        .into_values()
        .filter(|entry| !entry.removed && !entry.retained)
    {
        if entry.attempt.custody.slot != slot
            || entry.inventory.is_none()
            || (entry.attempt.wire.is_some() && entry.attempt.custody.lease != job)
        {
            return Err(invalid("paint recovery lacks bound inventory or slot"));
        }
        let result = (|| {
            let judgment = evidence_path(journal, &entry.attempt.test, "judgment.json");
            // Pre-retained versions published the failed judgment without recording its digest.
            // Reverify the local evidence under the owning slot lease without contacting the guest.
            if entry.judgment_sha256.is_none() && judgment.try_exists()? {
                if entry.attempt.custody.lease != job || entry.attempt.custody.child != format!("child/rounds/{slot}") {
                    return Err(invalid("paint judgment has no bound custody"));
                }
                let digest = verified_failed_digest(journal, &entry)?
                    .ok_or_else(|| invalid("paint judgment has no verified disposition"))?;
                return retain(journal, &mut entry, digest);
            }
            let reconnect = reconnect.ok_or_else(|| invalid("paint recovery needs a guest connection"))?;
            let mut runner = reconnect(&entry.attempt)?;
            if entry.judgment_sha256.is_some() {
                remove(journal, &mut entry, runner.as_mut(), true)?;
            } else {
                guard(runner.as_mut(), &entry.attempt)?;
                if Some(runner.inventory(&entry.attempt)?) != entry.inventory {
                    return Err(invalid("paint recovery inventory changed"));
                }
                judge(state, journal, &mut entry, runner.as_mut(), true)?;
            }
            Ok::<_, io::Error>(())
        })();
        if let Err(error) = result {
            if entry.attempt.wire.is_some() {
                state.json(
                    evidence_path(journal, &entry.attempt.test, "readback.json"),
                    &json!({"error":error.to_string()}),
                )?;
            }
            return Err(error);
        }
    }
    Ok(())
}
