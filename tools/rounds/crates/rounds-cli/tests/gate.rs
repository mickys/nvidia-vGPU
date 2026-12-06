#![cfg(target_os = "linux")]

mod fixture_executable;

mod serve_fixture;
use serve_fixture::ServeFixture as _;

use rounds_core::sha256_file;
use serde_json::{Value, json};
use std::fs;
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};
use std::process::{Command, Output};
use std::time::Instant;

const MANIFESTS: &str = r#"
[[suite]]
name = "manifests"
needs = ["host"]
builtin = "manifests"
timeout_s = 90
results = "exit"
"#;

const WDDM: &str = r#"
[[suite]]
name = "wddm-check"
needs = ["wdk"]
make = ["-C", "windrivers2", "wddm-check"]
timeout_s = 90
results = "exit"
"#;

struct Fixture {
    root: PathBuf,
    installed: PathBuf,
}

impl Fixture {
    fn new(name: &str, suites: &str) -> Self {
        let root = std::env::temp_dir().join(format!("rounds-gate-{name}-{}", std::process::id()));
        let installed = root.join("tmp/tool/1111111111111111111111111111111111111111");
        fs::create_dir_all(installed.join("config")).unwrap();
        fs::write(root.join("tmp/test-admission-cpu"), "5\n").unwrap();
        fixture_executable::copy(installed.join("rounds"));
        fs::write(
            installed.join("MANIFEST.json"),
            json!({
                "schema": "rounds.tool/1",
                "tool_id": "1111111111111111111111111111111111111111",
                "commit": "2222222222222222222222222222222222222222",
            })
            .to_string(),
        )
        .unwrap();
        fs::write(installed.join("config/gate.toml"), format!("schema = 1\n{suites}")).unwrap();
        let fixture = Self { root, installed };
        fixture.configure(None);
        let source = fixture.root.join("src");
        fs::create_dir_all(source.join("windrivers2/mk")).unwrap();
        fs::write(source.join("windrivers2/mk/.keep"), "").unwrap();
        fs::create_dir(source.join("windrivers2/tests")).unwrap();
        fs::write(source.join("windrivers2/tests/.keep"), "").unwrap();
        fs::write(source.join("windrivers2/Makefile"), "test:\n").unwrap();
        fs::write(
            source.join("windrivers2/profiles.toml"),
            r#"schema = 1
[profile.default]
description = "Fixture"
risk = "user-mode"
switches = {}
"#,
        )
        .unwrap();
        git(&source, &["init", "-b", "main"]);
        git(&source, &["add", "windrivers2"]);
        git(
            &source,
            &[
                "-c",
                "user.email=gate@example.invalid",
                "-c",
                "user.name=Gate Fixture",
                "commit",
                "-m",
                "gate fixture",
            ],
        );
        fs::create_dir(fixture.root.join("tmp/mirror")).unwrap();
        git(
            &source,
            &[
                "clone",
                "--bare",
                ".",
                fixture.root.join("tmp/mirror/vgpu-drivers.git").to_str().unwrap(),
            ],
        );
        fixture
    }

    fn configure(&self, driver: Option<&str>) {
        let driver = driver.map_or_else(String::new, |value| format!("driver = \"{value}\"\n"));
        fs::write(
            self.installed.join("config/rounds.toml"),
            format!("[toolchain]\n{driver}[budget]\nbuild_jobs = 1\n"),
        )
        .unwrap();
    }

    fn declare_change(&self, declaration: &str) {
        let source = self.root.join("src");
        let path = source.join("changes/454");
        fs::create_dir_all(&path).unwrap();
        fs::write(path.join("change.toml"), declaration).unwrap();
        git(&source, &["add", "changes/454/change.toml"]);
        git(
            &source,
            &[
                "-c",
                "user.email=gate@example.invalid",
                "-c",
                "user.name=Gate Fixture",
                "commit",
                "-m",
                "change fixture",
            ],
        );
        git(
            &self.root.join("tmp/mirror/vgpu-drivers.git"),
            &["fetch", source.to_str().unwrap(), "main:main"],
        );
    }

    fn gate(&self, args: &[&str]) -> Output {
        Command::new(self.installed.join("rounds"))
            .args(["--json", "gate", "main"])
            .args(args)
            .env("ROUNDS_ROLE", "worker")
            .env("ROUNDS_AGENT", "fixture")
            .env_remove("ROUNDS_ROOT")
            .env_remove("ROUNDS_CARD")
            .serve_output()
            .unwrap()
    }

