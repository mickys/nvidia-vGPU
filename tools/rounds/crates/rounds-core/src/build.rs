//! Artifact identity and atomic publication.

mod compare;
pub(crate) use compare::default_unchanged;
pub use compare::{Compare, DefaultUnchanged, Difference};

use crate::state::{Event, Op, State, invalid};
use std::fs::{self, File};
use std::io;
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};
use std::time::Duration;

mod driver_exports;
mod miniport_sections;
pub use driver_exports::{DriverExports, check_driver_exports};
pub use miniport_sections::check_miniport_sections;

pub const BUILD_RECIPE: u32 = 1;
pub const BUILD_TIMEOUT: Duration = Duration::from_secs(3600);

pub fn key(tree: &str, profile: &crate::profile::Profile, toolchain: &str) -> (String, String) {
    let text = format!(
        "rounds-artifact-key v1\ntree {tree}\nprofile {} {}\ntoolchain {toolchain}\nrecipe {BUILD_RECIPE}\n",
        profile.name(),
        profile.digest(),
    );
    (crate::sha256(text.as_bytes()).expect("hashing memory"), text)
}

pub fn artifact_lock(key: &str) -> io::Result<String> {
    if key.len() != 64 || !key.bytes().all(|byte| matches!(byte, b'0'..=b'9' | b'a'..=b'f')) {
        return Err(invalid("invalid artifact key"));
    }
    Ok(format!("artifact-{key}"))
}

pub fn published(state: &State, key: &str) -> io::Result<Option<PathBuf>> {
    artifact_lock(key)?;
    let path = state.path(format!("artifacts/{key}"))?;
    if !path.try_exists()? {
        return Ok(None);
    }
    if !path.join("manifest.json").is_file() {
        return Err(invalid("published artifact has no manifest"));
    }
    Ok(Some(path))
}

/// The callback produces a complete artifact at a private scratch path.
/// Callers complete admission and mirror operations before calling this.
pub fn reuse_or_build(
    state: &State,
    key: &str,
    job: &str,
    (tree, commit): (&str, Option<&str>),
    build: impl FnOnce() -> io::Result<PathBuf>,
) -> io::Result<(PathBuf, bool)> {
    if let Some(path) = published(state, key)? {
        return Ok((path, true));
    }
    let lock = state.lock(&artifact_lock(key)?, BUILD_TIMEOUT + Duration::from_secs(60))?;
    if let Some(path) = published(state, key)? {
        return Ok((path, true));
    }
    let source = state.path(build()?)?;
    state.json(
        source.join(BuildProvenance::FILE),
        &BuildProvenance {
            schema: BuildProvenance::SCHEMA.into(),
            key: key.into(),
            tree: tree.into(),
            commit: commit.map(str::to_owned),
            manifest_sha256: crate::sha256_file(source.join("manifest.json"))?,
        },
    )?;
    publish(state, key, job, &source, &lock).map(|path| (path, false))
}

fn publish(state: &State, key: &str, job: &str, source: &Path, lock: &crate::state::StateLock) -> io::Result<PathBuf> {
    let destination = state.path(format!("artifacts/{key}"))?;
    let partial = state.path(format!("artifacts/{key}.partial.{job}"))?;
    fs::create_dir_all(state.path("artifacts")?)?;
    let bytes = crate::job::directory_size(source)?;
    let mut staged = Event::path("artifact-partial", &format!("{key}.{job}"), &partial);
    state.ledger()?.record(&mut staged, Op::Intent)?;
    let mut artifact = Event::path("artifact", key, &destination);
    let result = (|| {
        fs::rename(source, &partial)?;
        crate::job::checkpoint("artifact-staged");
        seal(&partial)?;
        state.ledger()?.record(&mut artifact, Op::Intent)?;
        crate::job::checkpoint("artifact-intent");
        if !state.publish(&partial, &destination, lock)? {
            return Err(invalid("artifact was published outside its lock"));
        }
        crate::job::checkpoint("artifact-published");
        artifact.bytes = Some(bytes);
        state.ledger()?.record(&mut artifact, Op::Created)?;
        staged.bytes = Some(bytes);
        state.ledger()?.record(&mut staged, Op::Removed)
    })();
    if let Err(error) = result {
        crate::toolchain::remove_import_partial(state, &partial)?;
        state.ledger()?.record(&mut staged, Op::Failed)?;
        return Err(error);
    }
    Ok(destination)
}

fn seal(path: &Path) -> io::Result<()> {
    let metadata = fs::symlink_metadata(path)?;
    if metadata.is_dir() {
        for entry in fs::read_dir(path)? {
            seal(&entry?.path())?;
        }
    } else if !metadata.is_file() {
        return Err(invalid("artifact must contain regular files and directories"));
    }
    fs::set_permissions(path, fs::Permissions::from_mode(metadata.permissions().mode() & !0o222))
}

use crate::admission::{self, AdmissionWait, Decision};
use crate::artifact::{Artifact, ArtifactFile, BuildProvenance};
use crate::job::{CpuSample, Job, LocalStep, Measurement, StepOutcome};
use crate::profile::{Profile, Profiles};
use crate::repro::{self, FileDigest, ScratchBuild};
use crate::result::{Admission, Bounds, Caller, Document, InfraEvent, Inputs, Pending, Role, Status, Tool};
use crate::toolchain::Verified;
use crate::versions::{self, Allocation};
use crate::work::{self, Error};
use serde_json::{Value, json};
use std::collections::BTreeSet;
use std::ffi::OsString;
use std::io::Read;
use std::process::Command;
use std::time::Instant;

pub struct Request<'a> {
    pub tree: &'a str,
    pub profile: &'a str,
    pub compare: Option<Compare<'a>>,
    pub verify_repro: bool,
    pub no_wait: bool,
}

pub struct Config<'a> {
    pub rounds: &'a Path,
    pub digest: &'a str,
    pub jobs: u32,
    pub tool: Tool,
}

pub fn check_request(state: &State, caller: &Caller, request: &Request<'_>) -> Result<(), Error> {
    if caller.role == Role::Publisher {
        return Err(refused("role publisher may not call build"));
    }
    // Scheduled builds submit directly through the daemon queue.
    if request.no_wait {
        let socket = state.path("state/rounds.sock")?;
        let running = File::open(socket.parent().unwrap()).and_then(|directory| {
            use std::os::fd::AsRawFd;
            std::os::unix::net::UnixStream::connect(format!("/proc/self/fd/{}/rounds.sock", directory.as_raw_fd()))
        });
        return Err(refused(if running.is_ok() {
            "rounds serve does not dispatch queued build jobs"
        } else {
            "no scheduler (rounds serve is not running)"
        }));
    }
    Ok(())
}

pub fn execute(state: &State, caller: &Caller, config: &Config<'_>, request: &Request<'_>) -> Result<Document, Error> {
    check_request(state, caller, request)?;
    artifact_lock(config.digest)?;
    if let Some(compare) = &request.compare {
        return compare::execute(state, caller, config, request.tree, compare);
    }
    let (pending, source, profiles) = prepare(state, caller, config, request, job_id()?)?;
    let profile = profiles.get(request.profile).expect("prepared profile");
    let (key, key_text) = key(&source.tree, profile, config.digest);
    if request.verify_repro || published(state, &key)?.is_none() {
        crate::toolchain::Verified::open(&state.path("toolchain")?, config.digest).map_err(|error| {
            let reason = error.to_string();
            if let Some(reason) = reason.strip_prefix("refused: ") {
                refused(reason)
            } else {
                Error::from(error)
            }
        })?;
    }
    let bounds = Bounds {
        cpus: config.jobs,
        mem_gib: 8,
    };
    let mut job = admit_build(
        state,
        pending,
        std::slice::from_ref(&key),
        bounds,
        request.verify_repro,
        (|| Measurement::sample_cpu(state), Measurement::read),
        std::thread::sleep,
    )?;
    let (status, summary) = execute_admitted(
        state,
        config,
        &mut job,
        RunInputs {
            repo: &source.repo,
            profile,
            key: &key,
            key_text: &key_text,
            verify: request.verify_repro,
        },
        run_job,
    );
    Ok(job.finish(status, &summary)?)
}

fn prepare(
    state: &State,
    caller: &Caller,
    config: &Config<'_>,
    request: &Request<'_>,
    id: String,
) -> Result<(Pending, Tree, Profiles), Error> {
    let source = resolve_tree(state, request.tree)?;
    let profiles = source.profiles(state, false)?;
    let profile = profiles
        .get(request.profile)
        .ok_or_else(|| refused(format!("unknown profile {}", request.profile)))?;
    let pending = Pending {
        schema: "rounds.result/1".into(),
        kind: "build".into(),
        job_id: id,
        created_utc: crate::state::utc_now(),
        tool: config.tool.clone(),
        caller: caller.clone(),
        request: json!({"tree": request.tree, "profile": request.profile, "verify_repro": request.verify_repro}),
        inputs: Inputs {
            tree: source.tree.clone(),
            commit: source.commit.clone(),
            base_tree: None,
            profile: Some(profile.name().into()),
            toolchain: config.digest.into(),
        },
        admission: None,
    };
    Ok((pending, source, profiles))
}

/// Resolve and persist a user's background build before returning its ID.
pub fn enqueue(state: &State, caller: &Caller, config: &Config<'_>, request: &Request<'_>) -> Result<Value, Error> {
    if caller.role == Role::Publisher {
        return Err(refused("role publisher may not call build"));
    }
    artifact_lock(config.digest)?;
    let (pending, _, _) = prepare(state, caller, config, request, job_id()?)?;
    crate::queue::submit_background(state, pending, None).map_err(Error::from)
}

/// Prepare a scheduled build against the current mirror. Its resolved inputs
/// stay pinned if admission is delayed or serve restarts.
pub fn prepare_scheduled(
    state: &State,
    caller: &Caller,
    config: &Config<'_>,
    request: &Request<'_>,
    id: String,
) -> Result<Pending, Error> {
    check_request(state, caller, request)?;
    artifact_lock(config.digest)?;
    if request.compare.is_some()
        || !request.verify_repro
        || request.tree.starts_with("./")
        || request.tree == "."
        || Path::new(request.tree).is_absolute()
    {
        return Err(refused(
            "scheduled builds require a mirrored revision and --verify-repro",
        ));
    }
    prepare(state, caller, config, request, id).map(|(pending, _, _)| pending)
}

/// Run the same build and evidence pipeline as the foreground command, after
/// the daemon has admitted the queued job.
pub fn execute_scheduled(state: &State, config: &Config<'_>, job: &mut Job<'_>) -> io::Result<(Status, String)> {
    execute_scheduled_with(state, config, job, run_job)
}

