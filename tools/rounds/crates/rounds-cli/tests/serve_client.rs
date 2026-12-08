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
const ADMITTED: &str = "admitted run-20261206T150000Z-00000001 slot=c01 waited_ms=7";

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

    fn mcp(&self, requests: &[Value], exit_code: i32) -> Vec<Value> {
        let mut child = Command::new(env!("CARGO_BIN_EXE_rounds"))
            .arg("--root")
            .arg(&self.0)
            .arg("mcp")
            .env("ROUNDS_TOKEN", TOKEN)
            .env("ROUNDS_ROLE", "owner")
            .env("ROUNDS_AGENT", "forged")
            .env("ROUNDS_CARD", "474")
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .spawn()
            .unwrap();
        let mut stdin = child.stdin.take().unwrap();
        for request in requests {
            writeln!(stdin, "{request}").unwrap();
        }
        drop(stdin);
        let output = child.wait_with_output().unwrap();
        assert_eq!(output.status.code(), Some(exit_code), "{output:?}");
        output
            .stdout
            .lines()
            .map(|line| serde_json::from_str(&line.unwrap()).unwrap())
            .collect()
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

fn migration_mirror(fixture: &Fixture, rows: &str) -> String {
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
        format!("[ledger]\nschema = 1\ngenerated_from = \"{origin}\"\n{rows}"),
    )
    .unwrap();
    git(&["add", "tools/rounds/migration.toml"]);
    git(&["commit", "-m", "ledger"]);
    let mirror = fixture.0.join("tmp/mirror/vgpu-drivers.git");
    git(&["clone", "--bare", ".", mirror.to_str().unwrap()]);

    git(&["rev-parse", "HEAD"])
}

