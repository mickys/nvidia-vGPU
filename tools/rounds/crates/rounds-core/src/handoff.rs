//! Queue handoffs and tree-bound reviews stored in the workspace.
pub mod merge;

use crate::result::{Caller, Document, Role, Status, job_id_kind};
use crate::state::{Event, Op, State, utc_now};
use crate::work::{Error, git_text, git_with_input, parse_card};
use serde::{Deserialize, Serialize, de::DeserializeOwned};
use std::collections::BTreeSet;
use std::fs::{self, File};
use std::io::{self, Read};
use std::path::{Path, PathBuf};
use std::process::Stdio;
use std::time::Duration;

const MIRROR: &str = "mirror/vgpu-drivers.git";
const QUEUE: &str = "state/queue-refs";
const WAIT: Duration = Duration::from_secs(300);

type Result<T> = std::result::Result<T, Error>;

#[derive(Clone, Copy, Debug, Deserialize, Eq, PartialEq, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum Lifecycle {
    Submitting,
    Gated,
    Merging,
    Merged,
    Returned,
    Withdrawn,
}

#[derive(Debug, Deserialize, Serialize)]
pub struct Entry {
    schema: String,
    #[serde(rename = "ref")]
    pub reference: String,
    pub card: u32,
    n: u32,
    pub commit: String,
    pub tree: String,
    pub base_commit: String,
    submitter: String,
    pub state: Lifecycle,
    state_reason: Option<String>,
    pub gate_job: String,
    pub reviews: Vec<String>,
    pub native_jobs: Vec<String>,
    pub merge_job: Option<String>,
}

#[derive(Clone, Copy, Deserialize, Debug, Eq, PartialEq, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum Verdict {
    Accepted,
    Changes,
}

#[derive(Clone, Deserialize, Serialize)]
struct Reviewer {
    role: Role,
    agent: String,
}

#[derive(Clone, Deserialize, Serialize)]
pub struct Review {
    schema: String,
    pub review_id: String,
    tree: String,
    #[serde(rename = "ref")]
    reference: String,
    commit: String,
    patch_id: String,
    pub(crate) verdict: Verdict,
    reviewer: Reviewer,
    submitter: String,
    findings_sha256: String,
    findings: String,
    gate_job: String,
    native_jobs: Vec<String>,
    created_utc: String,
    carried_from: Option<String>,
}

pub(crate) fn oid(value: &str) -> bool {
    value.len() == 40 && value.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}

fn read<T: DeserializeOwned>(path: &Path) -> io::Result<T> {
    if !path.metadata()?.is_file() {
        return Err(io::Error::other("expected a regular record file"));
    }
    serde_json::from_reader(File::open(path)?).map_err(io::Error::other)
}

fn children(state: &State, directory: &Path) -> io::Result<Vec<PathBuf>> {
    let directory = state.path(directory)?;
    let entries = match fs::read_dir(directory) {
        Ok(entries) => entries,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(Vec::new()),
        Err(error) => return Err(error),
    };
    entries.map(|entry| Ok(entry?.path())).collect()
}

fn numbered_paths(state: &State, directory: &Path) -> io::Result<Vec<(u32, PathBuf)>> {
    let mut paths = Vec::new();
    for path in children(state, directory)? {
        if let Some(n) = path.file_stem().and_then(|s| s.to_str()).and_then(parse_card)
            && n <= 9999
            && path.extension().is_some_and(|ext| ext == "json")
        {
            paths.push((n, path));
        }
    }
    paths.sort_by_key(|(n, _)| *n);
    Ok(paths)
}

fn next(last: Option<u32>) -> Result<u32> {
    let n = last.unwrap_or(0) + 1;
    if n > 9999 {
        return Err(Error::new(2, "record number limit reached"));
    }
    Ok(n)
}

fn card_paths(state: &State, card: u32) -> io::Result<Vec<(u32, PathBuf)>> {
    numbered_paths(state, Path::new(&format!("{QUEUE}/{card}")))
}

fn queue_paths(state: &State) -> io::Result<Vec<(u32, u32, PathBuf)>> {
    let mut paths = Vec::new();
    for directory in children(state, Path::new(QUEUE))? {
        let Some(card) = directory.file_name().and_then(|s| s.to_str()).and_then(parse_card) else {
            continue;
        };
        paths.extend(
            numbered_paths(state, &directory)?
                .into_iter()
                .map(|(n, path)| (card, n, path)),
        );
    }
    paths.sort_by_key(|(card, n, _)| (*card, *n));
    Ok(paths)
}

