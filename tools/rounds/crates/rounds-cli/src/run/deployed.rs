use crate::local::{error, json_output};
use rounds_core::artifact::Artifact;
use rounds_core::build;
use rounds_core::job::Job;
use rounds_core::queue::{self, SlotBackend};
use rounds_core::result::{Caller, Document, Inputs, Pending, Status, Tool, job_id_kind};
use rounds_core::run::{self, Backend, Child, Dispatcher, Lifecycle, Package, Plan, PulledEvidence, Selection};
use rounds_core::runner_client::Client;
use rounds_core::state::{State, invalid, utc_now};
use rounds_core::toolchain::Verified;
use rounds_core::work::Error;
use serde::Deserialize;
use serde_json::{Value, json};
use std::collections::{BTreeMap, BTreeSet};
use std::fs::{self, File};
use std::io::{self, Read};
use std::path::PathBuf;
use std::time::{Duration, Instant};

pub(super) mod batch;
pub(crate) mod boot;
pub(crate) mod host;
use host::CallBudget;
#[cfg(target_os = "linux")]
pub(crate) use host::Edi;
#[cfg(test)]
pub(crate) use host::{mutate_child_with, request_input, stop_fault};
pub(crate) mod managed;
mod prepare;
#[cfg(test)]
pub(crate) use prepare::child as prepare_child_replay;

#[derive(Deserialize)]
struct Settings {
    edi: host::Edi,
    toolchain: Toolchain,
    budget: Budget,
}

#[derive(Deserialize)]
struct Toolchain {
    driver: String,
}

#[derive(Deserialize)]
struct Budget {
    build_jobs: u32,
}

#[derive(Deserialize)]
struct Identity {
    schema: String,
    tool_id: String,
    commit: String,
}

pub(crate) struct Deployment<'a> {
    state: &'a State,
    binary: PathBuf,
    settings: Settings,
    tool: Tool,
}

impl<'a> Deployment<'a> {
    pub(crate) fn load(state: &'a State) -> Result<Self, Error> {
        let binary = Self::installed_binary(state)?;
        let directory = binary.parent().ok_or_else(|| error(70, "binary has no parent"))?;
        let settings: Settings = toml::from_str(&fs::read_to_string(directory.join("config/rounds.toml"))?)
            .map_err(|err| error(2, format!("invalid installed rounds.toml: {err}")))?;
        build::artifact_lock(&settings.toolchain.driver).map_err(|err| error(2, err.to_string()))?;
        settings.edi.validate()?;
        if !(1..=4).contains(&settings.budget.build_jobs) {
            return Err(error(2, "invalid build_jobs"));
        }
        let identity: Identity = serde_json::from_slice(&fs::read(directory.join("MANIFEST.json"))?)
            .map_err(|err| error(2, format!("invalid installed MANIFEST.json: {err}")))?;
        if identity.schema != "rounds.tool/1" {
            return Err(error(2, "invalid installed tool manifest schema"));
        }
        let tool = Tool {
            tool_id: identity.tool_id,
            commit: identity.commit,
            binary_sha256: rounds_core::sha256_file(&binary)?,
            rust_toolchain: Verified::open(&state.path("toolchain")?, crate::gate::RUST)
                .map_err(|err| error(2, format!("cannot verify Rust toolchain: {err}")))?
                .digest()
                .to_owned(),
        };
        Ok(Self {
            state,
            binary,
            settings,
            tool,
        })
    }
    fn installed_binary(state: &State) -> Result<PathBuf, Error> {
        let binary = std::env::current_exe()?.canonicalize()?;
        require_installed_root(state, &binary)?;
        Ok(binary)
    }

    fn load_edi(state: &State) -> Result<host::Edi, Error> {
        #[derive(Deserialize)]
        struct HostSettings {
            edi: host::Edi,
        }

        let binary = Self::installed_binary(state)?;
        let config = fs::read_to_string(binary.with_file_name("config").join("rounds.toml"))?;
        let settings: HostSettings =
            toml::from_str(&config).map_err(|err| error(2, format!("invalid installed rounds.toml: {err}")))?;
        settings.edi.validate()?;
        Ok(settings.edi)
    }
}

