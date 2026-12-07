use super::*;
use crate::paint::{Attempt, Custody, FileReceipt, Inventory, Receipt, Runner};
use serde_json::{Value, json};
use std::sync::{Arc, Mutex};

const RECEIPTS: &str =
    include_str!("../../../../../tests/fixtures/collectors/desktop_paint_recovery/probe_receipts.jsonl");

#[derive(Debug, Deserialize)]
struct Recording {
    task_result: i64,
    probe_pid: Option<u64>,
    process_status: Option<i64>,
    watchdog_expired: bool,
    probe_error: Option<String>,
    identity_matches: bool,
    inventory: Vec<String>,
    input: Option<String>,
    expected: Value,
}

fn recordings() -> impl Iterator<Item = Recording> {
    RECEIPTS.lines().map(|line| serde_json::from_str(line).unwrap())
}

fn success() -> Recording {
    recordings()
        .find(|row| row.expected["qualification_exit_code"] == 0)
        .unwrap()
}

fn file(bytes: &[u8]) -> FileReceipt {
    FileReceipt {
        bytes: bytes.len() as u64,
        sha256: crate::sha256(bytes).unwrap(),
    }
}

#[derive(Clone, Copy, PartialEq)]
enum Removal {
    Normal,
    LostAck,
    Partial,
    Untouched,
}

struct Guest {
    launches: usize,
    pulls: usize,
    removals: usize,
    inventory: Inventory,
    change: Removal,
    fail_inventory: bool,
    interrupt_pull: bool,
    substitute: bool,
    wrong_custody: bool,
    lose_custody_on_pull: bool,
    now_ms: u64,
}

impl Default for Guest {
    fn default() -> Self {
        Self {
            launches: 0,
            pulls: 0,
            removals: 0,
            inventory: Inventory::Absent,
            change: Removal::Normal,
            fail_inventory: false,
            interrupt_pull: false,
            substitute: false,
            wrong_custody: false,
            lose_custody_on_pull: false,
            now_ms: 10,
        }
    }
}

struct Fake {
    guest: Arc<Mutex<Guest>>,
    row: Recording,
    journal: PathBuf,
}

impl Runner for Fake {
    fn now_ms(&self) -> u64 {
        self.guest.lock().unwrap().now_ms
    }
    fn custody(&mut self, attempt: &Attempt) -> io::Result<Custody> {
        let mut custody = attempt.custody.clone();
        if self.guest.lock().unwrap().wrong_custody {
            custody.child.push_str("-different");
        }
        Ok(custody)
    }
    fn validate(&mut self, attempt: &mut Attempt) -> io::Result<()> {
        assert_eq!(attempt.argv(), ["display-1", "25", "expected-out\\result.frames"]);
        Ok(())
    }
    fn exec(
        &mut self,
        attempt: &Attempt,
        streams: &mut dyn FnMut(usize, &[u8]) -> io::Result<()>,
    ) -> io::Result<Receipt> {
        let entries = read_lines::<Value>(&self.journal)?;
        assert_eq!(entries.last().unwrap()["op"], "start");
        assert_eq!(entries.last().unwrap()["paint"]["pull_retries"], 0);
        let mut guest = self.guest.lock().unwrap();
        guest.launches += 1;
        guest.inventory = self.row.input.as_ref().map_or(Inventory::Absent, |frames| {
            Inventory::Present(Some(file(frames.as_bytes())))
        });
        let mut stream = |n, name| {
            if self.row.inventory.iter().any(|entry| entry == name) {
                streams(n, b"")?;
                return Ok::<_, io::Error>(Some(file(b"")));
            }
            Ok(None)
        };
        Ok(Receipt {
            task_result: self.row.task_result,
            launched: self.row.probe_pid.is_some(),
            exit_code: self.row.process_status,
            watchdog_expired: self.row.watchdog_expired,
            worker_error: self.row.probe_error.is_some(),
            image_sha256: self.row.identity_matches.then(|| attempt.image_sha256.clone()),
            stdout: stream(1, "stdout.log")?,
            stderr: stream(2, "stderr.log")?,
        })
    }
    fn inventory(&mut self, _: &Attempt) -> io::Result<Inventory> {
        let guest = self.guest.lock().unwrap();
        if guest.fail_inventory && guest.launches != 0 {
            return Err(invalid("inventory unavailable"));
        }
        Ok(guest.inventory.clone())
    }
    fn pull_frames(&mut self, _: &Attempt, _: &FileReceipt) -> io::Result<Vec<u8>> {
        let mut guest = self.guest.lock().unwrap();
        guest.pulls += 1;
        if guest.interrupt_pull && guest.pulls == 1 {
            return Err(io::Error::from(io::ErrorKind::UnexpectedEof));
        }
        if guest.interrupt_pull {
            let entries = read_lines::<Value>(&self.journal)?;
            assert_eq!(entries.last().unwrap()["paint"]["pull_retries"], 1);
        }
        let mut data = self.row.input.as_ref().unwrap().as_bytes().to_vec();
        if guest.substitute {
            data[0] ^= 1;
        }
        if guest.lose_custody_on_pull {
            guest.wrong_custody = true;
        }
        Ok(data)
    }
    fn remove(&mut self, attempt: &Attempt) -> io::Result<()> {
        let path = crate::paint::evidence_path(&self.journal, &attempt.test, "judgment.json");
        assert!(path.exists());
        let mut guest = self.guest.lock().unwrap();
        let entries = read_lines::<Value>(&self.journal)?;
        let intent = &entries.last().unwrap()["paint"];
        assert_eq!(intent["judgment_sha256"], crate::sha256_file(path)?);
        assert_eq!(intent["remove_retries"], guest.removals);
        guest.removals += 1;
        match guest.change {
            Removal::Normal | Removal::LostAck => guest.inventory = Inventory::Absent,
            Removal::Partial => guest.inventory = Inventory::Present(None),
            Removal::Untouched => {}
        }
        if guest.change == Removal::Normal {
            Ok(())
        } else {
            Err(io::Error::from(io::ErrorKind::BrokenPipe))
        }
    }
}

