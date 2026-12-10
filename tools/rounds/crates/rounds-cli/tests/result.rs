#![cfg(unix)]

mod serve_fixture;
use serve_fixture::ServeFixture as _;

use serde_json::{Value, json};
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
        let output = self.command(binary, role, args).serve_output().unwrap();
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

    fn ancestry_output(&self, args: &[&str]) -> std::process::Output {
        // The gate's tool-tests PATH excludes Git.
        let output = self
            .command(env!("CARGO_BIN_EXE_rounds").as_ref(), "reviewer", args)
            .env("PATH", "/usr/bin:/bin")
            .serve_output()
            .unwrap();
        assert_eq!(output.status.code(), Some(0), "{output:?}");
        output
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
fn recovered_and_timed_out_results_with_string_detail_show_verify_and_diff() {
    let workspace = Workspace::new();
    let mut result: Value =
        serde_json::from_slice(include_bytes!("../../../tests/fixtures/results/gate.json")).unwrap();
    let mut ids = Vec::new();
    for (id, kind, detail) in [
        (GATE, "tool-recovered", "before-start"),
        ("gate-20261203T233000Z-00000002", "timeout", "gate deadline exceeded"),
        ("gate-20261203T233000Z-00000003", "tree-removed", "tree removed"),
    ] {
        result["job_id"] = json!(id);
        result["status"] = json!("infra");
        result["exit_code"] = json!(4);
        result["infra_events"] = json!([{
            "kind": kind, "detail": detail, "at_utc": "2026-12-03T23:30:00Z",
            "step": "gate", "evidence": null
        }]);
        workspace.install(id, &serde_json::to_vec(&result).unwrap());
        let shown = workspace.result(&["show", id], 0);
        assert_eq!(shown["infra_events"][0]["kind"], kind);
        assert_eq!(shown["infra_events"][0]["detail"], detail);
        assert_eq!(workspace.result(&["verify", id], 0)["bad"], json!([]));
        ids.push(id);
    }
    let diff = workspace.result(&["diff", ids[0], ids[1]], 0);
    assert_eq!(diff["a"]["job_id"], ids[0]);
    assert_eq!(diff["b"]["job_id"], ids[1]);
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
    assert_eq!(workspace.result(&["show", other], 0)["exit_code"], 1);
    let diff = workspace.result(&["diff", GATE, other], 0);
    assert_eq!(diff["schema"], "rounds.result-diff/1");
    assert_eq!(diff["tests"][0]["a"], "pass");

    fs::write(workspace.0.join(format!("tmp/state/queue/{QUEUED}.json")), "{}").unwrap();
    let expected = json!({
        "schema":"rounds.pending/1", "job_id":QUEUED, "exit_code":7, "state":"queued", "queue_position":null
    });
    for action in ["show", "verify"] {
        let output = workspace
            .command(env!("CARGO_BIN_EXE_rounds").as_ref(), "reviewer", &[action, QUEUED])
            .serve_output()
            .unwrap();
        assert_eq!(output.status.code(), Some(7), "{output:?}");
        assert_eq!(serde_json::from_slice::<Value>(&output.stdout).unwrap(), expected);
    }
    let unknown = "run-20261203T233000Z-00000003";
    workspace.result(&["verify", unknown], 2);
    assert_eq!(workspace.result(&["diff", GATE, QUEUED], 7)["state"], "queued");
    assert_eq!(
        workspace.result(&["diff", unknown, GATE], 2)["reason"],
        format!("unknown job {unknown}")
    );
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
    fs::hard_link(env!("CARGO_BIN_EXE_rounds"), &binary).unwrap();
    let site = concat!(
        "[board]\nt3kb = '/usr/bin/false'\nboard = 'thread'\nboard_id = '2be1385d-e88c-4b31-a894-b20561201f3b'\n",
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
    fs::write(
        &config,
        site.replace("2be1385d-e88c-4b31-a894-b20561201f3b", "not-a-uuid"),
    )
    .unwrap();
    let invalid_uuid = workspace.run(&binary, "coordinator", &["post", GATE], 2);
    assert!(invalid_uuid["reason"].as_str().unwrap().contains("board UUID"));
    fs::write(&config, site).unwrap();

    let mut run: Value = serde_json::from_slice(include_bytes!("../../../tests/fixtures/results/run.json")).unwrap();
    let id = run["job_id"].as_str().unwrap().to_owned();
    run["binding"] = Value::Null;
    run["run"]["tests"][0]["status"] = json!("not-run");
    workspace.install(&id, &serde_json::to_vec(&run).unwrap());
    assert_eq!(
        workspace.run(&binary, "coordinator", &["post", &id], 2)["reason"],
        "run result is missing binding"
    );
    run["status"] = json!("infra");
    run["exit_code"] = json!(4);
    run["evidence"][0]["path"] = json!("../bad");
    fs::write(
        workspace.0.join("tmp/runs").join(&id).join("result.json"),
        serde_json::to_vec(&run).unwrap(),
    )
    .unwrap();
    let invalid = workspace.run(&binary, "coordinator", &["post", &id], 3);
    assert_eq!(invalid["reason"], "invalid evidence path \"../bad\"");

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
    let alias = workspace.0.join("alternate");
    std::os::unix::fs::symlink(&rehearsal.0, &alias).unwrap();
    let alias = std::mem::ManuallyDrop::new(Workspace(alias));
    let refusal = alias.run(&binary, "coordinator", &["post", GATE], 2);
    assert_eq!(refusal["reason"], "rehearsal root: result post is off");
    fs::remove_file(&alias.0).unwrap();
    std::os::unix::fs::symlink(&workspace.0, &alias.0).unwrap();
    fs::write(&config, site).unwrap();
    assert_eq!(
        alias.run(&binary, "coordinator", &["post", GATE], 4)["detail"]["step"],
        "post-comment"
    );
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
        .serve_output()
        .unwrap();
    assert_eq!(output.status.code(), Some(0), "{output:?}");
    assert!(String::from_utf8_lossy(&output.stderr).contains("warning: ancestry unavailable:"));
    let result: Value = serde_json::from_slice(&output.stdout).unwrap();
    assert_eq!(
        result["binding"].get("tree_is_ancestor_of_candidate"),
        Some(&Value::Null)
    );
}

#[test]
fn diff_refuses_admitted_and_running_jobs_with_the_pending_document() {
    use rounds_core::result::Document;
    use serde_json::json;

    let workspace = Workspace::new();
    let fixture = include_bytes!("../../../tests/fixtures/results/gate.json");
    workspace.install(GATE, fixture);
    let doc = Document::decode(fixture).unwrap();
    let directory = workspace.0.join("tmp/jobs").join(QUEUED);
    fs::create_dir_all(&directory).unwrap();
    for state in ["admitted", "running"] {
        let mut spec = serde_json::to_value(&doc).unwrap();
        spec["job_id"] = json!(QUEUED);
        spec["kind"] = json!("run");
        fs::write(
            directory.join("job.json"),
            json!({"state": state, "spec": spec, "resources": []}).to_string(),
        )
        .unwrap();
        for args in [["diff", QUEUED, GATE], ["diff", GATE, QUEUED]] {
            let pending = workspace.result(&args, 7);
            assert_eq!(pending["schema"], "rounds.pending/1");
            assert_eq!(pending["job_id"], QUEUED);
            assert_eq!(pending["state"], state);
        }
    }
}

#[test]
fn kept_without_result_is_refused_by_all_commands() {
    use rounds_core::state::{Event, State};

    let workspace = Workspace::new();
    let fixture = include_bytes!("../../../tests/fixtures/results/gate.json");
    workspace.install(GATE, fixture);
    let state = State::open(&workspace.0).unwrap();
    let job = state.path(format!("jobs/{QUEUED}")).unwrap();
    fs::create_dir_all(&job).unwrap();
    drop(
        state
            .lock_path(&job.join("job.lock"), std::time::Duration::ZERO)
            .unwrap(),
    );
    let mut spec: Value = serde_json::from_slice(fixture).unwrap();
    spec["job_id"] = json!(QUEUED);
    spec["kind"] = json!("run");
    fs::write(
        job.join("job.json"),
        json!({"state": "running", "spec": spec, "resources": []}).to_string(),
    )
    .unwrap();
    let mut event = Event::path("job", QUEUED, &job);
    event.keep = Some(true);
    event.detail = Some(rounds_core::job::WineStopDetail {
        reason: "wine-stop".into(),
        cause: "timeout".into(),
        digest: String::new(),
        processes: Vec::new(),
        message: "fixture Wine stop failed".into(),
        retries: 0,
    });
    fs::write(state.path(format!("state/queue/{QUEUED}.json")).unwrap(), "{}").unwrap();
    state
        .ledger()
        .unwrap()
        .record(&mut event, rounds_core::state::Op::Failed)
        .unwrap();

    let tool = workspace.0.join("tmp/tool/fixture");
    fs::create_dir_all(&tool).unwrap();
    let binary = tool.join("rounds");
    fs::hard_link(env!("CARGO_BIN_EXE_rounds"), &binary).unwrap();
    {
        let _held = state
            .lock_path(&job.join("job.lock"), std::time::Duration::ZERO)
            .unwrap();
        let pending = workspace.run(&binary, "coordinator", &["show", QUEUED], 7);
        assert_eq!(pending["schema"], "rounds.pending/1");
        assert_eq!(pending["job_id"], QUEUED);
    }
    let reason = format!("{QUEUED} is kept after a failed Wine stop (rounds recover --retry)");
    for args in [
        vec!["show", QUEUED],
        vec!["verify", QUEUED],
        vec!["diff", GATE, QUEUED],
        vec!["post", QUEUED],
    ] {
        assert_eq!(workspace.run(&binary, "coordinator", &args, 2)["reason"], reason);
    }
    let removed = "run-20261203T233000Z-00000003";
    let mut event = Event::path("run", removed, &state.tmp().join("runs").join(removed));
    state
        .ledger()
        .unwrap()
        .record(&mut event, rounds_core::state::Op::Removed)
        .unwrap();
    for args in [
        vec!["show", removed],
        vec!["verify", removed],
        vec!["diff", GATE, removed],
        vec!["post", removed],
    ] {
        assert_eq!(
            workspace.run(&binary, "coordinator", &args, 2)["reason"],
            "removed by gc; see the card comment"
        );
    }
}

#[test]
fn show_warns_with_git_diagnostic_when_mirror_is_missing() {
    let workspace = Workspace::new();
    let mut run: Value = serde_json::from_slice(include_bytes!("../../../tests/fixtures/results/run.json")).unwrap();
    run["inputs"]["commit"] = json!("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
    let id = run["job_id"].as_str().unwrap();
    workspace.install(id, &serde_json::to_vec(&run).unwrap());

    for candidate in ["main", "refs/queue/476/1"] {
        let output = workspace.ancestry_output(&["show", id, "--candidate", candidate]);
        let shown: Value = serde_json::from_slice(&output.stdout).unwrap();
        assert_eq!(
            shown["binding"].get("tree_is_ancestor_of_candidate"),
            Some(&Value::Null)
        );
        let warning = String::from_utf8_lossy(&output.stderr);
        assert!(warning.starts_with("warning: ancestry unavailable:"), "{warning}");
        assert!(warning.contains("fatal: not a git repository:"), "{warning}");
        assert!(!warning.contains("not a commit in the mirror"), "{warning}");
    }
}

#[test]
fn show_uses_mirror_main_and_explicit_candidate() {
    use serde_json::json;

    let workspace = Workspace::new();
    let git = |dir: &str, args: &[&str]| {
        let output = Command::new("/usr/bin/git")
            .current_dir(workspace.0.join(dir))
            .env_clear()
            .env("GIT_CONFIG_NOSYSTEM", "1")
            .env("GIT_CONFIG_GLOBAL", "/dev/null")
            .args([
                "-c",
                "init.templateDir=",
                "-c",
                "user.name=Result Test",
                "-c",
                "user.email=result@example.test",
            ])
            .args(args)
            .serve_output()
            .unwrap();
        assert!(output.status.success(), "{output:?}");
        String::from_utf8(output.stdout).unwrap().trim().to_owned()
    };
    git("src", &["init", "-b", "main"]);
    git("src", &["commit", "--allow-empty", "-m", "root"]);
    let root = git("src", &["rev-parse", "HEAD"]);
    git("src", &["commit", "--allow-empty", "-m", "candidate"]);
    let candidate = git("src", &["rev-parse", "HEAD"]);
    fs::create_dir_all(workspace.0.join("tmp/mirror")).unwrap();
    git("tmp/mirror", &["clone", "--bare", "../../src", "vgpu-drivers.git"]);
    git("tmp/mirror/vgpu-drivers.git", &["update-ref", "refs/heads/main", &root]);

    let mut run: Value = serde_json::from_slice(include_bytes!("../../../tests/fixtures/results/run.json")).unwrap();
    run["inputs"]["commit"] = json!(candidate);
    let id = run["job_id"].as_str().unwrap();
    workspace.install(id, &serde_json::to_vec(&run).unwrap());
    let ancestry_json =
        |args: &[&str]| serde_json::from_slice::<Value>(&workspace.ancestry_output(args).stdout).unwrap();
    let ancestry = |args: &[&str]| ancestry_json(args)["binding"]["tree_is_ancestor_of_candidate"].clone();
    assert_eq!(ancestry(&["show", id]), false);
    assert_eq!(ancestry(&["show", id, "--candidate", &candidate]), true);
    let queue_ref = "refs/queue/476/1";
    git("tmp/mirror/vgpu-drivers.git", &["update-ref", queue_ref, &candidate]);
    assert_eq!(ancestry(&["show", id, "--candidate", queue_ref]), true);
    let mirror = "tmp/mirror/vgpu-drivers.git";
    let wip = || git(mirror, &["for-each-ref", "refs/wip/"]);
    let refs_before = wip();
    for invalid in [".", "src/work", "HEAD"] {
        workspace.result(&["show", id, "--candidate", invalid], 64);
        workspace.result(&["diff", id, id, "--candidate", invalid], 64);
    }
    assert_eq!(wip(), refs_before);
    let tree = git(mirror, &["rev-parse", &format!("{candidate}^{{tree}}")]);
    git(mirror, &["tag", "-a", "candidate-tag", "-m", "candidate", &candidate]);
    let tag = git(mirror, &["rev-parse", "refs/tags/candidate-tag"]);
    let assert_warning = |args: &[&str], warning: &str| {
        let output = workspace.ancestry_output(args);
        assert!(String::from_utf8_lossy(&output.stderr).contains(warning), "{output:?}");
        let show: Value = serde_json::from_slice(&output.stdout).unwrap();
        assert_eq!(show["binding"].get("tree_is_ancestor_of_candidate"), Some(&Value::Null));
    };
    let missing = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    assert_warning(
        &["show", id, "--candidate", &missing.to_ascii_uppercase()],
        &format!("warning: ancestry unavailable: candidate {missing} is not a commit in the mirror"),
    );
    for non_commit in [&tree, &tag] {
        assert_warning(
            &["show", id, "--candidate", non_commit],
            "warning: ancestry unavailable:",
        );
    }
    let id = id.to_owned();
    let mut other = run.clone();
    other["job_id"] = json!(QUEUED);
    other["binding"]["tree_is_ancestor_of_candidate"] = json!(true);
    workspace.install(QUEUED, &serde_json::to_vec(&other).unwrap());
    // An invalid candidate would warn if the equal bindings triggered ancestry.
    let diff_output = || workspace.ancestry_output(&["diff", &id, QUEUED, "--candidate", &tree]);
    let output = diff_output();
    assert!(output.stderr.is_empty(), "{output:?}");
    let delta: Value = serde_json::from_slice(&output.stdout).unwrap();
    assert!(delta["binding"].is_null());

    run["inputs"]["commit"] = json!(root);
    other["binding"]["checked_utc"] = json!("2026-12-03T23:30:01Z");
    workspace.install(&id, &serde_json::to_vec(&run).unwrap());
    workspace.install(QUEUED, &serde_json::to_vec(&other).unwrap());
    let delta = ancestry_json(&["diff", &id, QUEUED, "--candidate", "main"]);
    assert_eq!(delta["binding"]["a"]["tree_is_ancestor_of_candidate"], true);
    assert_eq!(delta["binding"]["b"]["tree_is_ancestor_of_candidate"], false);

    run["inputs"]["commit"] = Value::Null;
    workspace.install(&id, &serde_json::to_vec(&run).unwrap());
    let output = diff_output();
    assert_eq!(
        String::from_utf8_lossy(&output.stderr),
        format!(
            "warning: ancestry unavailable: result has no commit\nwarning: ancestry unavailable: candidate {tree} is not a commit in the mirror\n"
        )
    );
    let delta: Value = serde_json::from_slice(&output.stdout).unwrap();
    for side in ["a", "b"] {
        assert_eq!(
            delta["binding"][side].get("tree_is_ancestor_of_candidate"),
            Some(&Value::Null)
        );
    }

    run["inputs"]["commit"] = json!("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
    workspace.install(&id, &serde_json::to_vec(&run).unwrap());
    assert_warning(&["show", &id], "warning: ancestry unavailable:");
    run["inputs"]["commit"] = Value::Null;
    workspace.install(&id, &serde_json::to_vec(&run).unwrap());
    assert_warning(&["show", &id], "warning: ancestry unavailable: result has no commit");

    run["binding"] = Value::Null;
    run["status"] = json!("infra");
    run["exit_code"] = json!(4);
    run["run"]["tests"][0]["status"] = json!("not-run");
    run["run"]["tests"][0]["exit_code"] = Value::Null;
    workspace.install(&id, &serde_json::to_vec(&run).unwrap());
    let output = diff_output();
    assert_eq!(
        String::from_utf8_lossy(&output.stderr),
        format!("warning: ancestry unavailable: candidate {tree} is not a commit in the mirror\n")
    );
    let delta: Value = serde_json::from_slice(&output.stdout).unwrap();
    assert_eq!(delta["binding"]["a"], Value::Null);
    assert_eq!(
        delta["binding"]["b"].get("tree_is_ancestor_of_candidate"),
        Some(&Value::Null)
    );
}

#[test]
fn show_skips_ancestry_without_a_binding() {
    let workspace = Workspace::new();
    let mut run: Value = serde_json::from_slice(include_bytes!("../../../tests/fixtures/results/run.json")).unwrap();
    run["status"] = json!("infra");
    run["exit_code"] = json!(4);
    run["binding"] = Value::Null;
    run["run"]["tests"][0]["status"] = json!("not-run");
    run["run"]["tests"][0]["exit_code"] = Value::Null;
    let gate: Value = serde_json::from_slice(include_bytes!("../../../tests/fixtures/results/gate.json")).unwrap();
    let build: Value = serde_json::from_slice(include_bytes!("../../../tests/fixtures/results/build.json")).unwrap();
    let mut base = gate.clone();
    base["kind"] = json!("base");
    base["job_id"] = json!("base-20261203T233000Z-00000001");
    base["status"] = json!("fail");
    base["exit_code"] = json!(1);
    base.as_object_mut().unwrap().remove("gate");
    base["base"] = json!({
        "base_id": null, "recipe": "fixture", "recipe_sha256": "fixture",
        "components": null,
        "gate": {"result": "fail", "ts": "fixture", "detail": {"pins": []}, "mismatches": []}
    });

    for mut fixture in [run, gate, build, base] {
        fixture["inputs"]["commit"] = Value::Null;
        let id = fixture["job_id"].as_str().unwrap();
        workspace.install(id, &serde_json::to_vec(&fixture).unwrap());
        let output = workspace
            .command(
                env!("CARGO_BIN_EXE_rounds").as_ref(),
                "reviewer",
                &["show", id, "--candidate", "main"],
            )
            .serve_output()
            .unwrap();
        assert_eq!(output.status.code(), Some(0), "{output:?}");
        assert!(output.stderr.is_empty(), "{output:?}");
        let shown: Value = serde_json::from_slice(&output.stdout).unwrap();
        assert_eq!(shown["binding"], Value::Null);
    }
}

#[test]
fn result_commands_refuse_missing_required_nullable_fields() {
    let workspace = Workspace::new();
    let tool = workspace.0.join("tmp/tool/fixture");
    fs::create_dir_all(&tool).unwrap();
    let binary = tool.join("rounds");
    fs::hard_link(env!("CARGO_BIN_EXE_rounds"), &binary).unwrap();

    // DESIGN 6.1 and 16.10 D1 require these baseline keys even when their values are null.
    let mut run: Value = serde_json::from_slice(include_bytes!("../../../tests/fixtures/results/run.json")).unwrap();
    run["status"] = json!("infra");
    run["exit_code"] = json!(4);
    run["binding"] = Value::Null;
    run["caller"]["card"] = Value::Null;
    run["run"]["tests"][0]["status"] = json!("not-run");
    run["run"]["tests"][0]["exit_code"] = Value::Null;
    let id = run["job_id"].as_str().unwrap();
    workspace.install(id, &serde_json::to_vec(&run).unwrap());
    workspace.result(&["verify", id], 0);
    for (pointer, key) in [("", "binding"), ("/caller", "card"), ("/inputs", "commit")] {
        let mut invalid = run.clone();
        let fields = invalid.pointer_mut(pointer).unwrap().as_object_mut().unwrap();
        assert_eq!(fields.remove(key), Some(Value::Null));
        workspace.install(id, &serde_json::to_vec(&invalid).unwrap());
        for args in [&["show", id][..], &["verify", id], &["diff", id, id], &["post", id]] {
            let refused = workspace.run(&binary, "coordinator", args, 3);
            let reason = if args[0] == "verify" {
                assert_eq!(refused["bad"][0]["path"], "result.json");
                &refused["bad"][0]["actual"]
            } else {
                assert_eq!(refused["name"], "invalid");
                &refused["reason"]
            };
            assert!(
                reason.as_str().unwrap().contains(&format!("missing field `{key}`")),
                "{args:?} {pointer}/{key}: {refused}"
            );
        }
    }
}

#[test]
fn result_reader_accepts_additions_and_refuses_invalid_baseline_fields() {
    use serde_json::json;

    let workspace = Workspace::new();
    let mut gate: Value = serde_json::from_slice(include_bytes!("../../../tests/fixtures/results/gate.json")).unwrap();
    gate["additive"] = json!(true);
    gate["gate"]["suites"][0]["future_object"] = json!({"present": true});
    workspace.install(GATE, &serde_json::to_vec(&gate).unwrap());
    workspace.result(&["show", GATE], 0);
    for (pointer, key, value) in [
        ("", "summary", None),
        ("/admission", "cpu_percent", None),
        ("/gate/suites/0", "skip_reason", None),
        ("/gate/suites/0", "duration_ms", Some(json!("one"))),
        ("/gate/suites/0", "status", Some(json!("other"))),
        ("", "schema", Some(json!("rounds.result/2"))),
    ] {
        let mut invalid = gate.clone();
        let target = invalid.pointer_mut(pointer).unwrap().as_object_mut().unwrap();
        if let Some(value) = value {
            target.insert(key.into(), value);
        } else {
            target.remove(key).unwrap();
        }
        workspace.install(GATE, &serde_json::to_vec(&invalid).unwrap());
        let shown = workspace.result(&["show", GATE], 3);
        assert_eq!(shown["name"], "invalid");
        assert!(shown["detail"]["path"].as_str().unwrap().ends_with("/result.json"));
        let verify = workspace.result(&["verify", GATE], 3);
        assert_eq!(verify["bad"][0]["path"], "result.json");
    }
    workspace.install(GATE, &serde_json::to_vec(&gate).unwrap());
    let bad_right = "gate-20261203T233000Z-00000004";
    gate["job_id"] = json!(bad_right);
    gate["gate"]["suites"][0]["status"] = json!("fail");
    workspace.install(bad_right, &serde_json::to_vec(&gate).unwrap());
    assert_eq!(workspace.result(&["diff", GATE, bad_right], 3)["name"], "invalid");
}

#[test]
fn show_checks_run_verdicts_and_accepts_external_statuses() {
    use serde_json::json;

    let workspace = Workspace::new();
    let pass: Value = serde_json::from_slice(include_bytes!("../../../tests/fixtures/results/run.json")).unwrap();
    let id = pass["job_id"].as_str().unwrap();
    for (event, mismatch) in [("cancelled", false), ("tool-recovered", false), ("cancelled", true)] {
        let mut run = pass.clone();
        run["status"] = json!("infra");
        run["exit_code"] = json!(4);
        run["infra_events"][0]["kind"] = json!(event);
        run["binding"]["binaries"][0]["match"] = json!(!mismatch);
        workspace.install(id, &serde_json::to_vec(&run).unwrap());
        assert_eq!(workspace.result(&["show", id], 0)["run"]["tests"][0]["status"], "pass");

        run["binding"] = Value::Null;
        workspace.install(id, &serde_json::to_vec(&run).unwrap());
        workspace.result(&["show", id], 3);
    }
    let mut no_binding = pass.clone();
    no_binding["binding"] = Value::Null;
    no_binding["run"]["tests"][0]["status"] = json!("not-run");
    no_binding["run"]["tests"][0]["exit_code"] = Value::Null;
    workspace.install(id, &serde_json::to_vec(&no_binding).unwrap());
    workspace.result(&["show", id], 3);
    no_binding["status"] = json!("quarantined");
    no_binding["exit_code"] = json!(5);
    workspace.install(id, &serde_json::to_vec(&no_binding).unwrap());
    assert_eq!(workspace.result(&["show", id], 0)["binding"], Value::Null);

    let mut fail = pass.clone();
    fail["run"]["tests"][0]["status"] = json!("fail");
    workspace.install(id, &serde_json::to_vec(&fail).unwrap());
    workspace.result(&["show", id], 3);
}

#[test]
#[cfg(target_os = "linux")]
fn help_lists_commands_in_design_order() {
    let output = Command::new(env!("CARGO_BIN_EXE_rounds"))
        .arg("--help")
        .serve_output()
        .unwrap();
    assert!(output.status.success(), "{output:?}");
    assert_eq!(
        String::from_utf8(output.stdout).unwrap(),
        concat!(
            "Usage: rounds [--help | --version]\n",
            "rounds work start <card> [--ref <queue-ref>]\n",
            "rounds work status [<path>]\n",
            "rounds work list\n",
            "rounds work drop <path> [--discard]\n",
            "rounds build <tree> --profile <name> [--verify-repro] [--no-wait]\n",
            "rounds build --compare <base-tree> <tree> [--profile <name>]...\n",
            "rounds build --which <version>\n",
            "rounds toolchain <import|verify|list>\n",
            "rounds gate <tree> [--base <tree>] [--card <card>] [--suite <name>]... [--no-cache] [--no-step-cache] [--no-wait]\n",
            "rounds submit --title <text> [--card <card>] [--path <work-clone>]\n",
            "rounds review <ref> --verdict accepted|changes --findings <file>\n",
            "rounds review show <ref|tree>\n",
            "rounds review override <tree> --reason <text>\n",
            "rounds merge <ref> [<ref>...] | --push\n",
            "rounds run <tree> (--tests <names> | --card <card>) [--profile <name>] [--slot c0N] [--cold] [--priority <0-9>] [--no-post] [--no-wait]\n",
            "rounds run --batch <ref> <ref> [<ref>...] [--priority <0-9>] [--no-wait]\n",
            "rounds queue [list] [--all] | priority <job> <0-9> | cancel <job>\n",
            "rounds queue refs [--card <card>] [--all]\n",
            "rounds result show <job> [--candidate <commit>]\n",
            "rounds result diff <job-a> <job-b> [--candidate <commit>]\n",
            "rounds result post <job> [--card <card>]\n",
            "rounds result verify <job>\n",
            "rounds migration check [--cutover] [--tree <tree>]\n",
            "rounds migration list [--open] [--tree <tree>]\n",
            "rounds --version\n",
            "rounds status\n",
            "rounds self install <commit>\n",
            "rounds self deploy-host\n",
            "rounds gc [--apply] [--report]\n",
            "rounds serve\n",
            "rounds recover --retry <job-id>\n",
            "rounds mcp\n",
            "rounds child reset <slot>\n",
            "rounds child start <slot>\n",
            "rounds child stop <slot> [--hard | --require-clean]\n",
            "rounds child status <slot>\n",
            "rounds child runner-check <slot> [--package <artifact-key>] [--cycle]\n",
            "rounds slot define <slot>\n",
            "rounds slot status [<slot>]\n",
            "rounds slot quarantine-release <slot> --reason <text>\n",
            "rounds custody take --reason <text>\n",
            "rounds custody show\n",
            "rounds base build --recipe <name> [--publish] [--no-wait]\n",
            "rounds base publish <base-id>\n",
            "rounds base list\n",
            "rounds host runner <slot>\n",
            "rounds host <status|custody check|child status <slot>|ledger compact>\n",
            "rounds nvos catalog generate [--check] [--path <work-clone>]\n",
            "rounds gen list | <name> [--check] [--path <work-clone>]\n",
        )
    );
}

#[test]
fn runner_check_custody_refusal_exits_two_before_host_io() {
    let workspace = Workspace::new();
    let output = Command::new(env!("CARGO_BIN_EXE_rounds"))
        .arg("--root")
        .arg(&workspace.0)
        .args(["--json", "child", "runner-check", "c04", "--cycle"])
        .env("ROUNDS_ROLE", "coordinator")
        .env("ROUNDS_AGENT", "PT-19 test")
        .env("PATH", "")
        .serve_output()
        .unwrap();
    assert_eq!(output.status.code(), Some(2), "{output:?}");
    let result: Value = serde_json::from_slice(&output.stdout).unwrap();
    assert!(result["reason"].as_str().unwrap().contains("custody"));
    assert!(!workspace.0.join("tmp/runs").exists());
}
