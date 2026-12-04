//! Ledger-based retention. Board reads precede scheduler acquisition.

use crate::board::{Board, CardRead, PostRecord};
use crate::job::{self, JobRecord, read_json};
use crate::result::{Document, Pending};
use crate::state::{Event, Op, State, invalid};
use crate::work::Error;
use serde::Serialize;
use std::collections::{BTreeMap, BTreeSet};
use std::fs;
use std::io;
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant, SystemTime};

#[derive(Serialize)]
struct Observation {
    #[serde(flatten)]
    read: CardRead,
    #[serde(skip)]
    boundary: u64,
}

/// Reference inventories used by the planner.
/// Optional inventories enable collection only when their provider is available.
#[derive(Clone, Default)]
pub struct References {
    /// PT-34: job ID to cards on which its result was posted.
    pub posted: BTreeMap<String, BTreeSet<u32>>,
    pending_posts: BTreeSet<String>,
    /// D7-E1: current mirror main tree. Unknown main conservatively pins build results.
    pub main_tree: Option<String>,
    queue: Vec<crate::handoff::QueueHold>,
    /// PT-09/PT-25: complete artifact and reference-capture inventory and edges.
    pub objects: Option<Objects>,
    /// PT-07/config: digests pinned by configuration, artifacts or import jobs.
    pub toolchains: Option<BTreeSet<String>>,
    /// Work owner: ledger creation sequences whose clean state is protected
    /// against further edits for the lifetime of this collection.
    pub clean_work: BTreeSet<u64>,
}

#[derive(Clone, Default)]
pub struct Objects {
    incomplete_manifests: bool,
    snapshot_runs: BTreeSet<String>,
    legacy_artifacts_by_original_run: BTreeMap<String, String>,
    artifact_toolchains: BTreeMap<String, String>,
    unknown_artifact_runs: BTreeSet<String>,
    unknown_capture_runs: BTreeSet<String>,
    hold_captures: bool,
    pub artifacts_by_run: BTreeMap<String, BTreeSet<String>>,
    pub captures_by_run: BTreeMap<String, BTreeSet<String>>,
    pub artifacts_by_live_snapshot: BTreeSet<String>,
    pub main_artifacts: BTreeSet<String>,
}

#[derive(Serialize)]
pub struct Removal {
    #[serde(flatten)]
    entry: Event,
    pub reason: &'static str,
    #[serde(skip)]
    legacy_artifact: Option<String>,
}

impl Removal {
    pub fn target(&self) -> &str {
        self.entry
            .git_ref
            .as_deref()
            .or_else(|| self.entry.path.as_ref().and_then(|path| path.to_str()))
            .unwrap_or(&self.entry.id)
    }
}

#[derive(Default)]
pub(crate) struct ToolchainImports {
    cards: BTreeMap<String, BTreeMap<u32, u64>>,
    legacy: BTreeSet<String>,
}

impl ToolchainImports {
    pub(crate) fn observe(&mut self, entry: &Event) {
        if entry.kind != "toolchain" || !digest(&entry.id) {
            return;
        }
        match entry.op {
            Op::Created => {
                if let Some(card) = entry.card {
                    self.cards.entry(entry.id.clone()).or_default().insert(card, entry.seq);
                } else if entry.owner.is_none() {
                    // New cardless imports still record the importing agent.
                    self.legacy.insert(entry.id.clone());
                }
            }
            Op::Removed => {
                self.cards.remove(&entry.id);
                self.legacy.remove(&entry.id);
            }
            _ => {}
        }
    }

    pub(crate) fn missing_provenance(&self, entry: &Event) -> bool {
        entry.kind == "toolchain" && entry.op == Op::Created && self.legacy.contains(&entry.id)
    }
}

struct Inventory {
    latest: BTreeMap<(String, String), Event>,
    jobs: BTreeMap<String, (u64, Pending)>,
    boundaries: BTreeMap<u32, u64>,
    toolchain_imports: ToolchainImports,
}

impl Inventory {
    fn read(state: &State) -> io::Result<Self> {
        let mut inventory = Self {
            latest: BTreeMap::new(),
            jobs: BTreeMap::new(),
            boundaries: BTreeMap::new(),
            toolchain_imports: ToolchainImports::default(),
        };
        for mut entry in state.ledger_snapshot()? {
            inventory.toolchain_imports.observe(&entry);
            if entry.kind == "job"
                && entry.op == Op::Intent
                && let Some(spec) = entry.spec.take()
            {
                inventory
                    .jobs
                    .insert(entry.id.clone(), (entry.seq, serde_json::from_value(spec)?));
            }
            if entry.op == Op::CardDone {
                let Some(card) = entry.card else {
                    return Err(invalid("card-done ledger entry lacks a card"));
                };
                let previous = inventory.boundaries.entry(card).or_default();
                *previous = (*previous).max(entry.boundary);
            }
            inventory.latest.insert((entry.kind.clone(), entry.id.clone()), entry);
        }
        for entry in inventory
            .latest
            .values_mut()
            .filter(|entry| entry.kind == "run" && entry.op == Op::Created)
        {
            if !inventory.jobs.contains_key(&entry.id) {
                let path = run_path(state, entry)?;
                entry.card = read_json::<Document>(&state.path(path.join("result.json"))?)?
                    .and_then(|result| result.caller.card)
                    .or(entry.card);
            }
        }
        Ok(inventory)
    }

