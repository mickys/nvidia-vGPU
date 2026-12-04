#![cfg(unix)]

use serde_json::Value;
use std::fs;
use std::path::PathBuf;
use std::process::Command;
use std::sync::atomic::{AtomicUsize, Ordering};

const GATE: &str = "gate-20261203T233000Z-00000001";
const BUILD: &str = "build-20261203T233000Z-00000001";
const QUEUED: &str = "run-20261203T233000Z-00000002";

struct Workspace(PathBuf);

impl Workspace {
    fn new() -> Self {
        static NEXT: AtomicUsize = AtomicUsize::new(0);
        let path = std::env::temp_dir().join(format!(
            "rounds-result-cli-{}-{}",
            std::process::id(),
            NEXT.fetch_add(1, Ordering::Relaxed)
        ));
        fs::create_dir(&path).unwrap();
        fs::create_dir_all(path.join("src/.git")).unwrap();
        fs::create_dir_all(path.join("tmp/state/queue")).unwrap();
        Self(path)
    }

    fn result(&self, args: &[&str], code: i32) -> Value {
        self.run(env!("CARGO_BIN_EXE_rounds").as_ref(), "reviewer", args, code)
    }

    fn run(&self, binary: &std::path::Path, role: &str, args: &[&str], code: i32) -> Value {
        let output = self.command(binary, role, args).output().unwrap();
        assert_eq!(output.status.code(), Some(code), "{output:?}");
        serde_json::from_slice(&output.stdout).unwrap()
    }

    fn command(&self, binary: &std::path::Path, role: &str, args: &[&str]) -> Command {
        let mut command = Command::new(binary);
        command
            .arg("--root")
            .arg(&self.0)
            .args(["--json", "result"])
            .args(args)
            .env("ROUNDS_ROLE", role)
            .env("ROUNDS_AGENT", "PT-34 test");
        command
    }

    fn install(&self, id: &str, fixture: &[u8]) -> PathBuf {
        let dir = self.0.join("tmp/runs").join(id);
        let doc: Value = serde_json::from_slice(fixture).unwrap();
        let evidence = dir.join(doc["evidence"][0]["path"].as_str().unwrap());
        fs::create_dir_all(evidence.parent().unwrap()).unwrap();
        fs::write(&evidence, b"fixture evidence\n").unwrap();
        fs::write(dir.join("result.json"), fixture).unwrap();
        evidence
    }
}

impl Drop for Workspace {
    fn drop(&mut self) {
        fs::remove_dir_all(&self.0).unwrap();
    }
}

#[test]
fn verify_run_with_job_level_status_and_passed_tests() {
    let workspace = Workspace::new();
    let fixture = include_bytes!("../../../tests/fixtures/results/run.json");
    for (status, exit, event, mismatch) in [
        ("infra", 4, "cancelled", false),
        ("infra", 4, "tool-recovered", false),
        ("infra", 4, "cancelled", true),
        ("quarantined", 5, "xid-known", false),
    ] {
        let mut result: Value = serde_json::from_slice(fixture).unwrap();
        assert_eq!(result["run"]["tests"][0]["status"], "pass");
        result["status"] = serde_json::json!(status);
        result["exit_code"] = serde_json::json!(exit);
        result["infra_events"][0]["kind"] = serde_json::json!(event);
        if mismatch {
            result["binding"]["binaries"][0]["match"] = serde_json::json!(false);
        }
        let id = result["job_id"].as_str().unwrap();
        workspace.install(id, &serde_json::to_vec(&result).unwrap());
        workspace.result(&["verify", id], 0);
    }
}

#[test]
fn verify_refuses_passing_run_with_failed_test() {
    let workspace = Workspace::new();
    let mut run: Value = serde_json::from_slice(include_bytes!("../../../tests/fixtures/results/run.json")).unwrap();
    run["run"]["tests"][0]["status"] = serde_json::json!("fail");
    let id = run["job_id"].as_str().unwrap();
    workspace.install(id, &serde_json::to_vec(&run).unwrap());

    let result = workspace.result(&["verify", id], 3);
    assert_eq!(result["bad"][0]["path"], "result.json");
    assert_eq!(
        result["bad"][0]["actual"],
        "run status disagrees with verdicts or binding"
    );
}

