mod change;
mod ctest;
mod step_cache;
mod suite;
pub(super) use suite::rust_flags;

use crate::local::{error, json_output};
use rounds_core::admission::{AdmissionWait, Decision};
use rounds_core::gate::{DEFAULT_UNCHANGED_LOG, DefaultUnchangedOutcome, HookError, default_unchanged};
use rounds_core::job::{Job, LocalStep, Measurement, StepOutcome};
use rounds_core::result::{
    Admission, Bounds, Caller, Document, Evidence, InfraEvent, Inputs, Pending, Role, Status, Tool,
};
use rounds_core::state::{State, utc_now};
use rounds_core::toolchain::Verified;
use rounds_core::work::{Error, parse_card};
use rounds_core::{sha256, sha256_file};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use std::ffi::OsString;
use std::fs;
use std::io::{self, Read};
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

pub use suite::{SUITE_WORKER, deny_stub, worker};
pub const VERIFY_WORKER: &str = "__rounds-gate-verify";

pub(crate) const RUST: &str = "rust-1.100.0";
const CHANGE_CHECKS: &[&str] = &["fails-on-base", "mutants", "default-unchanged"];

#[derive(Default, Deserialize, Serialize)]
struct Request {
    tree: String,
    base: Option<String>,
    card: Option<u32>,
    suite: Vec<String>,
    no_cache: bool,
    #[serde(default)]
    no_step_cache: bool,
    no_wait: bool,
}

impl Request {
    fn reuse_steps(&self) -> bool {
        !self.no_cache && !self.no_step_cache
    }

    fn parse(args: &[OsString]) -> Result<Self, Error> {
        let bad = || error(64, "invalid gate arguments");
        let value = |arg: &OsString| {
            arg.to_str()
                .filter(|value| !value.is_empty() && !value.starts_with('-'))
                .map(str::to_owned)
                .ok_or_else(bad)
        };
        let [tree, tail @ ..] = args else {
            return Err(bad());
        };
        let mut args = tail;
        let mut request = Self {
            tree: value(tree)?,
            ..Self::default()
        };
        loop {
            args = match args {
                [] => return Ok(request),
                [flag, tail @ ..] if flag == "--no-cache" && !request.no_cache => {
                    request.no_cache = true;
                    tail
                }
                [flag, tail @ ..] if flag == "--no-step-cache" && !request.no_step_cache => {
                    request.no_step_cache = true;
                    tail
                }
                [flag, tail @ ..] if flag == "--no-wait" && !request.no_wait => {
                    request.no_wait = true;
                    tail
                }
                [flag, arg, tail @ ..] if flag == "--base" && request.base.is_none() => {
                    request.base = Some(value(arg)?);
                    tail
                }
                [flag, arg, tail @ ..] if flag == "--card" && request.card.is_none() => {
                    request.card = Some(parse_card(&value(arg)?).ok_or_else(bad)?);
                    tail
                }
                [flag, arg, tail @ ..] if flag == "--suite" => {
                    request.suite.push(value(arg)?);
                    tail
                }
                _ => return Err(bad()),
            };
        }
    }
}

#[derive(Deserialize)]
struct Registry {
    schema: u32,
    suite: Vec<suite::Suite>,
}

#[derive(Deserialize)]
struct Identity {
    schema: String,
    tool_id: String,
    commit: String,
}

#[derive(Deserialize)]
struct Config {
    toolchain: Toolchains,
    budget: Budget,
}

#[derive(Deserialize)]
struct Toolchains {
    driver: Option<String>,
    rust: Option<String>,
}

#[derive(Deserialize)]
struct Budget {
    build_jobs: u32,
}

#[derive(Serialize, Deserialize)]
struct CachePointer {
    tree: String,
    key_text: String,
    job_id: String,
    status: Status,
}

fn infra(err: impl std::fmt::Display) -> Error {
    error(4, err.to_string())
}

fn config<T: serde::de::DeserializeOwned>(dir: &Path, file: &str) -> Result<T, Error> {
    let text = fs::read_to_string(dir.join("config").join(file)).map_err(infra)?;
    toml::from_str(&text).map_err(infra)
}

#[derive(Serialize, Deserialize)]
struct VerifyRequest {
    toolchains: PathBuf,
    driver: Option<String>,
    needs_driver: bool,
    needs_rust: bool,
}

#[derive(Serialize, Deserialize)]
struct Check {
    digest: Option<String>,
    status: String,
    failures: Vec<Value>,
}

#[derive(Serialize, Deserialize)]
struct Verification {
    driver: Check,
    rust: Check,
    rust_digest: Option<String>,
    diagnostics: Vec<String>,
}

fn check_toolchain(
    root: &Path,
    name: Option<&str>,
    needed: bool,
    diagnostics: &mut Vec<String>,
) -> (Check, Option<Verified>) {
    let mut check = Check {
        digest: name.map(str::to_owned),
        status: "not-needed".into(),
        failures: vec![],
    };
    if !needed {
        return (check, None);
    }
    let result = match name {
        Some(name)
            if name == RUST
                || (name.len() == 64 && name.bytes().all(|byte| matches!(byte, b'0'..=b'9' | b'a'..=b'f'))) =>
        {
            root.join(name)
                .try_exists()
                .and_then(|exists| exists.then(|| Verified::open(root, name)).transpose())
        }
        Some(_) => Err(io::Error::other("invalid toolchain digest")),
        None => Ok(None),
    };
    match result {
        Ok(Some(verified)) => {
            check.status = "verified".into();
            (check, Some(verified))
        }
        Ok(None) => {
            check.status = "absent".into();
            (check, None)
        }
        Err(err) => {
            check.status = "failed".into();
            diagnostics.push(format!("{name:?}: {err}"));
            let reason = err.to_string();
            let path = reason
                .split_once(" modified: ")
                .map_or_else(|| name.unwrap_or("toolchain").to_owned(), |(_, path)| path.to_owned());
            check.failures.push(json!({"path":path,"expected":null,"actual":null}));
            (check, None)
        }
    }
}

pub fn verify_worker(request: &Path) -> u8 {
    let result = (|| -> io::Result<bool> {
        let config: VerifyRequest = serde_json::from_slice(&fs::read(request)?)?;
        let mut diagnostics = Vec::new();
        let (driver, _) = check_toolchain(
            &config.toolchains,
            config.driver.as_deref(),
            config.needs_driver,
            &mut diagnostics,
        );
        let (rust, verified) = check_toolchain(&config.toolchains, Some(RUST), config.needs_rust, &mut diagnostics);
        let report = Verification {
            driver,
            rust,
            rust_digest: verified.as_ref().map(|rust| rust.digest().to_owned()),
            diagnostics,
        };
        fs::write(request.with_extension("result"), serde_json::to_vec(&report)?)?;
        Ok(report.driver.status != "failed" && report.rust.status != "failed")
    })();
    result.map_or_else(
        |err| {
            eprintln!("toolchain-verify: {err}");
            4
        },
        |passed| if passed { 0 } else { 4 },
    )
}

fn key_text(tree: &str, base: Option<&str>, card: Option<u32>, tool: &Tool, driver: &str) -> String {
    format!(
        "rounds-gate v2\ntree {tree}\ntool {}\nrust-toolchain {}\ntoolchain {driver}\nbase {}\ncard {}\n",
        tool.tool_id,
        tool.rust_toolchain,
        base.unwrap_or("none"),
        card.map_or_else(|| "none".into(), |card| card.to_string())
    )
}

fn outcome(statuses: &[Value]) -> Status {
    if statuses.iter().all(|row| row["status"] == "pass") {
        Status::Pass
    } else {
        Status::Fail
    }
}

pub(super) fn output(doc: &Document, json: bool) -> Result<(String, u8), Error> {
    let text = if json {
        json_output(doc)?
    } else {
        format!(
            "{} {} {} {}\n",
            doc.job_id, doc.inputs.tree, doc.summary, doc.block["gate"]["cache"]["hit"]
        )
    };
    Ok((text, doc.exit_code))
}

pub(super) fn validate_args(args: &[OsString]) -> Result<(), Error> {
    Request::parse(args).map(|_| ())
}