fn read_entry(state: &State, path: &Path, card: u32, n: u32) -> io::Result<Entry> {
    let entry: Entry = read(&state.path(path)?)?;
    if entry.card != card
        || entry.n != n
        || entry.reference != format!("refs/queue/{card}/{n}")
        || !oid(&entry.tree)
        || !oid(&entry.commit)
        || !oid(&entry.base_commit)
        || entry.schema != "rounds.queue-ref/1"
    {
        return Err(io::Error::other("invalid queue record"));
    }
    Ok(entry)
}

fn read_review(state: &State, path: &Path, tree: &str, n: u32) -> io::Result<Review> {
    let review: Review = read(&state.path(path)?)?;
    if review.tree != tree || review.review_id != format!("{tree}/{n}") || review.schema != "rounds.review/1" {
        return Err(io::Error::other("invalid review record"));
    }
    Ok(review)
}

pub(crate) fn reviews(state: &State, tree: &str) -> io::Result<Vec<(u32, Review)>> {
    numbered_paths(state, Path::new(&format!("state/reviews/{tree}")))?
        .into_iter()
        .map(|(n, path)| Ok((n, read_review(state, &path, tree, n)?)))
        .collect()
}

pub(crate) fn state_attention(state: &State) -> io::Result<Vec<crate::job::Attention>> {
    use crate::job::Attention;
    let mut attention = Vec::new();
    for (card, n, path) in queue_paths(state)? {
        if let Err(error) = read_entry(state, &path, card, n) {
            attention.push(Attention::internal(
                "queue-ref",
                format!("refs/queue/{card}/{n}"),
                PathBuf::from(format!("{QUEUE}/{card}/{n}.json")),
                &error,
            ));
        }
    }
    for path in children(state, Path::new("state/reviews"))? {
        let Some(tree) = path.file_name().and_then(|name| name.to_str()).filter(|name| oid(name)) else {
            continue;
        };
        for (n, record) in numbered_paths(state, &path)? {
            if let Err(error) = read_review(state, &record, tree, n) {
                attention.push(Attention::internal(
                    "review",
                    format!("{tree}/{n}"),
                    PathBuf::from(format!("state/reviews/{tree}/{n}.json")),
                    &error,
                ));
            }
        }
    }
    Ok(attention)
}

#[derive(Clone)]
pub(crate) struct QueueHold {
    pub reference: String,
    pub card: u32,
    pub tree: String,
    pub jobs: BTreeSet<String>,
}

/// Retention holds of every queue entry that is neither merged nor withdrawn.
/// Any invalid queue or review record fails the read, so gc keeps everything.
pub(crate) fn live_queue_entries(state: &State) -> io::Result<Vec<QueueHold>> {
    let mut holds = Vec::new();
    for (card, n, path) in queue_paths(state)? {
        let entry = read_entry(state, &path, card, n)?;
        if matches!(entry.state, Lifecycle::Merged | Lifecycle::Withdrawn) {
            continue;
        }
        let mut jobs = BTreeSet::from([entry.gate_job]);
        jobs.extend(entry.native_jobs);
        jobs.extend(entry.merge_job);
        for (_, review) in reviews(state, &entry.tree)? {
            jobs.insert(review.gate_job);
            jobs.extend(review.native_jobs);
        }
        holds.push(QueueHold {
            reference: entry.reference,
            card: entry.card,
            tree: entry.tree,
            jobs,
        });
    }
    Ok(holds)
}

fn save(state: &State, entry: &Entry) -> io::Result<()> {
    state.json(format!("{QUEUE}/{}/{}.json", entry.card, entry.n), entry)
}

/// Attach a run to the exact queue ref used to submit it.
pub(crate) fn record_native_job(state: &State, result: &crate::result::Document) -> io::Result<()> {
    let Some(reference) = result.request["tree"]
        .as_str()
        .filter(|name| crate::work::valid_queue_ref(name))
    else {
        return Ok(());
    };
    let _mirror = state.lock("mirror", Duration::from_secs(300))?;
    // PT-16-3 replaced entries() with per-record reads; read only this ref's record.
    let mut entry = match lookup(state, reference) {
        Ok(entry) => entry,
        Err(error) if error.code == 2 => return Err(crate::state::invalid("run queue ref no longer exists")),
        Err(error) => return Err(io::Error::other(error.reason)),
    };
    if entry.tree != result.inputs.tree || Some(&entry.commit) != result.inputs.commit.as_ref() {
        return Err(crate::state::invalid("run queue ref changed"));
    }
    if !entry.native_jobs.contains(&result.job_id) {
        entry.native_jobs.push(result.job_id.clone());
        save(state, &entry)?;
    }
    Ok(())
}

