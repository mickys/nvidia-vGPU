#![cfg(unix)]

mod serve_fixture;
use serve_fixture::ServeFixture as _;

use rounds_core::{state::State, versions};
use serde_json::Value;
use std::fs;
use std::path::PathBuf;
use std::process::Command;

struct Fixture(PathBuf);

impl Drop for Fixture {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.0);
    }
}

#[test]
fn which_uses_local_cli_for_lookup_authorization_audit_and_errors() {
    let root = Fixture(std::env::temp_dir().join(format!("rounds-which-{}", std::process::id())));
    fs::create_dir_all(root.0.join("src/.git")).unwrap();
    fs::create_dir_all(root.0.join("tmp")).unwrap();
    let state = State::open(&root.0).unwrap();
    let key = "a".repeat(64);
    let row = versions::allocate(&state, &key, &"b".repeat(40), "default")
        .unwrap()
        .registry;
    let version = row.file_version().unwrap();
    let run = |json, role, args: &[&str]| {
        let mut command = Command::new(env!("CARGO_BIN_EXE_rounds"));
        if json {
            command.arg("--json");
        }
        command
            .arg("--root")
            .arg(&root.0)
            .args(args)
            .env("ROUNDS_ROLE", role)
            .env("ROUNDS_AGENT", "registry-test")
            .env_remove("ROUNDS_CARD")
            .serve_output()
            .unwrap()
    };
    let args = ["build", "--which", &version];
    let output = run(true, "reviewer", &args);
    assert!(output.status.success());
    let json: Value = serde_json::from_slice(&output.stdout).unwrap();
    assert_eq!(json["schema"], "rounds.which/1");
    assert_eq!(json["version"], version);
    assert_eq!(json["key"], key);
    assert_eq!(json["registry"], serde_json::to_value(&row).unwrap());
    assert_eq!(json["exit_code"], 0);

    let output = run(false, "worker", &args);
    assert!(output.status.success());
    let row_text: Value = serde_json::from_slice(&output.stdout).unwrap();
    assert_eq!(row_text, json["registry"]);

    let output = run(false, "publisher", &args);
    assert_eq!(output.status.code(), Some(2));
    assert!(output.stderr.starts_with(b"refused: role publisher"));
    let unknown = run(false, "worker", &["build", "--which", "1999.1.1.20000"]);
    assert_eq!(unknown.status.code(), Some(2));
    assert!(unknown.stderr.starts_with(b"refused: unknown version"));
    let usage = run(false, "worker", &["build", "--which"]);
    assert_eq!(usage.status.code(), Some(64));
    assert!(usage.stderr.starts_with(b"usage: "));

    fs::write(state.path("state/versions.jsonl").unwrap(), b"broken\n").unwrap();
    let output = run(false, "worker", &args);
    assert_eq!(output.status.code(), Some(4));
    assert!(output.stderr.starts_with(b"error: "));

    let audit = fs::read_to_string(state.path("state/audit.jsonl").unwrap()).unwrap();
    let entries: Vec<Value> = audit.lines().map(|line| serde_json::from_str(line).unwrap()).collect();
    assert_eq!(
        entries
            .iter()
            .map(|entry| entry["exit_code"].as_u64().unwrap())
            .collect::<Vec<_>>(),
        [0, 0, 2, 2, 4]
    );
    assert_eq!(entries[0]["agent"], "registry-test");
    assert_eq!(entries[0]["role"], "reviewer");
    assert_eq!(entries[0]["argv"].as_array().unwrap().last().unwrap(), &version);
}
