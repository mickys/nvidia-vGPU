use std::process::Command;

#[test]
fn rejects_bare_invocation() {
    let output = Command::new(env!("CARGO_BIN_EXE_rounds")).output().unwrap();
    assert_eq!(output.status.code(), Some(64));
    assert!(output.stdout.is_empty());
    assert_eq!(output.stderr, b"Usage: rounds [--help | --version]\n");
}

#[test]
fn rejects_unknown_or_extra_arguments() {
    for args in [&["--unknown"][..], &["unknown"][..], &["--version", "--help"][..]] {
        let output = Command::new(env!("CARGO_BIN_EXE_rounds")).args(args).output().unwrap();
        assert_eq!(output.status.code(), Some(64), "args: {args:?}");
        assert!(output.stdout.is_empty());
        assert_eq!(output.stderr, b"Usage: rounds [--help | --version]\n");
    }
}

#[test]
fn reports_help() {
    let output = Command::new(env!("CARGO_BIN_EXE_rounds"))
        .arg("--help")
        .output()
        .unwrap();
    assert!(output.status.success());
    assert_eq!(output.stdout, b"Usage: rounds [--help | --version]\n");
    assert!(output.stderr.is_empty());
}

#[test]
fn reports_version() {
    let output = Command::new(env!("CARGO_BIN_EXE_rounds"))
        .arg("--version")
        .output()
        .unwrap();
    assert!(output.status.success());
    assert_eq!(
        output.stdout,
        concat!("rounds ", env!("CARGO_PKG_VERSION"), " (dev)\n").as_bytes()
    );
    assert!(output.stderr.is_empty());
}