fn ref_event(state: &State, kind: &str, reference: &str) -> Event {
    let mut event = Event::path(kind, reference, state.tmp());
    event.path = None;
    event.git_ref = Some(reference.into());
    event
}

fn ref_commit(mirror: &Path, reference: &str) -> Result<Option<String>> {
    let output = git_text(mirror, ["for-each-ref", "--format=%(refname) %(objectname)", reference])?;
    Ok(output
        .lines()
        .filter_map(|line| line.split_once(' '))
        .find_map(|(name, hash)| (name == reference).then(|| hash.to_owned())))
}

fn apply_review(entry: &mut Entry, review: &Review) {
    entry.reviews.push(review.review_id.clone());
    if review.verdict == Verdict::Changes {
        entry.state = Lifecycle::Returned;
        entry.state_reason = Some(format!("review {}", review.review_id));
    }
}

fn unlinked_reviews(state: &State, entry: &Entry) -> io::Result<Vec<Review>> {
    if !matches!(entry.state, Lifecycle::Gated | Lifecycle::Returned) {
        return Ok(Vec::new());
    }
    Ok(
        numbered_paths(state, Path::new(&format!("state/reviews/{}", entry.tree)))?
            .into_iter()
            .filter_map(|(n, path)| read_review(state, &path, &entry.tree, n).ok())
            .filter(|review| {
                review.reference == entry.reference
                    && review.commit == entry.commit
                    && !entry.reviews.contains(&review.review_id)
            })
            .collect(),
    )
}

pub(crate) fn recover(state: &State) -> Result<()> {
    merge::recover(state)?;
    for directory in [QUEUE, "state/reviews"] {
        for path in children(state, Path::new(directory))? {
            crate::job::clean_temps(state, &state.path(path)?)?;
        }
    }
    for (card, n, path) in queue_paths(state)? {
        let Ok(entry) = read_entry(state, &path, card, n) else {
            // Status reports malformed records independently of recovery.
            continue;
        };
        if !matches!(entry.state, Lifecycle::Submitting | Lifecycle::Merging)
            && unlinked_reviews(state, &entry)?.is_empty()
        {
            continue;
        }

        // Scheduler is already held. Re-read under mirror in case the writer
        // completed publication before releasing its lock.
        let _mirror = state.lock("mirror", WAIT)?;
        let Ok(mut entry) = read_entry(state, &path, card, n) else {
            continue;
        };
        if entry.state == Lifecycle::Submitting {
            let mirror = state.path(MIRROR)?;
            let published =
                mirror.try_exists()? && ref_commit(&mirror, &entry.reference)?.as_ref() == Some(&entry.commit);
            let mut event = ref_event(state, "queue-ref", &entry.reference);
            let mut ledger = state.ledger()?;
            let op = if published { Op::Created } else { Op::Failed };
            if !ledger.current(&event).is_some_and(|event| event.op == op) {
                if published {
                    event.bytes = Some(0);
                }
                ledger.record(&mut event, op)?;
            }
            drop(ledger);
            if published {
                entry.state = Lifecycle::Gated;
            } else {
                entry.state = Lifecycle::Withdrawn;
                entry.state_reason = Some("interrupted-submit".into());
            }
            save(state, &entry)?;
        }
        if entry.state == Lifecycle::Merging
            && entry.merge_job.as_ref().is_none_or(|job| {
                crate::result::job_id_kind(job) != Some("merge")
                    || state
                        .path(format!("state/merge/{job}.json"))
                        .is_ok_and(|path| !path.exists())
            })
        {
            entry.state = Lifecycle::Gated;
            entry.merge_job = None;
            save(state, &entry)?;
        }
        for review in unlinked_reviews(state, &entry)? {
            apply_review(&mut entry, &review);
            save(state, &entry)?;
        }
    }
    Ok(())
}

#[derive(Serialize)]
pub struct Listing {
    schema: &'static str,
    pub refs: Vec<ListedRef>,
    exit_code: u8,
}

#[derive(Serialize)]
pub struct ListedRef {
    pub record: Entry,
    pub latest_review: Option<LatestReview>,
    pub native: Vec<NativeStatus>,
    pub merge_status: Option<Status>,
}

#[derive(Serialize)]
pub struct LatestReview {
    review_id: String,
    pub verdict: Verdict,
    reviewer_agent: String,
}