pub(crate) fn register_paint_recovery(
    registry: rounds_core::recovery::Registry,
    root: PathBuf,
) -> rounds_core::recovery::Registry {
    registry.with_paint_reconnect(Box::new(move |attempt| {
        // SlotLeaseRecovery holds the slot lock and verifies the journal's job
        // lease. The relay hello must still identify the same runner boot and console.
        let runner = rounds_core::paint::WireRunner::reconnect(attempt, |slot, tool, remaining| {
            let started = std::time::Instant::now();
            let state = State::open(&root)?;
            let deployment = Deployment::load(&state).map_err(|error| io::Error::other(error.reason))?;
            let remaining_start = started.elapsed();
            let remaining = remaining.saturating_sub(remaining_start);
            if remaining.is_zero() {
                return Err(io::Error::from(io::ErrorKind::TimedOut));
            }
            let status = deployment
                .settings
                .edi
                .request(&["child", "status", slot], &[], remaining)?;
            if status.exit != 0 || status.data["slot"] != slot || status.data["child"]["id"] != attempt.custody.child {
                return Err(invalid("paint managed child changed"));
            }
            let remaining = remaining.saturating_sub(started.elapsed().saturating_sub(remaining_start));
            if remaining.is_zero() {
                return Err(io::Error::from(io::ErrorKind::TimedOut));
            }
            let client = host::connect(&deployment.settings.edi, slot, tool, remaining)?;
            let child = status.data["child"]["id"]
                .as_str()
                .ok_or_else(|| invalid("missing paint child ID"))?;
            Ok((client, child.to_owned()))
        })?;
        Ok(Box::new(runner))
    }))
}

fn require_installed_root(state: &State, binary: &std::path::Path) -> Result<(), Error> {
    let installed_root =
        crate::local::installed_root(binary).ok_or_else(|| error(2, "run requires the installed tool"))?;
    if !crate::local::same_root(installed_root, state.tmp().parent().unwrap())? {
        return Err(error(2, "guest commands are refused in a rehearsal root"));
    }
    Ok(())
}

pub(crate) fn quarantine_release_child(state: &State, caller: &Caller, slot: &str, reason: &str) -> Result<(), Error> {
    let edi = Deployment::load_edi(state)?;
    queue::quarantine_release(state, caller, slot, reason, |slot, released_utc, fingerprint| {
        release_child_with(slot, released_utc, |slot, action, release, timeout| {
            edi.release_child(slot, action, release, fingerprint, timeout)
        })
    })
    .map_err(crate::serve::queue_error)
}

pub(crate) fn release_child_with(
    slot: &str,
    released_utc: &str,
    send: impl FnOnce(&str, &str, &str, Duration) -> io::Result<rounds_core::base::build::HostReply>,
) -> io::Result<String> {
    let reply = send(slot, "release", released_utc, Duration::from_secs(120))?;
    if reply.exit != 0 {
        return Err(io::Error::other(format!("host child release failed: {reply:?}")));
    }
    reply.data["edi_fingerprint"]
        .as_str()
        .map(str::to_owned)
        .ok_or_else(|| invalid("missing post-release Edi fingerprint"))
}

pub(crate) fn runner_check_journal(since: &str) -> io::Result<Option<Box<dyn rounds_core::host::xid::Feed>>> {
    host::Journal::open(host::Edi::runner_check(), since).map(Some)
}

fn job_id(kind: &str) -> io::Result<String> {
    let now = utc_now().replace(['-', ':'], "");
    let mut nonce = [0; 4];
    File::open("/dev/urandom")?.read_exact(&mut nonce)?;
    Ok(format!("{kind}-{}Z-{:08x}", &now[..15], u32::from_be_bytes(nonce)))
}

