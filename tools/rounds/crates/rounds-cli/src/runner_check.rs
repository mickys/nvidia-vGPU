use rounds_core::base::build::HostReply;
use rounds_core::exchange::{ReplayEnd, process};
use rounds_core::job::Job;
use rounds_core::queue::{self, SlotBackend};
use rounds_core::result::{Caller, Document, Evidence, InfraEvent, Inputs, Pending, Role, Status, Tool};
use rounds_core::run::{Lifecycle, cold_restart};
use rounds_core::runner_check::Call;
use rounds_core::runner_check::suite::{self, Reply, Response, Runner};
use rounds_core::runner_client::{Client, Transfers};
use rounds_core::runner_session::{Hello, WorkVolume};
use rounds_core::state::{State, invalid, utc_now};
use serde_json::{Value, json};
use std::cell::Cell;
use std::ffi::OsString;
use std::io::{self, Read, Write};
use std::os::fd::OwnedFd;
use std::os::unix::net::UnixStream;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::rc::Rc;
use std::time::{Duration, Instant};
use std::{fs, thread};

const SLOTS: &[&str] = &["c01", "c02", "c03", "c04"];
const HOST: &str = "/usr/local/libexec/rounds/current/rounds";

#[derive(Clone, Copy)]
pub struct Options<'a> {
    slot: &'a str,
    cycle: bool,
    package: Option<&'a str>,
}

pub fn parse(args: &[OsString]) -> io::Result<Options<'_>> {
    let Some((slot, mut rest)) = args.split_first() else {
        return Err(invalid("expected slot"));
    };
    let slot = slot
        .to_str()
        .filter(|slot| SLOTS.contains(slot))
        .ok_or_else(|| invalid("invalid slot"))?;
    let mut options = Options {
        slot,
        cycle: false,
        package: None,
    };
    while !rest.is_empty() {
        match rest {
            [flag, tail @ ..] if flag == "--cycle" && !options.cycle => {
                options.cycle = true;
                rest = tail;
            }
            [flag, key, tail @ ..] if flag == "--package" && options.package.is_none() => {
                let key = key.to_str().ok_or_else(|| invalid("invalid artifact key"))?;
                rounds_core::build::artifact_lock(key)?;
                options.package = Some(key);
                rest = tail;
            }
            _ => return Err(invalid("invalid runner-check options")),
        }
    }
    Ok(options)
}

pub fn execute(state: &State, caller: &Caller, options: Options<'_>) -> io::Result<Document> {
    if !matches!(caller.role, Role::Coordinator | Role::Owner) {
        return Err(io::Error::new(
            io::ErrorKind::PermissionDenied,
            "runner-check requires coordinator role",
        ));
    }
    let now = utc_now();
    let mut nonce = [0; 4];
    fs::File::open("/dev/urandom")?.read_exact(&mut nonce)?;
    let executable = std::env::current_exe()?.canonicalize()?;
    let tool = tool_identity(&executable)?;
    let job_id = format!(
        "child-{}-{:08x}",
        now.replace(['-', ':'], ""),
        u32::from_be_bytes(nonce)
    );
    queue::run_local(
        state,
        &Backend { state, options },
        Pending {
            schema: "rounds.result/1".into(),
            kind: "child".into(),
            job_id,
            created_utc: now,
            tool: tool.clone(),
            caller: caller.clone(),
            request: json!({"slot":options.slot,"action":"runner-check","cycle":options.cycle,"package":options.package}),
            inputs: Inputs {
                tree: tool.commit,
                commit: None,
                base_tree: None,
                profile: None,
                toolchain: "none".into(),
            },
            admission: None,
        },
        None,
    )
}

fn tool_identity(executable: &Path) -> io::Result<Tool> {
    let binary_sha256 = rounds_core::sha256_file(executable)?;
    let manifest = executable.with_file_name("MANIFEST.json");
    let (tool_id, commit) = match fs::read(manifest) {
        Ok(data) => {
            let identity: Value = serde_json::from_slice(&data)?;
            if identity["schema"] != "rounds.tool/1" {
                return Err(invalid("invalid installed tool manifest schema"));
            }
            let field = |key| {
                identity[key]
                    .as_str()
                    .map(str::to_owned)
                    .ok_or_else(|| invalid("missing installed tool identity"))
            };
            (field("tool_id")?, field("commit")?)
        }
        Err(error) if error.kind() == io::ErrorKind::NotFound => (
            binary_sha256[..40].to_owned(),
            option_env!("ROUNDS_TOOL_COMMIT")
                .or(option_env!("ROUNDS_COMMIT"))
                .unwrap_or_default()
                .to_owned(),
        ),
        Err(error) => return Err(error),
    };
    Ok(Tool {
        tool_id,
        commit,
        binary_sha256,
        rust_toolchain: "1.100.0".into(),
    })
}

fn ssh() -> Command {
    let mut command = Command::new("ssh");
    command.args(["-T", "-o", "BatchMode=yes", "-o", "ConnectTimeout=30", "edi", HOST]);
    command
}