#[cfg(test)]
pub fn execute(state: &State, caller: &Caller, args: &[OsString], json: bool) -> Result<(String, u8), Error> {
    execute_with_job(state, caller, args, json, &mut None)
}

pub(super) fn execute_with_job(
    state: &State,
    caller: &Caller,
    args: &[OsString],
    json: bool,
    job_id: &mut Option<String>,
) -> Result<(String, u8), Error> {
    let request = Request::parse(args)?;
    if !request.no_wait {
        let document = run_until(state, caller, args, &|| false)?;
        *job_id = Some(document.job_id.clone());
        return output(&document, json);
    }
    let prepared = prepare(state, caller, request, None)?;
    let spec = prepared.pending(caller)?;
    let pending = rounds_core::queue::submit_background(state, spec, None).map_err(crate::serve::queue_error)?;
    Ok((json_output(&pending)?, 7))
}

pub(super) fn installed_tool(exe: &Path) -> Result<Tool, Error> {
    let installed = exe.parent().ok_or_else(|| infra("missing installed tool directory"))?;
    let manifest: Identity =
        serde_json::from_slice(&fs::read(installed.join("MANIFEST.json")).map_err(infra)?).map_err(infra)?;
    if manifest.schema != "rounds.tool/1" {
        return Err(infra("invalid installed tool manifest schema"));
    }
    Ok(Tool {
        binary_sha256: sha256_file(exe).map_err(infra)?,
        rust_toolchain: "none".into(),
        tool_id: manifest.tool_id,
        commit: manifest.commit,
    })
}

pub(super) fn run(state: &State, caller: &Caller, args: &[OsString]) -> Result<Document, Error> {
    run_until(state, caller, args, &|| false)
}

pub(super) fn run_until(
    state: &State,
    caller: &Caller,
    args: &[OsString],
    shutdown: &dyn Fn() -> bool,
) -> Result<Document, Error> {
    let admission_shutdown = || shutdown() || rounds_core::queue::admission_is_draining();
    rounds_core::queue::check_shutdown(&admission_shutdown).map_err(infra)?;
    let request = Request::parse(args)?;
    if request.no_wait {
        return Err(error(2, "background gate requires the scheduler dispatch"));
    }
    let prepared = prepare(state, caller, request, None)?;
    let spec = prepared.pending(caller)?;
    let bounds = prepared.bounds();
    let job = admit_gate(
        state,
        |admission| spec.clone().result(admission),
        || {
            rounds_core::queue::check_shutdown(&admission_shutdown)?;
            #[cfg(test)]
            if tests::EXECUTE_FIXTURE.with_borrow(Option::is_some) {
                return Ok(rounds_core::job::CpuSample::fixture(5.0));
            }
            Measurement::sample_cpu(state)
        },
        |scheduler, sample, waited_ms| {
            rounds_core::queue::check_shutdown(&admission_shutdown)?;
            #[cfg(test)]
            if tests::EXECUTE_FIXTURE.with_borrow(Option::is_some) {
                return Ok((None, tests::sample_document().admission));
            }
            scheduler.measure_admission(bounds, &sample, waited_ms)
        },
        |delay| rounds_core::queue::wait_until_retry(delay, &admission_shutdown),
        &admission_shutdown,
    )?;
    execute_prepared(state, prepared, job, shutdown)
}

pub(super) fn queued(state: &State, mut job: Job<'_>) -> io::Result<Document> {
    let result = job.result_mut();
    let prepared = (|| {
        let request = serde_json::from_value(result.request.clone()).map_err(infra)?;
        let prepared = prepare(state, &result.caller, request, Some(&result.inputs))?;
        if prepared.tool.tool_id != result.tool.tool_id
            || prepared.tool.binary_sha256 != result.tool.binary_sha256
            || prepared.verify.driver.as_deref().unwrap_or("none") != result.inputs.toolchain
        {
            return Err(infra("queued gate requires the submitting tool and toolchain"));
        }
        Ok(prepared)
    })();
    match prepared {
        Ok(prepared) => {
            execute_prepared(state, prepared, job, &|| false).map_err(|error| io::Error::other(error.reason))
        }
        Err(error) => job.finish(Status::Infra, &error.reason),
    }
}

struct Prepared {
    exe: PathBuf,
    tool: Tool,
    jobs: u32,
    request: Request,
    tree: String,
    base: Option<String>,
    mirror: PathBuf,
    declaration: Option<Result<change::Declaration, String>>,
    suites: Vec<suite::Suite>,
    covered_goals: std::collections::BTreeSet<String>,
    c_tests: Option<suite::Suite>,
    full: bool,
    verify: VerifyRequest,
}

impl Prepared {
    fn bounds(&self) -> Bounds {
        Bounds {
            cpus: self.jobs,
            mem_gib: 4,
        }
    }

    fn pending(&self, caller: &Caller) -> Result<Pending, Error> {
        let mut bytes = [0; 4];
        fs::File::open("/dev/urandom")
            .and_then(|mut file| file.read_exact(&mut bytes))
            .map_err(infra)?;
        let now = utc_now();
        let stamp = now.replace(['-', ':'], "");
        Ok(Pending {
            schema: "rounds.result/1".into(),
            kind: "gate".into(),
            job_id: format!("gate-{stamp}-{:08x}", u32::from_be_bytes(bytes)),
            created_utc: now,
            tool: self.tool.clone(),
            caller: caller.clone(),
            request: serde_json::to_value(&self.request).map_err(infra)?,
            inputs: Inputs {
                tree: self.tree.clone(),
                commit: None,
                base_tree: self.base.clone(),
                profile: None,
                toolchain: self.verify.driver.clone().unwrap_or_else(|| "none".into()),
            },
            admission: None,
        })
    }
}

fn prepare(state: &State, caller: &Caller, request: Request, resolved: Option<&Inputs>) -> Result<Prepared, Error> {
    if caller.role == Role::Publisher {
        return Err(error(2, "role publisher may not call gate"));
    }
    let exe = std::env::current_exe().map_err(infra)?;
    #[cfg(test)]
    let exe = tests::EXE_OVERRIDE
        .with_borrow(|override_exe| override_exe.clone())
        .unwrap_or(exe);
    let installed = exe.parent().ok_or_else(|| infra("missing installed tool directory"))?;
    let tool = installed_tool(&exe)?;
    let settings: Config = config(installed, "rounds.toml")?;
    let jobs = settings.budget.build_jobs;
    if !(1..=4).contains(&jobs) {
        return Err(infra("invalid gate build_jobs"));
    }
    let registry: Registry = config(installed, "gate.toml")?;
    let mut suites = registry.suite;
    suite::validate_registry(registry.schema, &suites)?;

    let mirror = state.path("mirror/vgpu-drivers.git").map_err(infra)?;
    let (tree, base) = if let Some(inputs) = resolved {
        (inputs.tree.clone(), inputs.base_tree.clone())
    } else {
        let tree = crate::migration::resolve(&mirror, &request.tree)?;
        let base = request
            .base
            .as_deref()
            .map(|base| crate::migration::resolve(&mirror, base))
            .transpose()?;
        (tree, base)
    };
    let declaration = request
        .card
        .map(|card| change::Declaration::load(&mirror, &tree, card))
        .transpose()?
        .flatten();
    if declaration.is_some() {
        if base.is_none() {
            return Err(error(2, "change-dependent checks require --base"));
        }
        for name in CHANGE_CHECKS {
            if !suites.iter().any(|suite| &suite.name == name) {
                suites.push(suite::Suite::builtin(name));
            }
        }
    } else {
        suites.retain(|suite| !CHANGE_CHECKS.contains(&suite.name.as_str()));
    }
    for name in &request.suite {
        if !suites.iter().any(|suite| &suite.name == name) {
            return Err(error(2, format!("unknown suite {name}")));
        }
    }
    let covered_goals = suites
        .iter()
        .flat_map(suite::Suite::make_goals)
        .map(str::to_owned)
        .collect::<std::collections::BTreeSet<_>>();
    let c_tests = suites.iter().find(|suite| suite.name == "c-tests").cloned();
    let full = request.suite.is_empty();
    suites.retain(|suite| full || request.suite.contains(&suite.name));

    let toolchains = state.path("toolchain").map_err(infra)?;
    if settings.toolchain.rust.as_deref().is_some_and(|name| name != RUST) {
        return Err(error(2, "invalid Rust toolchain name"));
    }
    let verify = VerifyRequest {
        toolchains,
        driver: settings.toolchain.driver,
        needs_driver: suites
            .iter()
            .any(|suite| suite.needs_driver() || change_needs_driver(declaration.as_ref(), &suite.name)),
        needs_rust: suites.iter().any(|suite| suite.needs.iter().any(|need| need == "rust")),
    };
    Ok(Prepared {
        exe,
        tool,
        jobs,
        request,
        tree,
        base,
        mirror,
        declaration,
        suites,
        covered_goals,
        c_tests,
        full,
        verify,
    })
}