#[test]
fn cli_show_pending_diff_and_verify() {
    let workspace = Workspace::new();
    let evidence = workspace.install(GATE, include_bytes!("../../../tests/fixtures/results/gate.json"));
    workspace.install(BUILD, include_bytes!("../../../tests/fixtures/results/build.json"));
    let show = workspace.result(&["show", GATE], 0);
    assert_eq!(show["schema"], "rounds.result/1");
    assert_eq!(show["job_id"], GATE);
    workspace.result(&["diff", GATE, BUILD], 2);
    let other = "gate-20261203T233000Z-00000002";
    let mut fail = show.clone();
    fail["job_id"] = serde_json::json!(other);
    fail["status"] = serde_json::json!("fail");
    fail["exit_code"] = serde_json::json!(1);
    fail["gate"]["suites"][0]["status"] = serde_json::json!("fail");
    workspace.install(other, &serde_json::to_vec(&fail).unwrap());
    let diff = workspace.result(&["diff", GATE, other], 0);
    assert_eq!(diff["schema"], "rounds.result-diff/1");
    assert_eq!(diff["tests"][0]["a"], "pass");

    fs::write(workspace.0.join(format!("tmp/state/queue/{QUEUED}.json")), "{}").unwrap();
    let expected = format!(
        "{{\n  \"schema\": \"rounds.pending/1\",\n  \"job_id\": \"{QUEUED}\",\n  \"exit_code\": 7,\n  \"state\": \"queued\",\n  \"queue_position\": null\n}}\n"
    );
    for action in ["show", "verify"] {
        let output = workspace
            .command(env!("CARGO_BIN_EXE_rounds").as_ref(), "reviewer", &[action, QUEUED])
            .output()
            .unwrap();
        assert_eq!(output.status.code(), Some(7), "{output:?}");
        assert_eq!(String::from_utf8(output.stdout).unwrap(), expected);
    }
    let unknown = "run-20261203T233000Z-00000003";
    workspace.result(&["verify", unknown], 2);
    for (a, b, reason) in [
        (GATE, QUEUED, format!("job {QUEUED} is queued")),
        (unknown, GATE, format!("unknown job {unknown}")),
    ] {
        assert_eq!(workspace.result(&["diff", a, b], 2)["reason"], reason);
    }
    assert_eq!(workspace.result(&["verify", GATE], 0)["bad"], serde_json::json!([]));
    let uncatalogued = evidence.with_file_name("orphan.log");
    fs::write(&uncatalogued, b"orphan").unwrap();
    assert_eq!(
        workspace.result(&["verify", GATE], 3)["bad"][0]["path"],
        "evidence/gate/c-tests/orphan.log"
    );
    fs::remove_file(uncatalogued).unwrap();
    fs::remove_file(&evidence).unwrap();
    let outside = workspace.0.join("outside.txt");
    fs::write(&outside, b"fixture evidence\n").unwrap();
    std::os::unix::fs::symlink(&outside, &evidence).unwrap();
    assert_eq!(workspace.result(&["verify", GATE], 3)["bad"][0]["actual"], Value::Null);
    fs::remove_file(&evidence).unwrap();
    fs::write(evidence, b"fixture corrupt!\n").unwrap();
    let verify = workspace.result(&["verify", GATE], 3);
    assert_eq!(verify["bad"][0]["path"], "evidence/gate/c-tests/log.txt");
    assert_ne!(verify["bad"][0]["expected"], verify["bad"][0]["actual"]);

    assert_eq!(workspace.result(&["post", GATE], 2)["name"], "refused");
}