fn attempt() -> Attempt {
    Attempt {
        test: "desktop-paint".into(),
        custody: Custody {
            lease: "lease-1".into(),
            child: "child-1".into(),
            slot: "c01".into(),
        },
        image: "approved.exe".into(),
        image_sha256: "a".repeat(64),
        display: "display-1".into(),
        output: "expected-out".into(),
        budget_ms: 25,
        watchdog_ms: 100,
        deadline_ms: 500,
        wire: None,
    }
}

#[test]
fn paint_pt39_18_receipt_matrix() {
    for row in recordings() {
        let fixture = Fixture::new();
        let state = State::open(&fixture.0).unwrap();
        let path = state.path(format!("jobs/{}/steps.jsonl", fixture.1)).unwrap();
        fs::create_dir_all(path.parent().unwrap()).unwrap();
        let expected = row.expected.clone();
        let guest = Arc::new(Mutex::new(Guest::default()));
        let mut runner = Fake {
            guest: Arc::clone(&guest),
            row,
            journal: path.clone(),
        };
        let attempt = attempt();
        let exit = crate::paint::dispatch(&state, &path, attempt.clone(), &mut runner).unwrap();
        assert_eq!(expected["qualification_exit_code"], exit.qualification_exit_code);
        let judgment = crate::paint::evidence_path(&path, &attempt.test, "judgment.json");
        assert_eq!(
            serde_json::from_slice::<Value>(&fs::read(judgment).unwrap()).unwrap(),
            expected
        );
        assert!(crate::paint::dispatch(&state, &path, attempt, &mut runner).is_err());
        assert_eq!(guest.lock().unwrap().launches, 1);
    }
}

#[test]
fn paint_preflight_and_transfer_fail_closed() {
    for (invalid, failed_inventory, interrupted, substituted, wrong_custody) in [
        (true, false, false, false, false),
        (false, true, false, false, false),
        (false, false, true, false, false),
        (false, false, false, true, false),
        (false, false, false, false, true),
    ] {
        let fixture = Fixture::new();
        let state = State::open(&fixture.0).unwrap();
        let path = state.path(format!("jobs/{}/steps.jsonl", fixture.1)).unwrap();
        fs::create_dir_all(path.parent().unwrap()).unwrap();
        let guest = Arc::new(Mutex::new(Guest {
            fail_inventory: failed_inventory,
            interrupt_pull: interrupted,
            substitute: substituted,
            wrong_custody,
            ..Guest::default()
        }));
        let mut runner = Fake {
            guest: Arc::clone(&guest),
            row: success(),
            journal: path.clone(),
        };
        let mut attempt = attempt();
        if invalid {
            attempt.watchdog_ms = 0;
        }
        let result = crate::paint::dispatch(&state, &path, attempt, &mut runner);
        let guest = guest.lock().unwrap();
        assert_eq!(result.is_ok(), interrupted);
        assert_eq!(guest.launches, usize::from(!invalid && !wrong_custody));
        assert_eq!(guest.removals, usize::from(interrupted));
        if substituted {
            assert!(!crate::paint::evidence_path(&path, "desktop-paint", "result.frames").exists());
        }
        if interrupted {
            assert_eq!(guest.pulls, 2);
        }
    }
}

