use std::ffi::OsString;
use std::fs;
use std::io;
use std::path::{Path, PathBuf};
use std::process::ExitCode;

use super::local::{error, json_output};
use rounds_core::result::{Caller, Role};
use rounds_core::state::State;
use rounds_core::toolchain::{self, Import, Verified};
use rounds_core::work::Error;
use serde_json::json;

pub fn multicall(name: &str, args: &[OsString]) -> Option<ExitCode> {
    use std::os::unix::process::CommandExt as _;
    use std::process::Command;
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
    let result = root.and_then(|root| match name {
        "osvgpu-catgen" => {
            let version = std::env::var("WDDM_DRIVER_VER").map_err(io::Error::other)?;
            let epoch = epoch().ok_or_else(|| io::Error::other("missing or invalid SOURCE_DATE_EPOCH"))?;
            let options = toolchain::catalog_options(args, &version, epoch)?;
            Err(Command::new(root.join("bin/bash"))
                .arg(root.join("generate-cat-file/gencat.sh"))
                .args(options)
                .args(args)
                .exec())
        }
        "osvgpu-sign" => {
            let options = toolchain::sign_arguments(args, epoch())?;
            Err(Command::new(root.join("bin/osslsigncode")).args(options).exec())
        }
        _ => toolchain::pthread_query(&root, args).map(|path| println!("{}", path.display())),
    });
    Some(match result {
        Ok(()) => ExitCode::SUCCESS,
        Err(error) => {
            eprintln!("{error}");
            ExitCode::from(127)
        }
    })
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
        Err(err) => {
            let code = match err.kind() {
                io::ErrorKind::InvalidInput => 64,
                io::ErrorKind::InvalidData | io::ErrorKind::NotFound => 2,
                _ => 4,
            };
            let reason = err.to_string();
            if json && code != 64 && args.first().is_some_and(|command| command == "verify") {
                let output = json_output(&json!({
                    "schema": "rounds.toolchain/1", "mismatches": [reason], "exit_code": code
                }))?;
                return Ok((output, code));
            }
            Err(error(code, reason.strip_prefix("refused: ").unwrap_or(&reason)))
        }
    }
}

fn execute_command(
    state: &State,
    root: &Path,
    caller: &Caller,
    args: &[OsString],
) -> io::Result<(String, serde_json::Value)> {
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
                if !entry.file_type()?.is_dir() || !entry.path().join("MANIFEST.sha256").is_file() {
                    continue;
                }
                let digest = fs::read_to_string(entry.path().join("MANIFEST.sha256"))?;
                let prefix = entry.path().join("wine-base");
                let bytes = if prefix.is_dir() {
                    toolchain::wine_base_bytes(&prefix)?
                } else {
                    0
                };
                rows.push((entry.file_name(), digest.trim().to_owned(), bytes));
            }
            rows.sort_unstable();
            let toolchains: Vec<_> = rows.into_iter().map(|(name, digest, bytes)| {
                json!({"name":name.to_string_lossy(), "digest":digest, "wine_base_bytes":bytes})
            }).collect();
            Ok((
                format!("{} toolchains", toolchains.len()),
                json!({"schema":"rounds.toolchain-list/1","toolchains":toolchains,"exit_code":0}),
            ))
        }
        [command, staging, flag, list, tail @ ..] if command == "import" && flag == "--system-list" => {
            let note = match tail {
                [] => None,
                [flag, note] if flag == "--shader-compiler-note" => Some(note.to_string_lossy()),
                _ => return Err(usage()),
            };
            if !matches!(caller.role, Role::Coordinator | Role::Owner) {
                return Err(refusal("toolchain import requires owner or coordinator role"));
            }
            let digest = toolchain::import(Import {
                staging: Path::new(staging),
                system_list: Path::new(list),
                state,
                shader_compiler_note: note.as_deref(),
            })?;
            Ok((
                digest.clone(),
                json!({"schema":"rounds.toolchain/1","digest":digest,"exit_code":0}),
            ))
        }
        _ => Err(usage()),
    }
}

fn verify_toolchain(toolchains: &Path, name: &str) -> io::Result<(String, serde_json::Value)> {
    let verified = Verified::open(toolchains, name)?;
    Ok((
        format!("Verified toolchain {name}"),
        json!({"schema":"rounds.toolchain/1","digest":verified.digest(),"mismatches":[],"exit_code":0}),
    ))
}

fn refusal(reason: &str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, reason)
}

fn usage() -> io::Error {
    io::Error::new(io::ErrorKind::InvalidInput, "rounds toolchain <import|verify|list>")
}
