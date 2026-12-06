#![cfg(target_os = "linux")]

use serde_json::{Value, json};
use std::fs;
use std::io::{BufRead, BufReader, Write};
use std::os::fd::AsRawFd;
use std::os::unix::net::UnixListener;
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Output, Stdio};
use std::time::{Duration, Instant};

const TOKEN: &str = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
const JOB: &str = "run-20261206T150000Z-00000001";

struct Fixture(PathBuf);

impl Fixture {
    fn new(name: &str) -> Self {
        let root = std::env::temp_dir().join(format!("rounds-client-{name}-{}", std::process::id()));
        fs::create_dir_all(root.join("src/.git")).unwrap();
        fs::create_dir_all(root.join("tmp/state")).unwrap();
        Self(root)
    }

    fn command(&self, json: bool) -> Command {
        let mut command = Command::new(env!("CARGO_BIN_EXE_rounds"));
        if json {
            command.arg("--json");
        }
        command
            .arg("--root")
            .arg(&self.0)
            .env("ROUNDS_TOKEN", TOKEN)
            .env("ROUNDS_ROLE", "owner")
            .env("ROUNDS_AGENT", "forged")
            .env("ROUNDS_CARD", "474");
        command
    }

    fn cli(&self, args: &[&str]) -> Output {
        self.command(true).args(args).output().unwrap()
    }

