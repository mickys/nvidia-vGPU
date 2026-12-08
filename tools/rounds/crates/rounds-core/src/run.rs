//! Offline-capable run dispatcher. The scheduler owns leases and result publication.
pub mod qualification;
mod staging;

use crate::artifact::Artifact;
use crate::binding::{self, DriverFiles, HashReply, TestBinary};
use crate::job::Job;
use crate::manifests::{self, TestManifest};
use crate::queue::SlotBackend;
use crate::reference_files::GuestOutputs;
use crate::result::{
    self, BoundHost, Evidence, InfraEvent, Pending, RunBlock, Status, StepTiming, TestStatus, TestVerdict,
};
use crate::runner_client::{Client, Transfers};
use crate::runner_session::ErrorCode;
use crate::state::{State, invalid, utc_now};
use crate::verdict;
use crate::{reference_cache, reference_identity};
use serde_json::{Value, json};
use std::collections::{BTreeMap, BTreeSet};
use std::fs;
use std::io::{self, Read, Write};
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

pub mod firefox;

pub enum Selection<'a> {
    Tests(&'a str),
    Batch {
        selected: &'a BTreeSet<String>,
        retry: &'a BTreeSet<String>,
    },
    Card(u32),
}

pub struct Plan {
    tests: Vec<String>,
    manifests: BTreeMap<String, (TestManifest, String)>,
    pub cold: bool,
    edge_page: Option<Vec<u8>>,
    firefox_page: Option<Vec<u8>>,
    pub profile: crate::profile::Profile,
}

impl Plan {
    pub fn tests(&self) -> &[String] {
        &self.tests
    }

    /// Artifact inputs include prerequisite programs, deduplicated across modes.
    pub fn programs(&self) -> BTreeSet<&str> {
        self.manifests
            .values()
            .filter_map(|(test, _)| test.program.as_deref())
            .collect()
    }

    fn support_files(&self) -> BTreeSet<String> {
        self.manifests
            .values()
            .flat_map(|(test, _)| test.support_paths().map(|(_, path)| path))
            .collect()
    }
}

/// Resolve all selections before submitting any job. Prerequisites remain in
/// the manifest map and are never added to the result's test list.
#[cfg(test)]
pub fn plans(
    source: &Path,
    selection: Selection<'_>,
    profile: Option<&str>,
    cold: bool,
) -> io::Result<BTreeMap<String, Plan>> {
    let windrivers = source.join("windrivers2");
    let profiles = crate::profile::Profiles::load(&windrivers).map_err(|error| invalid(error.to_string()))?;
    let manifests = manifests::load_plan_inputs(&windrivers).map_err(|error| invalid(error.to_string()))?;
    group_plans(
        &profiles,
        &manifests,
        selection,
        profile,
        cold,
        |path| fs::read(source.join(path)),
        |name| {
            let bytes = fs::read(windrivers.join("tests").join(format!("{name}.test.toml")))?;
            crate::sha256(bytes.as_slice())
        },
    )
}

#[cfg(target_os = "linux")]
pub fn plans_from_tree(
    state: &State,
    repo: &Path,
    tree: &str,
    selection: Selection<'_>,
    profile: Option<&str>,
    cold: bool,
) -> Result<BTreeMap<String, Plan>, crate::work::Error> {
    let _mirror = state.lock("mirror", Duration::from_secs(300))?;
    let profiles = crate::build::source_profiles(repo, tree)?;
    let listing = crate::work::git(repo, ["ls-tree", "-z", &format!("{tree}:windrivers2/tests")])?;
    let tests = Path::new("windrivers2/tests");
    let refuse = |reason| crate::work::Error::new(2, reason);
    let mut manifests = Vec::new();
    let mut digests = BTreeMap::new();
    for row in listing.split(|byte| *byte == 0).filter(|row| !row.is_empty()) {
        let row = std::str::from_utf8(row).map_err(|err| refuse(format!("invalid manifest listing: {err}")))?;
        let (entry, name) = row
            .split_once('\t')
            .ok_or_else(|| refuse("invalid tree listing".into()))?;
        if !name.ends_with(".test.toml") {
            continue;
        }
        let (mode, oid) = entry
            .split_once(" blob ")
            .ok_or_else(|| refuse(format!("invalid manifest {name}")))?;
        if !matches!(mode, "100644" | "100755") {
            return Err(refuse(format!("manifest {name} is not a regular file")));
        }
        let bytes = crate::work::git(repo, ["cat-file", "blob", oid])?;
        let text = std::str::from_utf8(&bytes).map_err(|err| refuse(format!("invalid manifest {name}: {err}")))?;
        let manifest =
            TestManifest::parse(&tests.join(name), text, &profiles).map_err(|err| refuse(err.to_string()))?;
        digests.insert(manifest.name.clone(), crate::sha256(bytes.as_slice())?);
        manifests.push(manifest);
    }
    let manifests = manifests::validate_plan_inputs(tests, manifests).map_err(|err| refuse(err.to_string()))?;
    group_plans(
        &profiles,
        &manifests,
        selection,
        profile,
        cold,
        |path| {
            crate::work::git(repo, ["show", &format!("{tree}:{path}")]).map_err(|error| io::Error::other(error.reason))
        },
        |name| Ok(digests[name].clone()),
    )
    .map_err(|err| refuse(err.to_string()))
}

#[cfg(any(test, target_os = "linux"))]
fn group_plans(
    profiles: &crate::profile::Profiles,
    manifests: &[TestManifest],
    selection: Selection<'_>,
    profile: Option<&str>,
    cold: bool,
    workload: impl Fn(&str) -> io::Result<Vec<u8>>,
    digest: impl Fn(&str) -> io::Result<String>,
) -> io::Result<BTreeMap<String, Plan>> {
    if let Some(profile) = profile {
        profiles
            .get(profile)
            .ok_or_else(|| invalid(format!("unknown profile {profile}")))?;
    }
    let mut groups = BTreeMap::<String, Vec<String>>::new();
    let mut seen = BTreeSet::new();
    let selected: Vec<_> = match selection {
        Selection::Tests(names) => names.split(',').collect(),
        Selection::Batch { selected, retry } => selected
            .union(retry)
            .filter(|name| selected.contains(*name) || manifests.iter().any(|test| test.name == **name))
            .map(String::as_str)
            .collect(),
        Selection::Card(card) => manifests
            .iter()
            .filter(|test| test.cards.contains(&card))
            .map(|test| test.name.as_str())
            .collect(),
    };
    if selected.is_empty() {
        return Err(invalid("no tests selected"));
    }
    for name in selected {
        let test = manifests
            .iter()
            .find(|test| test.name == name)
            .ok_or_else(|| invalid(format!("unknown test {name}")))?;
        if seen.insert(name) {
            groups
                .entry(profile.unwrap_or(&test.profile).into())
                .or_default()
                .push(name.into());
        }
    }
    groups
        .into_iter()
        .map(|(profile, tests)| {
            let mut entries = BTreeMap::new();
            let mut cold = cold;
            for name in tests.iter().map(String::as_str).chain(tests.iter().flat_map(|name| {
                manifests
                    .iter()
                    .find(|test| test.name == *name)
                    .into_iter()
                    .flat_map(|test| test.steps.iter().filter_map(|step| step.strip_prefix("run:")))
            })) {
                if entries.contains_key(name) {
                    continue;
                }
                let manifest = manifests
                    .iter()
                    .find(|test| test.name == name)
                    .ok_or_else(|| invalid(format!("unknown test {name}")))?;
                cold |= manifest.cold;
                entries.insert(name.into(), (manifest.clone(), digest(name)?));
            }
            let edge_page = entries
                .values()
                .any(|(manifest, _)| manifest.qualification == Some(qualification::Qualification::EdgeDesktop))
                .then(|| workload(crate::edge_desktop::PAGE))
                .transpose()?;
            let firefox_page = entries
                .values()
                .any(|(manifest, _)| manifest.qualification == Some(qualification::Qualification::Firefox))
                .then(|| workload(firefox::WORKLOAD))
                .transpose()?;
            Ok((
                profile.clone(),
                Plan {
                    profile: profiles
                        .get(&profile)
                        .ok_or_else(|| invalid("unknown manifest profile"))?
                        .clone(),
                    tests,
                    manifests: entries,
                    edge_page,
                    firefox_page,
                    cold,
                },
            ))
        })
        .collect()
}

/// DESIGN §2. The artifact commits to the tree, profile, and build toolchain.
pub fn snapshot_key(artifact: &str, base: &str) -> io::Result<String> {
    crate::sha256(format!("rounds-snapshot v1\nartifact {artifact}\nbase {base}\n").as_bytes())
}

/// Inputs resolved by the offline or native adapter after obtaining the lease.
pub struct Package {
    pub artifact: Artifact,
    /// Published artifact root, containing package/ and tests/.
    pub directory: PathBuf,
    pub guest_directory: String,
    pub test_paths: BTreeMap<String, String>,
}

