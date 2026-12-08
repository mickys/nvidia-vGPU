pub mod artifact;
pub mod binding;
pub mod browser_checkpoint;
#[cfg(target_os = "linux")]
pub mod build;
#[cfg(any(target_os = "linux", test))]
pub mod catgen;
pub mod desktop_qualification;
pub mod r#gen;
pub mod png;
pub mod reference_identity;
pub mod ringlog;
pub mod runner_check;
pub mod runner_client;
pub mod runner_proto;
pub mod runner_session;
pub mod runner_wire;
#[cfg(target_os = "linux")]
pub mod toolchain;

// These dependencies seed the locked offline workspace for the upcoming schema code.
use serde as _;
use serde_json as _;

use sha2::{Digest, Sha256};
use std::fs::File;
use std::io::{self, Read};
use std::path::Path;

pub mod edge_desktop;
pub mod manifests;
pub mod profile;
pub mod repro;
pub mod verdict;
#[cfg(unix)]
pub mod versions;
pub mod windows_version;

/// Returns the lowercase SHA-256 digest of a file.
pub fn sha256_file(path: impl AsRef<Path>) -> io::Result<String> {
    sha256(File::open(path)?)
}

pub fn sha256(mut reader: impl Read) -> io::Result<String> {
    let mut digest = Sha256::new();
    io::copy(&mut reader, &mut digest)?;
    Ok(format!("{:x}", digest.finalize()))
}

#[cfg(test)]
mod tests {
    use super::sha256;

    #[cfg(unix)]
    pub(crate) fn copy_executable(source: &std::path::Path, destination: &std::path::Path) {
        // Keep the writable descriptor inside cp so sibling forks cannot inherit it.
        assert!(
            std::process::Command::new("/usr/bin/cp")
                .args(["--remove-destination", "--"])
                .arg(source)
                .arg(destination)
                .status()
                .unwrap()
                .success()
        );
    }

    #[test]
    fn hashes_empty_input() {
        assert_eq!(
            sha256(&b""[..]).unwrap(),
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"
        );
    }
}

pub mod base;
pub mod result;

#[cfg(unix)]
pub mod job;
#[cfg(unix)]
pub mod paint;
#[cfg(target_os = "linux")]
pub mod reference_cache;
pub mod reference_files;
#[cfg(unix)]
pub mod state;
#[cfg(unix)]
mod sys_unix;
#[cfg(unix)]
pub use sys_unix::stop_child_with_grace;
#[cfg(unix)]
pub mod work;

#[cfg(unix)]
pub mod admission;
#[cfg(unix)]
pub mod recovery;

pub mod exchange;
#[cfg(unix)]
pub mod record;

#[cfg(unix)]
pub mod host;

pub mod collectors;

#[cfg(unix)]
pub mod gate;
#[cfg(unix)]
pub mod gc;
#[cfg(unix)]
pub mod queue;

#[cfg(unix)]
pub mod board;

#[cfg(unix)]
pub mod handoff;

#[cfg(unix)]
pub mod risk;

pub mod qualification;
#[cfg(unix)]
pub mod run;

mod utc;
pub use utc::parse_utc_seconds;

pub mod managed_browser;