fn host_call(args: &[&str], timeout: u64) -> io::Result<Value> {
    let mut command = ssh();
    command.args(crate::host::MACHINE_ARGS);
    let mut input = Vec::new();
    crate::host::write_operands(&mut input, args)?;
    let response = process::run_with_input(
        command,
        args.iter().map(|arg| (*arg).into()).collect(),
        &input,
        Duration::from_secs(timeout),
        true,
    )?;
    if !matches!(response.end()?, ReplayEnd::Exit(0)) {
        return Err(io::Error::other(format!(
            "host {args:?}: {}",
            response.stderr.unwrap_or_default()
        )));
    }
    let reply: Value = serde_json::from_str(response.stdout.as_deref().unwrap_or_default())?;
    if reply["ok"] != true {
        return Err(io::Error::other(format!("host {args:?}: {reply}")));
    }
    Ok(reply["data"].clone())
}

struct Backend<'a> {
    state: &'a State,
    options: Options<'a>,
}

impl SlotBackend for Backend<'_> {
    #[cfg(target_os = "linux")]
    fn journal(&self, since: &str) -> io::Result<Option<Box<dyn rounds_core::host::xid::Feed>>> {
        super::run::runner_check_journal(since)
    }

    fn slots(&self) -> &[&str] {
        SLOTS
    }

    fn supports(&self, kind: &str) -> bool {
        kind == "child"
    }

    fn run(&self, slot: &str, reset: bool, job: &mut Job<'_>) -> io::Result<(Status, String)> {
        let id = job.result_mut().job_id.clone();
        let tool = job.result_mut().tool.tool_id.clone();
        let mut before = "unknown".to_owned();
        let mut after = "unknown".to_owned();
        let mut attempts = 0;
        let mut host_exit = 0;
        let mut runner_check = json!({"cases": [], "hello": {}});
        let mut session = Session {
            slot,
            tool,
            id,
            state: self.state,
            job,
            client: None,
            connect: Relay::client,
            restart_request,
            package: self.options.package,
            console_wait: None,
            deadline: Rc::new(Cell::new(Instant::now() + Duration::from_secs(900))),
            foreign_change: Default::default(),
            restart_outcome: Default::default(),
        };
        let result = (|| {
            let status = session.child_call(&["child", "status", slot], 120)?;
            before = status["domain_state"]
                .as_str()
                .ok_or_else(|| invalid("missing domain state"))?
                .into();
            after.clone_from(&before);
            if !matches!(before.as_str(), "running" | "shut off") {
                return Err(io::Error::other(format!("unexpected domain state: {before}")));
            }
            if reset {
                session.job.catch_up_host_journal()?;
                session.check_interruption()?;
                let release = session.job.audit_slot_reset(slot)?;
                session.reset_child(release.as_deref())?;
                session.job.record_slot_reset(slot);
            }
            if reset || before == "shut off" {
                let (status, summary) = session.start()?;
                let child = &session.job.result_mut().block["child"];
                attempts = child["attempts"].as_u64().unwrap_or_default();
                host_exit = child["host_exit"].as_u64().unwrap_or_default();
                if status != Status::Pass {
                    after = child["domain_state_after"].as_str().unwrap_or("unknown").into();
                    return Ok((status, summary));
                }
                session.console_wait = Some(Duration::from_secs(120));
            }
            let status = session.child_call(&["child", "status", slot], 120)?;
            after = status["domain_state"]
                .as_str()
                .ok_or_else(|| invalid("missing domain state"))?
                .into();
            if after != "running" {
                return Err(io::Error::other(format!("unexpected domain state: {after}")));
            }
            let base_id = status["child"]["base"]
                .as_str()
                .and_then(|base| base.strip_prefix("base/"))
                .ok_or_else(|| invalid("child base missing"))?;
            let bases = host_call(&["base", "list"], 120)?;
            let components = &recorded_base(&bases, base_id)?["components"];
            let sha = components["runner_sha256"]
                .as_str()
                .ok_or_else(|| invalid("base lacks a runner digest"))?;
            let build = components["windows_build"]
                .as_str()
                .ok_or_else(|| invalid("base lacks a Windows build"))?;
            let build = build.strip_prefix("10.0.").unwrap_or(build);
            let id = session.id.clone();
            session.deadline.set(Instant::now() + Duration::from_secs(900));
            let (verdict, report) = suite::run(
                &mut session,
                &id,
                sha,
                build,
                self.options.cycle,
                self.options.package.is_some(),
            );
            let infra_kind = report.infra_kind.unwrap_or("runner-lost");
            runner_check = serde_json::to_value(report)?;
            session.restart_outcome.update_child(&mut after, &mut host_exit);
            session.finish_suite(verdict, infra_kind, &runner_check)
        })();
        let caught_up = session.job.catch_up_host_journal();
        if session.job.host_interruption_requested()? {
            session.capture_interruption();
        }
        session.index_log("evidence/guest/runner-events.jsonl")?;
        session.index_log("evidence/guest/runner.jsonl")?;
        let (status, summary) =
            session.finish_host_result(result.and_then(|outcome| caught_up.map(|()| outcome)), &mut host_exit);
        session.job.result_mut().block.insert(
            "child".into(),
            json!({
                "slot": slot, "action":"runner-check", "domain_state_before":before,
                "domain_state_after":after, "attempts":attempts, "host_exit":host_exit, "runner_check":runner_check
            }),
        );
        Ok((status, summary))
    }
}

