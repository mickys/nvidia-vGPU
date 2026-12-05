use super::*;
use std::sync::atomic::AtomicU32;

const MANAGER_1: &str = include_str!("../../../../tests/fixtures/xid/first-manager.txt");
const MANAGER_2: &str = include_str!("../../../../tests/fixtures/xid/second-manager.txt");
const FAULT: &str = include_str!("../../../../tests/fixtures/xid/fault.txt");
const UNMATCHED: &str = include_str!("../../../../tests/fixtures/xid/unmatched.txt");
const KNOWN: &str = include_str!("../../../../tests/fixtures/xid/known.txt");

struct Replay<'a> {
    rows: std::str::Lines<'a>,
    slots: BTreeMap<String, String>,
    stop: &'a AtomicBool,
}

impl xid::Feed for Replay<'_> {
    fn begin_boundary(&mut self) -> io::Result<()> {
        Ok(())
    }

    fn boundary_reached(&self) -> bool {
        true
    }

    fn slots(&self) -> &BTreeMap<String, String> {
        &self.slots
    }

    fn next(&mut self) -> io::Result<Option<xid::Row>> {
        match self.rows.next() {
            Some(message) => Ok(Some(xid::Row {
                message: message.into(),
                historical: false,
                timestamp_us: None,
            })),
            None => {
                self.stop.store(true, Ordering::Release);
                Ok(None)
            }
        }
    }
}

struct FakeBackend;

impl SlotBackend for FakeBackend {
    fn slots(&self) -> &[&str] {
        &["c01", "c02"]
    }

    fn run(&self, _: &str, _: bool, _: &mut Job<'_>) -> io::Result<(Status, String)> {
        Ok((Status::Infra, "fake job ran".into()))
    }
}

struct TestRoot(PathBuf);

impl Drop for TestRoot {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.0);
    }
}

fn test_root() -> TestRoot {
    static NEXT: AtomicU32 = AtomicU32::new(0);
    let root = std::env::temp_dir().join(format!(
        "rounds-xid-{}-{}",
        std::process::id(),
        NEXT.fetch_add(1, Ordering::Relaxed)
    ));
    fs::create_dir(&root).unwrap();
    let root = TestRoot(root);
    fs::create_dir_all(root.0.join("src/.git")).unwrap();
    fs::create_dir(root.0.join("tmp")).unwrap();
    root
}

fn replay(journal: &str, active: &[&str], quarantined: &[&str], stopped: bool, known: bool) {
    let root = test_root();
    let state = State::open(&root.0).unwrap();
    let scheduler = state.scheduler().unwrap();
    let mut jobs = Vec::new();
    for (index, slot) in active.iter().enumerate() {
        let mut draft = Document::decode(include_bytes!("../../../../tests/fixtures/results/run.json")).unwrap();
        draft
            .job_id
            .replace_range(draft.job_id.len() - 8.., &format!("{index:08x}"));
        draft.request["slot"] = json!(slot);
        draft.binding = None;
        draft.admission.edi.as_mut().unwrap()["slot"] = json!(slot);
        draft.block.insert("run".into(), json!({}));
        draft.evidence.clear();
        draft.infra_events.clear();
        let mut slots = select_slots(&state, FakeBackend.slots(), &Pending::from(&draft))
            .unwrap()
            .unwrap();
        let job = admit(&scheduler, draft, &mut slots).unwrap();
        jobs.push((slot, job, slots));
    }
    drop(scheduler);
    set_host_admission(&state, "open", "test").unwrap();
    let stop = AtomicBool::new(false);
    let mut feed = Replay {
        rows: journal.lines(),
        slots: [
            ("c01".into(), "c28181a1-9f2a-4b1e-aa85-1eb870637d72".into()),
            ("c02".into(), "d09191a1-9f2a-4b1e-aa85-1eb870637d73".into()),
        ]
        .into(),
        stop: &stop,
    };
    follow_journal(
        &state,
        &mut feed,
        &stop,
        std::sync::mpsc::sync_channel(1).0,
        std::sync::mpsc::channel().1,
    )
    .unwrap();
    let host: Value = read_json(&state.path("state/host.json").unwrap()).unwrap().unwrap();
    assert_eq!(host["admission"], if stopped { "stopped" } else { "open" });
    for (slot, job, records) in jobs {
        let result = run_leased(&state, &FakeBackend, job, records, false).unwrap();
        let hit = quarantined.contains(slot);
        assert_eq!(result.status == Status::Quarantined, hit, "{slot}");
        assert_eq!(result.infra_events.iter().any(|e| e.kind == "xid-known"), known);
        let record = SlotRecord::read(&state, slot).unwrap();
        assert_eq!(record.state == SlotState::Quarantined, hit);
        if hit {
            let reason = if stopped { "xid-unattributed" } else { "xid" };
            assert_eq!(result.block["run"]["quarantine"]["reason"], reason);
            assert_eq!(record.quarantine.unwrap().xid, Some(31));
            let dir = state.path(format!("runs/{}", result.job_id)).unwrap();
            assert!(result.verify_evidence(&dir).is_empty());
            assert!(
                fs::read_to_string(dir.join("evidence/host/journal.txt"))
                    .unwrap()
                    .contains("NVRM: Xid")
            );
        } else {
            assert_eq!(result.summary, "fake job ran");
        }
    }
}

