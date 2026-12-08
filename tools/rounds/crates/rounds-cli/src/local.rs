use rounds_core::gc;
use rounds_core::job;
use rounds_core::recovery::Registry;
use rounds_core::result::{Caller, Role};
use rounds_core::state::State;
use rounds_core::versions;
use rounds_core::work::{self, Error};
use serde::Serialize;
use std::borrow::Cow;
use std::ffi::{OsStr, OsString};
use std::path::{Path, PathBuf};

pub const USAGE: &str = "See rounds --help";

#[derive(Serialize)]
pub(super) struct ErrorDocument<'a> {
    schema: &'static str,
    exit_code: u8,
    name: &'static str,
    reason: &'a str,
    usage: Option<&'a str>,
    job_id: Option<&'a str>,
    detail: Option<&'a work::ErrorDetail>,
}

#[derive(Serialize)]
struct Version {
    schema: &'static str,
    binary: &'static str,
    crate_version: &'static str,
    tool_id: Option<&'static str>,
    commit: Option<&'static str>,
    rust_toolchain: Option<&'static str>,
}

enum Command<'a> {
    RunnerCheck(super::runner_check::Options<'a>),
    Result(super::result::Action<'a>),
    Queue(&'a [OsString]),
    #[cfg(target_os = "linux")]
    SelfTool(super::self_tool::Action<'a>),
    Handoff(super::handoff::Command<'a>),
    #[cfg(target_os = "linux")]
    Merge(&'a [OsString]),
    Run(&'a [OsString]),
    #[cfg(target_os = "linux")]
    Managed(super::run::managed::Action<'a>),
    HostAdmissionResume(&'a str),
    QuarantineRelease(&'a str, &'a str),
    Which(&'a str),
    Retry(&'a str),
    Overview,
    Migration {
        tree: &'a str,
        cutover: bool,
    },
    MigrationList {
        tree: &'a str,
        open: bool,
    },
    #[cfg(target_os = "linux")]
    Build(rounds_core::build::Request<'a>),
    UsageReport,
    Gc(bool),
    Start(u32, Option<&'a str>),
    Status(Option<&'a OsStr>),
    List,
    Drop(&'a OsStr, bool),
}

pub(super) fn error(code: u8, reason: impl Into<String>) -> Error {
    Error {
        code,
        reason: reason.into(),
        detail: None,
    }
}

pub fn run(args: &[OsString]) -> u8 {
    let mut args_left = args;
    let mut json = false;
    let mut root = None;
    loop {
        match args_left {
            [flag, tail @ ..] if flag == "--json" && !json => {
                json = true;
                args_left = tail;
            }
            [flag, path, tail @ ..] if flag == "--root" && root.is_none() => {
                root = Some(Path::new(path));
                args_left = tail;
            }
            _ => break,
        }
    }
    let usage = command_usage(args_left.first().and_then(|command| command.to_str()));
    if json && args_left == ["--version"] {
        return match version_output(true) {
            Ok(output) => {
                print!("{output}");
                0
            }
            Err(error) => report(json, &error, &usage),
        };
    }
    if matches!(args_left, [cmd, flag] if matches!(cmd.to_str(), Some("child" | "slot" | "custody")) && flag == "--help")
    {
        println!("{usage}");
        return 0;
    }
    let result = (|| {
        if args_left.is_empty() || args_left[0].as_encoded_bytes().starts_with(b"-") {
            return Err(error(64, "expected a command"));
        }
        if args_left[0] == "host" {
            return Err(error(2, "host requires the Edi forced command"));
        }
        #[cfg(target_os = "linux")]
        if args_left[0] == "gate" {
            super::gate::validate_args(&args_left[1..])?;
        }
        // Reuse the dispatcher grammar for commands parsed here. The other
        // handlers validate their subcommands after authenticating the request.
        let recover = if matches!(
            args_left.first().and_then(|command| command.to_str()),
            Some("gate" | "gen" | "nvos" | "toolchain" | "version" | "serve" | "mcp")
        ) {
            None
        } else {
            match parse(args_left)? {
                Command::Retry(id) => Some(id),
                _ => None,
            }
        };
        let root = resolve_root(root)?;
        if args_left == ["mcp"] {
            return super::mcp::run(&root).map(|code| (String::new(), code));
        }
        if args_left != ["serve"] && recover.is_none() {
            return super::serve::client(&root, args_left, json);
        }
        let registry = Registry::new(vec![
            Box::new(rounds_core::queue::SlotLeaseRecovery),
            #[cfg(target_os = "linux")]
            Box::new(super::run::boot::BootRecovery),
        ]);
        #[cfg(target_os = "linux")]
        let registry = super::run::register_paint_recovery(registry, root.clone());
        let state = State::open_with_registry(&root, registry)?;
        if let Some(id) = recover {
            super::serve::recover_locally(&state, args_left, id, json)
        } else {
            super::serve::serve(&state).map(|output| (output, 0))
        }
    })();
    match result {
        Ok((output, code)) => {
            print!("{output}");
            code
        }
        Err(error) => report(json, &error, &usage),
    }
}

pub(super) fn dispatch(
    state: &State,
    caller: &Caller,
    args: &[OsString],
    context: &mut super::serve::DispatchContext<'_>,
) -> Result<(String, u8), Error> {
    let (output, code) = dispatch_document(state, caller, args, context)?;
    if context.json || output.is_empty() {
        return Ok((output, code));
    }
    Ok((render_human(state.tmp(), args, output)?, code))
}

fn dispatch_document(
    state: &State,
    caller: &Caller,
    args: &[OsString],
    context: &mut super::serve::DispatchContext<'_>,
) -> Result<(String, u8), Error> {
    let json = true;
    let job_id = &mut context.job_id;
    let root = state.tmp().parent().expect("state root");
    match args {
        [cmd, ..] if cmd == "host" => return Err(error(2, "host requires the Edi forced command")),
        [cmd, ..] if cmd == "serve" || cmd == "mcp" => return Err(error(64, "unsupported socket command")),
        [cmd] if cmd == "version" => return Ok((version_output(json)?, 0)),
        #[cfg(target_os = "linux")]
        [cmd, rest @ ..] if cmd == "gate" => {
            return super::gate::execute_with_job(state, caller, rest, json, job_id);
        }
        #[cfg(target_os = "linux")]
        [cmd, sub, ..]
            if cmd == "toolchain"
                && sub == "mesa-prepare"
                && !matches!(caller.role, Role::Coordinator | Role::Owner) =>
        {
            return Err(error(2, "role may not prepare a toolchain"));
        }
        #[cfg(target_os = "linux")]
        [cmd, sub, ..] if cmd == "toolchain" && sub == "import" => {
            return super::toolchain::supervised_import(state, root, caller, &args[1..]);
        }
        #[cfg(target_os = "linux")]
        [cmd, rest @ ..] if cmd == "toolchain" => return super::toolchain::execute(state, root, caller, rest, json),
        #[cfg(target_os = "linux")]
        [cmd, rest @ ..] if cmd == "gen" => return super::r#gen::execute(state, caller, rest),
        #[cfg(target_os = "linux")]
        [cmd, rest @ ..] if cmd == "nvos" => return super::nvos::execute(state, caller, rest),
        _ => {}
    }
    let command = parse(args)?;
    if let Command::QuarantineRelease(slot, reason) = command {
        super::run::quarantine_release_child(state, caller, slot, reason)?;
        return Ok((String::new(), 0));
    }
    match command {
        #[cfg(target_os = "linux")]
        Command::SelfTool(action) => super::self_tool::execute(state, caller, action, json, job_id),
        Command::Retry(_) => Err(error(64, "recover --retry runs in the CLI process")),
        Command::RunnerCheck(options) => {
            let result = super::runner_check::execute(state, caller, options);
            result
                .map_err(|err| {
                    error(
                        if err.kind() == std::io::ErrorKind::PermissionDenied {
                            2
                        } else {
                            4
                        },
                        err.to_string(),
                    )
                })
                .and_then(|result| {
                    *job_id = Some(result.job_id.clone());
                    let output = if json {
                        json_output(&result)?
                    } else {
                        format!("{} {}\n", result.job_id, result.summary)
                    };
                    Ok((output, result.exit_code))
                })
        }
        Command::Result(action) => super::result::execute(state, root, caller.role, action, json, &mut context.stderr),
        Command::Migration { tree, cutover } => {
            let mirror = state.path("mirror/vgpu-drivers.git")?;
            let tree = super::migration::resolve(&mirror, tree)?;
            super::migration::execute(state, &mirror, &tree, cutover, json)
        }
        Command::MigrationList { tree, open } => {
            let mirror = state.path("mirror/vgpu-drivers.git")?;
            let tree = super::migration::resolve(&mirror, tree)?;
            super::migration::list(&mirror, &tree, open, json).map(|output| (output, 0))
        }
        #[cfg(target_os = "linux")]
        Command::Build(request) => execute_build(state, caller, request, json, job_id),
        #[cfg(target_os = "linux")]
        Command::Merge(args) => super::merge::execute(state, caller, args, json, job_id),
        #[cfg(target_os = "linux")]
        Command::Managed(action) => super::run::managed::execute(state, caller, action, json, job_id),
        Command::Run(args) => super::run::execute(state, caller, args, json, &mut context.job_ids),
        Command::Gc(apply) => execute_gc(state, root, caller, apply, json),
        Command::Handoff(command) => super::handoff::execute(state, caller, command, json, context.findings, job_id),
        command => execute(state, caller, command, json).map(|output| (output, 0)),
    }
}

pub(super) fn render_human(tmp: &Path, args: &[OsString], output: String) -> Result<String, Error> {
    let doc: serde_json::Value = serde_json::from_str(&output).map_err(std::io::Error::other)?;
    let cmd = args.first().and_then(|arg| arg.to_str()).unwrap_or_default();
    let sub = args.get(1).and_then(|arg| arg.to_str()).unwrap_or_default();
    let id = args.get(2).and_then(|arg| arg.to_str()).unwrap_or_default();
    let text = |key: &str| doc[key].as_str().unwrap_or_default();
    let rows = |key: &str| doc[key].as_array().into_iter().flatten();
    let line = |key: &str| format!("{}\n", text(key));
    let job = text("job_id");
    let summary = text("summary");
    let run_line = |doc: &serde_json::Value| {
        let job = field(doc, "job_id");
        if doc["schema"] == "rounds.pending/1" {
            format!("{job} queued\n")
        } else {
            let path = tmp.join("runs").join(job).join("result.json");
            format!("{job}: {} ({})\n", field(doc, "summary"), path.display())
        }
    };
    let rendered = match text("schema") {
        "rounds.error/1" => String::new(),
        "rounds.version/1" => format!(
            "{} {} ({})\n",
            text("binary"),
            text("crate_version"),
            doc["tool_id"].as_str().unwrap_or("dev")
        ),
        "rounds.migration-list/1" => rows("rows")
            .map(|row| format!("{} {}\n", field(row, "status"), field(row, "path")))
            .collect(),
        "rounds.migration-check/1" if rows("failures").count() == 0 => "Migration ledger passed\n".into(),
        "rounds.migration-check/1" => rows("failures")
            .map(|row| {
                format!(
                    "{} {} — {}\n",
                    field(row, "check"),
                    field(row, "path"),
                    field(row, "detail")
                )
            })
            .collect(),
        "rounds.result/1" => match cmd {
            "result" => format!("{job}: {summary}\n"),
            "gate" | "submit" => format!(
                "{job} {} {summary} {}\n",
                field(&doc["inputs"], "tree"),
                doc["gate"]["cache"]["hit"]
            ),
            "build" => line("summary"),
            "run" => run_line(&doc),
            _ => format!("{job} {summary}\n"),
        },
        "rounds.pending/1" if cmd == "result" => format!("{job}: {}\n", text("state")),
        "rounds.pending/1" if cmd == "run" => run_line(&doc),
        "rounds.result-list/1" if cmd == "run" => rows("results").map(run_line).collect(),
        "rounds.result-verify/1" if doc["exit_code"] == 0 => format!("{id}: verified\n"),
        "rounds.result-verify/1" => format!("{id}: {} invalid entries\n", rows("bad").count()),
        "rounds.recover/1" => format!("{} {job}\n", text("outcome")),
        "rounds.work/1" => line("path"),
        "rounds.work-drop/1" => format!("dropped {}\n", text("path")),
        "rounds.work-list/1" => rows("clones").map(|row| format!("{}\n", field(row, "path"))).collect(),
        "rounds.work-status/1" => format!(
            "{}: HEAD {}, {} staged, {} unstaged, {} untracked\n",
            text("path"),
            text("head"),
            rows("staged").count(),
            rows("unstaged").count(),
            rows("untracked").count()
        ),
        "rounds.which/1" => {
            let allocation: rounds_core::versions::Allocation =
                serde_json::from_value(doc["registry"].clone()).map_err(std::io::Error::other)?;
            format!(
                "{}\n",
                serde_json::to_string(&allocation).map_err(std::io::Error::other)?
            )
        }
        "rounds.status/1" if rows("attention").count() == 0 => "No entries need attention\n".into(),
        "rounds.status/1" => rows("attention")
            .map(|row| {
                let kind = field(row, "kind");
                let detail = row["detail"]["message"].as_str().filter(|_| kind == "slot");
                let detail = detail.map_or_else(String::new, |message| format!(": {message}"));
                format!("{kind} {} {}{detail}\n", field(row, "id"), field(row, "reason"))
            })
            .collect(),
        "rounds.queue-refs/1" => rows("refs")
            .map(|row| {
                let record = &row["record"];
                let native = row["native"]
                    .as_array()
                    .into_iter()
                    .flatten()
                    .map(|job| job["status"].as_str().unwrap_or("-"))
                    .collect::<Vec<_>>()
                    .join(",");
                format!(
                    "{} {} gate {} review {} native {} merge {}\n",
                    field(record, "ref"),
                    field(record, "state"),
                    field(record, "gate_job"),
                    row["latest_review"]["verdict"].as_str().unwrap_or("-"),
                    if native.is_empty() { "-" } else { &native },
                    row["merge_status"].as_str().unwrap_or("-")
                )
            })
            .collect(),
        "rounds.review-ack/1" => line("review_id"),
        "rounds.review-list/1" => rows("reviews")
            .map(|row| format!("{}\n", field(row, "review_id")))
            .collect(),
        "rounds.submit/1" => line("ref"),
        "rounds.gc/1" if doc["board_error"].is_object() => {
            let board = &doc["board_error"];
            return Err(error(
                4,
                format!("board read for card {}: {}", board["card"], field(board, "detail")),
            ));
        }
        "rounds.gc/1" => {
            let mut output = String::new();
            if let Some(bytes) = doc["bytes"].as_object() {
                output.extend(bytes.iter().map(|(category, bytes)| format!("{category}\t{bytes}\n")));
            }
            if let Some(before) = doc["main_moved"]["before"].as_str() {
                let after = doc["main_moved"]["after"].as_str().unwrap_or("absent");
                output.push_str(&format!(
                    "skip artifacts and build results: main-moved {before} {after}\n"
                ));
            }
            output.extend(rows("removals").map(|row| {
                let target = row["ref"]
                    .as_str()
                    .or_else(|| row["path"].as_str())
                    .unwrap_or(field(row, "id"));
                format!("{target}\t{}\n", field(row, "reason"))
            }));
            output
        }
        "rounds.toolchain-list/1" => format!("{} toolchains\n", rows("toolchains").count()),
        "rounds.toolchain/1" if sub == "verify" && doc["exit_code"] == 0 => {
            let name = args
                .get(2)
                .map_or_else(|| text("digest").into(), |arg| arg.to_string_lossy());
            format!("Verified toolchain {name}\n")
        }
        "rounds.toolchain/1" if sub == "verify" => {
            let reason = doc["mismatches"][0].as_str().unwrap_or_default();
            let code = if doc["exit_code"] == 2 { 2 } else { 4 };
            return Err(error(code, reason.strip_prefix("refused: ").unwrap_or(reason)));
        }
        "rounds.custody-show/1" if doc["taken"] == true => format!(
            "Custody taken by {} (Edi seq {})\n",
            doc["custody"]["agent"].as_str().unwrap_or("unknown"),
            doc["custody"]["edi_seq"]
        ),
        "rounds.custody-show/1" => "Custody not taken\n".into(),
        _ if cmd == "queue" && doc.get("waiting").is_some() => super::serve::queue_summary(&doc),
        _ if cmd == "toolchain" && sub == "mesa-prepare" => format!("Prepared Mesa: {}\n", text("preparation")),
        _ if cmd == "self" && sub == "deploy-host" => format!("deployed {}\n", text("tool_id")),
        _ if cmd == "custody" && sub == "take" => format!("custody taken (Edi seq {})\n", doc["edi_seq"]),
        #[cfg(target_os = "linux")]
        _ if matches!(cmd, "slot" | "child") && sub == "status" => {
            if let Some(slots) = doc["slots"].as_array() {
                slots.iter().map(super::run::managed::slot_summary).collect()
            } else {
                super::run::managed::slot_summary(&doc)
            }
        }
        _ if cmd == "base" && sub == "publish" => line("message"),
        _ => output,
    };
    Ok(rendered)
}

fn field<'a>(document: &'a serde_json::Value, key: &str) -> &'a str {
    document[key].as_str().unwrap_or_default()
}

pub(super) fn version_output(json: bool) -> Result<String, Error> {
    let version = Version {
        schema: "rounds.version/1",
        binary: "rounds",
        crate_version: env!("CARGO_PKG_VERSION"),
        tool_id: option_env!("ROUNDS_TOOL_ID"),
        commit: option_env!("ROUNDS_TOOL_COMMIT"),
        rust_toolchain: option_env!("ROUNDS_RUST_TOOLCHAIN_DIGEST"),
    };
    let output = json_output(&version)?;
    if json {
        Ok(output)
    } else {
        render_human(Path::new("tmp"), &["version".into()], output)
    }
}

pub(super) fn command_usage(command: Option<&str>) -> Cow<'static, str> {
    if command == Some("result") {
        return super::result::USAGE.into();
    }
    let lines: Vec<_> = crate::COMMAND_HELP
        .iter()
        .copied()
        .filter(|line| line.split_ascii_whitespace().nth(1) == command)
        .collect();
    match lines.as_slice() {
        [] => USAGE.into(),
        [line] => (*line).into(),
        _ => lines.join("\n").into(),
    }
}

pub(super) fn error_document<'a>(error: &'a Error, usage: &'a str) -> ErrorDocument<'a> {
    let name = match error.code {
        2 => "refused",
        3 => "invalid",
        4 => "infra",
        6 => "conflict",
        64 => "usage",
        _ => "internal",
    };
    let (job_id, detail) = match &error.detail {
        Some(work::ErrorDetail::KeptPaintJob { job_id }) => (Some(job_id.as_str()), None),
        detail => (None, detail.as_ref()),
    };
    ErrorDocument {
        schema: "rounds.error/1",
        exit_code: error.code,
        name,
        reason: &error.reason,
        usage: (error.code == 64).then_some(usage),
        job_id,
        detail,
    }
}

#[test]
fn kept_paint_job_has_top_level_job_id() {
    let job_id = "run-20261207T072815Z-5aaade67";
    let mut failure = error(70, "paint disposition is unresolved");
    failure.detail = Some(work::ErrorDetail::KeptPaintJob { job_id: job_id.into() });
    let json = serde_json::to_value(error_document(&failure, USAGE)).unwrap();
    assert_eq!(json["name"], "internal");
    assert_eq!(json["job_id"], job_id);
    assert!(json["detail"].is_null());
}

pub(super) fn human_error(error: &Error, usage: &str) -> String {
    if error.code == 64 {
        format!("usage: {usage}\n")
    } else {
        let doc = error_document(error, usage);
        let prefix = if matches!(error.code, 4 | 6) { "error" } else { doc.name };
        format!("{prefix}: {}\n", error.reason)
    }
}

fn report(json: bool, error: &Error, usage: &str) -> u8 {
    if json {
        match emit(&error_document(error, usage)) {
            Ok(()) => error.code,
            Err(error) => {
                eprintln!("internal: {}", error.reason);
                70
            }
        }
    } else {
        eprint!("{}", human_error(error, usage));
        error.code
    }
}

fn emit(value: &impl Serialize) -> Result<(), Error> {
    let json = serde_json::to_string_pretty(value).map_err(|e| error(70, e.to_string()))?;
    println!("{json}");
    Ok(())
}

pub(super) fn is_host_admission_resume(args: &[impl AsRef<OsStr>]) -> bool {
    matches!(args, [cmd, action, flag, _]
        if cmd.as_ref() == "host-admission" && action.as_ref() == "resume" && flag.as_ref() == "--reason")
}

fn is_quarantine_release(args: &[OsString]) -> bool {
    matches!(args, [cmd, action, _, flag, _]
        if cmd == "slot" && action == "quarantine-release" && flag == "--reason")
}

fn parse(args: &[OsString]) -> Result<Command<'_>, Error> {
    #[cfg(target_os = "linux")]
    if let [command, rest @ ..] = args
        && command == "self"
    {
        return super::self_tool::parse(rest).map(Command::SelfTool);
    }
    #[cfg(target_os = "linux")]
    if let [command, rest @ ..] = args
        && command == "merge"
    {
        return Ok(Command::Merge(rest));
    }
    if is_quarantine_release(args) {
        let slot = args[2].to_str().ok_or_else(|| error(64, "invalid slot"))?;
        let reason = args[4].to_str().ok_or_else(|| error(64, "invalid reason"))?;
        return Ok(Command::QuarantineRelease(slot, reason));
    }
    #[cfg(target_os = "linux")]
    if args
        .first()
        .is_some_and(|arg| arg == "base" || arg == "slot" || arg == "custody")
        || matches!(args, [command, sub, ..] if command == "child" && matches!(sub.to_str(), Some("start" | "reset" | "stop" | "status")))
    {
        return super::run::managed::parse(args).map(Command::Managed);
    }

    if let [command, sub, tail @ ..] = args
        && command == "child"
        && sub == "runner-check"
    {
        return super::runner_check::parse(tail)
            .map(Command::RunnerCheck)
            .map_err(|err| error(64, err.to_string()));
    }
    if is_host_admission_resume(args) {
        let reason = args[3].to_str().ok_or_else(|| error(64, "invalid reason"))?;
        return Ok(Command::HostAdmissionResume(reason));
    }
    if args == ["gc"] || args == ["gc", "--apply"] {
        return Ok(Command::Gc(args.len() == 2));
    }
    if args == ["gc", "--report"] {
        return Ok(Command::UsageReport);
    }
    match args {
        [command] if command == "status" => return Ok(Command::Overview),
        [command, sub, tail @ ..]
            if command == "submit" || command == "review" || (command == "queue" && sub == "refs") =>
        {
            return super::handoff::parse(command, sub, tail).map(Command::Handoff);
        }
        [command, tail @ ..] if command == "queue" => return Ok(Command::Queue(tail)),
        [command, tail @ ..] if command == "run" => return Ok(Command::Run(tail)),
        _ => (),
    }
    let [command, sub, tail @ ..] = args else {
        return Err(error(64, "expected a subcommand"));
    };
    if command == "build"
        && sub == "--which"
        && let [version] = tail
        && let Some(version) = version.to_str().filter(|_| is_path(version))
    {
        return Ok(Command::Which(version));
    }
    if command == "recover"
        && sub == "--retry"
        && let [id] = tail
        && let Some(id) = id.to_str().filter(|id| rounds_core::job::job_id_kind(id).is_some())
    {
        return Ok(Command::Retry(id));
    }
    if command == "result" {
        return super::result::parse(&args[1..]).map(Command::Result);
    }
    if command == "migration"
        && let Some(sub @ ("check" | "list")) = sub.to_str()
    {
        let filter_flag = if sub == "check" { "--cutover" } else { "--open" };
        let mut filter = false;
        let mut tree = None;
        let mut tail = tail;
        loop {
            match tail {
                [] => {
                    let tree = tree.unwrap_or("main");
                    return Ok(if sub == "check" {
                        Command::Migration { tree, cutover: filter }
                    } else {
                        Command::MigrationList { tree, open: filter }
                    });
                }
                [flag, rest @ ..] if flag == filter_flag && !filter => {
                    filter = true;
                    tail = rest;
                }
                [flag, value, rest @ ..] if flag == "--tree" && tree.is_none() && is_path(value) => {
                    tree = Some(value.to_str().ok_or_else(|| error(64, "invalid tree argument"))?);
                    tail = rest;
                }
                _ => return Err(error(64, format!("invalid migration {sub} arguments"))),
            }
        }
    }
    #[cfg(target_os = "linux")]
    if command == "build" && sub == "--compare" {
        let [_, _, options @ ..] = tail else {
            return Err(error(64, "expected --compare <base-tree> <tree>"));
        };
        let tree_arg = |index: usize| {
            tail.get(index)
                .filter(|arg| is_path(arg))
                .and_then(|arg| arg.to_str())
                .ok_or_else(|| error(64, "expected --compare <base-tree> <tree>"))
        };
        let mut profiles = Vec::new();
        let (pairs, remainder) = options.as_chunks();
        if !remainder.is_empty() {
            return Err(error(64, "expected --profile <name>"));
        }
        for [flag, name] in pairs {
            if flag != "--profile" {
                return Err(error(64, "invalid compare option"));
            }
            profiles.push(
                name.to_str()
                    .filter(|_| is_path(name))
                    .ok_or_else(|| error(64, "expected --profile <name>"))?,
            );
        }
        return Ok(Command::Build(rounds_core::build::Request {
            tree: tree_arg(1)?,
            profile: "",
            compare: Some(rounds_core::build::Compare {
                base: tree_arg(0)?,
                profiles,
            }),
            verify_repro: false,
            no_wait: false,
        }));
    }
    #[cfg(target_os = "linux")]
    if command == "build" && is_path(sub) {
        let tree = sub.to_str().ok_or_else(|| error(64, "tree must be UTF-8"))?;
        let (mut verify_repro, mut no_wait, mut profile) = (false, false, None);
        let mut options = tail.iter();
        while let Some(option) = options.next() {
            match option.to_str() {
                Some("--verify-repro") if !verify_repro => verify_repro = true,
                Some("--no-wait") if !no_wait => no_wait = true,
                Some("--profile") if profile.is_none() => {
                    profile = options
                        .next()
                        .filter(|name| is_path(name))
                        .and_then(|name| name.to_str());
                    if profile.is_none() {
                        return Err(error(64, "expected --profile <name>"));
                    }
                }
                _ => return Err(error(64, "invalid build option")),
            }
        }
        let profile = profile.ok_or_else(|| error(64, "expected --profile <name>"))?;
        return Ok(Command::Build(rounds_core::build::Request {
            tree,
            profile,
            compare: None,
            verify_repro,
            no_wait,
        }));
    }
    if command != "work" {
        return Err(error(64, "invalid command"));
    }
    match (sub.to_str(), tail) {
        (Some("start"), [card]) => start_args(card, None),
        (Some("start"), [card, flag, reference]) if flag == "--ref" => {
            let reference = reference
                .to_str()
                .filter(|s| work::valid_queue_ref(s))
                .ok_or_else(|| error(64, "invalid queue ref"))?;
            start_args(card, Some(reference))
        }
        (Some("list"), []) => Ok(Command::List),
        (Some("status"), []) => Ok(Command::Status(None)),
        (Some("status"), [path]) if is_path(path) => Ok(Command::Status(Some(path))),
        (Some("drop"), [path]) if is_path(path) => Ok(Command::Drop(path, false)),
        (Some("drop"), [path, flag]) if is_path(path) && flag == "--discard" => Ok(Command::Drop(path, true)),
        _ => Err(error(64, "invalid work arguments")),
    }
}

fn is_path(path: &OsStr) -> bool {
    !path.is_empty() && !path.as_encoded_bytes().starts_with(b"-")
}

fn start_args<'a>(card: &OsStr, reference: Option<&'a str>) -> Result<Command<'a>, Error> {
    card.to_str()
        .and_then(work::parse_card)
        .map(|card| Command::Start(card, reference))
        .ok_or_else(|| error(64, "invalid card"))
}

pub(super) fn installed_root(executable: &Path) -> Option<&Path> {
    let id = executable.parent()?;
    let tool = id.parent()?;
    let tmp = tool.parent()?;
    (tool.file_name()? == "tool" && tmp.file_name()? == "tmp")
        .then(|| tmp.parent())
        .flatten()
}

pub(super) fn same_root(a: &Path, b: &Path) -> std::io::Result<bool> {
    use std::os::unix::fs::MetadataExt;
    let a = a.metadata()?;
    let b = b.metadata()?;
    Ok((a.dev(), a.ino()) == (b.dev(), b.ino()))
}

fn resolve_root(explicit: Option<&Path>) -> Result<PathBuf, Error> {
    let here = std::env::current_exe()?.canonicalize()?;
    let installed = installed_root(&here);
    let env = std::env::var_os("ROUNDS_ROOT");
    let requested = explicit
        .or_else(|| env.as_deref().map(Path::new))
        .or(installed)
        .ok_or_else(|| error(2, "workspace root is required"))?;
    let root = requested.canonicalize()?;
    if let Some(installed) = installed
        && !same_root(&root, installed)?
    {
        let rehearsals = installed.join("tmp/rehearsal");
        if !root.starts_with(&rehearsals) || root == rehearsals {
            return Err(error(2, "workspace is outside the rehearsal root"));
        }
    }
    Ok(root)
}

pub(super) fn json_output(value: &impl Serialize) -> Result<String, Error> {
    let mut output = serde_json::to_string_pretty(value).map_err(|e| error(70, e.to_string()))?;
    output.push('\n');
    Ok(output)
}

fn execute(state: &State, caller: &Caller, command: Command<'_>, json: bool) -> Result<String, Error> {
    match command {
        Command::Retry(_) | Command::Result(_) | Command::RunnerCheck(_) => {
            unreachable!("command returns its own exit code")
        }
        #[cfg(target_os = "linux")]
        Command::SelfTool(_) => unreachable!("self has its own exit code"),
        #[cfg(target_os = "linux")]
        Command::Merge(_) => unreachable!("merge has its own verdict exit code"),
        #[cfg(target_os = "linux")]
        Command::Managed(_) => unreachable!("managed jobs use their own result envelope"),
        Command::Gc(_) => unreachable!("command returns its own exit code"),
        Command::UsageReport => {
            let bytes = state.usage_by_category()?;
            if json {
                json_output(&GcDocument {
                    bytes: Some(bytes),
                    ..GcDocument::new(0)
                })
            } else {
                Ok(bytes
                    .into_iter()
                    .map(|(category, bytes)| format!("{category}\t{bytes}\n"))
                    .collect())
            }
        }
        Command::Overview => {
            let mut status = job::status(state)?;
            status.attention.extend(super::result::expired_posts(state)?);
            status.attention.sort_by(|a, b| (&a.kind, &a.id).cmp(&(&b.kind, &b.id)));
            if json {
                json_output(&status)
            } else if status.attention.is_empty() {
                Ok("No entries need attention\n".into())
            } else {
                Ok(status
                    .attention
                    .iter()
                    .map(|entry| {
                        if entry.kind == "slot"
                            && let Some(message) = entry.message()
                        {
                            format!("{} {} {}: {message}\n", entry.kind, entry.id, entry.reason)
                        } else {
                            format!("{} {} {}\n", entry.kind, entry.id, entry.reason)
                        }
                    })
                    .collect())
            }
        }
        Command::Queue(args) => super::serve::queue_command(state, caller, args, json),
        Command::HostAdmissionResume(reason) => {
            rounds_core::queue::host_admission_resume(state, caller, reason).map_err(super::serve::queue_error)?;
            Ok(String::new())
        }
        Command::QuarantineRelease(..) => unreachable!("quarantine release uses the guarded dispatch path"),
        Command::Run(_) | Command::Migration { .. } | Command::MigrationList { .. } | Command::Handoff(_) => {
            unreachable!("migration has its own verdict exit code")
        }
        #[cfg(target_os = "linux")]
        Command::Build(_) => unreachable!("build jobs use their own result envelope"),
        Command::Which(version) => {
            if caller.role == Role::Publisher {
                return Err(error(2, "role publisher may not call build --which"));
            }
            let found = versions::which(state, version)
                .map_err(|err| error(4, err.to_string()))?
                .ok_or_else(|| error(2, format!("unknown version {version}")))?;
            if json {
                json_output(&found)
            } else {
                let row = serde_json::to_string(&found.registry).map_err(|e| error(70, e.to_string()))?;
                Ok(format!("{row}\n"))
            }
        }
        Command::Start(card, reference) => {
            let result = work::start(state, caller, card, reference)?;
            if json {
                json_output(&result)
            } else {
                Ok(format!("{}\n", result.path.display()))
            }
        }
        Command::Status(path) => {
            let path = work::absolute(path.unwrap_or_else(|| OsStr::new(".")))?;
            let result = work::status(state, caller, &path)?;
            if json {
                json_output(&result)
            } else {
                Ok(format!("{}\n", result.summary()))
            }
        }
        Command::List => {
            let result = work::list(state, caller)?;
            if json {
                json_output(&result)
            } else {
                Ok(result
                    .clones
                    .into_iter()
                    .map(|clone| format!("{}\n", clone.path.display()))
                    .collect())
            }
        }
        Command::Drop(path, discard) => {
            let path = work::absolute(path)?;
            let result = work::drop_clone(state, caller, &path, discard)?;
            if json {
                json_output(&result)
            } else {
                Ok(format!("dropped {}\n", result.path.display()))
            }
        }
    }
}

#[cfg(target_os = "linux")]
pub(super) fn scheduled_build_request(args: &[OsString]) -> Result<rounds_core::build::Request<'_>, Error> {
    match parse(args)? {
        Command::Build(request) => Ok(request),
        _ => Err(error(64, "expected scheduled build arguments")),
    }
}

#[cfg(target_os = "linux")]
fn execute_build(
    state: &State,
    caller: &Caller,
    request: rounds_core::build::Request<'_>,
    json: bool,
    job_id: &mut Option<String>,
) -> Result<(String, u8), Error> {
    use rounds_core::build;
    if caller.role == Role::Publisher {
        return Err(error(2, "role publisher may not call build"));
    }
    let rounds = std::env::current_exe()?.canonicalize()?;
    let path = rounds.with_file_name("config").join("rounds.toml");
    let config: toml::Value =
        toml::from_str(&std::fs::read_to_string(path)?).map_err(|err: toml::de::Error| error(2, err.to_string()))?;
    let settings = BuildSettings::load(rounds, &config)?;
    if request.no_wait {
        let pending = build::enqueue(state, caller, &settings.config(), &request)?;
        return Ok((json_output(&pending)?, 7));
    }
    let document = build::execute(state, caller, &settings.config(), &request)?;
    *job_id = Some(document.job_id.clone());
    let output = if json {
        json_output(&document)?
    } else {
        format!("{}\n", document.summary)
    };
    Ok((output, document.exit_code))
}

#[cfg(target_os = "linux")]
pub(super) struct BuildSettings {
    rounds: std::path::PathBuf,
    digest: String,
    jobs: u32,
    tool: rounds_core::result::Tool,
}

#[cfg(target_os = "linux")]
impl BuildSettings {
    pub(super) fn load(rounds: std::path::PathBuf, config: &toml::Value) -> Result<Self, Error> {
        use rounds_core::result::Tool;
        let installed = rounds.parent().ok_or_else(|| error(70, "binary has no parent"))?;
        let digest = config
            .get("toolchain")
            .and_then(|table| table.get("driver"))
            .and_then(toml::Value::as_str)
            .ok_or_else(|| error(2, "missing [toolchain].driver"))?;
        let jobs = config
            .get("budget")
            .and_then(|table| table.get("build_jobs"))
            .and_then(toml::Value::as_integer)
            .and_then(|value| u32::try_from(value).ok())
            .filter(|value| *value > 0)
            .ok_or_else(|| error(2, "invalid [budget].build_jobs"))?;
        let tool = Tool {
            tool_id: installed.file_name().unwrap_or_default().to_string_lossy().into(),
            commit: option_env!("ROUNDS_TOOL_COMMIT")
                .or(option_env!("ROUNDS_COMMIT"))
                .unwrap_or_default()
                .into(),
            binary_sha256: rounds_core::sha256_file(&rounds)?,
            rust_toolchain: toml::from_str::<toml::Value>(include_str!("../../../../rust-toolchain.toml"))
                .map_err(|err| error(70, err.to_string()))?["toolchain"]["channel"]
                .as_str()
                .ok_or_else(|| error(70, "missing Rust toolchain channel"))?
                .into(),
        };
        Ok(Self {
            rounds,
            digest: digest.into(),
            jobs,
            tool,
        })
    }

    pub(super) fn config(&self) -> rounds_core::build::Config<'_> {
        rounds_core::build::Config {
            rounds: &self.rounds,
            digest: &self.digest,
            jobs: self.jobs,
            tool: self.tool.clone(),
        }
    }

    pub(super) fn jobs(&self) -> u32 {
        self.jobs
    }
}

#[derive(Serialize)]
struct GcDocument {
    schema: &'static str,
    #[serde(flatten, skip_serializing_if = "Option::is_none")]
    report: Option<gc::Report>,
    #[serde(skip_serializing_if = "Option::is_none")]
    bytes: Option<std::collections::BTreeMap<&'static str, u64>>,
    #[serde(skip_serializing_if = "Option::is_none")]
    board_error: Option<work::BoardErrorDetail>,
    exit_code: u8,
}

impl GcDocument {
    fn new(exit_code: u8) -> Self {
        Self {
            schema: "rounds.gc/1",
            report: None,
            bytes: None,
            board_error: None,
            exit_code,
        }
    }
}

fn execute_gc(state: &State, root: &Path, caller: &Caller, apply: bool, json: bool) -> Result<(String, u8), Error> {
    if apply && !matches!(caller.role, Role::Coordinator | Role::Owner) {
        return Err(error(2, "role may not call gc --apply"));
    }
    let exe = std::env::current_exe()?.canonicalize()?;
    let config = if installed_root(&exe).is_some() {
        exe.with_file_name("config").join("rounds.toml")
    } else {
        root.join("src/tools/rounds/config/rounds.toml")
    };
    let report = match gc::collect_live(state, &ConfiguredBoard, &config, apply) {
        Ok(report) => report,
        Err(error) => {
            if json && let Some(work::ErrorDetail::Board { board_error }) = error.detail {
                let document = GcDocument {
                    report: Some(gc::Report {
                        removals: Vec::new(),
                        main_moved: None,
                    }),
                    board_error: Some(board_error),
                    ..GcDocument::new(error.code)
                };
                return Ok((json_output(&document)?, error.code));
            }
            return Err(error);
        }
    };
    let output = if json {
        json_output(&GcDocument {
            report: Some(report),
            ..GcDocument::new(0)
        })?
    } else {
        let mut output = String::new();
        if let Some(moved) = report.main_moved {
            output.push_str(&format!(
                "skip artifacts and build results: main-moved {} {}\n",
                moved.before,
                moved.after.as_deref().unwrap_or("absent")
            ));
        }
        output.extend(
            report
                .removals
                .iter()
                .map(|item| format!("{}\t{}\n", item.target(), item.reason)),
        );
        output
    };
    Ok((output, 0))
}

struct ConfiguredBoard;

impl rounds_core::board::Board for ConfiguredBoard {
    fn card_column(&self, card: u32) -> Result<rounds_core::board::CardRead, rounds_core::board::BoardError> {
        #[derive(serde::Deserialize)]
        struct Config {
            board: rounds_core::board::T3KbBoard,
        }
        let error = |detail| rounds_core::board::BoardError::Unparsable { detail };
        let executable = std::env::current_exe().map_err(|cause| error(cause.to_string()))?;
        installed_root(&executable).ok_or_else(|| error("board reads require an installed binary".into()))?;
        let source = std::fs::read_to_string(executable.with_file_name("config").join("rounds.toml"))
            .map_err(|cause| error(cause.to_string()))?;
        let config: Config = toml::from_str(&source).map_err(|cause| error(cause.to_string()))?;
        config.board.card_column(card)
    }
}

#[cfg(test)]
mod run_output_tests {
    use super::*;

    #[test]
    fn completed_run_reports_job_and_result_path_in_both_outcomes() {
        let tmp = Path::new("/workspace/tmp");
        for (job, summary) in [
            ("run-20261208T002059Z-495ace74", "run failed"),
            ("run-20261208T002059Z-6cc3b348", "run passed"),
        ] {
            let output = serde_json::json!({
                "schema": "rounds.result/1",
                "job_id": job,
                "summary": summary
            });
            assert_eq!(
                render_human(tmp, &["run".into()], output.to_string()).unwrap(),
                format!("{job}: {summary} (/workspace/tmp/runs/{job}/result.json)\n")
            );
        }
    }
}