#[test]
fn cli_forwarded_output_matches_direct_bytes() {
    let fixture = Fixture::new("output-parity");
    migration_mirror(&fixture, "");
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

    let version = fixture.cli(&["version"]);
    let denied = fixture.cli(&["migration", "check", "--tree", "missing"]);
    assert_eq!(denied.status.code(), Some(2));
    let replies = fixture.mcp(
        &[
            call("version", json!({})),
            call("result_show", json!({"job":result.job_id})),
            call("migration_check", json!({"tree":"missing"})),
        ],
        0,
    );
    for (reply, cli) in replies.iter().zip([version, forwarded, denied]) {
        assert_eq!(reply["result"]["isError"], !cli.status.success());
        assert_eq!(
            reply["result"]["content"][0]["text"].as_str().unwrap().as_bytes(),
            cli.stdout
        );
    }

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
fn migration_list_reads_selected_tree_and_filters_open_rows() {
    let fixture = Fixture::new("migration-list");
    let tree = migration_mirror(
        &fixture,
        r#"
[[script]]
path = "old.sh"
status = "ported"

[[untracked_helper]]
path = "/usr/local/bin/legacy"
status = "open"
"#,
    );
    let _daemon = fixture.daemon();
    let all = fixture.cli(&["migration", "list"]);
    assert!(all.status.success(), "{all:?}");
    assert!(all.stdout.ends_with(b"  \"exit_code\": 0\n}\n"));
    let all: Value = serde_json::from_slice(&all.stdout).unwrap();
    let open = fixture.cli(&["migration", "list", "--open", "--tree", &tree]);
    assert!(open.status.success(), "{open:?}");
    let replies = fixture.mcp(&[call("migration_list", json!({"open":true,"tree":tree}))], 0);
    assert_eq!(replies[0]["result"]["isError"], false);
    assert_eq!(all["schema"], "rounds.migration-list/1");
    assert_eq!(all["rows"].as_array().unwrap().len(), 2);
    assert_eq!(
        document(&replies[0]),
        json!({"schema":"rounds.migration-list/1","rows":[{"path":"/usr/local/bin/legacy","status":"open"}],"exit_code":0})
    );
    let mcp_text = replies[0]["result"]["content"][0]["text"].as_str().unwrap();
    assert!(mcp_text.ends_with("  \"exit_code\": 0\n}\n"));
    assert!(open.stdout.ends_with(b"  \"exit_code\": 0\n}\n"));
    assert_eq!(mcp_text.as_bytes(), open.stdout);
    let human = fixture
        .command(false)
        .args(["migration", "list", "--open"])
        .output()
        .unwrap();
    assert!(human.status.success(), "{human:?}");
    assert_eq!(human.stdout, b"open /usr/local/bin/legacy\n");
    let unknown = fixture.cli(&["migration", "list", "--tree", "missing"]);
    assert_eq!(unknown.status.code(), Some(2), "{unknown:?}");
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
fn mcp_and_cli_replay_worker_commands_with_identical_documents() {
    let fixture = Fixture::new("replay");
    let (_directory, address) = fixture.socket();
    let listener = UnixListener::bind(address).unwrap();
    listener.set_nonblocking(true).unwrap();

    let result = json!({"schema":"rounds.result/1", "job_id": JOB, "status":"fail", "exit_code":1});
    let pending =
        json!({"schema":"rounds.pending/1", "job_id":JOB, "state":"queued", "queue_position":1, "exit_code":7});
    let findings_path = fixture.0.join("findings.txt");
    let findings = "Fixture findings.\n";
    fs::write(&findings_path, findings).unwrap();
    let cases: [(&[&str], Value, u8); 8] = [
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
        (
            &[
                "review",
                "refs/queue/474/1",
                "--verdict",
                "accepted",
                "--findings",
                findings_path.to_str().unwrap(),
            ],
            json!({"schema":"rounds.review-ack/1","exit_code":0}),
            0,
        ),
    ];
    let calls = [
        call("work_start", json!({"card":474})),
        call("build", json!({"tree":"main","profile":"default"})),
        call("gate", json!({"tree":"main"})),
        call("submit", json!({"title":"fixture","path":"/fixture/work"})),
        call("run", json!({"tree":"main","tests":"fixture","no-wait":true})),
        call("run", json!({"tree":"main","tests":"fixture"})),
        call("result_show", json!({"job":JOB})),
        call(
            "review",
            json!({"ref":"refs/queue/474/1","verdict":"accepted","findings":findings}),
        ),
    ];
    std::thread::scope(|scope| {
        let daemon = scope.spawn(|| {
            for (index, (argv, document, exit_code)) in cases.iter().chain(&cases).enumerate() {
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
                let mut expected =
                    json!({"schema":"rounds.serve-request/1","token":TOKEN,"card":474,"argv":argv,"json":true});
                if argv[0] == "review" {
                    expected["findings"] = json!(findings);
                    if index >= cases.len() {
                        expected["argv"][5] = json!("<inline>");
                    }
                }
                // Only the CLI's foreground run asks for progress lines; MCP never does.
                let progress = index < cases.len() && argv[0] == "run" && !argv.contains(&"--no-wait");
                if progress {
                    expected["progress"] = json!(true);
                }
                assert_eq!(request, expected);
                if progress {
                    writeln!(
                        stream,
                        "{}",
                        json!({"schema":"rounds.serve-progress/1","stderr":format!("{ADMITTED}\n")})
                    )
                    .unwrap();
                }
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
            let foreground_run = argv[0] == "run" && !argv.contains(&"--no-wait");
            let stderr = if foreground_run {
                format!("{ADMITTED}\n")
            } else {
                String::new()
            };
            assert_eq!(String::from_utf8_lossy(&output.stderr), stderr, "{argv:?}");
        }
        fs::remove_file(&findings_path).unwrap();
        let replies = fixture.mcp(&calls, 0);
        assert_eq!(replies.len(), cases.len());
        for (reply, (_, expected, _)) in replies.iter().zip(&cases) {
            assert_eq!(reply["result"]["isError"], false);
            assert_eq!(&document(reply), expected);
        }
        daemon.join().unwrap();
    });
}

fn call(name: &str, arguments: Value) -> Value {
    json!({"jsonrpc":"2.0","id":9,"method":"tools/call","params":{"name":name,"arguments":arguments}})
}

fn document(reply: &Value) -> Value {
    serde_json::from_str(reply["result"]["content"][0]["text"].as_str().unwrap()).unwrap()
}

#[test]
fn mcp_discovers_typed_tools_and_refuses_without_scheduler() {
    let fixture = Fixture::new("mcp-discovery");
    let requests = [
        json!({"jsonrpc":"2.0","id":0,"method":"initialize","params":{"protocolVersion":"2025-06-18"}}),
        json!({"jsonrpc":"2.0","method":"notifications/initialized"}),
        json!({"jsonrpc":"2.0","id":1,"method":"tools/list"}),
        call("work_start", json!({"card":"474"})),
        call("build", json!({"tree":"--compare","profile":"default"})),
        call("host", json!({"command":"status"})),
        call("status", json!({})),
    ];
    let replies = fixture.mcp(&requests, 2);
    assert_eq!(replies.len(), 6);
    assert_eq!(replies[0]["result"]["capabilities"], json!({"tools":{}}));
    assert_eq!(replies[0]["result"]["protocolVersion"], "2025-06-18");
    let tools = replies[1]["result"]["tools"].as_array().unwrap();
    let names = tools
        .iter()
        .map(|tool| tool["name"].as_str().unwrap())
        .collect::<std::collections::BTreeSet<_>>();
    assert_eq!(names.len(), tools.len());
    for name in [
        "host",
        "host_status",
        "serve",
        "serve_stop",
        "mcp",
        "recover",
        "recover_retry",
    ] {
        assert!(!names.contains(name), "{name}");
    }
    let schema = |name| &tools.iter().find(|tool| tool["name"] == name).unwrap()["inputSchema"];
    assert_eq!(schema("work_start")["properties"]["card"]["type"], "integer");
    assert_eq!(schema("work_start")["required"], json!(["card"]));
    assert_eq!(schema("build")["anyOf"][1]["properties"]["profile"]["type"], "array");
    assert_eq!(schema("queue_priority")["properties"]["priority"]["maximum"], 9);
    assert_eq!(schema("child_stop")["properties"]["hard"]["type"], "boolean");
    for reply in &replies[2..5] {
        assert_eq!(reply["error"]["code"], -32602);
    }
    assert_eq!(replies[5]["result"]["isError"], true);
    let cli = fixture.cli(&["status"]);
    assert_eq!(cli.status.code(), Some(2));
    assert_eq!(document(&replies[5])["exit_code"], 2);
    assert_eq!(
        replies[5]["result"]["content"][0]["text"].as_str().unwrap().as_bytes(),
        cli.stdout
    );
    assert_eq!(fs::read_dir(fixture.0.join("tmp/state")).unwrap().count(), 0);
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