    fn result(&self, args: &[&str], code: i32) -> Value {
        let start = Instant::now();
        let out = self.gate(args);
        let result: Value = serde_json::from_slice(&out.stdout)
            .unwrap_or_else(|err| panic!("{err}: {}", String::from_utf8_lossy(&out.stderr)));
        if out.status.code() != Some(code)
            && let Some(suites) = result["gate"]["suites"].as_array()
        {
            for suite in suites {
                let Some(path) = suite["log"]["path"].as_str() else {
                    continue;
                };
                let log = self
                    .root
                    .join("tmp/runs")
                    .join(result["job_id"].as_str().unwrap())
                    .join(path);
                eprintln!("{}", fs::read_to_string(log).unwrap());
            }
        }
        assert_eq!(
            out.status.code(),
            Some(code),
            "stdout={} stderr={}",
            String::from_utf8_lossy(&out.stdout),
            String::from_utf8_lossy(&out.stderr)
        );
        eprintln!(
            "gate fixture {args:?}: {} ms (cache hit {})",
            start.elapsed().as_millis(),
            result["gate"]["cache"]["hit"]
        );
        result
    }
}

impl Drop for Fixture {
    fn drop(&mut self) {
        for entry in fs::read_dir(self.root.join("tmp/toolchain"))
            .into_iter()
            .flatten()
            .flatten()
        {
            if entry.path().is_dir() {
                fs::set_permissions(entry.path(), fs::Permissions::from_mode(0o700)).unwrap();
            }
        }
        fs::remove_dir_all(&self.root).unwrap();
    }
}

fn git(cwd: &Path, args: &[&str]) {
    let output = Command::new("/usr/bin/git")
        .current_dir(cwd)
        .env_clear()
        .env("PATH", "/usr/bin:/bin")
        .env("GIT_CONFIG_NOSYSTEM", "1")
        .env("GIT_CONFIG_GLOBAL", "/dev/null")
        .args(args)
        .serve_output()
        .unwrap();
    assert!(
        output.status.success(),
        "{args:?}: {}",
        String::from_utf8_lossy(&output.stderr)
    );
}

fn timed_steps(result: &Value) -> Vec<&str> {
    result["timings"]["steps"]
        .as_array()
        .unwrap()
        .iter()
        .map(|step| step["name"].as_str().unwrap())
        .collect()
}

#[test]
fn passed_tree_reuses_evidence_without_running_again() {
    let fixture = Fixture::new("cache", MANIFESTS);
    let cold = fixture.result(&[], 0);
    let warm = fixture.result(&[], 0);
    let restricted = fixture.result(&["--suite", "manifests"], 0);
    assert_eq!(cold["gate"]["cache"]["hit"], false);
    assert_eq!(warm["gate"]["cache"]["hit"], true);
    assert_eq!(warm["gate"]["cache"]["source_job"], cold["job_id"]);
    assert_ne!(warm["job_id"], cold["job_id"]);
    assert_eq!(timed_steps(&warm), ["tree-check", "toolchain-verify"]);
    assert_eq!(warm["gate"]["suites"], cold["gate"]["suites"]);
    assert_eq!(restricted["gate"]["cache"]["hit"], false);
    assert_ne!(restricted["job_id"], cold["job_id"]);
    let log = &cold["gate"]["suites"][0]["log"];
    let path = fixture
        .root
        .join("tmp/runs")
        .join(cold["job_id"].as_str().unwrap())
        .join(log["path"].as_str().unwrap());
    assert_eq!(log["sha256"], rounds_core::sha256_file(path).unwrap());
}