pub struct Child {
    pub id: String,
    pub base_id: String,
    pub base_recorded: bool,
    pub snapshot: Option<result::Snapshot>,
    pub instance_id: String,
    pub runner_path: String,
    pub expected_runner_sha256: String,
    pub host: BoundHost,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Lifecycle<'a> {
    Stop,
    Start,
    InsertMedia(&'a str),
    EjectMedia,
}

impl Lifecycle<'_> {
    fn timeout(self) -> Duration {
        Duration::from_secs(match self {
            Self::Stop => 300,
            Self::Start => 1080,
            Self::InsertMedia(_) | Self::EjectMedia => 120,
        })
    }
}

/// Run the host lifecycle steps of a cold restart. The caller closes the
/// relay first and reconnects only after the clean stop and start succeed.
pub fn cold_restart<E>(mut lifecycle: impl FnMut(&str, Lifecycle<'_>, Duration) -> Result<(), E>) -> Result<(), E> {
    lifecycle("restart-stop", Lifecycle::Stop, Lifecycle::Stop.timeout())?;
    lifecycle("restart-start", Lifecycle::Start, Lifecycle::Start.timeout())
}

pub struct PulledEvidence {
    pub path: String,
    pub data: Vec<u8>,
    pub kind: String,
}

/// Each adapter must enforce the supplied absolute step budget, including any
/// transport setup. The dispatcher has no live adapter on this branch.
pub trait Backend: Sync {
    type Transport: Read + Write;

    fn journal(&self, _since: &str) -> io::Result<Option<Box<dyn crate::host::xid::Feed>>> {
        Ok(None)
    }

    fn slots(&self) -> &[&str];
    fn post_result(&self, _result: &result::Document) -> io::Result<()> {
        Ok(())
    }
    fn binding_now(&self) -> Instant {
        Instant::now()
    }
    fn gate_passed(&self, spec: &Pending) -> io::Result<bool>;
    fn artifact(&self, job: &mut Job<'_>, plan: &Plan, timeout: Duration) -> io::Result<Package>;
    fn stage(
        &self,
        state: &State,
        job_id: &str,
        plan: &Plan,
        package: &mut Package,
        runner: &mut Client<Self::Transport>,
    ) -> io::Result<()> {
        staging::stage(state, job_id, plan, package, runner)
    }
    fn prepare(
        &self,
        slot: &str,
        job: &mut Job<'_>,
        snapshot_artifact: Option<&str>,
        timeout: Duration,
    ) -> io::Result<Child>;
    fn start_prepared(&self, slot: &str, _job: &mut Job<'_>, timeout: Duration) -> io::Result<(Status, String)> {
        self.lifecycle(slot, Lifecycle::Start, timeout)?;
        Ok((Status::Pass, String::new()))
    }
    fn observe_prepared(&self, _child: &mut Child, _runner: &mut Client<Self::Transport>) -> io::Result<()> {
        Ok(())
    }
    fn create_snapshot(&self, slot: &str, key: &str, timeout: Duration) -> io::Result<()>;
    fn stage_media(&self, slot: &str, package: &Package, timeout: Duration) -> io::Result<String>;
    fn lifecycle(&self, slot: &str, action: Lifecycle<'_>, timeout: Duration) -> io::Result<()>;
    fn start_in_job(&self, slot: &str, _job: &mut Job<'_>, _step: &str, deadline: Instant) -> io::Result<()> {
        self.lifecycle(
            slot,
            Lifecycle::Start,
            step_budget(Lifecycle::Start.timeout(), Some(deadline))?,
        )
    }
    fn stop(&self, slot: &str, _since: &str, timeout: Duration) -> io::Result<Option<crate::host::xid::StopFault>> {
        self.lifecycle(slot, Lifecycle::Stop, timeout)?;
        Ok(None)
    }
    fn connect(&self, slot: &str, tool_id: &str, timeout: Duration) -> io::Result<Client<Self::Transport>>;
    fn verified_browsers(&self, _child: &Child, _timeout: Duration) -> io::Result<crate::base::Browsers> {
        Ok(crate::base::Browsers::default())
    }
    /// Execute the fixed plan and its steps within one deadline. Acquisition
    /// adapters record their observed custody and sealed inventory.
    fn acquire_qualification(
        &self,
        _runner: &mut Client<Self::Transport>,
        _request: &qualification::Request<'_>,
    ) -> io::Result<qualification::Capture> {
        Err(io::Error::new(
            io::ErrorKind::Unsupported,
            "qualification acquisition unavailable",
        ))
    }
    fn judge_qualification(
        &self,
        _request: &qualification::Request<'_>,
        _kind: qualification::CollectorKind,
        _inputs: &[qualification::SealedInput<'_>],
    ) -> io::Result<qualification::Judgment> {
        Err(io::Error::new(
            io::ErrorKind::Unsupported,
            "qualification collector unavailable",
        ))
    }
    fn pull_evidence(&self, _slot: &str, _timeout: Duration) -> io::Result<Vec<PulledEvidence>> {
        Ok(Vec::new())
    }
    fn pull_guest_evidence(
        &self,
        _runner: &mut Client<Self::Transport>,
        _timeout: Duration,
    ) -> io::Result<Vec<PulledEvidence>> {
        Ok(Vec::new())
    }
}

pub struct Dispatcher<'a, B> {
    pub state: &'a State,
    pub backend: &'a B,
    pub plan: &'a Plan,
}

impl<B: Backend> Dispatcher<'_, B> {
    pub fn preflight(&self, spec: &Pending) -> Result<(), crate::work::Error> {
        if spec.kind != "run" || spec.inputs.profile.as_deref() != Some(self.plan.profile.name()) {
            return Err(crate::work::Error::new(
                2,
                "expected a run request with a resolved profile",
            ));
        }
        let refuse = |reason| crate::work::Error::new(2, reason);
        let base = spec
            .inputs
            .base_tree
            .as_deref()
            .ok_or_else(|| refuse("missing run base tree"))?;
        crate::risk::check_run_allowed(self.state, &spec.inputs.tree, base, self.plan.profile.risk())?;
        if let Some(key) = spec.request.get("artifact_key") {
            let key = key.as_str().ok_or_else(|| refuse("invalid pinned artifact key"))?;
            check_pinned_artifact(self.state, spec, self.plan, key)?;
        }
        if !self.backend.gate_passed(spec)? {
            return Err(refuse("tree has no current gate pass"));
        }
        if !self.state.path("state/custody.json")?.try_exists()? {
            return Err(refuse("custody not taken (10.2)"));
        }
        Ok(())
    }
}

fn check_pinned_artifact(state: &State, spec: &Pending, plan: &Plan, key: &str) -> Result<(), crate::work::Error> {
    let refuse = |reason: String| crate::work::Error::new(2, reason);
    if key.len() != 64 || !key.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b)) {
        return Err(refuse("invalid pinned artifact key".into()));
    }
    let directory = state.path(format!("artifacts/{key}"))?;
    let artifact: Artifact = serde_json::from_slice(
        &fs::read(directory.join("manifest.json"))
            .map_err(|error| refuse(format!("cannot read pinned artifact {key}: {error}")))?,
    )
    .map_err(|error| refuse(format!("invalid pinned artifact {key}: {error}")))?;
    binding::require_requested_tree(&artifact, &spec.inputs.tree).map_err(|error| refuse(error.to_string()))?;
    if artifact.key != key
        || artifact.profile["name"].as_str() != spec.inputs.profile.as_deref()
        || artifact.toolchain != spec.inputs.toolchain
    {
        return Err(refuse(
            "pinned artifact does not match the requested key, profile or toolchain".into(),
        ));
    }
    require_support_files(plan, &artifact, &directory).map_err(|error| refuse(error.to_string()))?;
    Ok(())
}

fn require_support_files(plan: &Plan, artifact: &Artifact, directory: &Path) -> io::Result<()> {
    for name in plan.support_files() {
        let file = staging::test_file(artifact, &format!("tests/{name}"))?;
        if !fs::symlink_metadata(directory.join(&file.path)).is_ok_and(|metadata| metadata.is_file()) {
            return Err(invalid(format!("artifact is missing {}", file.path)));
        }
    }
    Ok(())
}

impl<B: Backend> SlotBackend for Dispatcher<'_, B> {
    fn journal(&self, since: &str) -> io::Result<Option<Box<dyn crate::host::xid::Feed>>> {
        self.backend.journal(since)
    }

    fn slots(&self) -> &[&str] {
        self.backend.slots()
    }

    fn post_run_result(&self, result: &result::Document) -> io::Result<()> {
        self.backend.post_result(result)
    }

    fn run(&self, slot: &str, reset: bool, job: &mut Job<'_>) -> io::Result<(Status, String)> {
        Run::new(self, slot, job)?.execute(reset)
    }
}

