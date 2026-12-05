mod deploy;

use crate::gate::{self, RUST};
use crate::local::{error, json_output};
use rounds_core::exchange::{Exchange, process};
use rounds_core::job::{LocalStep, Measurement, StepOutcome};
use rounds_core::result::{Bounds, Caller, Document, Evidence, Inputs, Role, Status, Timings, Tool};
use rounds_core::state::{Event, Op, State, invalid, utc_now};
use rounds_core::toolchain::Verified;
use rounds_core::work::{Error, git};
use rounds_core::{sha256, sha256_file};
use serde::{Deserialize, Serialize};
use serde_json::json;
use std::collections::BTreeMap;
use std::ffi::{OsStr, OsString};
use std::fs::{self, File, Permissions};
use std::io::{self, Read};
use std::os::unix::fs::{PermissionsExt, symlink};
use std::path::{Path, PathBuf};
use std::process::Command;
use std::time::Duration;

pub(super) const VERIFY_WORKER: &str = "__rounds-self-verify";
pub(super) const BUILD_WORKER: &str = "__rounds-self-build";
const BUILD_TIMEOUT: Duration = Duration::from_secs(1800);
const MUSL: &str = "x86_64-unknown-linux-musl";
const WINDOWS: &str = "x86_64-pc-windows-gnu";
const BINARIES: [(&str, &str); 3] = [(MUSL, "rounds"), (MUSL, "nvos"), (WINDOWS, "rounds-runner.exe")];

pub(super) enum Action<'a> {
    Install(&'a str),
    DeployHost,
}

pub(super) fn parse(args: &[OsString]) -> Result<Action<'_>, Error> {
    match args {
        [cmd, commit] if cmd == "install" => commit
            .to_str()
            .filter(|value| !value.is_empty() && !value.starts_with('-'))
            .map(Action::Install)
            .ok_or_else(|| error(64, "invalid install commit")),
        [cmd] if cmd == "deploy-host" => Ok(Action::DeployHost),
        _ => Err(error(64, "invalid self arguments")),
    }
}

pub(super) fn execute(
    state: &State,
    caller: &Caller,
    action: Action<'_>,
    json_mode: bool,
    job_id: &mut Option<String>,
) -> Result<(String, u8), Error> {
    if caller.role != Role::Coordinator {
        return Err(error(2, "self requires the coordinator role"));
    }
    match action {
        Action::Install(request) => {
            let document = install(state, caller, request, job_id)?;
            let output = if json_mode {
                json_output(&document)?
            } else {
                format!("{} {}\n", document.job_id, document.summary)
            };
            Ok((output, document.exit_code))
        }
        Action::DeployHost => {
            let deployment = deploy::run(state)?;
            let output = if json_mode {
                json_output(&deployment)?
            } else {
                format!("deployed {}\n", deployment.tool_id)
            };
            Ok((output, 0))
        }
    }
}

fn infra(err: impl std::fmt::Display) -> Error {
    error(4, err.to_string())
}

#[derive(Deserialize)]
struct Settings {
    toolchain: Toolchains,
    budget: Budget,
}

#[derive(Deserialize)]
struct Toolchains {
    driver: String,
}

#[derive(Deserialize)]
struct Budget {
    build_jobs: u32,
}

fn oid(value: &str, len: usize) -> bool {
    value.len() == len && value.bytes().all(|byte| matches!(byte, b'0'..=b'9' | b'a'..=b'f'))
}

fn resolve(mirror: &Path, revision: &str) -> Result<String, Error> {
    let output = git(mirror, ["rev-parse", "--verify", "--end-of-options", revision])?;
    let value = String::from_utf8_lossy(&output).trim().to_owned();
    if !oid(&value, 40) {
        return Err(error(2, format!("invalid revision {revision}")));
    }
    Ok(value)
}

