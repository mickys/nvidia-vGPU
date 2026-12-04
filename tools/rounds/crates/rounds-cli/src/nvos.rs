use crate::local::{error, json_output};
use nvos::catalog::{self, Inputs, Output};
use rounds_core::result::Caller;
use rounds_core::state::State;
use rounds_core::toolchain::Verified;
use rounds_core::work::{self, Error, ErrorDetail};
use serde::Deserialize;
use std::ffi::{OsStr, OsString};
use std::path::{Path, PathBuf};
use std::time::Duration;
use std::{fs, io};

const TIMEOUT: Duration = Duration::from_secs(300);

pub(super) fn execute(state: &State, caller: &Caller, args: &[OsString]) -> Result<(String, u8), Error> {
    let [catalog, generate, flags @ ..] = args else {
        return Err(error(64, "expected nvos catalog generate"));
    };
    if catalog != "catalog" || generate != "generate" {
        return Err(error(64, "expected nvos catalog generate"));
    }
    let mut check = false;
    let mut flags = flags;
    let mut path = None;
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
            _ => return Err(error(64, "invalid nvos catalog generate arguments")),
        }
    }

    let path = work::absolute(path.unwrap_or_else(|| OsStr::new(".")))?;
    let clone = work::status(state, caller, &path)?.path;
    let destination = state.path(clone.join(catalog::RELATIVE_OUTPUT)).map_err(refuse)?;
    let manifest = state.path(clone.join(catalog::RELATIVE_MANIFEST)).map_err(refuse)?;
    let toolchains = state.tmp().join("toolchain");
    let snapshots = state.path("nvos-inputs").map_err(refuse)?;

    // Only the calling thread can write the catalogue. A timed-out worker
    // may finish reading, but it cannot publish its result.
    let (send, receive) = std::sync::mpsc::sync_channel(1);
    std::thread::spawn(move || {
        let _ = send.send(evaluate(&clone, &manifest, &snapshots, &toolchains, check));
    });
    let outcome = receive.recv_timeout(TIMEOUT).map_err(|failure| match failure {
        std::sync::mpsc::RecvTimeoutError::Timeout => {
            let mut failure = error(4, "nvos catalog generate timed out");
            failure.detail = Some(ErrorDetail::External {
                step: "nvos-catalog".into(),
                timeout_s: Some(TIMEOUT.as_secs()),
            });
            failure
        }
        std::sync::mpsc::RecvTimeoutError::Disconnected => error(70, "nvos catalogue worker exited"),
    })??;
    if let Some(bytes) = outcome.write {
        state.write(destination, bytes.as_bytes()).map_err(infra)?;
    }
    Ok((json_output(&outcome.verdict)?, outcome.code))
}

#[derive(Deserialize)]
struct Site {
    toolchain: Toolchain,
}

#[derive(Deserialize)]
struct Toolchain {
    driver: String,
}

fn evaluate(clone: &Path, manifest: &Path, snapshots: &Path, toolchains: &Path, check: bool) -> Result<Output, Error> {
    let manifest = fs::read(manifest).map_err(|failure| {
        if failure.kind() == io::ErrorKind::NotFound {
            error(2, "clone has no nvos inputs.manifest")
        } else {
            infra(failure)
        }
    })?;
    let digest = catalog::sha256(&manifest);
    let snapshot = snapshots.join(&digest);
    match snapshot.symlink_metadata() {
        Ok(metadata) if metadata.file_type().is_dir() => {}
        Ok(_) => return Err(error(2, format!("nvos inputs {digest} modified: snapshot directory"))),
        Err(failure) if failure.kind() == io::ErrorKind::NotFound => {
            return Err(error(2, format!("nvos inputs {digest} not imported")));
        }
        Err(failure) => return Err(infra(failure)),
    }
    let config: PathBuf = std::env::current_exe()
        .map_err(infra)?
        .with_file_name("config")
        .join("rounds.toml");
    let config = fs::read_to_string(config).map_err(|failure| {
        if failure.kind() == io::ErrorKind::NotFound {
            error(2, "driver toolchain is not configured")
        } else {
            infra(failure)
        }
    })?;
    let site: Site = toml::from_str(&config)
        .map_err(|failure| error(2, format!("driver toolchain is not configured: {failure}")))?;
    let driver = site.toolchain.driver;
    if driver.len() != 64 || !driver.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b)) {
        return Err(error(2, "invalid driver toolchain digest"));
    }
    Verified::open(toolchains, &driver).map_err(|failure| {
        if matches!(failure.kind(), io::ErrorKind::InvalidData | io::ErrorKind::NotFound) {
            error(2, failure.to_string().trim_start_matches("refused: "))
        } else {
            infra(failure)
        }
    })?;
    let sdk = toolchains.join(&driver).join("sdk");
    let sdk_files = catalog::snapshot::verify(&snapshot, &sdk, &manifest).map_err(|failure| {
        if failure.kind() == io::ErrorKind::InvalidData {
            error(2, format!("nvos inputs {digest} {failure}"))
        } else {
            infra(failure)
        }
    })?;
    catalog::evaluate(
        &Inputs {
            registry: &snapshot.join("inputs"),
            sdk: &sdk,
            clone,
            digest: &digest,
            driver: &driver,
            sdk_files,
        },
        check,
    )
    .map_err(infra)
}

fn refuse(failure: io::Error) -> Error {
    error(2, failure.to_string())
}

fn infra(failure: io::Error) -> Error {
    let mut result = error(4, failure.to_string());
    result.detail = Some(ErrorDetail::External {
        step: "nvos-catalog".into(),
        timeout_s: None,
    });
    result
}