struct Relay {
    child: Child,
    stream: UnixStream,
    budget: Instant,
    limit: Rc<Cell<Instant>>,
}

impl Relay {
    fn connect(slot: &str, limit: Rc<Cell<Instant>>) -> io::Result<Self> {
        let (stream, peer) = UnixStream::pair()?;
        let stdin: OwnedFd = peer.try_clone()?.into();
        let stdout: OwnedFd = peer.into();
        let child = ssh()
            .args(crate::host::MACHINE_ARGS)
            .stdin(Stdio::from(stdin))
            .stdout(Stdio::from(stdout))
            .spawn()?;
        let mut relay = Self {
            child,
            stream,
            budget: limit.get(),
            limit,
        };
        crate::host::write_operands(&mut relay, &["runner", slot])?;
        Ok(relay)
    }

    fn deadline(&self) -> io::Result<Duration> {
        let duration = self.budget.saturating_duration_since(Instant::now());
        if duration.is_zero() {
            return Err(io::Error::new(io::ErrorKind::TimedOut, "runner deadline expired"));
        }
        Ok(duration)
    }

    fn arm(&mut self, timeout: Duration) -> io::Result<()> {
        self.budget = (Instant::now() + timeout).min(self.limit.get());
        self.deadline().map(|_| ())
    }
}

impl Read for Relay {
    fn read(&mut self, output: &mut [u8]) -> io::Result<usize> {
        self.stream.set_read_timeout(Some(self.deadline()?))?;
        self.stream.read(output)
    }
}

