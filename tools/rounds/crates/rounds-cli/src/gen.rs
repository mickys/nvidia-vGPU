mod package;

use rounds_core::r#gen::{self as generators, GENERATORS, GenError, Generator, Inputs};
use std::ffi::OsString;
use std::path::Path;

pub fn multicall(args: &[OsString]) -> u8 {
    if let Some(code) = package::run(args) {
        return code;
    }
    let parsed = || {
        let (name, args) = args.split_first()?;
        let name = name.to_str()?;
        let generator = GENERATORS.iter().find(|row| row.name == name)?;
        let (check, args) = match args {
            [flag, tail @ ..] if flag == "--check" && name == "vulkan-unsupported" => (true, tail),
            _ => (false, args),
        };
        let (inputs, output) = match (name, args) {
            ("vulkan-unsupported", [xml, commands, out]) => (
                Inputs::VulkanUnsupported {
                    xml: xml.into(),
                    commands: commands.into(),
                },
                out,
            ),
            ("vulkan-catalog-sweep", [catalog, xml, supplement, out]) if catalog != "--check" => (
                Inputs::VulkanCatalogSweep {
                    xml: xml.into(),
                    supplement: supplement.into(),
                    catalog: catalog.into(),
                },
                out,
            ),
            ("gl-fragment", [source_flag, source, output_flag, out])
                if source_flag == "--source" && output_flag == "--output" =>
            {
                (Inputs::GlFragment { source: source.into() }, out)
            }
            ("vulkan-icd-argv", [flag, out, separator, tokens @ ..]) if flag == "--output" && separator == "--" => (
                Inputs::VulkanIcdArgv {
                    tokens: tokens.to_vec(),
                },
                out,
            ),
            _ => return None,
        };
        Some((generator, inputs, Path::new(output), check))
    };
    let Some((generator, inputs, output, check)) = parsed() else {
        eprintln!("rounds osvgpu-gen: unexpected call: {args:?}");
        return 127;
    };
    let result = generator.generate(&inputs).and_then(|bytes| {
        if check {
            if !generators::matches(output, &bytes)? {
                return Err(GenError::Input(format!("{} differs", output.display())));
            }
            Ok(())
        } else {
            generators::write(output, &bytes, generator.name == "gl-fragment")
        }
    });
    match result {
        Ok(()) => 0,
        Err(error) => {
            eprintln!("rounds osvgpu-gen {}: {error}", generator.name);
            if matches!(error, GenError::Canonical) { 70 } else { 1 }
        }
    }
}