#[test]
fn authenticated_background_gate_matches_waited_gate() {
    let fixture = Fixture::new("queued-cache", MANIFESTS);
    let waited = fixture.result(&[], 0);
    let mut command = Command::new(fixture.installed.join("rounds"));
    command
        .env("ROUNDS_ROLE", "worker")
        .env("ROUNDS_AGENT", "fixture")
        .env_remove("ROUNDS_ROOT")
        .env_remove("ROUNDS_CARD")
        .args(["--json", "gate", "main", "--no-wait"]);
    let _daemon = command.serve_session().unwrap().unwrap();
    let output = command.output().unwrap();
    assert_eq!(output.status.code(), Some(7), "{output:?}");
    let pending: Value = serde_json::from_slice(&output.stdout).unwrap();
    assert_eq!(pending["schema"], "rounds.pending/1");
    let id = pending["job_id"].as_str().unwrap();
    let mut command = Command::new(fixture.installed.join("rounds"));
    command
        .env("ROUNDS_ROLE", "worker")
        .env("ROUNDS_AGENT", "fixture")
        .env_remove("ROUNDS_ROOT")
        .env_remove("ROUNDS_CARD")
        .args(["--json", "result", "show", id]);
    let deadline = Instant::now() + std::time::Duration::from_secs(30);
    let result = loop {
        let output = command.serve_output().unwrap();
        if output.status.code() != Some(7) {
            assert_eq!(output.status.code(), Some(0), "{output:?}");
            break serde_json::from_slice::<Value>(&output.stdout).unwrap();
        }
        assert!(Instant::now() < deadline, "queued gate did not finish");
        std::thread::sleep(std::time::Duration::from_millis(100));
    };
    assert_eq!(result["job_id"], id);
    assert_eq!(result["status"], "pass");
    assert_eq!(result["inputs"], waited["inputs"]);
    assert_eq!(result["gate"]["suites"], waited["gate"]["suites"]);
    assert_eq!(result["gate"]["cache"]["hit"], true);
}

#[test]
fn corrupt_cache_entries_rerun_the_gate() {
    let fixture = Fixture::new("corrupt-cache", MANIFESTS);
    let first = fixture.result(&[], 0);
    let pointer = fixture
        .root
        .join("tmp/state/gate")
        .join(format!("{}.json", first["gate"]["cache"]["key"].as_str().unwrap()));
    fs::write(&pointer, b"not JSON").unwrap();
    let second = fixture.result(&[], 0);
    assert_eq!(second["gate"]["cache"]["hit"], false);
    assert_eq!(timed_steps(&second), ["tree-check", "toolchain-verify", "manifests"]);

    let run = fixture.root.join("tmp/runs").join(second["job_id"].as_str().unwrap());
    let report = run.join("evidence/gate/toolchain-verify.json");
    let mut bytes = fs::read(&report).unwrap();
    bytes[0] ^= 1;
    fs::write(report, bytes).unwrap();
    let third = fixture.result(&[], 0);
    assert_eq!(third["gate"]["cache"]["hit"], false);
    assert_eq!(timed_steps(&third), ["tree-check", "toolchain-verify", "manifests"]);
    assert_eq!(fixture.result(&[], 0)["gate"]["cache"]["source_job"], third["job_id"]);
}

#[test]
fn gate_lists_remaining_suites_after_infra() {
    let registry = format!(
        "{MANIFESTS}{}",
        r#"
[[suite]]
name = "migration-ledger"
needs = ["host"]
builtin = "migration-ledger"
timeout_s = 90
results = "exit"

[[suite]]
name = "script-ban"
needs = ["host"]
builtin = "script-ban"
timeout_s = 90
results = "exit"
"#
    );
    let fixture = Fixture::new("not-run", &registry);
    let source = fixture.root.join("src");
    // A submodule at the ledger path checks out, but cannot be read as a ledger blob.
    git(
        &source,
        &[
            "update-index",
            "--add",
            "--cacheinfo",
            "160000,aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa,tools/rounds/migration.toml",
        ],
    );
    git(
        &source,
        &[
            "-c",
            "user.email=gate@example.invalid",
            "-c",
            "user.name=Gate Fixture",
            "commit",
            "-m",
            "unreadable ledger",
        ],
    );
    let mirror = fixture.root.join("tmp/mirror/vgpu-drivers.git");
    git(&source, &["push", mirror.to_str().unwrap(), "main"]);
    let result = fixture.result(&[], 4);
    let suites = result["gate"]["suites"].as_array().unwrap();
    assert_eq!(suites.len(), 3);
    assert_eq!(suites[0]["status"], "pass");
    assert_eq!(suites[1]["status"], "infra");
    assert_eq!(
        suites[2],
        json!({
            "name":"script-ban","needs":["host"],"status":"not-run","skip_reason":null,
            "duration_ms":0,"log":null,"cases":null,"failed_cases":[]
        })
    );
    rounds_core::result::Document::decode(&serde_json::to_vec(&result).unwrap()).unwrap();
}