fn install(state: &State, caller: &Caller, request: &str, audit_job: &mut Option<String>) -> Result<Document, Error> {
    let exe = std::env::current_exe()?.canonicalize()?;
    let mirror = state.path("mirror/vgpu-drivers.git")?;
    let commit = resolve(&mirror, &format!("{request}^{{commit}}"))?;
    let tree = resolve(&mirror, &format!("{commit}^{{tree}}"))?;
    let tool_id = resolve(&mirror, &format!("{commit}:tools"))?;
    let config = if option_env!("ROUNDS_TOOL_ID").is_some() {
        exe.with_file_name("config").join("rounds.toml")
    } else {
        state
            .tmp()
            .with_file_name("src")
            .join("tools/rounds/config/rounds.toml")
    };
    let settings: Settings = toml::from_str(&fs::read_to_string(config)?).map_err(|err| error(2, err.to_string()))?;
    let jobs = settings.budget.build_jobs;
    let driver = settings.toolchain.driver;
    if !(1..=4).contains(&jobs) || !oid(&driver, 64) {
        return Err(error(2, "invalid self build budget or driver digest"));
    }
    let toolchains = state.path("toolchain")?;
    let report = process::run(
        {
            let mut command = Command::new(&exe);
            command.args([OsStr::new(VERIFY_WORKER), toolchains.as_os_str(), OsStr::new(&driver)]);
            command
        },
        vec!["toolchain-verify".into()],
        &[],
        Duration::from_secs(600),
    )
    .map_err(infra)?;
    let rust_digest = verified_digest(report)?;

    let now = utc_now();
    let mut random = [0; 4];
    File::open("/dev/urandom")?.read_exact(&mut random)?;
    let job_id = format!(
        "self-{}-{:08x}",
        now.replace(['-', ':'], ""),
        u32::from_be_bytes(random)
    );
    let bounds = Bounds { cpus: jobs, mem_gib: 4 };
    let tool = Tool {
        tool_id: option_env!("ROUNDS_TOOL_ID").unwrap_or("dev").into(),
        commit: option_env!("ROUNDS_TOOL_COMMIT").unwrap_or(&commit).into(),
        rust_toolchain: option_env!("ROUNDS_RUST_TOOLCHAIN_DIGEST")
            .unwrap_or(&rust_digest)
            .into(),
        binary_sha256: sha256_file(&exe)?,
    };
    let mut job = gate::admit_gate(
        state,
        |admission| Document {
            schema: "rounds.result/1".into(),
            kind: "self".into(),
            job_id: job_id.clone(),
            status: Status::Infra,
            exit_code: 4,
            summary: String::new(),
            created_utc: now.clone(),
            started_utc: now.clone(),
            finished_utc: String::new(),
            tool: tool.clone(),
            caller: caller.clone(),
            request: json!({"commit": request}),
            inputs: Inputs {
                tree: tree.clone(),
                commit: Some(commit.clone()),
                base_tree: None,
                profile: None,
                toolchain: driver.clone(),
            },
            admission,
            timings: Timings {
                total_ms: 0,
                steps: vec![],
            },
            infra_events: vec![],
            evidence: vec![],
            binding: None,
            block: BTreeMap::from([(
                "self".into(),
                json!({
                    "commit": commit, "tool_id": tool_id, "binaries": [], "config": [], "switched_current": false
                }),
            )]),
        },
        || Measurement::sample_cpu(state),
        |scheduler, sample, waited_ms| scheduler.measure_admission(bounds, &sample, waited_ms),
        |delay| rounds_core::queue::wait_until_retry(delay, &|| false),
        &|| false,
    )?;

    *audit_job = Some(job_id.clone());
    let outcome = (|| -> Result<(Status, &str), Error> {
        let scratch = job.scratch().to_owned();
        let configs = archive(&mirror, &commit, &scratch)?;
        let rust = toolchains.join(RUST).join("rustup");
        let rust_bin = rust.join("toolchains/1.100.0-x86_64-unknown-linux-gnu/bin");
        let path = std::env::join_paths([&rust_bin, &toolchains.join(&driver).join("bin")]).map_err(infra)?;
        let step = LocalStep {
            wine: false,
            name: "tool-build".into(),
            program: exe.clone(),
            args: vec![BUILD_WORKER.into(), jobs.to_string().into()],
            env: vec![
                ("PATH".into(), path),
                ("RUSTUP_HOME".into(), rust.into()),
                ("RUSTUP_TOOLCHAIN".into(), "1.100.0".into()),
                ("ROUNDS_TOOL_ID".into(), tool_id.clone().into()),
                ("ROUNDS_TOOL_COMMIT".into(), commit.clone().into()),
                ("ROUNDS_RUST_TOOLCHAIN_DIGEST".into(), rust_digest.clone().into()),
                ("SOURCE_DATE_EPOCH".into(), "0".into()),
            ],
            timeout: BUILD_TIMEOUT,
            failure: Status::Fail,
        };
        let build = job.run_step(&step, &exe);
        let log = scratch.join("tool-build.log");
        if log.is_file() {
            let path = "evidence/self/tool-build.log";
            let bytes = fs::read(log)?;
            state.write(format!("runs/{job_id}/{path}"), &bytes)?;
            job.result_mut().evidence.push(Evidence {
                path: path.into(),
                sha256: sha256(bytes.as_slice())?,
                bytes: bytes.len() as u64,
                kind: "log".into(),
            });
        }
        let manifest = match prepare_install(build?, &scratch, &commit, &tool_id, &rust_digest, &configs)? {
            Prepared::Stopped(status) => return Ok((status, "tool build did not complete successfully")),
            Prepared::Ready(manifest) => manifest,
        };
        if job.check_cancel("install")? {
            return Ok((Status::Infra, "tool install cancelled"));
        }
        publish(state, &scratch, &job_id, &manifest)?;
        job.result_mut().block.insert("self".into(), json!({
            "commit": commit, "tool_id": tool_id, "binaries": manifest.binaries,
            "config": manifest.config.iter().map(|file| json!({"name": file.name, "sha256": file.sha256})).collect::<Vec<_>>(),
            "switched_current": true
        }));
        Ok((Status::Pass, "tool installed"))
    })();
    match outcome {
        Ok((status, summary)) => job.finish(status, summary).map_err(infra),
        Err(err) => {
            let result = job.finish(Status::Infra, &err.reason).map_err(infra)?;
            if err.code == 2 { Err(err) } else { Ok(result) }
        }
    }
}

