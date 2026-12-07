use super::{change, infra};
use rounds_core::state::State;
use rounds_core::toolchain::{Build, Verified};
use rounds_core::work::Error;
use serde::{Deserialize, Serialize};
use serde_json::json;
use std::collections::{BTreeMap, BTreeSet};
use std::ffi::OsString;
use std::fs::{self, File};
use std::io::{self, Write};
use std::os::unix::fs::symlink;
use std::os::unix::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::{Command, ExitCode, ExitStatus};
use std::time::{Duration, Instant};

pub const SUITE_WORKER: &str = "__rounds-gate-suite";
const BUILTINS: &[&str] = &[
    "python-tests",
    "tool-lint",
    "tool-tests",
    "manifests",
    "migration-ledger",
    "case-compare",
    "fails-on-base",
    "mutants",
    "default-unchanged",
    "script-ban",
    "inventory-live",
    "offline-goals",
];
const MAKE_SUITES: &[&str] = &["make-test", "c-tests", "wddm-check", "test-umd", "present-pitch"];
const HOST_PATH: &str = "/usr/bin:/bin";
const MUSL: &str = "x86_64-unknown-linux-musl";
const WINDOWS: &str = "x86_64-pc-windows-gnu";

#[derive(Clone, Copy, Deserialize, Eq, PartialEq, Serialize)]
pub enum Results {
    #[serde(rename = "exit")]
    Exit,
    #[serde(rename = "rounds-ctest")]
    Ctest,
    #[serde(rename = "cargo-test")]
    Cargo,
}

#[derive(Clone, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct Suite {
    pub name: String,
    pub needs: Vec<String>,
    pub timeout_s: u64,
    pub results: Results,
    make: Option<Vec<String>>,
    cargo: Option<Vec<String>>,
    builtin: Option<String>,
}

impl Suite {
    pub fn builtin(name: &str) -> Self {
        Self {
            name: name.into(),
            needs: if name == "default-unchanged" {
                ["wdk", "wine", "mingw"].map(str::to_owned).into()
            } else {
                vec!["host".into()]
            },
            timeout_s: 1800,
            results: Results::Exit,
            make: None,
            cargo: None,
            builtin: Some(name.into()),
        }
    }

    pub(super) fn host_isolated(&self) -> bool {
        matches!(self.name.as_str(), "make-test" | "c-tests")
    }

    pub fn needs_driver(&self) -> bool {
        self.make.is_some()
            || matches!(
                self.name.as_str(),
                "default-unchanged" | "inventory-live" | "offline-goals" | "python-tests"
            )
            || self.needs("rust")
            || self
                .needs
                .iter()
                .any(|need| matches!(need.as_str(), "wdk" | "wine" | "mingw"))
    }

    pub fn make_goals(&self) -> impl Iterator<Item = &str> {
        self.make
            .iter()
            .flat_map(|args| args.iter().skip(2).map(String::as_str))
    }

    fn needs(&self, name: &str) -> bool {
        self.needs.iter().any(|need| need == name)
    }
}

pub fn validate_registry(schema: u32, suites: &[Suite]) -> Result<(), Error> {
    let mut names = BTreeSet::new();
    if schema != 1 || suites.is_empty() {
        return Err(infra("invalid gate registry schema or empty registry"));
    }
    for suite in suites {
        let name = suite.name.as_str();
        let kind_count = usize::from(suite.make.is_some())
            + usize::from(suite.cargo.is_some())
            + usize::from(suite.builtin.is_some());
        if kind_count != 1
            || suite.timeout_s == 0
            || !names.insert(name)
            || !(BUILTINS.contains(&name) || MAKE_SUITES.contains(&name))
            || suite
                .builtin
                .as_ref()
                .is_some_and(|builtin| builtin != name || !BUILTINS.contains(&name))
            || suite.make.as_ref().is_some_and(|args| {
                !MAKE_SUITES.contains(&name) || args.len() < 3 || args[..2] != ["-C", "windrivers2"]
            })
            || suite.cargo.is_some() && !matches!(name, "tool-lint" | "tool-tests")
            || suite
                .needs
                .iter()
                .any(|need| !["host", "wdk", "wine", "mingw", "rust"].contains(&need.as_str()))
        {
            return Err(infra(format!("invalid gate suite {name}")));
        }
    }
    Ok(())
}

#[derive(Clone, Deserialize, Serialize)]
pub struct Work {
    pub suite: Suite,
    pub suite_dir: PathBuf,
    pub job_scratch: PathBuf,
    pub mirror: PathBuf,
    pub tree: String,
    pub driver: Option<PathBuf>,
    pub rust: Option<PathBuf>,
    pub workspace: PathBuf,
    pub jobs: u32,
    pub covered_goals: BTreeSet<String>,
    pub(super) trial: Option<change::Trial>,
}

impl Work {
    pub fn missing(&self) -> Option<&'static str> {
        if self.suite.needs_driver() && self.driver.is_none() {
            Some("no-driver-toolchain")
        } else if self.suite.needs("rust") && self.rust.is_none() {
            Some("no-rust-toolchain")
        } else {
            None
        }
    }

    fn env(&self) -> io::Result<Vec<(&'static str, OsString)>> {
        let dir = &self.suite_dir;
        for part in ["home", "tmp", "cargo-home", "target", "build"] {
            fs::create_dir_all(dir.join(part))?;
        }
        let mut path = vec![];
        if let Some(rust) = &self.rust {
            path.push(rust.join("rustup/toolchains/1.100.0-x86_64-unknown-linux-gnu/bin"));
        }
        if let Some(driver) = &self.driver {
            path.push(driver.join("bin"));
        } else {
            path.extend([PathBuf::from("/usr/bin"), PathBuf::from("/bin")]);
        }
        Ok(vec![
            ("PATH", std::env::join_paths(path).map_err(io::Error::other)?),
            ("HOME", dir.join("home").into()),
            ("TMPDIR", dir.join("tmp").into()),
            ("TMP", dir.join("tmp").into()),
            ("TEMP", dir.join("tmp").into()),
            ("CARGO_HOME", dir.join("cargo-home").into()),
            ("CARGO_TARGET_DIR", dir.join("target").into()),
            ("LC_ALL", "C".into()),
            ("TZ", "UTC".into()),
            ("SOURCE_DATE_EPOCH", "0".into()),
            ("CCACHE_DISABLE", "1".into()),
            ("PYTHONDONTWRITEBYTECODE", "1".into()),
        ])
    }
}

pub fn worker(path: &Path) -> u8 {
    // Internal entry point used by the local-step supervisor.
    let result = (|| {
        let work: Work = serde_json::from_slice(&fs::read(path)?)?;
        let stdout = File::create(work.suite_dir.join("stdout"))?;
        let mut stderr = File::create(work.suite_dir.join("stderr"))?;
        let result = match &work.trial {
            Some(trial) => run_trial(&work, trial, &stdout, &stderr),
            None => run(&work, &stdout, &stderr).map(|pass| u8::from(!pass)),
        };
        match result {
            Ok(code) => Ok(code),
            Err(err) => {
                writeln!(stderr, "{err}")?;
                Ok(4)
            }
        }
    })();
    result.unwrap_or_else(|err: io::Error| {
        eprintln!("gate suite: {err}");
        4
    })
}

// These validators consume guest captures or retained archives, rather than running offline cases.
const PYTHON_CAPTURE_VALIDATORS: &[&str] = &[
    "test_d3d11_centroid",
    "test_d3d11_interpolation",
    "test_d3d11_mixed_interpolation",
    "test_tutorial07_paired_frames",
];
const PYTHON_SCRIPTS: &[&str] = &[
    "test_check_flip_order",
    "test_decode_preempt_telemetry",
    "test_flip_contract",
    "test_preempt_recorder",
    "test_publish_nvos",
    "test_sampler_lod",
    "test_scissor_receipt",
    "test_timeout_snapshot",
    "test_va_history",
    "test_wddm_adapter_bits",
    "test_wddm_allocation_formats",
    "test_wddm_ddi_table",
    "test_wddm_debug_snapshot",
    "test_wddm_fence_notification",
    "test_wddm_lifecycle",
    "test_wddm_resource_handles",
    "test_wddm_rpc_failure",
    "test_wddm_same_boot_adopt",
];

fn log_python_script(stdout: &File, module: &str, status: ExitStatus) -> io::Result<()> {
    let verdict = if status.success() { "pass" } else { "fail" };
    writeln!(&*stdout, "python-tests::{module}::{module} {verdict}")
}

