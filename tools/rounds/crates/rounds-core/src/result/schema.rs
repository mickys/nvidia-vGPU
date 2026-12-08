use super::*;
use crate::repro::{Outcome as ReproOutcome, Reason as ReproReason};
use std::collections::{BTreeMap, BTreeSet};
use std::io;
use std::path::{Path, PathBuf};

macro_rules! object {
    ($name:ident { $($(#[$attr:meta])* $field:ident: $ty:ty),* $(,)? }) => {
        #[derive(Clone, Debug, Deserialize, Serialize)]
        pub struct $name { $($(#[$attr])* pub $field: $ty),* }
    };
}

macro_rules! names {
    ($name:ident { $($variant:ident),* $(,)? }) => {
        #[derive(Clone, Copy, Debug, Deserialize, Eq, PartialEq, Serialize)]
        #[serde(rename_all = "kebab-case")]
        pub enum $name { $($variant),* }
    };
}

object!(EdiAdmission {
    checked_utc: String,
    slot: String,
    mem_available_gib: f64,
    slice_cpu_quota: u64,
    slice_cpu_period: u64,
    slice_memory_max_gib: f64,
    planned_vcpus_total: u32,
    planned_mem_gib_total: f64,
    gpu_free_mib: u64,
    disk_free_gib: f64,
});
names!(InfraKind {
    BootRetry,
    FirstBootFailed,
    Timeout,
    HostCommandFailed,
    RunnerLost,
    Cancelled,
    ToolRecovered,
    AdmissionWait,
    XidKnown,
    DiskLimit,
    PushFailed,
    ForeignChange,
    HostInstability,
    InstallError,
    OrphanKilled,
    ClockBehindRegistry,
    ToolchainUnverified,
    RinglogFailed,
    TreeRemoved,
});
names!(EvidenceKind {
    Log,
    Capture,
    Eventlog,
    Dump,
    Ringlog,
    Screenshot,
    Collector,
    Journal,
    Report,
    Trace,
    Other
});

object!(GateBlock {
    cache: GateCache,
    toolchain_check: ToolchainCheck,
    suites: Vec<SuiteVerdict>,
    #[serde(deserialize_with = "nullable")]
    fails_on_base: Option<Vec<BaseVerdict>>,
    #[serde(deserialize_with = "nullable")]
    mutants: Option<Vec<GateMutant>>,
    #[serde(deserialize_with = "nullable")]
    default_unchanged: Option<DefaultUnchanged>,
    #[serde(deserialize_with = "nullable")]
    case_compare: Option<CaseCompare>,
});
object!(ToolchainCheck {
    driver: ToolchainStatus,
    rust: ToolchainStatus
});
object!(ToolchainStatus {
    #[serde(deserialize_with = "nullable")]
    digest: Option<String>,
    status: CheckStatus,
    failures: Vec<CheckFailure>,
});
names!(CheckStatus {
    Verified,
    Absent,
    Failed,
    NotNeeded
});
object!(CheckFailure {
    path: String,
    #[serde(deserialize_with = "nullable")]
    expected: Option<String>,
    #[serde(deserialize_with = "nullable")]
    actual: Option<String>,
});
names!(SkipReason {
    NoDriverToolchain,
    NoRustToolchain,
    CompareUnavailable
});
names!(CaseDetail {
    SuiteMissing,
    CaseMissing,
    CaseDuplicate,
    ProtocolInvalid,
    Timeout
});

#[cfg(test)]
#[test]
fn case_detail_rejects_infra() {
    assert!(serde_json::from_str::<CaseDetail>(r#""infra""#).is_err());
}

object!(GateCache {
    key: String,
    key_text: String,
    hit: bool,
    #[serde(deserialize_with = "nullable")]
    source_job: Option<String>,
});
object!(SuiteVerdict {
    name: String,
    needs: Vec<String>,
    status: SuiteStatus,
    duration_ms: u64,
    #[serde(deserialize_with = "nullable")]
    skip_reason: Option<SkipReason>,
    #[serde(deserialize_with = "nullable")]
    log: Option<FileDigest>,
    #[serde(deserialize_with = "nullable")]
    cases: Option<CaseCounts>,
    failed_cases: Vec<String>,
});
names!(SuiteStatus {
    Pass,
    Fail,
    SkippedMissing,
    Timeout,
    Infra,
    NotRun
});
object!(FileDigest {
    path: String,
    sha256: String
});
object!(CaseCounts {
    total: u64,
    passed: u64,
    failed: u64
});
object!(BaseVerdict {
    case: String,
    status_on_base: BaseStatus,
    accepted: bool,
    #[serde(deserialize_with = "nullable")]
    detail: Option<CaseDetail>,
});
names!(BaseStatus {
    Fail,
    FailBuild,
    Pass,
    NoResult
});
object!(GateMutant {
    name: String,
    test: String,
    applied: bool,
    caught: bool,
    #[serde(deserialize_with = "nullable")]
    test_status: Option<BaseStatus>,
    #[serde(deserialize_with = "nullable")]
    detail: Option<CaseDetail>,
});
object!(DefaultUnchanged { declared_gated: bool, differs: Vec<FileDifference>, candidate_only_profiles: Vec<String>, accepted: bool });
object!(FileDifference {
    path: String,
    #[serde(deserialize_with = "nullable")]
    base_sha256: Option<String>,
    #[serde(deserialize_with = "nullable")]
    candidate_sha256: Option<String>,
    gated: bool,
});
object!(CaseCompare { python_only: Vec<String>, c_only: Vec<String>, disagree: Vec<String>, mutants: Vec<CaseMutant> });
object!(CaseMutant { mutant: String, python_case: String, c_cases: Vec<String>, outcome: CaseOutcome });
names!(CaseOutcome {
    Agree,
    CStricter,
    CWeaker,
    SurvivedBoth
});

object!(BuildBlock {
    #[serde(deserialize_with = "nullable")]
    artifact: Option<Artifact>,
    #[serde(deserialize_with = "nullable")]
    repro: Option<Repro>,
    #[serde(deserialize_with = "nullable")]
    compare: Option<Vec<Compare>>,
    #[serde(deserialize_with = "nullable")]
    compare_unmatched: Option<CompareUnmatched>,
});
object!(CompareUnmatched { candidate_only: Vec<String>, base_only: Vec<String> });
object!(Artifact {
    key: String,
    key_text: String,
    path: String,
    manifest_sha256: String,
    reused: bool,
    versions: ArtifactVersions
});
object!(ArtifactVersions {
    driver_ver: String,
    file_version: String,
    iso_label: String
});
object!(Repro {
    checked: bool,
    identical: bool,
    outcome: ReproOutcome,
    #[serde(deserialize_with = "nullable")]
    reason: Option<ReproReason>,
    #[serde(deserialize_with = "nullable")]
    reason_detail: Option<String>,
    differences: Vec<ReproDifference>,
});
object!(ReproDifference {
    path: String,
    #[serde(deserialize_with = "nullable")]
    sha256_a: Option<String>,
    #[serde(deserialize_with = "nullable")]
    sha256_b: Option<String>,
    #[serde(deserialize_with = "nullable")]
    unsigned_sha256_a: Option<String>,
    #[serde(deserialize_with = "nullable")]
    unsigned_sha256_b: Option<String>,
    masked: bool,
    #[serde(deserialize_with = "nullable")]
    masked_sha256_a: Option<String>,
    #[serde(deserialize_with = "nullable")]
    masked_sha256_b: Option<String>,
});
object!(Compare {
    profile: String,
    base_key: String,
    base_identity: BaseIdentity,
    candidate_tree: String,
    files: Vec<CompareFile>,
    differs: Vec<CompareDifference>,
    #[serde(deserialize_with = "nullable")]
    reason: Option<ReproReason>,
    #[serde(deserialize_with = "nullable")]
    reason_detail: Option<String>,
});
object!(CompareDifference {
    path: String,
    #[serde(deserialize_with = "nullable")]
    base_sha256: Option<String>,
    #[serde(deserialize_with = "nullable")]
    candidate_sha256: Option<String>,
    gated: bool,
    masked: bool,
});
object!(BaseIdentity {
    seq: u64,
    driver_ver: String,
    source_date_epoch: u64
});
object!(CompareFile {
    path: String,
    sha256: String,
    bytes: u64,
    role: CompareRole
});
names!(CompareRole {
    Sys,
    Umd,
    Exe,
    Inf,
    Cat,
    Pdb,
    Iso,
    Installer,
    Test,
    Other
});

object!(Binding {
    artifact_key: String,
    tree: String,
    profile: String,
    binaries: Vec<BoundBinary>,
    #[serde(deserialize_with = "nullable")]
    driver_store_path: Option<String>,
    runner: BoundRunner,
    base_id: String,
    base_recorded: bool,
    windows_build: String,
    host: BoundHost,
    reference_capture_keys: Vec<String>,
    #[serde(deserialize_with = "nullable")]
    tree_is_ancestor_of_candidate: Option<bool>,
    checked_utc: String,
});
impl Binding {
    pub(crate) fn verdict_override(&self, verdict: Status, requested_tree: &str) -> Option<&'static str> {
        if verdict == Status::Quarantined || !self.invalid_for(requested_tree) {
            return None;
        }
        Some(if self.base_recorded {
            "binary binding mismatch"
        } else {
            "base is unrecorded"
        })
    }

    pub(crate) fn invalid_for(&self, requested_tree: &str) -> bool {
        !self.base_recorded
            || self.tree != requested_tree
            || self
                .binaries
                .iter()
                .any(|binary| !binary.r#match || binary.guest_path.is_none() || binary.sha256.is_none())
    }
}

object!(BoundBinary {
    role: BinaryRole,
    #[serde(deserialize_with = "nullable")]
    guest_path: Option<String>,
    #[serde(deserialize_with = "nullable")]
    sha256: Option<String>,
    expected_sha256: String,
    r#match: bool
});
names!(BinaryRole {
    Sys,
    Umd,
    Exe,
    Runner,
    SupportFile
});
object!(BoundRunner {
    tool_id: String,
    sha256: String
});
object!(BoundHost {
    nvidia_driver_version: String,
    vgpu_manager_version: String,
    mdev_type: String
});

object!(RunBlock {
    slot: String,
    base_id: String,
    #[serde(deserialize_with = "nullable")]
    snapshot: Option<Snapshot>,
    cold: bool,
    tests: Vec<TestVerdict>,
    collectors: Vec<Collector>,
    #[serde(deserialize_with = "nullable")]
    ring_log: Option<RingLog>,
    #[serde(deserialize_with = "nullable")]
    batch: Option<Batch>,
    #[serde(deserialize_with = "nullable")]
    quarantine: Option<Quarantine>,
});
impl RunBlock {
    pub(crate) fn verdict_status(&self) -> Status {
        let worst = self
            .tests
            .iter()
            .map(|test| match test.status {
                TestStatus::Pass | TestStatus::NotRun => 0,
                TestStatus::Fail => 1,
                TestStatus::Infra => 2,
                TestStatus::Invalid => 3,
                TestStatus::Quarantined => 4,
            })
            .max()
            .unwrap_or(0);
        [
            Status::Pass,
            Status::Fail,
            Status::Infra,
            Status::Invalid,
            Status::Quarantined,
        ][worst]
    }

    pub(super) fn allows_null_binding(&self, status: Status) -> bool {
        matches!(status, Status::Infra | Status::Quarantined)
            && self.tests.iter().all(|test| test.status == TestStatus::NotRun)
    }
}

object!(Snapshot {
    key: String,
    used: bool
});
object!(TestVerdict {
    name: String,
    manifest_sha256: String,
    session: String,
    profile: String,
    reference: Reference,
    status: TestStatus,
    #[serde(deserialize_with = "nullable")]
    exit_code: Option<i32>,
    expected_exit: i32,
    exit_line_ok: bool,
    attempt: u32,
    judged_lines: Vec<JudgedLine>,
    unmatched_patterns: Vec<String>,
    duration_ms: u64,
    evidence: Vec<String>,
});
names!(TestStatus {
    Pass,
    Fail,
    Invalid,
    Infra,
    Quarantined,
    NotRun
});
object!(Reference {
    kind: ReferenceKind,
    #[serde(deserialize_with = "nullable")]
    capture_key: Option<String>,
    reused: bool,
});
names!(ReferenceKind {
    Warp,
    BasicRender,
    None
});
object!(JudgedLine {
    pattern: String,
    line: String,
    #[serde(deserialize_with = "nullable")]
    reference_line: Option<String>,
    ok: bool,
});
object!(Collector { name: String, version: String, status: String, outputs: Vec<String> });
object!(RingLog {
    path: String,
    sha256: String,
    events: u64
});
object!(Batch { refs: Vec<String>, attribution: Vec<Attribution>, bisect_steps: u32 });
object!(Attribution {
    test: String,
    r#ref: String,
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    carried: bool,
});
object!(Quarantine {
    reason: QuarantineReason,
    #[serde(deserialize_with = "nullable")]
    xid: Option<u32>,
    #[serde(deserialize_with = "nullable")]
    pid: Option<u32>,
    #[serde(deserialize_with = "nullable")]
    mdev: Option<String>,
    #[serde(deserialize_with = "nullable")]
    journal: Option<String>,
});
names!(QuarantineReason {
    Xid,
    XidUnattributed,
    ForeignChange,
    UncertainGuest
});

object!(MergeBlock { refs: Vec<MergedRef>, main_before: String, main_after: String, pushed: bool });
object!(MergedRef {
    r#ref: String,
    old_tree: String,
    new_tree: String,
    patch_id: String,
    review_id: String,
    carried_review: bool,
    gate_job: String,
    commit: String
});
object!(BaseBlock {
    #[serde(deserialize_with = "Deserialize::deserialize")]
    base_id: Option<String>,
    recipe: String,
    recipe_sha256: String,
    #[serde(deserialize_with = "Deserialize::deserialize")]
    components: Option<crate::base::Components>,
    #[serde(deserialize_with = "Deserialize::deserialize")]
    gate: Option<BaseGate>,
});
object!(BaseGate {
    result: BaseGateResult,
    ts: String,
    detail: BaseGateDetail,
    mismatches: Vec<BasePin>,
});
names!(BaseGateResult { Pass, Fail });
object!(BaseGateDetail { pins: Vec<BasePin> });
object!(BasePin {
    pin: String,
    expected: Value,
    actual: Value
});
object!(ChildBlock {
    slot: String,
    action: ChildAction,
    domain_state_before: String,
    domain_state_after: String,
    attempts: u32,
    host_exit: i32,
    #[serde(deserialize_with = "nullable")]
    runner_check: Option<RunnerCheck>,
});
names!(ChildAction {
    Reset,
    Start,
    Stop,
    Status,
    RunnerCheck,
    Define
});
object!(RunnerCheck { cases: Vec<RunnerCase>, hello: BTreeMap<String, Value> });
object!(RunnerCase {
    name: String,
    status: RunnerStatus,
    #[serde(deserialize_with = "nullable")]
    detail: Option<String>,
    duration_ms: u64,
});
names!(RunnerStatus { Pass, Fail, Skipped });
object!(SelfBlock { commit: String, tool_id: String, binaries: Vec<SelfBinary>, config: Vec<SelfConfig>, switched_current: bool });
object!(SelfBinary {
    name: String,
    sha256: String,
    bytes: u64
});
object!(SelfConfig {
    name: String,
    sha256: String
});

fn invalid(message: impl Into<String>) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, message.into())
}

fn typed<T: serde::de::DeserializeOwned>(value: &Value) -> io::Result<T> {
    serde_json::from_value(value.clone()).map_err(Into::into)
}

pub(crate) fn evidence_path(path: &str) -> io::Result<()> {
    if path.contains(['\\', ':', '\0'])
        || path
            .split('/')
            .any(|part| matches!(part, "" | "." | "..") || part.ends_with(' '))
    {
        return Err(invalid(format!("invalid evidence path {path:?}")));
    }
    Ok(())
}

#[derive(Debug)]
pub struct MissingRunBinding;

impl std::fmt::Display for MissingRunBinding {
    fn fmt(&self, formatter: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        formatter.write_str("run result is missing binding")
    }
}

impl std::error::Error for MissingRunBinding {}

impl Document {
    /// Decode finished results; check on-disk evidence separately with `verify_evidence`.
    pub fn decode(bytes: &[u8]) -> io::Result<Self> {
        let doc: Self = serde_json::from_slice(bytes)?;
        doc.validate()?;
        Ok(doc)
    }

    pub fn binding_block(&self) -> io::Result<Binding> {
        typed(
            self.binding
                .as_ref()
                .ok_or_else(|| invalid("run result is missing binding"))?,
        )
    }

    pub fn run_block(&self) -> io::Result<RunBlock> {
        typed(self.block.get("run").ok_or_else(|| invalid("missing run block"))?)
    }

    pub(super) fn validate(&self) -> io::Result<()> {
        self.validate_envelope()?;
        if job_id_kind(&self.job_id) != Some(self.kind.as_str()) || !self.request.is_object() {
            return Err(invalid("invalid result job ID, kind or request"));
        }
        if self.kind != "run" && self.binding.is_some() {
            return Err(invalid("binding is only allowed on a run result"));
        }
        if let Some(edi) = &self.admission.edi {
            typed::<EdiAdmission>(edi)?;
        }
        for event in &self.infra_events {
            typed::<InfraKind>(&Value::String(event.kind.clone()))?;
            if let Some(path) = &event.evidence {
                evidence_path(path)?;
            }
        }
        let mut paths = BTreeSet::new();
        for entry in &self.evidence {
            typed::<EvidenceKind>(&Value::String(entry.kind.clone()))?;
            evidence_path(&entry.path)?;
            if !paths.insert(&entry.path) || !is_digest(&entry.sha256) {
                return Err(invalid(format!("invalid evidence entry for {:?}", entry.path)));
            }
        }
        let block = &self.block[&self.kind];
        let measures = [
            self.admission.cpu_percent,
            self.admission.mem_percent,
            self.admission.mem_available_gib,
            self.admission.free_gib,
        ];
        let cache_hit = self.kind == "build"
            && block["artifact"]["reused"].as_bool() == Some(true)
            && block["repro"].is_null()
            && block["compare"].is_null();
        let child_stop = self.kind == "child" && self.request["action"] == "stop";
        if measures.iter().any(Option::is_none) && !(measures.iter().all(Option::is_none) && (cache_hit || child_stop))
        {
            return Err(invalid(
                "null admission measurements require a cache-hit build or child stop",
            ));
        }
        // PT-15 can finish a job in recovery before a producer supplies a block.
        if self.kind != "run" && self.status == Status::Infra && block.as_object().is_some_and(|obj| obj.is_empty()) {
            return Ok(());
        }
        match self.kind.as_str() {
            "gate" => {
                let gate: GateBlock = typed(block)?;
                for suite in &gate.suites {
                    match (&suite.log, suite.status) {
                        (None, SuiteStatus::Infra | SuiteStatus::NotRun) => {}
                        (Some(log), status) if status != SuiteStatus::NotRun => evidence_path(&log.path)?,
                        _ => return Err(invalid("suite log disagrees with suite status")),
                    }
                }
                if self.status == Status::Pass && gate.suites.iter().any(|suite| suite.status != SuiteStatus::Pass) {
                    return Err(invalid("passing gate contains a non-passing suite"));
                }
            }
            "build" => {
                typed::<BuildBlock>(block)?;
            }
            "run" => self.validate_run()?,
            "merge" => {
                typed::<MergeBlock>(block)?;
            }
            "base" => {
                typed::<BaseBlock>(block)?;
            }
            "child" => {
                typed::<ChildBlock>(block)?;
            }
            "self" => {
                typed::<SelfBlock>(block)?;
            }
            #[cfg(test)]
            "test" => {}
            _ => return Err(invalid("unknown result kind")),
        }
        Ok(())
    }

    fn validate_run(&self) -> io::Result<()> {
        let run = self.run_block()?;
        let verdict = run.verdict_status();
        let expected = if self.binding.is_some() {
            if self
                .binding_block()?
                .verdict_override(verdict, &self.inputs.tree)
                .is_some()
            {
                Status::Invalid
            } else {
                verdict
            }
        } else if run.allows_null_binding(self.status) {
            verdict
        } else {
            return Err(io::Error::new(io::ErrorKind::InvalidData, MissingRunBinding));
        };
        // Job-level infrastructure failures and quarantine preserve the recorded test verdicts.
        if !matches!(self.status, Status::Infra | Status::Quarantined) && self.status != expected {
            return Err(invalid("run status disagrees with verdicts or binding"));
        }
        for path in run
            .tests
            .iter()
            .flat_map(|test| &test.evidence)
            .chain(run.collectors.iter().flat_map(|collector| &collector.outputs))
            .chain(run.ring_log.iter().map(|log| &log.path))
            .chain(
                run.quarantine
                    .iter()
                    .filter_map(|quarantine| quarantine.journal.as_ref()),
            )
        {
            evidence_path(path)?;
        }
        Ok(())
    }

    /// Check the digest and byte count of each catalogued file.
    pub fn verify_evidence(&self, job_dir: &Path) -> Vec<BadEvidence> {
        let mut bad = Vec::new();
        for entry in &self.evidence {
            let actual = verify_file(job_dir, &entry.path);
            match actual {
                Ok((digest, _)) if digest != entry.sha256 => bad.push(BadEvidence {
                    path: entry.path.clone(),
                    expected: entry.sha256.clone(),
                    actual: Some(digest),
                }),
                Ok((_, bytes)) if bytes != entry.bytes => bad.push(BadEvidence {
                    path: entry.path.clone(),
                    expected: entry.bytes.to_string(),
                    actual: Some(bytes.to_string()),
                }),
                Err(_) => bad.push(BadEvidence {
                    path: entry.path.clone(),
                    expected: entry.sha256.clone(),
                    actual: None,
                }),
                Ok(_) => {}
            }
        }
        let known = self
            .evidence
            .iter()
            .map(|entry| entry.path.as_str())
            .collect::<BTreeSet<_>>();
        let mut inventory_errors = check_inventory(job_dir, &known).unwrap_or_else(|err| {
            vec![BadEvidence {
                path: "evidence".into(),
                expected: "readable evidence directory".into(),
                actual: Some(err.to_string()),
            }]
        });
        bad.append(&mut inventory_errors);
        bad.sort_by(|a, b| a.path.cmp(&b.path));
        bad
    }
}

fn check_inventory(job_dir: &Path, known: &BTreeSet<&str>) -> io::Result<Vec<BadEvidence>> {
    Ok(evidence_files(job_dir)?
        .into_iter()
        .filter(|path| !known.contains(path.as_str()))
        .map(|path| BadEvidence {
            path,
            expected: "catalogued evidence file".into(),
            actual: None,
        })
        .collect())
}

#[cfg(unix)]
pub(crate) fn recover_evidence(job_dir: &Path, evidence: &mut Vec<Evidence>) -> io::Result<()> {
    let known: BTreeSet<_> = evidence.iter().map(|entry| entry.path.as_str()).collect();
    let mut files = evidence_files(job_dir)?;
    files.sort_unstable();
    let recovered = files
        .into_iter()
        .filter(|path| !known.contains(path.as_str()))
        .map(|path| {
            let (sha256, bytes) = verify_file(job_dir, &path)?;
            Ok(Evidence {
                path,
                sha256,
                bytes,
                kind: "other".into(),
            })
        })
        .collect::<io::Result<Vec<_>>>()?;
    evidence.extend(recovered);
    Ok(())
}

fn evidence_files(job_dir: &Path) -> io::Result<Vec<String>> {
    let root = job_dir.join("evidence");
    match root.symlink_metadata() {
        Ok(meta) if !meta.file_type().is_dir() => return Err(invalid("invalid evidence directory")),
        Ok(_) => {}
        Err(err) if err.kind() == io::ErrorKind::NotFound => return Ok(Vec::new()),
        Err(err) => return Err(err),
    }
    let mut files = Vec::new();
    let mut dirs = vec![(root, "evidence".to_owned())];
    while let Some((dir, relative)) = dirs.pop() {
        for entry in dir.read_dir()? {
            let entry = entry?;
            let name = entry.file_name();
            let name = name.to_str().ok_or_else(|| invalid("non-UTF-8 evidence path"))?;
            let path = format!("{relative}/{name}");
            if entry.file_type()?.is_dir() {
                dirs.push((entry.path(), path));
            } else {
                files.push(path);
            }
        }
    }
    Ok(files)
}

fn is_digest(value: &str) -> bool {
    value.len() == 64 && value.bytes().all(|byte| matches!(byte, b'0'..=b'9' | b'a'..=b'f'))
}

object!(BadEvidence {
    path: String,
    expected: String,
    #[serde(deserialize_with = "nullable")]
    actual: Option<String>,
});

fn verify_file(job_dir: &Path, path: &str) -> io::Result<(String, u64)> {
    use sha2::{Digest, Sha256};
    evidence_path(path)?;
    let mut resolved = PathBuf::from(job_dir);
    for part in path.split('/') {
        resolved.push(part);
        if resolved.symlink_metadata()?.is_symlink() {
            return Err(invalid("symlink in evidence path"));
        }
    }
    if !resolved.canonicalize()?.starts_with(job_dir.canonicalize()?) {
        return Err(invalid("evidence escapes the job directory"));
    }
    if !resolved.metadata()?.is_file() {
        return Err(invalid("evidence is not a regular file"));
    }
    let mut sha = Sha256::new();
    let bytes = io::copy(&mut std::fs::File::open(resolved)?, &mut sha)?;
    Ok((format!("{:x}", sha.finalize()), bytes))
}

#[cfg(test)]
mod reader_tests {
    use super::*;

    object!(FutureObject { count: u64 });
    object!(AdditiveFields {
        #[serde(default)]
        future_count: u64,
        #[serde(default, skip_serializing_if = "Option::is_none")]
        future_object: Option<FutureObject>,
    });

    #[test]
    fn absent_additive_fields_use_scalar_default_and_leave_object_absent() {
        let fields: AdditiveFields = typed(&serde_json::json!({"unknown": true})).unwrap();
        assert_eq!(fields.future_count, 0);
        assert!(fields.future_object.is_none());
        assert_eq!(
            serde_json::to_value(fields).unwrap(),
            serde_json::json!({"future_count": 0})
        );
        let fields: AdditiveFields =
            typed(&serde_json::json!({"future_object": {"count": 1, "unknown": true}})).unwrap();
        assert_eq!(fields.future_object.unwrap().count, 1);
        assert!(typed::<AdditiveFields>(&serde_json::json!({"future_count": null})).is_err());
        assert!(typed::<AdditiveFields>(&serde_json::json!({"future_object": {}})).is_err());
    }
}