fn execute_scheduled_with(
    state: &State,
    config: &Config<'_>,
    job: &mut Job<'_>,
    run: impl FnOnce(&State, &Config<'_>, &mut Job<'_>, RunInputs<'_>) -> io::Result<Status>,
) -> io::Result<(Status, String)> {
    let result = job.result_mut();
    let inputs = result.inputs.clone();
    if result.tool.tool_id != config.tool.tool_id
        || result.tool.binary_sha256 != config.tool.binary_sha256
        || inputs.toolchain != config.digest
        || result.caller.role == Role::Publisher
    {
        return Err(invalid("queued build requires the submitting tool and toolchain"));
    }
    let verify = result.request["verify_repro"]
        .as_bool()
        .ok_or_else(|| invalid("invalid build verification flag"))?;
    let repo = state.path(work::MIRROR)?;
    let profiles = {
        let _mirror = state.lock("mirror", Duration::from_secs(300))?;
        source_profiles(&repo, &inputs.tree).map_err(|error| io::Error::other(error.reason))?
    };
    let profile = inputs
        .profile
        .as_deref()
        .and_then(|name| profiles.get(name))
        .ok_or_else(|| invalid("queued build has no matching profile"))?;
    let (key, key_text) = key(&inputs.tree, profile, config.digest);
    let admission = job.result_mut().admission.clone();
    job.record_build_admission("build", &admission)?;
    Ok(execute_admitted(
        state,
        config,
        job,
        RunInputs {
            repo: &repo,
            profile,
            key: &key,
            key_text: &key_text,
            verify,
        },
        run,
    ))
}

fn execute_admitted(
    state: &State,
    config: &Config<'_>,
    job: &mut Job<'_>,
    args: RunInputs<'_>,
    run: impl FnOnce(&State, &Config<'_>, &mut Job<'_>, RunInputs<'_>) -> io::Result<Status>,
) -> (Status, String) {
    let profile = args.profile;
    let key = args.key;
    let outcome = job.check_tree().and_then(|present| {
        if !present {
            return Err(io::Error::other("resolved build tree was removed"));
        }
        run(state, config, job, args)
    });
    let scratch = job.scratch().to_path_buf();
    let outcome = archive_log(state, job, &scratch.join("build.log"), "evidence/build/build.log")
        .and_then(|()| {
            archive_log(
                state,
                job,
                &scratch.join("verify/build.log"),
                &format!("evidence/build/verify-{}-b.log", profile.name()),
            )
        })
        .and(outcome);
    let (status, summary) = match outcome {
        Ok(status) => (
            status,
            match status {
                Status::Fail => "artifact reproducibility check failed".to_owned(),
                _ => format!("artifact {key}"),
            },
        ),
        Err(error) => {
            eprintln!("error: {error}");
            (
                build_error_status(&error),
                error
                    .to_string()
                    .lines()
                    .next()
                    .unwrap_or("build failed")
                    .chars()
                    .take(200)
                    .collect(),
            )
        }
    };
    (status, summary)
}

fn build_error_status(error: &io::Error) -> Status {
    if error.get_ref().is_some_and(|cause| cause.is::<CandidateFailure>()) {
        Status::Fail
    } else {
        Status::Infra
    }
}

fn checked_toolchain<T>(job: &mut Job<'_>, digest: &str, step: &str, result: io::Result<T>) -> io::Result<T> {
    result.map_err(|error| {
        let (event, failure) = toolchain_failure(digest, step, error);
        job.result_mut().infra_events.push(event);
        failure
    })
}

fn toolchain_failure(digest: &str, step: &str, error: io::Error) -> (InfraEvent, io::Error) {
    let message = error.to_string();
    let path = message.strip_prefix(&format!("refused: toolchain {digest} modified: "));
    let summary = if path.is_some() {
        message.clone()
    } else {
        format!("refused: toolchain {digest} unverified: {message}")
    };
    let event = InfraEvent {
        kind: "toolchain-unverified".into(),
        at_utc: crate::state::utc_now(),
        step: step.into(),
        detail: json!({"toolchain": digest, "path": path, "message": message}),
        evidence: None,
    };
    (event, io::Error::other(summary))
}

fn archive_log(state: &State, job: &mut Job<'_>, source: &Path, relative: &str) -> io::Result<()> {
    match fs::read(source) {
        Ok(bytes) => archive_evidence(state, job, relative, "log", &bytes),
        Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(()),
        Err(error) => Err(error),
    }
}

fn archive_evidence(state: &State, job: &mut Job<'_>, relative: &str, kind: &str, bytes: &[u8]) -> io::Result<()> {
    let id = &job.result_mut().job_id;
    let destination = state.path(format!("runs/{id}/{relative}"))?;
    eprintln!("build evidence: {}", destination.display());
    state.write(&destination, bytes)?;
    job.result_mut().evidence.push(crate::result::Evidence {
        path: relative.into(),
        sha256: crate::sha256_file(&destination)?,
        bytes: fs::metadata(destination)?.len(),
        kind: kind.into(),
    });
    Ok(())
}

fn refused(reason: impl Into<String>) -> Error {
    Error {
        code: 2,
        reason: reason.into(),
        detail: None,
    }
}

fn job_id() -> io::Result<String> {
    let now = crate::state::utc_now();
    let stamp = now.replace(['-', ':'], "");
    let mut nonce = [0; 4];
    File::open("/dev/urandom")?.read_exact(&mut nonce)?;
    Ok(format!("build-{}Z-{:08x}", &stamp[..15], u32::from_be_bytes(nonce)))
}

struct Tree {
    repo: PathBuf,
    tree: String,
    commit: Option<String>,
}

fn resolve_tree(state: &State, reference: &str) -> Result<Tree, Error> {
    let (repo, tree, commit) = if reference == "." || reference.starts_with("./") || Path::new(reference).is_absolute()
    {
        let (repo, tree, commit) = work::build_tree(state, reference)?;
        (repo, tree, Some(commit))
    } else {
        let _mirror = state.lock("mirror", Duration::from_secs(300))?;
        let mirror = state.path(work::MIRROR)?;
        let repo = mirror;
        let tree = work::git_text(
            &repo,
            [
                "rev-parse",
                "--verify",
                "--end-of-options",
                &format!("{reference}^{{tree}}"),
            ],
        )
        .map_err(|_| refused(format!("unknown tree {reference}")))?;
        let commit = work::git_text(
            &repo,
            [
                "rev-parse",
                "--verify",
                "--end-of-options",
                &format!("{reference}^{{commit}}"),
            ],
        )
        .ok();
        (repo, tree, commit)
    };
    Ok(Tree { repo, tree, commit })
}

impl Tree {
    fn profiles(&self, state: &State, comparison: bool) -> Result<Profiles, Error> {
        let _mirror = state.lock("mirror", Duration::from_secs(300))?;
        tree_profiles(&self.repo, &self.tree, comparison)
    }
}

/// PT-21-2 entry point: resolve a reference to (repository, tree, commit).
pub fn resolve_source(state: &State, reference: &str) -> Result<(PathBuf, String, Option<String>), Error> {
    let Tree { repo, tree, commit } = resolve_tree(state, reference)?;
    Ok((repo, tree, commit))
}

/// PT-21-2 entry point: the build profiles of `tree`. The caller holds the mirror lock.
pub(crate) fn source_profiles(repo: &Path, tree: &str) -> Result<Profiles, Error> {
    tree_profiles(repo, tree, false)
}

/// Profiles of `tree` in `repo`; the caller holds the mirror lock.
fn tree_profiles(repo: &Path, tree: &str, comparison: bool) -> Result<Profiles, Error> {
    let read = |path| work::git_text(repo, ["show", &format!("{tree}:{path}")]);
    let text = read("windrivers2/profiles.toml")?;
    let mk = work::git_text(repo, ["ls-tree", tree, "--", "windrivers2/mk"])?;
    if mk.starts_with("040000 tree ") {
        let makefiles = work::git_text(
            repo,
            [
                "grep",
                "-h",
                "-I",
                "-e",
                "",
                tree,
                "--",
                "windrivers2/Makefile",
                ":(glob)windrivers2/mk/**/*.mk",
            ],
        )?;
        let mut declarations = BTreeSet::new();
        crate::profile::collect_assignments(&makefiles, &mut declarations);
        if comparison {
            Profiles::parse_for_comparison(&text, Some(&declarations))
        } else {
            Profiles::parse(&text, &declarations)
        }
    } else if comparison {
        // Resolve the build key and create a job so candidate validation can report this path.
        Profiles::parse_for_comparison(&text, None)
    } else {
        Profiles::parse_without_declarations(&text)
    }
    .map_err(|error| refused(error.to_string()))
}

struct RunInputs<'a> {
    repo: &'a Path,
    profile: &'a Profile,
    key: &'a str,
    key_text: &'a str,
    verify: bool,
}

fn run_job(state: &State, config: &Config<'_>, job: &mut Job<'_>, args: RunInputs<'_>) -> io::Result<Status> {
    run_job_with(state, config, job, args, compile, |state, job| {
        let started = job.started();
        admit_build_side(
            state,
            job,
            config.jobs,
            "build-verify",
            (|budget| Measurement::sample_cpu_for(state, budget), Measurement::read),
            || started.elapsed(),
            std::thread::sleep,
        )
    })
}

fn run_job_with(
    state: &State,
    config: &Config<'_>,
    job: &mut Job<'_>,
    args: RunInputs<'_>,
    mut compile: impl FnMut(&State, &Config<'_>, &mut Job<'_>, &Path, &Profile, &Allocation) -> io::Result<Compiled>,
    admit_second: impl FnOnce(&State, &mut Job<'_>) -> io::Result<()>,
) -> io::Result<Status> {
    let RunInputs {
        repo,
        profile,
        key,
        key_text,
        verify,
    } = args;
    let scratch = job.scratch().to_path_buf();
    let id = job.result_mut().job_id.clone();
    let inputs = job.result_mut().inputs.clone();
    let mut built = None;
    let mut identity = None;
    if published(state, key)?.is_none() || verify {
        let _mirror = state.lock("mirror", Duration::from_secs(300))?;
        let source = archive(state, repo, &inputs.tree, &scratch)?;
        if verify {
            archive(state, repo, &inputs.tree, &scratch.join("verify"))?;
        }
        // Validate the complete candidate profile before invoking make.
        Profiles::load(&source.join("windrivers2")).map_err(|error| profile_failure(error, &source))?;
    }
    let published_build = reuse_or_build(state, key, &id, (&inputs.tree, inputs.commit.as_deref()), || {
        let allocation = allocate(state, job, key, &inputs.tree, profile)?;
        let result = compile(state, config, job, &scratch, profile, &allocation)?;
        let files = write_manifest(
            state,
            config,
            profile,
            (&inputs.tree, inputs.commit.as_deref()),
            (key, key_text),
            &allocation,
            &result,
        )?;
        let output = result.output.clone();
        identity = Some(allocation);
        built = Some((result, files));
        Ok(output)
    });
    let stopped = job.stop_build_wine();
    let (path, reused) = match published_build {
        Ok(built) => built,
        Err(error) => {
            stopped?;
            return Err(error);
        }
    };
    let manifest = path.join("manifest.json");
    let artifact: Artifact = serde_json::from_reader(File::open(&manifest)?)?;
    let mut result = json!({
        "artifact":{"key": key,"key_text": key_text,"path":path,"manifest_sha256":crate::sha256_file(manifest)?,
            "reused":reused,"versions":{"driver_ver":artifact.versions["driver_ver"],
                "file_version":artifact.versions["file_version"],"iso_label":artifact.versions["iso_label"]}},
        "repro":null,"compare":null,"compare_unmatched":null
    });
    job.result_mut().block.insert("build".into(), result.clone());
    stopped?;
    let mut status = Status::Pass;
    if verify {
        let allocation = if let Some(identity) = identity {
            identity
        } else {
            allocate(state, job, key, &inputs.tree, profile)?
        };
        let symbols = profile.switches().get("OSVGPU_KMD_SYMBOLS") == Some(&1);
        let (first, first_files) = if let Some(built) = built {
            built
        } else {
            let first = compile(state, config, job, &scratch, profile, &allocation);
            job.stop_build_wine()?;
            let first = first?;
            let files = inventory(&first.output)?;
            (first, files)
        };
        admit_second(state, job)?;
        let second = compile(state, config, job, &scratch.join("verify"), profile, &allocation);
        job.stop_build_wine()?;
        let second = side_b_result(second, profile.name())?;
        let second_files = inventory(&second.output)?;
        let first_paths: Vec<_> = first_files.iter().map(|file| comparison_path(&file.path)).collect();
        let second_paths: Vec<_> = second_files.iter().map(|file| comparison_path(&file.path)).collect();
        let first_digests = repro_digests(&first_files, &first_paths);
        let second_digests = repro_digests(&second_files, &second_paths);
        let toolchain = checked_toolchain(
            job,
            config.digest,
            "compare",
            Verified::open(&state.path("toolchain")?, config.digest),
        )?;
        let driver_ver = allocation.driver_ver()?;
        let iso_label = allocation.iso_label()?;
        let epoch = allocation.source_date_epoch()?;
        let first_programs: Vec<_> = first.programs.iter().map(String::as_str).collect();
        let second_programs: Vec<_> = second.programs.iter().map(String::as_str).collect();
        let first_side = ScratchBuild {
            root: &scratch,
            toolchain: &toolchain,
            driver_ver: &driver_ver,
            epoch,
            iso_label: &iso_label,
            programs: &first_programs,
        };
        let second_side = ScratchBuild {
            root: &second.scratch,
            programs: &second_programs,
            ..first_side
        };
        let mut repro = repro::compare_builds(
            &first_digests,
            &second_digests,
            symbols,
            Some([&first_side, &second_side]),
        )?;
        for entry in &mut repro.differences {
            if let Some(file) = first_files
                .iter()
                .chain(&second_files)
                .find(|file| comparison_path(&file.path) == entry.path)
            {
                entry.path.clone_from(&file.path);
            }
        }
        if repro.outcome == repro::Outcome::Different {
            status = Status::Fail;
        }
        result["repro"] = serde_json::to_value(repro)?;
        job.result_mut().block.insert("build".into(), result);
    }
    Ok(status)
}

fn build_spec(pending: Pending, admission: Admission, wait: Option<AdmissionWait>) -> io::Result<Document> {
    let mut spec = pending.result(admission);
    spec.infra_events
        .extend(wait.map(|wait| wait.event("admission")).transpose()?);
    Ok(spec)
}

fn admit_build<'a>(
    state: &'a State,
    pending: Pending,
    keys: &[String],
    bounds: Bounds,
    verify: bool,
    (mut sample_cpu, mut read_measurement): (
        impl FnMut() -> io::Result<CpuSample>,
        impl FnMut(&Path, &CpuSample) -> io::Result<Measurement>,
    ),
    mut sleep: impl FnMut(Duration),
) -> io::Result<Job<'a>> {
    let compare = pending.inputs.base_tree.is_some();
    let cache_key = keys.first().filter(|_| !compare && !verify);
    let cache_admission = Admission {
        checked_utc: crate::state::utc_now(),
        cpu_percent: None,
        mem_percent: None,
        mem_available_gib: None,
        free_gib: None,
        job_dir_gib_max: 10.0,
        waited_ms: 0,
        planned: Bounds { cpus: 0, mem_gib: 0 },
        recent_admitted: Vec::new(),
        edi: None,
    };
    let start = Instant::now();
    let mut wait = None;
    let mut job = 'admission: loop {
        if start.elapsed() >= BUILD_TIMEOUT {
            return Err(io::Error::new(io::ErrorKind::TimedOut, "build admission timed out"));
        }
        if let Some(key) = cache_key {
            let scheduler = state.scheduler_until(start + BUILD_TIMEOUT)?;
            if published(state, key)?.is_some() {
                break scheduler.create_with_artifacts(build_spec(pending, cache_admission, wait)?, keys.to_vec())?;
            }
        }
        let mut reason = "cpu";
        for _ in 0..3 {
            let sample = sample_cpu()?;
            let scheduler = state.scheduler_until(start + BUILD_TIMEOUT)?;
            if let Some(key) = cache_key
                && published(state, key)?.is_some()
            {
                break 'admission scheduler
                    .create_with_artifacts(build_spec(pending, cache_admission, wait)?, keys.to_vec())?;
            }
            if sample.is_stale() {
                continue;
            }

            let measured = read_measurement(state.tmp(), &sample)?;
            let (refusal, admission) = measure_build(&scheduler, &measured, bounds, elapsed_ms(start))?;
            match refusal {
                None => {
                    break 'admission scheduler
                        .create_with_artifacts(build_spec(pending, admission, wait)?, keys.to_vec())?;
                }
                Some(refusal) => reason = refusal,
            }
            break;
        }
        AdmissionWait::record(&mut wait, reason);
        sleep(Duration::from_secs(30));
    };
    if !compare && job.result_mut().admission.cpu_percent.is_some() {
        let admission = job.result_mut().admission.clone();
        job.record_build_admission("build", &admission)?;
    }
    Ok(job)
}