fn goal_timeout(remaining: Duration) -> Duration {
    remaining.min(Duration::from_secs(1800))
}

trait SuiteProcess {
    fn status(&self, command: &mut Command) -> io::Result<ExitStatus> {
        command.status()
    }

    fn deadline(&self, command: &mut Command, timeout: Duration) -> io::Result<Option<ExitStatus>> {
        deadline_status(command, timeout)
    }

    fn probe(&self, work: &Work, driver: &Verified, exe: &Path, stdout: &File, stderr: &File) -> io::Result<bool> {
        lsan_probe(&driver.program("cc")?, &work.suite_dir, stdout, stderr, |args| {
            self.probe_command(work, driver, args, exe)
        })
    }

    fn probe_command(&self, work: &Work, driver: &Verified, args: &[OsString], exe: &Path) -> io::Result<Command> {
        host_probe_command(work, driver, args, exe)
    }

    fn stop(&self, work: &Work, driver: &Verified) -> io::Result<()> {
        stop_wine(work, driver)
    }
}

struct RealProcess;

impl SuiteProcess for RealProcess {}

pub(super) fn tree_git(work: &Work) -> Command {
    let dir = &work.suite_dir;
    let mut git = Command::new("/usr/bin/git");
    git.env_clear()
        .env("PATH", HOST_PATH)
        .env("HOME", dir.join("home"))
        .env("TMPDIR", dir.join("tmp"))
        .env("GIT_CONFIG_NOSYSTEM", "1")
        .env("GIT_INDEX_FILE", dir.join("index"))
        .arg("--git-dir")
        .arg(&work.mirror);
    git
}

pub(super) fn checkout(work: &Work, stdout: &File, stderr: &File) -> io::Result<Command> {
    work.env()?;
    let src = work.suite_dir.join("src");
    fs::create_dir(&src)?;
    let execute = |cmd: &mut Command| cmd.stdout(stdout.try_clone()?).stderr(stderr.try_clone()?).status();
    let mut git = tree_git(work);
    git.arg("--work-tree").arg(&src).current_dir(&src);
    if !execute(tree_git(work).args(["read-tree", &work.tree]))?.success()
        || !execute(git.args(["checkout-index", "--all"]))?.success()
    {
        return Err(io::Error::other("could not check out gate tree"));
    }
    let mut git = tree_git(work);
    git.arg("--work-tree").arg(&src).current_dir(src);
    Ok(git)
}

fn run(work: &Work, stdout: &File, stderr: &File) -> io::Result<bool> {
    checkout(work, stdout, stderr)?;
    run_checked_out(work, &work.suite_dir.join("src"), stdout, stderr, &RealProcess)
}

fn run_trial(work: &Work, trial: &change::Trial, stdout: &File, stderr: &File) -> io::Result<u8> {
    let git = checkout(work, stdout, stderr)?;
    if !trial.apply(work, git, stdout, stderr)? {
        return Ok(change::PATCH_REJECTED);
    }
    run_checked_out(work, &work.suite_dir.join("src"), stdout, stderr, &RealProcess).map(|pass| u8::from(!pass))
}

fn run_checked_out(
    work: &Work,
    src: &Path,
    stdout: &File,
    stderr: &File,
    process: &impl SuiteProcess,
) -> io::Result<bool> {
    let execute = |cmd: &mut Command| process.status(cmd.stdout(stdout.try_clone()?).stderr(stderr.try_clone()?));
    if let Some(args) = &work.suite.make {
        let args = args[2..].iter().map(OsString::from).collect::<Vec<_>>();
        let exe = std::env::current_exe()?;
        let driver = open_driver(work)?;
        return run_make_suite(
            work,
            &driver,
            &args,
            &exe,
            || process.probe(work, &driver, &exe, stdout, stderr),
            execute,
            || process.stop(work, &driver),
        );
    }

    if let Some(args) = &work.suite.cargo {
        return cargo(work, src.join("tools"), args, MUSL, stdout, stderr);
    }

    match work.suite.builtin.as_deref() {
        Some("migration-ledger") => {
            let (summary, status) =
                crate::migration::execute(&State::open(&work.workspace)?, &work.mirror, &work.tree, false, false)
                    .map_err(|err| io::Error::other(err.reason))?;
            writeln!(&*stdout, "{summary}")?;
            Ok(status == 0)
        }
        Some("manifests") => {
            let exe = std::env::current_exe()?;
            let result = rounds_core::manifests::check_manifests(
                &src.join("windrivers2"),
                &work.suite_dir.join("build"),
                |_, target| {
                    let mut args = vec!["-n".into(), target.as_os_str().to_owned()];
                    if target.parent()
                        == Some(
                            work.suite_dir
                                .join("build")
                                .join(rounds_core::manifests::SPIRV_MAKE_DIR)
                                .as_path(),
                        )
                    {
                        args.push(rounds_core::manifests::SPIRV_MAKE_OVERRIDE.into());
                    }
                    let driver = open_driver(work)?;
                    let mut make = driver_make(work, &driver, &args, &exe, false)?;
                    match deadline_status(
                        make.stdout(stdout.try_clone()?).stderr(stderr.try_clone()?),
                        Duration::from_secs(30),
                    )? {
                        Some(status) if status.success() => Ok(()),
                        Some(status) => Err(io::Error::other(format!("make exited {status}"))),
                        None => Err(io::Error::other("make target check timed out")),
                    }
                },
            );
            if let Err(error) = &result {
                writeln!(&*stderr, "{error}")?;
            }
            Ok(result.is_ok())
        }
        Some("python-tests") => {
            let driver = open_driver(work)?;
            let exe = std::env::current_exe()?;
            python_tests(work, &driver, src, &exe, stdout, execute, || {
                process.stop(work, &driver)
            })
        }
        Some("tool-tests") => {
            let tools = src.join("tools");
            Ok(cargo(work, tools.clone(), &["test"], MUSL, stdout, stderr)?
                && cargo(
                    work,
                    tools,
                    &["test", "-p", "rounds-runner", "--bin", "rounds-runner"],
                    MUSL,
                    stdout,
                    stderr,
                )?)
        }
        Some("inventory-live") => live_test_inventory_check(work, src, stdout, stderr),
        Some("offline-goals") => offline_goals(work, src, stdout, stderr, process),
        Some("tool-lint") => {
            let tools = src.join("tools");
            let args = ["clippy", "--all-targets"];
            let rust = rust_bin(work)?;
            Ok(execute(
                Command::new(rust.join("cargo"))
                    .env_clear()
                    .envs(work.env()?)
                    .current_dir(&tools)
                    .args(["fmt", "--check"]),
            )?
            .success()
                && check_rust_flags(work, &tools, MUSL, stdout, stderr)?
                && check_rust_flags(work, &tools, WINDOWS, stdout, stderr)?
                && cargo(work, tools.clone(), &args, MUSL, stdout, stderr)?
                && cargo(work, tools, &args, WINDOWS, stdout, stderr)?)
        }
        Some(name) => {
            writeln!(&*stderr, "{name}: not yet available")?;
            Ok(false)
        }
        None => Err(io::Error::other("no gate command")),
    }
}

fn run_make_suite(
    work: &Work,
    driver: &Verified,
    args: &[OsString],
    exe: &Path,
    probe: impl FnOnce() -> io::Result<bool>,
    execute: impl FnOnce(&mut Command) -> io::Result<ExitStatus>,
    stop: impl FnOnce() -> io::Result<()>,
) -> io::Result<bool> {
    Ok(make_suite_status(work, driver, args, exe, probe, execute, stop)?.is_some_and(|status| status.success()))
}

fn make_suite_status(
    work: &Work,
    driver: &Verified,
    args: &[OsString],
    exe: &Path,
    probe: impl FnOnce() -> io::Result<bool>,
    execute: impl FnOnce(&mut Command) -> io::Result<ExitStatus>,
    stop: impl FnOnce() -> io::Result<()>,
) -> io::Result<Option<ExitStatus>> {
    let needs_wine = work.suite.needs("wine");
    let deny_log = work.suite_dir.join("deny.jsonl");
    if work.suite.host_isolated() {
        create_deny_bin(&work.suite_dir.join("deny-bin"), &driver.root().join("bin"), exe)?;
        if !probe()? {
            return isolation_failure(work, "host isolation probe failed");
        }
    }
    let status = execute(&mut suite_make_command(work, driver, args, exe, needs_wine)?)?;
    if needs_wine {
        stop()?;
    }
    let denied = match fs::metadata(deny_log) {
        Ok(metadata) => metadata.len() > 0,
        Err(error) if error.kind() == io::ErrorKind::NotFound => false,
        Err(error) => return Err(error),
    };
    if denied {
        return isolation_failure(work, "host isolation denied a tool");
    }
    if work.suite.name == "c-tests" && status.code().is_none() {
        return Err(io::Error::other("c-tests make did not return an exit code"));
    }
    Ok(Some(status))
}

