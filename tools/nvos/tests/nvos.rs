use std::process::Command;

#[test]
fn rejects_bare_invocation() {
    let output = Command::new(env!("CARGO_BIN_EXE_nvos")).output().unwrap();
    assert_eq!(output.status.code(), Some(64));
    assert!(output.stdout.is_empty());
    assert!(output.stderr.starts_with(b"Usage: nvos [--help | --version]\n"));
}

#[test]
fn rejects_unknown_or_extra_arguments() {
    for args in [&["--unknown"][..], &["unknown"][..], &["--version", "--help"][..]] {
        let output = Command::new(env!("CARGO_BIN_EXE_nvos")).args(args).output().unwrap();
        assert_eq!(output.status.code(), Some(64), "args: {args:?}");
        assert!(output.stdout.is_empty());
        assert!(output.stderr.starts_with(b"Usage: nvos [--help | --version]\n"));
    }
}

#[test]
fn reports_help() {
    let output = Command::new(env!("CARGO_BIN_EXE_nvos")).arg("--help").output().unwrap();
    assert!(output.status.success());
    assert!(output.stdout.starts_with(b"Usage: nvos [--help | --version]\n"));
    assert!(output.stderr.is_empty());
}

#[test]
fn reports_version() {
    assert_eq!(nvos::VERSION, env!("CARGO_PKG_VERSION"));
    let output = Command::new(env!("CARGO_BIN_EXE_nvos"))
        .arg("--version")
        .output()
        .unwrap();
    assert!(output.status.success());
    assert_eq!(
        output.stdout,
        concat!("nvos ", env!("CARGO_PKG_VERSION"), " (dev)\n").as_bytes()
    );
    assert!(output.stderr.is_empty());
}