struct Run<'a, 'job, 'state, B: Backend> {
    dispatch: &'a Dispatcher<'a, B>,
    slot: &'a str,
    job: &'job mut Job<'state>,
    child_touched: bool,
    child_prepare_failed: bool,
    media_maybe_attached: bool,
    retain_flip_boot: bool,
    runner: Option<Client<B::Transport>>,
    package_dir: Option<String>,
    block: RunBlock,
}

type StepResult<T> = Result<T, StepError>;

struct StepError {
    status: Status,
    summary: String,
}

impl StepError {
    fn infra(error: impl std::fmt::Display) -> Self {
        Self {
            status: Status::Infra,
            summary: error.to_string(),
        }
    }
}

impl From<io::Error> for StepError {
    fn from(error: io::Error) -> Self {
        Self::infra(error)
    }
}

fn record_execution(test: &mut TestVerdict, checked: verdict::Verdict) {
    test.exit_code = checked.exit_code;
    test.exit_line_ok = checked.exit_line_ok;
    test.judged_lines = checked
        .judged
        .into_iter()
        .map(|line| result::JudgedLine {
            pattern: line.pattern,
            line: line.line,
            reference_line: line.reference_line,
            ok: line.ok,
        })
        .collect();
    test.unmatched_patterns = checked.unmatched_patterns;
}

struct Capture {
    stdout: Vec<u8>,
    stderr: Vec<u8>,
    exit: Option<u32>,
    stdout_truncated: bool,
    stderr_truncated: bool,
}

impl<'a, 'job, 'state, B: Backend> Run<'a, 'job, 'state, B> {
    fn new(dispatch: &'a Dispatcher<'a, B>, slot: &'a str, job: &'job mut Job<'state>) -> io::Result<Self> {
        let profile = job
            .result_mut()
            .inputs
            .profile
            .clone()
            .ok_or_else(|| invalid("run has no profile"))?;
        let tests = dispatch
            .plan
            .tests
            .iter()
            .map(|name| {
                let (test, digest) = &dispatch.plan.manifests[name];
                TestVerdict {
                    name: name.clone(),
                    manifest_sha256: digest.clone(),
                    session: session(test.session).into(),
                    profile: profile.clone(),
                    reference: result::Reference {
                        kind: match test.reference {
                            manifests::Reference::Warp => result::ReferenceKind::Warp,
                            manifests::Reference::BasicRender => result::ReferenceKind::BasicRender,
                            manifests::Reference::None => result::ReferenceKind::None,
                        },
                        capture_key: None,
                        reused: false,
                    },
                    expected_exit: test.expected_exit.unwrap_or_default() as i32,
                    status: TestStatus::NotRun,
                    exit_code: None,
                    exit_line_ok: false,
                    attempt: 0,
                    judged_lines: vec![],
                    unmatched_patterns: vec![],
                    duration_ms: 0,
                    evidence: vec![],
                }
            })
            .collect();
        let block = RunBlock {
            slot: slot.into(),
            base_id: String::new(),
            snapshot: None,
            cold: dispatch.plan.cold,
            tests,
            collectors: vec![],
            ring_log: None,
            batch: result::batch_from_request(&job.result_mut().request)?,
            quarantine: None,
        };
        Ok(Self {
            dispatch,
            slot,
            job,
            child_touched: false,
            child_prepare_failed: false,
            media_maybe_attached: false,
            retain_flip_boot: false,
            runner: None,
            package_dir: None,
            block,
        })
    }

    fn execute(mut self, reset: bool) -> io::Result<(Status, String)> {
        let mut outcome = self.work(reset);
        let interrupted = self.job.host_interruption_requested()?;
        let id = self.job.result_mut().job_id.clone();
        let held = !matches!(
            crate::job::paint_disposition(self.dispatch.state, &id),
            Ok(crate::paint::Disposition::None
                | crate::paint::Disposition::Removed
                | crate::paint::Disposition::Retained)
        );
        if held {
            outcome = Err(StepError::infra("paint disposition is unresolved"));
        } else if self.retain_flip_boot && !interrupted {
            self.collect_available_logs();
            self.runner = None;
            outcome = Err(StepError::infra("guest retained after flip logon timeout"));
        } else if (self.child_touched || interrupted) && self.block.quarantine.is_none() {
            if interrupted {
                self.reconnect_for_incident();
            }
            self.collect_available_logs();
            let guest = self.pull_guest_evidence();
            let stop = self.final_stop(interrupted);
            self.runner = None;
            let pull = if self.block.quarantine.is_none() {
                self.pull_evidence()
            } else {
                Ok(())
            };
            if let Err(error) = stop.and(guest).and(pull) {
                outcome = Err(error);
            }
        }
        self.save_block()?;
        let verdict = self.block.verdict_status();
        let (status, detail) = match outcome {
            Ok(()) => (Status::Pass, None),
            Err(error) => (error.status, Some(error.summary)),
        };
        let summary = detail.unwrap_or_else(|| {
            match if status == Status::Pass { verdict } else { status } {
                Status::Pass => "run passed",
                Status::Fail => "run failed",
                Status::Invalid => "invalid run binding or test verdict",
                Status::Infra => "run infrastructure failure",
                Status::Quarantined => "run quarantined",
            }
            .into()
        });
        let summary = summary
            .lines()
            .next()
            .unwrap_or("run failed")
            .chars()
            .take(200)
            .collect();
        Ok((status, summary))
    }

    fn reconnect_for_incident(&mut self) {
        if self.runner.as_ref().is_none_or(Client::is_closed) {
            match self
                .dispatch
                .backend
                .connect(self.slot, &self.job.result_mut().tool.tool_id, Duration::from_secs(30))
            {
                Ok(runner) => self.runner = Some(runner),
                Err(error) => self.event("runner-lost", "incident-connect", error),
            }
        }
    }

    fn collect_available_logs(&mut self) {
        if let Err(error) = self.collect_logs() {
            self.event("runner-lost", "collect-logs", error);
        }
    }

    fn final_stop(&mut self, interrupted: bool) -> StepResult<()> {
        let caught_up = self.stop_boundary(None);
        let stop = if self.job.host_interruption_requested()? {
            Ok(())
        } else {
            caught_up?;
            let eject = self.eject_media(None);
            if self.block.quarantine.is_some() {
                return eject;
            }
            if self.child_prepare_failed {
                eject
            } else {
                self.lifecycle("child-stop", Lifecycle::Stop, false, None).and(eject)
            }
        };
        if self.job.host_interruption_requested()? {
            if !interrupted {
                self.reconnect_for_incident();
                self.collect_available_logs();
            }
            if let Some(client) = &mut self.runner
                && let Err(error) = collect_guest_dumps(self.dispatch.state, self.job, client)
            {
                self.event("runner-lost", "collect-dumps", error);
            }
            return Ok(());
        }
        stop?;
        if !self.child_prepare_failed {
            self.job.record_final_guest_stop();
        }
        Ok(())
    }

    // The host relay owns the slot lock. Close it before Stop, and catch up
    // again to cover faults published during relay teardown.
    fn stop_boundary(&mut self, deadline: Option<Instant>) -> io::Result<()> {
        self.job.catch_up_host_journal_until(deadline)?;
        if !self.job.host_interruption_requested()? && self.runner.take().is_some() {
            self.job.catch_up_host_journal_until(deadline)?;
        }
        Ok(())
    }

    fn save_block(&mut self) -> io::Result<()> {
        self.job
            .result_mut()
            .block
            .insert("run".into(), serde_json::to_value(&self.block)?);
        Ok(())
    }

