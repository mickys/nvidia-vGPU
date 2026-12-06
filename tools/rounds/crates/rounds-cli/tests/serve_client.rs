#![cfg(target_os = "linux")]

use serde_json::{Value, json};
use std::fs;
use std::io::{BufRead, BufReader, Write};
use std::os::fd::AsRawFd;
use std::os::unix::net::UnixListener;
use std::path::{Path, PathBuf};
use std::process::{Command, Output};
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

    fn cli(&self, args: &[&str]) -> Output {
        Command::new(env!("CARGO_BIN_EXE_rounds"))
            .args(["--json", "--root"])
            .arg(&self.0)
            .args(args)
            .env("ROUNDS_TOKEN", TOKEN)
            .env("ROUNDS_ROLE", "owner")
            .env("ROUNDS_AGENT", "forged")
            .env("ROUNDS_CARD", "474")
            .output()
            .unwrap()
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