#[test]
fn verify_checks_byte_count_even_when_digest_matches() {
    let workspace = Workspace::new();
    let mut gate: Value = serde_json::from_slice(include_bytes!("../../../tests/fixtures/results/gate.json")).unwrap();
    gate["evidence"][0]["bytes"] = serde_json::json!(99);
    workspace.install(GATE, &serde_json::to_vec(&gate).unwrap());
    let result = workspace.result(&["verify", GATE], 3);
    assert_eq!(result["bad"][0]["expected"], "99");
    assert_eq!(result["bad"][0]["actual"], "17");
}

#[test]
fn post_checks_role_and_uses_only_installed_thread_board_config() {
    let workspace = Workspace::new();
    workspace.install(GATE, include_bytes!("../../../tests/fixtures/results/gate.json"));
    let tool = workspace.0.join("tmp/tool/fixture");
    let config = tool.join("config/rounds.toml");
    fs::create_dir_all(config.parent().unwrap()).unwrap();
    let binary = tool.join("rounds");
    fs::copy(env!("CARGO_BIN_EXE_rounds"), &binary).unwrap();
    let site = concat!(
        "[board]\nt3kb = '/usr/bin/false'\nboard = 'thread'\n",
        "thread_id = 'fake-thread'\ncwd = '/'\nagent = 'fake'\n"
    );
    fs::write(&config, site).unwrap();
    let review = workspace.run(&binary, "reviewer", &["post", GATE], 2);
    assert!(
        review["reason"]
            .as_str()
            .unwrap()
            .contains("role reviewer may not call result post")
    );
    let failed = workspace.run(&binary, "coordinator", &["post", GATE], 4);
    assert_eq!(failed["detail"]["step"], "post-comment");

    let outside = tool.join("outside.toml");
    fs::rename(&config, &outside).unwrap();
    std::os::unix::fs::symlink(&outside, &config).unwrap();
    let refusal = workspace.run(&binary, "coordinator", &["post", GATE], 2);
    assert_eq!(refusal["reason"], "result post requires its own installed config");
    fs::remove_file(&config).unwrap();

    fs::write(&config, site.replace("'thread'", "'project'")).unwrap();
    let refusal = workspace.run(&binary, "coordinator", &["post", GATE], 2);
    assert!(refusal["reason"].as_str().unwrap().contains("requires a thread board"));
    let rehearsal = tool.ancestors().nth(3).unwrap().join("tmp/rehearsal/live-looking");
    fs::create_dir_all(rehearsal.join("src/.git")).unwrap();
    fs::create_dir_all(rehearsal.join("tmp")).unwrap();
    let rehearsal = Workspace(rehearsal);
    let refusal = rehearsal.run(&binary, "coordinator", &["post", GATE], 2);
    assert!(refusal["reason"].as_str().unwrap().contains("disabled in rehearsal"));
    let dev = workspace.run(env!("CARGO_BIN_EXE_rounds").as_ref(), "coordinator", &["post", GATE], 2);
    assert!(dev["reason"].as_str().unwrap().contains("requires an installed binary"));
}

#[test]
fn show_reports_null_ancestry_when_git_cannot_spawn() {
    let workspace = Workspace::new();
    let mut run: Value = serde_json::from_slice(include_bytes!("../../../tests/fixtures/results/run.json")).unwrap();
    run["inputs"]["commit"] = serde_json::json!("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
    run["binding"]["tree_is_ancestor_of_candidate"] = serde_json::json!(true);
    let id = run["job_id"].as_str().unwrap();
    workspace.install(id, &serde_json::to_vec(&run).unwrap());

    let output = workspace
        .command(env!("CARGO_BIN_EXE_rounds").as_ref(), "reviewer", &["show", id])
        .env("PATH", &workspace.0)
        .output()
        .unwrap();
    assert_eq!(output.status.code(), Some(0), "{output:?}");
    let result: Value = serde_json::from_slice(&output.stdout).unwrap();
    assert_eq!(
        result["binding"].get("tree_is_ancestor_of_candidate"),
        Some(&Value::Null)
    );
}