    fn work(&mut self, reset: bool) -> StepResult<()> {
        let run_started = Instant::now();
        self.boundary("artifact")?;
        let start = Instant::now();
        let artifact = self
            .dispatch
            .backend
            .artifact(self.job, self.dispatch.plan, Duration::from_secs(3600));
        let mut package = self.io_step("artifact", start, artifact, "host-command-failed")?;
        let inputs = &self.job.result_mut().inputs;
        binding::require_requested_tree(&package.artifact, &inputs.tree)?;
        if package.artifact.profile["name"].as_str() != inputs.profile.as_deref() {
            return Err(StepError::infra("artifact profile differs from requested profile"));
        }

        require_support_files(self.dispatch.plan, &package.artifact, &package.directory)?;

        self.job.catch_up_host_journal()?;
        self.boundary("child-prepare")?;
        let start = Instant::now();
        let snapshot_artifact = (!reset && !self.block.cold).then_some(package.artifact.key.as_str());
        let child = self.dispatch.backend.prepare(
            self.slot,
            self.job,
            snapshot_artifact,
            Duration::from_secs(if snapshot_artifact.is_some() { 900 } else { 300 }),
        );
        self.child_prepare_failed = child.is_err();
        self.child_touched = !child
            .as_ref()
            .is_err_and(|error| error.kind() == io::ErrorKind::Unsupported);
        let mut child = self.io_step("child-prepare", start, child, "host-command-failed")?;
        let key = snapshot_key(&package.artifact.key, &child.base_id)?;
        let restored = child.snapshot.as_ref().is_some_and(|snapshot| snapshot.used);
        if restored && (reset || self.block.cold || child.snapshot.as_ref().unwrap().key != key) {
            return Err(StepError::infra("unexpected snapshot restore"));
        }
        self.block.base_id = child.base_id.clone();
        self.block.snapshot = child.snapshot.clone();
        if !restored {
            self.job.record_slot_reset(self.slot);
        }
        self.boundary("child-start")?;
        let start = Instant::now();
        let boot = self
            .dispatch
            .backend
            .start_prepared(self.slot, self.job, Lifecycle::Start.timeout());
        let (status, summary) = match boot {
            Ok(outcome) => {
                self.timing("child-start", start, outcome.0);
                outcome
            }
            Err(error) => self.io_step("child-start", start, Err(error), "host-command-failed")?,
        };
        if status != Status::Pass {
            if status == Status::Quarantined {
                self.block.quarantine = Some(result::Quarantine {
                    reason: if summary == "foreign-change" {
                        result::QuarantineReason::ForeignChange
                    } else {
                        result::QuarantineReason::UncertainGuest
                    },
                    xid: None,
                    pid: None,
                    mdev: None,
                    journal: None,
                });
            }
            return Err(StepError { status, summary });
        }
        if restored {
            self.connect("runner-hello", None)?;
        } else {
            self.boundary("media-stage")?;
            let start = Instant::now();
            let staged = self
                .dispatch
                .backend
                .stage_media(self.slot, &package, Duration::from_secs(120));
            let digest = self.io_step("media-stage", start, staged, "host-command-failed")?;
            self.boundary("media-insert")?;
            // A lost reply can follow a successful live insertion.
            self.media_maybe_attached = true;
            self.lifecycle("media-insert", Lifecycle::InsertMedia(&digest), false, None)?;
            self.connect("install-hello", None)?;
        }
        self.boundary("stage")?;
        let start = Instant::now();
        let job_id = self.job.result_mut().job_id.clone();
        let dispatch = self.dispatch;
        let staged = dispatch
            .backend
            .stage(dispatch.state, &job_id, dispatch.plan, &mut package, self.runner()?);
        self.io_step("stage", start, staged, "runner-lost")?;
        self.package_dir = Some(package.guest_directory.clone());
        if !restored {
            self.install(&package)?;
            let boot_id = self.runner()?.hello.boot_id.clone();
            self.restart(None)?;
            if self.runner()?.hello.boot_id == boot_id {
                self.event("runner-lost", "runner-hello", "cold restart retained the old boot ID");
                return Err(StepError::infra("cold restart retained the old boot ID"));
            }
        }
        let started = Instant::now();
        let observed = self.dispatch.backend.observe_prepared(&mut child, self.runner()?);
        self.io_step("child-observe", started, observed, "runner-lost")?;
        self.boundary("binding")?;
        let start = Instant::now();
        let deadline = self.dispatch.backend.binding_now() + Duration::from_secs(120);
        let checked = self.check_binding(&package, &child, deadline);
        let checked = binding_budget(self.dispatch.backend.binding_now(), deadline).and(checked);
        let checked = self.io_step("binding", start, checked, "runner-lost")?;
        let binding_invalid = checked.status_override(&self.job.result_mut().inputs.tree).is_some();
        self.job.record_binding(&checked.binding)?;
        if binding_invalid {
            return Ok(());
        }
        if !self.block.cold && !restored {
            self.runner = None;
            self.lifecycle("snapshot-stop", Lifecycle::Stop, true, None)?;
            self.boundary("snapshot-create")?;
            let start = Instant::now();
            let saved = self
                .dispatch
                .backend
                .create_snapshot(self.slot, &key, Duration::from_secs(900));
            self.io_step("snapshot-create", start, saved, "host-command-failed")?;
            self.block.snapshot = Some(result::Snapshot { key, used: false });
            self.lifecycle("snapshot-start", Lifecycle::Start, true, None)?;
            self.connect("snapshot-hello", None)?;
        }
        for index in 0..self.block.tests.len() {
            self.boundary("test")?;
            if index == 0 {
                self.timing("first-test", run_started, Status::Pass);
            }
            self.test(index, &package, &child)?;
            if self.retain_flip_boot {
                break;
            }
        }
        Ok(())
    }

    fn boundary(&mut self, step: &str) -> StepResult<()> {
        if self.job.host_interruption_requested()? {
            return Err(StepError::infra("host journal interruption"));
        }
        if self.job.check_cancel(step)? {
            return Err(StepError::infra("cancelled"));
        }
        Ok(())
    }

    fn lifecycle(
        &mut self,
        step: &str,
        action: Lifecycle<'_>,
        cancellable: bool,
        deadline: Option<Instant>,
    ) -> StepResult<()> {
        if cancellable {
            self.boundary(step)?;
        }
        let start = Instant::now();
        let timeout = step_budget(action.timeout(), deadline)?;
        let result = if action == Lifecycle::Stop {
            let since = self.job.slot_journal_since(self.slot);
            match self.dispatch.backend.stop(self.slot, since, timeout) {
                Ok(Some(fault)) => {
                    let message = fault.to_string();
                    self.job.record_stop_fault(fault)?;
                    Err(io::Error::other(message))
                }
                Ok(None) => Ok(()),
                Err(error) => Err(error),
            }
        } else if action == Lifecycle::Start {
            let start_deadline = start + action.timeout();
            let start_deadline = deadline.map_or(start_deadline, |deadline| start_deadline.min(deadline));
            self.dispatch
                .backend
                .start_in_job(self.slot, self.job, step, start_deadline)
        } else {
            self.dispatch.backend.lifecycle(self.slot, action, timeout)
        };
        self.io_step(step, start, result, "host-command-failed")
    }

    fn connect(&mut self, step: &str, deadline: Option<Instant>) -> StepResult<()> {
        self.boundary(step)?;
        let start = Instant::now();
        let timeout = step_budget(Duration::from_secs(120), deadline)?;
        let result = self
            .dispatch
            .backend
            .connect(self.slot, &self.job.result_mut().tool.tool_id, timeout);
        self.runner = Some(self.io_step(step, start, result, "runner-lost")?);
        Ok(())
    }

    fn eject_media(&mut self, deadline: Option<Instant>) -> StepResult<()> {
        if self.media_maybe_attached {
            self.lifecycle("media-eject", Lifecycle::EjectMedia, false, deadline)?;
            self.media_maybe_attached = false;
        }
        Ok(())
    }

    fn restart(&mut self, deadline: Option<Instant>) -> StepResult<()> {
        self.boundary("restart-stop")?;
        self.stop_boundary(deadline)?;
        self.boundary("restart-stop")?;
        self.eject_media(deadline)?;
        cold_restart(|step, action, _| self.lifecycle(step, action, action == Lifecycle::Start, deadline))?;
        self.connect("runner-hello", deadline)
    }

    fn timing(&mut self, step: &str, start: Instant, status: Status) {
        let elapsed = start.elapsed();
        self.job.result_mut().timings.steps.push(StepTiming {
            name: step.into(),
            started_utc: crate::state::utc_at(std::time::SystemTime::now() - elapsed),
            duration_ms: elapsed.as_millis() as u64,
            status: serde_json::to_value(status).unwrap().as_str().unwrap().into(),
        });
    }

    fn event(&mut self, kind: &str, step: &str, error: impl std::fmt::Display) {
        self.job.result_mut().infra_events.push(InfraEvent {
            kind: kind.into(),
            at_utc: utc_now(),
            step: step.into(),
            detail: json!({"message":error.to_string()}),
            evidence: None,
        });
    }

    fn io_step<T>(&mut self, step: &str, start: Instant, result: io::Result<T>, kind: &str) -> StepResult<T> {
        if let Some(detail) = result.as_ref().err().and_then(crate::queue::foreign_change) {
            self.timing(step, start, Status::Quarantined);
            self.job.result_mut().infra_events.push(InfraEvent {
                kind: "foreign-change".into(),
                at_utc: utc_now(),
                step: step.into(),
                detail: detail.clone(),
                evidence: None,
            });
            self.block.quarantine = Some(result::Quarantine {
                reason: result::QuarantineReason::ForeignChange,
                xid: None,
                pid: None,
                mdev: None,
                journal: None,
            });
            return Err(StepError {
                status: Status::Quarantined,
                summary: "foreign-change".into(),
            });
        }
        self.timing(step, start, if result.is_ok() { Status::Pass } else { Status::Infra });
        result.map_err(|error| {
            self.event(
                if error.kind() == io::ErrorKind::TimedOut {
                    "timeout"
                } else {
                    kind
                },
                step,
                &error,
            );
            StepError::infra(format!("{step}: {error}"))
        })
    }

    fn runner(&mut self) -> io::Result<&mut Client<B::Transport>> {
        self.runner.as_mut().ok_or_else(|| invalid("no runner session"))
    }

