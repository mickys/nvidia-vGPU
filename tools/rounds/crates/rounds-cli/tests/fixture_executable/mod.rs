use std::path::Path;
use std::process::Command;

pub fn copy(destination: impl AsRef<Path>) {
    // Keep the writable descriptor inside cp so sibling forks cannot inherit it.
    assert!(
        Command::new("/usr/bin/cp")
            .args(["--remove-destination", "--", env!("CARGO_BIN_EXE_rounds")])
            .arg(destination.as_ref())
            .status()
            .unwrap()
            .success()
    );
}