fn change_needs_driver(declaration: Option<&Result<change::Declaration, String>>, name: &str) -> bool {
    declaration
        .and_then(|result| result.as_ref().ok())
        .is_some_and(|declaration| declaration.has_cases(name))
}

fn execute_prepared(
    state: &State,
    prepared: Prepared,
    mut job: Job<'_>,
    shutdown: &dyn Fn() -> bool,
) -> Result<Document, Error> {
    let bounds = prepared.bounds();
    let Prepared {
        exe,
        jobs,
        request,
        tree,
        base,
        mirror,
        declaration,
        suites,
        covered_goals,
        c_tests,
        full,
        verify,
        ..
    } = prepared;
    let driver_digest = verify.driver.as_deref().unwrap_or("none");
    let job_id = job.result_mut().job_id.clone();
    let run = format!("runs/{job_id}");
    let verification_request = job.scratch().join("toolchain-verify.json");
    state.json(&verification_request, &verify).map_err(infra)?;
    let verification_step = LocalStep {
        wine: false,
        name: "toolchain-verify".into(),
        program: exe.clone(),
        args: vec![VERIFY_WORKER.into(), verification_request.clone().into()],
        env: vec![],
        timeout: Duration::from_secs(600),
        failure: Status::Infra,
    };
    #[cfg(not(test))]
    let step = job.run_step(&verification_step, &exe).map_err(infra)?;
    #[cfg(test)]
    let step = if tests::EXECUTE_FIXTURE.with_borrow(Option::is_some) {
        use std::os::unix::process::ExitStatusExt;
        StepOutcome::Exited(std::process::ExitStatus::from_raw(
            i32::from(verify_worker(&verification_request)) << 8,
        ))
    } else {
        job.run_step(&verification_step, &exe).map_err(infra)?
    };
    let verification = if matches!(step, StepOutcome::Exited(_))
        && let Some(report) = optional_read(&verification_request.with_extension("result"))?
    {
        serde_json::from_slice::<Verification>(&report).map_err(infra)?
    } else {
        let incomplete = |digest: Option<String>, needed| Check {
            digest,
            status: if needed { "failed" } else { "not-needed" }.into(),
            failures: if needed {
                vec![json!({"path":"MANIFEST","expected":null,"actual":null})]
            } else {
                vec![]
            },
        };
        Verification {
            driver: incomplete(verify.driver.clone(), verify.needs_driver),
            rust: incomplete(Some(RUST.into()), verify.needs_rust),
            rust_digest: None,
            diagnostics: vec![format!("toolchain-verify did not complete: {step:?}")],
        }
    };
    if !verification.diagnostics.is_empty() {
        let path = "logs/tool.log";
        let log = verification.diagnostics.join("\n") + "\n";
        state.write(format!("{run}/{path}"), log.as_bytes()).map_err(infra)?;
        job.result_mut().evidence.push(Evidence {
            path: path.into(),
            sha256: sha256(log.as_bytes()).map_err(infra)?,
            bytes: log.len() as u64,
            kind: "log".into(),
        });
    }
    let toolchain_check = json!({"driver":verification.driver,"rust":verification.rust});
    let report_path = "evidence/gate/toolchain-verify.json";
    let report = json_output(&toolchain_check)?;
    state
        .write(format!("{run}/{report_path}"), report.as_bytes())
        .map_err(infra)?;
    job.result_mut().evidence.push(Evidence {
        path: report_path.into(),
        sha256: sha256(report.as_bytes()).map_err(infra)?,
        bytes: report.len() as u64,
        kind: "report".into(),
    });
    job.result_mut().tool.rust_toolchain = verification.rust_digest.unwrap_or_else(|| "none".into());
    let key_text = key_text(
        &tree,
        base.as_deref(),
        request.card,
        &job.result_mut().tool,
        driver_digest,
    );
    let key = sha256(key_text.as_bytes()).map_err(infra)?;
    let pointer = format!("state/gate/{key}.json");
    let cacheable = full && request.reuse_steps();
    let mut block = json!({
        "cache":{"key":key,"key_text":key_text,"hit":false,"source_job":null},
        "toolchain_check":toolchain_check,
        "suites":[],"fails_on_base":null,"mutants":null,"default_unchanged":null,"case_compare":null
    });
    let mut unverified = false;
    for name in ["driver", "rust"] {
        if block["toolchain_check"][name]["status"] == "failed" {
            unverified = true;
            job.result_mut().infra_events.push(InfraEvent {
                kind: "toolchain-unverified".into(),
                at_utc: utc_now(),
                step: "toolchain-verify".into(),
                detail: json!({"toolchain":name}),
                evidence: Some(report_path.into()),
            });
        }
    }
    if unverified {
        job.result_mut().block.insert("gate".into(), block);
        let doc = job
            .finish(Status::Infra, "gate toolchain verification failed")
            .map_err(|err| error(70, err.to_string()))?;
        return Ok(doc);
    }
    let driver = (verification.driver.status == "verified").then(|| verify.toolchains.join(driver_digest));
    let rust = (verification.rust.status == "verified").then(|| verify.toolchains.join(RUST));
    if cacheable && let Some((source, evidence_files)) = cached(state, &pointer, &key_text, &tree) {
        let source_block = &source.block["gate"];
        for (evidence, bytes) in source.evidence.into_iter().zip(evidence_files) {
            if evidence.path == report_path {
                continue;
            }
            state.write(format!("{run}/{}", evidence.path), &bytes).map_err(infra)?;
            job.result_mut().evidence.push(evidence);
        }
        block["suites"] = source_block["suites"].clone();
        for field in ["fails_on_base", "mutants", "default_unchanged", "case_compare"] {
            block[field] = source_block[field].clone();
        }
        block["cache"]["hit"] = json!(true);
        block["cache"]["source_job"] = json!(source.job_id);
        job.result_mut().block.insert("gate".into(), block);
        let doc = job
            .finish(Status::Pass, "gate passed")
            .map_err(|err| error(70, err.to_string()))?;
        return Ok(doc);
    }
    #[cfg(test)]
    if let Some(hook) = tests::BEFORE_SUITES.take() {
        hook();
    }
    let (rows, infra_failure) = execute_suites(suites, |suite| {
        let start = Instant::now();
        if suite.name == "default-unchanged" {
            let config = rounds_core::build::Config {
                rounds: &exe,
                digest: driver_digest,
                jobs,
                tool: job.result_mut().tool.clone(),
            };
            let (status, skip, log_path, message) = match (base.as_deref(), declaration.as_ref()) {
                (_, Some(Err(reason))) => ("fail", None, None, Some(reason.clone())),
                (Some(_), Some(Ok(_))) if driver.is_none() => {
                    let reason = "no-driver-toolchain";
                    ("skipped-missing", Some(reason), None, Some(reason.to_owned()))
                }
                (Some(base), Some(Ok(decl))) => match default_unchanged(&mut job, &config, base, &tree, decl.gated) {
                    Ok(DefaultUnchangedOutcome::Compared(report)) => {
                        let status = if report.accepted { "pass" } else { "fail" };
                        block["default_unchanged"] = serde_json::to_value(report).map_err(infra)?;
                        (status, None, None, None)
                    }
                    Ok(DefaultUnchangedOutcome::BuildFailed { log, .. }) => ("fail", None, Some(log), None),
                    Ok(DefaultUnchangedOutcome::MissingDefault { .. }) => ("fail", None, None, None),
                    Err(HookError::Unavailable) => (
                        "skipped-missing",
                        Some("compare-unavailable"),
                        None,
                        Some("compare-unavailable".into()),
                    ),
                    Err(HookError::WineStop(report)) => (
                        "infra",
                        None,
                        None,
                        Some(format!("Wine stop failed: {}", report.cause.unwrap_or("unknown"))),
                    ),
                    Err(HookError::Io(error)) => ("infra", None, None, Some(error.to_string())),
                },
                _ => (
                    "fail",
                    None,
                    None,
                    Some("default-unchanged requires a base and change declaration".into()),
                ),
            };
            let evidence = default_suite_log(state, &mut job, &run, log_path.as_deref(), message)?;
            let row = json!({
                "name": suite.name, "needs": suite.needs, "status": status, "skip_reason": skip,
                "duration_ms": elapsed_ms(start), "log": {"path": evidence.path, "sha256": evidence.sha256},
                "cases": null, "failed_cases": [],
            });
            return Ok(Some((row, status == "infra")));
        }
        let suite_dir = job.scratch().join(&suite.name);
        let work = suite::Work {
            suite: suite.clone(),
            suite_dir,
            job_scratch: job.scratch().to_owned(),
            mirror: mirror.clone(),
            tree: tree.clone(),
            driver: driver.clone(),
            rust: rust.clone(),
            workspace: state.tmp().parent().unwrap().to_owned(),
            jobs,
            covered_goals: covered_goals.clone(),
            trial: None,
        };
        let request_path = work.suite_dir.join("request.json");
        let skip_reason = if change_needs_driver(declaration.as_ref(), &suite.name) && work.driver.is_none() {
            Some("no-driver-toolchain")
        } else {
            work.missing()
        };
        let tool = job.result_mut().tool.clone();
        let step_key = step_cache::key(&work, &tool, driver_digest);
        if skip_reason.is_none()
            && request.reuse_steps()
            && let Some(key) = &step_key
            && let Some((source, original_log)) = step_cache::source(state, key, &suite.name)
        {
            let path = format!("evidence/gate/{}/log.txt", suite.name);
            let execution = match base
                .as_deref()
                .filter(|base| step_cache::same_inputs(&work, base, &tool, driver_digest))
            {
                Some(base) => format!("skipped: inputs unchanged vs {}, cached pass from {source}", &base[..9]),
                None => format!("skipped: cached pass from {source}"),
            };
            let mut evidence = format!("{execution}\n").into_bytes();
            evidence.extend(original_log);
            let log = gate_log(state, &mut job, &run, path, &evidence)?;
            return Ok(Some((
                json!({
                    "name": suite.name, "needs": suite.needs, "status": "pass", "execution": execution,
                    "skip_reason": null, "cached_from": source, "step_key": key, "log": log,
                    "duration_ms": elapsed_ms(start), "cases": null, "failed_cases": [],
                }),
                false,
            )));
        }
        let step = if let Some(reason) = skip_reason {
            (None, format!("{reason}\n").into_bytes())
        } else {
            let mut events = Vec::new();
            let refusal = admit_suite(
                &work.suite,
                &mut events,
                |deadline| {
                    #[cfg(test)]
                    if let Some(decision) = tests::EXECUTE_FIXTURE
                        .with_borrow_mut(|fixture| fixture.as_mut().and_then(|fixture| fixture.decisions.next()))
                    {
                        return Ok(decision);
                    }
                    job.check_admission_until(&work.suite.name, bounds, || {
                        rounds_core::queue::check_shutdown(shutdown)?;
                        Ok(deadline.saturating_duration_since(Instant::now()))
                    })
                },
                |delay| {
                    #[cfg(test)]
                    if tests::EXECUTE_FIXTURE
                        .with_borrow(|fixture| fixture.as_ref().is_some_and(|fixture| !fixture.wait_for_deadline))
                    {
                        return;
                    }
                    std::thread::sleep(delay);
                },
            )
            .map_err(infra)?;
            job.result_mut().infra_events.extend(events);
            if refusal.is_some() {
                return Ok(None);
            }
            #[cfg(test)]
            assert!(
                !tests::EXECUTE_FIXTURE.with_borrow(Option::is_some),
                "refused suite {} reached execution",
                work.suite.name
            );
            if matches!(suite.name.as_str(), "fails-on-base" | "mutants") {
                let report = match declaration.as_ref().unwrap() {
                    Ok(declaration) => change::evaluate(
                        &work,
                        c_tests.as_ref(),
                        base.as_deref().unwrap(),
                        declaration,
                        |trial, name| {
                            #[cfg(test)]
                            let fixture = tests::BEFORE_TRIAL_ADMISSION.take().map(|hook| hook(state));
                            let mut events = Vec::new();
                            let step_name = format!("{}/{name}", suite.name);
                            let refusal = admit_suite(
                                &trial.suite,
                                &mut events,
                                |deadline| {
                                    job.check_admission_until(&step_name, bounds, || {
                                        rounds_core::queue::check_shutdown(shutdown)?;
                                        #[cfg(test)]
                                        tests::TRIAL_ADMISSION_POLLS.with_borrow(|polls| {
                                            if let Some(polls) = polls {
                                                polls.set(polls.get() + 1);
                                            }
                                        });
                                        Ok(admission_remaining(deadline))
                                    })
                                },
                                std::thread::sleep,
                            );
                            #[cfg(test)]
                            {
                                tests::TRIAL_ADMISSION_POLLS.take();
                                drop(fixture);
                            }
                            let refusal = refusal.map_err(change::TrialError::from_admission)?;
                            job.result_mut().infra_events.extend(events);
                            if let Some(reason) = refusal {
                                return Err(infra(reason).into());
                            }
                            run_change_trial(state, &mut job, &exe, &run, trial, &suite.name, name).map_err(Into::into)
                        },
                    )?,
                    Err(reason) => change::Report {
                        rows: vec![],
                        failed_cases: vec![],
                        log: format!("{reason}\n").into_bytes(),
                        status: "fail",
                    },
                };
                let log = gate_log(
                    state,
                    &mut job,
                    &run,
                    format!("evidence/gate/{}/log.txt", suite.name),
                    &report.log,
                )?;
                block[suite.name.replace('-', "_")] = report.verdicts();
                return Ok(Some((
                    json!({
                        "name":suite.name,"needs":suite.needs,"status":report.status,"skip_reason":null,
                        "duration_ms":elapsed_ms(start),"log":log,"cases":null,"failed_cases":report.failed_cases
                    }),
                    false,
                )));
            }
            state.json(&request_path, &work).map_err(infra)?;
            eprintln!("suite outputs: {}", work.suite_dir.display());
            let step = LocalStep {
                wine: !work.suite.host_isolated(),
                name: work.suite.name.clone(),
                program: exe.clone(),
                args: vec![SUITE_WORKER.into(), request_path.into()],
                env: vec![],
                timeout: Duration::from_secs(work.suite.timeout_s)
                    // Let the worker complete the final Wine stop and publish deadline verdicts.
                    .saturating_add(if work.suite.name == "offline-goals" {
                        Duration::from_secs(65)
                    } else {
                        Duration::ZERO
                    }),
                failure: Status::Fail,
            };
            let outcome = job.run_step(&step, &exe).map_err(infra)?;
            let stdout = read_log(&work.suite_dir.join("stdout"))?;
            (Some(outcome), stdout)
        };
        let parsed = (work.suite.results == suite::Results::Ctest)
            .then(|| ctest::parse(&step.1))
            .flatten();
        let status = suite_status(
            step.0,
            work.suite.results != suite::Results::Ctest
                || parsed.as_ref().is_some_and(|(counts, _)| counts.failed == 0),
        );
        let path = format!("evidence/gate/{}/log.txt", work.suite.name);
        let mut log = step.1;
        log.extend(read_log(&work.suite_dir.join("stderr"))?);
        if work.suite.results == suite::Results::Ctest && parsed.is_none() && status == "fail" {
            log.extend_from_slice(b"missing or invalid rounds-ctest results\n");
        }
        state.write(format!("{run}/{path}"), &log).map_err(infra)?;
        let hash = sha256(log.as_slice()).map_err(infra)?;
        let (mut cases, mut failed_cases) = parsed.map_or((None, vec![]), |(counts, failed)| (Some(counts), failed));
        if work.suite.name == "offline-goals"
            && let Some(bytes) = optional_read(&work.suite_dir.join("offline-goals.json"))?
        {
            let report: Value = serde_json::from_slice(&bytes).map_err(infra)?;
            let goals = report["goals"]
                .as_array()
                .ok_or_else(|| infra("invalid offline goals report"))?;
            for row in goals {
                let goal = row["goal"].as_str().ok_or_else(|| infra("invalid offline goal name"))?;
                if row["status"] != "pass" {
                    failed_cases.push(format!("offline-goals::{goal}"));
                }
                let goal_path = format!("evidence/gate/offline-goals/{goal}.log");
                let log = read_log(&work.suite_dir.join(format!("{goal}.log")))?;
                state.write(format!("{run}/{goal_path}"), &log).map_err(infra)?;
                job.result_mut().evidence.push(Evidence {
                    path: goal_path,
                    sha256: sha256(log.as_slice()).map_err(infra)?,
                    bytes: log.len() as u64,
                    kind: "log".into(),
                });
            }
            cases = Some(ctest::Counts {
                total: goals.len() as u64,
                passed: (goals.len() - failed_cases.len()) as u64,
                failed: failed_cases.len() as u64,
            });
            let path = "evidence/gate/offline-goals/offline-goals.json";
            state.write(format!("{run}/{path}"), &bytes).map_err(infra)?;
            job.result_mut().evidence.push(Evidence {
                path: path.into(),
                sha256: sha256(bytes.as_slice()).map_err(infra)?,
                bytes: bytes.len() as u64,
                kind: "report".into(),
            });
        }
        job.result_mut().evidence.push(Evidence {
            path: path.clone(),
            sha256: hash.clone(),
            bytes: log.len() as u64,
            kind: "log".into(),
        });
        let mut row = json!({
            "name":work.suite.name,"needs":work.suite.needs,"status":status,"skip_reason":skip_reason,
            "duration_ms":elapsed_ms(start),"log":{"path":path,"sha256":hash},
            "cases":cases,"failed_cases":failed_cases
        });
        if let Some(key) = step_key {
            row["step_key"] = json!(key);
        }
        for name in ["src", "target", "cargo-target", "build"] {
            let path = work.suite_dir.join(name);
            if path.exists() {
                state.remove(&path).map_err(infra)?;
            }
        }
        let stop = status == "timeout" && work.suite.needs.iter().any(|need| need == "wine");
        Ok(Some((row, stop)))
    })?;
    let status = if infra_failure { Status::Infra } else { outcome(&rows) };
    block["suites"] = json!(rows);
    job.result_mut().block.insert("gate".into(), block);
    let summary = match status {
        Status::Pass => "gate passed",
        Status::Fail => "gate failed",
        _ => "gate infrastructure failure",
    };
    let doc = publish_gate(
        || job.finish(status, summary),
        cacheable,
        |status| {
            state.json(
                &pointer,
                &CachePointer {
                    tree,
                    key_text,
                    job_id,
                    status,
                },
            )
        },
    )?;
    step_cache::publish(state, &doc);
    Ok(doc)
}