fn isolation_failure(work: &Work, reason: &str) -> io::Result<Option<ExitStatus>> {
    if work.suite.name == "c-tests" {
        Err(io::Error::other(reason))
    } else {
        Ok(None)
    }
}

fn suite_make_command(
    work: &Work,
    driver: &Verified,
    args: &[OsString],
    exe: &Path,
    needs_wine: bool,
) -> io::Result<Command> {
    let bin = driver.root().join("bin");
    let deny_bin = work.suite_dir.join("deny-bin");
    let deny_log = work.suite_dir.join("deny.jsonl");
    let mut make = driver_make(work, driver, args, exe, needs_wine)?;
    if work.suite.host_isolated() {
        make.args([
            format!("WINDOWS_TEST_RUNNER={}", deny_bin.join("wine").display()),
            "WINRC=x86_64-w64-mingw32-windres".into(),
        ]);

        make.env(
            "PATH",
            std::env::join_paths([&deny_bin, &bin]).map_err(io::Error::other)?,
        )
        .env("ROUNDS_DENY_BIN", &deny_bin)
        .env("ROUNDS_DENY_LOG", &deny_log)
        .env("ROUNDS_DENY_REAL_BIN", &bin)
        .env_remove("WINEPREFIX");
        remove_caller_sanitizer_options(&mut make);
    }
    Ok(make)
}

fn host_probe_command(work: &Work, driver: &Verified, args: &[OsString], exe: &Path) -> io::Result<Command> {
    driver_program(work, driver, args, exe, false)
}

fn python_tests(
    work: &Work,
    driver: &Verified,
    src: &Path,
    exe: &Path,
    stdout: &File,
    mut execute: impl FnMut(&mut Command) -> io::Result<ExitStatus>,
    stop: impl FnOnce() -> io::Result<()>,
) -> io::Result<bool> {
    let python = driver.program("python3")?;
    let windrivers = src.join("windrivers2");
    let launch = |args: &[OsString]| driver_program(work, driver, args, exe, true);
    let mut modules = Vec::new();
    for entry in fs::read_dir(windrivers.join("tests"))? {
        let name = entry?.file_name();
        if let Some(module) = name.to_str().and_then(|name| name.strip_suffix(".py"))
            && module.starts_with("test")
            && !PYTHON_SCRIPTS.contains(&module)
            && !PYTHON_CAPTURE_VALIDATORS.contains(&module)
            && module != "test_active_display_paths"
        {
            modules.push(OsString::from(module));
        }
    }
    modules.sort();
    let mut args = vec![
        python.as_os_str().to_owned(),
        "-B".into(),
        "-m".into(),
        "unittest".into(),
    ];
    args.extend(modules);
    let mut passed = execute(launch(&args)?.env("PYTHONPATH", windrivers.join("tests")))?.success();
    for module in PYTHON_SCRIPTS {
        let args = [
            python.as_os_str().to_owned(),
            "-B".into(),
            format!("tests/{module}.py").into(),
        ];
        let status = execute(&mut launch(&args)?)?;
        log_python_script(stdout, module, status)?;
        passed &= status.success();
    }
    let mut make = driver_make(work, driver, &["test-active-display-paths".into()], exe, true)?;
    let script = execute(&mut make)?;
    log_python_script(stdout, "test_active_display_paths", script)?;
    stop()?;
    Ok(passed && script.success())
}

fn live_test_inventory_check(work: &Work, src: &Path, stdout: &File, stderr: &File) -> io::Result<bool> {
    let path = work.suite_dir.join("inventory-stdout");
    let captured = File::create(&path)?;
    let args = ["test", "-p", "rounds-core", "--test", "test_manifests"];
    let rust = rust_bin(work)?;
    let driver_bin = work.driver.as_ref().unwrap().join("bin");
    let deny_bin = work.suite_dir.join("deny-bin");
    let deny_log = work.suite_dir.join("deny.jsonl");
    let exe = std::env::current_exe()?;
    create_deny_bin(&deny_bin, &driver_bin, &exe)?;
    let mut cargo = cargo_command(work, &src.join("tools"), &args, MUSL)?;
    let status = cargo
        .env(
            "PATH",
            std::env::join_paths([&deny_bin, &rust, &driver_bin]).map_err(io::Error::other)?,
        )
        .env("ROUNDS_DENY_BIN", &deny_bin)
        .env("ROUNDS_DENY_LOG", &deny_log)
        .env("ROUNDS_DENY_REAL_BIN", &driver_bin)
        .env_remove("WINEPREFIX")
        .args([
            "--",
            "--ignored",
            "--exact",
            "live_inventory::live_make_inventory_matches_snapshots",
        ])
        .stdout(captured)
        .stderr(stderr.try_clone()?)
        .status()?;
    let output = fs::read_to_string(path)?;
    (&*stdout).write_all(output.as_bytes())?;
    Ok(status.success()
        && !deny_log.try_exists()?
        && output
            .lines()
            .any(|line| line.starts_with("test result: ok. 1 passed; 0 failed;")))
}

fn deadline_status(command: &mut Command, timeout: Duration) -> io::Result<Option<ExitStatus>> {
    let start = Instant::now();
    let mut child = command.spawn()?;
    loop {
        if let Some(status) = child.try_wait()? {
            return Ok(Some(status));
        }
        if start.elapsed() >= timeout {
            child.kill()?;
            child.wait()?;
            return Ok(None);
        }
        std::thread::sleep(Duration::from_millis(25));
    }
}

fn open_driver(work: &Work) -> io::Result<Verified> {
    let path = work
        .driver
        .as_ref()
        .ok_or_else(|| io::Error::other("missing verified driver toolchain"))?;
    let toolchains = path
        .parent()
        .ok_or_else(|| io::Error::other("missing toolchain parent"))?;
    let digest = path
        .file_name()
        .and_then(|name| name.to_str())
        .ok_or_else(|| io::Error::other("missing toolchain digest"))?;
    Verified::open(toolchains, digest)
}

fn driver_make(work: &Work, driver: &Verified, args: &[OsString], exe: &Path, needs_wine: bool) -> io::Result<Command> {
    let wine = work.job_scratch.join("wine");
    driver_build(work, driver, exe).gate_command(driver, args, needs_wine.then_some(wine.as_path()))
}

fn driver_program(
    work: &Work,
    driver: &Verified,
    args: &[OsString],
    exe: &Path,
    needs_wine: bool,
) -> io::Result<Command> {
    let wine = work.job_scratch.join("wine");
    driver_build(work, driver, exe).gate_program(driver, args, needs_wine.then_some(wine.as_path()))
}

fn driver_build<'a>(work: &'a Work, driver: &'a Verified, exe: &'a Path) -> Build<'a> {
    Build {
        toolchains: work.driver.as_ref().unwrap().parent().unwrap(),
        digest: driver.digest(),
        scratch: &work.suite_dir,
        cache: &work.suite_dir,
        rounds: exe,
        driver_ver: "01/01/1970,0.0.0.0",
        source_date_epoch: 0,
        jobs: work.jobs,
    }
}

fn stop_wine(work: &Work, driver: &Verified) -> io::Result<()> {
    let state = State::open(&work.workspace)?;
    let job = work
        .job_scratch
        .parent()
        .ok_or_else(|| io::Error::other("missing gate job directory"))?;
    let id = job
        .file_name()
        .and_then(|id| id.to_str())
        .ok_or_else(|| io::Error::other("missing gate job ID"))?;
    let report = rounds_core::job::stop_job_wine(&state, id, driver.digest())?;
    match report.cause {
        Some(cause) => Err(io::Error::other(format!("Wine stop failed: {cause}"))),
        None => Ok(()),
    }
}