    fn queue_seq(&self, queue: &crate::handoff::QueueHold) -> Option<u64> {
        self.latest
            .get(&("queue-ref".into(), queue.reference.clone()))
            .filter(|entry| entry.op == Op::Created)
            .map(|entry| entry.seq)
    }

    fn cards(&self, entry: &Event, refs: &References) -> Vec<(u32, u64)> {
        if entry.kind == "toolchain" {
            return self
                .toolchain_imports
                .cards
                .get(&entry.id)
                .into_iter()
                .flatten()
                .map(|(&card, &seq)| (card, seq))
                .collect();
        }
        let job = (entry.kind == "run").then(|| self.jobs.get(&entry.id)).flatten();
        let seq = job.map_or(entry.seq, |(seq, _)| *seq);
        let mut cards = entry.card.into_iter().map(|card| (card, seq)).collect::<Vec<_>>();
        if entry.kind == "queue-ref" {
            cards.extend(
                refs.queue
                    .iter()
                    .filter(|queue| queue.reference == entry.id)
                    .map(|queue| (queue.card, seq)),
            );
        }
        if entry.kind == "run" {
            cards.extend(job.and_then(|(_, job)| job.caller.card).map(|card| (card, seq)));
            cards.extend(
                refs.posted
                    .get(&entry.id)
                    .into_iter()
                    .flatten()
                    .map(|&card| (card, seq)),
            );
            for queue in &refs.queue {
                if queue.jobs.contains(&entry.id) {
                    cards.push((
                        queue.card,
                        self.queue_seq(queue).map_or(u64::MAX, |seq| seq.max(entry.seq)),
                    ));
                }
            }
        }
        cards
    }
}

fn read_posted_cards(state: &State, refs: &mut References) -> io::Result<()> {
    refs.pending_posts.clear();
    let now = SystemTime::now();
    let directory = state.path("state/posts")?;
    if !directory.try_exists()? {
        return Ok(());
    }
    for record in fs::read_dir(directory)? {
        let path = state.path(record?.path())?;
        if path.extension().is_none_or(|ext| ext != "json") {
            continue;
        }
        let Some(post) = read_json::<PostRecord>(&path)? else {
            continue;
        };
        if post.schema != "rounds.post/1"
            || job::job_id_kind(&post.job_id).is_none()
            || path.file_stem().and_then(|name| name.to_str()) != Some(&post.job_id)
            || post.card == 0
        {
            return Err(invalid("invalid result post record"));
        }
        if !post.is_complete() && !post.retry_expired(state, now)? {
            refs.pending_posts.insert(post.job_id.clone());
        }
        refs.posted.entry(post.job_id).or_default().insert(post.card);
    }
    Ok(())
}

fn read_board(state: &State, board: &impl Board, refs: &References) -> Result<Vec<Observation>, Error> {
    let inventory = Inventory::read(state)?;
    let cards = inventory
        .latest
        .values()
        .filter(|entry| {
            entry.op == Op::Created
                && matches!(
                    entry.kind.as_str(),
                    "run" | "artifact" | "reference" | "work" | "wip-ref" | "queue-ref" | "toolchain"
                )
        })
        .flat_map(|entry| inventory.cards(entry, refs).into_iter().map(|(card, _)| card))
        .chain(refs.queue.iter().map(|queue| queue.card))
        .collect::<BTreeSet<_>>();
    cards
        .into_iter()
        .map(|card| {
            let boundary = state.ledger_snapshot()?.last().map_or(0, |entry| entry.seq);
            let read = board.card_column(card).map_err(|error| {
                let (kind, detail) = error.detail();
                Error {
                    code: 4,
                    reason: format!("board read for card {card}: {detail}"),
                    detail: Some(crate::work::ErrorDetail::Board {
                        board_error: crate::work::BoardErrorDetail { card, kind, detail },
                    }),
                }
            })?;
            Ok(Observation { read, boundary })
        })
        .collect()
}

fn run_path(state: &State, entry: &Event) -> io::Result<std::path::PathBuf> {
    if job::job_id_kind(&entry.id).is_none() {
        return Err(invalid("invalid run ID in ledger"));
    }
    let expected = state.path(format!("runs/{}", entry.id))?;
    if entry.path.as_deref().map(|path| state.path(path)).transpose()?.as_ref() != Some(&expected) {
        return Err(invalid("run ledger path does not match its ID"));
    }
    Ok(expected)
}