fn build_status(outcome: StepOutcome) -> Status {
    match outcome {
        StepOutcome::Exited(status) if status.success() => Status::Pass,
        StepOutcome::Exited(status) if status.code() == Some(1) => Status::Fail,
        _ => Status::Infra,
    }
}

fn verified_digest(report: Exchange) -> Result<String, Error> {
    let digest = report.stdout.as_deref().unwrap_or_default().trim();
    match report.exit {
        Some(0) if oid(digest, 64) => Ok(digest.into()),
        Some(2) => Err(error(2, report.stderr.unwrap_or_default().trim())),
        _ => Err(infra("could not verify self install toolchains")),
    }
}

pub(super) fn verify_worker(toolchains: &Path, driver: &OsStr) -> u8 {
    let result = (|| {
        let driver = driver
            .to_str()
            .filter(|value| oid(value, 64))
            .ok_or("invalid driver digest")?;
        let verify = |name| Verified::open(toolchains, name).map_err(|err| format!("toolchain {name}: {err}"));
        let rust = verify(RUST)?;
        let driver = verify(driver)?;
        for program in ["cc", "ld", "x86_64-w64-mingw32-gcc"] {
            driver.program(program).map_err(|err| err.to_string())?;
        }
        println!("{}", rust.digest());
        Ok::<_, String>(())
    })();
    result.map_or_else(
        |err| {
            eprintln!("{err}");
            2
        },
        |()| 0,
    )
}