fn default_suite_log(
    state: &State,
    job: &mut Job<'_>,
    run: &str,
    build_log: Option<&Path>,
    message: Option<String>,
) -> Result<Evidence, Error> {
    let evidence = &mut job.result_mut().evidence;
    if let Some(found) = build_log
        .and_then(Path::to_str)
        .and_then(|path| evidence.iter().find(|entry| entry.path == path))
        .or_else(|| evidence.iter().find(|entry| entry.path == DEFAULT_UNCHANGED_LOG))
    {
        return Ok(found.clone());
    }

    let bytes = (message.unwrap_or_else(|| "default comparison log unavailable".into()) + "\n").into_bytes();
    state
        .write(format!("{run}/{DEFAULT_UNCHANGED_LOG}"), &bytes)
        .map_err(infra)?;
    let entry = Evidence {
        path: DEFAULT_UNCHANGED_LOG.into(),
        sha256: sha256(bytes.as_slice()).map_err(infra)?,
        bytes: bytes.len() as u64,
        kind: "log".into(),
    };
    evidence.push(entry.clone());
    Ok(entry)
}

fn execute_suites(
    suites: Vec<suite::Suite>,
    mut execute: impl FnMut(&suite::Suite) -> Result<Option<(Value, bool)>, Error>,
) -> Result<(Vec<Value>, bool), Error> {
    let mut rows = Vec::new();
    let mut infra_failure = false;
    let mut suites = suites.iter();
    for suite in suites.by_ref() {
        let Some((row, stop)) = execute(suite)? else {
            // DESIGN 8.7 ends the job on a disk breach, and 16.12 F14
            // requires rows for the refused suite and every remaining suite.
            rows.push(not_run(suite));
            infra_failure = true;
            break;
        };
        infra_failure |= row["status"] == "infra";
        rows.push(row);
        if infra_failure || stop {
            break;
        }
    }
    rows.extend(suites.map(not_run));
    Ok((rows, infra_failure))
}