#[test]
fn missing_prerequisite_fails_and_is_never_cached() {
    let fixture = Fixture::new("missing", WDDM);
    let result = fixture.result(&[], 1);
    assert_eq!(result["gate"]["suites"][0]["status"], "skipped-missing");
    assert_eq!(result["gate"]["suites"][0]["skip_reason"], "no-driver-toolchain");
    assert!(!fixture.root.join("tmp/state/gate").exists());
}

#[test]
fn reduced_installed_inventory_refuses_before_suites() {
    let fixture = Fixture::new("reduced", WDDM);
    let item = b"fixture file";
    let seed = fixture.root.join("seed");
    fs::write(&seed, item).unwrap();
    let manifest = format!("file  {}  444  fixture\n", sha256_file(&seed).unwrap());
    fs::write(&seed, &manifest).unwrap();
    let digest = sha256_file(seed).unwrap();
    let toolchain = fixture.root.join("tmp/toolchain").join(&digest);
    fs::create_dir_all(&toolchain).unwrap();
    for (name, data) in [
        ("fixture", &item[..]),
        ("MANIFEST", manifest.as_bytes()),
        ("MANIFEST.sha256", digest.as_bytes()),
    ] {
        let path = toolchain.join(name);
        fs::write(&path, data).unwrap();
        fs::set_permissions(path, fs::Permissions::from_mode(0o444)).unwrap();
    }
    fs::set_permissions(toolchain, fs::Permissions::from_mode(0o555)).unwrap();
    fixture.configure(Some(&digest));
    let result = fixture.result(&[], 4);
    assert_eq!(result["schema"], "rounds.result/1");
    assert_eq!(result["gate"]["toolchain_check"]["driver"]["status"], "failed");
    assert_eq!(result["gate"]["suites"], json!([]));
    assert_eq!(result["infra_events"][0]["kind"], "toolchain-unverified");
    assert!(!fixture.root.join("tmp/state/gate").exists());
}

#[test]
fn unknown_suite_is_refused_without_allocating_a_job() {
    let fixture = Fixture::new("unknown", MANIFESTS);
    let result = fixture.result(&["--suite", "generated"], 2);
    assert!(result["reason"].as_str().unwrap().contains("unknown suite"));
    assert!(!fixture.root.join("tmp/runs").exists());
}

const EMPTY_CHANGE: &str = "schema = 1\ncard = 454\ngated = true\nnew_tests = []\ntest_paths = []\n";

#[test]
fn declared_empty_checks_publish_result_blocks() {
    let fixture = Fixture::new("empty-change", MANIFESTS);
    fixture.declare_change(EMPTY_CHANGE);
    let result = fixture.result(
        &[
            "--base",
            "main~1",
            "--card",
            "454",
            "--suite",
            "fails-on-base",
            "--suite",
            "mutants",
        ],
        0,
    );
    assert_eq!(result["gate"]["fails_on_base"], json!([]));
    assert_eq!(result["gate"]["mutants"], json!([]));
}

#[test]
fn invalid_declared_case_fails_the_suite_without_starting_a_trial() {
    let fixture = Fixture::new("invalid-change", MANIFESTS);
    fixture.declare_change(&EMPTY_CHANGE.replace("new_tests = []", "new_tests = [\"python-tests::module::case\"]"));
    let result = fixture.result(&["--base", "main~1", "--card", "454", "--suite", "fails-on-base"], 1);
    let suite = &result["gate"]["suites"][0];
    assert_eq!(suite["status"], "fail");
    assert_eq!(timed_steps(&result), ["tree-check", "toolchain-verify"]);
    let path = suite["log"]["path"].as_str().unwrap();
    let job = result["job_id"].as_str().unwrap();
    let log = fs::read_to_string(fixture.root.join("tmp/runs").join(job).join(path)).unwrap();
    assert!(log.contains("invalid or duplicate new_tests case"), "{log}");
}