pub(super) fn build_worker(jobs: &OsStr) -> u8 {
    let result = (|| -> io::Result<bool> {
        let scratch = std::env::current_dir()?;
        let tools = scratch.join("src/tools");
        let cargo_home = scratch.join("cargo-home");
        let log = File::create(scratch.join("tool-build.log"))?;
        for (target, packages) in [(MUSL, &["rounds-cli", "nvos"][..]), (WINDOWS, &["rounds-runner"][..])] {
            let mut cargo = Command::new("cargo");
            cargo
                .current_dir(&tools)
                .env(
                    "CARGO_ENCODED_RUSTFLAGS",
                    gate::rust_flags(&tools, &cargo_home, target).join("\x1f"),
                )
                .args(["build", "--release", "--offline", "--locked", "--target", target, "-j"])
                .arg(jobs);
            for package in packages {
                cargo.args(["-p", package]);
            }
            let result = cargo.stdout(log.try_clone()?).stderr(log.try_clone()?).status()?;
            if !result.success() {
                return Ok(false);
            }
        }
        Ok(true)
    })();
    result.map_or_else(
        |err| {
            eprintln!("tool build: {err}");
            4
        },
        |passed| u8::from(!passed),
    )
}

struct ConfigFile {
    archived: PathBuf,
    installed: PathBuf,
    digest: String,
}

fn archive(mirror: &Path, commit: &str, scratch: &Path) -> Result<Vec<ConfigFile>, Error> {
    let tar = scratch.join("tools.tar");
    let source = scratch.join("src");
    eprintln!("source archive: {}\nsource output: {}", tar.display(), source.display());
    fs::create_dir_all(&source).map_err(infra)?;
    git(
        mirror,
        [
            OsStr::new("archive"),
            "--output".as_ref(),
            tar.as_os_str(),
            commit.as_ref(),
            "tools".as_ref(),
        ],
    )?;
    let mut unpack = Command::new("/usr/bin/tar");
    unpack.env_clear().current_dir(&source).arg("-xf").arg(&tar);
    let response = process::run(unpack, vec!["tar".into()], &[], Duration::from_secs(300)).map_err(infra)?;
    if response.exit != Some(0) {
        return Err(infra(response.stderr.unwrap_or_default()));
    }
    fs::remove_file(tar)?;
    let configs = [
        ("config/rounds.toml", "rounds.toml"),
        ("gate.toml", "gate.toml"),
        ("risk.toml", "risk.toml"),
    ];
    let mut paths: Vec<_> = configs
        .into_iter()
        .map(|(from, to)| (from.to_owned(), to.to_owned()))
        .collect();
    let bases = git(
        mirror,
        ["ls-tree", "-z", "--name-only", &format!("{commit}:tools/rounds/bases")],
    )?;
    for name in bases.split(|byte| *byte == 0).filter(|name| !name.is_empty()) {
        let name = std::str::from_utf8(name).map_err(infra)?;
        if name.ends_with(".toml") {
            let relative = format!("bases/{name}");
            paths.push((relative.clone(), relative));
        }
    }
    paths
        .into_iter()
        .map(|(from, to)| {
            let path = format!("tools/rounds/{from}");
            let bytes = git(mirror, ["cat-file", "blob", &format!("{commit}:{path}")])?;
            Ok(ConfigFile {
                archived: source.join(path),
                installed: to.into(),
                digest: sha256(bytes.as_slice())?,
            })
        })
        .collect()
}

#[derive(Debug, Deserialize, Eq, PartialEq, Serialize)]
struct Manifest {
    schema: String,
    tool_id: String,
    commit: String,
    rust_toolchain: String,
    binaries: Vec<FileRecord>,
    config: Vec<FileRecord>,
}

#[derive(Debug, Deserialize, Eq, PartialEq, Serialize)]
struct FileRecord {
    name: String,
    sha256: String,
    bytes: u64,
}

fn record(directory: &Path, name: &Path) -> io::Result<FileRecord> {
    let path = directory.join(name);
    let metadata = fs::symlink_metadata(&path)?;
    if !metadata.is_file() {
        return Err(invalid(format!("not a regular file: {}", path.display())));
    }
    Ok(FileRecord {
        name: name.to_str().ok_or_else(|| invalid("invalid manifest path"))?.into(),
        sha256: sha256_file(path)?,
        bytes: metadata.len(),
    })
}

