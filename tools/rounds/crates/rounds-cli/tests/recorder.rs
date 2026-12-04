#![cfg(unix)]

use rounds_core::exchange::{Exchange, stdin_digest};
use std::io::Write;
use std::os::unix::fs::symlink;
use std::process::{Command, Stdio};
use std::{env, fs};

#[test]
fn recorder_forwards_input_output_and_exit() {
    let dir = env::temp_dir().join(format!("pt18-recorder-{}", std::process::id()));
    fs::create_dir(&dir).unwrap();
    let real = dir.join("real");
    fs::create_dir(&real).unwrap();
    symlink(env!("CARGO_BIN_EXE_rounds"), dir.join("virsh")).unwrap();
    symlink("/usr/bin/awk", real.join("virsh")).unwrap();
    let log = dir.join("fixture.jsonl");
    fs::write(
        &log,
        "{\"recorded_utc\":\"test\",\"recorder_tool_id\":\"test\",\"old_tool\":\"test\",\"command\":[]}\n",
    )
    .unwrap();
    let prog = r#"{ print "out:" $0; print "err:" $0 > "/dev/stderr"; exit 3 }"#;
    let mut child = Command::new(dir.join("virsh"))
        .arg(prog)
        .env("ROUNDS_RECORD_REAL_PATH", env::join_paths([&dir, &real]).unwrap())
        .env("ROUNDS_RECORD_LOG", &log)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .unwrap();
    child.stdin.take().unwrap().write_all(b"payload\n").unwrap();
    let output = child.wait_with_output().unwrap();
    let exchanges = fs::read_to_string(&log).unwrap();
    fs::remove_dir_all(dir).unwrap();
    assert_eq!(output.status.code(), Some(3), "{output:?}");
    assert_eq!(output.stdout, b"out:payload\n");
    assert_eq!(output.stderr, b"err:payload\n");
    let exchange: Exchange = serde_json::from_str(exchanges.lines().nth(1).unwrap()).unwrap();
    assert_eq!(exchange.argv, ["virsh", prog]);
    assert_eq!(exchange.stdin_sha256, Some(stdin_digest(b"payload\n")));
    assert_eq!(exchange.exit, Some(3));
    assert_eq!(exchange.stdout.as_deref(), Some("out:payload\n"));
    assert_eq!(exchange.stderr.as_deref(), Some("err:payload\n"));
}