impl Write for Relay {
    fn write(&mut self, input: &[u8]) -> io::Result<usize> {
        self.stream.set_write_timeout(Some(self.deadline()?))?;
        self.stream.write(input)
    }

    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

impl Drop for Relay {
    fn drop(&mut self) {
        let _ = self.stream.shutdown(std::net::Shutdown::Both);
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

type Connect<T> = fn(&str, &str, Rc<Cell<Instant>>, &Path) -> io::Result<Client<T>>;

impl Relay {
    fn client(slot: &str, tool: &str, deadline: Rc<Cell<Instant>>, events: &Path) -> io::Result<Client<Self>> {
        Client::connect_with_deadlines(Self::connect(slot, deadline)?, tool, Self::arm, |event| {
            rounds_core::state::append(events, &event)
        })
    }
}

#[cfg(target_os = "linux")]
pub(crate) fn capture_stop_veto(state: &State, slot: &str, job: &mut Job<'_>) -> io::Result<()> {
    capture_stop_veto_with(state, slot, job, Relay::client)
}

#[cfg(target_os = "linux")]
fn capture_stop_veto_with<T: Read + Write>(
    state: &State,
    slot: &str,
    job: &mut Job<'_>,
    connect: Connect<T>,
) -> io::Result<()> {
    let result = job.result_mut();
    let mut session = Session {
        slot,
        tool: result.tool.tool_id.clone(),
        id: result.job_id.clone(),
        state,
        job,
        client: None,
        connect,
        restart_request,
        package: None,
        console_wait: None,
        deadline: Rc::new(Cell::new(Instant::now() + Duration::from_secs(900))),
        foreign_change: Default::default(),
        restart_outcome: Default::default(),
    };
    session.capture_interruption();
    session.index_log("evidence/guest/runner-events.jsonl")?;
    session.index_log("evidence/guest/runner.jsonl")
}

type RestartRequest = fn(&State, &str, &str, &[&str], Duration) -> io::Result<HostReply>;

fn restart_request(state: &State, slot: &str, since: &str, args: &[&str], timeout: Duration) -> io::Result<HostReply> {
    let edi = crate::run::deployed::host::Edi::runner_check();
    match args {
        ["child", "stop", _, mode] => edi.stop_request(state, slot, since, Some(mode), timeout),
        _ => edi.child_request(state, slot, args, timeout),
    }
}

#[derive(Default)]
struct RestartOutcome {
    domain_state: Option<&'static str>,
    failed: bool,
}

impl RestartOutcome {
    fn update_child(&self, after: &mut String, host_exit: &mut u64) {
        if let Some(state) = self.domain_state {
            *after = state.into();
        }
        if self.failed {
            *host_exit = 1;
        }
    }
}

struct Session<'a, 'job, T> {
    slot: &'a str,
    tool: String,
    id: String,
    state: &'a State,
    job: &'a mut Job<'job>,
    client: Option<Client<T>>,
    connect: Connect<T>,
    restart_request: RestartRequest,
    package: Option<&'a str>,
    console_wait: Option<Duration>,
    deadline: Rc<Cell<Instant>>,
    foreign_change: std::cell::RefCell<Option<Value>>,
    restart_outcome: RestartOutcome,
}

impl<T: Read + Write> Session<'_, '_, T> {
    fn check_interruption(&self) -> io::Result<()> {
        if self.job.cancellation_requested()? || self.job.host_interruption_requested()? {
            return Err(io::Error::other("runner check interrupted"));
        }
        Ok(())
    }

    fn capture_interruption(&mut self) {
        self.deadline.set(Instant::now() + Duration::from_secs(900));
        if self.client.is_none()
            && let Err(error) = self.open()
        {
            self.infra(
                "runner-lost",
                json!({"capture":"reconnect","message":error.to_string()}),
            );
            return;
        }

        let since = self.job.result_mut().started_utc.clone();
        let eventlog = self
            .runner_call(
                Call {
                    op: "eventlog",
                    args: json!({"channel":"System","since_utc":since}),
                    timeout_ms: 120_000,
                },
                None,
            )
            .and_then(|reply| {
                let reply = reply.map_err(|refusal| invalid(refusal.message))?;
                self.evidence("eventlog/System.evtx", &reply.payload)
            });
        if let Err(error) = eventlog {
            self.infra("runner-lost", json!({"capture":"eventlog","message":error.to_string()}));
        }

        let run_dir = self.run_dir();
        let client = self.client.as_mut().expect("capture session");
        let work = match client.hello.work_volume {
            WorkVolume::W => r"W:\rounds",
            WorkVolume::C => r"C:\ProgramData\rounds\work",
        };
        let package = format!(r"{work}\media\{}", self.id);
        let document = self.job.result_mut();
        document.block.entry("child".into()).or_insert_with(|| json!({}));
        if let Err(error) = rounds_core::ringlog::collect(client, self.state, &run_dir, document, &package, |_| Ok(()))
        {
            self.infra("runner-lost", json!({"capture":"ringlog","message":error.to_string()}));
        }
        if let Some(client) = &mut self.client
            && let Err(error) = rounds_core::run::collect_guest_dumps(self.state, self.job, client)
        {
            self.infra("runner-lost", json!({"capture":"dumps","message":error.to_string()}));
        }
    }

    fn reset_child(&self, released_utc: Option<&str>) -> io::Result<()> {
        let reply = crate::run::deployed::host::Edi::runner_check()
            .mutate_child(self.state, self.slot, "reset", released_utc, Duration::from_secs(300))
            .inspect_err(|error| {
                if let Some(detail) = queue::foreign_change(error) {
                    self.foreign_change.replace(Some(detail.clone()));
                }
            })?;
        if reply.exit != 0 {
            return Err(io::Error::other(format!("host child reset failed: {reply:?}")));
        }
        Ok(())
    }

    fn child_call(&self, args: &[&str], timeout: u64) -> io::Result<Value> {
        let reply = crate::run::deployed::host::Edi::runner_check()
            .child_request(self.state, self.slot, args, Duration::from_secs(timeout))
            .inspect_err(|error| {
                if let Some(detail) = queue::foreign_change(error) {
                    self.foreign_change.replace(Some(detail.clone()));
                }
            })?;
        if reply.exit != 0 {
            return Err(io::Error::other(format!("host {args:?}: {}", reply.data)));
        }
        Ok(reply.data)
    }

    fn start(&mut self) -> io::Result<(Status, String)> {
        use crate::run::deployed::host::Edi;
        let edi = Edi::runner_check();
        let (state, slot) = (self.state, self.slot);
        let since = self.job.slot_journal_since(slot).to_owned();
        let request = &mut |args: &[&str], timeout| match args {
            ["child", "stop", slot, modes @ ..] => {
                edi.stop_request(state, slot, &since, modes.first().copied(), timeout)
            }
            ["child", ..] => edi.child_request(state, slot, args, timeout),
            _ => edi.request(args, &[], timeout),
        };
        self.start_with(request)
    }

    fn start_with(&mut self, request: &mut crate::run::deployed::boot::Request<'_>) -> io::Result<(Status, String)> {
        // Any required reset was already done by the runner-check job.
        let lease = queue::LeasedSlot {
            slot: self.slot.into(),
            reset: false,
        };
        crate::run::deployed::boot::start_leased(self.state, request, &lease, self.job)
    }

    fn finish_suite(&mut self, verdict: Status, infra_kind: &str, report: &Value) -> io::Result<(Status, String)> {
        if let Some(detail) = self.foreign_change.take() {
            return Err(io::Error::new(
                io::ErrorKind::PermissionDenied,
                queue::ForeignChange(detail),
            ));
        }
        if verdict == Status::Infra {
            let detail = report["cases"]
                .as_array()
                .and_then(|cases| cases.last())
                .cloned()
                .unwrap_or_default();
            if self.restart_outcome.failed {
                self.infra_at("host-command-failed", "install", detail);
            } else {
                self.infra(infra_kind, detail);
            }
        }
        Ok((verdict, "runner-check completed".into()))
    }

    fn finish_host_result(&mut self, result: io::Result<(Status, String)>, host_exit: &mut u64) -> (Status, String) {
        match result {
            Ok(outcome) => outcome,
            Err(error) if queue::foreign_change(&error).is_some() => {
                *host_exit = 2;
                self.infra("foreign-change", queue::foreign_change(&error).unwrap().clone());
                (Status::Quarantined, "foreign-change".into())
            }
            Err(error) => {
                *host_exit = 1;
                (Status::Infra, self.host_failure(&error))
            }
        }
    }

    fn host_failure(&mut self, error: &io::Error) -> String {
        let message = error.to_string();
        self.infra("host-command-failed", json!({"message":message}));
        message.replace(['\r', '\n'], " ").chars().take(200).collect()
    }

    fn run_dir(&self) -> PathBuf {
        PathBuf::from("runs").join(&self.id)
    }

    fn index_log(&mut self, path: &str) -> io::Result<()> {
        let file = self.state.path(self.run_dir().join(path))?;
        match fs::File::open(file) {
            Ok(file) => {
                let bytes = file.metadata()?.len();
                self.job.result_mut().evidence.push(Evidence {
                    path: path.into(),
                    sha256: rounds_core::sha256(file)?,
                    bytes,
                    kind: "log".into(),
                });
                Ok(())
            }
            Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(()),
            Err(error) => Err(error),
        }
    }

    fn infra(&mut self, kind: &str, detail: Value) {
        self.infra_at(kind, "runner-check", detail);
    }

    fn infra_at(&mut self, kind: &str, step: &str, detail: Value) {
        self.job.result_mut().infra_events.push(InfraEvent {
            kind: kind.into(),
            at_utc: utc_now(),
            step: step.into(),
            detail,
            evidence: None,
        });
    }

    fn call_ok(&mut self, op: &'static str, args: Value, timeout_ms: u64, upload: Option<&[u8]>) -> io::Result<Reply> {
        self.call(Call { op, args, timeout_ms }, upload)?
            .map_err(|refusal| invalid(format!("{op}: {:?}: {}", refusal.code, refusal.message)))
    }
}

impl<T: Read + Write> Session<'_, '_, T> {
    fn runner_call(&mut self, call: Call, mut upload: Option<&[u8]>) -> Response {
        let events = self
            .state
            .path(self.run_dir().join("evidence/guest/runner-events.jsonl"))?;
        let log = self.state.path(self.run_dir().join("evidence/guest/runner.jsonl"))?;
        let request = json!({"op":call.op,"args":call.args,"timeout_ms":call.timeout_ms});
        let mut reply = Reply {
            result: Value::Null,
            stdout: Vec::new(),
            stderr: Vec::new(),
            payload: Vec::new(),
        };
        let result = self
            .client
            .as_mut()
            .ok_or_else(|| io::Error::other("runner not connected"))?
            .call(
                call.op,
                call.args,
                call.timeout_ms,
                Transfers {
                    upload: upload.as_mut().map(|source| source as &mut dyn Read),
                    stdout: Some(&mut reply.stdout),
                    stderr: Some(&mut reply.stderr),
                    payload: Some(&mut reply.payload),
                },
                |event| rounds_core::state::append(&events, &event),
            )?;
        let recorded = match &result {
            Ok(value) => json!({"result":value}),
            Err(refusal) => json!({"error":{"code":refusal.code,"message":refusal.message,"detail":refusal.detail}}),
        };
        rounds_core::state::append(&log, &json!({"request":request,"response":recorded}))?;
        Ok(result.map(|result| {
            reply.result = result;
            reply
        }))
    }
}

impl<T: Read + Write> Runner for Session<'_, '_, T> {
    fn open(&mut self) -> io::Result<Hello> {
        let guest = self.state.path(self.run_dir().join("evidence/guest"))?;
        fs::create_dir_all(&guest)?;
        let events = self
            .state
            .path(self.run_dir().join("evidence/guest/runner-events.jsonl"))?;
        let client = (self.connect)(self.slot, &self.tool, Rc::clone(&self.deadline), &events)?;
        let hello = client.hello.clone();
        rounds_core::state::append(&guest.join("runner.jsonl"), &json!({"hello":hello}))?;
        self.client = Some(client);
        Ok(hello)
    }

    fn close(&mut self) {
        self.client = None;
    }

    fn prepare_console(&mut self, hello: &mut Hello) -> io::Result<()> {
        let Some(budget) = self.console_wait else {
            return Ok(());
        };
        let original = self.deadline.get();
        let limit = original.min(Instant::now() + budget);
        self.deadline.set(limit);
        let expired = || {
            io::Error::new(
                io::ErrorKind::TimedOut,
                "autologon console desktop did not become ready",
            )
        };
        let result = (|| {
            loop {
                self.check_interruption()?;
                let remaining = limit.saturating_duration_since(Instant::now());
                let timeout_ms = remaining.as_millis().min(5_000) as u64;
                if timeout_ms == 0 {
                    return Err(expired());
                }
                let desktop = self.call_ok("desktop", json!({"umd_name":"osvgpu-wddm-umd.dll"}), timeout_ms, None);
                if Instant::now() >= limit {
                    return Err(expired());
                }
                let desktop = desktop?.result;
                if desktop["ready"] == true {
                    let session = desktop["console_session"].as_u64().and_then(|id| id.try_into().ok());
                    hello.session_ids.console =
                        Some(session.ok_or_else(|| invalid("ready desktop has no console session ID"))?);
                    return Ok(());
                }
                thread::sleep(
                    limit
                        .saturating_duration_since(Instant::now())
                        .min(Duration::from_secs(1)),
                );
            }
        })();
        self.deadline.set(original);
        result
    }

    fn call(&mut self, call: Call, upload: Option<&[u8]>) -> Response {
        if call.op == "power" && call.args["action"] == "shutdown" {
            self.job.catch_up_host_journal()?;
        }
        self.check_interruption()?;
        self.runner_call(call, upload)
    }

    fn cold_start(&mut self) -> io::Result<()> {
        let started = Instant::now();
        loop {
            let remaining = Duration::from_secs(300).saturating_sub(started.elapsed()).as_secs();
            if remaining == 0 {
                return Err(io::Error::new(io::ErrorKind::TimedOut, "domain did not shut off"));
            }
            let status = self.child_call(&["child", "status", self.slot], remaining.min(120))?;
            if status["domain_state"] == "shut off" {
                break;
            }
            thread::sleep(Duration::from_secs(1));
        }
        self.check_interruption()?;
        self.child_call(
            &["child", "start", self.slot, "--job", &self.id, "--attempt", "1"],
            1080,
        )?;
        self.deadline.set(self.deadline.get() + started.elapsed());
        Ok(())
    }

    fn install(&mut self) -> io::Result<Result<(), String>> {
        let previous = self.deadline.get();
        let started = Instant::now();
        self.deadline.set(started + Duration::from_secs(1800));
        let result = self.install_package();
        self.deadline.set(previous + started.elapsed());
        match result {
            Err(error) if error.kind() == io::ErrorKind::InvalidInput && !self.restart_outcome.failed => {
                Ok(Err(error.to_string()))
            }
            result => result.map(Ok),
        }
    }

    fn evidence(&mut self, name: &str, payload: &[u8]) -> io::Result<()> {
        let path = format!("evidence/guest/{name}");
        self.state.write(self.run_dir().join(&path), payload)?;
        self.job.result_mut().evidence.retain(|entry| entry.path != path);
        self.job.result_mut().evidence.push(Evidence {
            path,
            sha256: rounds_core::sha256(payload)?,
            bytes: payload.len() as u64,
            kind: match name {
                "eventlog/System.evtx" => "eventlog",
                "screenshot.png" => "screenshot",
                "traces/RoundsRunnerCheck.etl" => "trace",
                _ => "log",
            }
            .into(),
        });
        Ok(())
    }
}

pub(crate) fn recorded_base<'a>(bases: &'a Value, id: &str) -> io::Result<&'a Value> {
    bases["bases"]
        .as_array()
        .into_iter()
        .flatten()
        .find(|row| row["base_id"] == id && row["recorded"] == true)
        .ok_or_else(|| invalid("recorded child base missing"))
}

pub(crate) fn nvidia_instance(adapters: &Value) -> io::Result<&str> {
    nvidia_adapter(adapters)?["instance_id"]
        .as_str()
        .ok_or_else(|| invalid("NVIDIA instance missing"))
}

fn nvidia_adapter(adapters: &Value) -> io::Result<&Value> {
    adapters["adapters"]
        .as_array()
        .into_iter()
        .flatten()
        .find(|adapter| {
            adapter["vendor_id"]
                .as_str()
                .is_some_and(|id| id.eq_ignore_ascii_case("10de"))
        })
        .ok_or_else(|| invalid("NVIDIA instance missing"))
}

fn verify_installed_hashes(files: &[Value], paths: &[&str], actual: &[Value]) -> io::Result<()> {
    if actual.len() != paths.len()
        || !actual.iter().zip(paths).all(|(entry, path)| {
            let name = path.rsplit('\\').next().unwrap_or_default();
            entry["path"] == *path
                && entry["sha256"].as_str().is_some_and(|sha| {
                    files.iter().any(|file| {
                        file["path"]
                            .as_str()
                            .and_then(|path| path.strip_prefix("package/"))
                            .and_then(|relative| relative.rsplit('/').next())
                            .is_some_and(|basename| basename.eq_ignore_ascii_case(name))
                            && file["sha256"] == sha
                    })
                })
        })
    {
        return Err(invalid("installed driver hashes differ from artifact"));
    }
    Ok(())
}

impl<T: Read + Write> Session<'_, '_, T> {
    fn reboot_after_install(&mut self) -> io::Result<()> {
        let identity = self
            .client
            .as_ref()
            .ok_or_else(|| io::Error::other("runner not connected"))?
            .hello
            .clone();
        if let Err(error) = self.restart_install_domain() {
            self.restart_outcome.failed = true;
            return Err(error);
        }
        let fresh = self.open()?;
        if fresh.runner_sha256 != identity.runner_sha256
            || fresh.windows_build != identity.windows_build
            || fresh.boot_id == identity.boot_id
        {
            return Err(io::Error::other("unexpected runner identity after install reboot"));
        }
        self.evidence(
            "install-boot.json",
            &serde_json::to_vec(&json!({"boot_id":fresh.boot_id}))?,
        )
    }