pub(crate) fn measure_build(
    scheduler: &crate::job::Scheduler<'_>,
    measured: &crate::job::Measurement,
    bounds: Bounds,
    waited_ms: u64,
) -> io::Result<(Option<&'static str>, Admission)> {
    let state = scheduler.state();
    let recent = crate::admission::Recent::read(state)?;
    Ok(measured.evaluate_with_reason(bounds, &recent.bounds(), waited_ms))
}

fn admit_build_side(
    state: &State,
    job: &mut Job<'_>,
    jobs: u32,
    step: &str,
    sampling: (
        impl FnMut(Duration) -> io::Result<CpuSample>,
        impl FnMut(&Path, &CpuSample) -> io::Result<Measurement>,
    ),
    job_elapsed: impl Fn() -> Duration,
    mut sleep: impl FnMut(Duration),
) -> io::Result<()> {
    let timeout = format!("{step} admission timed out");
    let id = job.result_mut().job_id.clone();
    let bounds = Bounds { cpus: jobs, mem_gib: 8 };
    let wait_started = job_elapsed();
    let remaining = || BUILD_TIMEOUT.saturating_sub(job_elapsed());
    let mut wait = None;
    let mut sampling = sampling;
    let outcome = (|| {
        loop {
            if remaining().is_zero() {
                return Err(io::Error::new(io::ErrorKind::TimedOut, timeout.clone()));
            }
            if job.check_cancel(step)? {
                return Err(io::Error::other("build cancelled"));
            }
            match admission::check_with(
                state,
                &id,
                step,
                bounds,
                Some(&id),
                || Ok(remaining()),
                (&mut sampling.0, &mut sampling.1),
            )? {
                Decision::Admitted(mut admission) => {
                    admission.waited_ms = job_elapsed()
                        .saturating_sub(wait_started)
                        .as_millis()
                        .try_into()
                        .unwrap_or(u64::MAX);
                    return job.record_build_admission(step, &admission);
                }
                Decision::Wait(reason) => {
                    AdmissionWait::record(&mut wait, reason);
                    if let Some(wait) = &wait {
                        job.record_admission_wait(step, wait)?;
                    }
                }
                Decision::Cancelled => {
                    job.check_cancel(step)?;
                    return Err(io::Error::other("build cancelled"));
                }
                Decision::DiskLimit { .. } => {
                    return Err(io::Error::other(format!("{step} admission hit a disk limit")));
                }
            }
            let delay = remaining().min(Duration::from_secs(30));
            if !delay.is_zero() {
                sleep(delay);
            }
        }
    })();
    let events = &mut job.result_mut().infra_events;
    if outcome
        .as_ref()
        .is_err_and(|error| error.kind() == io::ErrorKind::TimedOut)
        && remaining().is_zero()
    {
        events.push(InfraEvent {
            kind: "timeout".into(),
            at_utc: crate::state::utc_now(),
            step: step.into(),
            detail: json!(timeout),
            evidence: None,
        });
        return Err(io::Error::new(io::ErrorKind::TimedOut, timeout));
    }
    outcome
}

fn write_manifest(
    state: &State,
    config: &Config<'_>,
    profile: &Profile,
    (tree, commit): (&str, Option<&str>),
    (key, key_text): (&str, &str),
    allocation: &Allocation,
    result: &Compiled,
) -> io::Result<Vec<ArtifactFile>> {
    let artifact = Artifact {
        schema: "rounds.artifact/1".into(),
        key: key.into(),
        key_text: key_text.into(),
        tree: tree.into(),
        commit: commit.map(str::to_owned),
        profile: json!({"name": profile.name(), "digest": profile.digest(), "switches": profile.switches(), "risk": profile.risk().as_str()}),
        toolchain: config.digest.into(),
        recipe: BUILD_RECIPE,
        source_date_epoch: allocation.source_date_epoch()?,
        versions: json!({"driver_ver":allocation.driver_ver()?, "file_version":allocation.file_version()?,
                "iso_label":allocation.iso_label()?, "seq":allocation.seq,"date":allocation.date,"n":allocation.n}),
        files: inventory(&result.output)?,
        build_log: json!({"path":"build.log","sha256":crate::sha256_file(result.output.join("build.log"))?}),
        built_utc: crate::state::utc_now(),
        duration_ms: result.duration_ms,
    };
    state.json(result.output.join("manifest.json"), &artifact)?;
    Ok(artifact.files)
}

fn allocate(state: &State, job: &mut Job<'_>, key: &str, tree: &str, profile: &Profile) -> io::Result<Allocation> {
    let allocation = versions::allocate(state, key, tree, profile.name()).map_err(io::Error::other)?;
    job.result_mut().infra_events.extend(allocation.infra_event);
    Ok(allocation.registry)
}

#[derive(Debug)]
struct CandidateFailure(String);

impl std::fmt::Display for CandidateFailure {
    fn fmt(&self, formatter: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        formatter.write_str(&self.0)
    }
}