pub(super) fn execute(
    state: &State,
    caller: &Caller,
    reference: &str,
    values: &BTreeMap<&str, &str>,
    flags: &BTreeSet<&str>,
    json: bool,
    context: &mut super::super::serve::DispatchContext<'_>,
) -> Result<(String, u8), Error> {
    let deployment = Deployment::load(state)?;
    let (repo, tree, commit) = build::resolve_source(state, reference)?;
    let queue_ref = if rounds_core::work::valid_queue_ref(reference) {
        let listing = rounds_core::handoff::list(state, None, true)?;
        Some(
            listing
                .refs
                .into_iter()
                .find(|row| {
                    row.record.reference == reference
                        && row.record.tree == tree
                        && Some(&row.record.commit) == commit.as_ref()
                })
                .ok_or_else(|| error(2, "queue ref no longer matches the resolved tree"))?
                .record,
        )
    } else {
        None
    };
    let base = if let Some(entry) = &queue_ref {
        crate::migration::resolve(&repo, &entry.base_commit)?
    } else if let Some(parent) = commit
        .as_ref()
        .and_then(|commit| crate::migration::resolve(&repo, &format!("{commit}^")).ok())
    {
        parent
    } else {
        rounds_core::work::mirror_main_tree(state)?.ok_or_else(|| error(2, "mirror main tree is unavailable"))?
    };
    let card = values
        .get("--card")
        .and_then(|card| rounds_core::work::parse_card(card));
    let selection = match card {
        Some(card) => Selection::Card(card),
        None => Selection::Tests(values["--tests"]),
    };
    let no_wait = flags.contains("--no-wait");
    let priority = values.get("--priority").and_then(|text| text.parse().ok());
    let plans = run::plans_from_tree(
        state,
        &repo,
        &tree,
        selection,
        values.get("--profile").copied(),
        flags.contains("--cold"),
    )?;
    let request = RunRequest {
        deployment: &deployment,
        caller,
        reference,
        tree: &tree,
        commit: commit.as_deref(),
        base: &base,
        card,
        no_wait,
        priority,
        values,
        flags,
    };
    let jobs = plans
        .iter()
        .map(|(profile, plan)| Ok((plan, request.pending(profile, plan)?)))
        .collect::<Result<Vec<_>, Error>>()?;
    for (plan, spec) in &jobs {
        Dispatcher {
            state,
            backend: &deployment,
            plan,
        }
        .preflight(spec)?;
    }
    let mut results = Vec::new();
    for (plan, spec) in jobs {
        let result = if no_wait {
            queue::submit_background(state, spec, priority).map_err(super::super::serve::queue_error)?
        } else {
            let dispatcher = Dispatcher {
                state,
                backend: &deployment,
                plan,
            };
            serde_json::to_value(
                queue::run_local_observed(state, &dispatcher, spec, priority, &|admitted| {
                    context.progress(admitted)
                })
                .map_err(super::super::serve::queue_error)?,
            )
            .map_err(io::Error::other)?
        };
        record_job_ids(std::slice::from_ref(&result), &mut context.job_ids);
        results.push(result);
    }
    output(results, json)
}

struct RunRequest<'a> {
    deployment: &'a Deployment<'a>,
    caller: &'a Caller,
    reference: &'a str,
    tree: &'a str,
    commit: Option<&'a str>,
    base: &'a str,
    card: Option<u32>,
    no_wait: bool,
    priority: Option<u8>,
    values: &'a BTreeMap<&'a str, &'a str>,
    flags: &'a BTreeSet<&'a str>,
}

impl RunRequest<'_> {
    fn pending(&self, profile: &str, plan: &Plan) -> Result<Pending, Error> {
        let mut spec = Pending {
            schema: "rounds.result/1".into(),
            kind: "run".into(),
            job_id: job_id("run")?,
            created_utc: utc_now(),
            caller: self.caller.clone(),
            tool: self.deployment.tool.clone(),
            request: json!({"tree": self.reference, "tests":plan.tests(), "card":self.card,
                "profile":profile, "cold":plan.cold, "slot":self.values.get("--slot"),
                "no_post":self.flags.contains("--no-post"), "no_wait":self.no_wait, "priority":self.priority}),
            inputs: Inputs {
                tree: self.tree.into(),
                commit: self.commit.map(str::to_owned),
                base_tree: Some(self.base.into()),
                profile: Some(profile.into()),
                toolchain: self.deployment.settings.toolchain.driver.clone(),
            },
            admission: None,
        };
        let request = spec.request.as_object_mut().unwrap();
        if request["slot"].is_null() {
            request.remove("slot");
        }
        let (key, _) = build::key(self.tree, &plan.profile, &spec.inputs.toolchain);
        if build::published(self.deployment.state, &key)?.is_some() {
            request.insert("artifact_key".into(), json!(key));
        }
        Ok(spec)
    }
}