fn inventory_goals(text: &str, covered: &BTreeSet<String>) -> io::Result<BTreeMap<String, Vec<String>>> {
    let mut goals = BTreeMap::<String, Vec<String>>::new();
    for line in text.lines().filter(|line| !line.is_empty() && !line.starts_with('#')) {
        let (program, reason) = line
            .split_once('\t')
            .ok_or_else(|| io::Error::other("malformed inventory row"))?;
        let Some(reason) = reason.strip_prefix("offline; ") else {
            continue;
        };
        let (goal, _) = reason
            .split_once(" runs this program.")
            .ok_or_else(|| io::Error::other("offline inventory row has no make goal"))?;
        if goal.is_empty()
            || goal.starts_with('-')
            || !goal
                .bytes()
                .all(|byte| byte.is_ascii_alphanumeric() || matches!(byte, b'-' | b'_'))
        {
            return Err(io::Error::other("invalid offline make goal"));
        }
        if !covered.contains(goal) {
            goals.entry(goal.into()).or_default().push(program.into());
        }
    }
    Ok(goals)
}

fn offline_goals(
    work: &Work,
    src: &Path,
    stdout: &File,
    stderr: &File,
    process: &impl SuiteProcess,
) -> io::Result<bool> {
    let inventory = src.join("tools/rounds/crates/rounds-core/tests/test-manifest-inventory.txt");
    let text = fs::read_to_string(&inventory)?;
    let goals = inventory_goals(&text, &work.covered_goals)?;
    let driver = open_driver(work)?;
    let exe = std::env::current_exe()?;
    run_offline_goals(
        work,
        goals,
        stdout,
        stderr,
        inventory.as_path(),
        |goal, verdict, log, remaining| {
            let sweep = goal == "umd-sweep";
            if remaining.is_zero() {
                return Err(io::Error::other("suite deadline exhausted"));
            }
            let mut args = vec![goal.into()];
            if sweep {
                match fs::remove_file(verdict) {
                    Ok(()) => (),
                    Err(error) if error.kind() == io::ErrorKind::NotFound => (),
                    Err(error) => return Err(error),
                }
                let compiler = driver.root().join("d3dcompiler/d3dcompiler_47.dll");
                if !compiler.is_file() {
                    return Err(io::Error::other("verified toolchain lacks d3dcompiler_47.dll"));
                }
                let stage = work.suite_dir.join("umd-sweep-compiler");
                stage_compiler_dlls(driver.root(), &stage)?;
                args.extend([
                    format!("UMD_SWEEP_COMPILER={}", stage.display()).into(),
                    format!(
                        "UMD_SWEEP_TESS_COMPILER={}",
                        stage.join("osvgpu-shader-compiler.dll").display()
                    )
                    .into(),
                    format!("UMD_SWEEP_D3DCOMPILER={}", compiler.display()).into(),
                ]);
                args.extend(sweep_compilers(driver.root()));
            }
            if goal == "vulkan-raster-state-replay" {
                let stage = work.suite_dir.join("vulkan-fixture-compiler");
                stage_compiler_dlls(driver.root(), &stage)?;
                args.push(format!("VULKAN_FIXTURE_COMPILER_DIR={}", stage.display()).into());
            }
            let mut make = if goal.starts_with("test-gl-") {
                driver_build(work, &driver, &exe).gate_xrun_command(
                    &driver,
                    &args,
                    Some(work.job_scratch.join("wine").as_path()),
                )?
            } else {
                offline_goal_command(work, &driver, &args, &exe)?
            };
            process.deadline(
                make.stdout(log.try_clone()?).stderr(log.try_clone()?),
                goal_timeout(remaining),
            )
        },
        || process.stop(work, &driver),
    )
}

fn sweep_compilers(toolchain: &Path) -> [OsString; 2] {
    // The scratch bin shadows WINCC with the pthread-query multicall.
    [
        format!("WINCC={}", toolchain.join("bin/x86_64-w64-mingw32-gcc-posix").display()).into(),
        format!(
            "WINCXX={}",
            toolchain.join("bin/x86_64-w64-mingw32-g++-posix").display()
        )
        .into(),
    ]
}

fn stage_compiler_dlls(toolchain: &Path, stage: &Path) -> io::Result<()> {
    fs::create_dir_all(stage)?;
    for source in [
        "build/mesa-nak-windows/src/nouveau/compiler/osvgpu-shader-compiler.dll",
        "libvkd3d-shader-1.dll",
        "libgcc_s_seh-1.dll",
        "libwinpthread-1.dll",
    ] {
        let source = Path::new(source);
        let from = toolchain.join("shader-compiler").join(source);
        if !from.is_file() {
            return Err(io::Error::other(format!("missing compiler DLL {}", from.display())));
        }
        fs::copy(from, stage.join(source.file_name().unwrap()))?;
    }
    Ok(())
}

fn offline_goal_command(work: &Work, driver: &Verified, args: &[OsString], exe: &Path) -> io::Result<Command> {
    driver_make(work, driver, args, exe, true)
}

fn run_offline_goals(
    work: &Work,
    goals: BTreeMap<String, Vec<String>>,
    stdout: &File,
    stderr: &File,
    inventory: &Path,
    mut run_goal: impl FnMut(&str, &Path, &File, Duration) -> io::Result<Option<ExitStatus>>,
    mut stop: impl FnMut() -> io::Result<()>,
) -> io::Result<bool> {
    let mut rows = vec![];
    let mut pass = true;
    let suite_start = Instant::now();
    for (goal, programs) in goals {
        let start = Instant::now();
        let log_name = format!("{goal}.log");
        let log = File::create(work.suite_dir.join(&log_name))?;
        let verdict = work.suite_dir.join("build/umd-sweep/run/result");
        let sweep = goal == "umd-sweep";
        let remaining = Duration::from_secs(work.suite.timeout_s).saturating_sub(suite_start.elapsed());
        let result = run_goal(&goal, &verdict, &log, remaining);
        stop()?;
        let (status, exit) = match result {
            Ok(Some(exit)) if sweep => {
                let verdict = fs::read_to_string(&verdict).unwrap_or_default();
                (sweep_status(&verdict, exit.success()), exit.code())
            }
            Ok(Some(exit))
                if goal.starts_with("test-gl-") && exit.code() == Some(i32::from(crate::xrun::DISPLAY_UNAVAILABLE)) =>
            {
                ("cannot-run", exit.code())
            }
            Ok(Some(exit)) if exit.success() => ("pass", exit.code()),
            Ok(Some(exit)) => ("fail", exit.code()),
            Ok(None) => ("timeout", None),
            Err(err) => {
                writeln!(&*stderr, "{goal}: {err}")?;
                ("cannot-run", None)
            }
        };
        pass &= status == "pass";
        writeln!(&*stdout, "{goal} {status}")?;
        rows.push(json!({"goal":goal,"programs":programs,"status":status,"exit":exit,
            "duration_ms":super::elapsed_ms(start),"log":format!("evidence/gate/offline-goals/{log_name}")}));
    }
    let report = json!({"schema":"rounds.offline-goals/1","inventory_sha256":rounds_core::sha256_file(inventory)?,
        "goals":rows,"exit_code":u8::from(!pass)});
    fs::write(
        work.suite_dir.join("offline-goals.json"),
        serde_json::to_vec_pretty(&report)?,
    )?;
    Ok(pass)
}

fn sweep_status(verdict: &str, success: bool) -> &'static str {
    match verdict.trim() {
        "passed" if success => "pass",
        "failed" => "fail",
        _ => "cannot-run",
    }
}

fn rust_bin(work: &Work) -> io::Result<PathBuf> {
    let root = work
        .rust
        .as_ref()
        .ok_or_else(|| io::Error::other("missing Rust toolchain"))?;
    Ok(root.join("rustup/toolchains/1.100.0-x86_64-unknown-linux-gnu/bin"))
}

fn cargo(
    work: &Work,
    tools: PathBuf,
    args: &[impl AsRef<std::ffi::OsStr>],
    target: &str,
    stdout: &File,
    stderr: &File,
) -> io::Result<bool> {
    let mut cargo = cargo_command(work, &tools, args, target)?;
    Ok(cargo
        .stdout(stdout.try_clone()?)
        .stderr(stderr.try_clone()?)
        .status()?
        .success())
}