#[test]
fn recorder_keeps_nested_concurrent_lines_and_replays_outer_argv() {
    use rounds_core::exchange::Replay;
    use std::io::Cursor;

    let dir = env::temp_dir().join(format!("pt18-nested-{}", std::process::id()));
    let wrappers = dir.join("wrappers");
    let real = dir.join("real");
    fs::create_dir_all(&wrappers).unwrap();
    fs::create_dir(&real).unwrap();
    for (name, executable) in [
        ("nice", "/usr/bin/env"),
        ("ionice", "/usr/bin/env"),
        ("qemu-img", "/usr/bin/printf"),
        ("systemd-run", "/usr/bin/true"),
        ("chown", "/usr/bin/true"),
        ("sha256sum", "/usr/bin/true"),
    ] {
        symlink(env!("CARGO_BIN_EXE_rounds"), wrappers.join(name)).unwrap();
        symlink(executable, real.join(name)).unwrap();
    }
    let log = dir.join("fixture.jsonl");
    fs::write(
        &log,
        "{\"recorded_utc\":\"test\",\"recorder_tool_id\":\"test\",\"old_tool\":\"test\",\"command\":[]}\n",
    )
    .unwrap();
    let command = |name| {
        let mut cmd = Command::new(wrappers.join(name));
        cmd.current_dir(&dir)
            .env("PATH", &wrappers)
            .env("ROUNDS_RECORD_REAL_PATH", env::join_paths(["missing", "real"]).unwrap())
            .env("ROUNDS_RECORD_LOG", &log)
            .env_remove("ROUNDS_RECORD_DEPTH")
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::piped());
        cmd
    };
    let children: Vec<_> = (0..12)
        .map(|index| {
            let payload = format!("{index}:{}", "x".repeat(8192));
            command("nice")
                .args(["ionice", "qemu-img", "%s", &payload])
                .spawn()
                .unwrap()
        })
        .collect();
    for child in children {
        let output = child.wait_with_output().unwrap();
        assert!(output.status.success(), "{output:?}");
    }
    let tpm = [
        "--unit=round-test",
        "/usr/bin/swtpm",
        "socket",
        "--tpm2",
        "--tpmstate",
        "dir=/test/state",
    ];
    for (name, args) in [("systemd-run", tpm.as_slice()), ("chown", &[]), ("sha256sum", &[])] {
        let output = command(name).args(args).output().unwrap();
        assert!(output.status.success(), "{output:?}");
    }
    let fixture = fs::read_to_string(&log).unwrap();
    fs::remove_dir_all(dir).unwrap();
    let mut replay = Replay::read(Cursor::new(&fixture)).unwrap();
    let lines: Vec<Exchange> = fixture
        .lines()
        .skip(1)
        .map(|line| serde_json::from_str(line).unwrap())
        .collect();
    assert_eq!(lines.len(), 39);
    assert_eq!(replay.nested().len(), 24);
    for outer in lines.iter().filter(|line| line.argv[0] == "nice") {
        let payload = &outer.argv[4];
        let chain: Vec<_> = lines.iter().filter(|line| line.argv.last() == Some(payload)).collect();
        assert_eq!(
            chain
                .iter()
                .map(|line| (line.argv[0].as_str(), line.depth))
                .collect::<Vec<_>>(),
            [("qemu-img", 2), ("ionice", 1), ("nice", 0)]
        );
        assert!(chain.iter().all(|line| line.stdout.as_ref() == Some(payload)));
        replay.run(&outer.argv, b"").unwrap();
    }
    let argv = std::iter::once("systemd-run")
        .chain(tpm)
        .map(str::to_owned)
        .collect::<Vec<_>>();
    let reply = replay.run(&argv, b"").unwrap();
    assert_eq!(
        &reply.argv[2..],
        ["/usr/bin/swtpm", "socket", "--tpm2", "--tpmstate", "dir=/test/state"]
    );
    for name in ["chown", "sha256sum"] {
        replay.run(&[name.into()], b"").unwrap();
    }
    replay.finish().unwrap();
}

#[test]
fn host_cli_rejects_an_invalid_status_slot_in_json_mode() {
    for argv in [
        ["host", "child", "status", "c99", "--json"],
        ["--json", "host", "child", "status", "c99"],
    ] {
        let reply = Command::new(env!("CARGO_BIN_EXE_rounds")).args(argv).output().unwrap();
        assert_eq!(reply.status.code(), Some(1));
        assert!(reply.stderr.is_empty());
        let json: serde_json::Value = serde_json::from_slice(&reply.stdout).unwrap();
        assert_eq!(json["schema"], "rounds.host/1");
        assert_eq!(json["ok"], false);
        assert_eq!(json["exit"], 1);
        assert_eq!(json["error"], "unsupported host command");
    }
}

mod cancellation {
    use super::*;
    use rounds_core::exchange::{Replay, ReplayEnd};
    use std::collections::BTreeSet;
    use std::io::Cursor;
    use std::os::unix::process::{CommandExt, ExitStatusExt};
    use std::path::{Path, PathBuf};
    use std::process::Child;
    use std::sync::atomic::{AtomicUsize, Ordering};
    use std::thread;
    use std::time::{Duration, Instant};

    const HEADER: &str =
        "{\"recorded_utc\":\"test\",\"recorder_tool_id\":\"test\",\"old_tool\":\"test\",\"command\":[]}\n";

    struct Fixture {
        root: PathBuf,
        log: PathBuf,
    }