#[derive(Serialize)]
pub struct NativeStatus {
    job_id: String,
    pub status: Option<Status>,
}

pub fn list(state: &State, card: Option<u32>, all: bool) -> Result<Listing> {
    let mut refs = Vec::new();
    for (record_card, n, path) in queue_paths(state)? {
        if card.is_some_and(|card| card != record_card) {
            continue;
        }
        let Ok(record) = read_entry(state, &path, record_card, n) else {
            continue;
        };
        if !all && matches!(record.state, Lifecycle::Merged | Lifecycle::Withdrawn) {
            continue;
        }
        let latest_review = reviews(state, &record.tree)?.pop().map(|(_, review)| LatestReview {
            review_id: review.review_id,
            verdict: review.verdict,
            reviewer_agent: review.reviewer.agent,
        });
        let native = record
            .native_jobs
            .iter()
            .map(|job| {
                Ok(NativeStatus {
                    job_id: job.clone(),
                    status: result_status(state, job, "run")?,
                })
            })
            .collect::<Result<_>>()?;
        let merge_status = match &record.merge_job {
            Some(job) => result_status(state, job, "merge")?,
            None => None,
        };
        refs.push(ListedRef {
            record,
            latest_review,
            native,
            merge_status,
        });
    }
    Ok(Listing {
        schema: "rounds.queue-refs/1",
        refs,
        exit_code: 0,
    })
}

fn result_status(state: &State, job: &str, kind: &str) -> Result<Option<Status>> {
    if job_id_kind(job) != Some(kind) {
        return Err(Error::new(70, "invalid job ID in queue record"));
    }
    let path = state.path(format!("runs/{job}/result.json"))?;
    let bytes = match fs::read(path) {
        Ok(bytes) => bytes,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(None),
        Err(error) => return Err(error.into()),
    };
    let result = Document::decode(&bytes)?;
    if result.job_id != job || result.kind.as_str() != kind {
        return Err(Error::new(70, "result does not match queue job"));
    }
    Ok(Some(result.status))
}

pub(crate) fn has_submission(state: &State, mirror: &Path, card: u32, tree: &str) -> Result<bool> {
    for (n, path) in card_paths(state, card)? {
        let Ok(entry) = read_entry(state, &path, card, n) else {
            continue;
        };
        if entry.tree == tree
            && !matches!(entry.state, Lifecycle::Submitting | Lifecycle::Withdrawn)
            && job_id_kind(&entry.gate_job) == Some("gate")
            && ref_commit(mirror, &entry.reference)?.as_ref() == Some(&entry.commit)
        {
            return Ok(true);
        }
    }
    Ok(false)
}

fn lookup(state: &State, reference: &str) -> Result<Entry> {
    let unknown = || Error::new(2, "unknown queue ref");
    let (card, n) = reference
        .strip_prefix("refs/queue/")
        .and_then(|suffix| suffix.split_once('/'))
        .and_then(|(card, n)| Some((parse_card(card)?, parse_card(n)?)))
        .filter(|(_, n)| *n <= 9999)
        .ok_or_else(unknown)?;
    let path = state.path(format!("{QUEUE}/{card}/{n}.json"))?;
    match read_entry(state, &path, card, n) {
        Ok(entry) => Ok(entry),
        Err(error) if error.kind() == io::ErrorKind::NotFound => Err(unknown()),
        Err(error) => Err(error.into()),
    }
}

pub fn show(state: &State, reference_or_tree: &str) -> Result<Vec<Review>> {
    let tree = if oid(reference_or_tree) {
        reference_or_tree.to_owned()
    } else {
        lookup(state, reference_or_tree)?.tree
    };
    Ok(reviews(state, &tree)?.into_iter().map(|(_, record)| record).collect())
}

fn patch_id(repo: &Path, parent: &str, commit: &str) -> Result<Option<String>> {
    patch_id_before(repo, parent, commit, crate::work::GitDeadline::default())
}

fn patch_id_before(
    repo: &Path,
    parent: &str,
    commit: &str,
    deadline: crate::work::GitDeadline,
) -> Result<Option<String>> {
    let diff = deadline.git(repo, ["diff", "--binary", parent, commit, "--"])?;
    let output = deadline.with_input(repo, ["patch-id", "--verbatim"], Some(diff))?;
    match String::from_utf8_lossy(&output).split_whitespace().next() {
        Some(id) if oid(id) => Ok(Some(id.into())),
        None => Ok(None),
        _ => Err(Error::new(70, "invalid patch ID")),
    }
}

