use super::*;
use crate::gate::{DEFAULT_UNCHANGED_LOG, DefaultUnchangedOutcome, HookError, Side};
use crate::job::WineStop;
use serde::Serialize;
use serde_json::Value;

pub struct Compare<'a> {
    pub base: &'a str,
    pub profiles: Vec<&'a str>,
}

struct Plan {
    pub base: Tree,
    pub(super) profiles: Vec<(Profile, Profile)>,
    unmatched: Unmatched,
    selected: Option<String>,
}

#[derive(Debug, PartialEq, Serialize)]
struct Unmatched {
    candidate_only: Vec<String>,
    base_only: Vec<String>,
}

impl Plan {
    fn new(state: &State, base: Tree, candidate: &Profiles, names: &[&str]) -> Result<Self, Error> {
        let base_profiles = base.profiles(state, true)?;
        Self::from_profiles(base, &base_profiles, candidate, names)
    }

    fn from_profiles(
        base: Tree,
        base_profiles: &Profiles,
        candidate: &Profiles,
        names: &[&str],
    ) -> Result<Self, Error> {
        let selected = match names {
            [name] => Some((*name).to_owned()),
            [] if candidate.iter().count() == 1 => candidate.iter().next().map(|p| p.name().to_owned()),
            _ => None,
        };
        let names: BTreeSet<_> = if names.is_empty() {
            candidate.iter().map(Profile::name).collect()
        } else {
            names.iter().copied().collect()
        };
        let mut profiles = Vec::new();
        for name in names {
            let profile = candidate
                .get(name)
                .ok_or_else(|| refused(format!("unknown candidate profile {name}")))?;
            if let Some(base) = base_profiles.get(name) {
                profiles.push((base.clone(), profile.clone()));
            }
        }
        let only = |one: &Profiles, other: &Profiles| {
            one.iter()
                .map(Profile::name)
                .filter(|name| other.get(name).is_none())
                .map(str::to_owned)
                .collect::<BTreeSet<_>>()
                .into_iter()
                .collect()
        };
        let unmatched = Unmatched {
            candidate_only: only(candidate, base_profiles),
            base_only: only(base_profiles, candidate),
        };
        Ok(Self {
            base,
            profiles,
            unmatched,
            selected,
        })
    }

    fn single_profile(&self) -> Option<&str> {
        self.selected.as_deref()
    }
}

#[derive(Serialize)]
struct Identity {
    seq: u64,
    driver_ver: String,
    source_date_epoch: u64,
}

#[derive(Serialize)]
struct ComparedFile {
    path: String,
    sha256: String,
    bytes: u64,
    role: String,
}

#[derive(Debug, Serialize)]
pub struct Difference {
    pub path: String,
    pub base_sha256: Option<String>,
    pub candidate_sha256: Option<String>,
    pub gated: bool,
    pub masked: bool,
}

#[derive(Serialize)]
struct Entry {
    profile: String,
    base_key: String,
    base_identity: Identity,
    candidate_tree: String,
    files: Vec<ComparedFile>,
    differs: Vec<Difference>,
    reason: Option<repro::Reason>,
    reason_detail: Option<String>,
}

#[derive(Serialize)]
pub struct DefaultUnchanged {
    pub declared_gated: bool,
    pub differs: Vec<Difference>,
    pub accepted: bool,
    pub candidate_only_profiles: Vec<String>,
}

impl Entry {
    fn verdict(self, declared_gated: bool, candidate_only_profiles: Vec<String>) -> DefaultUnchanged {
        let accepted = !declared_gated || !self.differs.iter().any(|entry| entry.gated && !entry.masked);
        DefaultUnchanged {
            declared_gated,
            differs: self.differs,
            accepted,
            candidate_only_profiles,
        }
    }
}