fn record_job_ids(results: &[Value], job_ids: &mut Vec<String>) {
    job_ids.extend(
        results
            .iter()
            .filter_map(|result| result["job_id"].as_str().map(str::to_owned)),
    );
}

fn output(mut results: Vec<Value>, json: bool) -> Result<(String, u8), Error> {
    let code = |result: &Value| result["exit_code"].as_u64().unwrap_or(0) as u8;
    let exit_code = results
        .iter()
        .map(code)
        .max_by_key(|code| match code {
            // §6.1 ranks an invalid verdict above an infrastructure failure.
            3 => 4,
            4 => 3,
            other => *other,
        })
        .unwrap_or(0);
    if results.len() == 1 {
        let result = results.pop().unwrap();
        if !json {
            let summary = result["summary"].as_str().map_or_else(
                || format!("{} queued", result["job_id"].as_str().unwrap_or_default()),
                str::to_owned,
            );
            return Ok((format!("{summary}\n"), exit_code));
        }
        Ok((json_output(&result)?, exit_code))
    } else {
        Ok((
            json_output(&json!({"schema":"rounds.result-list/1", "exit_code":exit_code, "results":results}))?,
            exit_code,
        ))
    }
}

/// Load the installed configuration when dispatching a run, so serve can
/// continue handling queue inspection and recovery before custody is taken.
pub(crate) struct DaemonBackend<'a> {
    pub state: &'a State,
    pub build: Option<&'a crate::local::BuildSettings>,
    pub gate_jobs: u32,
}

impl SlotBackend for DaemonBackend<'_> {
    fn journal(&self, since: &str) -> io::Result<Option<Box<dyn rounds_core::host::xid::Feed>>> {
        let deployment = Deployment::load(self.state).map_err(|error| io::Error::other(error.reason))?;
        Backend::journal(&deployment, since)
    }

    fn slots(&self) -> &[&str] {
        &rounds_core::host::SLOTS[1..]
    }

    fn post_run_result(&self, result: &rounds_core::result::Document) -> io::Result<()> {
        super::super::result::post_run(self.state, result)
    }

    fn after_background_run(&self, result: &Document, shutdown: &dyn Fn() -> bool) {
        if let Err(error) = batch::resume(self.state, result, shutdown) {
            eprintln!("{}: batch continuation: {}", result.job_id, error.reason);
        }
    }

    fn supports(&self, kind: &str) -> bool {
        matches!(kind, "run" | "base" | "child" | "gate") || (kind == "build" && self.build.is_some())
    }

    fn planned(&self, kind: &str) -> rounds_core::result::Bounds {
        match kind {
            "gate" => rounds_core::result::Bounds {
                cpus: self.gate_jobs,
                mem_gib: 4,
            },
            "build" => rounds_core::result::Bounds {
                cpus: self.build.expect("configured build backend").jobs(),
                mem_gib: 8,
            },
            _ => rounds_core::result::Bounds { cpus: 0, mem_gib: 0 },
        }
    }

    fn execute_gate(&self, job: Job<'_>) -> io::Result<Document> {
        crate::gate::queued(self.state, job)
    }

    fn execute(&self, slots: &[queue::LeasedSlot], job: &mut Job<'_>) -> io::Result<(Status, String)> {
        if job.result_mut().kind == "build" {
            let settings = self.build.ok_or_else(|| invalid("missing build configuration"))?;
            return build::execute_scheduled(self.state, &settings.config(), job);
        }
        let deployment = Deployment::load(self.state).map_err(|err| io::Error::other(err.reason))?;
        let spec = job.result_mut();
        if spec.tool.tool_id != deployment.tool.tool_id
            || spec.tool.binary_sha256 != deployment.tool.binary_sha256
            || spec.tool.rust_toolchain != deployment.tool.rust_toolchain
            || spec.inputs.toolchain != deployment.settings.toolchain.driver
        {
            return Err(invalid("queued job was submitted under a different tool or toolchain"));
        }
        SlotBackend::execute(&deployment, slots, job)
    }

    fn run(&self, slot: &str, reset: bool, job: &mut Job<'_>) -> io::Result<(Status, String)> {
        let deployment = Deployment::load(self.state).map_err(|err| io::Error::other(err.reason))?;
        let spec = job.result_mut();
        if spec.tool.tool_id != deployment.tool.tool_id
            || spec.tool.binary_sha256 != deployment.tool.binary_sha256
            || spec.tool.rust_toolchain != deployment.tool.rust_toolchain
            || spec.inputs.toolchain != deployment.settings.toolchain.driver
        {
            return Err(invalid("queued run was submitted under a different tool or toolchain"));
        }
        deployment.run(slot, reset, job)
    }
}