fn check_config(target: &Path, name: &Path, digest: &str) -> Result<FileRecord, Error> {
    let record = record(target, name);
    match record {
        Ok(record) if record.sha256 == digest => Ok(record),
        _ => Err(error(
            2,
            format!("configuration verification refused: {}", name.display()),
        )),
    }
}

#[derive(Debug)]
enum Prepared {
    Stopped(Status),
    Ready(Manifest),
}

fn prepare_install(
    build: StepOutcome,
    scratch: &Path,
    commit: &str,
    tool_id: &str,
    rust: &str,
    configs: &[ConfigFile],
) -> Result<Prepared, Error> {
    let status = build_status(build);
    if status != Status::Pass {
        return Ok(Prepared::Stopped(status));
    }
    let target = scratch.join("install");
    let config = target.join("config");
    fs::create_dir_all(config.join("bases"))?;
    let mut manifest = Manifest {
        schema: "rounds.tool/1".into(),
        tool_id: tool_id.into(),
        commit: commit.into(),
        rust_toolchain: rust.into(),
        binaries: vec![],
        config: vec![],
    };
    for (platform, name) in BINARIES {
        let output = scratch.join("target").join(platform).join("release");
        let source = record(&output, Path::new(name)).map_err(infra)?;
        if source.bytes == 0 {
            return Err(infra(format!("empty build output: {name}")));
        }
        let installed = target.join(name);
        fs::copy(output.join(name), &installed)?;
        fs::set_permissions(installed, Permissions::from_mode(0o555))?;
        let copied = record(&target, Path::new(name))?;
        if source != copied {
            return Err(infra(format!("binary copy mismatch: {name}")));
        }
        manifest.binaries.push(copied);
    }
    for file in configs {
        let installed = config.join(&file.installed);
        if !fs::symlink_metadata(&file.archived).is_ok_and(|metadata| metadata.is_file()) {
            return Err(error(
                2,
                format!("configuration verification refused: {}", file.installed.display()),
            ));
        }
        fs::copy(&file.archived, &installed)?;
        fs::set_permissions(&installed, Permissions::from_mode(0o444))?;
        manifest
            .config
            .push(check_config(&config, &file.installed, &file.digest)?);
    }
    let identity = target.join("MANIFEST.json");
    fs::write(&identity, serde_json::to_vec_pretty(&manifest).map_err(infra)?)?;
    fs::set_permissions(identity, Permissions::from_mode(0o444))?;
    Ok(Prepared::Ready(manifest))
}