fn cargo_command(work: &Work, tools: &Path, args: &[impl AsRef<std::ffi::OsStr>], target: &str) -> io::Result<Command> {
    let rust = rust_bin(work)?;
    let flags = rust_flags(tools, &work.suite_dir.join("cargo-home"), target);
    let mut cargo = Command::new(rust.join("cargo"));
    cargo
        .env_clear()
        .envs(work.env()?)
        .env("RUSTUP_HOME", work.rust.as_ref().unwrap().join("rustup"))
        .env("RUSTUP_TOOLCHAIN", "1.100.0")
        .env("CARGO_ENCODED_RUSTFLAGS", flags.join("\x1f"))
        .env("CARGO_INCREMENTAL", "0")
        .env("CARGO_PROFILE_DEV_DEBUG", "0")
        .env("CARGO_PROFILE_TEST_DEBUG", "0")
        .env("RUST_TEST_THREADS", work.jobs.to_string())
        .env("WINDOWS_TEST_RUNNER", "/bin/false")
        .env("WINEPREFIX", work.suite_dir.join("inventory-wine"))
        .current_dir(tools)
        .args(args)
        .args(["--offline", "--locked", "--target", target])
        .arg(format!("-j{}", work.jobs));
    if args.first().is_some_and(|arg| arg.as_ref() == "clippy") {
        cargo.args(["--", "-D", "warnings"]);
    }
    Ok(cargo)
}

pub(crate) fn rust_flags(tools: &Path, cargo_home: &Path, target: &str) -> Vec<String> {
    let mut flags = vec!["-D".into(), "warnings".into()];
    if target == WINDOWS {
        flags.extend(
            [
                "-C",
                "target-feature=+crt-static",
                "-C",
                "link-arg=-static",
                "-C",
                "link-arg=-Wl,--no-insert-timestamp",
            ]
            .map(str::to_owned),
        );
    }
    flags.push(format!("--remap-path-prefix={}=/tools", tools.display()));
    flags.push(format!("--remap-path-prefix={}=/cargo", cargo_home.display()));
    flags
}

fn check_rust_flags(work: &Work, tools: &Path, target: &str, stdout: &File, stderr: &File) -> io::Result<bool> {
    let verbose = work.suite_dir.join(format!("rustc-{target}.log"));
    let log = File::create(&verbose)?;
    let success = cargo(work, tools.to_owned(), &["build", "-v"], target, stdout, &log)?;
    let lines = fs::read_to_string(verbose)?;
    (&*stderr).write_all(lines.as_bytes())?;
    if !success {
        return Ok(false);
    }
    let expected = rust_flags(tools, &work.suite_dir.join("cargo-home"), target);
    let mut checked = 0;
    for line in lines.lines().filter(|line| line.trim_start().starts_with("Running `")) {
        let words = line
            .trim_end_matches('`')
            .split_whitespace()
            .map(|word| word.trim_matches(['\'', '"']))
            .collect::<Vec<_>>();
        let is_workspace = words.windows(2).any(|pair| {
            pair[0] == "--crate-name" && ["rounds", "rounds_core", "rounds_runner", "nvos"].contains(&pair[1])
        });
        if is_workspace {
            checked += 1;
            if !words.windows(expected.len()).any(|window| window == expected) {
                writeln!(&*stderr, "unexpected effective rustc flags for {target}")?;
                return Ok(false);
            }
        }
    }
    Ok(checked != 0)
}

fn create_deny_bin(path: &Path, bin: &Path, exe: &Path) -> io::Result<()> {
    fs::create_dir(path)?;
    for name in ["wine", "wine64", "wineserver", "clang", "clang++"] {
        symlink(exe, path.join(name))?;
    }
    for entry in fs::read_dir(bin)? {
        let name = entry?.file_name();
        if name.to_str().is_some_and(denied_name) && !path.join(&name).is_symlink() {
            symlink(exe, path.join(name))?;
        }
    }
    Ok(())
}

fn denied_name(name: &str) -> bool {
    name.starts_with("wine") || name.contains("-w64-mingw32-") || name == "lld-link"
}

pub fn deny_stub(name: &str, args: &[OsString]) -> Option<ExitCode> {
    std::env::var_os("ROUNDS_DENY_BIN")?;
    if !matches!(name, "clang" | "clang++") && !denied_name(name) {
        return None;
    }
    let values = args.iter().map(|arg| arg.to_string_lossy()).collect::<Vec<_>>();
    let windows_target = values.iter().enumerate().any(|(index, arg)| {
        let target = match arg.as_ref() {
            "-target" | "--target" => values.get(index + 1).map(|value| value.as_ref()),
            _ => arg.strip_prefix("--target=").or_else(|| arg.strip_prefix("-target=")),
        };
        target.is_some_and(|target| {
            ["windows", "win32", "mingw"]
                .iter()
                .any(|token| target.to_ascii_lowercase().contains(token))
        })
    });
    if matches!(name, "clang" | "clang++") && !windows_target {
        let real_bin = PathBuf::from(std::env::var_os("ROUNDS_DENY_REAL_BIN")?);
        eprintln!("{}", Command::new(real_bin.join(name)).args(args).exec());
        return Some(ExitCode::from(127));
    }
    if let Some(log) = std::env::var_os("ROUNDS_DENY_LOG") {
        let record = json!({"name":name, "argv":values});
        let result = fs::OpenOptions::new()
            .create(true)
            .append(true)
            .open(log)
            .and_then(|mut file| file.write_all(format!("{record}\n").as_bytes()));
        if let Err(err) = result {
            eprintln!("rounds deny-stub: {err}");
        }
    }
    eprintln!("rounds deny-stub: {name} is not allowed in make-test");
    Some(ExitCode::from(127))
}

fn remove_caller_sanitizer_options(command: &mut Command) {
    command.env_remove("LSAN_OPTIONS");
}

fn lsan_probe(
    cc: &Path,
    dir: &Path,
    stdout: &File,
    stderr: &File,
    command: impl Fn(&[OsString]) -> io::Result<Command>,
) -> io::Result<bool> {
    let source = dir.join("lsan-probe.c");
    let probe = dir.join("lsan-probe");
    fs::write(&source, b"#include <stdlib.h>\nint main(void) { char *p = malloc(37); if (!p) return 2; *(volatile char *)p = 1; return 0; }\n")?;
    let mut args = vec![cc.as_os_str().to_owned()];
    args.extend(["-O0", "-g", "-fsanitize=leak", "-no-pie"].map(OsString::from));
    args.extend([source.into_os_string(), "-o".into(), probe.clone().into_os_string()]);
    let status = command(&args)?
        .stdout(stdout.try_clone()?)
        .stderr(stderr.try_clone()?)
        .status()?;
    if !status.success() {
        return Ok(false);
    }
    let report = command(&[probe.into_os_string()])?
        .env("LSAN_OPTIONS", "exitcode=23")
        .output()?;
    let detected = leak_detected(report.status.code(), &report.stderr);
    (&*stderr).write_all(&report.stderr)?;
    writeln!(&*stderr, "planted LSan leak detected: {detected}")?;
    Ok(detected)
}

fn leak_detected(code: Option<i32>, stderr: &[u8]) -> bool {
    code == Some(23) && String::from_utf8_lossy(stderr).contains("37 byte(s)")
}

#[cfg(test)]
mod tests {
    use super::*;

    use std::cell::RefCell;
    use std::ffi::OsStr;
    use std::os::unix::fs::PermissionsExt;
    use std::os::unix::process::ExitStatusExt;

    struct SuiteFixture {
        root: PathBuf,
        work: Work,
        driver: Verified,
        exe: PathBuf,
    }

    impl SuiteFixture {
        fn new(name: &str) -> Self {
            use std::sync::atomic::{AtomicUsize, Ordering};
            static NEXT: AtomicUsize = AtomicUsize::new(0);
            let sequence = NEXT.fetch_add(1, Ordering::Relaxed);
            let root = std::env::temp_dir()
                .canonicalize()
                .unwrap()
                .join(format!("rounds-gate-{name}-{}-{sequence}", std::process::id()));
            fs::create_dir(&root).unwrap();
            let driver = root.join("rust-0.0.0");
            fs::create_dir_all(driver.join("bin")).unwrap();
            fs::create_dir(driver.join("wine-base")).unwrap();
            let mut manifest = String::new();
            for name in ["python3", "cc"] {
                let program = driver.join("bin").join(name);
                fs::write(&program, b"command construction fixture").unwrap();
                fs::set_permissions(&program, fs::Permissions::from_mode(0o555)).unwrap();
                let digest = rounds_core::sha256_file(&program).unwrap();
                manifest.push_str(&format!("{digest}  555  bin/{name}\n"));
            }
            let digest = rounds_core::sha256(manifest.as_bytes()).unwrap();
            for (file, contents) in [("MANIFEST", manifest), ("MANIFEST.sha256", digest)] {
                let path = driver.join(file);
                fs::write(&path, contents).unwrap();
                fs::set_permissions(path, fs::Permissions::from_mode(0o444)).unwrap();
            }
            let suite_dir = root.join("suite");
            let job_scratch = root.join("scratch");
            fs::create_dir_all(suite_dir.join("src/windrivers2/tests")).unwrap();
            fs::create_dir_all(job_scratch.join("wine")).unwrap();
            fs::create_dir(job_scratch.join("tmp")).unwrap();
            let verified = Verified::open(&root, "rust-0.0.0").unwrap();
            let work = Work {
                suite: Suite::builtin(name),
                suite_dir,
                job_scratch,
                mirror: root.join("mirror"),
                tree: String::new(),
                driver: Some(driver),
                rust: None,
                workspace: root.clone(),
                jobs: 4,
                covered_goals: BTreeSet::new(),
                trial: None,
            };
            Self {
                root,
                work,
                driver: verified,
                exe: std::env::current_exe().unwrap(),
            }
        }
    }