    fn install(&mut self, package: &Package) -> StepResult<()> {
        self.boundary("install")?;
        let start = Instant::now();
        let reply = call(
            self.runner()?,
            "install",
            json!({
                "package_guest_dir":package.guest_directory, "driver_ver":package.artifact.versions["driver_ver"].as_str().map(crate::windows_version::driver_version_token),
            }),
            900_000,
            Transfers::default(),
        );
        let reply = self.io_step(
            "install",
            start,
            reply.and_then(|reply| match reply["installer_exit"].as_u64() {
                Some(1) => Ok(false),
                Some(0 | 3) if reply["published_name"].as_str().is_some_and(|name| !name.is_empty()) => Ok(true),
                _ => Err(invalid("installer exit or published name")),
            }),
            "install-error",
        )?;
        if !reply {
            // Installer exit 1 is a test-independent compile/install failure.
            return Err(StepError {
                status: Status::Infra,
                summary: "driver installation failed before binding".into(),
            });
        }
        Ok(())
    }

    fn check_binding(&mut self, package: &Package, child: &Child, deadline: Instant) -> io::Result<binding::Check> {
        let backend = self.dispatch.backend;
        let requested_tree = self.job.result_mut().inputs.tree.clone();
        let budget = binding_budget(backend.binding_now(), deadline)?;
        let client = self.runner()?;
        let files: DriverFiles = serde_json::from_value(response(client.call_until(
            "driver_files",
            json!({"instance_id": child.instance_id}),
            budget,
            deadline,
        ))?)?;
        let tests: Vec<_> = self
            .dispatch
            .plan
            .programs()
            .into_iter()
            .map(|program| (program.to_owned(), false))
            .chain(self.dispatch.plan.support_files().into_iter().map(|file| (file, true)))
            .map(|(name, support)| {
                let (artifact_path, guest_path) = package
                    .test_paths
                    .get_key_value(&format!("tests/{name}"))
                    .ok_or_else(|| invalid(format!("missing staged test {name}")))?;
                Ok(TestBinary {
                    artifact_path,
                    guest_path,
                    support,
                })
            })
            .collect::<io::Result<_>>()?;
        let paths: Vec<_> = std::iter::once(files.sys_path.as_str())
            .chain(files.umd_paths.iter().map(String::as_str))
            .chain(tests.iter().map(|test| test.guest_path))
            .collect();
        let budget = binding_budget(backend.binding_now(), deadline)?;
        let client = self.runner()?;
        let hashes: HashReply = serde_json::from_value(response(client.call_until(
            "hash",
            json!({"guest_paths":paths}),
            budget,
            deadline,
        ))?)?;
        binding_budget(backend.binding_now(), deadline)?;
        let directory = package.directory.join("package");
        let inf = fs::read_to_string(directory.join("osvgpu-wddm.inf"))?;
        let package_paths =
            binding::package::registered_paths(&inf, None, |path| fs::read_to_string(directory.join(path)))?;
        binding::check(binding::Inputs {
            requested_tree: &requested_tree,
            artifact: &package.artifact,
            driver_files: &files,
            hashes: &hashes,
            package_paths: &package_paths,
            tests: &tests,
            runner_path: &child.runner_path,
            hello: &client.hello,
            expected_runner_sha256: &child.expected_runner_sha256,
            base_id: &child.base_id,
            base_recorded: child.base_recorded,
            host: child.host.clone(),
            reference_capture_keys: vec![],
            checked_utc: &utc_now(),
        })
    }

    fn test(&mut self, index: usize, package: &Package, child: &Child) -> StepResult<()> {
        let start = Instant::now();
        let name = self.block.tests[index].name.clone();
        let manifest = &self.dispatch.plan.manifests[&name].0;
        if let Some(plan) = manifest.qualification {
            return self.qualification_test(index, package, child, plan, start);
        }
        let mut evidence = Vec::new();
        let result = self.invoke_test(index, manifest, package, child, &mut evidence);
        let cancelled = self.job.cancellation_requested()?;
        let test = &mut self.block.tests[index];
        test.evidence = evidence;
        test.duration_ms = start.elapsed().as_millis() as u64;
        match result {
            Ok(Some(checked)) => {
                test.attempt = 1;
                test.status = match checked.status {
                    verdict::Status::Pass => TestStatus::Pass,
                    verdict::Status::Fail => TestStatus::Fail,
                    verdict::Status::Infra => TestStatus::Infra,
                };
                record_execution(test, checked);
            }
            Ok(None) => test.status = TestStatus::Fail,
            Err(error) => {
                if !cancelled {
                    test.status = TestStatus::Infra;
                }
                return Err(error);
            }
        }
        let status = test.status;
        self.timing(
            &format!("test:{name}"),
            start,
            match status {
                TestStatus::Pass => Status::Pass,
                TestStatus::Fail => Status::Fail,
                _ => Status::Infra,
            },
        );
        Ok(())
    }

    fn invoke_test(
        &mut self,
        index: usize,
        manifest: &TestManifest,
        package: &Package,
        child: &Child,
        evidence: &mut Vec<String>,
    ) -> StepResult<Option<verdict::Verdict>> {
        let prefix = format!("evidence/tests/{}", manifest.name);
        if !self.plan_steps(manifest, package, evidence, None)? {
            return Ok(None);
        }
        self.precondition(manifest, package, child, None, evidence)?;
        let (reference, env, deadline) = if manifest.reference == manifests::Reference::None {
            self.boundary("test")?;
            (None, None, None)
        } else {
            self.boundary("reference")?;
            let job_id = self.job.result_mut().job_id.clone();
            let outputs = GuestOutputs::new(&self.runner()?.hello.work_volume, &job_id, &manifest.name)?;
            let entry = self.reference(index, manifest, package, &outputs, evidence)?;
            self.boundary("test")?;
            let end = Instant::now() + Duration::from_secs(u64::from(manifest.timeout_s));
            let env = outputs.prepare_test(self.runner()?, Some(&entry.files), end)?;
            (Some(entry.capture), Some(env), Some(end))
        };
        let trace = if manifest
            .steps
            .last()
            .is_some_and(|step| step == manifests::REASON14_TRACE)
        {
            Some(self.start_reason14_trace()?)
        } else {
            None
        };
        let capture = self.exec(manifest, package, env.as_ref(), &prefix, evidence, deadline);
        if let Some(name) = trace {
            match self.finish_reason14_trace(&name, &prefix) {
                Ok(path) => evidence.push(path),
                Err(error) if capture.is_err() => self.event("runner-lost", "trace:reason14", error),
                Err(error) => return Err(error.into()),
            }
        }
        let capture = capture?;
        let checked = verdict::judge(
            manifest,
            &capture.stdout,
            capture.exit.and_then(|exit| exit.try_into().ok()),
            reference
                .as_ref()
                .map(|reference| verdict::Capture {
                    stdout: &reference.stdout,
                    stderr: &reference.stderr,
                    exit_code: Some(reference.exit_code),
                })
                .as_ref(),
        );
        let judged = checked
            .judged
            .iter()
            .map(|line| line.line.as_str())
            .collect::<Vec<_>>()
            .join("\n");
        evidence.push(self.evidence(format!("{prefix}/judged.txt"), judged.as_bytes(), "log")?);
        Ok(Some(checked))
    }

    fn start_reason14_trace(&mut self) -> StepResult<String> {
        self.boundary(manifests::REASON14_TRACE)?;
        let name = format!("OSVGPU-reason14-{}", self.job.result_mut().job_id);
        call(
            self.runner()?,
            "trace",
            reason14_start(&name),
            30_000,
            Transfers::default(),
        )?;
        Ok(name)
    }

    fn finish_reason14_trace(&mut self, name: &str, prefix: &str) -> io::Result<String> {
        let state = self.dispatch.state;
        let relative = format!("{prefix}/reason14.etl");
        let path = state.path(self.run_dir().join(&relative))?;
        let partial = state.path(self.job.scratch().join("reason14.etl.partial"))?;
        // Run jobs do not create scratch up front (#587 native: ENOENT here on b0024).
        fs::create_dir_all(partial.parent().expect("scratch parent"))?;
        let mut file = fs::File::create(&partial)?;
        let reply = call(
            self.runner
                .as_mut()
                .ok_or_else(|| invalid("trace runner disconnected"))?,
            "trace",
            json!({"action":"stop","name":name}),
            120_000,
            Transfers {
                payload: Some(&mut file),
                ..Transfers::default()
            },
        )?;
        let bytes = file.metadata()?.len();
        if reply["format"] != "etl" || bytes == 0 {
            return Err(invalid("reason14 trace did not return an ETL"));
        }
        file.sync_all()?;
        let sha256 = crate::sha256_file(&partial)?;
        fs::create_dir_all(path.parent().expect("trace parent"))?;
        fs::rename(&partial, path)?;
        self.job.result_mut().evidence.push(Evidence {
            path: relative.clone(),
            sha256,
            bytes,
            kind: "trace".into(),
        });
        Ok(relative)
    }