impl SlotBackend for Deployment<'_> {
    fn journal(&self, since: &str) -> io::Result<Option<Box<dyn rounds_core::host::xid::Feed>>> {
        Backend::journal(self, since)
    }

    fn slots(&self) -> &[&str] {
        Backend::slots(self)
    }

    fn post_run_result(&self, result: &rounds_core::result::Document) -> io::Result<()> {
        super::super::result::post_run(self.state, result)
    }

    fn supports(&self, kind: &str) -> bool {
        matches!(kind, "run" | "base" | "child")
    }

    fn execute(&self, slots: &[queue::LeasedSlot], job: &mut Job<'_>) -> io::Result<(Status, String)> {
        let result = job.result_mut();
        match result.kind.as_str() {
            "base" => self.execute_base(slots, job),
            "child" if result.request["action"] == "define" => self.execute_define(slots, job),
            "child" => self.execute_child(slots, job),
            _ => {
                let [slot] = slots else {
                    return Err(invalid("run requires one slot"));
                };
                SlotBackend::run(self, &slot.slot, slot.reset, job)
            }
        }
    }

    fn run(&self, slot: &str, reset: bool, job: &mut Job<'_>) -> io::Result<(Status, String)> {
        let spec = Pending::from(&*job.result_mut());
        let tests = spec.request["tests"]
            .as_array()
            .ok_or_else(|| invalid("missing run tests"))?;
        let names = tests
            .iter()
            .map(|test| test.as_str().ok_or_else(|| invalid("invalid run test")))
            .collect::<io::Result<Vec<_>>>()?
            .join(",");
        let repo = self.state.path("mirror/vgpu-drivers.git")?;
        let profile = spec
            .inputs
            .profile
            .as_deref()
            .ok_or_else(|| invalid("missing run profile"))?;
        let cold = spec.request["cold"]
            .as_bool()
            .ok_or_else(|| invalid("missing cold policy"))?;
        let mut plans = run::plans_from_tree(
            self.state,
            &repo,
            &spec.inputs.tree,
            Selection::Tests(&names),
            Some(profile),
            cold,
        )
        .map_err(|err| invalid(err.reason))?;
        let plan = plans
            .remove(profile)
            .ok_or_else(|| invalid("missing resolved run plan"))?;
        Dispatcher {
            state: self.state,
            backend: self,
            plan: &plan,
        }
        .run(slot, reset, job)
    }
}