    impl Drop for SuiteFixture {
        fn drop(&mut self) {
            fs::remove_dir_all(&self.root).unwrap();
        }
    }

    #[test]
    fn sweep_compilers_use_absolute_toolchain_paths() {
        let root = Path::new("/pinned/toolchain");
        for (arg, name) in sweep_compilers(root)
            .iter()
            .zip(["x86_64-w64-mingw32-gcc-posix", "x86_64-w64-mingw32-g++-posix"])
        {
            let (_, path) = arg.to_str().unwrap().split_once('=').unwrap();
            assert!(Path::new(path).is_absolute(), "{arg:?}");
            assert_eq!(Path::new(path), root.join("bin").join(name));
        }
    }

    #[test]
    fn vulkan_missing_compiler_dll_is_cannot_run() {
        let fixture = SuiteFixture::new("offline-goals");
        let suite = &fixture.work.suite_dir;
        let inventory = suite.join("inventory");
        fs::write(&inventory, "fixture").unwrap();
        let log = File::create(suite.join("log")).unwrap();
        let stage = suite.join("vulkan-fixture-compiler");
        let goals = BTreeMap::from([("vulkan-raster-state-replay".into(), vec![])]);
        let passed = run_offline_goals(
            &fixture.work,
            goals,
            &log,
            &log,
            &inventory,
            |_, _, _, _| {
                stage_compiler_dlls(fixture.driver.root(), &stage)?;
                Ok(Some(ExitStatus::from_raw(0)))
            },
            || Ok(()),
        )
        .unwrap();
        let report: serde_json::Value =
            serde_json::from_slice(&fs::read(suite.join("offline-goals.json")).unwrap()).unwrap();
        assert_eq!(report["goals"][0]["status"], "cannot-run");
        assert!(!passed);
    }

    #[test]
    fn unavailable_gl_display_is_cannot_run() {
        let fixture = SuiteFixture::new("offline-goals");
        let suite = &fixture.work.suite_dir;
        let inventory = suite.join("inventory");
        fs::write(&inventory, "fixture").unwrap();
        let log = File::create(suite.join("log")).unwrap();
        let passed = run_offline_goals(
            &fixture.work,
            BTreeMap::from([("test-gl-pixels".into(), vec![])]),
            &log,
            &log,
            &inventory,
            |_, _, _, _| Ok(Some(ExitStatus::from_raw(125 << 8))),
            || Ok(()),
        )
        .unwrap();
        let report: serde_json::Value =
            serde_json::from_slice(&fs::read(suite.join("offline-goals.json")).unwrap()).unwrap();
        assert_eq!(report["goals"][0]["status"], "cannot-run");
        assert!(!passed);
    }

    fn assert_job_wine(work: &Work, command: &Command) {
        let env: BTreeMap<_, _> = command.get_envs().collect();
        assert_eq!(
            env.get(OsStr::new("WINEPREFIX")),
            Some(&Some(work.job_scratch.join("wine").as_os_str()))
        );
        for name in ["TMPDIR", "TMP", "TEMP"] {
            assert_eq!(env[OsStr::new(name)], Some(work.job_scratch.join("tmp").as_os_str()));
        }
    }

    #[test]
    fn production_probe_rejects_an_executable_without_a_leak_report() {
        struct NoLeak;
        impl SuiteProcess for NoLeak {
            fn probe_command(&self, _: &Work, _: &Verified, args: &[OsString], _: &Path) -> io::Result<Command> {
                // Both the compiler and the resulting program exit successfully.
                assert!(args.len() == 1 || args.iter().any(|arg| arg == "-fsanitize=leak"));
                Ok(Command::new("/usr/bin/true"))
            }
        }
        let f = SuiteFixture::new("make-test");
        let stdout = File::create(f.work.suite_dir.join("stdout")).unwrap();
        let stderr = File::create(f.work.suite_dir.join("stderr")).unwrap();
        assert!(!NoLeak.probe(&f.work, &f.driver, &f.exe, &stdout, &stderr).unwrap());
        assert!(
            fs::read_to_string(f.work.suite_dir.join("stderr"))
                .unwrap()
                .contains("planted LSan leak detected: false")
        );
    }

    #[test]
    fn production_stop_propagates_an_invalid_job_error() {
        let f = SuiteFixture::new("wddm-check");
        fs::create_dir_all(f.root.join("src/.git")).unwrap();
        fs::create_dir(f.root.join("tmp")).unwrap();
        State::open(&f.root).unwrap();
        let error = RealProcess.stop(&f.work, &f.driver).unwrap_err();
        assert!(error.to_string().contains("invalid job ID"), "{error}");
    }

    #[test]
    fn production_stop_uses_live_job_and_reports_failed_stop() {
        let mut f = SuiteFixture::new("wddm-check");
        fs::create_dir_all(f.root.join("src/.git")).unwrap();
        fs::create_dir(f.root.join("tmp")).unwrap();
        let state = State::open(&f.root).unwrap();
        let mut doc = super::super::tests::sample_document();
        doc.evidence.clear();
        doc.infra_events.clear();
        let job = state.scheduler().unwrap().create_admitted(doc).unwrap();
        f.work.job_scratch = job.scratch().to_owned();
        f.work.suite_dir = job.scratch().join(&f.work.suite.name);
        let prefix = job.scratch().join("wine");
        fs::create_dir_all(&prefix).unwrap();
        RealProcess.stop(&f.work, &f.driver).unwrap();

        // A live process carrying this private prefix prevents the stop from
        // succeeding. The fixture toolchain has no registered wineserver.
        struct PrefixProcess(std::process::Child);
        impl Drop for PrefixProcess {
            fn drop(&mut self) {
                let _ = self.0.kill();
                let _ = self.0.wait();
            }
        }
        let process = PrefixProcess(
            Command::new("/usr/bin/sleep")
                .arg("60")
                .env_clear()
                .env("WINEPREFIX", &prefix)
                .spawn()
                .unwrap(),
        );
        let error = RealProcess.stop(&f.work, &f.driver);
        drop(process);
        assert_eq!(error.unwrap_err().to_string(), "Wine stop failed: toolchain-unverified");
        job.finish(rounds_core::result::Status::Pass, "passed").unwrap();
    }

    #[test]
    fn dispatched_suites_honor_probe_and_stop_wine() {
        use std::cell::RefCell;

        struct Recorder<'a> {
            work: &'a Work,
            events: RefCell<Vec<&'static str>>,
        }

        impl SuiteProcess for Recorder<'_> {
            fn status(&self, command: &mut Command) -> io::Result<ExitStatus> {
                assert_job_wine(self.work, command);
                self.events.borrow_mut().push("launch");
                Ok(ExitStatus::from_raw(0))
            }

            fn deadline(&self, command: &mut Command, _: Duration) -> io::Result<Option<ExitStatus>> {
                self.status(command).map(Some)
            }

            fn probe(&self, _: &Work, _: &Verified, _: &Path, _: &File, _: &File) -> io::Result<bool> {
                self.events.borrow_mut().push("probe");
                Ok(false)
            }