#[test]
fn paint_dead_owner_retry_and_quarantine_release() {
    for removal in [Removal::LostAck, Removal::Partial, Removal::Untouched] {
        let mut fixture = Fixture::new();
        fixture.1 = fixture.1.replacen("test-", "run-", 1);
        let state = State::open(&fixture.0).unwrap();
        let paths = JobPaths::new(&state, &fixture.1).unwrap();
        let journal = paths.job.join("steps.jsonl");
        let guest = Arc::new(Mutex::new(Guest {
            change: removal,
            ..Guest::default()
        }));
        let recovery_guest = Arc::clone(&guest);
        let recovery_journal = journal.clone();
        let registry =
            Registry::new(vec![Box::new(crate::queue::SlotLeaseRecovery)]).with_paint_reconnect(Box::new(move |_| {
                Ok(Box::new(Fake {
                    guest: Arc::clone(&recovery_guest),
                    row: success(),
                    journal: recovery_journal.clone(),
                }))
            }));
        let state = State::open_with_registry(&fixture.0, registry).unwrap();
        let scheduler = state.scheduler().unwrap();
        let mut document = Document::decode(include_bytes!("../../../../../tests/fixtures/results/run.json")).unwrap();
        document.job_id.clone_from(&fixture.1);
        let mut job = scheduler.create_admitted(document).unwrap();
        job.record_resource(Resource {
            kind: "slot-lease".into(),
            slot: "c01".into(),
            since_utc: utc_now(),
        })
        .unwrap();
        state
            .json(
                "state/slots/c01.json",
                &json!({
                    "schema":"rounds.slot/1", "slot":"c01", "state":"leased",
                    "lease_job":fixture.1, "leased_utc":utc_now(), "updated_utc":utc_now(),
                }),
            )
            .unwrap();
        drop(scheduler);
        let mut runner = Fake {
            guest: Arc::clone(&guest),
            row: success(),
            journal: journal.clone(),
        };
        assert!(job.dispatch_paint(attempt(), &mut runner).is_err());
        guest.lock().unwrap().wrong_custody = true;
        drop(job);
        wait_for_job_unlock(&state, &paths.job);
        {
            let scheduler = state.scheduler().unwrap();
            assert!(scheduler.recovery_errors.is_empty(), "{:?}", scheduler.recovery_errors);
        }
        let kept = latest_job(&state, &fixture.1);
        assert_eq!(kept.detail.unwrap().reason, "paint-retained");
        assert!(!paths.run.join("result.json").exists());
        assert_eq!(
            crate::queue::quarantine_release(&state, &coordinator(), "c01", "checked", |_, _, _| Ok(
                "fixture-fingerprint".into()
            ))
            .unwrap_err()
            .kind(),
            io::ErrorKind::PermissionDenied
        );
        let lock = state.lock("slot-c01", Duration::ZERO).unwrap();
        assert_eq!(recover_retry(&state, &coordinator(), &fixture.1).unwrap_err().code, 2);
        drop(lock);
        let retry = recover_retry(&state, &coordinator(), &fixture.1).unwrap();
        let reply = serde_json::to_value(retry).unwrap();
        assert_eq!(
            reply,
            json!({
                "schema":"rounds.recover/1", "job_id":fixture.1, "case":4,
                "outcome":"kept", "result":null, "retries":1, "exit_code":4,
            })
        );
        {
            let mut guest = guest.lock().unwrap();
            guest.wrong_custody = false;
            guest.now_ms = attempt().deadline_ms;
        }
        let retry = recover_retry(&state, &coordinator(), &fixture.1).unwrap();
        assert_eq!(retry.outcome, "kept");
        {
            let mut guest = guest.lock().unwrap();
            guest.now_ms = 10;
            if removal == Removal::Untouched {
                guest.change = Removal::Normal;
            }
        }
        let mut unrelated_process = if removal == Removal::LostAck {
            let prefix = paths.scratch.join("wine");
            fs::create_dir_all(&prefix).unwrap();
            let process = ChildCleanup(
                Command::new("/usr/bin/sleep")
                    .arg("30")
                    .env("WINEPREFIX", &prefix)
                    .spawn()
                    .unwrap(),
            );
            assert!(
                wine::scan(&prefix)
                    .unwrap()
                    .iter()
                    .any(|entry| entry.pid == process.0.id() as i32)
            );
            Some(process)
        } else {
            None
        };
        let reply = serde_json::to_value(recover_retry(&state, &coordinator(), &fixture.1).unwrap()).unwrap();
        assert!(reply.get("wine_stop").is_none());
        assert_eq!(reply["retries"], 3);
        if removal == Removal::Partial {
            assert_eq!(reply["outcome"], "kept");
            assert_eq!(reply["exit_code"], 4);
            assert!(
                crate::queue::quarantine_release(&state, &coordinator(), "c01", "checked", |_, _, _| Ok(
                    "fixture-fingerprint".into()
                ))
                .is_err()
            );
        } else {
            assert_eq!(reply["outcome"], "released");
            assert_eq!(reply["exit_code"], 0);
            assert_eq!(
                reply["result"]["sha256"],
                crate::sha256_file(paths.run.join("result.json")).unwrap()
            );
            assert!(!paths.job.exists());
            if let Some(process) = &mut unrelated_process {
                assert!(process.0.try_wait().unwrap().is_none());
            }
            let archived = fs::read_to_string(paths.log.join("steps.jsonl")).unwrap();
            assert!(!archived.contains("wineserver"));
            crate::queue::quarantine_release(&state, &coordinator(), "c01", "checked", |_, _, _| {
                Ok("fixture-fingerprint".into())
            })
            .unwrap();
        }
        let guest = guest.lock().unwrap();
        assert_eq!(guest.launches, 1);
        assert_eq!(guest.removals, if removal == Removal::Untouched { 2 } else { 1 });
    }
}