    impl Fixture {
        fn new() -> Self {
            static NEXT: AtomicUsize = AtomicUsize::new(0);
            let root = env::temp_dir().join(format!(
                "pt18-record-{}-{}",
                std::process::id(),
                NEXT.fetch_add(1, Ordering::Relaxed)
            ));
            let wrappers = root.join("wrap");
            let real = root.join("real");
            fs::create_dir_all(&wrappers).unwrap();
            fs::create_dir(&real).unwrap();
            for (name, executable) in [
                ("nice", "/usr/bin/env"),
                ("ionice", "/usr/bin/env"),
                ("qemu-img", "/bin/sh"),
                ("virsh", "/bin/sh"),
                ("systemd-run", "/bin/sh"),
            ] {
                symlink(env!("CARGO_BIN_EXE_rounds"), wrappers.join(name)).unwrap();
                symlink(executable, real.join(name)).unwrap();
            }
            let log = root.join("fixture.jsonl");
            fs::write(&log, HEADER).unwrap();
            Self { root, log }
        }

        fn configure(&self, command: &mut Command) {
            command
                .env("PATH", self.root.join("wrap"))
                .env("ROUNDS_RECORD_REAL_PATH", self.root.join("real"))
                .env("ROUNDS_RECORD_LOG", &self.log)
                .env_remove("ROUNDS_RECORD_TOKEN")
                .env_remove("ROUNDS_RECORD_DEPTH")
                .stdin(Stdio::null())
                .process_group(0);
        }

        fn wrapper(&self, name: &str) -> Command {
            let mut cmd = Command::new(self.root.join("wrap").join(name));
            self.configure(&mut cmd);
            cmd
        }

        fn lines(&self) -> Vec<Exchange> {
            fs::read_to_string(&self.log)
                .unwrap()
                .lines()
                .skip(1)
                .filter_map(|line| serde_json::from_str(line).ok())
                .collect()
        }

        fn reaper(&self, token: &str) -> Child {
            let mut cmd = Command::new(env!("CARGO_BIN_EXE_rounds"));
            self.configure(&mut cmd);
            cmd.args(["record-reaper", "--token", token, "--log"])
                .arg(&self.log)
                .args(["--depth", "0", "--", "systemd-run", "-u", "fixture.service"])
                .stdin(Stdio::piped())
                .spawn()
                .unwrap()
        }
    }

    impl Drop for Fixture {
        fn drop(&mut self) {
            fs::remove_dir_all(&self.root).unwrap();
        }
    }

    fn await_value<T>(seconds: u64, mut get: impl FnMut() -> Option<T>) -> T {
        let start = Instant::now();
        loop {
            if let Some(value) = get() {
                return value;
            }
            assert!(
                start.elapsed() < Duration::from_secs(seconds),
                "recorder checkpoint timed out"
            );
            thread::sleep(Duration::from_millis(20));
        }
    }

    fn read_tokens(pid: &str) -> Option<String> {
        let env = fs::read(format!("/proc/{pid}/environ")).ok()?;
        env.split(|byte| *byte == 0).find_map(|value| {
            let value = value.strip_prefix(b"ROUNDS_RECORD_TOKEN=")?;
            String::from_utf8(value.to_vec()).ok()
        })
    }

    fn token_present(token: &str) -> bool {
        fs::read_dir("/proc").unwrap().filter_map(Result::ok).any(|entry| {
            read_tokens(&entry.file_name().to_string_lossy())
                .is_some_and(|tokens| tokens.split(':').any(|component| component == token))
        })
    }

    fn term(target: &str) {
        assert!(
            Command::new("/bin/kill")
                .args(["-TERM", "--", target])
                .status()
                .unwrap()
                .success()
        );
    }

    fn read_ready_pid(path: &Path) -> Option<String> {
        let pid = fs::read_to_string(path).ok()?;
        pid.parse::<u32>().ok()?;
        Some(pid)
    }

