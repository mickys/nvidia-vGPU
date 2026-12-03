use std::ffi::{OsStr, OsString};
use std::fs;
use std::io;
use std::path::{Path, PathBuf};
use std::process::ExitCode;

use super::local::{error, json_output};
use rounds_core::result::{Caller, Role};
use rounds_core::state::State;
use rounds_core::toolchain::{self, Import, Verified};
use rounds_core::work::Error;
use serde::Serialize;

#[derive(Serialize)]
#[serde(untagged)]
enum Document {
    Toolchain {
        schema: &'static str,
        #[serde(skip_serializing_if = "Option::is_none")]
        digest: Option<String>,
        #[serde(skip_serializing_if = "Option::is_none")]
        mismatches: Option<Vec<String>>,
        exit_code: u8,
    },
    List {
        schema: &'static str,
        toolchains: Vec<ToolchainRow>,
        exit_code: u8,
    },
}

#[derive(Serialize)]
struct ToolchainRow {
    name: String,
    digest: String,
    wine_base_bytes: u64,
}

pub const IMPORT_TIMEOUT: std::time::Duration = std::time::Duration::from_secs(3600);

pub fn watch_import(command: &mut std::process::Command, timeout: std::time::Duration) -> io::Result<u8> {
    use std::time::{Duration, Instant};
    let start = Instant::now();
    let mut child = command.stdin(std::process::Stdio::piped()).spawn()?;
    loop {
        if let Some(status) = child.try_wait()? {
            return status
                .code()
                .and_then(|code| u8::try_from(code).ok())
                .ok_or_else(|| io::Error::other(format!("toolchain import worker exited with {status}")));
        }
        let remaining = timeout.saturating_sub(start.elapsed());
        if remaining.is_zero() {
            child.kill()?;
            child.wait()?;
            return Err(io::Error::new(io::ErrorKind::TimedOut, "toolchain import timed out"));
        }
        std::thread::sleep(remaining.min(Duration::from_millis(25)));
    }
}

pub fn multicall(program: &OsStr, args: &[OsString]) -> Option<ExitCode> {
    use std::os::unix::process::CommandExt as _;
    use std::process::Command;
    let name = Path::new(program).file_name()?.to_str()?;
    if !matches!(name, "x86_64-w64-mingw32-gcc-posix" | "osvgpu-catgen" | "osvgpu-sign") {
        return None;
    }
    let root = std::env::var_os("ROUNDS_DRIVER_TOOLCHAIN")
        .map(PathBuf::from)
        .ok_or_else(|| io::Error::other("missing verified toolchain path"));
    let epoch = || {
        std::env::var("SOURCE_DATE_EPOCH")
            .ok()
            .and_then(|epoch| epoch.parse().ok())
    };
    let result = root.and_then(|root| {
        if matches!(name, "osvgpu-catgen" | "osvgpu-sign") {
            record_multicall(program, args)?;
        }
        match name {
            "osvgpu-catgen" => {
                let version = std::env::var("WDDM_DRIVER_VER").map_err(io::Error::other)?;
                let epoch = epoch().ok_or_else(|| io::Error::other("missing or invalid SOURCE_DATE_EPOCH"))?;
                rounds_core::catgen::generate(args, &version, epoch)
            }
            "osvgpu-sign" => {
                let options = toolchain::sign_arguments(args, epoch())?;
                Err(Command::new(root.join("bin/osslsigncode")).args(options).exec())
            }
            _ => toolchain::pthread_query(&root, args).map(|path| println!("{}", path.display())),
        }
    });
    Some(match result {
        Ok(()) => ExitCode::SUCCESS,
        Err(error) => {
            eprintln!("{error}");
            ExitCode::from(127)
        }
    })
}

fn record_multicall(program: &OsStr, args: &[OsString]) -> io::Result<()> {
    #[derive(Serialize)]
    struct Invocation<'a> {
        argv: Vec<&'a str>,
        cwd: &'a Path,
    }

    // Build::make uses this as the scratch root for both build views.
    let Some(scratch) = std::env::var_os("CCACHE_BASEDIR").map(PathBuf::from) else {
        return Ok(());
    };
    let cwd = std::env::current_dir()?;
    let relative = match cwd.strip_prefix(scratch.join("src/windrivers2")) {
        Ok(path) if path.as_os_str().is_empty() => PathBuf::from("."),
        Ok(path) => path.to_owned(),
        Err(_) => Path::new("../..").join(cwd.strip_prefix(&scratch).map_err(io::Error::other)?),
    };
    let mut argv = Vec::with_capacity(args.len() + 1);
    for arg in std::iter::once(program).chain(args.iter().map(OsString::as_os_str)) {
        argv.push(arg.to_str().ok_or_else(|| refusal("multicall argv must be UTF-8"))?);
    }
    use std::io::Write as _;
    let mut line = serde_json::to_vec(&Invocation { argv, cwd: &relative })?;
    line.push(b'\n');
    let mut log = fs::OpenOptions::new()
        .create(true)
        .append(true)
        .open(scratch.join("logs/multicall.jsonl"))?;
    if log.write(&line)? != line.len() {
        return Err(io::Error::new(
            io::ErrorKind::WriteZero,
            "incomplete multicall log entry",
        ));
    }
    Ok(())
}

pub fn execute(
    state: &State,
    root: &Path,
    caller: &Caller,
    args: &[OsString],
    json: bool,
) -> Result<(String, u8), Error> {
    let result = execute_command(state, root, caller, args);
    match result {
        Ok((summary, document)) => {
            let output = if json {
                json_output(&document)?
            } else {
                format!("{summary}\n")
            };
            Ok((output, 0))
        }
        Err(err) => command_error(err, json && args.first().is_some_and(|command| command == "verify")),
    }
}