#[test]
fn paint_refuses_unresolved_release_without_kept_ledger() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let journal = state.path(format!("jobs/{}/steps.jsonl", fixture.1)).unwrap();
    fs::create_dir_all(journal.parent().unwrap()).unwrap();
    let guest = Arc::new(Mutex::new(Guest {
        fail_inventory: true,
        ..Guest::default()
    }));
    let mut runner = Fake {
        guest,
        row: success(),
        journal: journal.clone(),
    };
    assert!(crate::paint::dispatch(&state, &journal, attempt(), &mut runner).is_err());
    state
        .json(
            "state/slots/c01.json",
            &json!({
                "schema":"rounds.slot/1", "slot":"c01", "state":"quarantined", "updated_utc":utc_now(),
                "quarantine":{"reason":"xid","at_utc":utc_now(),"job_id":fixture.1},
            }),
        )
        .unwrap();
    assert_eq!(
        crate::queue::quarantine_release(&state, &coordinator(), "c01", "checked", |_, _, _| Ok(
            "fixture-fingerprint".into()
        ))
        .unwrap_err()
        .kind(),
        io::ErrorKind::PermissionDenied
    );
    let audit = state.path("state/audit.jsonl").unwrap();
    assert!(read_lines::<Value>(&audit).unwrap().is_empty());
}

#[test]
fn paint_readback_requires_intact_intent_and_local_evidence() {
    for fault in ["missing", "torn", "substituted"] {
        let fixture = Fixture::new();
        let state = State::open(&fixture.0).unwrap();
        let journal = state.path(format!("jobs/{}/steps.jsonl", fixture.1)).unwrap();
        fs::create_dir_all(journal.parent().unwrap()).unwrap();
        let guest = Arc::new(Mutex::new(Guest {
            change: Removal::LostAck,
            ..Guest::default()
        }));
        let mut runner = Fake {
            guest: Arc::clone(&guest),
            row: success(),
            journal: journal.clone(),
        };
        assert!(crate::paint::dispatch(&state, &journal, attempt(), &mut runner).is_err());
        let bytes = fs::read(&journal).unwrap();
        let prior = bytes[..bytes.len() - 1]
            .iter()
            .rposition(|byte| *byte == b'\n')
            .unwrap()
            + 1;
        match fault {
            "missing" => state.write(&journal, &bytes[..prior]).unwrap(),
            "torn" => state.write(&journal, &bytes[..bytes.len() - 1]).unwrap(),
            _ => state
                .write(
                    crate::paint::evidence_path(&journal, &attempt().test, "result.frames"),
                    b"substituted",
                )
                .unwrap(),
        }
        let reconnect_guest = Arc::clone(&guest);
        let reconnect_journal = journal.clone();
        let reconnect = move |_: &Attempt| {
            Ok(Box::new(Fake {
                guest: Arc::clone(&reconnect_guest),
                row: success(),
                journal: reconnect_journal.clone(),
            }) as Box<dyn Runner>)
        };
        assert!(
            crate::paint::recover(&state, &journal, "c01", &fixture.1, Some(&reconnect)).is_err(),
            "{fault}"
        );
        assert_eq!(guest.lock().unwrap().removals, 1);
    }
}

mod wire {
    use super::*;
    use crate::paint::WireRunner;
    use crate::runner_client::{Client, send_stream};
    use crate::runner_session::{ErrorCode, refusal, response};
    use crate::runner_wire::Frame;
    use std::io::{Cursor, Read, Write};

    struct Tape {
        replies: Cursor<Vec<u8>>,
        requests: Arc<Mutex<Vec<Value>>>,
    }

    impl Read for Tape {
        fn read(&mut self, data: &mut [u8]) -> io::Result<usize> {
            self.replies.read(data)
        }
    }

