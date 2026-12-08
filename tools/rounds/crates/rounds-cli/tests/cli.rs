#[cfg(unix)]
mod fixture_executable;
#[cfg(unix)]
mod serve_fixture;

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
    assert!(output.stdout.starts_with(b"Usage: rounds [--help | --version]\n"));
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

#[cfg(unix)]
mod work {
    use super::fixture_executable;
    use super::serve_fixture::ServeFixture as _;
    use serde_json::Value;
    use std::fs;
    use std::io::Write;
    use std::os::unix::fs::MetadataExt;
    use std::path::{Path, PathBuf};
    use std::process::{Command, Output, Stdio};
    use std::time::{Duration, Instant};

    #[test]
    fn plain_status_reports_orphaned_slot_result_error() {
        let fixture = Fixture::new("orphaned-slot-status");
        let state = rounds_core::state::State::open(&fixture.0).unwrap();
        let id = "run-20261204T000000Z-00000000";
        state
            .json(
                "state/slots/c01.json",
                &serde_json::json!({
                    "schema": "rounds.slot/1",
                    "slot": "c01",
                    "state": "leased",
                    "lease_job": id,
                    "leased_utc": "2026-12-04T00:00:00Z",
                    "updated_utc": "2026-12-04T00:00:00Z"
                }),
            )
            .unwrap();
        let path = format!("runs/{id}/result.json");
        state.write(&path, b"{").unwrap();

        let structured = fixture
            .command("test")
            .args(["--json", "status"])
            .serve_output()
            .unwrap();
        assert!(structured.status.success(), "{structured:?}");
        let report: Value = serde_json::from_slice(&structured.stdout).unwrap();
        let error = rounds_core::result::Document::decode(b"{").unwrap_err();
        let message = format!("{path}: {error}");
        assert_eq!(
            report["attention"],
            serde_json::json!([{
                "kind": "slot",
                "id": "c01",
                "path": "state/slots/c01.json",
                "reason": "internal",
                "detail": { "message": message }
            }])
        );

        let plain = fixture.command("test").arg("status").serve_output().unwrap();
        assert!(plain.status.success(), "{plain:?}");
        assert_eq!(
            String::from_utf8(plain.stdout).unwrap(),
            format!("slot c01 internal: {message}\n")
        );
    }

    struct Fixture(PathBuf);

    impl Fixture {
        fn new(name: &str) -> Self {
            let root = std::env::temp_dir().join(format!("rounds-cli-{name}-{}", std::process::id()));
            fs::create_dir(&root).unwrap();
            fs::create_dir(root.join("tmp")).unwrap();
            fs::create_dir(root.join("src")).unwrap();
            let src = root.join("src");
            git(&src, &["init", "-b", "main"]);
            git(&src, &["config", "user.name", "test"]);
            git(&src, &["config", "user.email", "test@example.invalid"]);
            fs::write(src.join("file"), b"original").unwrap();
            fs::write(src.join(".gitignore"), b"ignored\n").unwrap();
            git(&src, &["add", "file", ".gitignore"]);
            git(&src, &["commit", "-m", "base"]);
            Self(root)
        }

        fn command(&self, user: &str) -> Command {
            let mut command = Command::new(env!("CARGO_BIN_EXE_rounds"));
            command
                .arg("--root")
                .arg(&self.0)
                .env("ROUNDS_ROLE", "worker")
                .env("ROUNDS_AGENT", user)
                .env_remove("ROUNDS_CARD");
            command
        }

        fn start(&self, user: &str) -> Command {
            let mut command = Command::new(env!("CARGO_BIN_EXE_rounds"));
            command
                .arg("--json")
                .arg("--root")
                .arg(&self.0)
                .args(["work", "start", "457"])
                .env("ROUNDS_ROLE", "worker")
                .env("ROUNDS_AGENT", user)
                .env_remove("ROUNDS_CARD");
            command
        }
    }