pub(crate) fn default_unchanged(
    job: &mut Job<'_>,
    config: &Config<'_>,
    base_tree: &str,
    tree: &str,
    declared_gated: bool,
) -> Result<DefaultUnchangedOutcome, HookError> {
    if !job.check_tree()? {
        return Err(io::Error::other("resolved compare tree was removed").into());
    }
    let state = job.state();
    let candidate = resolve_tree(state, tree).map_err(|error| invalid(error.reason))?;
    let base = resolve_tree(state, base_tree).map_err(|error| invalid(error.reason))?;
    let candidate_profiles = candidate.profiles(state, true).map_err(|error| invalid(error.reason))?;
    let base_profiles = base.profiles(state, true).map_err(|error| invalid(error.reason))?;
    for (side, profiles) in [(Side::Base, &base_profiles), (Side::Candidate, &candidate_profiles)] {
        if profiles.get("default").is_none() {
            let line = format!("{} profiles: missing default\n", side.label());
            archive_evidence(state, job, DEFAULT_UNCHANGED_LOG, "log", line.as_bytes())?;
            return Ok(DefaultUnchangedOutcome::MissingDefault { side });
        }
    }
    let plan = Plan::from_profiles(base, &base_profiles, &candidate_profiles, &["default"])
        .map_err(|error| invalid(error.reason))?;
    let comparison = one_profile(state, config, job, &candidate, &plan.base, &plan.profiles[0]);
    let mut log = Vec::new();
    for side in [Side::Base, Side::Candidate] {
        let path = state.path(format!(
            "runs/{}/{}",
            job.result_mut().job_id,
            side_log("default", side)
        ))?;
        match fs::read(path) {
            Ok(bytes) => log.extend(bytes),
            Err(error) if error.kind() == io::ErrorKind::NotFound => {}
            Err(error) => return Err(error.into()),
        }
    }
    for (label, profiles) in [
        ("candidate-only", &plan.unmatched.candidate_only),
        ("base-only", &plan.unmatched.base_only),
    ] {
        for profile in profiles {
            log.extend_from_slice(format!("{label} profile: {profile}\n").as_bytes());
        }
    }
    if let Err(error) = &comparison {
        log.extend_from_slice(format!("{}\n", error.summary()).as_bytes());
    }
    archive_evidence(state, job, DEFAULT_UNCHANGED_LOG, "log", &log)?;
    match comparison {
        Ok((_, entry)) => Ok(DefaultUnchangedOutcome::Compared(
            entry.verdict(declared_gated, plan.unmatched.candidate_only),
        )),
        Err(ProfileError::Compile { side, log, .. }) => Ok(DefaultUnchangedOutcome::BuildFailed { side, log }),
        Err(ProfileError::WineStop(report)) => Err(HookError::WineStop(report)),
        Err(ProfileError::Io(error)) => Err(HookError::Io(error)),
    }
}

pub(super) fn execute(
    state: &State,
    caller: &Caller,
    config: &Config<'_>,
    reference: &str,
    request: &Compare<'_>,
) -> Result<Document, Error> {
    let candidate = resolve_tree(state, reference)?;
    let base = resolve_tree(state, request.base)?;
    let plan = Plan::new(state, base, &candidate.profiles(state, true)?, &request.profiles)?;
    let keys = plan
        .profiles
        .iter()
        .map(|(profile, _)| key(&plan.base.tree, profile, config.digest).0)
        .collect::<Vec<_>>();
    if !keys.is_empty() {
        Verified::open(&state.path("toolchain")?, config.digest).map_err(|error| {
            let reason = error.to_string();
            reason
                .strip_prefix("refused: ")
                .map_or_else(|| Error::from(error), refused)
        })?;
    }
    let pending = Pending {
        schema: "rounds.result/1".into(),
        kind: "build".into(),
        job_id: job_id()?,
        created_utc: crate::state::utc_now(),
        tool: config.tool.clone(),
        caller: caller.clone(),
        request: json!({"compare": [request.base, reference], "profile": request.profiles}),
        inputs: Inputs {
            tree: candidate.tree.clone(),
            commit: candidate.commit.clone(),
            base_tree: Some(plan.base.tree.clone()),
            profile: plan.single_profile().map(str::to_owned),
            toolchain: config.digest.into(),
        },
        admission: None,
    };
    let bounds = if keys.is_empty() {
        Bounds { cpus: 0, mem_gib: 0 }
    } else {
        Bounds {
            cpus: config.jobs,
            mem_gib: 8,
        }
    };
    let mut job = admit_build(
        state,
        pending,
        &keys,
        bounds,
        false,
        (|| Measurement::sample_cpu(state), crate::job::Measurement::read),
        std::thread::sleep,
    )?;
    let outcome = job
        .check_tree()
        .and_then(|present| {
            if present {
                Ok(())
            } else {
                Err(io::Error::other("resolved build tree was removed"))
            }
        })
        .map_err(ProfileError::Io)
        .and_then(|()| run(state, config, &mut job, &candidate, &plan));
    let (status, summary) = match outcome {
        Ok(()) => (Status::Pass, "artifact comparison complete".to_owned()),
        Err(error) => {
            let status = if matches!(error, ProfileError::Compile { .. }) {
                Status::Fail
            } else {
                Status::Infra
            };
            (
                status,
                error
                    .summary()
                    .lines()
                    .next()
                    .unwrap_or("compare failed")
                    .chars()
                    .take(200)
                    .collect(),
            )
        }
    };
    Ok(job.finish(status, &summary)?)
}