pub fn review(state: &State, caller: &Caller, reference: &str, verdict: Verdict, findings: &Path) -> Result<String> {
    if !matches!(caller.role, Role::Reviewer | Role::Owner) {
        return Err(Error::new(2, "role may not record a review"));
    }
    let mut bytes = Vec::new();
    File::open(findings)?.take(65537).read_to_end(&mut bytes)?;
    if bytes.len() > 65536 {
        return Err(Error::new(2, "findings exceed 64 KiB"));
    }
    let findings = String::from_utf8(bytes).map_err(|_| Error::new(2, "findings must be UTF-8"))?;
    review_text(state, caller, reference, verdict, &findings)
}

pub fn review_text(
    state: &State,
    caller: &Caller,
    reference: &str,
    verdict: Verdict,
    findings: &str,
) -> Result<String> {
    if !matches!(caller.role, Role::Reviewer | Role::Owner) {
        return Err(Error::new(2, "role may not record a review"));
    }
    if findings.len() > 65536 {
        return Err(Error::new(2, "findings exceed 64 KiB"));
    }
    let digest = crate::sha256(findings.as_bytes())?;
    let findings = findings.to_owned();

    let _mirror = state.lock("mirror", WAIT)?;
    let mut entry = lookup(state, reference)?;
    if !matches!(entry.state, Lifecycle::Gated | Lifecycle::Returned) {
        return Err(Error::new(2, "queue ref cannot be reviewed in its current state"));
    }
    if caller.agent == entry.submitter {
        return Err(Error::new(2, "reviewer is the submitter"));
    }
    let mirror = state.path(MIRROR)?;
    if ref_commit(&mirror, reference)?.as_ref() != Some(&entry.commit) {
        return Err(Error::new(2, "queue ref differs from its recorded commit"));
    }
    let tree = git_text(&mirror, ["rev-parse", &format!("{}^{{tree}}", entry.commit)])?;
    if tree != entry.tree {
        return Err(Error::new(70, "queue commit differs from its recorded tree"));
    }
    let parent = git_text(&mirror, ["rev-parse", &format!("{}^", entry.commit)])?;
    if parent != entry.base_commit {
        return Err(Error::new(70, "queue commit differs from its recorded base"));
    }
    let patch_id = patch_id(&mirror, &parent, &entry.commit)?
        .ok_or_else(|| Error::new(70, "queue commit has no valid patch ID"))?;
    let n = next(reviews(state, &tree)?.last().map(|(n, _)| *n))?;
    let review_id = format!("{tree}/{n}");
    let review = Review {
        schema: "rounds.review/1".into(),
        review_id: review_id.clone(),
        tree,
        reference: reference.into(),
        commit: entry.commit.clone(),
        patch_id,
        verdict,
        reviewer: Reviewer {
            role: caller.role,
            agent: caller.agent.clone(),
        },
        submitter: entry.submitter.clone(),
        findings_sha256: digest,
        findings,
        gate_job: entry.gate_job.clone(),
        native_jobs: entry.native_jobs.clone(),
        created_utc: utc_now(),
        carried_from: None,
    };
    state.json(format!("state/reviews/{review_id}.json"), &review)?;
    crate::job::checkpoint("review-recorded");
    apply_review(&mut entry, &review);
    save(state, &entry)?;
    Ok(review_id)
}

#[derive(Serialize)]
pub struct Submitted {
    schema: &'static str,
    #[serde(rename = "ref")]
    pub reference: String,
    commit: String,
    tree: String,
    base_commit: String,
    gate_job: String,
}

pub enum Gated {
    Passed(String),
    Failed(String, u8),
}