    impl Write for Tape {
        fn write(&mut self, data: &[u8]) -> io::Result<usize> {
            if let Some(Frame::Request(request)) = Frame::read(data)? {
                self.requests.lock().unwrap().push(request);
            }
            Ok(data.len())
        }

        fn flush(&mut self) -> io::Result<()> {
            Ok(())
        }
    }

    fn hello(boot: &str) -> Vec<u8> {
        let mut wire = Vec::new();
        reply(
            &mut wire,
            0,
            json!({
                "protocol":1,"runner_tool_id":"paint-fixture","runner_sha256":"b".repeat(64),
                "windows_build":"26100.1","boot_id":boot.repeat(32),"session_ids":{"console":1},"work_volume":"W",
            }),
        );
        wire
    }

    fn reply(wire: &mut Vec<u8>, id: u64, value: Value) {
        response(id, value).write(wire).unwrap();
    }

    fn connection(wire: Vec<u8>, requests: Arc<Mutex<Vec<Value>>>) -> io::Result<Client<Tape>> {
        Client::connect(
            Tape {
                replies: Cursor::new(wire),
                requests,
            },
            "paint-fixture",
            |_| Ok(()),
        )
    }

    fn bound_attempt(job: &str) -> Attempt {
        let mut attempt = attempt();
        attempt.custody.lease = job.into();
        attempt.display = r"\\.\DISPLAY2".into();
        attempt.image = format!(r"W:\rounds\media\{job}\approved.exe");
        attempt.output = format!(r"W:\rounds\tests\{job}\desktop-paint\out");
        attempt.deadline_ms = SystemTime::now()
            .duration_since(SystemTime::UNIX_EPOCH)
            .unwrap()
            .as_millis() as u64
            + 60_000;
        attempt.wire = Some(
            serde_json::from_value(json!({
                "tool":"paint-fixture","runner":"b".repeat(64),"boot":"a".repeat(32),"console":1,"volume":"W"
            }))
            .unwrap(),
        );
        attempt
    }

    fn execution(attempt: &Attempt, row: &Recording, lost_ack: bool) -> Vec<u8> {
        let mut wire = hello("a");
        let absent = json!({"present":false,"files":[]});
        reply(
            &mut wire,
            1,
            json!({"files":[{"path":attempt.image,"bytes":1,"sha256":attempt.image_sha256}]}),
        );
        reply(
            &mut wire,
            2,
            json!({"primary":attempt.display,"displays":[attempt.display]}),
        );
        reply(&mut wire, 3, absent.clone());
        let present = |name| row.inventory.iter().any(|entry| entry == name);
        let life = json!({
            "task_result":row.task_result,"launched":row.probe_pid.is_some(),"exit_code":row.process_status,
            "watchdog_expired":row.watchdog_expired,"worker_error":row.probe_error.is_some(),
            "image_sha256":row.identity_matches.then_some(&attempt.image_sha256),
        });
        if row.probe_pid.is_some() {
            let hash = crate::sha256(b"".as_slice()).unwrap();
            for (name, stream) in [("stdout.log", 1), ("stderr.log", 2)] {
                if present(name) {
                    send_stream(&mut wire, 4, stream, b"".as_slice()).unwrap();
                }
            }
            reply(
                &mut wire,
                4,
                json!({
                    "exit_code":row.process_status,"stdout_truncated":false,"stderr_truncated":false,
                    "stdout_bytes":0,"stderr_bytes":0,"stdout_sha256":hash,"stderr_sha256":hash,"paint":life,
                }),
            );
        } else {
            if present("stdout.log") {
                send_stream(&mut wire, 4, 1, b"".as_slice()).unwrap();
            }
            refusal(4, ErrorCode::ToolFailed, "prelaunch", json!({"paint":life}))
                .write(&mut wire)
                .unwrap();
        }
        let inventory = row.input.as_ref().map_or_else(|| absent.clone(), |frames| {
            json!({"present":true,"files":[{"name":"result.frames","bytes":frames.len(),"sha256":crate::sha256(frames.as_bytes()).unwrap()}]})
        });
        reply(&mut wire, 5, inventory.clone());
        let mut next = 6;
        if let Some(frames) = &row.input {
            let proof = send_stream(&mut wire, next, 0, frames.as_bytes()).unwrap();
            reply(&mut wire, next, json!({"bytes":proof.bytes(),"sha256":proof.digest()}));
            next += 1;
        }
        if row.expected["cleanup_allowed"] == true {
            reply(&mut wire, next, inventory);
            if row.input.is_some() && !lost_ack {
                reply(&mut wire, next + 1, absent.clone());
                reply(&mut wire, next + 2, absent);
            }
        }
        wire
    }

