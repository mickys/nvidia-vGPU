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
    cache: GateCache, toolchain_check: Option<ToolchainCheck>, suites: Vec<SuiteVerdict>, fails_on_base: Option<Vec<BaseVerdict>>,
    mutants: Option<Vec<GateMutant>>, default_unchanged: Option<DefaultUnchanged>,
    case_compare: Option<CaseCompare>,
});
object!(ToolchainCheck {
    driver: ToolchainStatus,
    rust: ToolchainStatus
});
object!(ToolchainStatus { digest: Option<String>, status: CheckStatus, failures: Vec<CheckFailure> });
names!(CheckStatus {
    Verified,
    Absent,
    Failed,
    NotNeeded
});
object!(CheckFailure { path: String, expected: Option<String>, actual: Option<String> });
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

object!(GateCache { key: String, key_text: String, hit: bool, source_job: Option<String> });
object!(SuiteVerdict {
    name: String, needs: Vec<String>, status: SuiteStatus, duration_ms: u64,
    skip_reason: Option<SkipReason>, log: FileDigest, cases: Option<CaseCounts>, failed_cases: Vec<String>,
});
names!(SuiteStatus {
    Pass,
    Fail,
    SkippedMissing,
    Timeout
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
    test_status: Option<BaseStatus>,
    detail: Option<CaseDetail>,
});
object!(DefaultUnchanged { declared_gated: bool, differs: Vec<FileDifference>, #[serde(default)] candidate_only_profiles: Vec<String>, accepted: bool });
object!(FileDifference { path: String, base_sha256: Option<String>, candidate_sha256: Option<String>, gated: bool });
object!(CaseCompare { python_only: Vec<String>, c_only: Vec<String>, disagree: Vec<String>, mutants: Vec<CaseMutant> });
object!(CaseMutant { mutant: String, python_case: String, c_cases: Vec<String>, outcome: CaseOutcome });
names!(CaseOutcome {
    Agree,
    CStricter,
    CWeaker,
    SurvivedBoth
});

object!(BuildBlock { artifact: Artifact, repro: Option<Repro>, compare: Option<Vec<Compare>>, compare_unmatched: Option<CompareUnmatched> });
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
object!(Repro { checked: bool, identical: bool, outcome: Option<ReproOutcome>, reason: Option<ReproReason>, reason_detail: Option<String>, differences: Vec<ReproDifference> });
object!(ReproDifference {
    path: String, sha256_a: Option<String>, sha256_b: Option<String>,
    unsigned_sha256_a: Option<String>, unsigned_sha256_b: Option<String>,
    #[serde(default)] masked: bool, masked_sha256_a: Option<String>, masked_sha256_b: Option<String>,
});
object!(Compare {
    profile: String, base_key: String, base_identity: BaseIdentity, candidate_tree: String,
    files: Vec<CompareFile>, differs: Vec<CompareDifference>, reason: Option<ReproReason>, reason_detail: Option<String>,
});
object!(CompareDifference {
    path: String, base_sha256: Option<String>, candidate_sha256: Option<String>, gated: bool,
    #[serde(default)] masked: bool,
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
    artifact_key: String, tree: String, profile: String, binaries: Vec<BoundBinary>,
    driver_store_path: String, runner: BoundRunner, base_id: String, base_recorded: bool,
    windows_build: String, host: BoundHost, reference_capture_keys: Vec<String>,
    tree_is_ancestor_of_candidate: Option<bool>, checked_utc: String,
});
object!(BoundBinary {
    role: BinaryRole,
    guest_path: String,
    sha256: String,
    expected_sha256: String,
    r#match: bool
});
names!(BinaryRole { Sys, Umd, Exe, Runner });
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
    slot: String, base_id: String, snapshot: Option<Snapshot>, cold: bool, tests: Vec<TestVerdict>,
    collectors: Vec<Collector>, ring_log: Option<RingLog>, batch: Option<Batch>, quarantine: Option<Quarantine>,
});
object!(Snapshot {
    key: String,
    used: bool
});
object!(TestVerdict {
    name: String, manifest_sha256: String, session: String, profile: String, reference: Reference,
    status: TestStatus, exit_code: Option<i32>, expected_exit: i32, exit_line_ok: bool, attempt: u32,
    judged_lines: Vec<JudgedLine>, unmatched_patterns: Vec<String>, duration_ms: u64, evidence: Vec<String>,
});
names!(TestStatus {
    Pass,
    Fail,
    Invalid,
    Infra,
    Quarantined,
    NotRun
});
object!(Reference { kind: ReferenceKind, capture_key: Option<String>, reused: bool });
names!(ReferenceKind {
    Warp,
    BasicRender,
    None
});
object!(JudgedLine { pattern: String, line: String, reference_line: Option<String>, ok: bool });
object!(Collector { name: String, version: String, status: String, outputs: Vec<String> });
object!(RingLog {
    path: String,
    sha256: String,
    events: u64
});
object!(Batch { refs: Vec<String>, attribution: Vec<Attribution>, bisect_steps: u32 });
object!(Attribution {
    test: String,
    r#ref: String
});
object!(Quarantine { reason: QuarantineReason, xid: Option<u32>, pid: Option<u32>, mdev: Option<String>, journal: Option<String> });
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
object!(ChildBlock { slot: String, action: ChildAction, domain_state_before: String, domain_state_after: String, attempts: u32, host_exit: i32, runner_check: Option<RunnerCheck> });
names!(ChildAction {
    Reset,
    Start,
    Stop,
    Status,
    RunnerCheck,
    Define
});
object!(RunnerCheck { cases: Vec<RunnerCase>, hello: BTreeMap<String, Value> });
object!(RunnerCase { name: String, status: RunnerStatus, detail: Option<String>, duration_ms: u64 });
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