fn run(
    state: &State,
    config: &Config<'_>,
    job: &mut Job<'_>,
    candidate: &Tree,
    plan: &Plan,
) -> Result<(), ProfileError> {
    let mut entries = Vec::new();
    let mut first_artifact = Value::Null;
    let block = |artifact: &Value, entries: &[Entry]| {
        json!({
            "artifact": artifact, "repro": null, "compare": entries, "compare_unmatched": plan.unmatched,
        })
    };
    if plan.profiles.is_empty() {
        job.result_mut()
            .block
            .insert("build".into(), block(&first_artifact, &entries));
    }
    for profiles in &plan.profiles {
        let (artifact, entry) = one_profile(state, config, job, candidate, &plan.base, profiles)?;
        if entries.is_empty() {
            first_artifact = artifact;
        }
        entries.push(entry);
        job.result_mut()
            .block
            .insert("build".into(), block(&first_artifact, &entries));
    }
    Ok(())
}

#[derive(Debug)]
enum ProfileError {
    Compile { side: Side, log: PathBuf, error: io::Error },
    WineStop(WineStop),
    Io(io::Error),
}

impl From<io::Error> for ProfileError {
    fn from(error: io::Error) -> Self {
        Self::Io(error)
    }
}

impl ProfileError {
    fn summary(&self) -> String {
        match self {
            Self::Compile { side, log, error } => {
                format!("{} compile error (log {}): {error}", side.label(), log.display())
            }
            Self::WineStop(report) => format!("Wine stop failed: {}", report.cause.unwrap_or("unknown")),
            Self::Io(error) => error.to_string(),
        }
    }
}

fn side_log(profile: &str, side: Side) -> String {
    format!("evidence/build/compare-{profile}-{}.log", side.label())
}

fn compile_error(error: io::Error, profile: &str, side: Side) -> ProfileError {
    if build_error_status(&error) == Status::Fail {
        ProfileError::Compile {
            side,
            log: side_log(profile, side).into(),
            error,
        }
    } else {
        ProfileError::Io(error)
    }
}

fn stop_wine(job: &mut Job<'_>) -> Result<(), ProfileError> {
    let report = job.stop_wine()?;
    match report.cause {
        Some(_) => Err(ProfileError::WineStop(report)),
        None => Ok(()),
    }
}

fn clear_sides(state: &State, scratch: &Path) -> io::Result<[PathBuf; 2]> {
    let sides = [scratch.join("base"), scratch.join("candidate")];
    for side in &sides {
        state.remove(side)?;
    }
    Ok(sides)
}