    fn reference(
        &mut self,
        index: usize,
        manifest: &TestManifest,
        package: &Package,
        outputs: &GuestOutputs,
        evidence: &mut Vec<String>,
    ) -> StepResult<reference_cache::Entry> {
        let (artifact_path, path) = test_program(manifest, package)?;
        let mut measured = manifest.clone();
        if manifest.reference_args.is_empty() {
            let kind = match manifest.reference {
                manifests::Reference::Warp => "warp",
                manifests::Reference::BasicRender => "basic-render",
                manifests::Reference::None => return Err(invalid("missing reference kind").into()),
            };
            measured.args.extend(["--reference".into(), kind.into()]);
        } else {
            measured.args.extend(manifest.reference_args.iter().cloned());
        }
        measured.expected_exit = Some(0);
        measured.legacy_exit_line = Some(true);
        let identity = reference_identity::resolve(self.runner()?, path, manifest.reference, manifest.session)?;
        let state = self.dispatch.state;
        let key = if let Some(identity) = identity.filter(|_| manifest.support_files.is_empty()) {
            let binary = package
                .artifact
                .files
                .iter()
                .find(|file| file.path == artifact_path)
                .ok_or_else(|| invalid("missing bound reference executable"))?;
            Some(
                reference_cache::key(reference_cache::KeyInput {
                    binary_sha256: &binary.sha256,
                    argv: &measured.args,
                    windows_build: reference_windows_build(&identity.windows_build)?,
                    kind: identity.kind,
                    description: &identity.description,
                    vendor_id: identity.vendor_id,
                    device_id: identity.device_id,
                    session: identity.session,
                })?
                .0,
            )
        } else {
            None
        };
        let prefix = format!("evidence/tests/{}/reference", manifest.name);
        if let Some(key) = &key
            && let Some(entry) = reference_cache::lookup(state, key)?
        {
            evidence.push(self.evidence(format!("{prefix}/stdout.txt"), &entry.capture.stdout, "log")?);
            evidence.push(self.evidence(format!("{prefix}/stderr.txt"), &entry.capture.stderr, "log")?);
            self.reference_exit(&prefix, Some(entry.capture.exit_code), evidence)?;
            if judge_without_reference(&measured, &entry.capture.stdout, Some(entry.capture.exit_code)).status
                != verdict::Status::Pass
            {
                return Err(StepError::infra("cached reference capture failed"));
            }
            self.bind_reference(index, key, true)?;
            return Ok(entry);
        }

        let deadline = Instant::now() + Duration::from_secs(u64::from(manifest.timeout_s));
        let env = outputs.prepare_reference(self.runner()?, deadline)?;
        let capture = self.exec(&measured, package, Some(&env), &prefix, evidence, Some(deadline))?;
        self.reference_exit(&prefix, capture.exit, evidence)?;
        let truncated = capture.stdout_truncated || capture.stderr_truncated;
        if truncated {
            let receipt = format!(
                "stdout_truncated={}\nstderr_truncated={}\n",
                capture.stdout_truncated, capture.stderr_truncated
            );
            evidence.push(self.evidence(format!("{prefix}/truncation.txt"), receipt.as_bytes(), "log")?);
        }
        let exit = capture.exit.and_then(|code| i32::try_from(code).ok());
        let accepted =
            !truncated && judge_without_reference(&measured, &capture.stdout, exit).status == verdict::Status::Pass;
        let files = state.path(self.job.scratch().join(format!("reference-{}", manifest.name)))?;
        fs::create_dir_all(files.parent().expect("reference scratch parent"))?;
        if capture.exit.is_some() {
            outputs.collect(self.runner()?, &files, deadline)?;
        }
        if !accepted {
            if files.is_dir() {
                self.retain_reference_files(&prefix, &files, evidence)?;
            }
            return Err(StepError::infra("reference capture failed"));
        }

        let capture = reference_cache::Capture {
            stdout: capture.stdout,
            stderr: capture.stderr,
            exit_code: 0,
        };
        if let Some(key) = key {
            let job_id = &self.job.result_mut().job_id;
            let entry = reference_cache::publish(state, &key, job_id, &capture, Some(&files))?;
            self.bind_reference(index, &key, false)?;
            Ok(entry)
        } else {
            Ok(reference_cache::Entry { capture, files })
        }
    }

    fn reference_exit(
        &mut self,
        prefix: &str,
        exit: Option<impl std::fmt::Debug>,
        evidence: &mut Vec<String>,
    ) -> io::Result<()> {
        evidence.push(self.evidence(format!("{prefix}/exit.txt"), format!("{exit:?}\n").as_bytes(), "log")?);
        Ok(())
    }

    fn retain_reference_files(&mut self, prefix: &str, files: &Path, evidence: &mut Vec<String>) -> io::Result<()> {
        let state = self.dispatch.state;
        let directory = self.run_dir();
        let prefix = format!("{prefix}/files");
        let target = state.path(directory.join(&prefix))?;
        let mut entries = Vec::new();
        for file in crate::reference_files::inspect(files)? {
            let source: PathBuf = file.components.iter().collect();
            entries.push(Evidence {
                path: format!("{prefix}/{}", file.components.join("/")),
                sha256: crate::sha256_file(files.join(source))?,
                bytes: file.bytes,
                kind: "capture".into(),
            });
        }
        fs::rename(files, target)?;
        evidence.extend(entries.iter().map(|entry| entry.path.clone()));
        self.job.result_mut().evidence.extend(entries);
        Ok(())
    }

    fn bind_reference(&mut self, index: usize, key: &str, reused: bool) -> io::Result<()> {
        let mut binding = self.job.result_mut().binding_block()?;
        if !binding.reference_capture_keys.iter().any(|bound| bound == key) {
            binding.reference_capture_keys.push(key.into());
            self.job.record_binding(&binding)?;
        }
        let reference = &mut self.block.tests[index].reference;
        reference.capture_key = Some(key.into());
        reference.reused = reused;
        Ok(())
    }

    fn plan_steps(
        &mut self,
        manifest: &TestManifest,
        package: &Package,
        evidence: &mut Vec<String>,
        deadline: Option<Instant>,
    ) -> StepResult<bool> {
        let prefix = format!("evidence/tests/{}", manifest.name);
        for step in &manifest.steps {
            if step == manifests::REASON14_TRACE {
                // Start after preconditions and any reference run, immediately before the workload.
                continue;
            }
            self.boundary(step)?;
            if step == "trace:d3d-probe" {
                // The runner owns the trace across launch and process exit.
                continue;
            }
            let start = Instant::now();
            if step == "restart" {
                self.restart(deadline)?;
            } else if let Some(name) = step.strip_prefix("run:") {
                let prerequisite = &self.dispatch.plan.manifests[name].0;
                let capture = self.exec(
                    prerequisite,
                    package,
                    None,
                    &format!("{prefix}/prerequisite-{name}"),
                    evidence,
                    deadline,
                )?;
                let checked = judge_prerequisite(prerequisite, &capture);
                self.timing(
                    step,
                    start,
                    if checked.status == verdict::Status::Pass {
                        Status::Pass
                    } else {
                        Status::Fail
                    },
                );
                if checked.status != verdict::Status::Pass {
                    return Ok(false);
                }
            } else if let Some(seconds) = step.strip_prefix("soak:") {
                let seconds: u64 = seconds.parse().map_err(StepError::infra)?;
                let duration = Duration::from_secs(seconds);
                if step_budget(duration, deadline)? < duration {
                    return Err(StepError::infra("manifest soak exceeds the remaining test deadline"));
                }
                let end = start + duration;
                while let Some(remaining) = end.checked_duration_since(Instant::now()) {
                    self.boundary(step)?;
                    std::thread::sleep(remaining.min(Duration::from_secs(1)));
                }
                self.timing(step, start, Status::Pass);
            } else if let Some(flags) = step.strip_prefix("verifier:") {
                let driver = package
                    .artifact
                    .files
                    .iter()
                    .find(|file| file.role == "sys" && file.path.starts_with("package/"))
                    .and_then(|file| file.path.rsplit('/').next())
                    .ok_or_else(|| invalid("artifact missing verifier driver"))?;
                let flags = flags.strip_prefix("0x").unwrap_or(flags);
                let args = json!({"action":"set","flags":format!("0x{flags}"),"drivers":[driver]});
                let runner = self.runner()?;
                if let Some(deadline) = deadline {
                    let budget = binding_budget(Instant::now(), deadline)?.min(120_000);
                    response(runner.call_until("verifier", args, budget, deadline))?;
                } else {
                    call(runner, "verifier", args, 120_000, Transfers::default())?;
                }
                self.restart(deadline)?;
            } else {
                return Err(StepError::infra(format!("unsupported plan step {step}")));
            }
        }
        Ok(true)
    }