impl std::error::Error for CandidateFailure {}

fn candidate_failure(error: impl std::fmt::Display) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, CandidateFailure(error.to_string()))
}

fn profile_failure(error: crate::profile::Error, tree: &Path) -> io::Error {
    let operational = error.is_read_failure();
    match error {
        crate::profile::Error::Read { path, source } => {
            let path = path.strip_prefix(tree).unwrap_or(&path);
            let message = format!("{}: {source}", path.display());
            if operational {
                io::Error::other(message)
            } else {
                candidate_failure(message)
            }
        }
        error => candidate_failure(error),
    }
}

fn side_b_result<T>(result: io::Result<T>, profile: &str) -> io::Result<T> {
    result.map_err(|error| {
        if build_error_status(&error) == Status::Fail {
            io::Error::other(format!(
                "side B compile error (log evidence/build/verify-{profile}-b.log): {error}"
            ))
        } else {
            error
        }
    })
}

fn archive(state: &State, repo: &Path, tree: &str, scratch: &Path) -> io::Result<PathBuf> {
    let source = state.path(scratch.join("src"))?;
    eprintln!("source output: {}", source.display());
    fs::create_dir_all(&source)?;
    let archive = state.path(scratch.join("src.tar"))?;
    work::git(
        repo,
        [
            std::ffi::OsStr::new("archive"),
            "--format=tar".as_ref(),
            "--output".as_ref(),
            archive.as_os_str(),
            tree.as_ref(),
            "windrivers2".as_ref(),
        ],
    )
    .map_err(|error| io::Error::other(error.reason))?;
    crate::toolchain::run(
        Command::new("/usr/bin/tar")
            .env_clear()
            .current_dir(&source)
            .args(["-xf".as_ref(), archive.as_os_str()]),
        Duration::from_secs(300),
    )
    .map_err(io::Error::other)?;
    fs::remove_file(archive)?;
    Ok(source)
}

struct Compiled {
    output: PathBuf,
    scratch: PathBuf,
    programs: Vec<String>,
    duration_ms: u64,
}

fn build_input_failure(error: crate::manifests::Error, tree: &Path) -> io::Error {
    if error.is_read_failure() {
        io::Error::other(error.relative_message(tree))
    } else {
        candidate_failure(error.relative_message(tree))
    }
}

fn compile(
    state: &State,
    config: &Config<'_>,
    job: &mut Job<'_>,
    scratch: &Path,
    profile: &Profile,
    identity: &Allocation,
) -> io::Result<Compiled> {
    let start = Instant::now();
    let toolchains = state.path("toolchain")?;
    state.path(toolchains.join(config.digest))?;
    let toolchain = checked_toolchain(job, config.digest, "build", Verified::open(&toolchains, config.digest))?;
    let cache = state.path("cache/cc")?;
    let output = state.path(scratch.join("artifact"))?;
    let log_path = state.path(scratch.join("build.log"))?;
    eprintln!(
        "artifact staging: {}\nbuild log: {}\ncompiler cache: {}",
        output.display(),
        log_path.display(),
        cache.display()
    );
    fs::create_dir_all(&cache)?;
    fs::create_dir(&output)?;
    let log = File::create(&log_path)?;
    let tree = scratch.join("src");
    let windrivers = tree.join("windrivers2");
    let manifests =
        crate::manifests::load_plan_inputs(&windrivers).map_err(|error| build_input_failure(error, &tree))?;
    let programs = manifests
        .iter()
        .filter_map(|manifest| manifest.program.clone())
        .collect::<BTreeSet<_>>();
    let support = manifests
        .iter()
        .flat_map(|manifest| manifest.support_paths())
        .collect::<BTreeSet<_>>();
    let mut test_files = programs.clone();
    for (_, path) in &support {
        if !test_files.insert(path.clone()) {
            return Err(candidate_failure(format!(
                "support file collides with test program: {path}"
            )));
        }
    }
    let mut goals = programs.into_iter().collect::<Vec<_>>();
    goals.extend(
        support
            .iter()
            .map(|(name, _)| crate::manifests::support_make_path(name).display().to_string()),
    );
    goals.sort_unstable();
    goals.dedup();
    let programs = test_files.into_iter().collect::<Vec<_>>();
    let driver_ver = identity.driver_ver()?;
    let iso_label = identity.iso_label()?;
    let epoch = identity.source_date_epoch()?;
    let build = crate::toolchain::Build {
        toolchains: &toolchains,
        digest: config.digest,
        scratch,
        cache: &cache,
        rounds: config.rounds,
        driver_ver: &driver_ver,
        source_date_epoch: epoch,
        jobs: config.jobs,
    };
    let mut switches = profile.make_args();
    if matches!(profile.name(), "nvumd-probe" | "nvumd-discover" | "nvumd-all") {
        switches.push(format!("OSVGPU_PACKAGE_PROFILE={}", profile.name()));
    }
    let package_args = make_arguments(&switches, &[]);
    let step = match scratch.strip_prefix(job.scratch()).map_err(io::Error::other)?.to_str() {
        Some("") => "build".to_owned(),
        Some("verify") => "build-verify".to_owned(),
        Some("compare/base") => format!("compare-{}-base", profile.name()),
        Some("compare/candidate") => format!("compare-{}-candidate", profile.name()),
        _ => return Err(invalid("unknown build side")),
    };
    run_make(job, config.rounds, &build, &step, &package_args, &log)?;
    if !goals.is_empty() {
        let mut program_args = make_arguments(&switches, &goals);
        if support.iter().any(|(name, _)| name.ends_with(".spv")) {
            program_args.push(crate::manifests::SPIRV_MAKE_OVERRIDE.into());
        }
        run_make(
            job,
            config.rounds,
            &build,
            &format!("{step}-programs"),
            &program_args,
            &log,
        )?;
    }
    let build_files = scratch.join("build");
    for (name, path) in support {
        let source = build_files.join(crate::manifests::support_make_path(name));
        let destination = build_files.join(&path);
        if source == destination {
            if !fs::symlink_metadata(&source).is_ok_and(|metadata| metadata.is_file()) {
                return Err(candidate_failure(format!("missing test support file {path}")));
            }
        } else {
            if destination.try_exists()? {
                return Err(candidate_failure(format!(
                    "support file collides with build output: {path}"
                )));
            }
            copy_file(&source, &destination)
                .map_err(|error| candidate_failure(format!("cannot stage test support file {path}: {error}")))?;
        }
    }
    let program_refs = programs.iter().map(String::as_str).collect::<Vec<_>>();
    let side = ScratchBuild {
        root: scratch,
        toolchain: &toolchain,
        driver_ver: &driver_ver,
        epoch,
        iso_label: &iso_label,
        programs: &program_refs,
    };
    let genisoimage = checked_toolchain(job, config.digest, "iso", toolchain.program("genisoimage"))?;
    repro::make_iso_with_program(&side, &scratch.join("stage/wddm"), scratch, &genisoimage)
        .map_err(io::Error::other)?;
    let package = output.join("package");
    let symbols = output.join("symbols");
    let tests = output.join("tests");
    let iso = output.join("iso");
    for directory in [&package, &symbols, &tests, &iso] {
        fs::create_dir(directory)?;
    }
    for entry in fs::read_dir(scratch.join("stage/wddm"))? {
        let entry = entry?;
        let destination = if entry.path().extension().is_some_and(|ext| ext == "pdb") {
            &symbols
        } else {
            &package
        };
        copy_file(&entry.path(), &destination.join(entry.file_name()))?;
    }
    for name in ["DRIVER-VER", "select.exe", "SHA256SUMS"] {
        copy_file(&scratch.join("stage").join(name), &package.join(name))?;
    }
    for program in &programs {
        copy_file(&scratch.join("build").join(program), &tests.join(program))?;
    }
    for entry in fs::read_dir(windrivers.join("tests"))? {
        let entry = entry?;
        if entry.file_name().to_string_lossy().ends_with(".test.toml") {
            let destination = tests.join(entry.file_name());
            if destination.try_exists()? {
                return Err(candidate_failure(format!(
                    "test file collides with manifest: {}",
                    destination.display()
                )));
            }
            copy_file(&entry.path(), &destination)?;
        }
    }
    fs::copy(scratch.join("out.iso"), iso.join(format!("{iso_label}.iso")))?;
    fs::copy(log_path, output.join("build.log"))?;
    Ok(Compiled {
        output,
        scratch: scratch.into(),
        programs,
        duration_ms: elapsed_ms(start),
    })
}

fn make_arguments(switches: &[String], programs: &[String]) -> Vec<OsString> {
    let mut args: Vec<_> = switches.iter().map(OsString::from).collect();
    if programs.is_empty() {
        args.push("wddm-trial-package".into());
    } else {
        args.extend(programs.iter().map(|program| format!("../../build/{program}").into()));
    }
    args
}

fn run_make(
    job: &mut Job<'_>,
    rounds: &Path,
    build: &crate::toolchain::Build<'_>,
    name: &str,
    arguments: &[OsString],
    log: &File,
) -> io::Result<()> {
    let input = build.scratch.join("bwrap.args");
    let verified = checked_toolchain(job, build.digest, name, Verified::open(build.toolchains, build.digest))?;
    let command = build.build_command(&verified, arguments, &input, job.scratch())?;
    let step = LocalStep {
        wine: true,
        name: name.into(),
        program: command.get_program().into(),
        args: command.get_args().map(OsString::from).collect(),
        env: command
            .get_envs()
            .filter_map(|(name, value)| Some((name.into(), value?.into())))
            .collect(),
        timeout: BUILD_TIMEOUT,
        failure: Status::Fail,
    };
    let outcome = job.run_logged_step(&step, rounds, log, &input);
    let cleanup = fs::remove_file(input);
    make_step_result(outcome)?;
    cleanup
}

fn make_step_result(outcome: io::Result<StepOutcome>) -> io::Result<()> {
    // The job runtime returns process-control failures as errors, including a failed
    // termination after the deadline. Only a recorded nonzero make exit is a compile failure.
    match outcome.map_err(io::Error::other)? {
        StepOutcome::Exited(status) if status.success() => Ok(()),
        StepOutcome::Exited(status) => Err(candidate_failure(format!("make exited with {status}"))),
        StepOutcome::Cancelled => Err(io::Error::other("build cancelled")),
        StepOutcome::TreeRemoved => Err(io::Error::other("resolved build tree was removed")),
        StepOutcome::Timeout => Err(io::Error::new(io::ErrorKind::TimedOut, "make timed out")),
        StepOutcome::DiskLimit { .. } => Err(io::Error::other("build disk limit")),
    }
}

fn elapsed_ms(start: Instant) -> u64 {
    u64::try_from(start.elapsed().as_millis()).unwrap_or(u64::MAX)
}