#[test]
fn one_xid_quarantines_one_slot() {
    replay(&[MANAGER_1, FAULT].concat(), &["c02"], &["c02"], false, false);
}

#[test]
fn xid_does_not_quarantine_the_other_slot() {
    replay(
        &[MANAGER_2, MANAGER_1, FAULT].concat(),
        &["c01", "c02"],
        &["c02"],
        false,
        false,
    );
}

#[test]
fn known_restart_is_only_an_infra_event() {
    replay(&[MANAGER_1, KNOWN].concat(), &["c01", "c02"], &[], false, true);
}

#[test]
fn unmatched_pid_stops_host_and_quarantines_every_lease() {
    replay(
        &[MANAGER_1, UNMATCHED].concat(),
        &["c01", "c02"],
        &["c01", "c02"],
        true,
        false,
    );
}

#[test]
fn latest_manager_start_wins_on_pid_reuse() {
    let restart = MANAGER_2.replace("953443", "1539267");
    replay(
        &[MANAGER_1, &restart, FAULT].concat(),
        &["c01", "c02"],
        &["c01"],
        false,
        false,
    );
}

#[test]
fn quarantine_release_is_recorded_before_slot_is_eligible() {
    static NEXT: AtomicU32 = AtomicU32::new(0);
    let root = std::env::temp_dir().join(format!(
        "rounds-xid-release-{}-{}",
        std::process::id(),
        NEXT.fetch_add(1, Ordering::Relaxed)
    ));
    fs::create_dir(&root).unwrap();
    let result = std::panic::catch_unwind(|| {
        fs::create_dir_all(root.join("src/.git")).unwrap();
        fs::create_dir(root.join("tmp")).unwrap();
        let state = State::open(&root).unwrap();
        let mut slot = SlotRecord::free("c02");
        slot.quarantine("xid", None);
        slot.save(&state).unwrap();
        let mut caller = Document::decode(include_bytes!("../../../../tests/fixtures/results/run.json"))
            .unwrap()
            .caller;
        caller.role = Role::Coordinator;
        let called = std::cell::Cell::new(false);
        quarantine_release(&state, &caller, "c02", "evidence checked", |slot, released_utc, _| {
            assert_eq!(slot, "c02");
            assert!(parse_utc_seconds(released_utc).is_some());
            assert!(state.path("state/audit.jsonl")?.is_file());
            assert!(SlotRecord::read(&state, slot)?.state == SlotState::Quarantined);
            called.set(true);
            Ok("fixture-fingerprint".into())
        })
        .unwrap();
        assert!(called.get());
        let audit = fs::read_to_string(state.path("state/audit.jsonl").unwrap()).unwrap();
        let audit: Value = serde_json::from_str(&audit).unwrap();
        assert_eq!(
            audit["argv"],
            json!(["slot", "quarantine-release", "c02", "--reason", "evidence checked"])
        );
        assert_eq!(audit["agent"], caller.agent);
        let slot = SlotRecord::read(&state, "c02").unwrap();
        assert!(slot.state == SlotState::NeedsReset);
        let quarantine = slot.quarantine.unwrap();
        assert_eq!(quarantine.release_reason.as_deref(), Some("evidence checked"));
        assert_eq!(quarantine.released_by.as_deref(), Some(caller.agent.as_str()));
        assert!(quarantine.released_utc.is_some());
    });
    fs::remove_dir_all(&root).unwrap();
    if let Err(panic) = result {
        std::panic::resume_unwind(panic);
    }
}