fn command_error(err: io::Error, verify_json: bool) -> Result<(String, u8), Error> {
    let code = match err.kind() {
        io::ErrorKind::InvalidInput => 64,
        io::ErrorKind::InvalidData | io::ErrorKind::NotFound => 2,
        io::ErrorKind::ArgumentListTooLong => 70,
        _ => 4,
    };
    let reason = err.to_string();
    if verify_json && matches!(code, 2 | 4) {
        let output = json_output(&Document::Toolchain {
            schema: "rounds.toolchain/1",
            digest: None,
            mismatches: Some(vec![reason]),
            exit_code: code,
        })?;
        return Ok((output, code));
    }
    Err(error(code, reason.strip_prefix("refused: ").unwrap_or(&reason)))
}

fn execute_command(state: &State, root: &Path, caller: &Caller, args: &[OsString]) -> io::Result<(String, Document)> {
    let toolchains = state.path("toolchain")?;
    match args {
        [verify, name] if verify == "verify" => verify_toolchain(&toolchains, &name.to_string_lossy()),
        [verify] if verify == "verify" => {
            let config = fs::read_to_string(root.join("src/tools/rounds/config/rounds.toml"))?;
            let config: toml::Value = config.parse().map_err(io::Error::other)?;
            let digest = config
                .get("toolchain")
                .and_then(|table| table.get("driver"))
                .and_then(toml::Value::as_str)
                .ok_or_else(|| refusal("missing [toolchain].driver"))?;
            verify_toolchain(&toolchains, digest)
        }
        [list] if list == "list" => {
            let mut rows = Vec::new();
            for entry in fs::read_dir(toolchains)? {
                let entry = entry?;
                let name = entry.file_name().to_string_lossy().into_owned();
                if name.len() != 64
                    || !name
                        .bytes()
                        .all(|byte| byte.is_ascii_digit() || (b'a'..=b'f').contains(&byte))
                    || !entry.file_type()?.is_dir()
                    || !entry.path().join("MANIFEST.sha256").is_file()
                {
                    continue;
                }
                let digest = fs::read_to_string(entry.path().join("MANIFEST.sha256"))?;
                let prefix = entry.path().join("wine-base");
                let bytes = if prefix.is_dir() {
                    toolchain::wine_base_bytes(&prefix)?
                } else {
                    0
                };
                rows.push(ToolchainRow {
                    name,
                    digest: digest.trim().to_owned(),
                    wine_base_bytes: bytes,
                });
            }
            rows.sort_unstable_by(|a, b| a.name.cmp(&b.name));
            Ok((
                format!("{} toolchains", rows.len()),
                Document::List {
                    schema: "rounds.toolchain-list/1",
                    toolchains: rows,
                    exit_code: 0,
                },
            ))
        }
        [command, staging, flag, list, tail @ ..] if command == "import" && flag == "--system-list" => {
            let note = match tail {
                [] => None,
                [flag, note] if flag == "--shader-compiler-note" => Some(note.to_string_lossy()),
                _ => return Err(usage()),
            };
            if !matches!(caller.role, Role::Coordinator | Role::Owner) {
                let role = serde_json::to_value(caller.role).map_err(io::Error::other)?;
                let role = role.as_str().expect("roles serialize to strings");
                return Err(refusal(&format!("role {role} may not call toolchain import")));
            }
            let digest = toolchain::import(Import {
                staging: Path::new(staging),
                system_list: Path::new(list),
                state,
                shader_compiler_note: note.as_deref(),
            })?;
            Ok((
                digest.clone(),
                Document::Toolchain {
                    schema: "rounds.toolchain/1",
                    digest: Some(digest),
                    mismatches: None,
                    exit_code: 0,
                },
            ))
        }
        _ => Err(usage()),
    }
}

fn verify_toolchain(toolchains: &Path, name: &str) -> io::Result<(String, Document)> {
    let verified = Verified::open(toolchains, name)?;
    Ok((
        format!("Verified toolchain {name}"),
        Document::Toolchain {
            schema: "rounds.toolchain/1",
            digest: Some(verified.digest().to_owned()),
            mismatches: Some(vec![]),
            exit_code: 0,
        },
    ))
}

fn refusal(reason: &str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, reason)
}

fn usage() -> io::Error {
    io::Error::new(io::ErrorKind::InvalidInput, "rounds toolchain <import|verify|list>")
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::process::{Command, Stdio};
    use std::time::Duration;

    #[test]
    fn excessive_view_arguments_are_internal_errors() {
        let cause = io::Error::new(
            io::ErrorKind::ArgumentListTooLong,
            "bubblewrap view exceeds 8,000 arguments",
        );
        assert_eq!(command_error(cause, false).unwrap_err().code, 70);
    }

    #[test]
    fn import_timeout_worker() {
        if std::env::var_os("ROUNDS_TEST_IMPORT_TIMEOUT_WORKER").is_some() {
            std::thread::sleep(Duration::from_secs(2));
        }
    }

    #[test]
    fn import_watchdog_stops_the_worker() {
        assert_eq!(IMPORT_TIMEOUT, Duration::from_secs(3600));
        let mut worker = Command::new(std::env::current_exe().unwrap());
        worker
            .args(["--exact", "toolchain::tests::import_timeout_worker"])
            .env("ROUNDS_TEST_IMPORT_TIMEOUT_WORKER", "1")
            .stdout(Stdio::null());
        let error = watch_import(&mut worker, Duration::from_millis(100)).unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::TimedOut);
        assert_eq!(error.to_string(), "toolchain import timed out");
    }
}