fn copy_file(source: &Path, destination: &Path) -> io::Result<()> {
    if !fs::symlink_metadata(source)?.is_file() {
        return Err(invalid("artifact input must be a regular file"));
    }
    fs::create_dir_all(destination.parent().ok_or_else(|| invalid("missing artifact parent"))?)?;
    fs::copy(source, destination)?;
    Ok(())
}

fn inventory(root: &Path) -> io::Result<Vec<ArtifactFile>> {
    fn visit(root: &Path, directory: &Path, output: &mut Vec<ArtifactFile>) -> io::Result<()> {
        for entry in fs::read_dir(directory)? {
            let entry = entry?;
            let path = entry.path();
            let relative = path.strip_prefix(root).map_err(io::Error::other)?;
            let relative = relative
                .to_str()
                .ok_or_else(|| invalid("artifact path must be UTF-8"))?;
            let kind = entry.file_type()?;
            if kind.is_dir() {
                visit(root, &path, output)?;
                continue;
            }
            if !kind.is_file() {
                return Err(invalid("artifact input must be a regular file"));
            }
            let role = if relative.starts_with("tests/") {
                "test"
            } else {
                match (relative, path.extension().and_then(|ext| ext.to_str())) {
                    ("package/select.exe", _) => "installer",
                    (_, Some("sys")) => "sys",
                    (_, Some("dll")) => "umd",
                    (_, Some("exe")) => "exe",
                    (_, Some("inf")) => "inf",
                    (_, Some("cat")) => "cat",
                    (_, Some("pdb")) => "pdb",
                    (_, Some("iso")) => "iso",
                    _ => "other",
                }
            };
            let unsigned_sha256 = if matches!(role, "sys" | "umd" | "exe" | "test" | "installer") {
                repro::unsigned_sha256(&fs::read(&path)?)
            } else {
                None
            };
            output.push(ArtifactFile {
                path: relative.into(),
                sha256: crate::sha256_file(&path)?,
                bytes: entry.metadata()?.len(),
                role: role.into(),
                unsigned_sha256,
            });
        }
        Ok(())
    }
    let mut files = Vec::new();
    for name in ["package", "tests", "symbols", "iso"] {
        visit(root, &root.join(name), &mut files)?;
    }
    files.sort_unstable_by(|a, b| a.path.cmp(&b.path));
    Ok(files)
}

fn comparison_path(path: &str) -> String {
    match path {
        "package/DRIVER-VER" | "package/SHA256SUMS" | "package/select.exe" => path[8..].into(),
        path if path.starts_with("iso/") => "out.iso".into(),
        path if path.starts_with("package/") || path.starts_with("symbols/") => format!("wddm/{}", &path[8..]),
        path => path.into(),
    }
}

fn repro_digests<'a>(files: &'a [ArtifactFile], paths: &'a [String]) -> Vec<FileDigest<'a>> {
    files
        .iter()
        .zip(paths)
        .map(|(file, path)| FileDigest {
            path,
            sha256: &file.sha256,
            unsigned_sha256: file.unsigned_sha256.as_deref(),
        })
        .collect()
}