// A dry run is advisory. On Linux, observe existing flock holders without
// touching lock files or contending with apply, builders or result posting.
#[derive(Default)]
struct BusyLocks(#[cfg(target_os = "linux")] BTreeSet<String>);

impl BusyLocks {
    fn read() -> io::Result<Self> {
        #[cfg(target_os = "linux")]
        {
            let locks = fs::read_to_string("/proc/locks")?;
            Ok(Self(
                locks
                    .lines()
                    .filter_map(|line| {
                        let mut fields = line.split_whitespace().skip(1);
                        (fields.next()? == "FLOCK").then_some(())?;
                        Some(fields.nth(3)?.to_owned())
                    })
                    .collect(),
            ))
        }
        #[cfg(not(target_os = "linux"))]
        Ok(Self::default())
    }

    fn contains(&self, state: &State, name: &str) -> io::Result<bool> {
        #[cfg(target_os = "linux")]
        {
            use std::os::unix::fs::MetadataExt;

            if self.0.is_empty() {
                return Ok(false);
            }
            let path = state.path(format!("state/locks/{name}.lock"))?;
            match fs::metadata(path) {
                Ok(metadata) => Ok(self.0.contains(&format!(
                    "{:02x}:{:02x}:{}",
                    libc::major(metadata.dev()),
                    libc::minor(metadata.dev()),
                    metadata.ino()
                ))),
                Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(false),
                Err(error) => Err(error),
            }
        }
        #[cfg(not(target_os = "linux"))]
        {
            let _ = (state, name);
            Ok(false)
        }
    }
}

#[derive(Default)]
struct ArtifactChecks {
    busy: Option<BusyLocks>,
    locks: Vec<crate::state::StateLock>,
}

impl ArtifactChecks {
    fn collectible(&mut self, state: &State, candidates: &[&Event]) -> io::Result<BTreeSet<String>> {
        let mut keys = BTreeSet::new();
        for entry in candidates {
            let name = format!("artifact-{}", entry.id);
            let lock = if let Some(busy) = &self.busy {
                if busy.contains(state, &name)? {
                    continue;
                }
                None
            } else {
                let Some(lock) = try_lock(state, &name)? else { continue };
                Some(lock)
            };
            if !artifact_is_held(state, &entry.id)? {
                keys.insert(entry.id.clone());
                self.locks.extend(lock);
            }
        }
        // A publisher may have changed an entry before GC secured its lock.
        // Resolve that skip before following the surviving results' references.
        if self.busy.is_none() && !keys.is_empty() {
            let latest = Inventory::read(state)?.latest;
            for entry in candidates {
                if !latest
                    .get(&(entry.kind.clone(), entry.id.clone()))
                    .is_some_and(|current| current.seq == entry.seq)
                {
                    keys.remove(&entry.id);
                }
            }
        }
        Ok(keys)
    }
}

fn plan(
    state: &State,
    inventory: &mut Inventory,
    reads: &[Observation],
    refs: &References,
    artifact_checks: &mut ArtifactChecks,
) -> io::Result<(Vec<Event>, Vec<Removal>)> {
    let mut done = Vec::new();
    for read in reads.iter().filter(|read| read.read.column == "done") {
        let previous = inventory.boundaries.get(&read.read.card).copied().unwrap_or(0);
        if read.boundary > previous
            && inventory.latest.values().any(|entry| {
                entry.op == Op::Created
                    && inventory
                        .cards(entry, refs)
                        .iter()
                        .any(|&(card, seq)| card == read.read.card && seq > previous && seq <= read.boundary)
            })
        {
            let mut event = Event::path("card", &read.read.card.to_string(), Path::new(""));
            event.path = None;
            event.card = Some(read.read.card);
            event.ts.clone_from(&read.read.read_utc);
            event.boundary = read.boundary;
            inventory.boundaries.insert(read.read.card, read.boundary);
            done.push(event);
        }
    }
    let held = |entry: &Event| {
        inventory
            .cards(entry, refs)
            .iter()
            .any(|(card, seq)| *seq > inventory.boundaries.get(card).copied().unwrap_or(0))
    };

    let mut removals = Vec::new();
    let mut kept_runs = BTreeSet::new();
    let mut kept_trees = BTreeSet::new();
    let mut legacy_inputs = BTreeMap::new();
    let mut unknown_tree = false;
    for entry in inventory
        .latest
        .values()
        .filter(|e| e.op == Op::Created && e.kind == "run")
    {
        let path = run_path(state, entry)?;
        let id = &entry.id;
        let result = read_json::<Document>(&state.path(path.join("result.json"))?)?;
        let open = state.path(format!("jobs/{id}"))?.try_exists()?
            || state.path(format!("state/queue/{id}.json"))?.try_exists()?;
        let build = result.as_ref().is_some_and(|doc| {
            doc.kind == "build" && refs.main_tree.as_ref().is_none_or(|tree| tree == &doc.inputs.tree)
        });
        let snapshot = refs
            .objects
            .as_ref()
            .is_some_and(|objects| objects.snapshot_runs.contains(id));
        if open || held(entry) || build || snapshot || refs.pending_posts.contains(id) || result.is_none() {
            kept_runs.insert(id.clone());
            if let Some(doc) = result {
                kept_trees.insert(doc.inputs.tree);
                kept_trees.extend(doc.inputs.base_tree);
            } else {
                unknown_tree = true;
            }
        } else {
            let legacy_artifact = refs
                .objects
                .as_ref()
                .and_then(|objects| objects.legacy_artifacts_by_original_run.get(id))
                .cloned();
            if let Some(doc) = result.filter(|_| legacy_artifact.is_some()) {
                legacy_inputs.insert(id, doc.inputs);
            }
            removals.push(Removal {
                entry: entry.clone(),
                reason: "no live run reference",
                legacy_artifact,
            });
        }
    }
    for queue in &refs.queue {
        if inventory
            .queue_seq(queue)
            .is_none_or(|seq| seq > inventory.boundaries.get(&queue.card).copied().unwrap_or(0))
        {
            kept_trees.insert(queue.tree.clone());
        }
    }

    let mut collectible_artifacts = BTreeSet::new();
    if let Some(objects) = &refs.objects
        && objects.unknown_artifact_runs.is_disjoint(&kept_runs)
    {
        let run_artifacts: BTreeSet<_> = kept_runs
            .iter()
            .filter_map(|id| objects.artifacts_by_run.get(id))
            .flatten()
            .collect();
        let candidates = inventory
            .latest
            .values()
            .filter(|entry| {
                entry.op == Op::Created
                    && entry.kind == "artifact"
                    && !held(entry)
                    && !objects.main_artifacts.contains(&entry.id)
                    && !objects.artifacts_by_live_snapshot.contains(&entry.id)
                    && !run_artifacts.contains(&entry.id)
            })
            .collect::<Vec<_>>();
        collectible_artifacts = artifact_checks.collectible(state, &candidates)?;
    }

    if let Some(objects) = &refs.objects {
        // Start with independently retained packages. Each original result can
        // then keep the other packages it used, including their provenance.
        loop {
            let previous = collectible_artifacts.len();
            removals.retain(|removal| {
                let id = &removal.entry.id;
                if let Some(key) = &removal.legacy_artifact
                    && !collectible_artifacts.contains(key.as_str())
                {
                    kept_runs.insert(id.clone());
                    if let Some(inputs) = legacy_inputs.remove(id) {
                        kept_trees.insert(inputs.tree);
                        kept_trees.extend(inputs.base_tree);
                    }
                    if let Some(keys) = objects.artifacts_by_run.get(id) {
                        for reference in keys {
                            collectible_artifacts.remove(reference.as_str());
                        }
                    }
                    return false;
                }
                true
            });
            if collectible_artifacts.len() == previous {
                break;
            }
        }
    }

    let removed_jobs = removals
        .iter()
        .map(|removal| removal.entry.id.clone())
        .collect::<BTreeSet<_>>();
    for entry in inventory
        .latest
        .values()
        .filter(|e| e.op == Op::Created && e.kind != "run")
    {
        if held(entry) || inventory.toolchain_imports.missing_provenance(entry) {
            continue;
        }
        let reason = match entry.kind.as_str() {
            "work" if entry.card.is_some() && refs.clean_work.contains(&entry.seq) => "Done card and clean work clone",
            "cache" => {
                let Some(path) = gate_path(state, entry)? else { continue };
                if !read_json::<GatePointer>(&path)?.is_some_and(|gate| removed_jobs.contains(&gate.job_id)) {
                    continue;
                }
                "gate result is being collected"
            }
            "artifact" if collectible_artifacts.contains(entry.id.as_str()) => "no live artifact reference",
            "reference"
                if refs.objects.as_ref().is_some_and(|objects| {
                    !objects.hold_captures
                        && objects.unknown_capture_runs.is_disjoint(&kept_runs)
                        && !kept_runs.iter().any(|id| {
                            objects
                                .captures_by_run
                                .get(id)
                                .is_some_and(|keys| keys.contains(&entry.id))
                        })
                }) =>
            {
                "no live capture reference"
            }
            "toolchain"
                if refs
                    .toolchains
                    .as_ref()
                    .is_some_and(|pinned| !pinned.contains(&entry.id)) =>
            {
                "no retained toolchain reference"
            }
            "wip-ref" if !unknown_tree => {
                let Some(tree) = wip_tree(entry) else { continue };
                if kept_trees.contains(tree) || ref_is_held(state, tree)? {
                    continue;
                }
                "no retained run names the WIP tree"
            }
            _ => continue,
        };
        if entry.kind == "toolchain" && !digest(&entry.id) {
            // The project-local Rust installation is named rust-<version>.
            continue;
        }
        if is_path_kind(&entry.kind) {
            checked_path(state, entry)?;
        }
        removals.push(Removal {
            entry: entry.clone(),
            reason,
            legacy_artifact: None,
        });
    }
    Ok((done, removals))
}

fn wip_tree(entry: &Event) -> Option<&str> {
    let (_, tree) = entry.git_ref.as_deref()?.strip_prefix("refs/wip/")?.split_once('/')?;
    Some(tree)
}

pub(crate) fn validate_wip_ref(event: &Event) -> io::Result<()> {
    let reference = event.git_ref.as_deref().ok_or_else(|| invalid("missing WIP ref"))?;
    if event.path.is_some() || !reference.starts_with("refs/wip/") || reference != event.id {
        return Err(invalid("WIP ref does not match its ledger kind and ID"));
    }
    crate::work::validate_ledger_ref(reference)
}

pub(crate) fn is_path_kind(kind: &str) -> bool {
    matches!(kind, "run" | "artifact" | "reference" | "toolchain" | "work" | "cache")
}

fn digest(id: &str) -> bool {
    id.len() == 64
        && id
            .bytes()
            .all(|byte| byte.is_ascii_digit() || (b'a'..=b'f').contains(&byte))
}

pub(crate) fn checked_path(state: &State, event: &Event) -> io::Result<PathBuf> {
    if event.git_ref.is_some() {
        return Err(invalid("gc path entry also names a Git ref"));
    }
    let id = &event.id;
    let prefix = match event.kind.as_str() {
        "run" => return run_path(state, event),
        "artifact" if digest(id) => "artifacts",
        "reference" if digest(id) => "artifacts/references",
        "toolchain" if digest(id) => "toolchain",
        // Defense in depth behind the exact ledger path check below.
        "work" if crate::work::valid_work_id(id) => "work",
        "cache" if digest(id) => "state/gate",
        _ => return Err(invalid(format!("invalid {} ID in gc ledger: {id}", event.kind))),
    };
    let path = state.path(event.path.as_ref().ok_or_else(|| invalid("missing gc path"))?)?;
    let name = if event.kind == "cache" {
        format!("{id}.json")
    } else {
        id.clone()
    };
    if path != state.path(prefix)?.join(name) || (event.kind == "cache" && path.is_dir()) {
        return Err(invalid("gc path does not match its ledger kind and ID"));
    }
    Ok(path)
}

pub(crate) fn toolchain_removed_path(state: &State, path: &Path) -> io::Result<PathBuf> {
    let name = path
        .file_name()
        .and_then(|name| name.to_str())
        .ok_or_else(|| invalid("invalid toolchain path"))?;
    state.path(path.with_file_name(format!(".removing-{name}")))
}

fn remove_path(state: &State, event: &mut Event) -> io::Result<()> {
    let path = checked_path(state, event)?;
    state.check_removal(&path)?;
    let bytes = job::directory_size(&path)?;
    {
        let mut ledger = state.ledger()?;
        if !ledger.current(event).is_some_and(|current| current.seq == event.seq) {
            return Ok(());
        }
        if event.op != Op::Removing {
            ledger.record(event, Op::Removing)?;
        }
    }
    job::checkpoint("gc-removing");
    state.remove(&path)?;
    job::checkpoint("gc-unlinked");
    event.bytes = Some(bytes);
    state.ledger()?.record_removed(event)?;
    job::checkpoint("gc-removed");
    Ok(())
}

#[derive(Serialize)]
pub struct MainMoved {
    pub before: String,
    pub after: Option<String>,
}

#[derive(Serialize)]
pub struct Report {
    pub removals: Vec<Removal>,
    pub main_moved: Option<MainMoved>,
}

#[cfg(test)]
fn collect(state: &State, board: &impl Board, refs: &References, apply: bool) -> Result<Vec<Removal>, Error> {
    Ok(collect_report(state, board, refs, None, apply)?.removals)
}

pub fn collect_live(state: &State, board: &impl Board, config: &Path, apply: bool) -> Result<Report, Error> {
    let refs = References {
        toolchains: live::configured_toolchains(state, config)?,
        ..References::default()
    };
    collect_report(state, board, &refs, Some(config), apply)
}

fn collect_report(
    state: &State,
    board: &impl Board,
    injected: &References,
    config: Option<&Path>,
    apply: bool,
) -> Result<Report, Error> {
    let main = crate::work::gc_main(state)?;
    let mut refs = injected.clone();
    if config.is_some() {
        refs.queue = crate::handoff::live_queue_entries(state)?;
        refs.clean_work = live::clean_work(state)?;
    }
    read_posted_cards(state, &mut refs)?;
    let reads = read_board(state, board, &refs)?;
    job::checkpoint("gc-board-read");
    let scheduler = apply.then(|| state.gc_scheduler()).transpose()?;
    job::checkpoint("gc-recovered");
    // Queue publication is protected by mirror. Use a nonblocking acquisition
    // under scheduler, as submit may already hold mirror.
    let mirror = if apply && config.is_some() {
        Some(try_lock(state, "mirror")?.ok_or_else(|| Error::new(4, "GC inventory: mirror is busy"))?)
    } else {
        None
    };
    if config.is_some() {
        refs.queue = crate::handoff::live_queue_entries(state)?;
    }
    read_posted_cards(state, &mut refs)?;
    let main_moved = if let Some((before, tree)) = main {
        let after = crate::work::gc_main_from_files(state)?;
        if after.as_deref() == Some(&before) {
            refs.main_tree = Some(tree);
            None
        } else {
            refs.main_tree = None;
            refs.objects = None;
            Some(MainMoved { before, after })
        }
    } else {
        None
    };
    let mut inventory = Inventory::read(state)?;
    if config.is_some() {
        refs.objects = Some(live::objects(state, &inventory, refs.main_tree.as_deref())?);
    }
    // Retain acquired locks through the removal phase. This makes the
    // package decisions used by the provenance closure stable during apply.
    let mut artifact_checks = ArtifactChecks {
        busy: (!apply).then(BusyLocks::read).transpose()?,
        ..ArtifactChecks::default()
    };
    let (done, mut removals) = plan(state, &mut inventory, &reads, &refs, &mut artifact_checks)?;
    if config.is_some() {
        let planned_artifacts = removals
            .iter()
            .filter(|item| item.entry.kind == "artifact")
            .map(|item| item.entry.id.as_str())
            .collect::<BTreeSet<_>>();
        let inputs = open_inputs(state, true)?;
        let pinned = live::artifact_toolchains(refs.objects.as_ref(), &planned_artifacts);
        let retained_toolchains =
            |id: &str| pinned.as_ref().is_none_or(|pins| pins.contains(id)) || toolchain_is_held(&inputs, id);
        removals.retain(|item| item.entry.kind != "toolchain" || !retained_toolchains(&item.entry.id));
    }
    let mut post_locks = Vec::new();
    let mut blocked_runs = BTreeSet::new();
    let mut after_posts = References::default();
    for removal in removals.iter().filter(|removal| removal.entry.kind == "run") {
        let id = &removal.entry.id;
        // Create the lock if needed to exclude the first post as well as a repost.
        let name = format!("post-{id}");
        let busy = if let Some(busy) = &artifact_checks.busy {
            busy.contains(state, &name)?
        } else {
            match try_lock(state, &name)? {
                Some(lock) => {
                    post_locks.push(lock);
                    false
                }
                None => true,
            }
        };
        if busy {
            blocked_runs.insert(id.clone());
        }
    }
    read_posted_cards(state, &mut after_posts)?;
    for removal in removals.iter().filter(|removal| removal.entry.kind == "run") {
        if after_posts.pending_posts.contains(&removal.entry.id) {
            blocked_runs.insert(removal.entry.id.clone());
        }
    }
    for (id, cards) in after_posts.posted {
        if refs.posted.get(&id).is_none_or(|before| !cards.is_subset(before)) {
            blocked_runs.insert(id);
        }
    }
    if !blocked_runs.is_empty() {
        removals.retain(|removal| match removal.entry.kind.as_str() {
            "run" => removal.legacy_artifact.is_none() && !blocked_runs.contains(&removal.entry.id),
            "artifact" | "reference" | "cache" | "wip-ref" | "toolchain" => false,
            _ => true,
        });
    }
    if !apply {
        return Ok(Report { removals, main_moved });
    }
    job::checkpoint("gc-planned");
    for read in reads {
        state.json(format!("state/cards/{}.json", read.read.card), &read)?;
        job::checkpoint("gc-card-cache");
    }
    for mut event in done {
        state.ledger()?.record(&mut event, Op::CardDone)?;
        job::checkpoint("gc-card-done");
    }
    // Remove a gate pointer before its run, so an interrupted apply will
    // rediscover the run even if the pointer removal had already completed.
    // If run removal is skipped or fails, the lost pointer is a cache miss.
    // Collect a legacy package before deleting its provenance. If its
    // collection is interrupted or skipped, the original result survives.
    removals.sort_by_key(|removal| match removal.entry.kind.as_str() {
        "cache" => 0,
        "run" if removal.legacy_artifact.is_none() => 1,
        "run" => 3,
        _ => 2,
    });
    for removal in &mut removals {
        let event = &mut removal.entry;
        if let Some(key) = &removal.legacy_artifact
            && state.path(format!("artifacts/{key}"))?.try_exists()?
        {
            continue;
        }
        if event.git_ref.is_none() && event.kind != "toolchain" && (config.is_none() || event.kind != "work") {
            remove_path(state, event)?;
        }
    }
    drop(artifact_checks);
    drop(post_locks);
    drop(mirror);
    drop(scheduler);
    if config.is_some() {
        live::finish_work(state, &mut removals)?;
    }
    job::checkpoint("gc-scheduler-released");
    include_deferred_removals(state, &mut removals)?;
    finish_refs(state, &mut removals)?;
    finish_toolchains_with_config(state, &mut removals, config)?;
    job::checkpoint("gc-mirror-maintained");
    removals.retain(|removal| removal.entry.op == Op::Removed);
    Ok(Report { removals, main_moved })
}

fn open_inputs(state: &State, include_queue: bool) -> io::Result<Vec<Option<crate::result::Inputs>>> {
    let inventory = Inventory::read(state)?;
    let mut inputs = Vec::new();
    for dir in if include_queue {
        &["jobs", "state/queue"][..]
    } else {
        &["jobs"][..]
    } {
        let directory = state.path(dir)?;
        if !directory.try_exists()? {
            continue;
        }
        for item in fs::read_dir(directory)? {
            let item = item?;
            let name = item.file_name();
            let Some(name) = name.to_str() else { continue };
            if *dir == "jobs" && item.file_type()?.is_dir() {
                let spec = |path: std::path::PathBuf| {
                    read_json::<JobRecord>(&path)
                        .ok()
                        .flatten()
                        .map(|record| record.spec.inputs)
                };
                inputs.push(
                    spec(state.path(item.path().join("job.json"))?)
                        .or_else(|| state.path(format!("runs/{name}/logs/job.json")).ok().and_then(spec))
                        .or_else(|| inventory.jobs.get(name).map(|(_, job)| job.inputs.clone())),
                );
            } else if *dir == "state/queue" && name.ends_with(".json") {
                inputs.push(
                    read_json::<Pending>(&state.path(item.path())?)
                        .ok()
                        .flatten()
                        .map(|job| job.inputs),
                );
            }
        }
    }
    Ok(inputs)
}

fn toolchain_is_held(inputs: &[Option<crate::result::Inputs>], digest: &str) -> bool {
    inputs.iter().any(|input| {
        input
            .as_ref()
            .is_none_or(|input| input.toolchain.is_empty() || input.toolchain == digest)
    })
}

fn try_lock(state: &State, name: &str) -> io::Result<Option<crate::state::StateLock>> {
    match state.lock(name, Duration::ZERO) {
        Ok(lock) => Ok(Some(lock)),
        Err(error) if error.kind() == io::ErrorKind::TimedOut => Ok(None),
        Err(error) => Err(error),
    }
}

fn artifact_is_held(state: &State, key: &str) -> io::Result<bool> {
    #[derive(serde::Deserialize)]
    struct ArtifactKeys {
        #[serde(default)]
        artifact_keys: Option<Vec<String>>,
    }
    let jobs = state.path("jobs")?;
    if !jobs.try_exists()? {
        return Ok(false);
    }
    for job in fs::read_dir(jobs)? {
        let job = job?;
        if job.file_type()?.is_dir() {
            let path = state.path(job.path().join("job.json"))?;
            match read_json::<ArtifactKeys>(&path) {
                Ok(Some(record))
                    if record
                        .artifact_keys
                        .as_ref()
                        .is_some_and(|keys| !keys.iter().any(|name| name == key)) => {}
                _ => return Ok(true),
            }
        }
    }
    Ok(false)
}

#[cfg(test)]
fn finish_toolchains(state: &State, removals: &mut [Removal]) -> io::Result<()> {
    finish_toolchains_with_config(state, removals, None)
}

fn finish_toolchains_with_config(state: &State, removals: &mut [Removal], config: Option<&Path>) -> io::Result<()> {
    if !removals.iter().any(|removal| removal.entry.kind == "toolchain") {
        return Ok(());
    }
    let scheduler = state.lock("scheduler", Duration::from_secs(30))?;
    let Some(_toolchain) = state.try_toolchain_lock()? else {
        return Ok(());
    };
    let inputs = open_inputs(state, config.is_some())?;
    let pins = if let Some(config) = config {
        let Some(mut pins) = live::configured_toolchains(state, config)? else {
            return Ok(());
        };
        let inventory = Inventory::read(state)?;
        let Some(artifacts) = live::manifest_toolchains(state, &inventory)? else {
            return Ok(());
        };
        pins.extend(artifacts.into_values());
        pins
    } else {
        BTreeSet::new()
    };
    let mut renamed = Vec::new();
    for removal in removals.iter_mut().filter(|removal| removal.entry.kind == "toolchain") {
        let event = &mut removal.entry;
        if config.is_some() && (pins.contains(&event.id) || !digest(&event.id)) {
            continue;
        }
        let path = checked_path(state, event)?;
        let target = toolchain_removed_path(state, &path)?;
        if path.try_exists()? && toolchain_is_held(&inputs, &event.id) {
            continue;
        }
        state.check_removal(&path)?;
        state.check_removal(&target)?;
        let bytes = job::directory_size(&path)?.saturating_add(job::directory_size(&target)?);
        {
            let mut ledger = state.ledger()?;
            if !ledger.current(event).is_some_and(|current| current.seq == event.seq) {
                continue;
            }
            if event.op != Op::Removing {
                ledger.record(event, Op::Removing)?;
            }
        }
        job::checkpoint("gc-toolchain-removing");
        if path.try_exists()? {
            fs::rename(&path, &target)?;
            fs::File::open(path.parent().unwrap())?.sync_all()?;
        }
        job::checkpoint("gc-toolchain-renamed");
        renamed.push((event, target, bytes));
    }
    drop(scheduler);
    for (event, target, bytes) in renamed {
        #[cfg(target_os = "linux")]
        crate::toolchain::remove_import_partial(state, &target)?;
        #[cfg(not(target_os = "linux"))]
        state.remove(&target)?;
        job::checkpoint("gc-toolchain-unlinked");
        event.bytes = Some(bytes);
        state.ledger()?.record_removed(event)?;
        job::checkpoint("gc-toolchain-removed");
    }
    Ok(())
}

#[derive(serde::Deserialize)]
struct GatePointer {
    tree: String,
    job_id: String,
}

fn gate_path(state: &State, event: &Event) -> io::Result<Option<std::path::PathBuf>> {
    let Some(path) = &event.path else { return Ok(None) };
    let path = state.path(path)?;
    Ok((path.parent() == Some(state.path("state/gate")?.as_path())
        && path.extension().is_some_and(|ext| ext == "json"))
    .then_some(path))
}

fn ref_is_held(state: &State, tree: &str) -> io::Result<bool> {
    if open_inputs(state, true)?.iter().any(|input| {
        input
            .as_ref()
            .is_none_or(|input| input.tree == tree || input.base_tree.as_deref() == Some(tree))
    }) {
        return Ok(true);
    }
    let gate = state.path("state/gate")?;
    if gate.try_exists()? {
        for entry in fs::read_dir(gate)? {
            let path = state.path(entry?.path())?;
            if path.extension().is_some_and(|ext| ext == "json")
                && read_json::<GatePointer>(&path)?.is_some_and(|gate| gate.tree == tree)
            {
                return Ok(true);
            }
        }
    }
    Ok(false)
}

fn finish_refs(state: &State, removals: &mut [Removal]) -> Result<(), Error> {
    if !removals.iter().any(|removal| removal.entry.kind == "wip-ref") {
        return Ok(());
    }
    let started = Instant::now();
    let (scheduler, _mirror) = loop {
        let scheduler = state.lock("scheduler", Duration::from_secs(30))?;
        if let Some(mirror) = try_lock(state, "mirror")? {
            break (scheduler, mirror);
        }
        drop(scheduler);
        if started.elapsed() >= Duration::from_secs(300) {
            return Ok(());
        }
        std::thread::sleep(Duration::from_secs(1));
    };
    let mut selected = Vec::new();
    for removal in removals.iter_mut().filter(|removal| removal.entry.kind == "wip-ref") {
        let event = &mut removal.entry;
        let tree = wip_tree(event).ok_or_else(|| invalid("invalid WIP ref"))?;
        if ref_is_held(state, tree)? || live::queue_holds_tree(state, tree)? {
            continue;
        }
        validate_wip_ref(event)?;
        {
            let mut ledger = state.ledger()?;
            if !ledger.current(event).is_some_and(|current| current.seq == event.seq) {
                continue;
            }
            if event.op != Op::Removing {
                ledger.record(event, Op::Removing)?;
            }
        }
        job::checkpoint("gc-ref-removing");
        selected.push(event);
    }
    if selected.is_empty() {
        return Ok(());
    }
    crate::work::gc_delete_refs(state, selected.iter().filter_map(|event| event.git_ref.as_deref()))?;
    for event in selected {
        job::checkpoint("gc-ref-unlinked");
        event.bytes = Some(0);
        state.ledger()?.record_removed(event)?;
        job::checkpoint("gc-ref-removed");
    }
    drop(scheduler);
    crate::work::gc_mirror_locked(state)?;
    Ok(())
}

fn include_deferred_removals(state: &State, removals: &mut Vec<Removal>) -> io::Result<()> {
    removals.extend(
        Inventory::read(state)?
            .latest
            .into_values()
            .filter(|entry| entry.op == Op::Removing && matches!(entry.kind.as_str(), "toolchain" | "wip-ref"))
            .map(|entry| Removal {
                entry,
                reason: "interrupted removal",
                legacy_artifact: None,
            }),
    );
    Ok(())
}

mod live;

#[cfg(test)]
mod tests;
