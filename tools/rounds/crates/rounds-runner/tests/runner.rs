use std::process::Command;

#[test]
fn skeleton_exits_silently() {
    let output = Command::new(env!("CARGO_BIN_EXE_rounds-runner")).output().unwrap();
    assert!(output.status.success());
    assert!(output.stdout.is_empty());
    assert!(output.stderr.is_empty());
}