fn publish_gate(
    finish: impl FnOnce() -> io::Result<Document>,
    cacheable: bool,
    write_pointer: impl FnOnce(Status) -> io::Result<()>,
) -> Result<Document, Error> {
    let doc = finish().map_err(|err| error(70, err.to_string()))?;
    if cacheable && doc.status == Status::Pass {
        write_pointer(doc.status).map_err(infra)?;
    }
    Ok(doc)
}

fn run_change_trial(
    state: &State,
    job: &mut Job<'_>,
    exe: &Path,
    run: &str,
    trial: &suite::Work,
    suite: &str,
    name: &str,
) -> Result<StepOutcome, Error> {
    let request = trial.suite_dir.join("request.json");
    state.json(&request, trial).map_err(infra)?;
    eprintln!("trial outputs: {}", trial.suite_dir.display());
    let outcome = job
        .run_step(
            &LocalStep {
                wine: false,
                name: format!("{suite}/{name}"),
                program: exe.to_owned(),
                args: vec![SUITE_WORKER.into(), request.into()],
                env: vec![],
                timeout: Duration::from_secs(trial.suite.timeout_s),
                failure: Status::Fail,
            },
            exe,
        )
        .map_err(infra);
    let mut log = read_log(&trial.suite_dir.join("stdout"))?;
    log.extend(read_log(&trial.suite_dir.join("stderr"))?);
    gate_log(state, job, run, format!("evidence/gate/{suite}/{name}.log"), &log)?;
    // Remove the private checkout and build outputs before admitting the next trial.
    state.remove(trial.suite_dir.join("src")).map_err(infra)?;
    state.remove(trial.suite_dir.join("build")).map_err(infra)?;
    outcome
}

fn gate_log(state: &State, job: &mut Job<'_>, run: &str, path: String, log: &[u8]) -> Result<Value, Error> {
    state.write(format!("{run}/{path}"), log).map_err(infra)?;
    let hash = sha256(log).map_err(infra)?;
    job.result_mut().evidence.push(Evidence {
        path: path.clone(),
        sha256: hash.clone(),
        bytes: log.len() as u64,
        kind: "log".into(),
    });
    Ok(json!({"path":path,"sha256":hash}))
}

fn suite_status(outcome: Option<StepOutcome>, valid_results: bool) -> &'static str {
    match outcome {
        None => "skipped-missing",
        Some(StepOutcome::Timeout) => "timeout",
        Some(StepOutcome::DiskLimit { .. } | StepOutcome::Cancelled | StepOutcome::TreeRemoved) => "infra",
        Some(StepOutcome::Exited(exit)) if exit.success() && valid_results => "pass",
        Some(StepOutcome::Exited(exit)) if exit.code() == Some(4) => "infra",
        Some(_) => "fail",
    }
}