/// One build side's admission, timed from when this side starts waiting.
fn admit_compare_side(state: &State, job: &mut Job<'_>, jobs: u32, step: &str) -> io::Result<()> {
    let start = std::time::Instant::now();
    admit_build_side(
        state,
        job,
        jobs,
        step,
        (|budget| Measurement::sample_cpu_for(state, budget), Measurement::read),
        || start.elapsed(),
        std::thread::sleep,
    )
}
fn one_profile(
    state: &State,
    config: &Config<'_>,
    job: &mut Job<'_>,
    candidate: &Tree,
    base: &Tree,
    (base_profile, candidate_profile): &(Profile, Profile),
) -> Result<(Value, Entry), ProfileError> {
    let name = candidate_profile.name();
    let scratch = job.scratch().join("compare");
    let [base_scratch, candidate_scratch] = clear_sides(state, &scratch)?;
    let evidence = "evidence/build";
    let (base_key, key_text) = key(&base.tree, base_profile, config.digest);
    let published_base = published(state, &base_key)?;
    {
        let _mirror = state.lock("mirror", Duration::from_secs(300))?;
        if published_base.is_none() {
            let source = archive(state, &base.repo, &base.tree, &base_scratch)?;
            Profiles::load_for_comparison(&source.join("windrivers2"))
                .map_err(|error| compile_error(profile_failure(error, &source), name, Side::Base))?;
        }
        let source = archive(state, &candidate.repo, &candidate.tree, &candidate_scratch)?;
        Profiles::load_for_comparison(&source.join("windrivers2"))
            .map_err(|error| compile_error(profile_failure(error, &source), name, Side::Candidate))?;
    }
    let id = job.result_mut().job_id.clone();
    let mut built = None;
    if published_base.is_none() {
        admit_compare_side(state, job, config.jobs, &format!("compare-{name}-base"))?;
    }
    let mut attempted = false;
    let base_result = if let Some(path) = published_base {
        Ok((path, true))
    } else {
        reuse_or_build(state, &base_key, &id, (&base.tree, base.commit.as_deref()), || {
            let identity = allocate(state, job, &base_key, &base.tree, base_profile)?;
            attempted = true;
            let result = compile(state, config, job, &base_scratch, base_profile, &identity)?;
            write_manifest(
                state,
                config,
                base_profile,
                (&base.tree, base.commit.as_deref()),
                (&base_key, &key_text),
                &identity,
                &result,
            )?;
            let output = result.output.clone();
            built = Some(result);
            Ok(output)
        })
    };
    let base_log = base_scratch.join("build.log");
    let logged = archive_log(state, job, &base_log, &side_log(name, Side::Base));
    if attempted {
        stop_wine(job)?;
    }
    logged?;
    let (path, reused) = base_result.map_err(|error| compile_error(error, name, Side::Base))?;
    let manifest = path.join("manifest.json");
    let artifact: Artifact = serde_json::from_reader(File::open(&manifest)?).map_err(io::Error::from)?;
    let version = artifact.versions["file_version"]
        .as_str()
        .ok_or_else(|| invalid("missing base version"))?;
    let allocation = versions::which(state, version)?
        .filter(|record| record.key == base_key)
        .ok_or_else(|| invalid("base artifact identity missing from version registry"))?
        .registry;

    admit_compare_side(state, job, config.jobs, &format!("compare-{name}-candidate"))?;
    let candidate_result = compile(state, config, job, &candidate_scratch, candidate_profile, &allocation);
    let logged = archive_log(
        state,
        job,
        &candidate_scratch.join("build.log"),
        &side_log(name, Side::Candidate),
    );
    stop_wine(job)?;
    logged?;
    let compiled = candidate_result.map_err(|error| compile_error(error, name, Side::Candidate))?;
    let candidate_files = inventory(&compiled.output)?;
    let toolchain = checked_toolchain(
        job,
        config.digest,
        "compare",
        Verified::open(&state.path("toolchain")?, config.digest),
    )?;
    let driver_ver = allocation.driver_ver()?;
    let iso_label = allocation.iso_label()?;
    let epoch = allocation.source_date_epoch()?;
    let second_programs = compiled.programs.iter().map(String::as_str).collect::<Vec<_>>();
    let second_side = ScratchBuild {
        root: &compiled.scratch,
        toolchain: &toolchain,
        driver_ver: &driver_ver,
        epoch,
        iso_label: &iso_label,
        programs: &second_programs,
    };
    let first_programs = built
        .iter()
        .flat_map(|build| build.programs.iter().map(String::as_str))
        .collect::<Vec<_>>();
    let mask_sides = built.as_ref().map(|build| ScratchBuild {
        root: &build.scratch,
        programs: &first_programs,
        ..second_side
    });
    let symbols = [base_profile, candidate_profile]
        .iter()
        .all(|profile| profile.switches().get("OSVGPU_KMD_SYMBOLS") == Some(&1));
    let (differs, reason, reason_detail) = differences(
        &artifact.files,
        &candidate_files,
        symbols,
        mask_sides.as_ref().map(|base| [base, &second_side]),
    )?;
    let entry = Entry {
        profile: name.into(),
        base_key: base_key.clone(),
        base_identity: Identity {
            seq: allocation.seq,
            driver_ver,
            source_date_epoch: epoch,
        },
        candidate_tree: candidate.tree.clone(),
        files: candidate_files
            .into_iter()
            .map(|file| ComparedFile {
                path: file.path,
                sha256: file.sha256,
                bytes: file.bytes,
                role: file.role,
            })
            .collect(),
        differs,
        reason,
        reason_detail,
    };
    let mut report = serde_json::to_vec_pretty(&entry).map_err(io::Error::from)?;
    report.push(b'\n');
    archive_evidence(
        state,
        job,
        &format!("{evidence}/compare-{name}.json"),
        "report",
        &report,
    )?;
    Ok((
        json!({
            "key": base_key, "key_text": key_text, "path": path, "manifest_sha256": crate::sha256_file(manifest)?,
            "reused": reused, "versions": {
                "driver_ver": artifact.versions["driver_ver"], "file_version": artifact.versions["file_version"],
                "iso_label": artifact.versions["iso_label"]
            }
        }),
        entry,
    ))
}

type Comparison = (Vec<Difference>, Option<repro::Reason>, Option<String>);