    fn precondition(
        &mut self,
        manifest: &TestManifest,
        package: &Package,
        child: &Child,
        deadline: Option<Instant>,
        evidence: &mut Vec<String>,
    ) -> StepResult<()> {
        self.boundary("precondition")?;
        let start = Instant::now();
        let reply = match manifest.precondition {
            manifests::Precondition::None => return Ok(()),
            manifests::Precondition::DriverCode0 => {
                let runner = self.runner()?;
                let inventory = match deadline {
                    Some(deadline) => response(runner.call_until(
                        "adapters",
                        json!({}),
                        binding_budget(Instant::now(), deadline)?.min(120_000),
                        deadline,
                    )),
                    None => call(runner, "adapters", json!({}), 120_000, Transfers::default()),
                };
                inventory.and_then(|inventory| {
                    let adapter = inventory["adapters"]
                        .as_array()
                        .into_iter()
                        .flatten()
                        .find(|adapter| {
                            adapter["instance_id"]
                                .as_str()
                                .is_some_and(|id| id.eq_ignore_ascii_case(&child.instance_id))
                        })
                        .ok_or_else(|| {
                            invalid(format!(
                                "{} precondition failed: adapter {} not found",
                                manifest.name, child.instance_id
                            ))
                        })?;
                    let observed = json!({
                        "instance_id": adapter["instance_id"],
                        "luid": adapter["luid"],
                        "problem_code": adapter["problem_code"],
                    });
                    evidence.push(self.evidence(
                        format!("evidence/tests/{}/precondition.json", manifest.name),
                        &serde_json::to_vec(&observed)?,
                        "log",
                    )?);
                    if observed["problem_code"] == 0 {
                        Ok(true)
                    } else {
                        Err(invalid(format!(
                            "{} precondition failed: adapter {} problem_code {}",
                            manifest.name, child.instance_id, observed["problem_code"]
                        )))
                    }
                })
            }
            manifests::Precondition::Desktop => {
                let umd = package
                    .artifact
                    .files
                    .iter()
                    .find(|file| file.role == "umd" && file.path.ends_with(".dll"))
                    .and_then(|file| file.path.rsplit('/').next())
                    .ok_or_else(|| invalid("artifact missing desktop UMD"))?;
                let cap = start + Duration::from_secs(120);
                let deadline = deadline.map_or(cap, |deadline| deadline.min(cap));
                let runner = self.runner()?;
                wait_for_desktop(deadline, |budget| {
                    response(runner.call_until("desktop", json!({"umd_name":umd}), budget, deadline))
                })
            }
        };
        let reply = reply.and_then(|ready| {
            if ready {
                Ok(())
            } else {
                Err(invalid(format!("{} precondition failed", manifest.name)))
            }
        });
        self.io_step("precondition", start, reply, "runner-lost")
    }

    fn exec(
        &mut self,
        manifest: &TestManifest,
        package: &Package,
        env: Option<&BTreeMap<String, String>>,
        prefix: &str,
        evidence: &mut Vec<String>,
        deadline: Option<Instant>,
    ) -> StepResult<Capture> {
        let (_, path) = test_program(manifest, package)?;
        if let Some(mode) = manifest.d3d_probe_mode() {
            return self.exec_d3d_probe(manifest, path, mode, prefix, evidence, deadline);
        }
        let cwd = path
            .rsplit_once('\\')
            .map(|(dir, _)| dir)
            .ok_or_else(|| invalid("test path has no guest directory"))?;
        let mut capture = Capture {
            stdout: vec![],
            stderr: vec![],
            exit: None,
            stdout_truncated: false,
            stderr_truncated: false,
        };
        let args = json!({
            "path":path,"args":manifest.args,"env":env.map_or_else(|| json!({"ROUNDS_OUT_DIR":cwd}), |env| json!(env)),
            "cwd":cwd,"session":session(manifest.session),"stdin":null,
        });
        let transfers = Transfers {
            stdout: Some(&mut capture.stdout),
            stderr: Some(&mut capture.stderr),
            ..Transfers::default()
        };
        let runner = self.runner()?;
        let timeout = Duration::from_secs(u64::from(manifest.timeout_s));
        let reply = if let Some(deadline) = deadline {
            runner.call_within("exec", args, deadline.min(Instant::now() + timeout), transfers)
        } else {
            runner.call("exec", args, timeout.as_millis() as u64, transfers, |_| Ok(()))
        };
        evidence.push(self.evidence(format!("{prefix}/stdout.txt"), &capture.stdout, "log")?);
        evidence.push(self.evidence(format!("{prefix}/stderr.txt"), &capture.stderr, "log")?);
        match reply {
            Ok(Ok(reply)) => {
                capture.exit = Some(
                    reply["exit_code"]
                        .as_u64()
                        .and_then(|code| code.try_into().ok())
                        .ok_or_else(|| invalid("runner exec missing exit code"))?,
                );
                capture.stdout_truncated = reply["stdout_truncated"] == true;
                capture.stderr_truncated = reply["stderr_truncated"] == true;
            }
            Ok(Err(refusal)) if refusal.code == ErrorCode::Timeout => {
                self.event("timeout", &manifest.name, refusal.message);
            }
            other => {
                let error = response(other).unwrap_err();
                self.event(
                    if error.kind() == io::ErrorKind::TimedOut {
                        "timeout"
                    } else {
                        "runner-lost"
                    },
                    &manifest.name,
                    &error,
                );
                return Err(error.into());
            }
        }
        if prefix.contains("/prerequisite-") {
            evidence.push(self.evidence(
                format!("{prefix}/exit.txt"),
                format!("{:?}\n", capture.exit).as_bytes(),
                "log",
            )?);
        }
        Ok(capture)
    }

    fn exec_d3d_probe(
        &mut self,
        manifest: &TestManifest,
        path: &str,
        mode: &str,
        prefix: &str,
        evidence: &mut Vec<String>,
        deadline: Option<Instant>,
    ) -> StepResult<Capture> {
        let end = Instant::now() + Duration::from_secs(u64::from(manifest.timeout_s));
        let mut trace = Vec::new();
        let reply = response(self.runner()?.call_within(
            "trace",
            json!({"action":"d3d-probe","probe":path,"mode":mode}),
            deadline.map_or(end, |limit| end.min(limit)),
            Transfers {
                payload: Some(&mut trace),
                ..Transfers::default()
            },
        ));
        let reply = match reply {
            Ok(reply) => reply,
            Err(error) if error.kind() == io::ErrorKind::TimedOut => {
                self.event("timeout", &manifest.name, &error);
                return Ok(Capture {
                    stdout: vec![],
                    stderr: vec![],
                    exit: None,
                    stdout_truncated: false,
                    stderr_truncated: false,
                });
            }
            Err(error) => return Err(error.into()),
        };
        let output = |key| {
            reply[key]
                .as_str()
                .map(|text| text.as_bytes().to_vec())
                .ok_or_else(|| invalid("Direct3D probe receipt missing output"))
        };
        let exit = reply["exit_code"]
            .as_u64()
            .and_then(|code| u32::try_from(code).ok())
            .ok_or_else(|| invalid("Direct3D probe receipt missing exit code"))?;
        let stdout = output("stdout")?;
        let stderr = output("stderr")?;
        evidence.push(self.evidence(format!("{prefix}/stdout.txt"), &stdout, "log")?);
        evidence.push(self.evidence(format!("{prefix}/stderr.txt"), &stderr, "log")?);
        evidence.push(self.evidence(format!("{prefix}/images.etl"), &trace, "trace")?);
        let receipt = serde_json::to_vec_pretty(&reply).map_err(io::Error::other)?;
        evidence.push(self.evidence(format!("{prefix}/images.json"), &receipt, "log")?);
        Ok(Capture {
            stdout,
            stderr,
            exit: Some(exit),
            stdout_truncated: false,
            stderr_truncated: false,
        })
    }

    fn pull_guest_evidence(&mut self) -> StepResult<()> {
        let Some(runner) = &self.runner else {
            return Ok(());
        };
        let start = Instant::now();
        let hello = serde_json::to_vec(&json!({"hello": runner.hello}));
        let result = (|| {
            let mut hello = hello?;
            hello.push(b'\n');
            self.evidence("evidence/guest/runner.jsonl".into(), &hello, "log")?;
            let runner = self.runner.as_mut().expect("runner still present");
            if runner.is_closed() {
                return Ok(());
            }
            for file in self
                .dispatch
                .backend
                .pull_guest_evidence(runner, Duration::from_secs(600))?
            {
                self.evidence(file.path, &file.data, &file.kind)?;
            }
            Ok(())
        })();
        self.io_step("guest-evidence", start, result, "runner-lost")
    }

    fn pull_evidence(&mut self) -> StepResult<()> {
        let start = Instant::now();
        let pulled = self.dispatch.backend.pull_evidence(self.slot, Duration::from_secs(600));
        let result = pulled.and_then(|files| {
            for file in files {
                self.evidence(file.path, &file.data, &file.kind)?;
            }
            Ok(())
        });
        self.io_step("evidence-pull", start, result, "host-command-failed")
    }

    fn evidence(&mut self, path: String, data: &[u8], kind: &str) -> io::Result<String> {
        let directory = self.run_dir();
        publish_evidence(self.dispatch.state, &directory, self.job.result_mut(), path, data, kind)
    }