fn admit_suite(
    suite: &suite::Suite,
    events: &mut Vec<InfraEvent>,
    mut measure: impl FnMut(Instant) -> io::Result<Decision>,
    mut wait: impl FnMut(Duration),
) -> io::Result<Option<&'static str>> {
    let mut waits: Option<AdmissionWait> = None;
    let deadline = Instant::now() + Duration::from_secs(suite.timeout_s);
    let refusal = loop {
        let decision = match measure(deadline) {
            Err(error) if error.kind() == io::ErrorKind::TimedOut && admission_remaining(deadline).is_zero() => {
                events.push(suite_event("timeout", suite, json!("step admission deadline exceeded")));
                break Some("Timeout: step admission deadline exceeded");
            }
            outcome => outcome?,
        };
        match decision {
            Decision::Admitted(_) => break None,
            Decision::Cancelled => break Some("Cancelled"),
            Decision::DiskLimit { bytes, free_bytes } => {
                events.push(suite_event(
                    "disk-limit",
                    suite,
                    json!({"bytes":bytes,"free_bytes":free_bytes}),
                ));
                break Some("DiskLimit");
            }
            Decision::Wait(reason) => AdmissionWait::record(&mut waits, reason),
        }
        let remaining = admission_remaining(deadline);
        if remaining.is_zero() {
            events.push(suite_event("timeout", suite, json!("step admission deadline exceeded")));
            break Some("Timeout: step admission deadline exceeded");
        }
        wait(remaining.min(Duration::from_secs(30)));
    };
    if let Some(summary) = waits {
        events.push(summary.event(&suite.name)?);
    }
    Ok(refusal)
}

fn admission_remaining(deadline: Instant) -> Duration {
    #[cfg(test)]
    if let Some(count) = tests::TRIAL_ADMISSION_POLLS.with_borrow(|polls| polls.as_ref().map(|polls| polls.get())) {
        // Sampling takes two polls, and the first lock attempt takes one.
        return if count < 4 { Duration::MAX } else { Duration::ZERO };
    }
    deadline.saturating_duration_since(Instant::now())
}

fn suite_event(kind: &str, suite: &suite::Suite, detail: Value) -> InfraEvent {
    InfraEvent {
        kind: kind.into(),
        at_utc: utc_now(),
        step: suite.name.clone(),
        detail,
        evidence: None,
    }
}

pub(super) fn admit_gate<'a, S>(
    state: &'a State,
    document: impl Fn(Admission) -> Document,
    mut sample: impl FnMut() -> io::Result<S>,
    mut measure: impl FnMut(&rounds_core::job::Scheduler<'_>, S, u64) -> io::Result<(Option<&'static str>, Admission)>,
    mut wait: impl FnMut(Duration) -> io::Result<()>,
    shutdown: &dyn Fn() -> bool,
) -> Result<rounds_core::job::Job<'a>, Error> {
    let started = Instant::now();
    let mut waits: Option<AdmissionWait> = None;
    loop {
        let cpu = sample().map_err(infra)?;
        let scheduler = state
            .scheduler_while(|| {
                rounds_core::queue::check_shutdown(shutdown)?;
                Ok(Duration::MAX)
            })
            .map_err(infra)?;
        let (reason, admission) = measure(&scheduler, cpu, elapsed_ms(started)).map_err(infra)?;
        let Some(reason) = reason else {
            let mut spec = document(admission);
            if let Some(summary) = waits {
                spec.infra_events.push(summary.event("admission").map_err(infra)?);
            }
            return scheduler.create_admitted(spec).map_err(infra);
        };
        AdmissionWait::record(&mut waits, reason);
        // DESIGN 16.11 D2: wait in this process. PT-22 owns queue ordering and queue_seq.
        drop(scheduler);
        wait(Duration::from_secs(30)).map_err(infra)?;
    }
}

fn read_log(path: &Path) -> Result<Vec<u8>, Error> {
    match fs::read(path) {
        Ok(bytes) => Ok(bytes),
        Err(err) if err.kind() == io::ErrorKind::NotFound => Ok(vec![]),
        Err(err) => Err(infra(err)),
    }
}

fn not_run(suite: &suite::Suite) -> Value {
    json!({
        "name":suite.name,"needs":suite.needs,"status":"not-run","skip_reason":null,
        "duration_ms":0,"log":null,"cases":null,"failed_cases":[]
    })
}

fn cached(state: &State, path: &str, key_text: &str, tree: &str) -> Option<(Document, Vec<Vec<u8>>)> {
    let hit: CachePointer = serde_json::from_slice(&fs::read(state.path(path).ok()?).ok()?).ok()?;
    if hit.tree != tree
        || hit.key_text != key_text
        || hit.status != Status::Pass
        || rounds_core::job::job_id_kind(&hit.job_id) != Some("gate")
    {
        return None;
    }
    let run = format!("runs/{}", hit.job_id);
    let result = state.path(format!("{run}/result.json")).ok()?;
    let doc = Document::decode(&fs::read(result).ok()?).ok()?;
    if doc.job_id != hit.job_id
        || doc.inputs.tree != tree
        || doc.status != Status::Pass
        || doc.block.get("gate")?["cache"]["key_text"].as_str() != Some(key_text)
    {
        return None;
    }
    let mut files = Vec::new();
    for evidence in &doc.evidence {
        let path = state.path(format!("{run}/{}", evidence.path)).ok()?;
        let bytes = fs::read(path).ok()?;
        if bytes.len() as u64 != evidence.bytes || sha256(bytes.as_slice()).ok()? != evidence.sha256 {
            return None;
        }
        files.push(bytes);
    }
    Some((doc, files))
}

fn optional_read(path: &Path) -> Result<Option<Vec<u8>>, Error> {
    match fs::read(path) {
        Ok(bytes) => Ok(Some(bytes)),
        Err(err) if err.kind() == io::ErrorKind::NotFound => Ok(None),
        Err(err) => Err(infra(err)),
    }
}

fn elapsed_ms(start: Instant) -> u64 {
    start.elapsed().as_millis().try_into().unwrap_or(u64::MAX)
}

#[cfg(test)]
mod tests {
    use super::*;

    pub(super) fn sample_document() -> Document {
        let bytes = include_bytes!("../../../tests/fixtures/results/gate.json");
        Document::decode(bytes).unwrap()
    }

    #[test]
    fn gate_finish_failure_is_internal() {
        let result = publish_gate(
            || Err(io::Error::other("job removal refused")),
            true,
            |_| panic!("failed finish must not publish a cache pointer"),
        );
        let error = result.unwrap_err();
        assert_eq!(error.code, 70);
        assert_eq!(error.reason, "job removal refused");
    }

    #[test]
    fn in_process_gate_shutdown_interrupts_scheduler_wait() {
        let root = std::env::temp_dir().join(format!("rounds-gate-scheduler-shutdown-{}", std::process::id()));
        fs::create_dir_all(root.join("src/.git")).unwrap();
        fs::create_dir_all(root.join("tmp")).unwrap();
        let state = State::open(&root).unwrap();
        let held = state.lock("scheduler", Duration::ZERO).unwrap();
        let checks = std::cell::Cell::new(0);
        let outcome = admit_gate(
            &state,
            |_| panic!("shutdown gate created a document"),
            || Ok(()),
            |_, (), _| panic!("shutdown gate reached admission measurement"),
            |_| panic!("shutdown gate retried admission"),
            &|| {
                checks.set(checks.get() + 1);
                checks.get() >= 2
            },
        );
        assert_eq!(outcome.err().unwrap().reason, "daemon shutdown");
        drop(held);
        fs::remove_dir_all(root).unwrap();
    }

    #[test]
    fn foreground_gate_refuses_admission_during_daemon_drain() {
        let (_cleanup, state, _) = gate_fixture("daemon-drain", 1);
        let drain = rounds_core::queue::AdmissionDrain::default();
        drain.stop();
        let reply = drain.scope(|| execute(&state, &sample_document().caller, &["main".into()], true));
        assert_eq!(reply.unwrap_err().reason, "daemon shutdown");
    }

    #[test]
    fn expired_suite_admission_records_timeout() {
        let mut suite = suite::Suite::builtin("manifests");
        suite.timeout_s = 0;
        let mut events = Vec::new();
        let refusal = admit_suite(
            &suite,
            &mut events,
            |_| Err(io::Error::new(io::ErrorKind::TimedOut, "lock scheduler")),
            |_| panic!("expired admission should not retry"),
        )
        .unwrap();
        assert_eq!(refusal, Some("Timeout: step admission deadline exceeded"));
        assert_eq!(events.len(), 1);
        assert_eq!(events[0].kind, "timeout");
        assert_eq!(events[0].step, suite.name);
    }