pub fn submit(
    state: &State,
    caller: &Caller,
    path: &Path,
    title: &str,
    card: Option<u32>,
    gate: impl FnOnce(&str, &str, u32) -> Result<Gated>,
) -> Result<std::result::Result<Submitted, (String, u8)>> {
    if !matches!(
        caller.role,
        Role::Worker | Role::Fixer | Role::Coordinator | Role::Owner
    ) {
        return Err(Error::new(2, "role may not submit"));
    }
    if title.chars().count() > 100
        || title.contains(['\n', '\r'])
        || !title.contains(": ")
        || caller.agent.contains(['\n', '\r'])
    {
        return Err(Error::new(2, "submit requires a single-line Area: title and submitter"));
    }
    let (clone, base_commit) = crate::work::submission(state, caller, path)?;
    let card = card
        .or(clone.card)
        .ok_or_else(|| Error::new(70, "work clone has no card"))?;
    let path = clone.path.unwrap();
    let tree = git_text(&path, ["write-tree"])?;
    let base_tree = git_text(&path, ["rev-parse", &format!("{base_commit}^{{tree}}")])?;
    if tree == base_tree {
        return Err(Error::new(2, "nothing to submit (the index tree equals the base tree)"));
    }
    let (name, email) = crate::work::git_identity(state)?;
    let message = format!(
        "{title} (#{card})\n\nRounds-Card: {card}\nRounds-Base: {base_commit}\nRounds-Submitted-By: {}\n",
        caller.agent
    );
    let commit = String::from_utf8(git_with_input(
        &path,
        [
            "-c",
            &format!("user.name={name}"),
            "-c",
            &format!("user.email={email}"),
            "-c",
            "commit.gpgSign=false",
            "commit-tree",
            &tree,
            "-p",
            &base_commit,
            "-F",
            "-",
        ],
        Stdio::piped(),
        Some(message.into_bytes()),
    )?)
    .map_err(|error| Error::new(70, error.to_string()))?
    .trim()
    .to_owned();
    let mirror = state.path(MIRROR)?;
    {
        let lock = state.lock("mirror", WAIT)?;
        // Gate resolves its input in the mirror. Import the objects without
        // advertising a ref or changing FETCH_HEAD before the gate passes.
        git_with_input(
            &mirror,
            [
                "fetch".as_ref(),
                "--no-write-fetch-head".as_ref(),
                "--no-tags".as_ref(),
                "--".as_ref(),
                path.as_os_str(),
                commit.as_ref(),
            ],
            Stdio::from(lock.inherited_file()?),
            None,
        )?;
    }
    crate::job::checkpoint("submit-before-gate");
    let gate_job = match gate(&tree, &base_tree, card)? {
        Gated::Passed(job) => job,
        Gated::Failed(output, code) => return Ok(Err((output, code))),
    };
    crate::job::checkpoint("submit-after-gate");

    let lock = state.lock("mirror", WAIT)?;
    // A damaged record still reserves its number.
    let mut n = next(card_paths(state, card)?.last().map(|(n, _)| *n))?;
    let reference = loop {
        let reference = format!("refs/queue/{card}/{n}");
        if ref_commit(&mirror, &reference)?.is_none() {
            break reference;
        }
        n = next(Some(n))?;
    };
    let mut entry = Entry {
        schema: "rounds.queue-ref/1".into(),
        reference: reference.clone(),
        card,
        n,
        commit: commit.clone(),
        tree: tree.clone(),
        base_commit: base_commit.clone(),
        submitter: caller.agent.clone(),
        state: Lifecycle::Submitting,
        state_reason: None,
        gate_job: gate_job.clone(),
        reviews: Vec::new(),
        native_jobs: Vec::new(),
        merge_job: None,
    };
    save(state, &entry)?;
    crate::job::checkpoint("submit-state-written");
    let mut event = ref_event(state, "queue-ref", &reference);
    state.ledger()?.record(&mut event, Op::Intent)?;
    crate::job::checkpoint("submit-intent");
    publish_ref(&lock, &path, &mirror, &commit, &reference)?;
    crate::job::checkpoint("submit-ref-written");
    event.bytes = Some(0);
    state.ledger()?.record(&mut event, Op::Created)?;
    crate::job::checkpoint("submit-ref-ledgered");
    entry.state = Lifecycle::Gated;
    save(state, &entry)?;
    crate::job::checkpoint("submit-gated");
    Ok(Ok(Submitted {
        schema: "rounds.submit/1",
        reference,
        commit,
        tree,
        base_commit,
        gate_job,
    }))
}