    fn run_dir(&mut self) -> PathBuf {
        PathBuf::from("runs").join(&self.job.result_mut().job_id)
    }

    fn collect_logs(&mut self) -> io::Result<()> {
        let job_dir = self.run_dir();
        self.save_block()?;
        if self.block.ring_log.is_none()
            && let (Some(client), Some(package)) = (&mut self.runner, &self.package_dir)
        {
            let captured = crate::ringlog::collect(
                client,
                self.dispatch.state,
                &job_dir,
                self.job.result_mut(),
                package,
                |_| Ok(()),
            );
            if let Err(error) = captured {
                self.event("runner-lost", "ringlog", error);
            }
            self.block.ring_log = self.job.result_mut().run_block()?.ring_log;
        }
        let eventlog = "evidence/guest/eventlog/System.evtx";
        let result = self.job.result_mut();
        let eventlog_collected = result.evidence.iter().any(|entry| entry.path == eventlog);
        let since = result.started_utc.clone();
        if !eventlog_collected && let Some(client) = &mut self.runner {
            let mut payload = Vec::new();
            let reply = call(
                client,
                "eventlog",
                json!({"channel":"System","since_utc":since}),
                300_000,
                Transfers {
                    payload: Some(&mut payload),
                    ..Transfers::default()
                },
            );
            let collected = reply.and_then(|_| self.evidence(eventlog.into(), &payload, "eventlog"));
            if let Err(error) = collected {
                self.event(
                    if error.kind() == io::ErrorKind::TimedOut {
                        "timeout"
                    } else {
                        "runner-lost"
                    },
                    "eventlog",
                    &error,
                );
            }
        }
        Ok(())
    }
}

/// Download job-time dumps before an interrupted guest can be reset.
pub fn collect_guest_dumps<T: Read + Write>(
    state: &State,
    job: &mut Job<'_>,
    client: &mut Client<T>,
) -> io::Result<()> {
    let run_dir = PathBuf::from("runs").join(&job.result_mut().job_id);
    let report = call(client, "dumps", json!({}), 30_000, Transfers::default())?;
    let dumps = report["dumps"].as_array().ok_or_else(|| invalid("missing dump list"))?;
    let deadline = Instant::now() + Duration::from_secs(300);
    let mut bytes_remaining = 8 * (1_u64 << 30);
    for (index, dump) in dumps.iter().enumerate() {
        let timestamp = dump["mtime_utc"].as_str().ok_or_else(|| invalid("missing dump time"))?;
        if timestamp < job.result_mut().started_utc.as_str() {
            continue;
        }
        let guest_path = dump["guest_path"]
            .as_str()
            .ok_or_else(|| invalid("missing dump path"))?;
        let size = dump["bytes"].as_u64().ok_or_else(|| invalid("missing dump size"))?;
        let remaining = deadline.saturating_duration_since(Instant::now());
        if size > bytes_remaining || remaining.is_zero() {
            return Err(io::Error::other("dump collection budget exhausted"));
        }
        let relative = format!("evidence/guest/dump-{index}.dmp");
        let path = state.path(run_dir.join(&relative))?;
        let scratch = state.path(job.scratch())?;
        fs::create_dir_all(&scratch)?;
        let partial = scratch.join(format!("dump-{index}.partial"));
        let mut file = fs::File::create(&partial)?;
        call(
            client,
            "get",
            json!({"guest_path":guest_path,"max_bytes":size}),
            (remaining.as_millis() as u64).max(1),
            Transfers {
                payload: Some(&mut file),
                ..Transfers::default()
            },
        )?;
        if file.metadata()?.len() != size {
            return Err(invalid("dump size changed during collection"));
        }
        file.sync_all()?;
        let sha256 = crate::sha256_file(&partial)?;
        fs::create_dir_all(path.parent().expect("dump parent"))?;
        fs::rename(&partial, path)?;
        job.result_mut().evidence.push(Evidence {
            path: relative,
            sha256,
            bytes: size,
            kind: "dump".into(),
        });
        bytes_remaining -= size;
    }
    Ok(())
}

fn step_budget(timeout: Duration, deadline: Option<Instant>) -> io::Result<Duration> {
    let budget = deadline.map_or(timeout, |deadline| {
        timeout.min(deadline.saturating_duration_since(Instant::now()))
    });
    if budget.is_zero() {
        return Err(io::Error::new(
            io::ErrorKind::TimedOut,
            "manifest test deadline expired",
        ));
    }
    Ok(budget)
}

fn reason14_start(name: &str) -> Value {
    json!({
        "action": "start",
        "name": name,
        "providers": [
            {"guid":"{802ec45a-1e99-4b83-9920-87c98277ba9d}","keywords":"0xffffffffffffffff","level":4},
            {"guid":"{22fb2cd6-0e7b-422b-a0c7-2fad1fd0e716}","keywords":"0x10","level":4},
        ]
    })
}

fn publish_evidence(
    state: &State,
    directory: &Path,
    document: &mut result::Document,
    path: String,
    data: &[u8],
    kind: &str,
) -> io::Result<String> {
    if !path.starts_with("evidence/") || document.evidence.iter().any(|entry| entry.path == path) {
        return Err(invalid(format!("invalid or duplicate run evidence {path}")));
    }
    state.write(directory.join(&path), data)?;
    document.evidence.push(Evidence {
        path: path.clone(),
        sha256: crate::sha256(data)?,
        bytes: data.len() as u64,
        kind: kind.into(),
    });
    Ok(path)
}

fn wait_for_desktop(deadline: Instant, mut probe: impl FnMut(u64) -> io::Result<Value>) -> io::Result<bool> {
    loop {
        let remaining = deadline.saturating_duration_since(Instant::now());
        if remaining.is_zero() {
            return Ok(false);
        }
        let budget = (remaining.as_millis() as u64).max(1);
        let reply = probe(budget)?;
        if reply["ready"] == true
            && let Some(console) = reply["console_session"].as_u64()
            && reply["dwm"].as_array().is_some_and(|entries| {
                entries
                    .iter()
                    .any(|entry| entry["session_id"].as_u64() == Some(console) && entry["umd_loaded"] == true)
            })
        {
            return Ok(Instant::now() < deadline);
        }
        std::thread::sleep(Duration::from_secs(2).min(deadline.saturating_duration_since(Instant::now())));
    }
}

fn binding_budget(now: Instant, deadline: Instant) -> io::Result<u64> {
    let remaining = deadline.saturating_duration_since(now);
    if remaining.is_zero() {
        Err(io::Error::new(
            io::ErrorKind::TimedOut,
            "binding check deadline expired",
        ))
    } else {
        Ok((remaining.as_millis() as u64).max(1))
    }
}

fn session(session: manifests::Session) -> &'static str {
    match session {
        manifests::Session::System => "system",
        manifests::Session::Interactive => "interactive",
    }
}

fn call<T: Read + Write>(
    client: &mut Client<T>,
    op: &str,
    args: Value,
    timeout_ms: u64,
    transfers: Transfers<'_>,
) -> io::Result<Value> {
    response(client.call(op, args, timeout_ms, transfers, |_| Ok(())))
}

fn response(reply: io::Result<Result<Value, crate::runner_client::Refusal>>) -> io::Result<Value> {
    reply?.map_err(|error| {
        io::Error::new(
            if error.code == ErrorCode::Timeout {
                io::ErrorKind::TimedOut
            } else {
                io::ErrorKind::Other
            },
            format!("{:?}: {}", error.code, error.message),
        )
    })
}

fn test_program<'a>(manifest: &TestManifest, package: &'a Package) -> io::Result<(&'a str, &'a str)> {
    let program = manifest
        .program
        .as_deref()
        .ok_or_else(|| invalid("missing test program"))?;
    package
        .test_paths
        .get_key_value(&format!("tests/{program}"))
        .map(|(artifact, guest)| (artifact.as_str(), guest.as_str()))
        .ok_or_else(|| invalid(format!("missing staged test {program}")))
}

fn reference_windows_build(build: &str) -> io::Result<[u32; 4]> {
    let fields = build
        .split('.')
        .map(str::parse)
        .collect::<Result<Vec<_>, _>>()
        .map_err(|_| invalid("invalid reference Windows build"))?;
    fields
        .try_into()
        .map_err(|_| invalid("reference Windows build must have four components"))
}

fn judge_prerequisite(manifest: &TestManifest, capture: &Capture) -> verdict::Verdict {
    judge_without_reference(
        manifest,
        &capture.stdout,
        capture.exit.and_then(|exit| exit.try_into().ok()),
    )
}

fn judge_without_reference(manifest: &TestManifest, stdout: &[u8], exit: Option<i32>) -> verdict::Verdict {
    let mut manifest = manifest.clone();
    manifest.reference = manifests::Reference::None;
    manifest.compare.clear();
    verdict::judge(&manifest, stdout, exit, None)
}

#[cfg(test)]
mod tests;