#[cfg(target_os = "linux")]
pub fn execute(
    state: &rounds_core::state::State,
    caller: &rounds_core::result::Caller,
    args: &[OsString],
) -> Result<(String, u8), rounds_core::work::Error> {
    use crate::local::{error, json_output};
    use rounds_core::work;
    use serde_json::json;
    use std::{fs, path::PathBuf};

    if args == ["list"] {
        let rows: Vec<_> = GENERATORS
            .iter()
            .map(|row| json!({"name": row.name, "kind": row.kind, "output": row.output, "legacy": row.legacy}))
            .collect();
        return Ok((
            json_output(&json!({"schema": "rounds.gen-list/1", "generators": rows, "exit_code": 0}))?,
            0,
        ));
    }
    let (name, flags) = args
        .split_first()
        .ok_or_else(|| error(64, "generator name is required"))?;
    let mut check = false;
    let mut path = None;
    let mut flags = flags;
    loop {
        match flags {
            [] => break,
            [flag, tail @ ..] if flag == "--check" && !check => {
                check = true;
                flags = tail;
            }
            [flag, value, tail @ ..] if flag == "--path" && path.is_none() && !value.is_empty() => {
                path = Some(value.as_os_str());
                flags = tail;
            }
            _ => return Err(error(64, "invalid gen arguments")),
        }
    }
    let name = name.to_string_lossy();
    let row = GENERATORS
        .iter()
        .find(|row| row.name == name)
        .ok_or_else(|| error(2, format!("unknown generator {name}")))?;
    if row.kind() != generators::Kind::CheckedIn {
        return Err(error(
            2,
            format!("generator {name} writes a build output; it runs only inside a build"),
        ));
    }
    let path = work::absolute(path.unwrap_or_else(|| std::ffi::OsStr::new(".")))?;
    let clone = work::status(state, caller, &path)?.path;
    let target = state.path(clone.join(row.output))?;
    let toolchain_directory = state.tmp().join("toolchain");
    let input_clone = clone.clone();
    let (send, receive) = std::sync::mpsc::sync_channel(1);
    std::thread::spawn(move || {
        let run = || -> Result<Result<Vec<u8>, GenError>, work::Error> {
            #[derive(serde::Deserialize)]
            struct Site {
                toolchain: Toolchain,
            }
            #[derive(serde::Deserialize)]
            struct Toolchain {
                driver: String,
            }
            let config: PathBuf = std::env::current_exe()
                .map_err(|e| infra(e.to_string(), None))?
                .with_file_name("config")
                .join("rounds.toml");
            let config_text =
                fs::read_to_string(&config).map_err(|e| infra(format!("{}: {e}", config.display()), None))?;
            let config: Site = toml::from_str(&config_text).map_err(|e| infra(e.to_string(), None))?;
            rounds_core::toolchain::verify_system_file(
                &toolchain_directory,
                &config.toolchain.driver,
                Path::new(generators::VK_XML),
            )
            .map_err(|e| {
                if e.to_string().starts_with("refused: ") {
                    error(2, e.to_string().trim_start_matches("refused: "))
                } else {
                    infra(e.to_string(), None)
                }
            })?;
            let inputs = generators::fixed_inputs(row.name, &input_clone)
                .ok_or_else(|| error(70, "missing fixed generator inputs"))?;
            Ok(row.generate(&inputs))
        };
        let _ = send.send(run());
    });
    let bytes = receive.recv_timeout(GEN_TIMEOUT).map_err(worker_failure)??;
    let mode = if check { "check" } else { "write" };
    let classify_io = |e: GenError| infra(e.to_string(), None);
    let (sha, len, status, message, code) = match bytes {
        Ok(bytes) => {
            let matched = generators::matches(&target, &bytes).map_err(classify_io)?;
            let (status, code) = match (check, matched) {
                (true, true) => ("matches", 0),
                (true, false) => ("differs", 1),
                (false, true) => ("unchanged", 0),
                (false, false) => {
                    generators::write(&target, &bytes, false).map_err(classify_io)?;
                    ("written", 0)
                }
            };
            (Some(generators::digest(&bytes)), Some(bytes.len()), status, None, code)
        }
        Err(GenError::Input(message)) => (None, None, "error", Some(message), 1),
        Err(GenError::Canonical) => return Err(error(70, "generator produced noncanonical bytes")),
        Err(e) => return Err(classify_io(e)),
    };
    let verdict = json!({
        "schema": "rounds.gen/1", "name": row.name, "mode": mode, "path": clone,
        "output": row.output, "sha256": sha, "bytes": len, "status": status, "error": message, "exit_code": code,
    });
    Ok((json_output(&verdict)?, code))
}

#[cfg(target_os = "linux")]
const GEN_TIMEOUT: std::time::Duration = std::time::Duration::from_secs(120);

#[cfg(target_os = "linux")]
fn infra(reason: String, timeout_s: Option<u64>) -> rounds_core::work::Error {
    let mut failure = crate::local::error(4, reason);
    failure.detail = Some(rounds_core::work::ErrorDetail::External {
        step: "gen".into(),
        timeout_s,
    });
    failure
}

#[cfg(target_os = "linux")]
fn worker_failure(failure: std::sync::mpsc::RecvTimeoutError) -> rounds_core::work::Error {
    match failure {
        std::sync::mpsc::RecvTimeoutError::Timeout => infra("gen timed out".into(), Some(GEN_TIMEOUT.as_secs())),
        std::sync::mpsc::RecvTimeoutError::Disconnected => crate::local::error(70, "generator worker exited"),
    }
}

#[cfg(all(test, target_os = "linux"))]
mod tests {
    use super::*;
    use rounds_core::work::ErrorDetail;
    use std::sync::mpsc::{RecvTimeoutError, sync_channel};
    use std::time::Duration;

    #[test]
    fn generator_timeout_reports_the_configured_deadline() {
        let (send, receive) = sync_channel::<()>(1);
        let failure = worker_failure(receive.recv_timeout(Duration::ZERO).unwrap_err());
        assert_eq!(failure.code, 4);
        assert!(matches!(
            failure.detail,
            Some(ErrorDetail::External { step, timeout_s: Some(120) }) if step == "gen"
        ));
        drop(send);
        let failure = worker_failure(RecvTimeoutError::Disconnected);
        assert_eq!(failure.code, 70);
    }
}