#[test]
fn leased_watcher_waits_for_both_journal_boundaries() {
    struct DelayedFeed {
        slots: BTreeMap<String, String>,
        phase: usize,
        pending: bool,
        ready: std::sync::Arc<AtomicBool>,
    }

    impl xid::Feed for DelayedFeed {
        fn begin_boundary(&mut self) -> io::Result<()> {
            self.phase += 1;
            self.pending = true;
            Ok(())
        }

        fn boundary_reached(&self) -> bool {
            !self.pending
        }

        fn slots(&self) -> &BTreeMap<String, String> {
            &self.slots
        }

        fn next(&mut self) -> io::Result<Option<xid::Row>> {
            thread::sleep(Duration::from_millis(20));
            if !std::mem::take(&mut self.pending) {
                return Ok(None);
            }
            if self.phase == 1 {
                self.ready.store(true, Ordering::Release);
                Ok(Some(xid::Row {
                    message: MANAGER_1.into(),
                    historical: true,
                    timestamp_us: None,
                }))
            } else {
                Ok(Some(xid::Row {
                    message: FAULT.into(),
                    historical: false,
                    timestamp_us: None,
                }))
            }
        }
    }

    struct Backend(std::sync::Arc<AtomicBool>);
    impl SlotBackend for Backend {
        fn slots(&self) -> &[&str] {
            FakeBackend.slots()
        }

        fn journal(&self, _: &str) -> io::Result<Option<Box<dyn xid::Feed>>> {
            Ok(Some(Box::new(DelayedFeed {
                slots: [("c02".into(), "d09191a1-9f2a-4b1e-aa85-1eb870637d73".into())].into(),
                phase: 0,
                pending: false,
                ready: self.0.clone(),
            })))
        }

        fn run(&self, _: &str, _: bool, _: &mut Job<'_>) -> io::Result<(Status, String)> {
            assert!(self.0.load(Ordering::Acquire), "backend ran before journal catch-up");
            Ok((Status::Infra, "backend returned".into()))
        }
    }

    let root = test_root();
    let state = State::open(&root.0).unwrap();
    let scheduler = state.scheduler().unwrap();
    let mut draft = Document::decode(include_bytes!("../../../../tests/fixtures/results/run.json")).unwrap();
    draft.request["slot"] = json!("c02");
    draft.binding = None;
    draft.admission.edi.as_mut().unwrap()["slot"] = json!("c02");
    draft.block.insert("run".into(), json!({}));
    draft.evidence.clear();
    draft.infra_events.clear();
    let backend = Backend(Default::default());
    let mut slots = select_slots(&state, backend.slots(), &Pending::from(&draft))
        .unwrap()
        .unwrap();
    let job = admit(&scheduler, draft, &mut slots).unwrap();
    drop(scheduler);
    let result = run_leased(&state, &backend, job, slots, false).unwrap();
    assert_eq!(result.status, Status::Quarantined, "completion cursor was not drained");
    assert_eq!(result.block["run"]["quarantine"]["reason"], "xid");
}

#[test]
fn audit_failure_leaves_slot_quarantined() {
    let root = test_root();
    let state = State::open(&root.0).unwrap();
    let mut slot = SlotRecord::free("c02");
    slot.quarantine("xid", None);
    slot.save(&state).unwrap();
    let mut caller = Document::decode(include_bytes!("../../../../tests/fixtures/results/run.json"))
        .unwrap()
        .caller;
    caller.role = Role::Coordinator;
    fs::create_dir(state.path("state/audit.jsonl").unwrap()).unwrap();
    assert!(
        quarantine_release(&state, &caller, "c02", "evidence checked", |_, _, _| panic!(
            "issued before audit"
        ))
        .is_err()
    );
    let saved = SlotRecord::read(&state, "c02").unwrap();
    assert!(saved.state == SlotState::Quarantined);
    assert!(saved.quarantine.unwrap().release_reason.is_none());
}