    impl Drop for Fixture {
        fn drop(&mut self) {
            fs::remove_dir_all(&self.0).unwrap();
        }
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn merge_uses_the_production_gate_cache() {
        let fixture = Fixture::new("merge-cache");
        fs::write(fixture.0.join("tmp/test-admission-cpu"), "5\n").unwrap();
        let src = fixture.0.join("src");
        let driver = src.join("windrivers2");
        fs::create_dir_all(driver.join("mk")).unwrap();
        fs::create_dir_all(driver.join("tests")).unwrap();
        fs::write(driver.join("mk/.gitkeep"), "").unwrap();
        fs::write(driver.join("tests/.gitkeep"), "").unwrap();
        fs::write(driver.join("Makefile"), "all:\n").unwrap();
        fs::write(
            driver.join("profiles.toml"),
            r#"schema = 1
[profile.default]
description = "Fixture"
risk = "user-mode"
switches = {}
"#,
        )
        .unwrap();
        git(&src, &["add", "windrivers2"]);
        git(&src, &["commit", "-m", "Gate fixture"]);
        let remote = fixture.0.join("origin.git");
        fs::create_dir(&remote).unwrap();
        git(&remote, &["init", "--bare", "-b", "main"]);
        git(&src, &["remote", "add", "origin", remote.to_str().unwrap()]);
        git(&src, &["push", "origin", "main"]);

        let installed = fixture.0.join("installed");
        fs::create_dir_all(installed.join("config")).unwrap();
        let executable = installed.join("rounds");
        fs::hard_link(env!("CARGO_BIN_EXE_rounds"), &executable).unwrap();
        fs::write(
            installed.join("MANIFEST.json"),
            r#"{"schema":"rounds.tool/1","tool_id":"fixture","commit":"2222222222222222222222222222222222222222"}"#,
        )
        .unwrap();
        fs::write(
            installed.join("config/rounds.toml"),
            "[toolchain]\n[budget]\nbuild_jobs=1\n[attribution]\nbuilder='Builder <builder@example.invalid>'\n",
        )
        .unwrap();
        fs::write(
            installed.join("config/gate.toml"),
            r#"schema = 1
[[suite]]
name = "manifests"
needs = ["host"]
builtin = "manifests"
timeout_s = 90
results = "exit"
"#,
        )
        .unwrap();
        let rounds = |role: &str, agent: &str, args: &[&str]| {
            Command::new(&executable)
                .args(["--json", "--root", fixture.0.to_str().unwrap()])
                .args(args)
                .env("ROUNDS_ROLE", role)
                .env("ROUNDS_AGENT", agent)
                .env_remove("ROUNDS_CARD")
                .serve_output()
                .unwrap()
        };
        let success = |output: Output| {
            assert!(
                output.status.success(),
                "stdout: {}\nstderr: {}",
                String::from_utf8_lossy(&output.stdout),
                String::from_utf8_lossy(&output.stderr)
            );
            serde_json::from_slice::<Value>(&output.stdout).unwrap()
        };
        let work = success(rounds("worker", "builder", &["work", "start", "459"]));
        let work_path = Path::new(work["path"].as_str().unwrap());
        fs::write(work_path.join("file"), "accepted change").unwrap();
        git(work_path, &["add", "file"]);
        let submission = success(rounds(
            "worker",
            "builder",
            &[
                "submit",
                "--title",
                "Tools: Test gate cache",
                "--path",
                work_path.to_str().unwrap(),
            ],
        ));
        let reference = submission["ref"].as_str().unwrap();
        let findings = fixture.0.join("findings");
        fs::write(&findings, "Accepted.").unwrap();
        success(rounds(
            "reviewer",
            "reviewer",
            &[
                "review",
                reference,
                "--verdict",
                "accepted",
                "--findings",
                findings.to_str().unwrap(),
            ],
        ));
        assert_eq!(
            rounds("worker", "builder", &["merge", reference]).status.code(),
            Some(2)
        );
        let result = success(rounds("coordinator", "coordinator", &["merge", reference]));
        assert_eq!(result["admission"]["cpu_percent"], 5.0);
        let row = &result["merge"]["refs"][0];
        let gate_job = row["gate_job"].as_str().unwrap();
        let gate = fs::read(fixture.0.join(format!("tmp/runs/{gate_job}/result.json"))).unwrap();
        let gate: Value = serde_json::from_slice(&gate).unwrap();
        assert_eq!(gate["gate"]["cache"]["hit"], true);
        assert_eq!(gate["gate"]["cache"]["source_job"], submission["gate_job"]);
        assert_eq!(gate["inputs"]["tree"], row["new_tree"]);
        assert_eq!(
            git(&src, &["rev-parse", "HEAD^{tree}"]),
            gate["inputs"]["tree"].as_str().unwrap()
        );
        assert_eq!(git(&remote, &["rev-parse", "main"]), row["commit"].as_str().unwrap());
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn installed_serve_queues_checked_in_repro_schedule() {
        use std::time::{SystemTime, UNIX_EPOCH};

        let fixture = Fixture::new("scheduled");
        let src = fixture.0.join("src");
        let driver = src.join("windrivers2");
        fs::create_dir(&driver).unwrap();
        fs::write(
            driver.join("profiles.toml"),
            "schema = 1\n[profile.default]\ndescription = \"Fixture\"\nrisk = \"user-mode\"\nswitches = {}\n",
        )
        .unwrap();
        git(&src, &["add", "windrivers2"]);
        git(&src, &["commit", "-m", "Build fixture"]);
        let tree = git(&src, &["rev-parse", "HEAD^{tree}"]);
        fs::create_dir(fixture.0.join("tmp/mirror")).unwrap();
        git(&src, &["clone", "--bare", ".", "../tmp/mirror/vgpu-drivers.git"]);

        let state = rounds_core::state::State::open(&fixture.0).unwrap();
        state
            .json("state/host.json", &serde_json::json!({"admission": "stopped"}))
            .unwrap();
        let installed = fixture.0.join("tmp/tool/smoke");
        fs::create_dir_all(installed.join("config")).unwrap();
        let rounds = installed.join("rounds");
        fs::copy(env!("CARGO_BIN_EXE_rounds"), &rounds).unwrap();
        fs::write(
            installed.join("config/rounds.toml"),
            include_bytes!("../../../config/rounds.toml"),
        )
        .unwrap();

        let due = || {
            let since_cutoff = SystemTime::now().duration_since(UNIX_EPOCH).unwrap().as_secs() - 3 * 3600;
            since_cutoff / 86_400 * 86_400 + 3 * 3600
        };
        let earliest = due();
        let mut daemon = Command::new(rounds)
            .args(["--json", "serve"])
            .env("ROUNDS_ROLE", "coordinator")
            .env("ROUNDS_AGENT", "rounds")
            .env_remove("ROUNDS_CARD")
            .env_remove("ROUNDS_ROOT")
            .stdin(Stdio::null())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .spawn()
            .unwrap();
        let schedule = rounds_core::sha256(&b"repro-main-default"[..]).unwrap();
        let marker = state.path(format!("state/schedule/{schedule}.json")).unwrap();
        let deadline = Instant::now() + Duration::from_secs(20);
        while !marker.exists() && Instant::now() < deadline && daemon.try_wait().unwrap().is_none() {
            std::thread::sleep(Duration::from_millis(20));
        }
        let socket_exists = state.path("state/rounds.sock").unwrap().exists();
        if daemon.try_wait().unwrap().is_none() {
            daemon.kill().unwrap();
        }
        let output = daemon.wait_with_output().unwrap();
        assert!(
            socket_exists && marker.exists(),
            "serve exited {}: {}{}",
            output.status,
            String::from_utf8_lossy(&output.stdout),
            String::from_utf8_lossy(&output.stderr),
        );
        let occurrence: u64 = serde_json::from_slice(&fs::read(marker).unwrap()).unwrap();
        assert!((earliest..=due()).contains(&occurrence));
        assert_eq!(occurrence % 86_400, 3 * 3600);

        let queued: Vec<_> = fs::read_dir(state.path("state/queue").unwrap())
            .unwrap()
            .map(|entry| entry.unwrap().path())
            .filter(|path| path.extension().is_some_and(|ext| ext == "json"))
            .map(|path| serde_json::from_slice::<Value>(&fs::read(path).unwrap()).unwrap())
            .collect();
        let [job] = queued.as_slice() else {
            panic!("expected one queued build, got {queued:?}");
        };
        assert_eq!(job["kind"], "build");
        assert_eq!(job["inputs"]["tree"], tree);
        assert_eq!(job["caller"]["role"], "coordinator");
        assert_eq!(job["request"]["profile"], "default");
        assert_eq!(job["request"]["verify_repro"], true);
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn build_cache_hit_and_refusals() {
        use rounds_core::{build, profile::Profiles};

        let fixture = Fixture::new("build-cache");
        fs::write(fixture.0.join("tmp/test-admission-cpu"), "5\n").unwrap();
        let src = fixture.0.join("src");
        let driver = src.join("windrivers2");
        fs::create_dir(&driver).unwrap();
        let profile_text = r#"schema = 1
[profile.default]
description = "Fixture"
risk = "user-mode"
switches = {}
"#;
        fs::write(driver.join("profiles.toml"), profile_text).unwrap();
        fs::write(driver.join("Makefile"), "all:\n").unwrap();
        git(&src, &["add", "windrivers2"]);
        git(&src, &["commit", "-m", "Build fixture"]);
        let tree = git(&src, &["rev-parse", "HEAD^{tree}"]);
        fs::create_dir(fixture.0.join("tmp/mirror")).unwrap();
        git(&src, &["clone", "--bare", ".", "../tmp/mirror/vgpu-drivers.git"]);

        let toolchain = "b".repeat(64);
        let installed = fixture.0.join("tmp/installed");
        fs::create_dir_all(installed.join("config")).unwrap();
        fixture_executable::copy(installed.join("rounds"));
        fs::write(
            installed.join("config/rounds.toml"),
            format!("[toolchain]\ndriver = \"{toolchain}\"\n[budget]\nbuild_jobs = 4\n"),
        )
        .unwrap();
        let profiles = Profiles::parse(profile_text, &Default::default()).unwrap();
        let (key, key_text) = build::key(&tree, profiles.get("default").unwrap(), &toolchain);
        let artifact = fixture.0.join("tmp/artifacts").join(&key);
        fs::create_dir_all(&artifact).unwrap();
        let manifest = serde_json::json!({
            "schema": "rounds.artifact/1", "key": key, "key_text": key_text, "tree": tree,
            "commit": null, "profile": {}, "toolchain": toolchain, "recipe": 1,
            "source_date_epoch": 0,
            "versions": {"driver_ver": "12/04/2026,2026.12.4.20000", "file_version": "2026.12.4.20000",
                         "iso_label": "OSVGPU_20261204_20000"}, "files": [], "build_log": {},
            "built_utc": "", "duration_ms": 0,
        });
        fs::write(artifact.join("manifest.json"), serde_json::to_vec(&manifest).unwrap()).unwrap();

        let run = |role: &str, args: &[&str]| {
            let mut command = Command::new(installed.join("rounds"));
            command
                .args(["--json", "--root"])
                .arg(&fixture.0)
                .args(["build", &tree])
                .args(args)
                .env("ROUNDS_ROLE", role)
                .env("ROUNDS_AGENT", "tester")
                .env_remove("ROUNDS_CARD");
            let output = if args.contains(&"--no-wait") {
                command.output()
            } else {
                command.serve_output()
            }
            .unwrap();
            let document: Value = serde_json::from_slice(&output.stdout).unwrap_or_else(|e| panic!("{e}: {output:?}"));
            (output.status.code(), document)
        };
        let (code, result) = run("worker", &["--profile", "default"]);
        assert_eq!(code, Some(0), "{result}");
        assert_eq!(result["build"]["artifact"]["reused"], true);
        let id = result["job_id"].as_str().unwrap();
        let audit = fs::read_to_string(fixture.0.join("tmp/state/audit.jsonl")).unwrap();
        let rows: Vec<Value> = audit.lines().map(|line| serde_json::from_str(line).unwrap()).collect();
        assert_eq!(rows.len(), 1, "{audit}");
        assert_eq!(rows[0]["job_id"], id);
        let persisted = fs::read(fixture.0.join("tmp/runs").join(id).join("result.json")).unwrap();
        let decoded = rounds_core::result::Document::decode(&persisted).unwrap();
        assert_eq!(decoded.status, rounds_core::result::Status::Pass);
        assert_eq!(decoded.block["build"].get("compare_unmatched"), Some(&Value::Null));
        let steps = result["timings"]["steps"].as_array().unwrap();
        assert_eq!(steps.len(), 1);
        assert_eq!(steps[0]["name"], "tree-check");
        for field in ["cpu_percent", "mem_percent", "mem_available_gib", "free_gib"] {
            assert_eq!(result["admission"].get(field), Some(&Value::Null), "{field}");
        }

        // Time the published-hit request in process, after fixture and CLI setup.
        let state = rounds_core::state::State::open(&fixture.0).unwrap();
        let caller = rounds_core::result::Caller {
            role: rounds_core::result::Role::Worker,
            agent: "tester".into(),
            card: None,
        };
        let rounds = installed.join("rounds");
        let config = build::Config {
            rounds: &rounds,
            digest: &toolchain,
            jobs: 4,
            tool: decoded.tool,
        };
        let request = build::Request {
            tree: &tree,
            profile: "default",
            compare: None,
            verify_repro: false,
            no_wait: false,
        };
        let start = std::time::Instant::now();
        let hit = build::execute(&state, &caller, &config, &request);
        let elapsed = start.elapsed();
        let hit = hit.unwrap();
        assert_eq!(hit.status, rounds_core::result::Status::Pass);
        assert_eq!(hit.block["build"]["artifact"]["reused"], true);
        assert!(
            elapsed < std::time::Duration::from_secs(1),
            "build cache hit took {elapsed:?}"
        );

        let (code, result) = run("worker", &["--no-wait", "--profile", "default"]);
        assert_eq!(code, Some(2), "{result}");
        assert_eq!(result["reason"], "no scheduler (rounds serve is not running)");
        let state = fixture.0.join("tmp/state");
        let directory = fs::File::open(&state).unwrap();
        use std::os::fd::AsRawFd;
        let address = format!("/proc/self/fd/{}/rounds.sock", directory.as_raw_fd());
        fs::remove_file(state.join("rounds.sock")).unwrap();
        let listener = std::os::unix::net::UnixListener::bind(address).unwrap();
        drop(listener);
        let (code, result) = run("worker", &["--no-wait", "--profile", "default"]);
        assert_eq!(code, Some(2), "{result}");
        assert_eq!(result["reason"], "no scheduler (rounds serve is not running)");
        let output = Command::new(installed.join("rounds"))
            .arg("--root")
            .arg(&fixture.0)
            .args(["build", &tree, "--no-wait", "--profile", "default"])
            .env("ROUNDS_ROLE", "worker")
            .env("ROUNDS_AGENT", "tester")
            .env_remove("ROUNDS_CARD")
            .output()
            .unwrap();
        assert_eq!(output.status.code(), Some(2));
        assert_eq!(output.stderr, b"refused: no scheduler (rounds serve is not running)\n");
        let queue = fixture.0.join("tmp/state/queue");
        assert!(!queue.exists() || fs::read_dir(queue).unwrap().next().is_none());
        let jobs = fixture.0.join("tmp/jobs");
        assert!(!jobs.exists() || fs::read_dir(jobs).unwrap().next().is_none());

        let (code, result) = run("worker", &["--profile", "missing"]);
        assert_eq!(code, Some(2), "{result}");
        assert_eq!(result["reason"], "unknown profile missing");

        let (code, result) = run("publisher", &["--profile", "default"]);
        assert_eq!(code, Some(2), "{result}");
        assert_eq!(result["reason"], "role publisher may not call build");

        let mut queued = Command::new(installed.join("rounds"));
        queued
            .args(["--json", "--root"])
            .arg(&fixture.0)
            .args(["build", &tree, "--no-wait", "--profile", "default"])
            .env("ROUNDS_ROLE", "worker")
            .env("ROUNDS_AGENT", "tester")
            .env_remove("ROUNDS_CARD");
        let daemon = queued.serve_session().unwrap().unwrap();
        let reply = queued.output().unwrap();
        assert_eq!(reply.status.code(), Some(7), "{reply:?}");
        let pending: Value = serde_json::from_slice(&reply.stdout).unwrap();
        assert_eq!(pending["schema"], "rounds.pending/1");
        let job = pending["job_id"].as_str().unwrap();
        let path = fixture.0.join("tmp/runs").join(job).join("result.json");
        let deadline = Instant::now() + Duration::from_secs(30);
        while !path.exists() {
            assert!(Instant::now() < deadline, "queued build did not finish");
            std::thread::sleep(Duration::from_millis(100));
        }
        let built: Value = serde_json::from_slice(&fs::read(path).unwrap()).unwrap();
        assert_eq!(built["status"], "pass");
        assert_eq!(built["build"]["artifact"]["reused"], true);
        drop(daemon);

        let import = fixture.0.join("tmp/toolchain").join(&toolchain);
        fs::create_dir_all(&import).unwrap();
        fs::write(import.join("MANIFEST"), "modified").unwrap();
        let runs = fixture.0.join("tmp/runs");
        let before = fs::read_dir(&runs).unwrap().count();
        let (code, result) = run("worker", &["--verify-repro", "--profile", "default"]);
        assert_eq!(code, Some(2), "{result}");
        assert_eq!(result["name"], "refused");
        assert_eq!(result["reason"], format!("toolchain {toolchain} modified: MANIFEST"));
        assert_eq!(fs::read_dir(runs).unwrap().count(), before);
    }

    #[test]
    fn queue_cancel_with_global_options_appends_one_audit_entry() {
        use rounds_core::result::{Document, Pending};
        use rounds_core::state::State;

        let fixture = Fixture::new("queue-cancel");
        let state = State::open(&fixture.0).unwrap();
        state
            .json("state/host.json", &serde_json::json!({"admission":"stopped"}))
            .unwrap();
        let document: Document =
            serde_json::from_slice(include_bytes!("../../../tests/fixtures/results/gate.json")).unwrap();
        state
            .scheduler()
            .unwrap()
            .submit(Pending::from(&document), None)
            .unwrap();

        let output = fixture
            .command("fixture")
            .env("ROUNDS_ROLE", "coordinator")
            .args(["--json", "queue", "cancel", &document.job_id])
            .serve_output()
            .unwrap();
        assert_eq!(output.status.code(), Some(0), "{output:?}");
        let audit = fs::read_to_string(state.path("state/audit.jsonl").unwrap()).unwrap();
        let mut lines = audit.lines();
        let entry: Value = serde_json::from_str(lines.next().unwrap()).unwrap();
        assert_eq!(entry["job_id"], document.job_id);
        assert_eq!(entry["cancelled"], "waiting");
        assert_eq!(entry["argv"], serde_json::json!(["queue", "cancel", document.job_id]));
        assert!(lines.next().is_none(), "{audit}");
    }

    #[test]
    fn local_commands_refuse_empty_or_blank_agent() {
        let fixture = Fixture::new("missing-agent");
        let commands: &[&[&str]] = &[
            &["build", "--which", "2026.12.3.20000"],
            &["work", "start", "448"],
            &["work", "status"],
            &["work", "list"],
            &["work", "drop", "unused"],
            #[cfg(target_os = "linux")]
            &["toolchain", "import", "unused", "--system-list", "unused"],
            #[cfg(target_os = "linux")]
            &["toolchain", "verify"],
            #[cfg(target_os = "linux")]
            &["toolchain", "list"],
        ];
        for agent in ["", " \t"] {
            for args in commands {
                let output = fixture
                    .command(agent)
                    .env("ROUNDS_ROLE", "owner")
                    .args(*args)
                    .serve_output()
                    .unwrap();
                assert_eq!(
                    (output.status.code(), String::from_utf8_lossy(&output.stderr).as_ref()),
                    (Some(2), "refused: invalid or missing role token\n"),
                    "args: {args:?}, agent: {agent:?}"
                );
            }
        }
    }

    #[test]
    fn recover_retry_audits_role_and_eligibility_refusals() {
        let test = Fixture::new("recover-retry");
        let id = "gate-20261204T041000Z-12345678";
        for (role, expected) in [("worker", "role may not call"), ("coordinator", "is not a job kept")] {
            let output = test
                .command("alice")
                .env("ROUNDS_ROLE", role)
                .args(["--json", "recover", "--retry", id])
                .serve_output()
                .unwrap();
            assert_eq!(output.status.code(), Some(2));
            let json: Value = serde_json::from_slice(&output.stdout).unwrap();
            assert_eq!(json["schema"], "rounds.error/1");
            assert!(json["reason"].as_str().unwrap().contains(expected));
        }
        let audit = fs::read_to_string(test.0.join("tmp/state/audit.jsonl")).unwrap();
        let rows: Vec<Value> = audit.lines().map(|line| serde_json::from_str(line).unwrap()).collect();
        assert_eq!(rows.len(), 2);
        for row in rows {
            assert_eq!(row["exit_code"], 2);
            assert_eq!(row["job_id"], id);
        }
    }

    #[test]
    fn review_override_requires_owner_and_records_the_exact_tree() {
        let fixture = Fixture::new("risk-override");
        let src = fixture.0.join("src");
        let tree = git(&src, &["rev-parse", "HEAD^{tree}"]);
        let mirror = fixture.0.join("tmp/mirror/vgpu-drivers.git");
        fs::create_dir_all(mirror.parent().unwrap()).unwrap();
        git(&src, &["clone", "--bare", ".", mirror.to_str().unwrap()]);
        let path = fixture.0.join(format!("tmp/state/overrides/{tree}.json"));
        for role in ["worker", "reviewer", "coordinator", "owner"] {
            let output = fixture
                .command("test-owner")
                .env("ROUNDS_ROLE", role)
                .args(["review", "override", &tree, "--reason", "examine a restart"])
                .serve_output()
                .unwrap();
            assert_eq!(
                output.status.code(),
                Some(if role == "owner" { 0 } else { 2 }),
                "{output:?}"
            );
            assert_eq!(path.exists(), role == "owner");
        }
        let record: Value = serde_json::from_slice(&fs::read(path).unwrap()).unwrap();
        assert_eq!(record["tree"], tree);
        assert_eq!(record["owner"], "test-owner");
        assert_eq!(record["reason"], "examine a restart");
    }

    fn git(cwd: &Path, args: &[&str]) -> String {
        let out = Command::new("/usr/bin/git")
            .current_dir(cwd)
            .env_clear()
            .env("PATH", "/usr/bin:/bin")
            .env("GIT_CONFIG_NOSYSTEM", "1")
            .env("GIT_CONFIG_GLOBAL", "/dev/null")
            .args(args)
            .serve_output()
            .unwrap();
        assert!(
            out.status.success(),
            "{args:?}: {}",
            String::from_utf8_lossy(&out.stderr)
        );
        String::from_utf8(out.stdout).unwrap().trim().into()
    }

    fn document(output: Output) -> Value {
        assert!(output.status.success(), "{}", String::from_utf8_lossy(&output.stderr));
        serde_json::from_slice(&output.stdout).unwrap()
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn gen_list_and_refusals() {
        let test = Fixture::new("gen-list");
        let run = |args: &[&str]| {
            test.command("alice")
                .arg("--json")
                .arg("gen")
                .args(args)
                .serve_output()
                .unwrap()
        };
        let list = document(run(&["list"]));
        assert_eq!(list["schema"], "rounds.gen-list/1");
        assert_eq!(list["exit_code"], 0);
        let rows = list["generators"].as_array().unwrap();
        assert_eq!(
            rows.iter().map(|row| row["name"].as_str().unwrap()).collect::<Vec<_>>(),
            [
                "vulkan-unsupported",
                "vulkan-catalog-sweep",
                "gl-fragment",
                "vulkan-icd-argv"
            ]
        );
        assert_eq!(rows[0]["kind"], "checked-in");
        assert_eq!(rows[1]["kind"], "build");
        for (args, reason) in [
            (&["import"][..], "unknown generator import"),
            (&["gl-fragment"][..], "writes a build output"),
        ] {
            let output = run(args);
            assert_eq!(output.status.code(), Some(2), "{output:?}");
            assert!(String::from_utf8_lossy(&output.stdout).contains(reason), "{output:?}");
        }
        for (path, reason) in [
            (test.0.join("src"), "outside tmp"),
            (test.0.join("tmp/work/unrecorded"), "not a recorded work clone"),
        ] {
            let output = run(&["vulkan-unsupported", "--path", path.to_str().unwrap()]);
            assert_eq!(output.status.code(), Some(2), "{output:?}");
            assert!(String::from_utf8_lossy(&output.stdout).contains(reason), "{output:?}");
        }
    }

    #[cfg(target_os = "linux")]
    #[test]
    #[ignore = "requires host vk.xml"]
    fn real_generator_suites_cli() {
        use rounds_core::r#gen::{GENERATORS, VK_XML, digest};

        let test = Fixture::new("gen-real");
        let clone = document(test.start("alice").serve_output().unwrap());
        let clone = Path::new(clone["path"].as_str().unwrap());
        let target = clone.join(GENERATORS[0].output);
        fs::create_dir_all(target.parent().unwrap()).unwrap();
        let commands = target.with_file_name("vulkan_unsupported_commands.txt");
        fs::write(&commands, "").unwrap();

        let executable = test.0.join("rounds");
        fixture_executable::copy(&executable);
        fs::create_dir(test.0.join("config")).unwrap();
        let config = test.0.join("config/rounds.toml");
        let run = |check| {
            let mut command = Command::new(&executable);
            command
                .current_dir(clone)
                .arg("--root")
                .arg(&test.0)
                .env("ROUNDS_ROLE", "worker")
                .env("ROUNDS_AGENT", "alice")
                .env_remove("ROUNDS_CARD")
                .arg("--json")
                .args(["gen", "vulkan-unsupported"]);
            if check {
                command.arg("--check");
            }
            command.serve_output().unwrap()
        };
        let observed = |check, code| {
            let output = run(check);
            assert_eq!(output.status.code(), Some(code), "{output:?}");
            serde_json::from_slice::<Value>(&output.stdout).unwrap()
        };
        let install = |hash: &str| {
            let manifest = format!("system  {hash}  644  {VK_XML}\n");
            let id = digest(manifest.as_bytes());
            let path = test.0.join("tmp/toolchain").join(&id);
            fs::create_dir_all(&path).unwrap();
            fs::write(path.join("MANIFEST"), manifest).unwrap();
            fs::write(&config, format!("[toolchain]\ndriver = {id:?}\n")).unwrap();
            id
        };

        assert!(observed(false, 4).to_string().contains("rounds.toml"));
        let wrong = install(&"0".repeat(64));
        assert!(
            observed(false, 2)
                .to_string()
                .contains(&format!("toolchain {wrong} modified: {VK_XML}"))
        );
        assert!(!target.exists());

        install(&rounds_core::sha256_file(VK_XML).unwrap());
        assert_eq!(observed(true, 1)["status"], "differs");
        assert!(!target.exists());
        let written = observed(false, 0);
        assert_eq!(written["schema"], "rounds.gen/1");
        assert_eq!(written["status"], "written");
        let bytes = fs::read(&target).unwrap();
        assert_eq!(written["sha256"], digest(&bytes));
        assert_eq!(written["bytes"], bytes.len());
        assert_eq!(observed(false, 0)["status"], "unchanged");
        assert_eq!(observed(true, 0)["status"], "matches");
        fs::write(commands, "vkRoundsMissingFixtureCommand\n").unwrap();
        assert_eq!(observed(false, 1)["status"], "error");
        assert_eq!(fs::read(target).unwrap(), bytes);
    }

    #[test]
    fn migration_checks_the_selected_tree_and_reports_verdicts() {
        let test = Fixture::new("migration");
        let src = test.0.join("src");
        fs::create_dir_all(src.join("windrivers2")).unwrap();
        fs::write(src.join("windrivers2/Makefile"), ".PHONY: test\ntest:\n").unwrap();
        fs::write(src.join("check.sh"), "#!/bin/sh\n").unwrap();
        git(&src, &["add", "windrivers2/Makefile", "check.sh"]);
        git(&src, &["commit", "-m", "script inventory"]);
        let origin = git(&src, &["rev-parse", "HEAD"]);
        fs::create_dir_all(src.join("tools/rounds")).unwrap();
        let ledger = format!(
            r#"[ledger]
schema = 1
generated_from = "{origin}"

[[script]]
path = "check.sh"
kind = "sh"
lines = 1
purpose = "check"
callers = ["make:test"]
dest_kind = "c-test"
dest_detail = "test"
owner_card = "PT-12"
status = "open"
"#
        );
        let ledger_path = "tools/rounds/migration.toml";
        fs::write(src.join(ledger_path), &ledger).unwrap();
        git(&src, &["add", ledger_path]);
        git(&src, &["commit", "-m", "valid ledger"]);
        let valid = git(&src, &["rev-parse", "HEAD^{tree}"]);
        fs::write(
            src.join(ledger_path),
            ledger.replace("make:test", "make:.PHONY").replace(
                "path = \"check.sh\"\nkind = \"sh\"",
                "kind = \"sh\"\npath = \"check.sh\"",
            ),
        )
        .unwrap();
        git(&src, &["commit", "-am", "invalid ledger"]);
        let content = "original helper";
        let digest = rounds_core::sha256(content.as_bytes()).unwrap();
        let preserved = test.0.join("tmp/migration-helpers").join(&digest).join("helper.sh");
        fs::create_dir_all(preserved.parent().unwrap()).unwrap();
        fs::write(&preserved, content).unwrap();
        fs::write(
            src.join(ledger_path),
            format!(
                r#"{ledger}
[[untracked_helper]]
path = "tmp/helper.sh"
kind = "sh"
lines = 1
purpose = "helper"
callers = ["doc:fixture"]
dest_kind = "tool-command"
dest_detail = "test"
owner_card = "PT-12"
status = "open"
sha256 = "{digest}"
preserved = "{}"
"#,
                preserved.display(),
            ),
        )
        .unwrap();
        git(&src, &["commit", "-am", "helper ledger"]);
        let helper_tree = git(&src, &["rev-parse", "HEAD^{tree}"]);
        fs::write(
            src.join(ledger_path),
            ledger.replace("dest_kind = \"c-test\"", "dest_kind = \"obsolete\"") + "reason = \"superseded\"\n",
        )
        .unwrap();
        git(&src, &["commit", "-am", "obsolete ledger"]);
        let obsolete_tree = git(&src, &["rev-parse", "HEAD^{tree}"]);
        let mirror = test.0.join("tmp/mirror");
        fs::create_dir(&mirror).unwrap();
        git(&mirror, &["clone", "--bare", "../../src", "vgpu-drivers.git"]);

        let check = |args: &[&str], code| {
            let output = Command::new(env!("CARGO_BIN_EXE_rounds"))
                .args(["--json", "--root"])
                .arg(&test.0)
                .env("ROUNDS_ROLE", "worker")
                .env("ROUNDS_AGENT", "migration test")
                .env_remove("ROUNDS_CARD")
                .args(["migration", "check"])
                .args(args)
                .serve_output()
                .unwrap();
            assert_eq!(output.status.code(), Some(code), "{output:?}");
            let report: Value = serde_json::from_slice(&output.stdout).unwrap();
            assert_eq!(report["schema"], "rounds.migration-check/1");
            assert_eq!(report["exit_code"], code);
            report["failures"].as_array().unwrap().clone()
        };
        assert!(check(&["--tree", &valid], 0).is_empty());
        assert_eq!(check(&["--tree", &valid, "--cutover"], 1)[0]["check"], "cutover");
        assert!(check(&["--tree", &helper_tree], 0).is_empty());
        fs::write(preserved, "modified helper").unwrap();
        assert_eq!(check(&["--tree", &helper_tree], 1)[0]["check"], "preserved");
        assert_eq!(check(&["--tree", &obsolete_tree], 1)[0]["check"], "callers");
        let failures = check(&["--tree", "main~2"], 1);
        assert!(failures.iter().any(|row| row["check"] == "keys"));
        assert!(failures.iter().any(|row| row["check"] == "callers"));
    }

    #[test]
    fn concurrent_clones_keep_private_git_state_and_only_drop_submitted_work() {
        let test = Fixture::new("work");
        let (alice, bob) = std::thread::scope(|scope| {
            let alice = scope.spawn(|| document(test.start("alice").serve_output().unwrap()));
            let bob = scope.spawn(|| document(test.start("bob").serve_output().unwrap()));
            (alice.join().unwrap(), bob.join().unwrap())
        });
        assert_eq!(alice["schema"], "rounds.work/1");
        assert_eq!(alice["exit_code"], 0);
        assert_eq!(alice["base_tree"], bob["base_tree"]);
        let a = Path::new(alice["path"].as_str().unwrap());
        let b = Path::new(bob["path"].as_str().unwrap());
        assert_ne!(a, b);
        assert!(a.join(".git").is_dir() && b.join(".git").is_dir());
        let mirror = test.0.join("tmp/mirror/vgpu-drivers.git");
        let src = test.0.join("src");
        assert_eq!(
            git(a, &["config", "--get", "remote.origin.pushurl"]),
            "rounds-no-push://"
        );
        let object = alice["base_commit"].as_str().unwrap();
        let loose = format!("objects/{}/{}", &object[..2], &object[2..]);
        let a_object = fs::metadata(a.join(".git").join(&loose)).unwrap();
        let b_object = fs::metadata(b.join(".git").join(&loose)).unwrap();
        let mirror_object = fs::metadata(mirror.join(&loose)).unwrap();
        assert_ne!(a_object.ino(), b_object.ino());
        assert_ne!(a_object.ino(), mirror_object.ino());
        let before = git(b, &["write-tree"]);
        fs::write(a.join("file"), b"alice staged this").unwrap();
        git(a, &["add", "file"]);
        git(a, &["stash", "push"]);
        assert_eq!(git(b, &["stash", "list"]), "");
        assert_eq!(git(&mirror, &["for-each-ref", "refs/stash"]), "");
        git(a, &["stash", "pop", "--index"]);
        fs::write(a.join("extra"), b"alice did not stage this").unwrap();
        fs::write(b.join("ignored"), b"ignored content").unwrap();
        assert_eq!(git(b, &["write-tree"]), before);
        assert_eq!(git(b, &["status", "--porcelain"]), "");
        assert_eq!(git(&src, &["status", "--porcelain"]), "");
        assert_eq!(
            git(&mirror, &["rev-parse", "main"]),
            alice["base_commit"].as_str().unwrap()
        );
        let drop = |user, path: &Path, discard| {
            let mut command = test.command(user);
            command.args(["work", "drop"]).arg(path);
            if discard {
                command.arg("--discard");
            }
            command.serve_output().unwrap().status.code()
        };
        assert_eq!(drop("bob", a, true), Some(2));
        assert_eq!(drop("alice", &src, true), Some(2));
        let link = test.0.join("tmp/work/link");
        std::os::unix::fs::symlink(a, &link).unwrap();
        assert_eq!(drop("alice", &link, true), Some(2));
        assert!(a.exists());
        let json_drop = |user, path: &Path, discard| {
            let bin = env!("CARGO_BIN_EXE_rounds");
            let mut command = Command::new(bin);
            command
                .arg("--json")
                .arg("--root")
                .arg(&test.0)
                .args(["work", "drop"])
                .arg(path)
                .env("ROUNDS_ROLE", "worker")
                .env("ROUNDS_AGENT", user)
                .env_remove("ROUNDS_CARD");
            if discard {
                command.arg("--discard");
            }
            command.serve_output().unwrap()
        };
        let conflict = json_drop("alice", a, false);
        assert_eq!(conflict.status.code(), Some(6));
        let error: Value = serde_json::from_slice(&conflict.stdout).unwrap();
        assert_eq!(error["schema"], "rounds.error/1");
        assert_eq!(
            error["detail"],
            serde_json::json!({"staged":["file"], "unstaged":[], "untracked":["extra"]})
        );
        fs::remove_file(a.join("extra")).unwrap();
        assert_eq!(drop("alice", a, false), Some(6));
        git(a, &["commit", "-m", "submission fixture"]);
        assert_eq!(drop("alice", a, false), Some(6));
        git(&mirror, &["fetch", a.to_str().unwrap(), "HEAD:refs/queue/457/1"]);
        assert_eq!(drop("alice", a, false), Some(6), "a mirror ref alone is not a handoff");
        assert!(a.exists());
        let clean = document(json_drop("alice", a, true));
        assert_eq!(clean["schema"], "rounds.work-drop/1");
        assert_eq!(clean["discarded"], true);
        assert_eq!(clean["card"], 457);
        assert_eq!(clean["n"], alice["n"]);
        assert!(clean["removed_bytes"].as_u64().unwrap() > 0);
        assert!(!a.exists());
        assert!(b.exists());
        fs::write(b.join("extra"), b"unfinished").unwrap();
        let discarded = document(json_drop("bob", b, true));
        assert_eq!(discarded["discarded"], true);
        assert!(!b.exists());
        for doc in [&alice, &bob] {
            let n = doc["n"].as_u64().unwrap();
            assert!(!test.0.join(format!("tmp/state/locks/work-457-{n}.lock")).exists());
        }
        assert!(src.exists() && mirror.exists());
        let audit = fs::read_to_string(test.0.join("tmp/state/audit.jsonl")).unwrap();
        assert_eq!(audit.lines().count(), 11);
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn toolchain_commands_share_role_checks_and_audit() {
        let test = Fixture::new("toolchain");
        let denied = test
            .command("alice")
            .args(["toolchain", "import", "staging", "--system-list", "inputs"])
            .serve_output()
            .unwrap();
        assert_eq!(denied.status.code(), Some(2));
        assert_eq!(denied.stderr, b"refused: role worker may not call toolchain import\n");
        assert!(!test.0.join("tmp/toolchain").exists());

        let missing = test
            .command("alice")
            .args(["--json", "toolchain", "verify", &"b".repeat(64)])
            .serve_output()
            .unwrap();
        assert_eq!(missing.status.code(), Some(2));
        assert!(missing.stdout.ends_with(b"  \"exit_code\": 2\n}\n"));
        let result: Value = serde_json::from_slice(&missing.stdout).unwrap();
        assert_eq!(result["schema"], "rounds.toolchain/1");
        assert_eq!(result["mismatches"].as_array().unwrap().len(), 1);
        let audit = fs::read_to_string(test.0.join("tmp/state/audit.jsonl")).unwrap();
        let rows: Vec<Value> = audit.lines().map(|line| serde_json::from_str(line).unwrap()).collect();
        assert_eq!(rows.len(), 2);
        for (row, subcommand) in rows.iter().zip(["import", "verify"]) {
            assert_eq!(row["agent"], "alice");
            assert_eq!(row["role"], "worker");
            assert_eq!(row["exit_code"], 2);
            assert!(row["argv"].as_array().unwrap().contains(&Value::from(subcommand)));
        }
    }

    #[test]
    fn scheduler_passes_live_reservation_and_recovers_dead_reservation() {
        use rounds_core::state::{Event, Op, State};

        let test = Fixture::new("reservation");
        let state = State::open(&test.0).unwrap();
        let mirror = state.lock("mirror", Duration::ZERO).unwrap();
        let mut command = test.start("alice");
        let daemon = command.serve_session().unwrap().unwrap();
        let mut start = command.stdout(Stdio::null()).stderr(Stdio::null()).spawn().unwrap();
        let deadline = Instant::now() + Duration::from_secs(3);
        let reservation = state.tmp().join("state/locks/work-457-1.lock");
        let probe = || state.lock("scheduler", Duration::ZERO);
        let result = || {
            let intent = loop {
                let ledger = state.ledger().unwrap();
                if let Some(intent) = ledger.events().iter().find(|event| event.kind == "work") {
                    break intent.clone();
                }
                assert!(
                    Instant::now() < deadline,
                    "start waited for mirror before publishing intent"
                );
                drop(ledger);
                std::thread::sleep(Duration::from_millis(10));
            };
            let mut mirror_intent = Event::path(
                "mirror",
                "vgpu-drivers",
                &state.path("mirror/vgpu-drivers.git").unwrap(),
            );
            state.ledger().unwrap().record(&mut mirror_intent, Op::Intent).unwrap();
            for _ in 0..2 {
                // Acquire the same scheduler lock and run the same recovery as another command.
                loop {
                    match probe() {
                        Ok(lock) => {
                            drop(lock);
                            break;
                        }
                        Err(error) if error.kind() == std::io::ErrorKind::TimedOut && Instant::now() < deadline => {
                            std::thread::sleep(Duration::from_millis(10));
                        }
                        Err(error) => panic!("start holds scheduler while waiting for mirror: {error}"),
                    }
                }
                drop(state.scheduler().unwrap());
                let latest = state.ledger().unwrap().latest();
                assert_eq!(latest[&("work".into(), intent.id.clone())].op, Op::Intent);
                assert_eq!(latest[&("mirror".into(), "vgpu-drivers".into())].op, Op::Intent);
            }
            assert!(reservation.is_file());
        };
        let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(result));
        drop(daemon);
        let _ = start.kill();
        start.wait().unwrap();
        if let Err(payload) = result {
            std::panic::resume_unwind(payload);
        }
        drop(state.scheduler().unwrap());
        let ops: Vec<_> = state
            .ledger()
            .unwrap()
            .events()
            .iter()
            .filter(|event| event.kind == "work")
            .map(|event| event.op)
            .collect();
        assert_eq!(
            state.ledger().unwrap().latest()[&("mirror".into(), "vgpu-drivers".into())].op,
            Op::Failed
        );
        assert_eq!(ops, [Op::Intent, Op::Failed]);
        assert!(!reservation.exists());
        drop(mirror);
        let restarted = document(test.start("alice").serve_output().unwrap());
        assert_eq!(restarted["n"], 1);
    }

    #[test]
    fn concurrent_toolchain_import_is_refused_before_staging() {
        let test = Fixture::new("toolchain-busy");
        let state = rounds_core::state::State::open(&test.0).unwrap();
        let _import_lock = state.try_toolchain_lock().unwrap().unwrap();
        let denied = test
            .command("alice")
            .env("ROUNDS_ROLE", "coordinator")
            .args(["--json", "toolchain", "import", "staging", "--system-list", "inputs"])
            .serve_output()
            .unwrap();
        assert_eq!(denied.status.code(), Some(2));
        let result: Value = serde_json::from_slice(&denied.stdout).unwrap();
        assert_eq!(result["schema"], "rounds.error/1");
        assert_eq!(result["reason"], "toolchain lock held (another import or gc)");
        let text = test
            .command("alice")
            .env("ROUNDS_ROLE", "coordinator")
            .args(["toolchain", "import", "staging", "--system-list", "inputs"])
            .serve_output()
            .unwrap();
        assert_eq!(text.status.code(), Some(2));
        assert_eq!(text.stderr, b"refused: toolchain lock held (another import or gc)\n");
        assert!(!test.0.join("tmp/toolchain").exists());
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn import_worker_releases_toolchain_lock_when_supervisor_dies() {
        use rounds_core::state::State;

        let test = Fixture::new("import-supervisor-death");
        let state = State::open(&test.0).unwrap();
        let staging = test.0.join("staging");
        let inputs = test.0.join("inputs");
        fs::create_dir(&staging).unwrap();
        assert!(Command::new("/usr/bin/mkfifo").arg(&inputs).status().unwrap().success());
        let mut command = test.command("alice");
        command
            .env("ROUNDS_ROLE", "coordinator")
            .args(["toolchain", "import"])
            .arg(staging)
            .arg("--system-list")
            .arg(inputs)
            .stderr(Stdio::null());
        let daemon = command.serve_session().unwrap().unwrap();
        let mut client = command.spawn().unwrap();
        let toolchains = test.0.join("tmp/toolchain");
        let start = Instant::now();
        let worker = loop {
            let worker = fs::read_dir(&toolchains)
                .ok()
                .into_iter()
                .flatten()
                .flatten()
                .find_map(|dir| dir.file_name().to_str()?.strip_prefix(".import-")?.parse::<u32>().ok());
            if let Some(worker) = worker {
                break worker;
            }
            if start.elapsed() >= Duration::from_secs(5) {
                let _ = client.kill();
                client.wait().unwrap();
                panic!("worker did not create its import scratch directory");
            }
            std::thread::sleep(Duration::from_millis(25));
        };
        assert!(state.try_toolchain_lock().unwrap().is_none());
        drop(daemon);
        client.wait().unwrap();

        let start = Instant::now();
        let mut stopped = false;
        while start.elapsed() < Duration::from_secs(5) {
            let alive = fs::read_to_string(format!("/proc/{worker}/stat"))
                .is_ok_and(|stat| !stat.rsplit_once(") ").unwrap().1.starts_with("Z "));
            if !alive && state.try_toolchain_lock().unwrap().is_some() {
                stopped = true;
                break;
            }
            std::thread::sleep(Duration::from_millis(25));
        }
        if !stopped {
            Command::new("/usr/bin/kill")
                .args(["-KILL", &worker.to_string()])
                .status()
                .unwrap();
        }
        assert!(
            stopped,
            "worker survived supervisor death or retained the toolchain lock"
        );
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn catgen_matches_recorded_legacy_file_inputs() {
        let fixture = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../tests/fixtures/catgen/generate");
        let test = Fixture::new("catgen");
        let helper = test.0.join("osvgpu-catgen");
        std::os::unix::fs::symlink(env!("CARGO_BIN_EXE_rounds"), &helper).unwrap();
        for directory in ["first", "second"] {
            let output_dir = test.0.join(directory);
            fs::create_dir(&output_dir).unwrap();
            let output = Command::new(&helper)
                .current_dir(&output_dir)
                .env_clear()
                .env("ROUNDS_DRIVER_TOOLCHAIN", &test.0)
                .env("WDDM_DRIVER_VER", "12/03/2026,2026.12.3.20000")
                .env("SOURCE_DATE_EPOCH", "1796256000")
                .args([
                    "-o",
                    "osvgpu-wddm.cat.unsigned",
                    "-h",
                    "PNP0F13",
                    "-O",
                    "_v100_X64_24H2",
                    "-A",
                    "2:10.0",
                ])
                .args(["D-signed.dll", "C-not-pe.bin", "B-empty", "A-text.inf"].map(|name| fixture.join(name)))
                .serve_output()
                .unwrap();
            assert!(output.status.success(), "{}", String::from_utf8_lossy(&output.stderr));
            let actual = fs::read(output_dir.join("osvgpu-wddm.cat.unsigned")).unwrap();
            let expected = include_bytes!("../../../tests/fixtures/catgen/generate/osvgpu-wddm.cat.unsigned");
            assert!(actual == expected, "catalogue differs from the legacy recording");
        }
    }

    #[test]
    fn work_recovery_leaves_an_active_import_partial_intact() {
        use rounds_core::state::{Event, Op, State};

        let test = Fixture::new("live-import");
        let state = State::open(&test.0).unwrap();
        let import = state.try_toolchain_lock().unwrap().unwrap();
        let path = state
            .path(format!("toolchain/{}.partial.import-1", "a".repeat(64)))
            .unwrap();
        fs::create_dir_all(&path).unwrap();
        fs::write(path.join("payload"), "in-progress import").unwrap();
        let mut event = Event::path("toolchain-partial", "import-1", &path);
        state.ledger().unwrap().record(&mut event, Op::Intent).unwrap();

        let started = document(test.start("alice").serve_output().unwrap());
        assert_eq!(fs::read_to_string(path.join("payload")).unwrap(), "in-progress import");
        let dropped = test
            .command("alice")
            .args(["work", "drop", started["path"].as_str().unwrap(), "--discard"])
            .serve_output()
            .unwrap();
        assert!(dropped.status.success(), "{dropped:?}");
        assert_eq!(fs::read_to_string(path.join("payload")).unwrap(), "in-progress import");
        assert_eq!(
            state.ledger().unwrap().latest()[&(event.kind.clone(), event.id.clone())].op,
            Op::Intent
        );
        drop(import);
        let mut work = Event::path("work", "457-2", &state.path("work/457-2").unwrap());
        state.ledger().unwrap().record(&mut work, Op::Intent).unwrap();
        drop(state.scheduler().unwrap());
        let latest = state.ledger().unwrap().latest();
        assert!(latest[&(work.kind, work.id)].seq < latest[&(event.kind.clone(), event.id.clone())].seq);
        assert!(!path.exists());
        assert_eq!(
            state.ledger().unwrap().latest()[&(event.kind.clone(), event.id.clone())].op,
            Op::Failed
        );
    }

    #[test]
    fn build_multicalls_record_exact_arguments_and_relative_cwd() {
        let test = Fixture::new("multicall-log");
        let scratch = test.0.join("tmp/scratch");
        let cwd = scratch.join("src/windrivers2/subdir");
        fs::create_dir_all(&cwd).unwrap();
        fs::create_dir_all(scratch.join("logs")).unwrap();
        for name in ["osvgpu-catgen", "osvgpu-sign"] {
            let helper = scratch.join(name);
            std::os::unix::fs::symlink(env!("CARGO_BIN_EXE_rounds"), &helper).unwrap();
            let output = Command::new(helper)
                .current_dir(&cwd)
                .env_clear()
                .env("ROUNDS_BUILD_SCRATCH", &scratch)
                .env("ROUNDS_DRIVER_TOOLCHAIN", &scratch)
                .args(["wrong flag", "path with spaces"])
                .serve_output()
                .unwrap();
            assert_eq!(output.status.code(), Some(127));
        }
        let log = fs::read_to_string(scratch.join("logs/multicall.jsonl")).unwrap();
        let rows: Vec<Value> = log.lines().map(|line| serde_json::from_str(line).unwrap()).collect();
        assert_eq!(
            rows,
            [
                serde_json::json!({"argv": [scratch.join("osvgpu-catgen").to_str().unwrap(), "wrong flag", "path with spaces"], "cwd": "subdir"}),
                serde_json::json!({"argv": [scratch.join("osvgpu-sign").to_str().unwrap(), "wrong flag", "path with spaces"], "cwd": "subdir"}),
            ]
        );
    }

    #[test]
    fn toolchain_list_contains_only_published_driver_digests() {
        let test = Fixture::new("toolchain-list");
        let digest = "a".repeat(64);
        for name in [
            &digest,
            "rust-1.100.0",
            &format!("{digest}.partial.import-1"),
            &format!("{digest}.partial..import-1"),
        ] {
            let path = test.0.join("tmp/toolchain").join(name);
            fs::create_dir_all(&path).unwrap();
            fs::write(path.join("MANIFEST.sha256"), &digest).unwrap();
        }
        let output = test
            .command("alice")
            .args(["--json", "toolchain", "list"])
            .serve_output()
            .unwrap();
        assert!(output.status.success());
        assert!(output.stdout.ends_with(b"  \"exit_code\": 0\n}\n"));
        let doc: Value = serde_json::from_slice(&output.stdout).unwrap();
        let rows = doc["toolchains"].as_array().unwrap();
        assert_eq!(rows.len(), 1);
        assert_eq!(rows[0]["name"], digest);
    }

    fn step_gate_with_byte(byte: u8, program: &str, args: &[&str]) -> Output {
        let mut child = Command::new(env!("CARGO_BIN_EXE_rounds"))
            .args(["__rounds-local-step", program])
            .args(args)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .spawn()
            .unwrap();
        child.stdin.take().unwrap().write_all(&[byte]).unwrap();
        child.wait_with_output().unwrap()
    }

    #[test]
    fn step_gate_rejects_zero() {
        let output = step_gate_with_byte(b'0', "/usr/bin/true", &[]);
        assert_eq!(output.status.code(), Some(4));
    }

    #[test]
    fn released_step_gate_uses_null_stdin() {
        let output = step_gate_with_byte(b'1', "/usr/bin/readlink", &["/proc/self/fd/0"]);
        assert!(output.status.success());
        assert_eq!(output.stdout, b"/dev/null\n");
    }

    #[test]
    fn unopened_step_gate_never_executes() {
        let status = Command::new(env!("CARGO_BIN_EXE_rounds"))
            .args(["__rounds-local-step", "/usr/bin/true"])
            .stdin(std::process::Stdio::null())
            .serve_output()
            .unwrap();
        assert_eq!(status.status.code(), Some(4));
    }
}

#[cfg(unix)]
mod generator_multicall {
    use std::{fs, os::unix::fs::symlink, path::PathBuf, process::Command};

    struct Scratch(PathBuf);
    impl Drop for Scratch {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }

    #[test]
    fn miniport_check_propagates_the_pe_verdict() {
        let scratch = Scratch(std::env::temp_dir().join(format!("rounds-miniport-{}", std::process::id())));
        fs::create_dir(&scratch.0).unwrap();
        let executable = scratch.0.join("osvgpu-gen");
        symlink(env!("CARGO_BIN_EXE_rounds"), &executable).unwrap();
        let image = scratch.0.join("miniport.sys");
        let run = || {
            Command::new(&executable)
                .arg("check-miniport-sections")
                .arg(&image)
                .output()
                .unwrap()
        };
        let cases: serde_json::Value =
            serde_json::from_str(include_str!("../../../tests/fixtures/build/miniport-sections.json")).unwrap();
        for case in cases.as_array().unwrap() {
            let hex = case["image_hex"].as_str().unwrap();
            let bytes: Vec<_> = (0..hex.len())
                .step_by(2)
                .map(|offset| u8::from_str_radix(&hex[offset..offset + 2], 16).unwrap())
                .collect();
            fs::write(&image, bytes).unwrap();
            let output = run();
            if let Some(error) = case["error"].as_str() {
                assert_eq!(output.status.code(), Some(1), "{output:?}");
                assert!(String::from_utf8_lossy(&output.stderr).contains(error), "{output:?}");
            } else {
                assert!(output.status.success(), "{output:?}");
            }
        }
    }

    #[test]
    fn fixtures_are_byte_identical_from_two_working_directories() {
        let scratch = std::env::temp_dir().join(format!("rounds-gen-multicall-{}", std::process::id()));
        fs::create_dir(&scratch).unwrap();
        let scratch = Scratch(scratch);
        let executable = scratch.0.join("osvgpu-gen");
        symlink(env!("CARGO_BIN_EXE_rounds"), &executable).unwrap();
        let fixtures = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../tests/fixtures/gen");

        let cases: [(&str, &str, &[&str], &str); 4] = [
            (
                "vulkan-unsupported",
                "dependency-order",
                &["vk.xml", "commands.txt", "out"],
                "out",
            ),
            (
                "vulkan-catalog-sweep",
                "core-fields",
                &["catalog.json", "vk.xml", "supplement.xml", "out"],
                "out",
            ),
            (
                "gl-fragment",
                "output",
                &["--source", "fragment.cpp", "--output", "nested/out"],
                "nested/out",
            ),
            ("vulkan-icd-argv", "utf8", &["--output", "out", "--"], "out"),
        ];
        for (name, case, args, output) in cases {
            let fixture = fixtures.join(name).join(case);
            let tokens: Vec<String> = if name == "vulkan-icd-argv" {
                serde_json::from_slice(&fs::read(fixture.join("tokens.json")).unwrap()).unwrap()
            } else {
                Vec::new()
            };
            let run = |index| {
                let cwd = scratch.0.join(format!("{name}-{index}"));
                fs::create_dir(&cwd).unwrap();
                for entry in fs::read_dir(&fixture).unwrap() {
                    let entry = entry.unwrap();
                    fs::copy(entry.path(), cwd.join(entry.file_name())).unwrap();
                }
                let mut command = Command::new(&executable);
                let result = command
                    .current_dir(&cwd)
                    .arg(name)
                    .args(args)
                    .args(&tokens)
                    .output()
                    .unwrap();
                assert!(result.status.success(), "{name}: {result:?}");
                (cwd.clone(), fs::read(cwd.join(output)).unwrap())
            };
            let (cwd, first) = run(1);
            let (_, second) = run(2);
            assert_eq!(first, second, "{name}");
            assert_eq!(first, fs::read(fixture.join("expected")).unwrap(), "{name}");

            if name == "vulkan-unsupported" {
                let check = || {
                    Command::new(&executable)
                        .current_dir(&cwd)
                        .args([name, "--check", "vk.xml", "commands.txt", output])
                        .output()
                        .unwrap()
                };
                assert_eq!(check().status.code(), Some(0));
                fs::write(cwd.join(output), b"stale\r\n").unwrap();
                let result = check();
                assert_eq!(result.status.code(), Some(1));
                assert!(String::from_utf8_lossy(&result.stderr).contains("out differs"));
                assert_eq!(fs::read(cwd.join(output)).unwrap(), b"stale\r\n");
            }
        }

        for args in [
            &["unknown"][..],
            &["gl-fragment", "--source=in", "--output", "out"][..],
            &["vulkan-catalog-sweep", "--check", "registry", "supplement", "out"][..],
            &["vulkan-icd-argv", "--output", "out"][..],
        ] {
            let result = Command::new(&executable)
                .current_dir(&scratch.0)
                .args(args)
                .output()
                .unwrap();
            assert_eq!(result.status.code(), Some(127), "{args:?}");
            assert!(String::from_utf8_lossy(&result.stderr).contains("unexpected call"));
        }
        let result = Command::new(&executable)
            .current_dir(&scratch.0)
            .args(["vulkan-icd-argv", "--output", "missing/out", "--"])
            .output()
            .unwrap();
        assert_eq!(result.status.code(), Some(1));
        assert!(String::from_utf8_lossy(&result.stderr).contains("missing/out"));
        assert!(!scratch.0.join("missing").exists());
    }
}

#[cfg(unix)]
#[test]
fn recover_retry_malformed_id_is_a_usage_error() {
    let output = Command::new(env!("CARGO_BIN_EXE_rounds"))
        .args(["--json", "recover", "--retry", "../bad"])
        .output()
        .unwrap();
    assert_eq!(output.status.code(), Some(64));
    let json: serde_json::Value = serde_json::from_slice(&output.stdout).unwrap();
    assert_eq!(json["schema"], "rounds.error/1");
    assert_eq!(json["exit_code"], 64);
}

#[cfg(unix)]
#[test]
fn gc_report_reads_ledger_categories() {
    use rounds_core::state::{Event, Op, State};
    use serve_fixture::ServeFixture as _;
    use std::fs;

    let root = std::env::temp_dir().join(format!("rounds-gc-report-{}", std::process::id()));
    fs::create_dir_all(root.join("src/.git")).unwrap();
    fs::create_dir(root.join("tmp")).unwrap();
    let state = State::open(&root).unwrap();
    let mut event = Event::path("toolchain-partial", "test", &state.tmp().join("toolchain/.test"));
    event.bytes = Some(42);
    state.ledger().unwrap().record(&mut event, Op::Created).unwrap();

    let gc = |args: &[&str], role: &str| {
        Command::new(env!("CARGO_BIN_EXE_rounds"))
            .arg("--root")
            .arg(&root)
            .args(args)
            .env("ROUNDS_ROLE", role)
            .env("ROUNDS_AGENT", "report-test")
            .env_remove("ROUNDS_CARD")
            .serve_output()
            .unwrap()
    };
    let assert_document = |output: std::process::Output, exit_code: u8| {
        assert_eq!(output.status.code(), Some(i32::from(exit_code)), "{output:?}");
        let stdout = String::from_utf8(output.stdout).unwrap();
        let value: serde_json::Value = serde_json::from_str(&stdout).unwrap();
        assert_eq!(value["schema"], "rounds.gc/1");
        assert_eq!(value["exit_code"], exit_code);
        assert!(stdout.trim_end().ends_with(&format!("\"exit_code\": {exit_code}\n}}")));
        value
    };

    let text = gc(&["gc", "--report"], "worker");
    assert!(text.status.success(), "{text:?}");
    assert!(
        String::from_utf8(text.stdout)
            .unwrap()
            .lines()
            .any(|line| line == "toolchain\t42")
    );

    let report = assert_document(gc(&["--json", "gc", "--report"], "worker"), 0);
    assert_eq!(report["bytes"]["toolchain"], 42);
    let plan = assert_document(gc(&["--json", "gc"], "worker"), 0);
    assert_eq!(plan["removals"], serde_json::json!([]));
    let refused = gc(&["--json", "gc", "--apply"], "worker");
    assert_eq!(refused.status.code(), Some(2), "{refused:?}");
    assert_document(gc(&["--json", "gc", "--apply"], "coordinator"), 0);

    let id = "gate-20261204T033000Z-0000000b";
    let path = state.path(format!("runs/{id}")).unwrap();
    fs::create_dir_all(&path).unwrap();
    let mut event = Event::path("run", id, &path);
    event.card = Some(457);
    state.ledger().unwrap().record(&mut event, Op::Created).unwrap();
    let failed = assert_document(gc(&["--json", "gc", "--apply"], "owner"), 4);
    assert_eq!(failed["board_error"]["card"], 457);
    assert_eq!(failed["board_error"]["kind"], "unparsable");
    assert!(
        failed["board_error"]["detail"]
            .as_str()
            .unwrap()
            .contains("installed binary")
    );
    assert_eq!(failed["removals"], serde_json::json!([]));
    assert!(path.exists());
    fs::remove_dir_all(&root).unwrap();
}

#[cfg(unix)]
#[test]
fn gc_rejects_apply_with_report() {
    for flags in [["--apply", "--report"], ["--report", "--apply"]] {
        let output = Command::new(env!("CARGO_BIN_EXE_rounds"))
            .args(["--json", "gc"])
            .args(flags)
            .output()
            .unwrap();
        assert_eq!(output.status.code(), Some(64));
    }
}