    #[test]
    fn paint_wire_replays_pt39_18() {
        for row in recordings() {
            let fixture = Fixture::new();
            let state = State::open(&fixture.0).unwrap();
            let journal = state.path(format!("jobs/{}/steps.jsonl", fixture.1)).unwrap();
            fs::create_dir_all(journal.parent().unwrap()).unwrap();
            let attempt = bound_attempt(&fixture.1);
            let requests = Arc::new(Mutex::new(Vec::new()));
            let client = connection(execution(&attempt, &row, false), Arc::clone(&requests)).unwrap();
            let mut runner = WireRunner::execution(client);
            let result = crate::paint::dispatch(&state, &journal, attempt, &mut runner);
            let disposition = crate::paint::disposition(&journal).unwrap();
            let expected = if row.expected["cleanup_allowed"] == true {
                crate::paint::Disposition::Removed
            } else if row.expected["retention_reason"].is_null() && row.task_result == 0 {
                crate::paint::Disposition::Retained
            } else {
                crate::paint::Disposition::Unresolved
            };
            assert_eq!(disposition, expected, "{row:?}");
            if disposition.is_terminal() || result.is_ok() {
                assert_eq!(
                    json!(result.unwrap().qualification_exit_code),
                    row.expected["qualification_exit_code"]
                );
            }
            let requests = requests.lock().unwrap();
            assert_eq!(requests.iter().filter(|req| req["op"] == "exec").count(), 1);
            assert_eq!(
                requests
                    .iter()
                    .filter(|req| req["args"]["action"] == "paint-remove")
                    .count(),
                usize::from(disposition == crate::paint::Disposition::Removed && row.input.is_some())
            );
        }
    }

    #[test]
    fn paint_wire_recovery_checks_job_and_guest_before_readback() {
        let mut fixture = Fixture::new();
        fixture.1 = fixture.1.replacen("test-", "run-", 1);
        let state = State::open(&fixture.0).unwrap();
        let paths = JobPaths::new(&state, &fixture.1).unwrap();
        let journal = paths.job.join("steps.jsonl");
        let scheduler = state.scheduler().unwrap();
        let mut document = Document::decode(include_bytes!("../../../../../tests/fixtures/results/run.json")).unwrap();
        document.job_id.clone_from(&fixture.1);
        let mut job = scheduler.create_admitted(document).unwrap();
        job.record_resource(Resource {
            kind: "slot-lease".into(),
            slot: "c01".into(),
            since_utc: utc_now(),
        })
        .unwrap();
        state
            .json(
                "state/slots/c01.json",
                &json!({
                    "schema":"rounds.slot/1", "slot":"c01", "state":"leased",
                    "lease_job":fixture.1, "leased_utc":utc_now(), "updated_utc":utc_now(),
                }),
            )
            .unwrap();
        drop(scheduler);
        let attempt = bound_attempt(&fixture.1);
        let requests = Arc::new(Mutex::new(Vec::new()));
        let client = connection(execution(&attempt, &success(), true), Arc::clone(&requests)).unwrap();
        assert!(job.dispatch_paint(attempt, &mut WireRunner::execution(client)).is_err());

        let reopened = Arc::new(Mutex::new(Vec::new()));
        let reconnect_requests = Arc::clone(&reopened);
        let wrong_boot = move |intent: &Attempt| {
            let runner = WireRunner::reconnect(intent, |_, _, _| {
                Ok((
                    connection(hello("c"), Arc::clone(&reconnect_requests))?,
                    "child-1".into(),
                ))
            })?;
            Ok(Box::new(runner) as Box<dyn Runner>)
        };
        assert!(crate::paint::recover(&state, &journal, "c01", &fixture.1, Some(&wrong_boot)).is_err());
        assert!(reopened.lock().unwrap().iter().all(|request| request["id"] == 0));
        let changed_child = |intent: &Attempt| {
            let runner = WireRunner::reconnect(intent, |_, _, _| {
                Ok((
                    connection(hello("a"), Arc::new(Mutex::new(Vec::new())))?,
                    "other-child".into(),
                ))
            })?;
            Ok(Box::new(runner) as Box<dyn Runner>)
        };
        assert!(crate::paint::recover(&state, &journal, "c01", &fixture.1, Some(&changed_child)).is_err());

        let reconnect_requests = Arc::clone(&reopened);
        let same_boot = move |intent: &Attempt| {
            let mut wire = hello("a");
            reply(&mut wire, 1, json!({"present":false,"files":[]}));
            let runner = WireRunner::reconnect(intent, |slot, tool, remaining| {
                assert_eq!((slot, tool), ("c01", "paint-fixture"));
                assert!(remaining <= Duration::from_secs(60));
                Ok((connection(wire, Arc::clone(&reconnect_requests))?, "child-1".into()))
            })?;
            Ok(Box::new(runner) as Box<dyn Runner>)
        };
        assert!(crate::paint::recover(&state, &journal, "c01", "different-job", Some(&same_boot)).is_err());
        drop(job);
        wait_for_job_unlock(&state, &paths.job);
        let registry =
            Registry::new(vec![Box::new(crate::queue::SlotLeaseRecovery)]).with_paint_reconnect(Box::new(same_boot));
        let state = State::open_with_registry(&fixture.0, registry).unwrap();
        assert!(state.scheduler().unwrap().recovery_errors.is_empty());
        assert!(paths.run.join("result.json").exists());
        let reopened = reopened.lock().unwrap();
        let calls: Vec<_> = reopened.iter().filter(|request| request["id"] != 0).collect();
        assert_eq!(calls.len(), 1);
        assert_eq!(
            calls[0]["args"],
            json!({
                "action":"paint-inventory","job_id":fixture.1,"test":"desktop-paint",
            })
        );
        assert_eq!(
            crate::job::paint_disposition(&state, &fixture.1).unwrap(),
            crate::paint::Disposition::Removed
        );
    }
}

