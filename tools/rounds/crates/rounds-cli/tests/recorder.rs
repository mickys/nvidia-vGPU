#![cfg(unix)]

use rounds_core::exchange::{Exchange, stdin_digest};
use std::io::Write;
use std::os::unix::fs::symlink;
use std::process::{Command, Stdio};
use std::{env, fs};

#[test]
fn recorder_forwards_input_output_and_exit() {
    let dir = env::temp_dir().join(format!("pt18-recorder-{}", std::process::id()));
    fs::create_dir(&dir).unwrap();
    let real = dir.join("real");
    fs::create_dir(&real).unwrap();
    symlink(env!("CARGO_BIN_EXE_rounds"), dir.join("virsh")).unwrap();
    symlink("/usr/bin/awk", real.join("virsh")).unwrap();
    let log = dir.join("fixture.jsonl");
    fs::write(
        &log,
        "{\"recorded_utc\":\"test\",\"recorder_tool_id\":\"test\",\"old_tool\":\"test\",\"command\":[]}\n",
    )
    .unwrap();
    let prog = r#"{ print "out:" $0; print "err:" $0 > "/dev/stderr"; exit 3 }"#;
    let mut child = Command::new(dir.join("virsh"))
        .arg(prog)
        .env("ROUNDS_RECORD_REAL_PATH", env::join_paths([&dir, &real]).unwrap())
        .env("ROUNDS_RECORD_LOG", &log)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .unwrap();
    child.stdin.take().unwrap().write_all(b"payload\n").unwrap();
    let output = child.wait_with_output().unwrap();
    let exchanges = fs::read_to_string(&log).unwrap();
    fs::remove_dir_all(dir).unwrap();
    assert_eq!(output.status.code(), Some(3), "{output:?}");
    assert_eq!(output.stdout, b"out:payload\n");
    assert_eq!(output.stderr, b"err:payload\n");
    let exchange: Exchange = serde_json::from_str(exchanges.lines().nth(1).unwrap()).unwrap();
    assert_eq!(exchange.argv, ["virsh", prog]);
    assert_eq!(exchange.stdin_sha256, stdin_digest(b"payload\n"));
    assert_eq!(exchange.exit, 3);
    assert_eq!(exchange.stdout, "out:payload\n");
    assert_eq!(exchange.stderr, "err:payload\n");
}