    fn restart_install_domain(&mut self) -> io::Result<()> {
        self.restart_outcome.domain_state = Some("running");
        self.job.catch_up_host_journal()?;
        self.check_interruption()?;
        let started = Instant::now();
        self.close();
        self.job.catch_up_host_journal()?;
        self.check_interruption()?;
        let (state, slot) = (self.state, self.slot);
        let since = self.job.slot_journal_since(slot).to_owned();
        let host = self.restart_request;
        let foreign_change = &self.foreign_change;
        let domain_state = &mut self.restart_outcome.domain_state;
        let mut request = |args: &[&str], timeout| {
            let reply = host(state, slot, &since, args, timeout).inspect_err(|error| {
                if let Some(detail) = queue::foreign_change(error) {
                    foreign_change.replace(Some(detail.clone()));
                }
            });
            match &reply {
                Ok(reply) if reply.exit == 0 => {
                    *domain_state = Some(if args[1] == "start" { "running" } else { "shut off" });
                }
                // An admission refusal precedes the start and leaves the domain off.
                Ok(reply) if args[1] == "start" && reply.exit == 2 && !reply.data["admission"].is_null() => {}
                _ => *domain_state = Some("unknown"),
            }
            reply
        };
        cold_restart(|step, action, timeout| match action {
            Lifecycle::Stop => {
                let reply = request(&["child", "stop", slot, "--require-clean"], timeout)?;
                if let Some(fault) = crate::run::deployed::host::stop_fault(reply)? {
                    let message = fault.to_string();
                    self.job.record_stop_fault(fault)?;
                    return Err(io::Error::other(message));
                }
                Ok(())
            }
            Lifecycle::Start => crate::run::deployed::boot::start_in_job(
                state,
                &mut request,
                self.job,
                step,
                slot,
                Instant::now() + timeout,
            ),
            _ => unreachable!("cold restart only stops and starts"),
        })?;
        self.check_interruption()?;
        self.deadline.set(self.deadline.get() + started.elapsed());
        Ok(())
    }