    #[test]
    fn in_process_gate_waits_twice_without_a_queue_file() {
        let root = std::env::temp_dir().join(format!("rounds-gate-admission-{}", std::process::id()));
        fs::create_dir_all(root.join("src/.git")).unwrap();
        fs::create_dir_all(root.join("tmp")).unwrap();
        let state = State::open(&root).unwrap();
        let mut doc = sample_document();
        doc.evidence.clear();
        doc.block.get_mut("gate").unwrap()["suites"] = json!([]);
        let queue = state.path("state/queue").unwrap();
        let mut decisions = 0;
        let mut sleeps = 0;
        let job = admit_gate(
            &state,
            |admission| Document {
                admission,
                ..doc.clone()
            },
            || {
                std::thread::sleep(Duration::from_millis(2));
                Ok(())
            },
            |_, (), waited_ms| {
                let reason = [Some("disk"), Some("memory"), None][decisions];
                decisions += 1;
                Ok((
                    reason,
                    Admission {
                        waited_ms,
                        ..doc.admission.clone()
                    },
                ))
            },
            |delay| {
                assert_eq!(delay, Duration::from_secs(30));
                assert!(!queue.exists() || fs::read_dir(&queue).unwrap().next().is_none());
                sleeps += 1;
                assert!(sleeps <= 2, "gate did not admit after the two refusals");
                Ok(())
            },
            &|| false,
        );
        let job = job.unwrap_or_else(|error| panic!("{}", error.reason));
        assert_eq!(sleeps, 2);
        let pointer = state.path("state/gate/test.json").unwrap();
        let result = state.path(format!("runs/{}/result.json", doc.job_id)).unwrap();
        let finished = publish_gate(
            || {
                assert!(!pointer.exists());
                let finished = job.finish(Status::Pass, "gate passed")?;
                assert!(result.is_file());
                assert!(!pointer.exists());
                Ok(finished)
            },
            true,
            |status| {
                assert!(result.is_file(), "cache pointer must follow result.json");
                state.json(&pointer, &status)
            },
        )
        .unwrap();
        assert_eq!(finished.status, Status::Pass);
        assert!(finished.admission.waited_ms >= 6);
        assert_eq!(finished.infra_events.len(), 1);
        assert_eq!(finished.infra_events[0].kind, "admission-wait");
        assert_eq!(finished.infra_events[0].step, "admission");
        assert_wait_summary(&finished.infra_events[0]);
        assert!(pointer.is_file());
        assert!(!queue.exists() || fs::read_dir(&queue).unwrap().next().is_none());
        fs::remove_dir_all(root).unwrap();
    }

    pub(super) struct ExecuteFixture {
        pub(super) decisions: std::vec::IntoIter<Decision>,
        pub(super) wait_for_deadline: bool,
    }

    thread_local! {
        pub(super) static EXE_OVERRIDE: std::cell::RefCell<Option<PathBuf>> =
            const { std::cell::RefCell::new(None) };
        pub(super) static EXECUTE_FIXTURE: std::cell::RefCell<Option<ExecuteFixture>> =
            const { std::cell::RefCell::new(None) };
    }

    thread_local! {
        pub(super) static BEFORE_SUITES: std::cell::RefCell<Option<Box<dyn FnOnce()>>> =
            const { std::cell::RefCell::new(None) };
    }

    type TrialHook = Box<dyn FnOnce(&State) -> rounds_core::state::StateLock>;

    type TrialPolls = std::rc::Rc<std::cell::Cell<u32>>;

    thread_local! {
        pub(super) static BEFORE_TRIAL_ADMISSION: std::cell::RefCell<Option<TrialHook>> =
            const { std::cell::RefCell::new(None) };
        pub(super) static TRIAL_ADMISSION_POLLS: std::cell::RefCell<Option<TrialPolls>> =
            const { std::cell::RefCell::new(None) };
    }

    struct Cleanup(PathBuf);

    impl Drop for Cleanup {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }

    fn gate_fixture(name: &str, timeout: u64) -> (Cleanup, State, PathBuf) {
        let root = std::env::temp_dir().join(format!("rounds-gate-{name}-{}", std::process::id()));
        fs::create_dir(&root).unwrap();
        let cleanup = Cleanup(root.clone());
        let installed = root.join("installed");
        fs::create_dir_all(installed.join("config")).unwrap();
        let exe = installed.join("rounds");
        // The gate hashes this fixture executable. Worker processes are unnecessary here.
        fs::copy("/usr/bin/true", &exe).unwrap();
        fs::write(
            installed.join("MANIFEST.json"),
            r#"{"schema":"rounds.tool/1","tool_id":"fixture","commit":"2222222222222222222222222222222222222222"}"#,
        )
        .unwrap();
        fs::write(
            installed.join("config/rounds.toml"),
            "[toolchain]\n[budget]\nbuild_jobs=1\n",
        )
        .unwrap();
        fs::write(
            installed.join("config/gate.toml"),
            format!(
                r#"schema = 1
[[suite]]
name = "manifests"
needs = ["host"]
builtin = "manifests"
timeout_s = {timeout}
results = "exit"
[[suite]]
name = "script-ban"
needs = ["host"]
builtin = "script-ban"
timeout_s = {timeout}
results = "exit"
"#
            ),
        )
        .unwrap();

        let source = root.join("src");
        let mirror = root.join("tmp/mirror");
        fs::create_dir(&source).unwrap();
        fs::create_dir_all(&mirror).unwrap();
        let git = |args: &[&str]| {
            let output = std::process::Command::new("/usr/bin/git")
                .current_dir(&source)
                .env_clear()
                .env("GIT_CONFIG_NOSYSTEM", "1")
                .env("GIT_CONFIG_GLOBAL", "/dev/null")
                .args(args)
                .output()
                .unwrap();
            assert!(output.status.success(), "{}", String::from_utf8_lossy(&output.stderr));
        };
        git(&["init", "-b", "main"]);
        git(&[
            "-c",
            "user.name=Gate",
            "-c",
            "user.email=gate@example.invalid",
            "commit",
            "--allow-empty",
            "-m",
            "gate fixture",
        ]);
        git(&[
            "clone",
            "--bare",
            ".",
            mirror.join("vgpu-drivers.git").to_str().unwrap(),
        ]);

        let state = State::open(&root).unwrap();
        (cleanup, state, exe)
    }

    #[test]
    fn production_gate_shutdown_interrupts_suite_admission() {
        let (_cleanup, state, exe) = gate_fixture("suite-admission-shutdown", 1);
        fs::write(state.tmp().join("test-admission-cpu"), "5").unwrap();
        EXE_OVERRIDE.replace(Some(exe));
        EXECUTE_FIXTURE.replace(Some(ExecuteFixture {
            decisions: vec![].into_iter(),
            wait_for_deadline: false,
        }));

        let polls = std::cell::Cell::new(0);
        let (start, go) = std::sync::mpsc::channel();
        let (ready, held) = std::sync::mpsc::channel();
        let (release, done) = std::sync::mpsc::channel();
        std::thread::scope(|scope| {
            let state = &state;
            scope.spawn(move || {
                go.recv_timeout(Duration::from_secs(5)).unwrap();
                let _lock = state.lock("scheduler", Duration::ZERO).unwrap();
                ready.send(()).unwrap();
                // Hold beyond the suite deadline and let a timed-out Gate finish.
                let _ = done.recv_timeout(Duration::from_secs(2));
            });
            // Acquire the lock before the suite starts.
            BEFORE_SUITES.replace(Some(Box::new(move || {
                start.send(()).unwrap();
                held.recv().unwrap();
            })));
            let result = run_until(state, &sample_document().caller, &["main".into()], &|| {
                // Before the lock is held, the hook is still installed.
                if BEFORE_SUITES.with_borrow(Option::is_some) {
                    return false;
                }
                let count = polls.get() + 1;
                polls.set(count);
                // The first three polls bracket sampling and precede the first
                // lock attempt. Raise shutdown on the first retry.
                count >= 4
            });
            let _ = release.send(());
            let failure = match result {
                Err(failure) => failure,
                Ok(doc) => panic!("shutdown published {:?} with events {:?}", doc.status, doc.infra_events),
            };
            assert_eq!(failure.reason, "daemon shutdown");
            for path in ["state/gate", "state/queue"] {
                assert!(state.path(path).unwrap().read_dir().map_or_else(
                    |error| error.kind() == io::ErrorKind::NotFound,
                    |mut entries| entries.next().is_none()
                ));
            }
            for entry in state.path("runs").unwrap().read_dir().unwrap() {
                assert!(!entry.unwrap().path().join("result.json").exists());
            }
        });
        EXECUTE_FIXTURE.take();
        EXE_OVERRIDE.take();
    }

