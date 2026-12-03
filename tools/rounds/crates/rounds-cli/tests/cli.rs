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
    use serde_json::Value;
    use std::fs;
    use std::os::unix::fs::MetadataExt;
    use std::path::{Path, PathBuf};
    use std::process::{Command, Output, Stdio};
    use std::time::{Duration, Instant};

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

    fn git(cwd: &Path, args: &[&str]) -> String {
        let out = Command::new("/usr/bin/git")
            .current_dir(cwd)
            .env_clear()
            .env("PATH", "/usr/bin:/bin")
            .env("GIT_CONFIG_NOSYSTEM", "1")
            .env("GIT_CONFIG_GLOBAL", "/dev/null")
            .args(args)
            .output()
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

    #[test]
    fn concurrent_clones_keep_private_git_state_and_only_drop_submitted_work() {
        let test = Fixture::new("work");
        let launch = |user| test.start(user).stdout(std::process::Stdio::piped()).spawn().unwrap();
        let alice = launch("alice");
        let bob = launch("bob");
        let alice = document(alice.wait_with_output().unwrap());
        let bob = document(bob.wait_with_output().unwrap());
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
            command.output().unwrap().status.code()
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
            command.output().unwrap()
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
        let clean = document(json_drop("alice", a, false));
        assert_eq!(clean["schema"], "rounds.work-drop/1");
        assert_eq!(clean["discarded"], false);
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
        assert_eq!(audit.lines().count(), 10);
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn toolchain_commands_share_role_checks_and_audit() {
        let test = Fixture::new("toolchain");
        let denied = test
            .command("alice")
            .args(["toolchain", "import", "staging", "--system-list", "inputs"])
            .output()
            .unwrap();
        assert_eq!(denied.status.code(), Some(2));
        assert_eq!(
            denied.stderr,
            b"refused: toolchain import requires owner or coordinator role\n"
        );
        assert!(!test.0.join("tmp/toolchain").exists());

        let missing = test
            .command("alice")
            .args(["--json", "toolchain", "verify", &"b".repeat(64)])
            .output()
            .unwrap();
        assert_eq!(missing.status.code(), Some(2));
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
        let mut start = test
            .start("alice")
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .spawn()
            .unwrap();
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
        start.kill().unwrap();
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
        let restarted = document(test.start("alice").output().unwrap());
        assert_eq!(restarted["n"], 1);
    }

    #[test]
    fn unopened_step_gate_never_executes() {
        let status = Command::new(env!("CARGO_BIN_EXE_rounds"))
            .args(["__rounds-local-step", "/usr/bin/true"])
            .stdin(std::process::Stdio::null())
            .output()
            .unwrap();
        assert_eq!(status.status.code(), Some(4));
    }
}