#[test]
fn default_compare_rejects_invalid_change_declaration() {
    let fixture = Fixture::new("compare-invalid-change", MANIFESTS);
    let source = fixture.root.join("src");
    fs::write(source.join("windrivers2/driver.c"), "int driver_version = 2;\n").unwrap();
    git(&source, &["add", "windrivers2/driver.c"]);
    fixture.declare_change("schema = 2\ncard = 454\ngated = false\nnew_tests = []\ntest_paths = []\n");
    let result = fixture.result(
        &[
            "--suite",
            "default-unchanged",
            "--base",
            "main~1",
            "--card",
            "454",
            "--no-cache",
        ],
        1,
    );
    let suites = result["gate"]["suites"].as_array().unwrap();
    assert_eq!(suites.len(), 1);
    let suite = &suites[0];
    assert_eq!(suite["name"], "default-unchanged");
    assert_eq!(suite["status"], "fail");
    assert_eq!(result["gate"]["default_unchanged"], Value::Null);
    assert_eq!(timed_steps(&result), ["tree-check", "toolchain-verify"]);
    let path = suite["log"]["path"].as_str().unwrap();
    let job = result["job_id"].as_str().unwrap();
    let log = fs::read_to_string(fixture.root.join("tmp/runs").join(job).join(path)).unwrap();
    assert!(log.contains("invalid declaration schema or card"), "{log}");
}

#[test]
fn default_compare_without_driver_toolchain_is_a_failed_gate_with_a_skip_reason() {
    let fixture = Fixture::new("compare", MANIFESTS);
    fixture.declare_change(EMPTY_CHANGE);
    let result = fixture.result(
        &["--suite", "default-unchanged", "--base", "main~1", "--card", "454"],
        1,
    );
    assert_eq!(result["gate"]["suites"][0]["status"], "skipped-missing");
    assert_eq!(result["gate"]["suites"][0]["skip_reason"], "no-driver-toolchain");
    assert_eq!(result["gate"]["default_unchanged"], Value::Null);
}

#[test]
fn deny_stub_rejects_win32_clang_and_alternate_windows_tools() {
    let fixture = Fixture::new("deny", MANIFESTS);
    let bin = fixture.root.join("deny-bin");
    fs::create_dir(&bin).unwrap();
    let log = fixture.root.join("deny.jsonl");
    for (name, args) in [
        ("clang", &["--target=x86_64-pc-win32"][..]),
        ("wineboot", &[][..]),
        ("i686-w64-mingw32-gcc", &[][..]),
        ("lld-link", &[][..]),
    ] {
        let stub = bin.join(name);
        std::os::unix::fs::symlink(fixture.installed.join("rounds"), &stub).unwrap();
        let out = Command::new(stub)
            .args(args)
            .env("ROUNDS_DENY_BIN", &bin)
            .env("ROUNDS_DENY_LOG", &log)
            .serve_output()
            .unwrap();
        assert_eq!(out.status.code(), Some(127), "{name}");
    }
    assert_eq!(fs::read_to_string(log).unwrap().lines().count(), 4);
}

#[test]
fn manifests_suite_rejects_an_invalid_test_manifest() {
    let fixture = Fixture::new("manifest", MANIFESTS);
    let source = fixture.root.join("src");
    fs::write(
        source.join("windrivers2/tests/broken.test.toml"),
        "timeout_s = 0\nprofile = \"no-such-profile\"\n",
    )
    .unwrap();
    git(&source, &["add", "windrivers2/tests/broken.test.toml"]);
    git(
        &source,
        &[
            "-c",
            "user.email=gate@example.invalid",
            "-c",
            "user.name=Gate Fixture",
            "commit",
            "-m",
            "invalid manifest",
        ],
    );
    git(
        &source,
        &[
            "push",
            fixture.root.join("tmp/mirror/vgpu-drivers.git").to_str().unwrap(),
            "main",
        ],
    );
    let result = fixture.result(&[], 1);
    let entry = &result["gate"]["suites"][0];
    assert_eq!(entry["status"], "fail");
    let log = fixture
        .root
        .join("tmp/runs")
        .join(result["job_id"].as_str().unwrap())
        .join(entry["log"]["path"].as_str().unwrap());
    assert!(fs::read_to_string(log).unwrap().contains("broken.test.toml"));
}

impl Fixture {
    fn rounds(&self, role: &str, agent: &str, args: &[&str]) -> Output {
        Command::new(self.installed.join("rounds"))
            .args(args)
            .env("ROUNDS_ROLE", role)
            .env("ROUNDS_AGENT", agent)
            .env_remove("ROUNDS_ROOT")
            .env_remove("ROUNDS_CARD")
            .serve_output()
            .unwrap()
    }

    fn work_clone(&self) -> PathBuf {
        fs::remove_dir_all(self.root.join("tmp/mirror/vgpu-drivers.git")).unwrap();
        git(
            &self.root.join("src"),
            &["config", "user.email", "fixture@example.invalid"],
        );
        let work = self.rounds("worker", "builder", &["--json", "work", "start", "458"]);
        PathBuf::from(response(work, 0)["path"].as_str().unwrap())
    }