#[test]
fn paint_custody_loss_during_pull_cannot_leave_a_recoverable_judgment() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let journal = state.path(format!("jobs/{}/steps.jsonl", fixture.1)).unwrap();
    fs::create_dir_all(journal.parent().unwrap()).unwrap();
    let guest = Arc::new(Mutex::new(Guest {
        lose_custody_on_pull: true,
        ..Guest::default()
    }));
    let row = recordings()
        .find(|row| {
            row.task_result == 0
                && row.expected["cleanup_allowed"] == false
                && row.expected["retention_reason"].is_null()
        })
        .unwrap();
    let mut runner = Fake {
        guest: Arc::clone(&guest),
        row,
        journal: journal.clone(),
    };
    let attempt = attempt();
    assert!(crate::paint::dispatch(&state, &journal, attempt.clone(), &mut runner).is_err());
    assert!(!crate::paint::evidence_path(&journal, &attempt.test, "judgment.json").exists());
    assert_eq!(
        crate::paint::disposition(&journal).unwrap(),
        crate::paint::Disposition::Unresolved
    );
    assert_eq!(guest.lock().unwrap().removals, 0);
}

const NATIVE_JOB: &str = "run-20261207T072815Z-5aaade67";
const NATIVE_JOURNAL: &[u8] =
    include_bytes!("../../../../../tests/fixtures/collectors/desktop_paint_recovery/fu557/steps.jsonl");

fn kept_native_paint_job() -> (Fixture, State, JobPaths) {
    let fixture = Fixture::new();
    let registry = Registry::new(vec![Box::new(crate::queue::SlotLeaseRecovery)])
        .with_paint_reconnect(Box::new(|_| panic!("published failed paint needs no guest connection")));
    let state = State::open_with_registry(&fixture.0, registry).unwrap();
    let scheduler = state.scheduler().unwrap();
    let mut document = Document::decode(include_bytes!("../../../../../tests/fixtures/results/run.json")).unwrap();
    document.job_id = NATIVE_JOB.into();
    document.request["slot"] = json!("c03");
    let mut job = scheduler.create_admitted(document).unwrap();
    job.record_resource(Resource {
        kind: "slot-lease".into(),
        slot: "c03".into(),
        since_utc: utc_now(),
    })
    .unwrap();
    drop(scheduler);
    let paths = JobPaths::new(&state, NATIVE_JOB).unwrap();
    let journal = paths.job.join("steps.jsonl");
    state.write(&journal, NATIVE_JOURNAL).unwrap();
    let evidence = crate::paint::evidence_path(&journal, "desktop-paint", "judgment.json");
    let base = evidence.parent().unwrap();
    macro_rules! copy_recording {
        ($name:literal) => {
            state
                .write(
                    base.join($name),
                    include_bytes!(concat!(
                        "../../../../../tests/fixtures/collectors/desktop_paint_recovery/fu557/",
                        $name,
                        ".bin"
                    )),
                )
                .unwrap()
        };
    }
    copy_recording!("judgment.json");
    copy_recording!("result.frames");
    copy_recording!("stderr.log");
    copy_recording!("stdout.log");
    state
        .json(
            "state/slots/c03.json",
            &json!({
                "schema":"rounds.slot/1", "slot":"c03", "state":"quarantined", "updated_utc":utc_now(),
                "quarantine":{"reason":"paint-retained","at_utc":utc_now(),"job_id":NATIVE_JOB},
            }),
        )
        .unwrap();
    job.retain_paint().unwrap();
    drop(job);
    assert_eq!(
        crate::paint::disposition(&journal).unwrap(),
        crate::paint::Disposition::Unresolved
    );

    (fixture, state, paths)
}