    fn cancel_nested(mode: &str) {
        let fixture = Fixture::new();
        let marker = fixture.root.join("ready");
        let args = [
            "ionice",
            "qemu-img",
            "-c",
            "printf %s \"$$\" > \"$1\"; exec /bin/sleep 15",
            "test",
        ];
        let mut cmd = if mode == "timeout" {
            let mut cmd = Command::new("/usr/bin/timeout");
            fixture.configure(&mut cmd);
            cmd.args(["1"]).arg(fixture.root.join("wrap/nice"));
            cmd
        } else {
            fixture.wrapper("nice")
        };
        let mut wrapper = cmd.args(args).arg(&marker).spawn().unwrap();
        let tokens = await_value(3, || {
            let pid = read_ready_pid(&marker)?;
            read_tokens(&pid).filter(|tokens| tokens.split(':').count() == 3)
        });
        match mode {
            "kill" => wrapper.kill().unwrap(),
            "group-term" => term(&format!("-{}", wrapper.id())),
            "term" => term(&wrapper.id().to_string()),
            "timeout" => (),
            _ => unreachable!(),
        }
        let status = wrapper.wait().unwrap();
        match mode {
            "timeout" => assert_eq!(status.code(), Some(124)),
            "kill" => assert_eq!(status.signal(), Some(9)),
            _ => assert_eq!(status.signal(), Some(15)),
        }
        let lines = await_value(23, || {
            let lines = fixture.lines();
            (lines.len() >= 3).then_some(lines)
        });
        assert_eq!(lines.len(), 3);
        let token_set = tokens.split(':').collect::<BTreeSet<_>>();
        let mut depths = BTreeSet::new();
        for line in &lines {
            let call = line.call.as_deref().unwrap();
            assert!(token_set.contains(call));
            assert!(!token_present(call), "process retained token {call}");
            assert!(depths.insert(line.depth));
            assert!(line.stdin_sha256.is_none() && line.stdout.is_none() && line.stderr.is_none());
            let ReplayEnd::Cancelled(cancelled) = line.end().unwrap() else {
                panic!("expected cancellation: {line:?}");
            };
            assert!(cancelled.survivors.is_empty());
        }
        let fixture_text = fs::read_to_string(fixture.log.as_path()).unwrap();
        let mut replay = Replay::read(Cursor::new(fixture_text)).unwrap();
        let outer = lines.iter().find(|line| line.depth == 0).unwrap();
        assert!(matches!(
            replay.run(&outer.argv, b"").unwrap().end().unwrap(),
            ReplayEnd::Cancelled(_)
        ));
        assert_eq!(replay.nested().len(), 2);
        replay.finish().unwrap();
    }

    #[test]
    fn outer_wrapper_sigkill_reaps_three_levels() {
        cancel_nested("kill");
    }

    #[test]
    fn caller_group_sigterm_spares_reapers() {
        cancel_nested("group-term");
    }

    #[test]
    fn outer_wrapper_sigterm_reaps_three_levels() {
        cancel_nested("term");
    }

    #[test]
    fn timeout_reaps_three_levels() {
        cancel_nested("timeout");
    }

    #[test]
    fn real_signal_is_distinct_from_numeric_exit() {
        let fixture = Fixture::new();
        for (program, code, signal) in [
            ("kill -TERM $$", None, Some(15)),
            ("exit 143", Some(143), None),
            ("kill -PIPE $$", Some(141), None),
        ] {
            let status = fixture.wrapper("qemu-img").args(["-c", program]).status().unwrap();
            assert_eq!(status.code(), code);
            assert_eq!(status.signal(), signal);
        }
        let lines = fixture.lines();
        assert_eq!(lines.len(), 3);
        assert!(matches!(lines[0].end().unwrap(), ReplayEnd::Signal(15)));
        assert!(matches!(lines[1].end().unwrap(), ReplayEnd::Exit(143)));
        assert!(matches!(lines[2].end().unwrap(), ReplayEnd::Signal(13)));
        assert!(
            lines
                .iter()
                .all(|line| line.call.as_ref().is_some_and(|token| token.len() == 16))
        );
    }