impl Backend for Deployment<'_> {
    type Transport = host::Relay;

    fn post_result(&self, result: &rounds_core::result::Document) -> io::Result<()> {
        self.post_run_result(result)
    }

    fn journal(&self, since: &str) -> io::Result<Option<Box<dyn rounds_core::host::xid::Feed>>> {
        host::Journal::open(self.settings.edi.clone(), since).map(Some)
    }

    fn slots(&self) -> &[&str] {
        &rounds_core::host::SLOTS[1..]
    }

    fn gate_passed(&self, spec: &Pending) -> io::Result<bool> {
        let runs = self.state.path("runs")?;
        let entries = match fs::read_dir(runs) {
            Ok(entries) => entries,
            Err(err) if err.kind() == io::ErrorKind::NotFound => return Ok(false),
            Err(err) => return Err(err),
        };
        for entry in entries {
            let entry = entry?;
            let id = entry.file_name();
            if id.to_str().and_then(job_id_kind) != Some("gate") {
                continue;
            }
            let path = self.state.path(entry.path().join("result.json"))?;
            let Ok(bytes) = fs::read(path) else { continue };
            let Ok(doc) = Document::decode(&bytes) else { continue };
            if Some(doc.job_id.as_str()) == id.to_str()
                && doc.kind == "gate"
                && doc.status == Status::Pass
                && doc.inputs.tree == spec.inputs.tree
                && doc.inputs.toolchain == spec.inputs.toolchain
                && doc.tool.tool_id == spec.tool.tool_id
                && doc.tool.binary_sha256 == spec.tool.binary_sha256
                && doc.tool.rust_toolchain == spec.tool.rust_toolchain
                && doc.request["suite"].as_array().is_some_and(Vec::is_empty)
            {
                return Ok(true);
            }
        }
        Ok(false)
    }

    fn artifact(&self, job: &mut Job<'_>, plan: &Plan, _: Duration) -> io::Result<Package> {
        let spec = Pending::from(&*job.result_mut());
        let (key, _) = build::key(&spec.inputs.tree, &plan.profile, &spec.inputs.toolchain);
        let pin = spec.request["artifact_key"].as_str();
        let directory = match build::published(self.state, pin.unwrap_or(&key))? {
            Some(directory) => directory,
            None if pin.is_some() => return Err(invalid("pinned artifact disappeared")),
            None => {
                let built = build::execute(
                    self.state,
                    &spec.caller,
                    &build::Config {
                        rounds: &self.binary,
                        digest: &spec.inputs.toolchain,
                        jobs: self.settings.budget.build_jobs,
                        tool: spec.tool,
                    },
                    &build::Request {
                        compare: None,
                        tree: &spec.inputs.tree,
                        profile: plan.profile.name(),
                        verify_repro: false,
                        no_wait: false,
                    },
                )
                .map_err(|err| io::Error::other(err.reason))?;
                if built.status != Status::Pass {
                    return Err(io::Error::other(built.summary));
                }
                build::published(self.state, &key)?.ok_or_else(|| invalid("build did not publish the artifact"))?
            }
        };
        let artifact: Artifact = serde_json::from_reader(File::open(directory.join("manifest.json"))?)?;
        if artifact.key != pin.unwrap_or(&key) {
            return Err(invalid("artifact manifest identity mismatch"));
        }
        Ok(Package {
            artifact,
            directory,
            guest_directory: String::new(),
            test_paths: BTreeMap::new(),
        })
    }

    fn prepare(&self, slot: &str, job: &mut Job<'_>, artifact: Option<&str>, timeout: Duration) -> io::Result<Child> {
        let edi = &self.settings.edi;
        prepare::child(slot, artifact, timeout, |args, budget| match budget {
            CallBudget::Until(deadline) => {
                job.catch_up_host_journal_until(Some(deadline))?;
                let release = job.audit_slot_reset(slot)?;
                let reply = edi.reset_child_until(self.state, slot, release.as_deref(), deadline)?;
                if reply.exit == 0 {
                    job.record_slot_reset(slot);
                }
                Ok(reply)
            }
            CallBudget::Fixed(timeout) if args == ["base", "list"] => edi.request(args, &[], timeout),
            CallBudget::Fixed(timeout) => {
                job.catch_up_host_journal()?;
                if job.cancellation_requested()? || job.host_interruption_requested()? {
                    return Err(io::Error::other("child preparation interrupted"));
                }
                edi.child_request(self.state, slot, args, timeout)
            }
        })
    }

    fn start_prepared(&self, slot: &str, job: &mut Job<'_>, _: Duration) -> io::Result<(Status, String)> {
        let edi = &self.settings.edi;
        let since = job.slot_journal_since(slot).to_owned();
        let lease = queue::LeasedSlot {
            slot: slot.into(),
            reset: false,
        };
        let outcome = boot::start_leased(
            self.state,
            &mut |args, timeout| match args {
                ["child", "stop", slot, modes @ ..] => {
                    edi.stop_request(self.state, slot, &since, modes.first().copied(), timeout)
                }
                ["child", ..] => edi.child_request(self.state, slot, args, timeout),
                _ => edi.request(args, &[], timeout),
            },
            &lease,
            job,
        )?;
        job.result_mut().block.remove("child");
        Ok(outcome)
    }

    fn observe_prepared(&self, child: &mut Child, runner: &mut Client<Self::Transport>) -> io::Result<()> {
        let adapters = runner
            .call("adapters", json!({}), 30_000, Default::default(), |_| Ok(()))?
            .map_err(|refusal| io::Error::other(refusal.message))?;
        child.instance_id = crate::runner_check::nvidia_instance(&adapters)?.to_owned();
        Ok(())
    }

    fn verified_browsers(&self, child: &Child, timeout: Duration) -> io::Result<rounds_core::base::Browsers> {
        if !child.base_recorded || timeout.is_zero() {
            return Err(invalid(
                "browser pins require a recorded leased base and remaining budget",
            ));
        }
        let reply = self
            .settings
            .edi
            .request(&["base", "list"], &[], timeout.min(Duration::from_secs(120)))?;
        if reply.exit != 0 {
            return Err(io::Error::other("cannot read recorded base browser pins"));
        }
        let base = crate::runner_check::recorded_base(&reply.data, &child.base_id)?;
        match base.pointer("/components/browsers") {
            Some(browsers) => Ok(serde_json::from_value(browsers.clone())?),
            None => Ok(rounds_core::base::Browsers::default()),
        }
    }

    fn create_snapshot(&self, slot: &str, key: &str, timeout: Duration) -> io::Result<()> {
        let reply = self
            .settings
            .edi
            .child_request(self.state, slot, &["snapshot", "create", slot, key], timeout)?;
        if reply.exit != 0 || reply.data["found"] != true {
            return Err(io::Error::other(
                reply
                    .refused_reason
                    .or(reply.error)
                    .unwrap_or_else(|| reply.data.to_string()),
            ));
        }
        Ok(())
    }

    fn stage_media(&self, slot: &str, package: &Package, timeout: Duration) -> io::Result<String> {
        self.settings.edi.stage_media(self.state, slot, package, timeout)
    }

    fn lifecycle(&self, slot: &str, action: Lifecycle<'_>, timeout: Duration) -> io::Result<()> {
        self.settings.edi.lifecycle(self.state, slot, action, timeout)
    }

    fn start_in_job(&self, slot: &str, job: &mut Job<'_>, step: &str, deadline: Instant) -> io::Result<()> {
        boot::start_in_job(
            self.state,
            &mut |args, remaining| self.settings.edi.child_request(self.state, slot, args, remaining),
            job,
            step,
            slot,
            deadline,
        )
    }

    fn stop(
        &self,
        slot: &str,
        since: &str,
        timeout: Duration,
    ) -> io::Result<Option<rounds_core::host::xid::StopFault>> {
        self.settings.edi.stop(self.state, slot, since, timeout)
    }

    fn connect(&self, slot: &str, tool_id: &str, timeout: Duration) -> io::Result<Client<Self::Transport>> {
        host::connect(&self.settings.edi, slot, tool_id, timeout)
    }

    fn pull_guest_evidence(
        &self,
        runner: &mut Client<Self::Transport>,
        timeout: Duration,
    ) -> io::Result<Vec<PulledEvidence>> {
        prepare::pull_evidence(timeout, |call, deadline, payload| {
            runner.call_bounded(
                call.op,
                call.args,
                call.timeout_ms,
                deadline,
                rounds_core::runner_client::Transfers {
                    payload: Some(payload),
                    ..Default::default()
                },
            )
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn result_list_preserves_members_and_returns_worst_exit() {
        let pass = json!({"schema":"rounds.result/1", "exit_code":0, "inputs":{"profile":"default"}});
        let invalid = json!({"schema":"rounds.result/1", "exit_code":3, "inputs":{"profile":"trace"}});
        let infra = json!({"schema":"rounds.result/1", "exit_code":4, "inputs":{"profile":"infra"}});
        let (text, code) = output(vec![pass.clone(), invalid.clone(), infra.clone()], true).unwrap();
        assert_eq!(code, 3);
        assert_eq!(
            serde_json::from_str::<Value>(&text).unwrap(),
            json!({"schema":"rounds.result-list/1","exit_code":3,"results":[pass,invalid,infra]})
        );
        let (text, code) = output(vec![pass.clone()], true).unwrap();
        assert_eq!(code, 0);
        assert_eq!(serde_json::from_str::<Value>(&text).unwrap(), pass);
    }
}