#[test]
fn paint_unverified_native_job_stays_kept() {
    let (_fixture, state, paths) = kept_native_paint_job();
    let journal = paths.job.join("steps.jsonl");
    let evidence = crate::paint::evidence_path(&journal, "desktop-paint", "judgment.json");
    let base = evidence.parent().unwrap();
    // Mutate the recorded frames and then the published judgment independently.
    for name in ["result.frames", "judgment.json"] {
        let path = base.join(name);
        let original = fs::read(&path).unwrap();
        state.write(&path, b"tampered").unwrap();
        assert_eq!(
            recover_retry(&state, &coordinator(), NATIVE_JOB).unwrap().outcome,
            "kept"
        );
        assert_eq!(fs::read(&journal).unwrap(), NATIVE_JOURNAL);
        state.write(path, &original).unwrap();
    }
    assert!(
        crate::queue::quarantine_release(&state, &coordinator(), "c03", "checked", |_, _, _| {
            panic!("kept job must prevent quarantine release")
        })
        .is_err()
    );

    for broken in [None, Some(&NATIVE_JOURNAL[..NATIVE_JOURNAL.len() - 1])] {
        if let Some(torn) = broken {
            state.write(&journal, torn).unwrap();
        } else {
            fs::remove_file(&journal).unwrap();
        }
        assert_eq!(
            recover_retry(&state, &coordinator(), NATIVE_JOB).unwrap().outcome,
            "kept"
        );
        assert_eq!(fs::read(&journal).ok().as_deref(), broken);
        state.write(&journal, NATIVE_JOURNAL).unwrap();
    }
    let wrong_child = std::str::from_utf8(NATIVE_JOURNAL)
        .unwrap()
        .replace("child/rounds/c03", "child/rounds/c04");
    state.write(&journal, wrong_child.as_bytes()).unwrap();
    let reply = recover_retry(&state, &coordinator(), NATIVE_JOB).unwrap();
    assert_eq!(reply.outcome, "kept", "contradictory managed child");
    assert_eq!(fs::read(&journal).unwrap(), wrong_child.as_bytes());
    assert_eq!(
        read_json::<Value>(&state.path("state/slots/c03.json").unwrap())
            .unwrap()
            .unwrap()["state"],
        "quarantined"
    );
}

#[test]
fn paint_verified_failed_native_job_retries_offline_and_accepts_quarantine_release() {
    let (_fixture, state, paths) = kept_native_paint_job();
    // Replay the remaining recorded evidence from the same c03 run.
    macro_rules! copy_run_evidence {
        ($name:literal) => {
            state
                .write(
                    paths.run.join($name),
                    include_bytes!(concat!(
                        "../../../../../tests/fixtures/collectors/desktop_paint_recovery/fu557/",
                        $name
                    )),
                )
                .unwrap()
        };
    }
    copy_run_evidence!("evidence/host/start-1/domstate.txt");
    copy_run_evidence!("evidence/host/start-1/qemu-tail.txt");
    copy_run_evidence!("evidence/tests/desktop-paint/qualification.json");
    let reply = recover_retry(&state, &coordinator(), NATIVE_JOB).unwrap();
    assert_eq!(reply.outcome, "released");
    assert_eq!(reply.exit_code, 0);
    let published = reply.result.unwrap();
    assert_eq!(published.path, paths.run.join("result.json"));
    assert_eq!(published.sha256, crate::sha256_file(&published.path).unwrap());
    let result = Document::decode(&fs::read(published.path).unwrap()).unwrap();
    assert_eq!(result.evidence.len(), 7);
    assert!(result.verify_evidence(&paths.run).is_empty());
    let ledger = state.ledger().unwrap();
    let latest = |kind| {
        ledger
            .events()
            .iter()
            .rev()
            .find(|event| event.kind == kind && event.id == NATIVE_JOB)
            .unwrap()
            .op
    };
    assert_eq!(latest("job"), Op::Removed);
    assert_eq!(latest("run"), Op::Created);
    drop(ledger);
    assert!(!paths.job.exists());
    let archived = paths.log.join("steps.jsonl");
    assert_eq!(
        crate::paint::disposition(&archived).unwrap(),
        crate::paint::Disposition::Retained
    );
    let events = read_lines::<Value>(&archived).unwrap();
    let terminal = events.last().unwrap();
    assert_eq!(terminal["op"], "retained");
    assert_eq!(
        terminal["paint"]["judgment_sha256"],
        crate::sha256_file(crate::paint::evidence_path(&archived, "desktop-paint", "judgment.json")).unwrap()
    );
    crate::queue::quarantine_release(&state, &coordinator(), "c03", "checked", |_, _, _| {
        Ok("fixture-fingerprint".into())
    })
    .unwrap();
}