#[cfg(test)]
mod tests {
    #[test]
    fn make_deadline_is_infra_even_when_termination_fails() {
        for outcome in [
            Ok(StepOutcome::Timeout),
            Err(io::Error::new(
                io::ErrorKind::PermissionDenied,
                "injected termination failure",
            )),
            Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "injected termination failure",
            )),
        ] {
            let expected_kind = if outcome.is_err() {
                io::ErrorKind::Other
            } else {
                io::ErrorKind::TimedOut
            };
            let error = make_step_result(outcome).unwrap_err();
            assert_eq!(error.kind(), expected_kind);
            let status = build_error_status(&error);
            assert_eq!(status, Status::Infra, "{error}");
            assert_eq!(status.exit_code(), 4);
        }
    }

    #[test]
    fn verify_compile_exit_is_infra() {
        use std::os::unix::process::ExitStatusExt;

        let exit = std::process::ExitStatus::from_raw(2 << 8);
        let first = make_step_result(Ok(StepOutcome::Exited(exit))).unwrap_err();
        assert_eq!(build_error_status(&first).exit_code(), 1);
        let second = side_b_result(Err::<(), _>(first), "default").unwrap_err();
        assert_eq!(build_error_status(&second).exit_code(), 4);
        assert_eq!(
            second.to_string(),
            "side B compile error (log evidence/build/verify-default-b.log): make exited with exit status: 2"
        );
    }

    #[test]
    fn started_job_toolchain_mismatch_is_infra() {
        let workspace = Workspace::new();
        let digest = "a".repeat(64);
        let import = workspace.0.join(&digest);
        fs::create_dir(&import).unwrap();
        fs::write(import.join("MANIFEST"), "modified").unwrap();
        let Err(error) = Verified::open(&workspace.0, &digest) else {
            panic!("modified toolchain was accepted");
        };
        assert_eq!(error.kind(), io::ErrorKind::InvalidData);
        assert_eq!(build_error_status(&error).exit_code(), 4);
        let (event, error) = toolchain_failure(&digest, "build", error);
        let summary = format!("refused: toolchain {digest} modified: MANIFEST");
        assert_eq!(build_error_status(&error).exit_code(), 4);
        assert_eq!(error.to_string(), summary);
        assert_eq!(event.kind, "toolchain-unverified");
        assert_eq!(
            event.detail,
            json!({"toolchain": digest, "path": "MANIFEST", "message": summary})
        );
    }

    #[test]
    fn started_job_incomplete_toolchain_check_is_infra() {
        let digest = "a".repeat(64);
        let (event, error) = toolchain_failure(
            &digest,
            "build",
            io::Error::new(io::ErrorKind::TimedOut, "verification deadline exceeded"),
        );
        assert_eq!(build_error_status(&error).exit_code(), 4);
        assert_eq!(
            error.to_string(),
            format!("refused: toolchain {digest} unverified: verification deadline exceeded")
        );
        assert_eq!(event.kind, "toolchain-unverified");
        assert_eq!(
            event.detail,
            json!({"toolchain": digest, "path": null, "message": "verification deadline exceeded"})
        );
    }

    #[test]
    fn invalid_candidate_profiles_fail() {
        let workspace = Workspace::new();
        let error = Profiles::load(&workspace.0)
            .map_err(|error| profile_failure(error, &workspace.0))
            .unwrap_err();
        assert_eq!(build_error_status(&error).exit_code(), 1);
    }

    #[test]
    fn candidate_input_read_error_is_infra() {
        let workspace = Workspace::new();
        let windrivers = workspace.0.join("windrivers2");
        fs::create_dir(&windrivers).unwrap();
        let path = windrivers.join("profiles.toml");
        fs::create_dir(windrivers.join("mk")).unwrap();
        fs::write(windrivers.join("Makefile"), "").unwrap();
        fs::write(&path, "malformed = [").unwrap();
        let error = Profiles::load(&windrivers)
            .map_err(|error| profile_failure(error, &workspace.0))
            .unwrap_err();
        assert_eq!(build_error_status(&error), Status::Fail);

        let error = profile_failure(
            crate::profile::Error::Read {
                path: path.clone(),
                source: io::Error::other("injected read error"),
            },
            &workspace.0,
        );
        assert_eq!(build_error_status(&error).exit_code(), 4);
        let side_b = side_b_result(Err::<(), _>(error), "default").unwrap_err();
        assert_eq!(build_error_status(&side_b).exit_code(), 4);
        assert_eq!(side_b.to_string(), "windrivers2/profiles.toml: injected read error");
        assert!(side_b.to_string().chars().count() <= 200);

        fs::remove_file(&path).unwrap();
        fs::create_dir(&path).unwrap();
        let error = Profiles::load(&windrivers)
            .map_err(|error| profile_failure(error, &workspace.0))
            .unwrap_err();
        assert_eq!(build_error_status(&error), Status::Fail);

        fs::remove_dir(&path).unwrap();
        fs::write(
            &path,
            "schema = 1\n[profile.default]\ndescription = 'Fixture'\nrisk = 'user-mode'\nswitches = {}\n",
        )
        .unwrap();
        fs::write(windrivers.join("tests"), "").unwrap();
        let error = crate::manifests::load_plan_inputs(&windrivers).unwrap_err();
        assert!(!error.is_read_failure(), "{error}");
        fs::remove_dir(windrivers.join("mk")).unwrap();
        fs::write(windrivers.join("mk"), "").unwrap();
        let error = Profiles::load(&windrivers)
            .map_err(|error| profile_failure(error, &workspace.0))
            .unwrap_err();
        assert_eq!(build_error_status(&error), Status::Fail);
    }

    use super::*;
    use std::sync::{
        Barrier,
        atomic::{AtomicUsize, Ordering},
    };

    struct Workspace(PathBuf);

    impl Workspace {
        fn new() -> Self {
            let path = std::env::temp_dir().join(job_id().unwrap());
            fs::create_dir(&path).unwrap();
            fs::create_dir_all(path.join("src/.git")).unwrap();
            fs::create_dir(path.join("tmp")).unwrap();
            Self(path)
        }
    }

    impl Drop for Workspace {
        fn drop(&mut self) {
            crate::toolchain::remove_import_partial(&State::open(&self.0).unwrap(), &self.0.join("tmp/artifacts"))
                .unwrap();
            fs::remove_dir_all(&self.0).unwrap();
        }
    }

    const PROFILE: &str =
        "schema = 1\n[profile.default]\nrisk = \"user-mode\"\ndescription = \"Default\"\nswitches = {}\n";
    const TREE: &str = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    const TOOLCHAIN: &str = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";

    fn pending(tree: &str) -> Pending {
        Pending {
            schema: "rounds.result/1".into(),
            kind: "build".into(),
            job_id: job_id().unwrap(),
            created_utc: crate::state::utc_now(),
            tool: Tool {
                tool_id: "dev".into(),
                commit: TREE.into(),
                binary_sha256: TOOLCHAIN.into(),
                rust_toolchain: TOOLCHAIN.into(),
            },
            caller: Caller {
                role: Role::Worker,
                agent: "test".into(),
                card: None,
            },
            request: json!({"tree": tree, "profile": "default", "verify_repro": false}),
            inputs: Inputs {
                tree: tree.into(),
                commit: None,
                base_tree: None,
                profile: Some("default".into()),
                toolchain: TOOLCHAIN.into(),
            },
            admission: None,
        }
    }

    fn measurement(cpus: u32) -> crate::job::Measurement {
        crate::job::Measurement {
            cpus,
            cpu_percent: 5.0,
            total_memory: 128 << 30,
            available_memory: 100 << 30,
            free_bytes: 200 << 30,
        }
    }

    fn artifact_keys(state: &State, id: &str) -> Option<Vec<String>> {
        let path = state.path(format!("jobs/{id}/job.json")).unwrap();
        serde_json::from_slice::<crate::job::JobRecord>(&fs::read(path).unwrap())
            .unwrap()
            .artifact_keys
    }

    #[test]
    fn scheduled_repro_uses_utc_queue_and_runs_both_sides_of_published_key() {
        use crate::queue::{self, LeasedSlot, SlotBackend};
        use std::sync::Mutex;
        use std::time::SystemTime;

        struct FakeBuild<'a> {
            state: &'a State,
            config: Config<'a>,
            builds: Mutex<Vec<String>>,
        }

        impl SlotBackend for FakeBuild<'_> {
            fn slots(&self) -> &[&str] {
                &[]
            }

            fn supports(&self, kind: &str) -> bool {
                kind == "build"
            }

            fn run(&self, _: &str, _: bool, _: &mut Job<'_>) -> io::Result<(Status, String)> {
                panic!("scheduled build requested a slot")
            }

            fn execute(&self, slots: &[LeasedSlot], job: &mut Job<'_>) -> io::Result<(Status, String)> {
                assert!(slots.is_empty());
                execute_scheduled_with(self.state, &self.config, job, |state, config, job, args| {
                    run_job_with(
                        state,
                        config,
                        job,
                        args,
                        |_, _, _, scratch, _, _| {
                            let side = scratch.file_name().unwrap().to_str().unwrap();
                            self.builds.lock().unwrap().push(side.into());
                            if side == "verify" {
                                return Err(io::Error::other("fake second build completed"));
                            }
                            let output = scratch.join("fake-artifact");
                            for dir in ["package", "tests", "symbols", "iso"] {
                                fs::create_dir_all(output.join(dir))?;
                            }
                            Ok(Compiled {
                                output,
                                scratch: scratch.into(),
                                programs: Vec::new(),
                                duration_ms: 0,
                            })
                        },
                        |_, _| Ok(()),
                    )
                })
            }
        }

        let workspace = Workspace::new();
        let state = State::open(&workspace.0).unwrap();
        let src = workspace.0.join("src");
        let driver = src.join("windrivers2");
        fs::create_dir_all(driver.join("mk")).unwrap();
        fs::write(driver.join("profiles.toml"), PROFILE).unwrap();
        fs::write(driver.join("Makefile"), "all:\n").unwrap();
        fs::write(driver.join("mk/fixture.mk"), "").unwrap();
        work::git(&src, ["init", "-b", "main"]).unwrap();
        work::git(&src, ["add", "windrivers2"]).unwrap();
        work::git(
            &src,
            [
                "-c",
                "user.name=Fixture",
                "-c",
                "user.email=fixture@example.invalid",
                "commit",
                "-m",
                "fixture",
            ],
        )
        .unwrap();
        fs::create_dir(state.path("mirror").unwrap()).unwrap();
        work::git(&src, ["clone", "--bare", ".", "../tmp/mirror/vgpu-drivers.git"]).unwrap();
        let source = resolve_tree(&state, "main").unwrap();
        let profiles = source.profiles(&state, false).unwrap();
        let (key, key_text) = key(&source.tree, profiles.get("default").unwrap(), TOOLCHAIN);
        let artifact = state.path(format!("artifacts/{key}/manifest.json")).unwrap();
        state
            .json(
                artifact,
                &Artifact {
                    schema: "rounds.artifact/1".into(),
                    key: key.clone(),
                    key_text,
                    tree: source.tree.clone(),
                    commit: source.commit.clone(),
                    profile: json!({}),
                    toolchain: TOOLCHAIN.into(),
                    recipe: BUILD_RECIPE,
                    source_date_epoch: 0,
                    versions: json!({"driver_ver":"12/01/2026,2026.12.1.1","file_version":"2026.12.1.1","iso_label":"OSVGPU_20261201_1"}),
                    files: Vec::new(),
                    build_log: json!({}),
                    built_utc: crate::state::utc_now(),
                    duration_ms: 0,
                },
            )
            .unwrap();

        let backend = FakeBuild {
            state: &state,
            config: Config {
                rounds: &src,
                digest: TOOLCHAIN,
                jobs: 4,
                tool: pending(TREE).tool,
            },
            builds: Mutex::new(Vec::new()),
        };
        let request = Request {
            tree: "main",
            profile: "default",
            compare: None,
            verify_repro: true,
            no_wait: false,
        };
        let caller = Caller {
            role: Role::Coordinator,
            agent: "rounds".into(),
            card: None,
        };
        let name = "repro-main-default";
        let time = |value| SystemTime::UNIX_EPOCH + crate::state::parse_utc_seconds(value).unwrap();
        let at = Duration::from_secs(3 * 3600);
        let mut ids = Vec::new();
        let mut submit = |state: &State, now| {
            queue::submit_scheduled_build(state, name, now, at, |id| {
                ids.push(id.clone());
                prepare_scheduled(state, &caller, &backend.config, &request, id)
                    .map_err(|error| io::Error::other(error.reason))
            })
            .unwrap();
        };
        submit(&state, time("2026-12-01T03:00:00Z"));
        submit(&state, time("2026-12-01T03:01:00Z"));
        let restarted = State::open(&workspace.0).unwrap();
        submit(&restarted, time("2026-12-02T02:59:59Z"));

        // A restart after a queue commit but before the watermark commit.
        let digest = crate::sha256(name.as_bytes()).unwrap();
        fs::remove_file(state.path(format!("state/schedule/{digest}.json")).unwrap()).unwrap();
        submit(&restarted, time("2026-12-02T02:59:59Z"));
        let marker = state.path(format!("state/schedule/{digest}.json")).unwrap();
        let prior = fs::read(&marker).unwrap();
        submit(&restarted, time("2026-12-04T03:00:00Z"));
        // Model termination after writing the Dec 4 queue entry but before
        // replacing the Dec 1 watermark, then restart with a rolled-back clock.
        fs::write(&marker, prior).unwrap();
        let rolled_back = State::open(&workspace.0).unwrap();
        submit(&rolled_back, time("2026-12-03T03:00:00Z"));
        let latest = crate::state::parse_utc_seconds("2026-12-04T03:00:00Z")
            .unwrap()
            .as_secs();
        let watermark = || serde_json::from_slice::<u64>(&fs::read(&marker).unwrap()).unwrap();
        assert_eq!(ids.len(), 2);
        assert_eq!(watermark(), latest);
        assert!(ids[0].starts_with("build-20261201T030000Z-"));
        assert!(ids[1].starts_with("build-20261204T030000Z-"));

        let paths: Vec<_> = ids
            .iter()
            .map(|id| state.path(format!("runs/{id}/result.json")).unwrap())
            .collect();
        let deadline = Instant::now() + Duration::from_secs(10);
        queue::schedule_with(&restarted, &backend, || Ok(measurement(22)), &mut || {
            assert!(Instant::now() < deadline, "scheduled results did not arrive");
            Ok(!paths.iter().all(|path| path.exists()))
        })
        .unwrap();
        let mut builds = backend.builds.into_inner().unwrap();
        builds.sort();
        assert_eq!(builds, ["scratch", "scratch", "verify", "verify"]);
        for (id, path) in ids.iter().zip(paths) {
            assert!(matches!(
                crate::job::show_result(&state, id).unwrap(),
                crate::job::ShownResult::Complete
            ));
            let result: Document = serde_json::from_slice(&fs::read(path).unwrap()).unwrap();
            assert_eq!(result.caller.role, caller.role);
            assert_eq!(result.caller.agent, caller.agent);
            assert_eq!(result.caller.card, caller.card);
            assert_eq!(result.inputs.tree, source.tree);
            assert_eq!(result.inputs.commit, source.commit);
            assert_eq!(result.request["tree"], "main");
            assert_eq!(result.request["verify_repro"], true);
            assert_eq!(result.admission.planned.mem_gib, 8);
            assert_eq!(result.block["build"]["artifact"]["key"], key);
            assert_eq!(result.block["build"]["artifact"]["reused"], true);
            assert_eq!(result.status, Status::Infra);
            assert!(
                result.summary.contains("fake second build completed"),
                "{}",
                result.summary
            );
        }
    }

    #[test]
    fn both_build_cache_hit_paths_record_artifact_key() {
        for initially_published in [true, false] {
            let workspace = Workspace::new();
            let state = State::open(&workspace.0).unwrap();
            let spec = pending(TREE);
            let id = spec.job_id.clone();
            let publish = || {
                let path = state.path(format!("artifacts/{TOOLCHAIN}")).unwrap();
                fs::create_dir_all(&path).unwrap();
                fs::write(path.join("manifest.json"), b"{}").unwrap();
            };
            if initially_published {
                publish();
            }
            let mut job = admit_build(
                &state,
                spec,
                &[TOOLCHAIN.into()],
                Bounds { cpus: 4, mem_gib: 8 },
                false,
                (
                    || {
                        assert!(!initially_published, "an immediate cache hit sampled the CPU");
                        publish();
                        Ok(CpuSample::fixture(5.0))
                    },
                    |_: &Path, _: &CpuSample| panic!("a cache hit read host capacity"),
                ),
                |_| panic!("a cache hit waited"),
            )
            .unwrap();
            assert_eq!(job.result_mut().admission.cpu_percent, None);
            assert_eq!(
                artifact_keys(&state, &id),
                Some(vec![TOOLCHAIN.into()]),
                "initially_published={initially_published}"
            );
        }
    }

    #[test]
    fn concurrent_build_admissions_wait_for_scheduler() {
        use std::sync::Barrier;

        let workspace = Workspace::new();
        let state = State::open(&workspace.0).unwrap();
        let held = state.scheduler().unwrap();
        let sampling = Barrier::new(3);
        std::thread::scope(|scope| {
            let contender = || {
                let spec = pending(TREE);
                let mut first_sample = true;
                let mut job = admit_build(
                    &state,
                    spec,
                    &[TOOLCHAIN.into()],
                    Bounds { cpus: 1, mem_gib: 1 },
                    true,
                    (
                        || {
                            if std::mem::take(&mut first_sample) {
                                sampling.wait();
                            }
                            Ok(CpuSample::fixture(5.0))
                        },
                        |_: &Path, _: &CpuSample| Ok(measurement(22)),
                    ),
                    |_| panic!("CPU admission should not wait"),
                )
                .unwrap();
                assert_eq!(job.result_mut().admission.cpu_percent, Some(5.0));
            };
            let first = scope.spawn(contender);
            let second = scope.spawn(contender);
            sampling.wait();
            // Give both callers a chance to observe the held scheduler lock.
            std::thread::sleep(Duration::from_millis(100));
            let waiting = !first.is_finished() && !second.is_finished();
            drop(held);
            assert!(waiting, "both builds should wait while scheduler is held");
            first.join().unwrap();
            second.join().unwrap();
        });
    }

    #[test]
    fn measured_build_records_artifact_key_and_recent_reservations() {
        let workspace = Workspace::new();
        let state = State::open(&workspace.0).unwrap();
        let bounds = Bounds { cpus: 4, mem_gib: 8 };
        let build = |spec| {
            admit_build(
                &state,
                spec,
                &[TOOLCHAIN.into()],
                bounds,
                false,
                (
                    || Ok(CpuSample::fixture(5.0)),
                    |_: &Path, _: &CpuSample| Ok(measurement(22)),
                ),
                |_| panic!("an admissible build waited"),
            )
            .unwrap()
        };
        let mut first = build(pending(TREE));
        let mut second = build(pending(TREE));
        assert_eq!(
            second.result_mut().admission.recent_admitted,
            [first.result_mut().job_id.clone()]
        );
        assert_eq!(
            artifact_keys(&state, &second.result_mut().job_id),
            Some(vec![TOOLCHAIN.into()])
        );
    }

    fn assert_wait_event(events: &[InfraEvent], step: &str) {
        let waits: Vec<_> = events.iter().filter(|event| event.kind == "admission-wait").collect();
        assert_eq!(waits.len(), 1, "expected one {step} wait event");
        assert_eq!(waits[0].step, step);
        assert_eq!(waits[0].detail["count"], 1);
        assert_eq!(waits[0].detail["last_reason"], "cpu");
    }

    #[test]
    fn side_a_records_admission_wait_after_refusal() {
        let workspace = Workspace::new();
        let state = State::open(&workspace.0).unwrap();
        let attempts = std::cell::Cell::new(0);
        let spec = pending(TREE);
        let id = spec.job_id.clone();
        let _job = admit_build(
            &state,
            spec,
            &[TOOLCHAIN.into()],
            Bounds { cpus: 4, mem_gib: 8 },
            false,
            (
                || Ok(CpuSample::fixture(5.0)),
                |_: &Path, _: &CpuSample| Ok(measurement(if attempts.get() == 0 { 4 } else { 6 })),
            ),
            |delay| {
                assert_eq!(delay, Duration::from_secs(30));
                assert_eq!(attempts.replace(1), 0);
            },
        )
        .unwrap();
        let path = state.path(format!("jobs/{id}/job.json")).unwrap();
        let record: serde_json::Value = serde_json::from_slice(&fs::read(path).unwrap()).unwrap();
        let events: Vec<InfraEvent> =
            serde_json::from_value(record.get("recovery_events").cloned().unwrap_or_else(|| json!([]))).unwrap();
        assert_wait_event(&events, "admission");
    }

    #[test]
    fn verify_step_records_reservation_and_excludes_its_own_job() {
        let workspace = Workspace::new();
        let state = State::open(&workspace.0).unwrap();
        let bounds = Bounds { cpus: 4, mem_gib: 8 };
        let spec = pending(TREE).result(measurement(6).evaluate(bounds, &[], 0).1);
        let id = spec.job_id.clone();
        let mut job = state.scheduler().unwrap().create_admitted(spec).unwrap();
        let read_recent = || {
            serde_json::from_slice::<serde_json::Value>(
                &fs::read(state.path(crate::admission::RECENT_PATH).unwrap()).unwrap(),
            )
            .unwrap()
        };
        let attempts = std::cell::Cell::new(0);
        // Four of six CPUs fit. Counting the first side's four again would refuse this step.
        admit_build_side(
            &state,
            &mut job,
            bounds.cpus,
            "build-verify",
            (
                |_| Ok(CpuSample::fixture(5.0)),
                |_: &Path, _: &CpuSample| Ok(measurement(if attempts.get() == 0 { 4 } else { 6 })),
            ),
            || Duration::from_secs(600 + 30 * attempts.get()),
            |delay| {
                assert_eq!(delay, Duration::from_secs(30));
                assert_eq!(attempts.replace(1), 0);
                assert_eq!(read_recent()["entries"].as_array().unwrap().len(), 1);
                let record = fs::read(state.path(format!("jobs/{id}/job.json")).unwrap()).unwrap();
                let record: serde_json::Value = serde_json::from_slice(&record).unwrap();
                let events: Vec<InfraEvent> = serde_json::from_value(record["recovery_events"].clone()).unwrap();
                assert_wait_event(&events, "build-verify");
            },
        )
        .unwrap();
        let journal = fs::read_to_string(state.path(format!("jobs/{id}/steps.jsonl")).unwrap()).unwrap();
        let admission = journal
            .lines()
            .map(|line| serde_json::from_str::<serde_json::Value>(line).unwrap())
            .find(|line| line["op"] == "admission" && line["step"] == "build-verify")
            .expect("side B admission note");
        assert_eq!(admission["admission"]["waited_ms"], 30_000);
        let recent = read_recent();
        let entries = recent["entries"].as_array().unwrap();
        assert_eq!(entries.len(), 2);
        let step = &entries[1];
        assert_eq!(step["job_id"], id);
        assert_eq!(step["step"], "build-verify");
        assert_eq!(step["cpus"], 4);
        assert_eq!(step["mem_gib"], 8);
        assert!(step["at_utc"].as_str().is_some());
    }

    #[test]
    fn verify_admission_timeout_records_infra_event() {
        let workspace = Workspace::new();
        let state = State::open(&workspace.0).unwrap();
        let bounds = Bounds { cpus: 4, mem_gib: 8 };
        let spec = pending(TREE).result(measurement(6).evaluate(bounds, &[], 0).1);
        let mut job = state.scheduler().unwrap().create_admitted(spec).unwrap();
        let id = job.result_mut().job_id.clone();
        let prior_work = BUILD_TIMEOUT - Duration::from_secs(5);
        let clock = std::cell::Cell::new(prior_work);
        let error = admit_build_side(
            &state,
            &mut job,
            bounds.cpus,
            "build-verify",
            (
                |_| Ok(CpuSample::fixture(5.0)),
                |_: &Path, _: &CpuSample| Ok(measurement(4)),
            ),
            || clock.get(),
            |delay| {
                assert_eq!(delay, Duration::from_secs(5));
                assert_eq!(clock.replace(clock.get() + delay), prior_work);
            },
        )
        .unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::TimedOut);
        assert_eq!(build_error_status(&error), Status::Infra);
        let events = &job.result_mut().infra_events;
        assert_eq!(events.len(), 1);
        assert_eq!(events[0].kind, "timeout");
        assert_eq!(events[0].step, "build-verify");
        let record = fs::read(state.path(format!("jobs/{id}/job.json")).unwrap()).unwrap();
        let record: serde_json::Value = serde_json::from_slice(&record).unwrap();
        let events: Vec<InfraEvent> = serde_json::from_value(record["recovery_events"].clone()).unwrap();
        assert_wait_event(&events, "build-verify");
    }

    #[test]
    fn verify_admission_checks_deadline_after_sampling() {
        let workspace = Workspace::new();
        let state = State::open(&workspace.0).unwrap();
        let bounds = Bounds { cpus: 4, mem_gib: 8 };
        let spec = pending(TREE).result(measurement(6).evaluate(bounds, &[], 0).1);
        let mut job = state.scheduler().unwrap().create_admitted(spec).unwrap();
        let recent = state.path(admission::RECENT_PATH).unwrap();
        let before = fs::read(&recent).unwrap();
        let clock = std::cell::Cell::new(BUILD_TIMEOUT - Duration::from_millis(1));
        let error = admit_build_side(
            &state,
            &mut job,
            bounds.cpus,
            "build-verify",
            (
                |budget| {
                    assert_eq!(budget, Duration::from_millis(1));
                    clock.set(clock.get() + budget);
                    Ok(CpuSample::fresh_for_test())
                },
                |_, _| Ok(measurement(6)),
            ),
            || clock.get(),
            |_| panic!("expired admission should not retry"),
        )
        .unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::TimedOut);
        assert_eq!(fs::read(recent).unwrap(), before);
        assert_eq!(job.result_mut().infra_events[0].kind, "timeout");
    }

    #[test]
    fn verify_admission_times_out_waiting_for_scheduler() {
        let workspace = Workspace::new();
        let state = State::open(&workspace.0).unwrap();
        let bounds = Bounds { cpus: 4, mem_gib: 8 };
        let spec = pending(TREE).result(measurement(6).evaluate(bounds, &[], 0).1);
        let mut job = state.scheduler().unwrap().create_admitted(spec).unwrap();
        let recent = state.path(admission::RECENT_PATH).unwrap();
        let before = fs::read(&recent).unwrap();
        let sampled = std::cell::Cell::new(false);
        let reads = std::cell::Cell::new(0);

        std::thread::scope(|scope| {
            let (ready, held) = std::sync::mpsc::channel();
            let (release, done) = std::sync::mpsc::channel();
            let state = &state;
            scope.spawn(move || {
                let _lock = state.lock("scheduler", Duration::ZERO).unwrap();
                ready.send(()).unwrap();
                let _ = done.recv_timeout(Duration::from_secs(2));
            });
            held.recv().unwrap();
            let error = admit_build_side(
                state,
                &mut job,
                bounds.cpus,
                "build-verify",
                (
                    |_| {
                        sampled.set(true);
                        Ok(CpuSample::fresh_for_test())
                    },
                    |_, _| panic!("measurement followed the expired lock wait"),
                ),
                || {
                    if sampled.get() {
                        reads.set(reads.get() + 1);
                    }
                    if reads.get() >= 3 {
                        BUILD_TIMEOUT
                    } else {
                        BUILD_TIMEOUT - Duration::from_millis(100)
                    }
                },
                |_| panic!("expired admission should not retry"),
            )
            .unwrap_err();
            release.send(()).unwrap();
            assert_eq!(error.kind(), io::ErrorKind::TimedOut);
        });
        assert_eq!(fs::read(recent).unwrap(), before);
        let events = &job.result_mut().infra_events;
        assert_eq!(events.len(), 1);
        assert_eq!(events[0].kind, "timeout");
        assert_eq!(events[0].step, "build-verify");
    }

    #[test]
    fn verify_admission_honors_cancel_during_shared_check() {
        let workspace = Workspace::new();
        let state = State::open(&workspace.0).unwrap();
        let bounds = Bounds { cpus: 4, mem_gib: 8 };
        let spec = pending(TREE).result(measurement(6).evaluate(bounds, &[], 0).1);
        let cancel = state.path(format!("jobs/{}/cancel", spec.job_id)).unwrap();
        let mut job = state.scheduler().unwrap().create_admitted(spec).unwrap();
        let recent = state.path(admission::RECENT_PATH).unwrap();
        let before = fs::read(&recent).unwrap();
        let error = admit_build_side(
            &state,
            &mut job,
            bounds.cpus,
            "build-verify",
            (
                |_| {
                    fs::write(&cancel, [])?;
                    Ok(CpuSample::fresh_for_test())
                },
                |_, _| panic!("measurement must not follow cancellation"),
            ),
            || Duration::ZERO,
            |_| panic!("cancelled admission should not retry"),
        )
        .unwrap_err();
        assert_eq!(error.to_string(), "build cancelled");
        let events = &job.result_mut().infra_events;
        assert_eq!(events.len(), 1);
        assert_eq!(events[0].kind, "cancelled");
        assert_eq!(events[0].step, "build-verify");
        assert_eq!(fs::read(recent).unwrap(), before);
    }

    #[test]
    fn admission_wait_event_summarizes_refusals() {
        for step in ["build", "build-verify"] {
            let mut wait = None;
            AdmissionWait::record(&mut wait, "cpu");
            let first_utc = json!(wait.as_ref().unwrap())["first_utc"].clone();
            AdmissionWait::record(&mut wait, "memory");
            let last_utc = json!(wait.as_ref().unwrap())["last_utc"].clone();
            let event = wait.unwrap().event(step).unwrap();
            assert_eq!(event.kind, "admission-wait");
            assert_eq!(event.step, step);
            assert_eq!(
                event.detail,
                json!({
                    "first_utc": first_utc, "last_utc": last_utc, "count": 2, "last_reason": "memory",
                })
            );
        }
    }

    #[test]
    fn verify_manifest_read_error_preserves_relative_summary() {
        let workspace = Workspace::new();
        let tree = workspace.0.join("verify/src");
        let windrivers = tree.join("windrivers2");
        fs::create_dir_all(&windrivers).unwrap();
        let path = windrivers.join("profiles.toml");
        fs::write(&path, PROFILE).unwrap();
        // Inject the read error at the profile-to-manifest boundary. A chmod-based
        // fixture would allow the read when the suite runs as root.
        let error = crate::manifests::profile_error(
            &windrivers,
            crate::profile::Error::Read {
                path,
                source: io::Error::other("injected read error"),
            },
        );
        let result = side_b_result(Err::<(), _>(build_input_failure(error, &tree)), "default").unwrap_err();
        assert_eq!(build_error_status(&result).exit_code(), 4);
        assert_eq!(result.to_string(), "windrivers2/profiles.toml: injected read error");
    }

    #[test]
    fn resolver_defers_invalid_mk_to_candidate_validation() {
        for kind in ["blob", "symlink", "missing"] {
            assert_invalid_mk_fails_candidate(kind);
        }
    }

    fn assert_invalid_mk_fails_candidate(kind: &str) {
        let workspace = Workspace::new();
        let state = State::open(&workspace.0).unwrap();
        let src = workspace.0.join("src");
        let driver = src.join("windrivers2");
        fs::create_dir(&driver).unwrap();
        fs::write(
            driver.join("profiles.toml"),
            format!("{PROFILE}\n[profile.symbols]\ndescription = 'Symbols'\nrisk = 'user-mode'\nswitches = {{ OSVGPU_KMD_SYMBOLS = 1 }}\n"),
        )
        .unwrap();
        fs::write(driver.join("Makefile"), "all:\n").unwrap();
        fs::create_dir(driver.join("fragments")).unwrap();
        fs::write(driver.join("fragments/switches.mk"), "OSVGPU_KMD_SYMBOLS ?= 0\n").unwrap();
        match kind {
            "blob" => fs::write(driver.join("mk"), "").unwrap(),
            "symlink" => std::os::unix::fs::symlink("fragments", driver.join("mk")).unwrap(),
            "missing" => {}
            _ => unreachable!(),
        }
        work::git(&src, ["init", "-b", "main"]).unwrap();
        work::git(&src, ["add", "windrivers2"]).unwrap();
        work::git(
            &src,
            [
                "-c",
                "user.name=Fixture",
                "-c",
                "user.email=fixture@example.invalid",
                "commit",
                "-m",
                kind,
            ],
        )
        .unwrap();
        fs::create_dir(state.path("mirror").unwrap()).unwrap();
        work::git(&src, ["clone", "--bare", ".", "../tmp/mirror/vgpu-drivers.git"]).unwrap();
        let resolved = resolve_tree(&state, "main").unwrap_or_else(|error| panic!("{kind}: {}", error.reason));
        let profiles = resolved
            .profiles(&state, false)
            .unwrap_or_else(|error| panic!("{kind}: {}", error.reason));
        let profile = profiles.get("default").unwrap();
        let Tree { repo, tree, .. } = resolved;
        let spec = pending(&tree);
        let config = Config {
            rounds: &src,
            digest: TOOLCHAIN,
            jobs: 4,
            tool: spec.tool.clone(),
        };
        let (key, key_text) = key(&tree, profile, TOOLCHAIN);
        let mut job = state
            .scheduler()
            .unwrap()
            .create_admitted(spec.result(measurement(22).evaluate(Bounds { cpus: 4, mem_gib: 8 }, &[], 0).1))
            .unwrap();
        job.check_tree().unwrap();
        let error = run_job(
            &state,
            &config,
            &mut job,
            RunInputs {
                repo: &repo,
                profile,
                key: &key,
                key_text: &key_text,
                verify: false,
            },
        )
        .unwrap_err();
        assert_eq!(build_error_status(&error).exit_code(), 1);
        assert!(error.to_string().starts_with("windrivers2/mk: "), "{error}");
    }

    #[test]
    fn recipe_one_golden() {
        let profiles = Profiles::parse(PROFILE, &BTreeSet::new()).unwrap();
        let profile = profiles.get("default").unwrap();
        let (key_a, text) = key(TREE, profile, TOOLCHAIN);
        assert_eq!(key_a, crate::sha256(text.as_bytes()).unwrap());
        assert_ne!(key_a, key(&"c".repeat(40), profile, TOOLCHAIN).0);
        let renamed_profiles = Profiles::parse(
            &format!(
                "{PROFILE}{}",
                PROFILE
                    .lines()
                    .skip(1)
                    .collect::<Vec<_>>()
                    .join("\n")
                    .replace("profile.default", "profile.other")
            ),
            &BTreeSet::new(),
        )
        .unwrap();
        assert_ne!(key_a, key(TREE, renamed_profiles.get("other").unwrap(), TOOLCHAIN).0);
        let changed = Profiles::parse(&PROFILE.replace("user-mode", "kernel-submit"), &BTreeSet::new()).unwrap();
        assert_ne!(key_a, key(TREE, changed.get("default").unwrap(), TOOLCHAIN).0);
        assert_ne!(key_a, key(TREE, profile, &"c".repeat(64)).0);
        let scratch = Path::new("/scratch");
        let toolchain = Path::new("/toolchain");
        let build = crate::toolchain::Build {
            toolchains: Path::new("/"),
            digest: TOOLCHAIN,
            scratch,
            cache: Path::new("/cache"),
            rounds: Path::new("/rounds"),
            driver_ver: "12/03/2026,2026.12.3.20000",
            source_date_epoch: 1796256000,
            jobs: 4,
        };
        let package = build.make_argv(scratch, toolchain, &make_arguments(&profile.make_args(), &[]), true);
        let programs = build.make_argv(
            scratch,
            toolchain,
            &make_arguments(&profile.make_args(), &["a.exe".into(), "sub/b.exe".into()]),
            true,
        );
        let mut command = Command::new("make");
        build
            .make_environment(
                &mut command,
                scratch,
                scratch,
                toolchain,
                Path::new("/cache/digest"),
                true,
            )
            .unwrap();
        let lines = |args: &[OsString]| {
            args.iter()
                .map(|arg| arg.to_str().unwrap())
                .collect::<Vec<_>>()
                .join("\n")
        };
        let environment = command
            .get_envs()
            .map(|(name, value)| format!("{}={}", name.to_str().unwrap(), value.unwrap().to_str().unwrap()))
            .collect::<Vec<_>>()
            .join("\n");
        let iso = repro::iso_arguments("OSVGPU_20261203_20000", 1796256000, scratch);
        let expected = include_str!("build/recipe-1.txt");
        assert_eq!(
            format!(
                "{text}\npackage:\n{}\n\nprograms:\n{}\n\nenvironment:\n{environment}\n\niso:\n{}\n",
                lines(&package),
                lines(&programs[package.len() - 1..]),
                lines(&iso)
            ),
            expected,
        );
        assert_eq!(programs[..package.len() - 1], package[..package.len() - 1]);
    }

    #[test]
    fn concurrent_requests_publish_once() {
        let workspace = Workspace::new();
        let state = State::open(&workspace.0).unwrap();
        let callers = 8;
        let barrier = Barrier::new(callers);
        let builds = AtomicUsize::new(0);
        let reuses = AtomicUsize::new(0);
        std::thread::scope(|scope| {
            for id in 0..callers {
                let (state, barrier, builds, reuses) = (&state, &barrier, &builds, &reuses);
                scope.spawn(move || {
                    barrier.wait();
                    let (path, reused) = reuse_or_build(state, TOOLCHAIN, &id.to_string(), ("tree", None), || {
                        builds.fetch_add(1, Ordering::SeqCst);
                        let staging = state.path(format!("private-{id}"))?;
                        fs::create_dir(&staging)?;
                        fs::write(staging.join("build.log"), "fake build")?;
                        std::thread::sleep(Duration::from_millis(100));
                        assert!(published(state, TOOLCHAIN)?.is_none());
                        fs::write(staging.join("manifest.json"), "{}")?;
                        Ok(staging)
                    })
                    .unwrap();
                    reuses.fetch_add(usize::from(reused), Ordering::SeqCst);
                    assert_eq!(fs::read(path.join("build.log")).unwrap(), b"fake build");
                    for path in [&path, &path.join("manifest.json"), &path.join("build.log")] {
                        assert_eq!(fs::metadata(path).unwrap().permissions().mode() & 0o222, 0);
                    }
                });
            }
        });
        assert_eq!(builds.load(Ordering::SeqCst), 1);
        assert_eq!(reuses.load(Ordering::SeqCst), callers - 1);
        let start = Instant::now();
        assert!(
            reuse_or_build(&state, TOOLCHAIN, "later", ("tree", None), || panic!(
                "cache hit compiled"
            ))
            .unwrap()
            .1
        );
        assert!(start.elapsed() < Duration::from_secs(1));
    }

    #[test]
    fn recovery_respects_artifact_lock_even_before_mkdir() {
        let workspace = Workspace::new();
        let state = State::open(&workspace.0).unwrap();
        let partial = state.path(format!("artifacts/{TOOLCHAIN}.partial.job")).unwrap();
        let lock = state.lock(&artifact_lock(TOOLCHAIN).unwrap(), Duration::ZERO).unwrap();
        let mut event = Event::path("artifact-partial", &format!("{TOOLCHAIN}.job"), &partial);
        state.ledger().unwrap().record(&mut event, Op::Intent).unwrap();
        drop(state.scheduler().unwrap());
        assert_eq!(state.ledger().unwrap().current(&event).unwrap().op, Op::Intent);
        fs::create_dir_all(&partial).unwrap();
        seal(&partial).unwrap();
        drop(state.scheduler().unwrap());
        assert!(partial.is_dir());
        drop(lock);
        drop(state.scheduler().unwrap());
        assert!(!partial.exists());
        assert_eq!(state.ledger().unwrap().current(&event).unwrap().op, Op::Failed);
    }
}