    fn daemon(&self) -> Daemon {
        let tokens = self.0.join("tmp/state/tokens");
        fs::create_dir_all(&tokens).unwrap();
        let token = tokens.join(format!("{}.json", rounds_core::sha256(TOKEN.as_bytes()).unwrap()));
        fs::write(&token, r#"{"role":"worker","subject":"fixture","issued_utc":"2000-01-01T00:00:00Z","expires_utc":"9999-01-01T00:00:00Z"}"#).unwrap();
        use std::os::unix::fs::PermissionsExt;
        fs::set_permissions(token, fs::Permissions::from_mode(0o600)).unwrap();

        let mut daemon = Daemon(self.command(false).arg("serve").stdin(Stdio::null()).spawn().unwrap());
        let socket = self.0.join("tmp/state/rounds.sock");
        let deadline = Instant::now() + Duration::from_secs(10);
        while !socket.exists() {
            assert!(daemon.0.try_wait().unwrap().is_none(), "fixture daemon exited");
            assert!(Instant::now() < deadline, "fixture daemon did not bind");
            std::thread::sleep(Duration::from_millis(5));
        }
        daemon
    }

    fn socket(&self) -> (fs::File, PathBuf) {
        let directory = fs::File::open(self.0.join("tmp/state")).unwrap();
        let address = Path::new("/proc/self/fd")
            .join(directory.as_raw_fd().to_string())
            .join("rounds.sock");
        (directory, address)
    }
}

impl Drop for Fixture {
    fn drop(&mut self) {
        fs::remove_dir_all(&self.0).unwrap();
    }
}

struct Daemon(Child);

impl Drop for Daemon {
    fn drop(&mut self) {
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}

#[test]
fn cli_forwarded_output_matches_direct_bytes() {
    let fixture = Fixture::new("output-parity");
    let source = fixture.0.join("src");
    let git = |args: &[&str]| {
        let result = Command::new("/usr/bin/git")
            .current_dir(&source)
            .args(["-c", "user.name=Fixture", "-c", "user.email=fixture@example.org"])
            .args(args)
            .output()
            .unwrap();
        assert!(result.status.success(), "{result:?}");
        String::from_utf8(result.stdout).unwrap().trim().to_owned()
    };
    git(&["init", "--initial-branch=main"]);
    git(&["commit", "--allow-empty", "-m", "origin"]);
    let origin = git(&["rev-parse", "HEAD"]);
    fs::create_dir_all(source.join("tools/rounds")).unwrap();
    fs::write(
        source.join("tools/rounds/migration.toml"),
        format!("[ledger]\nschema = 1\ngenerated_from = \"{origin}\"\n"),
    )
    .unwrap();
    git(&["add", "tools/rounds/migration.toml"]);
    git(&["commit", "-m", "ledger"]);
    let mirror = fixture.0.join("tmp/mirror/vgpu-drivers.git");
    git(&["clone", "--bare", ".", mirror.to_str().unwrap()]);

    let _daemon = fixture.daemon();
    for json in [true, false] {
        let mut direct = Command::new(env!("CARGO_BIN_EXE_rounds"));
        if json {
            direct.arg("--json");
        }
        let direct = direct.arg("--version").output().unwrap();
        let forwarded = fixture.command(json).arg("version").output().unwrap();
        assert!(direct.status.success(), "{direct:?}");
        assert_eq!(forwarded.status, direct.status);
        assert_eq!(forwarded.stdout, direct.stdout);
        assert_eq!(forwarded.stderr, direct.stderr);
    }
    let bytes = include_bytes!("../../../tests/fixtures/results/build.json");
    let result = rounds_core::result::Document::decode(bytes).unwrap();
    let run = fixture.0.join("tmp/runs").join(&result.job_id);
    fs::create_dir_all(&run).unwrap();
    fs::write(run.join("result.json"), bytes).unwrap();
    let forwarded = fixture.cli(&["result", "show", &result.job_id]);
    assert!(forwarded.status.success(), "{forwarded:?}");
    assert_eq!(
        forwarded.stdout,
        format!("{}\n", serde_json::to_string_pretty(&result).unwrap()).into_bytes()
    );

    let human = fixture.command(false).args(["migration", "check"]).output().unwrap();
    assert!(human.status.success(), "{human:?}");
    assert_eq!(human.stdout, b"Migration ledger passed\n");
    assert!(human.stderr.is_empty());

    let missing = "b".repeat(64);
    let args = ["toolchain", "verify", &missing];
    let json = fixture.cli(&args);
    let doc: Value = serde_json::from_slice(&json.stdout).unwrap();
    assert_eq!(doc["schema"], "rounds.toolchain/1");
    let reason = doc["mismatches"][0].as_str().unwrap();
    let human = fixture.command(false).args(args).output().unwrap();
    assert_eq!(human.status, json.status);
    assert!(human.stdout.is_empty());
    assert!(String::from_utf8_lossy(&human.stderr).contains(reason.trim_start_matches("refused: ")));
}

#[test]
fn cli_toolchain_verify_preserves_the_requested_rust_name() {
    use std::os::unix::fs::PermissionsExt;

    let fixture = Fixture::new("toolchain-verify");
    let name = "rust-1.100.0";
    let toolchain = fixture.0.join("tmp/toolchain").join(name);
    fs::create_dir_all(&toolchain).unwrap();
    let contents = b"Rust toolchain fixture";
    let manifest = format!("{}  444  fixture\n", rounds_core::sha256(contents.as_slice()).unwrap());
    let digest = rounds_core::sha256(manifest.as_bytes()).unwrap();
    for (file, bytes) in [
        ("fixture", contents.as_slice()),
        ("MANIFEST", manifest.as_bytes()),
        ("MANIFEST.sha256", digest.as_bytes()),
    ] {
        let path = toolchain.join(file);
        fs::write(&path, bytes).unwrap();
        fs::set_permissions(path, fs::Permissions::from_mode(0o444)).unwrap();
    }

    let _daemon = fixture.daemon();
    let args = ["toolchain", "verify", name];
    let json = fixture.cli(&args);
    assert!(json.status.success(), "{json:?}");
    let doc: Value = serde_json::from_slice(&json.stdout).unwrap();
    assert_eq!(doc["digest"], digest);

    let human = fixture.command(false).args(args).output().unwrap();
    assert!(human.status.success(), "{human:?}");
    assert_eq!(
        String::from_utf8(human.stdout).unwrap(),
        "Verified toolchain rust-1.100.0\n"
    );
    assert!(human.stderr.is_empty());
}

#[test]
fn recover_retry_runs_without_a_daemon_and_audits_the_token_role() {
    let fixture = Fixture::new("recover-direct");
    let tokens = fixture.0.join("tmp/state/tokens");
    fs::create_dir_all(&tokens).unwrap();
    let token = tokens.join(format!("{}.json", rounds_core::sha256(TOKEN.as_bytes()).unwrap()));
    for (role, expected) in [("worker", "role may not call"), ("owner", "is not a job kept")] {
        fs::write(
            &token,
            json!({
                "role": role, "subject": "local fixture",
                "issued_utc": "2000-01-01T00:00:00Z", "expires_utc": "9999-01-01T00:00:00Z"
            })
            .to_string(),
        )
        .unwrap();
        use std::os::unix::fs::PermissionsExt;
        fs::set_permissions(&token, fs::Permissions::from_mode(0o600)).unwrap();
        assert!(!fixture.0.join("tmp/state/rounds.sock").exists());
        let reply = fixture.cli(&["recover", "--retry", JOB]);
        assert_eq!(reply.status.code(), Some(2));
        let reply: Value = serde_json::from_slice(&reply.stdout).unwrap();
        assert!(reply["reason"].as_str().unwrap().contains(expected), "{reply}");
    }
    let audit = fs::read_to_string(fixture.0.join("tmp/state/audit.jsonl")).unwrap();
    let rows = audit
        .lines()
        .map(|line| serde_json::from_str::<Value>(line).unwrap())
        .collect::<Vec<_>>();
    assert_eq!(rows.len(), 2);
    for (row, role) in rows.iter().zip(["worker", "owner"]) {
        assert_eq!(row["job_id"], JOB);
        assert_eq!(row["role"], role);
        assert_eq!(row["agent"], "local fixture");
        assert_eq!(row["exit_code"], 2);
    }
}

#[test]
fn invalid_gate_is_rejected_before_connecting() {
    let fixture = Fixture::new("invalid-gate");
    let args = ["gate", "main", "--no-wait", "--bogus"];
    let absent = fixture.cli(&args);
    assert_eq!(absent.status.code(), Some(64), "{absent:?}");

    let (_directory, address) = fixture.socket();
    drop(UnixListener::bind(address).unwrap());
    let stale = fixture.cli(&args);
    assert_eq!(stale.status, absent.status);
    assert_eq!(stale.stdout, absent.stdout);
    fs::remove_file(fixture.0.join("tmp/state/rounds.sock")).unwrap();

    let _daemon = fixture.daemon();
    assert!(
        fixture.cli(&["version"]).status.success(),
        "listener did not authenticate the token"
    );
    let authenticated = fixture.cli(&args);
    assert_eq!(authenticated.status, absent.status);
    assert_eq!(authenticated.stdout, absent.stdout);
    let audit = fs::read_to_string(fixture.0.join("tmp/state/audit.jsonl")).unwrap();
    assert!(!audit.contains("--bogus"), "{audit}");
}

#[test]
fn cli_replays_worker_commands_and_preserves_pending_and_waited_replies() {
    let fixture = Fixture::new("replay");
    let (_directory, address) = fixture.socket();
    let listener = UnixListener::bind(address).unwrap();
    listener.set_nonblocking(true).unwrap();

    let result = json!({"schema":"rounds.result/1", "job_id": JOB, "status":"fail", "exit_code":1});
    let pending =
        json!({"schema":"rounds.pending/1", "job_id":JOB, "state":"queued", "queue_position":1, "exit_code":7});
    let cases: [(&[&str], Value, u8); 7] = [
        (
            &["work", "start", "474"],
            json!({"schema":"rounds.work-start/1","exit_code":0}),
            0,
        ),
        (
            &["build", "main", "--profile", "default"],
            json!({"schema":"rounds.result/1","exit_code":0}),
            0,
        ),
        (&["gate", "main"], json!({"schema":"rounds.result/1","exit_code":0}), 0),
        (
            &["submit", "--title", "fixture", "--path", "/fixture/work"],
            json!({"schema":"rounds.submit/1","exit_code":0}),
            0,
        ),
        (&["run", "main", "--tests", "fixture", "--no-wait"], pending, 7),
        (&["run", "main", "--tests", "fixture"], result.clone(), 1),
        (&["result", "show", JOB], result, 0),
    ];
    std::thread::scope(|scope| {
        let daemon = scope.spawn(|| {
            for (argv, document, exit_code) in &cases {
                let deadline = Instant::now() + Duration::from_secs(10);
                let mut stream = loop {
                    match listener.accept() {
                        Ok((stream, _)) => break stream,
                        Err(err) if err.kind() == std::io::ErrorKind::WouldBlock && Instant::now() < deadline => {
                            std::thread::sleep(Duration::from_millis(5));
                        }
                        Err(err) => panic!("missing client request: {err}"),
                    }
                };
                stream.set_read_timeout(Some(Duration::from_secs(10))).unwrap();
                let mut line = String::new();
                BufReader::new(&stream).read_line(&mut line).unwrap();
                let request: Value = serde_json::from_str(&line).unwrap();
                assert_eq!(
                    request,
                    json!({"schema":"rounds.serve-request/1","token":TOKEN,"card":474,"argv":argv,"json":true})
                );
                writeln!(
                    stream,
                    "{}",
                    json!({
                        "schema":"rounds.serve-response/1", "exit_code":exit_code, "document":document, "stderr":""
                    })
                )
                .unwrap();
            }
        });
        for (argv, expected, code) in &cases {
            let output = fixture.cli(argv);
            assert_eq!(output.status.code(), Some(i32::from(*code)), "{output:?}");
            assert_eq!(&serde_json::from_slice::<Value>(&output.stdout).unwrap(), expected);
        }
        daemon.join().unwrap();
    });
}

#[test]
fn cli_refuses_missing_and_stale_daemon_without_executing_locally() {
    let fixture = Fixture::new("absent");
    for stale in [false, true] {
        if stale {
            let (_directory, address) = fixture.socket();
            drop(UnixListener::bind(address).unwrap());
        }
        for args in [
            &["work", "start", "474"][..],
            &["build", "main", "--profile", "default"],
            &["gate", "main", "--no-wait"],
            &["submit", "--title", "fixture"],
            &["run", "main", "--tests", "fixture"],
        ] {
            let output = fixture.cli(args);
            assert_eq!(output.status.code(), Some(2), "{output:?}");
            let doc: Value = serde_json::from_slice(&output.stdout).unwrap();
            assert_eq!(doc["reason"], "no scheduler (rounds serve is not running)");
        }
    }
    for args in [&["host", "status"][..], &["host", "--json", "--stdin-argv"]] {
        let output = fixture.cli(args);
        assert_eq!(output.status.code(), Some(2), "{output:?}");
        let doc: Value = serde_json::from_slice(&output.stdout).unwrap();
        assert_eq!(doc["reason"], "host requires the Edi forced command");
    }
    for path in ["tmp/work", "tmp/jobs", "tmp/state/queue", "tmp/state/audit.jsonl"] {
        assert!(!fixture.0.join(path).exists(), "unexpected local output {path}");
    }
}

#[test]
fn cli_refuses_direct_toolchain_worker_without_scheduler_parent() {
    let fixture = Fixture::new("import-worker");
    let output = Command::new(env!("CARGO_BIN_EXE_rounds"))
        .arg("--rounds-import-worker")
        .arg(&fixture.0)
        .env("ROUNDS_ROLE", "owner")
        .env("ROUNDS_AGENT", "forged")
        .output()
        .unwrap();
    assert_eq!(output.status.code(), Some(2), "{output:?}");
    assert_eq!(output.stderr, b"refused: expected the scheduler import supervisor\n");
    assert!(!fixture.0.join("tmp/toolchain").exists());
}