fn publish_ref(
    lock: &crate::state::StateLock,
    path: &Path,
    mirror: &Path,
    commit: &str,
    reference: &str,
) -> Result<()> {
    let destination = format!("{commit}:{reference}");
    let lease = format!("--force-with-lease={reference}:");
    // The Git subprocess inherits the mirror lock through its unused stdin.
    // Recovery waits even if the submitting process dies during the push.
    git_with_input(
        path,
        [
            "push".as_ref(),
            lease.as_ref(),
            "--".as_ref(),
            mirror.as_os_str(),
            destination.as_ref(),
        ],
        Stdio::from(lock.inherited_file()?),
        None,
    )?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::work::git;
    use std::process::Command;
    use std::time::Instant;

    const JOB: &str = "gate-20261204T020500Z-12345678";
    const REF: &str = "refs/queue/458/1";

    fn caller(role: Role, agent: &str) -> Caller {
        Caller {
            role,
            agent: agent.into(),
            card: None,
        }
    }

    fn submit_fixture(state: &State, path: &Path) -> Submitted {
        submit(
            state,
            &caller(Role::Worker, "builder"),
            path,
            "Tools: queue fixture",
            None,
            |_, _, _| Ok(Gated::Passed(JOB.into())),
        )
        .unwrap()
        .unwrap()
    }

    #[test]
    fn queue_child() {
        let Some(root) = std::env::var_os("ROUNDS_TEST_QUEUE_ROOT") else {
            return;
        };
        let state = State::open(Path::new(&root)).unwrap();
        if std::env::var("ROUNDS_TEST_CHECKPOINT").as_deref() == Ok("review-recorded") {
            review(
                &state,
                &caller(Role::Reviewer, "reviewer"),
                REF,
                Verdict::Changes,
                &Path::new(&root).join("findings.md"),
            )
            .unwrap();
        } else {
            submit_fixture(&state, &state.path("work/458-1").unwrap());
        }
    }

    fn killed_at(root: &Path, checkpoint: &str) {
        let marker = root.join("checkpoint");
        let mut child = Command::new(std::env::current_exe().unwrap())
            .args(["--exact", "handoff::tests::queue_child"])
            .env("ROUNDS_TEST_QUEUE_ROOT", root)
            .env("ROUNDS_TEST_CHECKPOINT", checkpoint)
            .env("ROUNDS_TEST_MARKER", &marker)
            .spawn()
            .unwrap();
        let start = Instant::now();
        while !marker.is_file() {
            assert!(child.try_wait().unwrap().is_none(), "child exited before {checkpoint}");
            if start.elapsed() >= Duration::from_secs(30) {
                child.kill().unwrap();
                child.wait().unwrap();
                panic!("timed out waiting for {checkpoint}");
            }
            std::thread::sleep(Duration::from_millis(10));
        }
        child.kill().unwrap();
        child.wait().unwrap();
    }

    fn fixture(root: &Path) -> (State, PathBuf) {
        let src = root.join("src");
        fs::create_dir_all(&src).unwrap();
        fs::create_dir(root.join("tmp")).unwrap();
        git(&src, ["init", "-b", "main"]).unwrap();
        git(&src, ["config", "user.email", "fixture@example.invalid"]).unwrap();
        git(&src, ["config", "user.name", "Fixture"]).unwrap();
        fs::write(src.join("source"), b"base\n").unwrap();
        git(&src, ["add", "source"]).unwrap();
        git(&src, ["commit", "-m", "Base"]).unwrap();
        let state = State::open(root).unwrap();
        let started = crate::work::start(&state, &caller(Role::Worker, "builder"), 458, None).unwrap();
        fs::write(started.path.join("source"), b"candidate\n").unwrap();
        git(&started.path, ["add", "source"]).unwrap();
        (state, started.path)
    }

    #[test]
    fn scheduler_recovers_submit_after_kill_at_each_publication_boundary() {
        for (checkpoint, expected) in [
            ("submit-before-gate", None),
            ("submit-after-gate", None),
            ("atomic-before-rename", None),
            ("atomic-after-rename", Some(Lifecycle::Withdrawn)),
            ("submit-state-written", Some(Lifecycle::Withdrawn)),
            ("submit-intent", Some(Lifecycle::Withdrawn)),
            ("submit-ref-written", Some(Lifecycle::Gated)),
            ("submit-ref-ledgered", Some(Lifecycle::Gated)),
            ("submit-gated", Some(Lifecycle::Gated)),
        ] {
            let root = std::env::temp_dir().join(format!("rounds-queue-{}-{checkpoint}", std::process::id()));
            let (_, work) = fixture(&root);
            killed_at(&root, checkpoint);
            let state = State::open(&root).unwrap();
            drop(state.scheduler().unwrap());
            let mirror = state.path(MIRROR).unwrap();
            let found = ref_commit(&mirror, REF).unwrap();
            // Read the file directly so list recovery cannot hide a scheduler regression.
            let record = state.path(format!("{QUEUE}/458/1.json")).unwrap();
            if let Some(expected) = expected {
                let entry: Entry = read(&record).unwrap();
                assert_eq!(entry.state, expected, "{checkpoint}");
                if expected == Lifecycle::Gated {
                    assert_eq!(found, Some(entry.commit));
                    assert_eq!(entry.gate_job, JOB);
                    let event = ref_event(&state, "queue-ref", REF);
                    assert_eq!(state.ledger().unwrap().current(&event).unwrap().op, Op::Created);
                } else {
                    assert_eq!(entry.state_reason.as_deref(), Some("interrupted-submit"));
                    assert!(found.is_none());
                }
            } else {
                assert!(!record.exists(), "{checkpoint}");
                assert!(found.is_none());
            }
            let expected_ref = if expected.is_some() { "refs/queue/458/2" } else { REF };
            assert_eq!(submit_fixture(&state, &work).reference, expected_ref);
            let before = state.ledger().unwrap().events().len();
            drop(state.scheduler().unwrap());
            assert_eq!(state.ledger().unwrap().events().len(), before);
            fs::remove_dir_all(&root).unwrap();
        }
    }

    #[test]
    fn queue_recovery_runs_once_per_scheduler_process() {
        let root = std::env::temp_dir().join(format!("rounds-queue-once-{}", std::process::id()));
        fixture(&root);
        let state = State::open(&root).unwrap();
        drop(state.scheduler().unwrap());
        killed_at(&root, "submit-intent");

        let record = state.path(format!("{QUEUE}/458/1.json")).unwrap();
        drop(state.scheduler().unwrap());
        assert_eq!(read::<Entry>(&record).unwrap().state, Lifecycle::Submitting);
        drop(State::open(&root).unwrap().scheduler().unwrap());
        assert_eq!(read::<Entry>(&record).unwrap().state, Lifecycle::Withdrawn);
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn scheduler_does_not_wait_for_mirror_when_queue_recovery_has_no_work() {
        let root = std::env::temp_dir().join(format!("rounds-queue-no-mirror-{}", std::process::id()));
        let (writer, work) = fixture(&root);
        submit_fixture(&writer, &work);
        let state = State::open(&root).unwrap();
        let mirror = writer.lock("mirror", WAIT).unwrap();
        let (send, receive) = std::sync::mpsc::channel();
        let thread = std::thread::spawn(move || {
            send.send(
                state
                    .scheduler()
                    .and_then(|scheduler| scheduler.listing(false))
                    .map(|_| ()),
            )
            .unwrap();
        });
        let result = receive.recv_timeout(Duration::from_secs(3));
        drop(mirror);
        thread.join().unwrap();
        result.expect("scheduler waited for mirror").unwrap();
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn submit_skips_an_existing_queue_ref_number() {
        let root = std::env::temp_dir().join(format!("rounds-queue-skip-ref-{}", std::process::id()));
        let (state, work) = fixture(&root);
        let mirror = state.path(MIRROR).unwrap();
        let original = git_text(&mirror, ["rev-parse", "main"]).unwrap();
        git(&mirror, ["update-ref", REF, &original]).unwrap();
        assert_eq!(submit_fixture(&state, &work).reference, "refs/queue/458/2");
        assert_eq!(ref_commit(&mirror, REF).unwrap(), Some(original));
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn publish_ref_cannot_overwrite_an_existing_queue_ref() {
        let root = std::env::temp_dir().join(format!("rounds-queue-lease-{}", std::process::id()));
        let (state, work) = fixture(&root);
        let submission = submit_fixture(&state, &work);
        let mirror = state.path(MIRROR).unwrap();
        let original = git_text(&mirror, ["rev-parse", "main"]).unwrap();
        // Simulate a competing writer creating the ref after allocation.
        git(&mirror, ["update-ref", REF, &original]).unwrap();
        let lock = state.lock("mirror", WAIT).unwrap();
        assert!(publish_ref(&lock, &work, &mirror, &submission.commit, REF).is_err());
        assert_eq!(ref_commit(&mirror, REF).unwrap(), Some(original));
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn scheduler_repairs_review_link_after_kill() {
        let root = std::env::temp_dir().join(format!("rounds-review-recovery-{}", std::process::id()));
        let (state, work) = fixture(&root);
        let submission = submit_fixture(&state, &work);
        fs::write(root.join("findings.md"), b"Changes needed.\n").unwrap();
        killed_at(&root, "review-recorded");
        let state = State::open(&root).unwrap();
        for _ in 0..2 {
            drop(state.scheduler().unwrap());
            let entry: Entry = read(&state.path(format!("{QUEUE}/458/1.json")).unwrap()).unwrap();
            assert_eq!(entry.state, Lifecycle::Returned);
            assert_eq!(entry.reviews, [format!("{}/1", submission.tree)]);
        }
        fs::remove_dir_all(root).unwrap();
    }
}