fn differences(
    base: &[ArtifactFile],
    candidate: &[ArtifactFile],
    symbols: bool,
    scratch: Option<[&ScratchBuild<'_>; 2]>,
) -> io::Result<Comparison> {
    let paths = |files: &[ArtifactFile]| files.iter().map(|file| comparison_path(&file.path)).collect::<Vec<_>>();
    let base_paths = paths(base);
    let candidate_paths = paths(candidate);
    let repro = repro::compare_builds(
        &repro_digests(base, &base_paths),
        &repro_digests(candidate, &candidate_paths),
        symbols,
        scratch,
    )?;
    let differs = repro
        .differences
        .into_iter()
        .map(|entry| {
            let files = base
                .iter()
                .zip(&base_paths)
                .chain(candidate.iter().zip(&candidate_paths))
                .filter(|(_, path)| **path == entry.path);
            let mut files = files.map(|(file, _)| file);
            let file = files
                .next()
                .ok_or_else(|| invalid("missing comparison inventory entry"))?;
            let gated = !matches!(file.role.as_str(), "test" | "iso");
            Ok(Difference {
                path: file.path.clone(),
                base_sha256: entry.sha256_a,
                candidate_sha256: entry.sha256_b,
                gated,
                masked: entry.masked,
            })
        })
        .collect::<io::Result<_>>()?;
    Ok((differs, repro.reason, repro.reason_detail))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn file(path: &str, role: &str, digest: &str) -> ArtifactFile {
        ArtifactFile {
            path: path.into(),
            sha256: digest.into(),
            bytes: 42,
            role: role.into(),
            unsigned_sha256: None,
        }
    }

    fn verdict(differs: Vec<Difference>, declared_gated: bool) -> DefaultUnchanged {
        Entry {
            profile: "default".into(),
            base_key: "key".into(),
            base_identity: Identity {
                seq: 1,
                driver_ver: "version".into(),
                source_date_epoch: 0,
            },
            candidate_tree: "candidate".into(),
            files: vec![],
            differs,
            reason: None,
            reason_detail: None,
        }
        .verdict(declared_gated, vec![])
    }

    #[test]
    fn masked_driver_difference_passes_declared_gate() {
        let differs = vec![Difference {
            path: "package/osvgpu-wddm.sys".into(),
            base_sha256: Some("old".into()),
            candidate_sha256: Some("new".into()),
            gated: true,
            masked: true,
        }];
        assert!(verdict(differs, true).accepted);
    }

    #[test]
    fn candidate_only_profile_is_reported_without_building() {
        let parse = |extra: &str| {
            Profiles::parse(
            &format!("schema = 1\n[profile.default]\ndescription = 'default'\nrisk = 'test-only'\nswitches = {{}}\n{extra}"),
            &BTreeSet::new(),
        ).unwrap()
        };
        let base = parse("[profile.old]\ndescription = 'old'\nrisk = 'test-only'\nswitches = {}");
        let candidate = parse("[profile.x]\ndescription = 'x'\nrisk = 'test-only'\nswitches = {}");
        let tree = || Tree {
            repo: PathBuf::new(),
            tree: "base".into(),
            commit: None,
        };
        let plan = Plan::from_profiles(tree(), &base, &candidate, &["x"]).unwrap();
        assert_eq!(plan.single_profile(), Some("x"));
        assert!(plan.profiles.is_empty());
        assert_eq!(plan.unmatched.candidate_only, ["x"]);
        assert_eq!(plan.unmatched.base_only, ["old"]);
        let plan = Plan::from_profiles(tree(), &base, &candidate, &[]).unwrap();
        assert_eq!(plan.single_profile(), None);
        assert_eq!(plan.profiles.len(), 1);
        assert_eq!(plan.profiles[0].0.name(), "default");
        assert!(Plan::from_profiles(tree(), &base, &candidate, &["old"]).is_err());
    }

    #[test]
    fn next_profile_clears_only_the_two_build_sides() -> io::Result<()> {
        let root = std::env::temp_dir().join(format!("compare-sides-{}", job_id()?));
        fs::create_dir_all(root.join("src/.git"))?;
        let scratch = root.join("tmp/jobs/build-fixture/scratch");
        let compare = scratch.join("compare");
        for relative in [
            "compare/base/build",
            "compare/candidate/build",
            "compare/other",
            "wine",
            "tmp",
        ] {
            let path = scratch.join(relative);
            fs::create_dir_all(&path)?;
            fs::write(path.join("marker"), b"previous profile")?;
        }
        let state = State::open(&root)?;
        let result = (|| {
            let sides = clear_sides(&state, &compare)?;
            assert!(sides.iter().all(|side| !side.exists()));
            for relative in ["compare/other", "wine", "tmp"] {
                assert!(
                    scratch.join(relative).join("marker").is_file(),
                    "{relative} was removed"
                );
            }
            Ok(())
        })();
        fs::remove_dir_all(&root)?;
        result
    }

    #[test]
    fn tooling_only_change_is_identical() {
        let files = [file("package/osvgpu-wddm.sys", "sys", "same")];
        let differs = differences(&files, &files, false, None).unwrap().0;
        assert!(differs.is_empty());
        assert!(verdict(differs, true).accepted);
    }

    #[test]
    fn driver_change_fails_a_declared_gate() {
        let base = [
            file("package/osvgpu-wddm.sys", "sys", "old"),
            file("package/removed.inf", "inf", "removed"),
        ];
        let candidate = [
            file("package/osvgpu-wddm.sys", "sys", "new"),
            file("package/added.inf", "inf", "added"),
        ];
        let differs = differences(&base, &candidate, false, None).unwrap().0;
        assert_eq!(differs.len(), 3);
        assert!(differs.iter().all(|row| row.gated && !row.masked));
        assert_eq!(differs[0].base_sha256, None);
        assert_eq!(differs[2].candidate_sha256, None);
        assert!(!verdict(differs, true).accepted);
        assert!(verdict(differences(&base, &candidate, false, None).unwrap().0, false).accepted);
    }

    #[test]
    fn package_checksum_change_fails_a_declared_gate() {
        let path = "package/SHA256SUMS";
        let base = [file(path, "other", "old")];
        let candidate = [file(path, "other", "new")];
        let differs = differences(&base, &candidate, false, None).unwrap().0;
        assert_eq!(differs.len(), 1);
        assert_eq!(differs[0].path, path);
        assert!(differs[0].gated && !differs[0].masked);
        assert!(!verdict(differs, true).accepted);
    }

    #[test]
    fn test_program_and_iso_differences_are_reported_but_pass() {
        let suite = |digest| {
            [
                file("tests/test.exe", "test", digest),
                file("iso/test.iso", "iso", digest),
            ]
        };
        let differs = differences(&suite("old"), &suite("new"), false, None).unwrap().0;
        assert_eq!(differs.len(), 2);
        assert!(differs.iter().all(|row| !row.gated));
        assert!(verdict(differs, true).accepted);
    }

    #[test]
    fn reused_symbol_base_keeps_unmasked_differences() {
        let sys = |digest| [file("package/osvgpu-wddm.sys", "sys", digest)];
        let differs = differences(&sys("old"), &sys("new"), true, None).unwrap().0;
        assert_eq!(differs.len(), 1);
        assert!(!differs[0].masked);
    }
}

#[cfg(test)]
mod qualification {
    use super::*;
    use crate::gate::default_unchanged;
    use crate::job::Measurement;
    use crate::state::utc_now;

    #[test]
    #[ignore = "requires the PT-10 gate fixture refs, an imported driver toolchain, and Bubblewrap"]
    fn dispatcher_maps_default_comparison_to_gate_status() -> Result<(), Box<dyn std::error::Error>> {
        let root = PathBuf::from(std::env::var("ROUNDS_COMPARE_ROOT")?);
        let rounds = PathBuf::from(std::env::var("ROUNDS_COMPARE_BINARY")?);
        Measurement::require_cpu_fixture(&State::open(&root)?)?;
        for (case, expected, code) in [("tooling", "pass", 0), ("driver", "fail", 1), ("test", "pass", 0)] {
            let tree = format!("pt10-gate-{case}");
            let output = Command::new(&rounds)
                .arg("--root")
                .arg(&root)
                .args([
                    "--json",
                    "gate",
                    &tree,
                    "--base",
                    "main",
                    "--card",
                    "452",
                    "--suite",
                    "default-unchanged",
                    "--no-cache",
                ])
                .env("ROUNDS_ROLE", "worker")
                .env("ROUNDS_AGENT", "pt-10")
                .env_remove("ROUNDS_CARD")
                .output()?;
            let result: Value = serde_json::from_slice(&output.stdout)
                .unwrap_or_else(|error| panic!("{case}: {error}: {}", String::from_utf8_lossy(&output.stderr)));
            let gate = &result["gate"];
            let report = &gate["default_unchanged"];
            assert_eq!(report["declared_gated"], true, "{case}: {result}");
            assert_eq!(report["accepted"], expected == "pass", "{case}: {report}");
            let suites = gate["suites"].as_array().unwrap();
            assert_eq!(suites.len(), 1, "{case}: {result}");
            assert_eq!(suites[0]["name"], "default-unchanged", "{case}");
            assert_eq!(suites[0]["status"], expected, "{case}: suite status");
            assert_eq!(result["status"], expected, "{case}: gate status");
            assert_eq!(output.status.code(), Some(code), "{case}: CLI exit code");
            println!("{case}: suite and gate {expected}, exit {code}");
        }
        Ok(())
    }

    fn record_gate(job: &mut Job<'_>, status: Status, report: Value, log_sha256: String, digest: &str) {
        job.result_mut().block.insert(
            "gate".into(),
            json!({
                "cache": {"key": "", "key_text": "", "hit": false, "source_job": null},
                "toolchain_check": {
                    "driver": {"digest": digest, "status": "verified", "failures": []},
                    "rust": {"digest": null, "status": "not-needed", "failures": []},
                },
                "suites": [{
                    "name": "default-unchanged", "status": status, "needs": ["wdk", "wine", "mingw"],
                    "duration_ms": 0, "skip_reason": null, "cases": null, "failed_cases": [],
                    "log": {"path": DEFAULT_UNCHANGED_LOG, "sha256": log_sha256},
                }],
                "default_unchanged": report, "fails_on_base": null, "mutants": null, "case_compare": null,
            }),
        );
    }

    #[test]
    #[ignore = "requires an imported driver toolchain in a private fixture site and Bubblewrap"]
    fn default_gate_on_tooling_driver_and_test_program_trees() -> Result<(), Box<dyn std::error::Error>> {
        let root = PathBuf::from(std::env::var("ROUNDS_COMPARE_ROOT")?);
        let rounds = PathBuf::from(std::env::var("ROUNDS_COMPARE_BINARY")?);
        let digest = std::env::var("ROUNDS_COMPARE_TOOLCHAIN")?;
        let state = State::open(&root)?;
        Measurement::require_cpu_fixture(&state)?;
        let tool = Tool {
            tool_id: "pt-10-qualification".into(),
            commit: "".into(),
            binary_sha256: crate::sha256_file(&rounds)?,
            rust_toolchain: "1.100.0".into(),
        };
        let config = Config {
            rounds: &rounds,
            digest: &digest,
            jobs: 4,
            tool: tool.clone(),
        };
        let key = |reference: &str| -> io::Result<_> {
            let tree = resolve_tree(&state, reference).map_err(|error| invalid(error.reason))?;
            let profiles = tree.profiles(&state, true).map_err(|error| invalid(error.reason))?;
            Ok(super::key(&tree.tree, profiles.get("default").unwrap(), &digest).0)
        };
        let base_key = key("main")?;
        let bounds = Bounds { cpus: 4, mem_gib: 8 };
        for (case, expected) in [
            ("tooling", Status::Pass),
            ("driver", Status::Fail),
            ("test", Status::Pass),
            ("added", Status::Pass),
            ("missing", Status::Fail),
        ] {
            let reference = format!("pt10-{case}");
            let candidate_key = (case != "missing").then(|| key(&reference)).transpose()?;
            if let Some(key) = &candidate_key {
                assert!(published(&state, key)?.is_none());
            }
            let base = resolve_tree(&state, "main").map_err(|error| invalid(error.reason))?;
            let candidate = resolve_tree(&state, &reference).map_err(|error| invalid(error.reason))?;
            let id = job_id()?.replacen("build-", "gate-", 1);
            let pending = Pending {
                schema: "rounds.result/1".into(),
                kind: "gate".into(),
                job_id: id.clone(),
                created_utc: utc_now(),
                tool: tool.clone(),
                caller: Caller {
                    role: Role::Worker,
                    agent: "pt-10".into(),
                    card: Some(452),
                },
                request: json!({"suite":"default-unchanged", "declared_gated":true}),
                inputs: Inputs {
                    tree: candidate.tree.clone(),
                    commit: candidate.commit,
                    base_tree: Some(base.tree.clone()),
                    profile: Some("default".into()),
                    toolchain: digest.clone(),
                },
                admission: None,
            };
            let sample = Measurement::sample_cpu(&state)?;
            let scheduler = state.scheduler()?;
            let (_, admission) = measure_build(&scheduler, &Measurement::read(state.tmp(), &sample)?, bounds, 0)?;
            let mut job = scheduler.create_with_artifacts(pending.result(admission), vec![base_key.clone()])?;
            drop(scheduler);
            let comparison = default_unchanged(&mut job, &config, &base.tree, &candidate.tree, true);
            if case == "missing" {
                assert!(matches!(
                    comparison,
                    Ok(DefaultUnchangedOutcome::MissingDefault { side: Side::Candidate })
                ));
                let log = state.path(format!("runs/{id}/{DEFAULT_UNCHANGED_LOG}"))?;
                assert!(fs::read_to_string(&log)?.contains("candidate profiles"));
                record_gate(&mut job, Status::Fail, Value::Null, crate::sha256_file(log)?, &digest);
                assert_eq!(job.finish(Status::Fail, "missing default")?.status, expected);
                continue;
            }
            let DefaultUnchangedOutcome::Compared(report) =
                comparison.map_err(|error| io::Error::other(format!("{error:?}")))?
            else {
                panic!("{case}: comparison did not run");
            };
            if case == "added" {
                assert_eq!(report.candidate_only_profiles, ["x"]);
            }
            let journal = fs::read_to_string(job.scratch().with_file_name("steps.jsonl"))?;
            let admission_steps = journal
                .lines()
                .map(serde_json::from_str::<Value>)
                .collect::<Result<Vec<_>, _>>()?
                .into_iter()
                .filter(|entry| entry["op"] == "admission")
                .map(|entry| entry["step"].as_str().unwrap().to_owned())
                .collect::<Vec<_>>();
            assert_eq!(admission_steps.last().unwrap(), "compare-default-candidate");
            assert!(admission_steps.iter().all(|step| !step.starts_with("compare-x")));
            for side in ["base", "candidate"] {
                assert!(!job.scratch().join(format!("compare/{side}/wine")).exists());
                assert!(!job.scratch().join(format!("compare/{side}/tmp")).exists());
            }
            assert!(job.scratch().join("wine").is_dir());
            assert!(job.scratch().join("tmp").is_dir());
            assert!(published(&state, &base_key)?.is_some());
            let status = if report.accepted { Status::Pass } else { Status::Fail };
            let paths = report.differs.iter().map(|row| row.path.as_str()).collect::<Vec<_>>();
            match case {
                "tooling" | "added" => assert!(paths.is_empty(), "{paths:?}"),
                "driver" => {
                    for (basename, gated) in [
                        ("osvgpu-wddm.sys", true),
                        ("osvgpu-wddm.cat", true),
                        ("SHA256SUMS", true),
                        (".iso", false),
                    ] {
                        assert!(
                            report
                                .differs
                                .iter()
                                .any(|row| row.path.ends_with(basename) && row.gated == gated),
                            "missing {basename}: {paths:?}"
                        );
                    }
                }
                "test" => {
                    assert!(paths.iter().any(|path| path.starts_with("tests/")), "{paths:?}");
                    assert!(paths.iter().any(|path| path.ends_with(".iso")), "{paths:?}");
                    assert!(report.differs.iter().all(|row| !row.gated));
                }
                _ => unreachable!(),
            }
            let log = state.path(format!("runs/{id}/{DEFAULT_UNCHANGED_LOG}"))?;
            let log_sha256 = crate::sha256_file(log)?;
            record_gate(&mut job, status, serde_json::to_value(report)?, log_sha256, &digest);
            let result = job.finish(status, "default driver comparison")?;
            assert_eq!(result.status, expected);
            println!("{case}: {id}: {:?} ({} ms)", result.status, result.timings.total_ms);
            assert!(published(&state, &candidate_key.unwrap())?.is_none());
        }
        let cli = |tree: &str, profiles: &[&str]| -> Result<Value, Box<dyn std::error::Error>> {
            let output = Command::new(&rounds)
                .arg("--root")
                .arg(&root)
                .args(["--json", "build", "--compare", "main", tree])
                .args(profiles.iter().flat_map(|name| ["--profile", name]))
                .env("ROUNDS_ROLE", "worker")
                .env("ROUNDS_AGENT", "pt-10")
                .env("ROUNDS_CARD", "452")
                .output()?;
            assert!(output.status.success(), "{}", String::from_utf8_lossy(&output.stderr));
            let result: Value = serde_json::from_slice(&output.stdout)?;
            assert_eq!(result["status"], "pass");
            assert_eq!(
                result["inputs"]["base_tree"],
                resolve_tree(&state, "main").unwrap().tree
            );
            Ok(result)
        };
        for case in ["tooling", "driver", "test", "added"] {
            let profiles: &[_] = if case == "added" {
                &["default", "x"]
            } else {
                &["default"]
            };
            let result = cli(&format!("pt10-{case}"), profiles)?;
            let build = &result["build"];
            assert_eq!(build["compare"].as_array().unwrap().len(), 1);
            let entry = &build["compare"][0];
            assert_eq!(entry["profile"], "default");
            assert_eq!(entry["base_key"], base_key);
            assert_eq!(entry["reason"], Value::Null);
            assert_eq!(entry["reason_detail"], Value::Null);
            let id = result["job_id"].as_str().unwrap();
            let evidence = state.path(format!("runs/{id}/evidence/build"))?;
            assert_eq!(
                serde_json::from_reader::<_, Value>(File::open(evidence.join("compare-default.json"))?)?,
                *entry
            );
            assert!(evidence.join("compare-default-candidate.log").is_file());
            assert!(!evidence.join("compare-default-base.log").exists());
            if case == "added" {
                assert_eq!(build["compare_unmatched"]["candidate_only"], json!(["x"]));
                assert_eq!(result["inputs"]["profile"], Value::Null);
            } else {
                assert_eq!(result["inputs"]["profile"], "default");
            }
        }
        let unmatched = cli("pt10-added", &["x"])?;
        assert_eq!(unmatched["build"]["compare"], json!([]));
        assert_eq!(unmatched["build"]["compare_unmatched"]["candidate_only"], json!(["x"]));
        assert_eq!(unmatched["inputs"]["profile"], "x");
        Ok(())
    }
}