            fn stop(&self, _: &Work, _: &Verified) -> io::Result<()> {
                self.events.borrow_mut().push("stop");
                Ok(())
            }
        }

        for name in ["make-test", "test-umd", "python-tests", "offline-goals"] {
            let mut f = SuiteFixture::new(name);
            let dir = &f.work.suite_dir;
            let src = dir.join("src");
            let expected = match name {
                "make-test" | "test-umd" => {
                    f.work.suite.make = Some(vec!["-C".into(), "windrivers2".into(), name.into()]);
                    if name == "make-test" {
                        vec!["probe"]
                    } else {
                        f.work.suite.needs.push("wine".into());
                        vec!["launch", "stop"]
                    }
                }
                "python-tests" => {
                    let mut events = vec!["launch"; PYTHON_SCRIPTS.len() + 2];
                    events.push("stop");
                    events
                }
                _ => {
                    let inventory_dir = src.join("tools/rounds/crates/rounds-core/tests");
                    fs::create_dir_all(&inventory_dir).unwrap();
                    fs::write(
                        inventory_dir.join("test-manifest-inventory.txt"),
                        "one.exe\toffline; test-one runs this program.\ntwo.exe\toffline; test-two runs this program.\n",
                    )
                    .unwrap();
                    vec!["launch", "stop", "launch", "stop"]
                }
            };
            let process = Recorder {
                work: &f.work,
                events: RefCell::new(vec![]),
            };
            let stdout = File::create(dir.join("stdout")).unwrap();
            let stderr = File::create(dir.join("stderr")).unwrap();
            let passed = run_checked_out(&f.work, &src, &stdout, &stderr, &process).unwrap();
            assert_eq!(passed, name != "make-test", "{name}");
            assert_eq!(process.events.into_inner(), expected, "{name}");
        }
    }

    #[test]
    fn wine_make_command_uses_job_prefix_and_temp() {
        let mut f = SuiteFixture::new("test-umd");
        f.work.suite.needs = vec!["mingw".into(), "wine".into()];
        let launches = std::cell::Cell::new(0);
        for stop_fails in [false, true] {
            launches.set(0);
            let result = run_make_suite(
                &f.work,
                &f.driver,
                &["test-umd".into()],
                &f.exe,
                || panic!("Wine make must not run the host probe"),
                |command| {
                    assert_job_wine(&f.work, command);
                    launches.set(1);
                    Ok(ExitStatus::from_raw(1 << 8))
                },
                || {
                    assert_eq!(launches.get(), 1);
                    launches.set(2);
                    if stop_fails {
                        Err(io::Error::other("stop failed"))
                    } else {
                        Ok(())
                    }
                },
            );
            assert_eq!(launches.get(), 2);
            if stop_fails {
                assert_eq!(result.unwrap_err().to_string(), "stop failed");
            } else {
                assert!(!result.unwrap());
            }
        }
        let goal = offline_goal_command(&f.work, &f.driver, &["test-gl-example".into()], &f.exe).unwrap();
        assert_job_wine(&f.work, &goal);
    }

    #[test]
    fn host_make_honours_probe_and_deny_log() {
        let f = SuiteFixture::new("make-test");
        let run = |probe, execute: &dyn Fn(&mut Command) -> io::Result<ExitStatus>| {
            let deny_bin = f.work.suite_dir.join("deny-bin");
            if deny_bin.exists() {
                fs::remove_dir_all(deny_bin).unwrap();
            }
            run_make_suite(
                &f.work,
                &f.driver,
                &["test".into()],
                &f.exe,
                || Ok(probe),
                execute,
                || panic!("host make must not stop Wine"),
            )
            .unwrap()
        };
        assert!(!run(false, &|_| panic!("make started after failed probe")));
        assert!(run(true, &|_| Ok(ExitStatus::from_raw(0))));
        assert!(!run(true, &|_| {
            fs::write(f.work.suite_dir.join("deny.jsonl"), b"denied\n")?;
            Ok(ExitStatus::from_raw(0))
        }));
    }

    #[test]
    fn c_tests_probe_and_deny_failures_are_infra() {
        let f = SuiteFixture::new("c-tests");
        let run = |probe, execute: &dyn Fn(&mut Command) -> io::Result<ExitStatus>| {
            let deny_bin = f.work.suite_dir.join("deny-bin");
            if deny_bin.exists() {
                fs::remove_dir_all(deny_bin).unwrap();
            }
            run_make_suite(
                &f.work,
                &f.driver,
                &["fixture-c".into()],
                &f.exe,
                || Ok(probe),
                execute,
                || panic!("host make must not stop Wine"),
            )
        };
        let probe = run(false, &|_| panic!("make started after failed probe"));
        assert_eq!(probe.unwrap_err().to_string(), "host isolation probe failed");
        assert!(!run(true, &|_| Ok(ExitStatus::from_raw(1 << 8))).unwrap());
        let denied = run(true, &|_| {
            fs::write(f.work.suite_dir.join("deny.jsonl"), b"denied\n")?;
            Ok(ExitStatus::from_raw(0))
        });
        assert_eq!(denied.unwrap_err().to_string(), "host isolation denied a tool");
    }

    #[test]
    fn host_make_commands_deny_wine_and_remove_caller_lsan_options() {
        for name in ["make-test", "c-tests"] {
            let f = SuiteFixture::new(name);
            let command = suite_make_command(&f.work, &f.driver, &["test".into()], &f.exe, false).unwrap();
            let env: BTreeMap<_, _> = command.get_envs().collect();
            assert_eq!(
                env.get(OsStr::new("ROUNDS_DENY_BIN")),
                Some(&Some(f.work.suite_dir.join("deny-bin").as_os_str())),
                "{name}"
            );
            let runner = format!(
                "WINDOWS_TEST_RUNNER={}",
                f.work.suite_dir.join("deny-bin/wine").display()
            );
            // The make recipe supplies a toolchain runner before the host override.
            assert_eq!(
                command
                    .get_args()
                    .filter(|arg| arg.as_encoded_bytes().starts_with(b"WINDOWS_TEST_RUNNER="))
                    .last(),
                Some(OsStr::new(&runner)),
                "{name}"
            );
            assert!(!env.contains_key(OsStr::new("WINEPREFIX")), "{name}");
            // env_remove records an explicit removal unless env_clear already ran.
            assert!(!env.contains_key(OsStr::new("LSAN_OPTIONS")), "{name}");

            let cc = f.driver.program("cc").unwrap();
            let args = [cc.into_os_string(), "-fsanitize=leak".into()];
            let probe = host_probe_command(&f.work, &f.driver, &args, &f.exe).unwrap();
            assert_eq!(probe.get_program(), "/usr/bin/bwrap", "{name} LSan build view");
            assert!(probe.get_args().eq([
                OsStr::new("--args"),
                OsStr::new("0"),
                OsStr::new("--"),
                &args[0],
                &args[1]
            ]));
            assert!(!probe.get_envs().any(|(key, _)| key == "WINEPREFIX"));
        }
    }

    #[test]
    fn python_scripts_run_in_the_view_and_fail_the_suite() {
        let f = SuiteFixture::new("python-tests");
        let src = f.work.suite_dir.join("src");
        let stdout_path = f.root.join("stdout");
        let stdout = File::create(&stdout_path).unwrap();
        let mut launches = Vec::new();
        let mut stopped = false;
        let failing_script = "tests/test_check_flip_order.py";
        let passed = python_tests(
            &f.work,
            &f.driver,
            &src,
            &f.exe,
            &stdout,
            |command| {
                assert_eq!(command.get_program(), "/usr/bin/bwrap", "Python suite build view");
                let last = command.get_args().last().unwrap().to_string_lossy().into_owned();
                if last == "test-active-display-paths" {
                    assert_job_wine(&f.work, command);
                }
                let status = ExitStatus::from_raw(if last == failing_script { 1 << 8 } else { 0 });
                launches.push(last);
                Ok(status)
            },
            || {
                stopped = true;
                Ok(())
            },
        )
        .unwrap();
        assert_eq!(launches.first().unwrap(), "unittest");
        assert_eq!(launches.last().unwrap(), "test-active-display-paths");
        assert_eq!(launches.len(), PYTHON_SCRIPTS.len() + 2);
        assert!(stopped);
        assert!(
            fs::read_to_string(stdout_path)
                .unwrap()
                .contains("python-tests::test_check_flip_order::test_check_flip_order fail")
        );
        assert!(!passed, "a failing Python script must fail the suite");
        let result = python_tests(
            &f.work,
            &f.driver,
            &src,
            &f.exe,
            &stdout,
            |command| {
                Ok(ExitStatus::from_raw(
                    if command.get_args().last().unwrap() == "unittest" {
                        1 << 8
                    } else {
                        0
                    },
                ))
            },
            || Ok(()),
        );
        assert!(!result.unwrap(), "unittest failure must fail the suite");
        let result = python_tests(
            &f.work,
            &f.driver,
            &src,
            &f.exe,
            &stdout,
            |_| Ok(ExitStatus::from_raw(0)),
            || Err(io::Error::other("stop failed")),
        );
        assert_eq!(result.unwrap_err().to_string(), "stop failed");
    }

    #[test]
    fn offline_goals_stop_wine_after_each_goal_and_abort_on_stop_failure() {
        let f = SuiteFixture::new("offline-goals");
        let inventory = f.root.join("inventory");
        fs::write(&inventory, "").unwrap();
        let stdout = File::create(f.root.join("stdout")).unwrap();
        let stderr = File::create(f.root.join("stderr")).unwrap();
        for stop_fails in [false, true] {
            let calls = RefCell::new(Vec::new());
            let goals = ["goal-a", "goal-b"].map(|goal| (goal.to_owned(), vec![])).into();
            let result = run_offline_goals(
                &f.work,
                goals,
                &stdout,
                &stderr,
                &inventory,
                |goal, _, _, _| {
                    calls.borrow_mut().push(goal.to_owned());
                    Ok(Some(ExitStatus::from_raw(0)))
                },
                || {
                    calls.borrow_mut().push("stop".into());
                    if stop_fails {
                        Err(io::Error::other("Wine stop failed"))
                    } else {
                        Ok(())
                    }
                },
            );
            if stop_fails {
                assert_eq!(result.unwrap_err().to_string(), "Wine stop failed");
                assert_eq!(*calls.borrow(), ["goal-a", "stop"]);
            } else {
                assert!(result.unwrap());
                assert_eq!(*calls.borrow(), ["goal-a", "stop", "goal-b", "stop"]);
            }
        }
    }

    #[test]
    fn offline_goal_timeout_is_bounded_by_suite_time_left() {
        for (remaining, expected) in [(0, 0), (12, 12), (3600, 1800)] {
            assert_eq!(
                goal_timeout(Duration::from_secs(remaining)),
                Duration::from_secs(expected)
            );
        }
    }

    #[test]
    fn deny_bin_stubs_toolchain_windows_aliases() {
        let root = std::env::temp_dir().join(format!("rounds-deny-bin-{}", std::process::id()));
        let tools = root.join("tools");
        let deny = root.join("deny");
        fs::create_dir_all(&tools).unwrap();
        let aliases = ["wine-preloader", "x86_64-w64-mingw32-gcc-posix", "lld-link"];
        for name in aliases.into_iter().chain(["cc"]) {
            File::create(tools.join(name)).unwrap();
        }
        let stub = Path::new("/usr/bin/true");
        create_deny_bin(&deny, &tools, stub).unwrap();
        for name in aliases {
            assert_eq!(fs::read_link(deny.join(name)).unwrap(), stub);
        }
        assert!(!deny.join("cc").exists());
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn lsan_probe_rejects_a_program_that_reports_no_leak() {
        let dir = std::env::temp_dir().join(format!("rounds-lsan-probe-{}", std::process::id()));
        fs::create_dir(&dir).unwrap();
        let stdout = File::create(dir.join("stdout")).unwrap();
        let stderr = File::create(dir.join("stderr")).unwrap();
        let detected = lsan_probe(Path::new("/usr/bin/cc"), &dir, &stdout, &stderr, |_| {
            Ok(Command::new("/usr/bin/true"))
        })
        .unwrap();
        fs::remove_dir_all(dir).unwrap();
        assert!(!detected);
    }

    #[test]
    #[ignore = "requires host GCC LeakSanitizer and ptrace"]
    fn caller_cannot_disable_host_suite_leak_detection() {
        let dir = std::env::temp_dir().join(format!("rounds-caller-lsan-{}", std::process::id()));
        fs::create_dir(&dir).unwrap();
        let stdout = File::create(dir.join("stdout")).unwrap();
        let stderr = File::create(dir.join("stderr")).unwrap();
        let make_command = |args: &[OsString]| {
            let mut command = Command::new(&args[0]);
            command.args(&args[1..]).env("LSAN_OPTIONS", "detect_leaks=0");
            remove_caller_sanitizer_options(&mut command);
            Ok(command)
        };
        let cc = Path::new("/usr/bin/cc");
        assert!(lsan_probe(cc, &dir, &stdout, &stderr, make_command).unwrap());
        let probe = dir.join("lsan-probe");
        let bypass = Command::new(&probe)
            .env("LSAN_OPTIONS", "detect_leaks=0")
            .output()
            .unwrap();
        assert!(bypass.status.success());
        let checked = make_command(&[probe.into_os_string()]).unwrap().output().unwrap();
        fs::remove_dir_all(dir).unwrap();
        assert!(leak_detected(checked.status.code(), &checked.stderr));
    }

    #[test]
    fn planted_leak_requires_both_exit_and_report() {
        assert!(leak_detected(Some(23), b"37 byte(s) leaked"));
        assert!(!leak_detected(Some(0), b"37 byte(s) leaked"));
        assert!(!leak_detected(Some(23), b"LeakSanitizer cannot attach"));
    }

    #[test]
    fn sweep_receipt_distinguishes_replay_failures_from_infrastructure_failures() {
        let f = SuiteFixture::new("offline-goals");
        let inventory = f.root.join("inventory");
        fs::write(
            &inventory,
            "test_umd_counters.exe\toffline; umd-sweep runs this program.\n",
        )
        .unwrap();
        let stdout = File::create(f.root.join("stdout")).unwrap();
        let stderr = File::create(f.root.join("stderr")).unwrap();
        let receipt_path = f.work.suite_dir.join("offline-goals.json");

        for (verdict, exit, expected) in [
            (Some("passed\n"), 0, "pass"),
            (Some("failed\n"), 2, "fail"),
            (None, 2, "cannot-run"),
            (None, 0, "cannot-run"),
            (Some("passed\n"), 2, "cannot-run"),
        ] {
            let passed = run_offline_goals(
                &f.work,
                inventory_goals(&fs::read_to_string(&inventory).unwrap(), &BTreeSet::new()).unwrap(),
                &stdout,
                &stderr,
                &inventory,
                |_, path, _, _| {
                    fs::create_dir_all(path.parent().unwrap())?;
                    if let Some(verdict) = verdict {
                        fs::write(path, verdict)?;
                    } else if path.exists() {
                        fs::remove_file(path)?;
                    }
                    Ok(Some(ExitStatus::from_raw(exit << 8)))
                },
                || Ok(()),
            )
            .unwrap();
            let receipt: serde_json::Value = serde_json::from_slice(&fs::read(&receipt_path).unwrap()).unwrap();
            let goal = &receipt["goals"][0];
            assert_eq!(goal["goal"], "umd-sweep");
            assert_eq!(goal["programs"], json!(["test_umd_counters.exe"]));
            assert_eq!(goal["status"], expected);
            assert_eq!(goal["exit"], exit);
            assert_eq!(passed, expected == "pass");
            assert_eq!(receipt["exit_code"], u8::from(!passed));
        }
    }

    #[test]
    fn offline_goals_group_programs_and_exclude_covered_goals() {
        let text = concat!(
            "z.exe\toffline; z-goal runs this program.\n",
            "x.exe\toffline; a-goal runs this program.\n",
            "y.exe\toffline; a-goal runs this program.\n",
            "present.exe\toffline; test-wddm-present-pitch runs this program.\n",
            "sweep.exe\toffline; umd-sweep runs this program.\n",
            "unknown.exe\tunresolved; native path unknown.\n",
        );
        let goals = inventory_goals(text, &BTreeSet::from(["test-wddm-present-pitch".into()])).unwrap();
        assert_eq!(
            goals.into_iter().collect::<Vec<_>>(),
            [
                ("a-goal".into(), vec!["x.exe".into(), "y.exe".into()]),
                ("umd-sweep".into(), vec!["sweep.exe".into()]),
                ("z-goal".into(), vec!["z.exe".into()]),
            ]
        );
    }

    #[test]
    fn offline_goals_rejects_missing_or_option_like_targets() {
        for input in [
            "x.exe\toffline; unspecified\n",
            "x.exe\toffline; --eval runs this program.\n",
        ] {
            assert!(inventory_goals(input, &BTreeSet::new()).is_err());
        }
    }
}
