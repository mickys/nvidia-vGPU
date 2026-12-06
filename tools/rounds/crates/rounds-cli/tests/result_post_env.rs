#[cfg(unix)]
mod serve_fixture;
#[cfg(unix)]
use serve_fixture::ServeFixture as _;

#[cfg(unix)]
fn main() {
    use serde_json::json;
    use std::{env, fs, io::Write as _, path::PathBuf, process::Command};
    #[cfg(target_os = "linux")]
    if env::args().nth(1).as_deref() == Some("publish-run") {
        use rounds_core::{
            result::{Document, Status},
            state::State,
        };
        let root = PathBuf::from(env::args_os().nth(2).unwrap());
        let mut doc = Document::decode(include_bytes!("../../../tests/fixtures/results/run.json")).unwrap();
        doc.job_id = env::args().nth(3).unwrap();
        doc.evidence.clear();
        let state = State::open(&root).unwrap();
        let job = state.scheduler().unwrap().create_admitted(doc).unwrap();
        job.finish(Status::Infra, "Fake run completed").unwrap();
        if env::args().nth(4).as_deref() == Some("park") {
            fs::write(root.join("published"), []).unwrap();
            loop {
                std::thread::park();
            }
        }
        return;
    }
    const BOARD_ID: &str = "2be1385d-e88c-4b31-a894-b20561201f3b";

    // The installed CLI invokes this same executable as its fake board client.
    let mut argv = env::args().skip(1);
    if let Some(tool) = argv.next().filter(|tool| tool.starts_with("kb_")) {
        assert_eq!(env::var("T3_KB_THREAD").as_deref(), Ok("fake-thread"));
        let args: Vec<_> = argv.collect();
        assert_eq!(&args[..3], ["card=476", "thread_id=fake-thread", "cwd=/"]);
        let home = PathBuf::from(env::var_os("HOME").unwrap());
        match tool.as_str() {
            "kb_get_card" => assert_eq!(args.len(), 3),
            "kb_comment" | "kb_attach" => {
                assert_eq!(args[3], "agent=fake");
                let (name, payload) = if tool == "kb_comment" {
                    assert_eq!(args.len(), 5);
                    ("comment", args[4].strip_prefix("body=@").unwrap())
                } else {
                    assert_eq!(args.len(), 7);
                    assert_eq!(args[4], "kind=text");
                    assert!(args[5].starts_with("name=result-run-") && args[5].ends_with(".json"));
                    ("attachment", args[6].strip_prefix("content=@").unwrap())
                };
                assert!(PathBuf::from(payload).is_absolute());
                fs::write(home.join(name), fs::read(payload).unwrap()).unwrap();
            }
            _ => panic!("unknown fake board tool: {tool}"),
        }
        let vars = env::vars().collect::<std::collections::BTreeMap<_, _>>();
        fs::write(home.join("env.json"), serde_json::to_vec(&vars).unwrap()).unwrap();
        writeln!(
            fs::OpenOptions::new()
                .append(true)
                .create(true)
                .open(home.join("calls"))
                .unwrap(),
            "{tool}"
        )
        .unwrap();
        let reply = if tool == "kb_get_card" {
            let (kind, id) = if home.join("wrong-board").exists() {
                ("thread", "00000000-0000-0000-0000-000000000000")
            } else {
                ("thread", BOARD_ID)
            };
            json!({"board":{"kind":kind,"id":id},"comments":[],"assets":[]})
        } else {
            json!({})
        };
        println!("{reply}");
        return;
    }
    let unknown = Command::new(env::current_exe().unwrap())
        .env("T3_KB_THREAD", "fake-thread")
        .args(["kb_unknown", "card=476", "thread_id=fake-thread", "cwd=/"])
        .output()
        .unwrap();
    assert!(!unknown.status.success());
    assert!(String::from_utf8_lossy(&unknown.stderr).contains("unknown fake board tool: kb_unknown"));

    struct Scratch(PathBuf);
    impl Drop for Scratch {
        fn drop(&mut self) {
            fs::remove_dir_all(&self.0).unwrap();
        }
    }

    let root = env::temp_dir().join(format!("rounds-result-post-env-{}", std::process::id()));
    fs::create_dir(&root).unwrap();
    let scratch = Scratch(root);
    let root = &scratch.0;
    let home = root.join("home");
    fs::create_dir(&home).unwrap();
    fs::create_dir_all(root.join("src/.git")).unwrap();
    let id = "run-20261203T233000Z-00000001";
    let run = root.join("tmp/runs").join(id);
    fs::create_dir_all(&run).unwrap();
    let mut doc: serde_json::Value =
        serde_json::from_slice(include_bytes!("../../../tests/fixtures/results/run.json")).unwrap();
    doc["status"] = json!("infra");
    doc["exit_code"] = json!(4);
    doc["binding"] = serde_json::Value::Null;
    doc["infra_events"][0]["kind"] = json!("tool-recovered");
    doc["run"]["tests"][0]["status"] = json!("not-run");
    doc["run"]["tests"][0]["exit_code"] = serde_json::Value::Null;
    let bytes = serde_json::to_vec(&doc).unwrap();
    fs::write(run.join("result.json"), &bytes).unwrap();

    let tool = root.join("tmp/tool/fixture");
    fs::create_dir_all(tool.join("config")).unwrap();
    let binary = tool.join("rounds");
    fs::hard_link(env!("CARGO_BIN_EXE_rounds"), &binary).unwrap();
    fs::write(
        tool.join("config/rounds.toml"),
        format!(
            "[board]\nt3kb = {:?}\nboard = 'thread'\nboard_id = '{BOARD_ID}'\nthread_id = 'fake-thread'\ncwd = '/'\nagent = 'fake'\n",
            env::current_exe().unwrap().to_str().unwrap()
        ),
    )
    .unwrap();

    let mut command = Command::new(&binary);
    command
        .env_clear()
        .arg("--root")
        .arg(root)
        .args(["--json", "result", "post", id])
        .env("HOME", &home)
        .env("ROUNDS_ROLE", "coordinator")
        .env("ROUNDS_AGENT", "PT-34 test")
        .env("T3_KB_URL", "unused-test-sentinel")
        .env("CLAUDE_CODE_SESSION_ID", "fake-session")
        .env("CODEX_THREAD_ID", "fake-codex-thread");
    fs::write(home.join("wrong-board"), []).unwrap();
    let daemon = command.serve_session().unwrap();
    let output = command.output().unwrap();
    assert_eq!(output.status.code(), Some(4), "{output:?}");
    let error: serde_json::Value = serde_json::from_slice(&output.stdout).unwrap();
    assert_eq!(
        error["reason"],
        "wrong board thread 00000000-0000-0000-0000-000000000000"
    );
    assert_eq!(fs::read_to_string(home.join("calls")).unwrap(), "kb_get_card\n");
    fs::remove_file(home.join("wrong-board")).unwrap();
    let output = command.output().unwrap();
    assert!(output.status.success(), "{output:?}");
    assert_eq!(
        fs::read_to_string(home.join("calls")).unwrap(),
        "kb_get_card\nkb_get_card\nkb_comment\nkb_attach\n"
    );
    assert_eq!(fs::read(home.join("attachment")).unwrap(), bytes);
    let comment = fs::read_to_string(home.join("comment")).unwrap();
    assert!(comment.starts_with(&format!("rounds run {id}: INFRA\n")));
    assert!(comment.contains("infra: 1 events (tool-recovered)"));
    assert!(!comment.lines().any(|line| line.starts_with("tree ")), "{comment}");
    for test in doc["run"]["tests"].as_array().unwrap() {
        let prefix = format!(
            "  {}: not-run (exit null, expected {})",
            test["name"].as_str().unwrap(),
            test["expected_exit"]
        );
        assert!(comment.lines().any(|line| line.starts_with(&prefix)), "{comment}");
    }
    let vars: serde_json::Value = serde_json::from_slice(&fs::read(home.join("env.json")).unwrap()).unwrap();
    assert_eq!(
        vars,
        json!({"HOME": home, "PATH": "/usr/local/bin:/usr/bin:/bin", "T3_KB_THREAD": "fake-thread"})
    );
    drop(daemon);
    #[cfg(target_os = "linux")]
    for (suffix, crash, hours) in [("00000002", true, 0), ("00000003", true, 25), ("00000004", false, 25)] {
        use std::time::{Duration, Instant, SystemTime};
        let id = format!("run-20261203T233000Z-{suffix}");
        let mut publisher = Command::new(env::current_exe().unwrap());
        publisher.arg("publish-run").arg(root).arg(&id);
        if crash {
            let mut child = publisher.arg("park").spawn().unwrap();
            let start = Instant::now();
            let marker = root.join("published");
            while !marker.exists() && start.elapsed() < Duration::from_secs(5) {
                if child.try_wait().unwrap().is_some() {
                    break;
                }
                std::thread::sleep(Duration::from_millis(10));
            }
            let killed = child.kill();
            let status = child.wait().unwrap();
            assert!(marker.exists(), "publication child: {status}");
            killed.unwrap();
            fs::remove_file(marker).unwrap();
        } else {
            assert!(publisher.status().unwrap().success());
        }

        let saved = fs::read(root.join(format!("tmp/runs/{id}/result.json"))).unwrap();
        let intent = root.join(format!("tmp/state/posts/{id}.json"));
        let initial = fs::read(&intent).expect("publication persisted the post intent");
        let record: serde_json::Value = serde_json::from_slice(&initial).unwrap();
        assert_eq!(record["attempts"], 0, "{id}: {record}");
        fs::remove_file(home.join("calls")).unwrap();
        let cli = || {
            let mut command = Command::new(&binary);
            command
                .env_clear()
                .arg("--root")
                .arg(root)
                .env("HOME", &home)
                .env("ROUNDS_ROLE", "coordinator")
                .env("ROUNDS_AGENT", "PT-34 test");
            command
        };
        if !crash {
            let config = tool.join("config/rounds.toml");
            let backup = tool.join("config/rounds.saved");
            fs::rename(&config, &backup).unwrap();
            let failed = cli().args(["result", "post", &id]).serve_output().unwrap();
            fs::rename(&backup, &config).unwrap();
            assert_eq!(failed.status.code(), Some(2), "{failed:?}");
            assert_eq!(fs::read(&intent).unwrap(), initial);
            assert!(!home.join("calls").exists());
        }

        fs::File::open(&intent)
            .unwrap()
            .set_modified(SystemTime::now() - Duration::from_secs(hours * 60 * 60))
            .unwrap();
        let mut daemon = cli().arg("serve").spawn().unwrap();
        let start = Instant::now();
        let done = loop {
            let record: serde_json::Value = serde_json::from_slice(&fs::read(&intent).unwrap()).unwrap();
            if record["attachment"] == "done"
                || start.elapsed() >= Duration::from_secs(5)
                || daemon.try_wait().unwrap().is_some()
            {
                break record;
            }
            std::thread::sleep(Duration::from_millis(10));
        };
        let _ = daemon.kill();
        daemon.wait().unwrap();
        assert_eq!(done["comment"], "done", "{id}: {done}");
        assert_eq!(done["attachment"], "done", "{done}");
        assert_eq!(done["attempts"], 1, "{done}");
        assert_eq!(
            fs::read_to_string(home.join("calls")).unwrap(),
            "kb_get_card\nkb_comment\nkb_attach\n"
        );
        assert_eq!(fs::read(home.join("attachment")).unwrap(), saved);
        assert!(
            fs::read_to_string(home.join("comment"))
                .unwrap()
                .starts_with(&format!("rounds run {id}:"))
        );
    }
}

#[cfg(not(unix))]
fn main() {}