fn publish(state: &State, scratch: &Path, job_id: &str, manifest: &Manifest) -> Result<(), Error> {
    // Recovery also holds scheduler while inspecting incomplete tool intents.
    let scheduler = state.lock("scheduler", Duration::from_secs(30))?;
    let tool = state.path("tool")?;
    let destination = state.path(tool.join(&manifest.tool_id))?;
    fs::create_dir_all(&tool)?;
    let mut event = Event::path("tool", &manifest.tool_id, &destination);
    let mut ledger = state.ledger()?;
    if destination.try_exists()? {
        let installed: Manifest =
            serde_json::from_slice(&fs::read(destination.join("MANIFEST.json"))?).map_err(infra)?;
        for file in &manifest.config {
            check_config(&destination.join("config"), Path::new(&file.name), &file.sha256)?;
        }
        if &installed != manifest
            || manifest.binaries.iter().any(|file| {
                !record(&destination, Path::new(&file.name))
                    .as_ref()
                    .is_ok_and(|actual| actual == file)
            })
        {
            return Err(infra(
                "installed tool ID already exists with different identity or bytes",
            ));
        }
    }
    if !destination.try_exists()?
        || !ledger
            .events()
            .iter()
            .rev()
            .find(|entry| entry.kind == event.kind && entry.id == event.id)
            .is_some_and(|entry| entry.op == Op::Created)
    {
        ledger.record(&mut event, Op::Intent)?;
        state.publish(&scratch.join("install"), &destination, &scheduler)?;
        event.bytes = Some(
            manifest
                .binaries
                .iter()
                .chain(&manifest.config)
                .map(|file| file.bytes)
                .sum(),
        );
        ledger.record(&mut event, Op::Created)?;
    }
    for directory in [
        destination.join("config/bases"),
        destination.join("config"),
        destination,
    ] {
        fs::set_permissions(&directory, Permissions::from_mode(0o555))?;
        File::open(directory)?.sync_all()?;
    }
    let link = scratch.join(format!("current-{job_id}"));
    symlink(&manifest.tool_id, &link)?;
    fs::rename(link, tool.join("current"))?;
    File::open(tool)?.sync_all()?;
    drop(scheduler);
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::unix::process::ExitStatusExt;
    use std::process::ExitStatus;
    use std::sync::atomic::{AtomicU32, Ordering};

    pub(super) struct Fixture {
        pub(super) state: State,
        pub(super) root: PathBuf,
    }

    impl Fixture {
        pub(super) fn new() -> Self {
            static NEXT: AtomicU32 = AtomicU32::new(0);
            let root = std::env::temp_dir().join(format!(
                "rounds-self-{}-{}",
                std::process::id(),
                NEXT.fetch_add(1, Ordering::Relaxed)
            ));
            fs::create_dir(&root).unwrap();
            fs::create_dir_all(root.join("src/.git")).unwrap();
            fs::create_dir_all(root.join("tmp/tool")).unwrap();
            symlink("previous", root.join("tmp/tool/current")).unwrap();
            Self {
                state: State::open(&root).unwrap(),
                root,
            }
        }

        fn current(&self) -> PathBuf {
            fs::read_link(self.root.join("tmp/tool/current")).unwrap()
        }
    }

    impl Drop for Fixture {
        fn drop(&mut self) {
            for directory in [
                "tmp/tool/1111111111111111111111111111111111111111",
                "tmp/scratch/install",
            ] {
                let target = self.root.join(directory);
                for path in [target.clone(), target.join("config"), target.join("config/bases")] {
                    if path.is_dir() {
                        fs::set_permissions(path, Permissions::from_mode(0o755)).unwrap();
                    }
                }
            }
            fs::remove_dir_all(&self.root).unwrap();
        }
    }

    const ID: &str = "1111111111111111111111111111111111111111";

    fn fake_build(scratch: &Path) -> Vec<ConfigFile> {
        for (target, name) in BINARIES {
            let directory = scratch.join("target").join(target).join("release");
            fs::create_dir_all(&directory).unwrap();
            fs::write(directory.join(name), name).unwrap();
        }
        let archived = scratch.join("rounds.toml");
        fs::write(&archived, b"config").unwrap();
        vec![ConfigFile {
            archived,
            installed: "rounds.toml".into(),
            digest: sha256(&b"config"[..]).unwrap(),
        }]
    }

    fn success() -> StepOutcome {
        StepOutcome::Exited(ExitStatus::from_raw(0))
    }

    #[test]
    fn archive_creates_scratch_and_reads_requested_commit_configuration() {
        let fixture = Fixture::new();
        let repo = fixture.root.join("src");
        git(&repo, ["init", "-b", "main"]).unwrap();
        let files = [
            ("config/rounds.toml", "rounds.toml"),
            ("gate.toml", "gate.toml"),
            ("risk.toml", "risk.toml"),
            ("bases/example.toml", "bases/example.toml"),
        ];
        for (from, _) in files {
            let path = repo.join("tools/rounds").join(from);
            fs::create_dir_all(path.parent().unwrap()).unwrap();
            fs::write(path, from).unwrap();
        }
        git(&repo, ["add", "tools"]).unwrap();
        git(
            &repo,
            [
                "-c",
                "user.name=Test",
                "-c",
                "user.email=test@example.invalid",
                "commit",
                "-m",
                "fixture",
            ],
        )
        .unwrap();
        let commit = resolve(&repo, "HEAD^{commit}").unwrap();
        fs::write(repo.join("tools/rounds/config/rounds.toml"), b"dirty").unwrap();
        let scratch = fixture.root.join("tmp/scratch");
        let configs = archive(&repo, &commit, &scratch).unwrap();
        assert_eq!(configs.len(), files.len());
        for (config, (from, to)) in configs.iter().zip(files) {
            assert_eq!(config.installed, Path::new(to));
            assert_eq!(fs::read(&config.archived).unwrap(), from.as_bytes());
            assert_eq!(config.digest, sha256(from.as_bytes()).unwrap());
        }
    }

    #[test]
    fn install_switches_after_complete_verified_copy() {
        let fixture = Fixture::new();
        let scratch = fixture.root.join("tmp/scratch");
        let configs = fake_build(&scratch);
        let Prepared::Ready(manifest) = prepare_install(success(), &scratch, ID, ID, "rust", &configs).unwrap() else {
            panic!("build should be ready");
        };
        assert_eq!(fixture.current(), Path::new("previous"));
        publish(&fixture.state, &scratch, "test", &manifest).unwrap();
        assert_eq!(fixture.current(), Path::new(ID));
        let installed = fixture.root.join("tmp/tool").join(ID);
        for binary in manifest.binaries {
            assert_eq!(record(&installed, Path::new(&binary.name)).unwrap(), binary);
        }
        assert_eq!(fs::read(installed.join("config/rounds.toml")).unwrap(), b"config");
        assert!(installed.join("MANIFEST.json").is_file());
    }

    #[test]
    fn failed_build_cannot_publish_even_with_complete_outputs() {
        let fixture = Fixture::new();
        let scratch = fixture.root.join("tmp/scratch");
        let configs = fake_build(&scratch);
        let failed = StepOutcome::Exited(ExitStatus::from_raw(1 << 8));
        assert!(matches!(
            prepare_install(failed, &scratch, ID, ID, "rust", &configs).unwrap(),
            Prepared::Stopped(Status::Fail)
        ));
        assert!(!scratch.join("install").exists());
        assert_eq!(fixture.current(), Path::new("previous"));
    }

    #[test]
    fn partial_build_cannot_publish_even_with_success_exit() {
        let fixture = Fixture::new();
        let scratch = fixture.root.join("tmp/scratch");
        let configs = fake_build(&scratch);
        fs::remove_file(scratch.join("target").join(WINDOWS).join("release/rounds-runner.exe")).unwrap();
        assert!(prepare_install(success(), &scratch, ID, ID, "rust", &configs).is_err());
        assert_eq!(fixture.current(), Path::new("previous"));
    }

    #[test]
    fn changed_config_byte_refuses_install() {
        let fixture = Fixture::new();
        let scratch = fixture.root.join("tmp/scratch");
        let configs = fake_build(&scratch);
        fs::write(&configs[0].archived, b"cOnfig").unwrap();
        let refusal = prepare_install(success(), &scratch, ID, ID, "rust", &configs).unwrap_err();
        assert_eq!(refusal.code, 2);
        assert!(refusal.reason.contains("rounds.toml"));
        assert_eq!(fixture.current(), Path::new("previous"));
    }

    #[test]
    fn timed_out_build_maps_to_infra_and_cannot_publish() {
        let fixture = Fixture::new();
        let scratch = fixture.root.join("tmp/scratch");
        let configs = fake_build(&scratch);
        assert_eq!(BUILD_TIMEOUT, Duration::from_secs(1800));
        assert!(matches!(
            prepare_install(StepOutcome::Timeout, &scratch, ID, ID, "rust", &configs).unwrap(),
            Prepared::Stopped(Status::Infra)
        ));
        assert_eq!(fixture.current(), Path::new("previous"));
    }

    #[test]
    fn self_actions_refuse_every_non_coordinator_role() {
        let fixture = Fixture::new();
        for role in [Role::Owner, Role::Reviewer, Role::Fixer, Role::Worker, Role::Publisher] {
            let caller = Caller {
                role,
                agent: "test".into(),
                card: None,
            };
            for action in [Action::Install("main"), Action::DeployHost] {
                let refusal = execute(&fixture.state, &caller, action, true, &mut None).unwrap_err();
                assert_eq!(refusal.code, 2);
                assert_eq!(refusal.reason, "self requires the coordinator role");
            }
        }
        assert_eq!(fixture.current(), Path::new("previous"));
    }
}