    fn submit(&self, work: &Path) -> Output {
        self.rounds(
            "worker",
            "builder",
            &[
                "--json",
                "submit",
                "--title",
                "Tools: queue fixture",
                "--path",
                work.to_str().unwrap(),
            ],
        )
    }
}

fn response(output: Output, code: i32) -> Value {
    assert_eq!(output.status.code(), Some(code), "{output:?}");
    serde_json::from_slice(&output.stdout).unwrap()
}

#[test]
fn submit_hands_off_index_and_every_changed_tree_requires_review() {
    let fixture = Fixture::new("submit-review", MANIFESTS);
    let work = fixture.work_clone();
    assert!(
        response(fixture.submit(&work), 2)["reason"]
            .as_str()
            .unwrap()
            .contains("nothing to submit")
    );
    fs::write(work.join("fixture"), "first\n").unwrap();
    let refused = response(fixture.submit(&work), 2);
    assert_eq!(refused["detail"]["untracked"], json!(["fixture"]));
    git(&work, &["add", "fixture"]);
    fs::write(work.join("fixture"), "unstaged\n").unwrap();
    let refused = response(fixture.submit(&work), 2);
    assert_eq!(refused["detail"]["unstaged"], json!(["fixture"]));
    fs::write(work.join("fixture"), "first\n").unwrap();
    let first = response(fixture.submit(&work), 0);
    assert_eq!(first["schema"], "rounds.submit/1");
    assert_eq!(first["ref"], "refs/queue/458/1");
    let mirror = fixture.root.join("tmp/mirror/vgpu-drivers.git");
    let reference = first["ref"].as_str().unwrap();
    let tree = first["tree"].as_str().unwrap();
    let commit = first["commit"].as_str().unwrap();
    let base = first["base_commit"].as_str().unwrap();
    use rounds_core::work::git as read_git;
    let raw = String::from_utf8(read_git(&mirror, ["cat-file", "commit", reference]).unwrap()).unwrap();
    let (headers, message) = raw.split_once("\n\n").unwrap();
    assert!(headers.starts_with(&format!("tree {tree}\nparent {base}\n")));
    assert!(
        headers
            .lines()
            .any(|line| line.starts_with("author mickys <fixture@example.invalid> "))
    );
    assert!(
        headers
            .lines()
            .any(|line| line.starts_with("committer mickys <fixture@example.invalid> "))
    );
    assert_eq!(
        message,
        format!("Tools: queue fixture (#458)\n\nRounds-Card: 458\nRounds-Base: {base}\nRounds-Submitted-By: builder\n"),
    );
    assert_eq!(
        String::from_utf8(read_git(&mirror, ["rev-parse", reference]).unwrap())
            .unwrap()
            .trim(),
        commit
    );
    assert_eq!(
        read_git(&mirror, ["show", &format!("{reference}:fixture")]).unwrap(),
        b"first\n"
    );
    let gate_job = first["gate_job"].as_str().unwrap();
    let gate: Value =
        serde_json::from_slice(&fs::read(fixture.root.join(format!("tmp/runs/{gate_job}/result.json"))).unwrap())
            .unwrap();
    assert_eq!(gate["status"], "pass");
    assert_eq!(gate["inputs"]["tree"], tree);

    let findings = fixture.root.join("findings.md");
    fs::write(&findings, "# Findings\n").unwrap();
    let review = |agent, reference, verdict| {
        fixture.rounds(
            "reviewer",
            agent,
            &[
                "--json",
                "review",
                reference,
                "--verdict",
                verdict,
                "--findings",
                findings.to_str().unwrap(),
            ],
        )
    };
    response(review("builder", reference, "accepted"), 2);
    let accepted = response(review("reviewer", reference, "accepted"), 0);
    assert_eq!(accepted["review_id"], format!("{tree}/1"));

    fs::write(work.join("fixture"), "changed\n").unwrap();
    git(&work, &["add", "fixture"]);
    let second = response(fixture.submit(&work), 0);
    let changed = second["ref"].as_str().unwrap();
    assert_eq!(changed, "refs/queue/458/2");
    assert_ne!(second["tree"], first["tree"]);
    let show_review = |arg| {
        response(
            fixture.rounds("reviewer", "reviewer", &["--json", "review", "show", arg]),
            0,
        )
    };
    assert_eq!(show_review(changed)["reviews"], json!([]));
    let old = show_review(reference);
    assert_eq!(old, show_review(tree));
    assert_eq!(old["reviews"][0]["findings"], "# Findings\n");
    assert_eq!(old["reviews"][0]["tree"], tree);
    assert_eq!(old["reviews"][0]["findings_sha256"], sha256_file(&findings).unwrap());
    assert_eq!(old["reviews"][0]["patch_id"].as_str().unwrap().len(), 40);

    let dropped = response(
        fixture.rounds("worker", "builder", &["--json", "work", "drop", work.to_str().unwrap()]),
        0,
    );
    assert_eq!(dropped["discarded"], false);

    let changes = response(review("reviewer", changed, "changes"), 0);
    let list = |flags: &[&str]| {
        let mut args = vec!["--json", "queue", "refs"];
        args.extend_from_slice(flags);
        response(fixture.rounds("worker", "builder", &args), 0)
    };
    let listing = list(&[]);
    assert_eq!(listing["schema"], "rounds.queue-refs/1");
    assert_eq!(listing["exit_code"], 0);
    let entries = &listing["refs"];
    assert_eq!(entries[0]["record"]["state"], "gated");
    assert_eq!(entries[0]["record"]["reviews"], json!([accepted["review_id"]]));
    assert_eq!(entries[0]["latest_review"]["verdict"], "accepted");
    assert_eq!(entries[1]["record"]["state"], "returned");
    assert_eq!(
        entries[1]["record"]["state_reason"],
        format!("review {}", changes["review_id"].as_str().unwrap())
    );
    assert_eq!(entries[1]["record"]["reviews"], json!([changes["review_id"]]));
    assert_eq!(entries[1]["latest_review"]["reviewer_agent"], "reviewer");
    assert_eq!(entries[1]["native"], json!([]));
    assert_eq!(list(&["--card", "459"])["refs"], json!([]));

    // Exercise display of downstream state with a fixture record, without a guest.
    let record = fixture.root.join("tmp/state/queue-refs/458/1.json");
    let mut entry = entries[0]["record"].clone();
    let native_job = "run-20261204T020500Z-12345678";
    let pending_job = "run-20261204T020500Z-12345679";
    entry["native_jobs"] = json!([native_job, pending_job]);
    entry["state"] = json!("merged");
    entry["merge_job"] = json!("merge-20261204T020600Z-12345678");
    fs::write(record, entry.to_string()).unwrap();
    let native = fixture.root.join(format!("tmp/runs/{native_job}"));
    fs::create_dir_all(&native).unwrap();
    let mut result: Value = serde_json::from_slice(include_bytes!("../../../tests/fixtures/results/run.json")).unwrap();
    result["job_id"] = json!(native_job);
    let status = result["status"].as_str().unwrap().to_owned();
    fs::write(native.join("result.json"), result.to_string()).unwrap();
    let human = fixture.rounds("worker", "builder", &["queue", "refs", "--all"]);
    assert!(human.status.success(), "{human:?}");
    let listing = String::from_utf8(human.stdout).unwrap();
    assert!(listing.contains("refs/queue/458/1 merged"));
    assert!(listing.contains(&format!("native {status},- merge -")));
    assert_eq!(list(&[])["refs"][0]["record"]["ref"], changed);
    assert_eq!(list(&["--all", "--card", "458"])["refs"][0]["record"], entry);
    assert_eq!(
        list(&["--all"])["refs"][0]["native"],
        json!([
            {"job_id": native_job, "status": status},
            {"job_id": pending_job, "status": null},
        ])
    );
}

#[test]
fn submit_propagates_a_failed_gate_without_writing_any_ref() {
    let fixture = Fixture::new("submit-gate-failure", WDDM);
    let work = fixture.work_clone();
    fs::write(work.join("fixture"), "candidate\n").unwrap();
    git(&work, &["add", "fixture"]);
    let failure = response(fixture.submit(&work), 1);
    assert_eq!(failure["status"], "fail");
    assert_eq!(failure["kind"], "gate");
    let mirror = fixture.root.join("tmp/mirror/vgpu-drivers.git");
    assert!(
        rounds_core::work::git(&mirror, ["for-each-ref", "refs/queue", "refs/wip"])
            .unwrap()
            .is_empty()
    );
    assert_eq!(
        response(fixture.rounds("worker", "builder", &["--json", "queue", "refs"]), 0)["refs"],
        json!([])
    );
}