    fn install_package(&mut self) -> io::Result<()> {
        let key = self.package.ok_or_else(|| invalid("package key missing"))?;
        let _lock = self
            .state
            .lock(&rounds_core::build::artifact_lock(key)?, Duration::from_secs(30))?;
        let root = rounds_core::build::published(self.state, key)?.ok_or_else(|| invalid("artifact missing"))?;
        let manifest: Value = serde_json::from_slice(&fs::read(root.join("manifest.json"))?)?;
        if manifest["key"] != key {
            return Err(invalid("artifact manifest identity mismatch"));
        }
        let files = manifest["files"]
            .as_array()
            .ok_or_else(|| invalid("artifact has no file list"))?;
        let work = match self
            .client
            .as_ref()
            .ok_or_else(|| io::Error::other("runner not connected"))?
            .hello
            .work_volume
        {
            WorkVolume::W => r"W:\rounds",
            WorkVolume::C => r"C:\ProgramData\rounds\work",
        };
        let package = format!(r"{work}\media\{}", self.id);
        let mut guest_names = std::collections::BTreeSet::new();
        let package_files = files
            .iter()
            .filter_map(|file| Some((file["path"].as_str()?.strip_prefix("package/")?, file)))
            .map(|(relative, file)| {
                if relative
                    .split('/')
                    .any(|part| part.is_empty() || part.ends_with(['.', ' ']) || part.contains(['\\', ':', '\0']))
                {
                    return Err(invalid("invalid artifact package path"));
                }
                if !guest_names.insert(relative.to_uppercase()) {
                    return Err(invalid(format!(
                        "case-insensitive artifact package collision: {relative}"
                    )));
                }
                Ok((relative, file))
            })
            .collect::<io::Result<Vec<_>>>()?;
        for required in ["osvgpu-wddm.inf", "osvgpu-install-wddm.exe"] {
            if !guest_names.contains(&required.to_ascii_uppercase()) {
                return Err(invalid(format!("artifact package is missing {required}")));
            }
        }

        let mut driver_ver = None;
        let mut has_ringlog = false;
        for (relative, file) in package_files {
            let bytes = rounds_core::artifact::transfer_bytes(
                self.state,
                &root.join("package"),
                relative,
                file["bytes"].as_u64(),
                file["sha256"].as_str(),
            )?;
            let guest_path = format!(r"{package}\{}", relative.replace('/', "\\"));
            self.call_ok(
                "put",
                json!({"guest_path":guest_path,"bytes":bytes.len(),"sha256":file["sha256"]}),
                120_000,
                Some(&bytes),
            )?;
            let name = Path::new(relative)
                .file_name()
                .and_then(|name| name.to_str())
                .unwrap_or_default();
            if relative == "DRIVER-VER" {
                let value = String::from_utf8(bytes).map_err(io::Error::other)?;
                driver_ver = Some(rounds_core::windows_version::driver_version_token(&value).to_owned());
            }
            has_ringlog |= name.eq_ignore_ascii_case("osvgpu-ringlog.exe");
        }

        let reply = self.call_ok(
            "install",
            json!({
                "package_guest_dir":package, "driver_ver":driver_ver.ok_or_else(|| invalid("DRIVER-VER missing"))?
            }),
            900_000,
            None,
        )?;
        match reply.result["installer_exit"].as_u64() {
            Some(0 | 3) => (),
            Some(1) => return Err(invalid("installer failed")),
            other => return Err(io::Error::other(format!("unexpected installer exit: {other:?}"))),
        }
        if !reply.result["published_name"]
            .as_str()
            .is_some_and(|name| !name.is_empty())
        {
            return Err(io::Error::other("published INF missing"));
        }
        self.reboot_after_install()?;
        let adapters = self.call_ok("adapters", json!({}), 30_000, None)?;
        let adapter = nvidia_adapter(&adapters.result)?;
        let instance = adapter["instance_id"]
            .as_str()
            .ok_or_else(|| invalid("NVIDIA instance missing"))?;
        let driver = self.call_ok("driver_files", json!({"instance_id":instance}), 120_000, None)?;
        let sys = driver.result["sys_path"]
            .as_str()
            .ok_or_else(|| invalid("SYS path missing"))?;
        let umd = driver.result["umd_paths"]
            .as_array()
            .filter(|paths| !paths.is_empty())
            .ok_or_else(|| invalid("UMD paths missing"))?;
        let paths = std::iter::once(sys)
            .chain(umd.iter().filter_map(Value::as_str))
            .collect::<Vec<_>>();
        let hashes = self.call_ok("hash", json!({"guest_paths":paths}), 120_000, None)?;
        let actual = hashes.result["files"]
            .as_array()
            .ok_or_else(|| invalid("driver hashes missing"))?;
        verify_installed_hashes(files, &paths, actual)?;
        if adapter["problem_code"] != 0 {
            return Err(invalid("adapter has a problem code after cold restart"));
        }
        self.call_ok("verifier", json!({"action":"query"}), 30_000, None)?;
        self.call_ok(
            "trace",
            json!({"action":"start","name":"RoundsRunnerCheck","providers":[
                {"guid":"{802EC45A-1E99-4B83-9920-87C98277BA9D}","level":4,"keywords":"0x0"}
            ]}),
            30_000,
            None,
        )?;
        let trace = self.call_ok(
            "trace",
            json!({"action":"stop","name":"RoundsRunnerCheck"}),
            120_000,
            None,
        )?;
        if trace.result["format"] != "etl" || trace.payload.is_empty() {
            return Err(invalid("empty or invalid trace capture"));
        }
        self.evidence("traces/RoundsRunnerCheck.etl", &trace.payload)?;

        let run_dir = self.run_dir();
        let events = self.state.path(run_dir.join("evidence/guest/runner-events.jsonl"))?;
        let result = self.job.result_mut();
        let before = result.infra_events.len();
        let client = self
            .client
            .as_mut()
            .ok_or_else(|| io::Error::other("runner not connected"))?;
        rounds_core::ringlog::collect(client, self.state, &run_dir, result, &package, |event| {
            rounds_core::state::append(&events, &event)
        })
        .map_err(|error| io::Error::other(format!("ringlog: {error}")))?;
        let capture = result
            .block
            .get_mut("child")
            .and_then(Value::as_object_mut)
            .and_then(|block| block.remove("ring_log"));
        if result.infra_events.len() != before {
            return Err(invalid(format!("ringlog: {}", result.infra_events[before].detail)));
        }
        if has_ringlog && capture.is_none_or(|value| value.is_null()) {
            return Err(invalid("ringlog: no-provider"));
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn runner_check_refuses_without_custody() {
        let root = std::env::temp_dir().join(format!("rounds-runner-check-custody-{}", std::process::id()));
        fs::create_dir(&root).unwrap();
        struct Cleanup(PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                fs::remove_dir_all(&self.0).unwrap();
            }
        }
        let _cleanup = Cleanup(root.clone());
        fs::create_dir_all(root.join("src/.git")).unwrap();
        fs::create_dir(root.join("tmp")).unwrap();
        let state = State::open(&root).unwrap();
        let package = "1".repeat(64);
        let args = ["c04", "--package", &package, "--cycle"].map(OsString::from);
        let options = parse(&args).unwrap();
        assert_eq!(options.slot, "c04");
        assert_eq!(options.package, Some(package.as_str()));
        assert!(options.cycle);
        let caller = Caller {
            role: Role::Coordinator,
            agent: "fixture".into(),
            card: None,
        };
        let error = execute(&state, &caller, options).unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::PermissionDenied);
        assert!(error.to_string().contains("custody"));
    }
}

#[cfg(test)]
mod package_tests;