    #[test]
    fn kill_escalation_requires_token_even_for_p_group() {
        let fixture = Fixture::new();
        // A per-run token: concurrent invocations of this test must not reap each other.
        let nanos = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .subsec_nanos();
        let token = format!("{:08x}{nanos:08x}", std::process::id());
        let token = token.as_str();
        let mut reaper = fixture.reaper(token);
        let mut foreign = Command::new("/bin/sleep").arg("20").process_group(0).spawn().unwrap();
        let marker = fixture.root.join("ready");
        let mut marked = Command::new("/bin/sh")
            .args([
                "-c",
                "trap '' TERM; printf %s \"$$\" > \"$1\"; exec /bin/sleep 20",
                "test",
            ])
            .arg(&marker)
            // Token as a middle component: R must match any component, not just the last.
            .env(
                "ROUNDS_RECORD_TOKEN",
                format!("ffffffffffffffff:{token}:0000000000000000"),
            )
            .process_group(0)
            .spawn()
            .unwrap();
        await_value(3, || read_ready_pid(&marker));
        writeln!(reaper.stdin.take().unwrap(), "P {}", foreign.id()).unwrap();
        let status = reaper.wait().unwrap();
        let marked_status = marked.try_wait().unwrap();
        if marked_status.is_none() {
            marked.kill().unwrap();
            marked.wait().unwrap();
        }
        let foreign_status = foreign.try_wait().unwrap();
        if foreign_status.is_none() {
            foreign.kill().unwrap();
            foreign.wait().unwrap();
        }
        assert!(status.success());
        assert!(foreign_status.is_none(), "foreign P group was signalled");
        assert_eq!(marked_status.unwrap().signal(), Some(9));
        let lines = fixture.lines();
        let cancelled = lines[0].cancelled.as_ref().unwrap();
        assert!(cancelled.term_sent && cancelled.kill_sent && cancelled.survivors.is_empty());
        assert_eq!(cancelled.units, ["fixture.service"]);
        assert!(!token_present(token));
    }

    #[test]
    fn caller_epipe_closes_real_command_output() {
        let fixture = Fixture::new();
        let mut wrapper = fixture
            .wrapper("qemu-img")
            .args(["-c", "exec /usr/bin/yes"])
            .stdout(Stdio::piped())
            .spawn()
            .unwrap();
        drop(wrapper.stdout.take());
        let status = await_value(3, || wrapper.try_wait().unwrap());
        assert_eq!(status.code(), Some(141));
        let lines = fixture.lines();
        assert_eq!(lines.len(), 1);
        assert!(matches!(lines[0].end().unwrap(), ReplayEnd::Signal(13)));
        assert!(!lines[0].stdout.as_deref().unwrap().is_empty());
    }

    #[test]
    fn payloads_are_rewritten_before_append_and_replay_requires_matching_bytes() {
        let fixture = Fixture::new();
        let data = b"\xff\x00recording";
        let digest = stdin_digest(data);
        let reference = format!("@payload:{digest}:{}", data.len());
        let reply = fixture.root.join("reply");
        let raw_reply =
            "{ \"return\": { \"buf-b64\": \"/wByZWNvcmRpbmc=\", \"count\": 11 }, \"note\": \"a \\\"quote\\\"\" }\n";
        fs::write(&reply, raw_reply).unwrap();
        let write = [
            "-c",
            "exit 0",
            "test",
            "qemu-agent-command",
            "guest",
            r#"{ "execute": "guest-file-write", "arguments": {"handle": 1, "buf-b64": "/wByZWNvcmRpbmc="} }"#,
        ];
        let read = [
            "-c",
            "exec /bin/cat \"$1\"",
            "test",
            reply.to_str().unwrap(),
            "qemu-agent-command",
            "guest",
            r#"{"execute":"guest-file-read","arguments":{"handle":1}}"#,
        ];
        let output = fixture.wrapper("virsh").args(write).output().unwrap();
        assert!(output.status.success(), "{output:?}");
        let payload = fixture.root.join("payloads").join(&digest);
        let first = fs::metadata(&payload).unwrap();
        let output = fixture.wrapper("virsh").args(read).output().unwrap();
        assert!(output.status.success(), "{output:?}");
        assert_eq!(output.stdout, raw_reply.as_bytes());
        assert_eq!(fs::read(&payload).unwrap(), data);
        use std::os::unix::fs::MetadataExt;
        assert_eq!(fs::metadata(payload).unwrap().ino(), first.ino());
        let fixture_text = fs::read_to_string(&fixture.log).unwrap();
        assert!(!fixture_text.contains("/wByZWNvcmRpbmc="));
        let lines = fixture.lines();
        assert_eq!(
            lines[0].argv.last().unwrap(),
            &write[5].replace("/wByZWNvcmRpbmc=", &reference)
        );
        assert_eq!(
            lines[1].stdout.as_deref().unwrap(),
            raw_reply.replace("/wByZWNvcmRpbmc=", &reference)
        );
        assert_eq!(lines[0].payloads[0].field, "arguments.buf-b64");
        assert_eq!(lines[1].payloads[0].field, "return.buf-b64");
        let mut replay = Replay::read(Cursor::new(fixture_text)).unwrap();
        let argv = |args: &[&str]| {
            std::iter::once("virsh")
                .chain(args.iter().copied())
                .map(str::to_owned)
                .collect::<Vec<_>>()
        };
        let mut wrong = argv(&write);
        let last = wrong.last_mut().unwrap();
        *last = last.replace("/wByZWNvcmRpbmc=", "AAAA");
        assert!(replay.run(&wrong, b"").is_err());
        // Same size, different bytes: only the digest can tell them apart.
        let mut same_size = argv(&write);
        let last = same_size.last_mut().unwrap();
        *last = last.replace("/wByZWNvcmRpbmc=", "/wByZWNvcmRpbkc=");
        assert!(replay.run(&same_size, b"").is_err());
        assert!(replay.run(&argv(&write), b"").is_ok());
        let read = argv(&read);
        assert_eq!(
            replay.run(&read, b"").unwrap_err().to_string(),
            format!("payload not supplied: {digest}")
        );
        replay.supply_payload(b"\xff\x00recordinG".to_vec());
        assert_eq!(
            replay.run(&read, b"").unwrap_err().to_string(),
            format!("payload not supplied: {digest}")
        );
        replay.supply_payload(data.to_vec());
        assert_eq!(replay.run(&read, b"").unwrap().stdout.as_deref(), Some(raw_reply));
        replay.finish().unwrap();
    }

