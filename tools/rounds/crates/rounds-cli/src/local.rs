use rounds_core::job::{self, ShownResult};
use rounds_core::recovery::Registry;
use rounds_core::result::{Caller, Role};
use rounds_core::state::State;
use rounds_core::versions;
use rounds_core::work::{self, Error};
use serde::Serialize;
use std::ffi::{OsStr, OsString};
use std::path::{Path, PathBuf};

pub const USAGE: &str = "rounds work start <card> [--ref <queue-ref>]\nrounds work status [<path>]\nrounds work list\nrounds work drop <path> [--discard]\nrounds build --which <version>\nrounds toolchain <import|verify|list>\nrounds recover --retry <job-id>\nrounds status\nrounds result show <job-id>\nrounds gen list | <name> [--check] [--path <work-clone>]";

#[derive(Serialize)]
struct ErrorDocument<'a> {
    schema: &'static str,
    exit_code: u8,
    name: &'static str,
    reason: &'a str,
    usage: Option<&'static str>,
    job_id: Option<&'static str>,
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
    Which(&'a str),
    Retry(&'a str),
    Overview,
    ResultShow(&'a str),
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
    run_inner(args, false)
}

#[cfg(target_os = "linux")]
pub(crate) const IMPORT_WORKER: &str = "--rounds-import-worker";

#[cfg(target_os = "linux")]
pub fn import_worker(args: &[OsString]) -> u8 {
    rounds_core::toolchain::monitor_import_supervisor();
    run_inner(args, true)
}

fn run_inner(args: &[OsString], _import_worker: bool) -> u8 {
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
    if json && args_left == ["--version"] {
        return match emit(&Version {
            schema: "rounds.version/1",
            binary: "rounds",
            crate_version: env!("CARGO_PKG_VERSION"),
            tool_id: None,
            commit: None,
            rust_toolchain: None,
        }) {
            Ok(()) => 0,
            Err(error) => report(json, &error),
        };
    }
    let result = (|| {
        #[cfg(target_os = "linux")]
        let toolchain = match args_left {
            [command, rest @ ..] if command == "toolchain" || command == "gen" => Some((command, rest)),
            _ => None,
        };
        #[cfg(not(target_os = "linux"))]
        let toolchain: Option<(&OsString, &[OsString])> = None;
        let command = if toolchain.is_none() {
            Some(parse(args_left)?)
        } else {
            None
        };
        let root = resolve_root(root)?;
        let state = State::open_with_registry(&root, Registry::new(vec![]))?;
        let caller = caller()?;
        #[cfg(target_os = "linux")]
        if toolchain.is_some_and(|(name, args)| name == "toolchain" && args.first().is_some_and(|arg| arg == "import"))
            && !_import_worker
        {
            use std::process::Command;
            let mut worker = Command::new(std::env::current_exe()?);
            worker.arg(IMPORT_WORKER).args(args);
            match rounds_core::toolchain::watch_import(&mut worker, rounds_core::toolchain::IMPORT_TIMEOUT) {
                Ok(code) => return Ok((String::new(), code)),
                Err(error) => {
                    let argv = args
                        .iter()
                        .map(|arg| arg.to_string_lossy().into_owned())
                        .collect::<Vec<_>>();
                    state.audit(&caller, None, &argv, 4)?;
                    return Err(self::error(4, error.to_string()));
                }
            }
        }
        #[cfg(target_os = "linux")]
        if _import_worker
            && !toolchain
                .is_some_and(|(name, args)| name == "toolchain" && args.first().is_some_and(|arg| arg == "import"))
        {
            return Err(error(64, "expected toolchain import"));
        }
        let result = match command {
            Some(Command::Retry(id)) => rounds_core::job::recover_retry(&state, &caller, id).and_then(|result| {
                let output = if json {
                    json_output(&result)?
                } else {
                    format!("{} {id}\n", result.outcome)
                };
                Ok((output, result.exit_code))
            }),
            Some(Command::ResultShow(id)) => job::show_result(&state, id).and_then(|result| {
                let (summary, code) = match &result {
                    ShownResult::Complete(doc) => (doc.summary.as_str(), doc.exit_code),
                    ShownResult::Pending { state, .. } => (*state, 7),
                };
                Ok((
                    if json {
                        json_output(&result)?
                    } else {
                        format!("{summary}\n")
                    },
                    code,
                ))
            }),
            Some(command) => execute(&state, &caller, command, json).map(|output| (output, 0)),
            #[cfg(target_os = "linux")]
            None => match toolchain.unwrap() {
                (name, rest) if name == "gen" => super::r#gen::execute(&state, &caller, rest),
                (_, rest) => super::toolchain::execute(&state, &root, &caller, rest, json),
            },
            #[cfg(not(target_os = "linux"))]
            None => unreachable!("toolchain commands are Linux-only"),
        };
        let argv = args
            .iter()
            .map(|arg| arg.to_string_lossy().into_owned())
            .collect::<Vec<_>>();
        let code = result.as_ref().map_or_else(|error| error.code, |(_, code)| *code);
        state.audit(&caller, None, &argv, code)?;
        result
    })();
    match result {
        Ok((output, code)) => {
            print!("{output}");
            code
        }
        Err(error) => report(json, &error),
    }
}

fn report(json: bool, error: &Error) -> u8 {
    let name = match error.code {
        2 => "refused",
        4 => "infra",
        6 => "conflict",
        64 => "usage",
        _ => "internal",
    };
    if json {
        let doc = ErrorDocument {
            schema: "rounds.error/1",
            exit_code: error.code,
            name,
            reason: &error.reason,
            usage: (error.code == 64).then_some(USAGE),
            job_id: None,
            detail: error.detail.as_ref(),
        };
        match emit(&doc) {
            Ok(()) => error.code,
            Err(error) => {
                eprintln!("internal: {}", error.reason);
                70
            }
        }
    } else {
        if error.code == 64 {
            eprintln!("usage: {USAGE}");
        } else {
            let prefix = if matches!(error.code, 4 | 6) { "error" } else { name };
            eprintln!("{prefix}: {}", error.reason);
        }
        error.code
    }
}

fn emit(value: &impl Serialize) -> Result<(), Error> {
    let json = serde_json::to_string_pretty(value).map_err(|e| error(70, e.to_string()))?;
    println!("{json}");
    Ok(())
}

fn parse(args: &[OsString]) -> Result<Command<'_>, Error> {
    if args == ["status"] {
        return Ok(Command::Overview);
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
    if command == "result"
        && sub == "show"
        && let [id] = tail
        && let Some(id) = id.to_str().filter(|id| job::job_id_kind(id).is_some())
    {
        return Ok(Command::ResultShow(id));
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

fn resolve_root(explicit: Option<&Path>) -> Result<PathBuf, Error> {
    let here = std::env::current_exe()?.canonicalize()?;
    let installed = here.parent().and_then(|id| {
        let tool = id.parent()?;
        let tmp = tool.parent()?;
        (tool.file_name()? == "tool" && tmp.file_name()? == "tmp")
            .then(|| tmp.parent())
            .flatten()
    });
    let env = std::env::var_os("ROUNDS_ROOT");
    let requested = explicit
        .or_else(|| env.as_deref().map(Path::new))
        .or(installed)
        .ok_or_else(|| error(2, "workspace root is required"))?;
    let root = requested.canonicalize()?;
    if let Some(installed) = installed
        && root != installed
    {
        let rehearsals = installed.join("tmp/rehearsal");
        if !root.starts_with(&rehearsals) || root == rehearsals {
            return Err(error(2, "workspace is outside the rehearsal root"));
        }
    }
    Ok(root)
}

fn caller() -> Result<Caller, Error> {
    let role = match std::env::var("ROUNDS_ROLE").as_deref() {
        Ok("worker") => Role::Worker,
        Ok("fixer") => Role::Fixer,
        Ok("reviewer") => Role::Reviewer,
        Ok("coordinator") => Role::Coordinator,
        Ok("publisher") => Role::Publisher,
        Ok("owner") => Role::Owner,
        _ => return Err(error(2, "valid ROUNDS_ROLE is required")),
    };
    let agent = std::env::var("ROUNDS_AGENT").map_err(|_| error(2, "ROUNDS_AGENT is required"))?;
    let card = std::env::var_os("ROUNDS_CARD")
        .map(|card| {
            card.to_str()
                .and_then(work::parse_card)
                .ok_or_else(|| error(2, "invalid ROUNDS_CARD"))
        })
        .transpose()?;
    if agent.trim().is_empty() {
        return Err(error(2, "ROUNDS_AGENT is required"));
    }
    Ok(Caller { role, agent, card })
}

pub(super) fn json_output(value: &impl Serialize) -> Result<String, Error> {
    let mut output = serde_json::to_string_pretty(value).map_err(|e| error(70, e.to_string()))?;
    output.push('\n');
    Ok(output)
}

fn execute(state: &State, caller: &Caller, command: Command<'_>, json: bool) -> Result<String, Error> {
    match command {
        Command::Retry(_) | Command::ResultShow(_) => unreachable!("command returns its own exit code"),
        Command::Overview => {
            let status = job::status(state)?;
            if json {
                json_output(&status)
            } else if status.attention.is_empty() {
                Ok("No entries need attention\n".into())
            } else {
                Ok(status
                    .attention
                    .iter()
                    .map(|entry| format!("{} {} {}\n", entry.kind, entry.id, entry.reason))
                    .collect())
            }
        }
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