fn evidence_path(path: &str) -> io::Result<()> {
    if path.contains(['\\', ':', '\0'])
        || path
            .split('/')
            .any(|part| matches!(part, "" | "." | "..") || part.ends_with(' '))
    {
        return Err(invalid(format!("invalid evidence path {path:?}")));
    }
    Ok(())
}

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
        if measures.iter().any(Option::is_none)
            && !(measures.iter().all(Option::is_none)
                && self.kind == "build"
                && block["artifact"]["reused"].as_bool() == Some(true)
                && block["repro"].is_null()
                && block["compare"].is_null())
        {
            return Err(invalid("null admission measurements require a cache-hit build"));
        }
        // PT-15 can finish a job in recovery before a producer supplies a block.
        if self.kind != "run" && self.status == Status::Infra && block.as_object().is_some_and(|obj| obj.is_empty()) {
            return Ok(());
        }
        match self.kind.as_str() {
            "gate" => {
                let gate: GateBlock = typed(block)?;
                for suite in &gate.suites {
                    evidence_path(&suite.log.path)?;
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
        let binding = self.binding_block()?;
        let worst = run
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
        let status = [
            Status::Pass,
            Status::Fail,
            Status::Infra,
            Status::Invalid,
            Status::Quarantined,
        ][worst];
        let invalid_binding = !binding.base_recorded
            || binding.tree != self.inputs.tree
            || binding.binaries.iter().any(|binary| !binary.r#match);
        let expected = if invalid_binding && status != Status::Quarantined {
            Status::Invalid
        } else {
            status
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
    let root = job_dir.join("evidence");
    match root.symlink_metadata() {
        Ok(meta) if !meta.file_type().is_dir() => return Err(invalid("invalid evidence directory")),
        Ok(_) => {}
        Err(err) if err.kind() == io::ErrorKind::NotFound => return Ok(Vec::new()),
        Err(err) => return Err(err),
    }
    let mut bad = Vec::new();
    let mut dirs = vec![(root, "evidence".to_owned())];
    while let Some((dir, relative)) = dirs.pop() {
        for entry in dir.read_dir()? {
            let entry = entry?;
            let name = entry.file_name();
            let name = name.to_str().ok_or_else(|| invalid("non-UTF-8 evidence path"))?;
            let path = format!("{relative}/{name}");
            let kind = entry.file_type()?;
            if kind.is_dir() {
                dirs.push((entry.path(), path));
            } else if !known.contains(path.as_str()) {
                bad.push(BadEvidence {
                    path,
                    expected: "catalogued evidence file".into(),
                    actual: None,
                });
            }
        }
    }
    Ok(bad)
}

fn is_digest(value: &str) -> bool {
    value.len() == 64 && value.bytes().all(|byte| matches!(byte, b'0'..=b'9' | b'a'..=b'f'))
}

object!(BadEvidence { path: String, expected: String, actual: Option<String> });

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