    #[test]
    fn invalid_push_payload_is_refused_before_running_virsh() {
        assert_push_refused("!bad", None, "invalid QGA base64 payload");
    }

    #[test]
    fn existing_push_payload_must_match_its_digest() {
        assert_push_refused("AQID", Some(&[1, 2, 4]), "existing payload digest mismatch");
    }

    fn assert_push_refused(encoded: &str, existing: Option<&[u8]>, error: &str) {
        let fixture = Fixture::new();
        let marker = fixture.root.join("side-effect");
        if let Some(bytes) = existing {
            let payloads = fixture.root.join("payloads");
            fs::create_dir(&payloads).unwrap();
            fs::write(payloads.join(stdin_digest(&[1, 2, 3])), bytes).unwrap();
        }
        let request = format!(r#"{{"execute":"guest-file-write","arguments":{{"handle":1,"buf-b64":"{encoded}"}}}}"#);
        let output = fixture
            .wrapper("virsh")
            .args(["-c", "echo ran > \"$1\"", "test"])
            .arg(&marker)
            .args(["qemu-agent-command", "guest", &request])
            .output()
            .unwrap();
        assert_eq!(output.status.code(), Some(1), "{output:?}");
        assert!(String::from_utf8_lossy(&output.stderr).contains(error), "{output:?}");
        assert!(!marker.exists(), "virsh ran despite invalid push payload");
        // A refused push starts no reaper either: no `record-reaper` names this fixture's log.
        let log = fixture.log.to_str().unwrap().as_bytes().to_vec();
        let reapers = fs::read_dir("/proc")
            .unwrap()
            .filter_map(Result::ok)
            .filter_map(|entry| fs::read(entry.path().join("cmdline")).ok())
            .filter(|cmdline| {
                let args = cmdline.split(|byte| *byte == 0).collect::<Vec<_>>();
                args.contains(&&b"record-reaper"[..]) && args.contains(&log.as_slice())
            })
            .count();
        assert_eq!(reapers, 0, "reaper started for a refused push");
        assert_eq!(fs::read_to_string(&fixture.log).unwrap(), HEADER);
    }

    #[test]
    fn reaper_requires_recorder_environment() {
        let status = Command::new(env!("CARGO_BIN_EXE_rounds"))
            .arg("record-reaper")
            .env_remove("ROUNDS_RECORD_LOG")
            .env_remove("ROUNDS_RECORD_REAL_PATH")
            .status()
            .unwrap();
        assert_eq!(status.code(), Some(64));
    }
}