    #[test]
    fn production_gate_retains_refused_suites_and_admission_events() {
        let (_cleanup, state, exe) = gate_fixture("refusal", 1);
        for (refusal, expected_event) in [
            (
                Some(Decision::DiskLimit {
                    bytes: 42,
                    free_bytes: 17,
                }),
                Some(("disk-limit", json!({"bytes":42,"free_bytes":17}))),
            ),
            (Some(Decision::Cancelled), None),
            (None, Some(("timeout", json!("step admission deadline exceeded")))),
        ] {
            let wait_for_deadline = refusal.is_none();
            EXE_OVERRIDE.replace(Some(exe.clone()));
            EXECUTE_FIXTURE.replace(Some(ExecuteFixture {
                decisions: vec![Decision::Wait("memory"), refusal.unwrap_or(Decision::Wait("memory"))].into_iter(),
                wait_for_deadline,
            }));
            let result = execute(
                &state,
                &sample_document().caller,
                &["main".into(), "--no-cache".into()],
                true,
            );
            EXECUTE_FIXTURE.take();
            EXE_OVERRIDE.take();
            let (output, exit) = result.unwrap_or_else(|error| panic!("{}", error.reason));
            let doc = Document::decode(output.as_bytes()).unwrap();
            assert_eq!(exit, 4);
            assert_eq!(doc.status, Status::Infra);
            let suites = doc.block["gate"]["suites"].as_array().unwrap();
            assert_eq!(suites.len(), 2);
            for (row, name) in suites.iter().zip(["manifests", "script-ban"]) {
                assert_eq!(row["name"], name);
                assert_eq!(row["status"], "not-run");
                assert!(row["log"].is_null());
                assert!(doc.timings.steps.iter().all(|step| step.name != name));
            }
            let events = &doc.infra_events;
            assert_eq!(events.len(), 1 + usize::from(expected_event.is_some()));
            assert!(events.iter().all(|event| event.step == "manifests"));
            let wait = events.last().unwrap();
            assert_eq!(wait.kind, "admission-wait");
            assert_eq!(wait.detail["count"], if wait_for_deadline { 2 } else { 1 });
            assert_eq!(wait.detail["last_reason"], "memory");
            if let Some((kind, detail)) = expected_event {
                assert_eq!(events[0].kind, kind);
                assert_eq!(events[0].detail, detail);
            }
        }
    }

    #[test]
    fn disk_limited_running_suite_is_infra() {
        assert_eq!(
            suite_status(
                Some(StepOutcome::DiskLimit {
                    bytes: 42,
                    free_bytes: 0
                }),
                true
            ),
            "infra"
        );
    }

    #[test]
    fn disk_admission_retains_the_stopped_suite() {
        let suites = ["manifests", "inventory-live", "migration-ledger"]
            .map(suite::Suite::builtin)
            .to_vec();
        let mut events = vec![];
        let (rows, infra) = execute_suites(suites, |suite| match suite.name.as_str() {
            "manifests" => Ok(Some((json!({"name":suite.name,"status":"pass"}), false))),
            "inventory-live" => {
                let refusal = admit_suite(
                    suite,
                    &mut events,
                    |_| {
                        Ok(Decision::DiskLimit {
                            bytes: 42,
                            free_bytes: 0,
                        })
                    },
                    |_| panic!("disk refusal must stop the gate"),
                )
                .map_err(infra)?;
                assert_eq!(refusal, Some("DiskLimit"));
                Ok(None)
            }
            _ => panic!("a suite started after the disk refusal"),
        })
        .unwrap_or_else(|error| panic!("{}", error.reason));
        assert!(infra);
        assert_eq!(rows.len(), 3);
        assert_eq!(rows[0]["status"], "pass");
        assert_eq!(rows[1], not_run(&suite::Suite::builtin("inventory-live")));
        assert_eq!(rows[2], not_run(&suite::Suite::builtin("migration-ledger")));
        assert_eq!(events.len(), 1);
        assert_eq!(events[0].kind, "disk-limit");
    }

    #[test]
    fn trial_admission_refusal_names_the_reason() {
        let mut suite = suite::Suite::builtin("c-tests");
        suite.timeout_s = 0;
        for (decision, expected, kinds) in [
            (
                Decision::DiskLimit {
                    bytes: 42,
                    free_bytes: 0,
                },
                "DiskLimit",
                &["disk-limit"][..],
            ),
            (Decision::Cancelled, "Cancelled", &[]),
            (
                Decision::Wait("memory"),
                "Timeout: step admission deadline exceeded",
                &["timeout", "admission-wait"],
            ),
        ] {
            let mut decision = Some(decision);
            let mut events = Vec::new();
            let refusal = admit_suite(
                &suite,
                &mut events,
                |_| Ok(decision.take().expect("single admission decision")),
                |_| panic!("a refused trial must not wait"),
            )
            .unwrap();
            assert_eq!(refusal, Some(expected));
            assert_eq!(
                events.iter().map(|event| event.kind.as_str()).collect::<Vec<_>>(),
                kinds
            );
        }
    }

    fn assert_wait_summary(event: &InfraEvent) {
        let detail = event.detail.as_object().unwrap();
        assert_eq!(detail.len(), 4);
        assert_eq!(detail["count"], 2);
        assert_eq!(detail["last_reason"], "memory");
        let first = detail["first_utc"].as_str().unwrap();
        let last = detail["last_utc"].as_str().unwrap();
        assert!(first <= last);
    }

    #[test]
    fn suite_waits_are_summarized_once() {
        let mut decisions = [
            Decision::Wait("cpu"),
            Decision::Wait("memory"),
            Decision::Admitted(sample_document().admission),
        ]
        .into_iter();
        let mut suite = suite::Suite::builtin("manifests");
        suite.timeout_s = 120;
        let mut events = Vec::new();
        assert!(
            admit_suite(
                &suite,
                &mut events,
                |_| Ok(decisions.next().expect("bounded decisions")),
                |delay| assert_eq!(delay, Duration::from_secs(30)),
            )
            .unwrap()
            .is_none()
        );
        assert_eq!(events.len(), 1);
        assert_eq!(events[0].kind, "admission-wait");
        assert_eq!(events[0].step, "manifests");
        assert_wait_summary(&events[0]);
    }

    #[test]
    fn key_distinguishes_base_and_card() {
        let tool = Tool {
            tool_id: "tool".into(),
            commit: "commit".into(),
            binary_sha256: "binary".into(),
            rust_toolchain: "rust".into(),
        };
        let original = key_text("tree", Some("base"), Some(454), &tool, "driver");
        assert!(original.ends_with("base base\ncard 454\n"));
        assert_ne!(original, key_text("tree", Some("other"), Some(454), &tool, "driver"));
        assert_ne!(original, key_text("tree", Some("base"), Some(455), &tool, "driver"));
    }

    #[test]
    fn both_toolchain_digests_are_part_of_the_key() {
        let mut tool = Tool {
            tool_id: "tool".into(),
            commit: "commit".into(),
            binary_sha256: "binary".into(),
            rust_toolchain: "rust1".into(),
        };
        let original = key_text("tree", None, None, &tool, "driver1");
        assert_ne!(original, key_text("tree", None, None, &tool, "driver2"));
        tool.rust_toolchain = "rust2".into();
        assert_ne!(original, key_text("tree", None, None, &tool, "driver1"));
    }
}
