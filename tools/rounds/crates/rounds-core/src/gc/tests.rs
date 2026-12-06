use super::*;
use std::io::{BufRead, BufReader, Read, Write};
use std::path::PathBuf;
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU32, Ordering};

const OLD: &str = "test-20261204T033000Z-00000001";
const BUILD_OLD: &str = "build-20261204T033000Z-00000001";
const NEW: &str = "test-20261204T033000Z-00000002";
const TREE: &str = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";

struct Fixture(PathBuf);

impl Fixture {
    fn new() -> Self {
        static NEXT: AtomicU32 = AtomicU32::new(0);
        let root = std::env::temp_dir().join(format!(
            "rounds-gc-{}-{}",
            std::process::id(),
            NEXT.fetch_add(1, Ordering::Relaxed)
        ));
        fs::create_dir_all(root.join("src/.git")).unwrap();
        fs::create_dir(root.join("tmp")).unwrap();
        Self(root)
    }

    fn state(&self) -> State {
        State::open(&self.0).unwrap()
    }
}

impl Drop for Fixture {
    fn drop(&mut self) {
        fs::remove_dir_all(&self.0).unwrap();
    }
}

struct FakeBoard<F>(std::cell::RefCell<F>);

impl<F: FnMut(u32) -> io::Result<String>> Board for FakeBoard<F> {
    fn card_column(&self, card: u32) -> Result<CardRead, crate::board::BoardError> {
        (self.0.borrow_mut())(card)
            .map(|column| CardRead {
                card,
                column,
                read_utc: crate::state::utc_now(),
            })
            .map_err(|error| crate::board::BoardError::Unparsable {
                detail: error.to_string(),
            })
    }
}

fn fake_board<F: FnMut(u32) -> io::Result<String>>(read: F) -> FakeBoard<F> {
    FakeBoard(std::cell::RefCell::new(read))
}

fn board(column: &'static str) -> impl Board {
    fake_board(move |card| {
        assert_eq!(card, 457);
        Ok(column.into())
    })
}

fn run(state: &State, id: &str, card: Option<u32>, kind: &str) -> PathBuf {
    let path = state.path(format!("runs/{id}")).unwrap();
    let mut result = job::tests::spec(id);
    result.kind = kind.into();
    result.block = BTreeMap::from([(kind.into(), serde_json::json!({}))]);
    result.caller.card = card;
    let mut event = Event::path("job", id, &state.path(format!("jobs/{id}")).unwrap());
    event.spec = Some(serde_json::to_value(Pending::from(&result)).unwrap());
    state.ledger().unwrap().record(&mut event, Op::Intent).unwrap();
    state.ledger().unwrap().record(&mut event, Op::Removed).unwrap();
    state
        .write(path.join("result.json"), &result.encode().unwrap())
        .unwrap();
    state
        .ledger()
        .unwrap()
        .record(&mut Event::path("run", id, &path), Op::Created)
        .unwrap();
    path
}

fn done_lines(state: &State) -> Vec<Event> {
    state
        .ledger_snapshot()
        .unwrap()
        .into_iter()
        .filter(|entry| entry.op == Op::CardDone)
        .collect()
}

#[test]
fn reopening_releases_only_through_each_done_boundary() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let old = run(&state, OLD, Some(457), "test");
    let refs = References::default();
    collect(&state, &board("done"), &refs, true).unwrap();
    assert!(!old.exists());
    let new = run(&state, NEW, Some(457), "test");
    collect(&state, &board("in_progress"), &refs, true).unwrap();
    assert!(new.exists(), "an old Done observation removed a reopened card's run");
    collect(&state, &board("done"), &refs, true).unwrap();
    assert!(
        !new.exists(),
        "the second Done observation did not advance the boundary"
    );
    assert_eq!(done_lines(&state).len(), 2);
    collect(&state, &board("done"), &refs, true).unwrap();
    assert_eq!(done_lines(&state).len(), 2);
}

#[test]
fn entries_created_during_board_read_stay_above_boundary() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let old = run(&state, OLD, Some(457), "test");
    let boundary = state.ledger_snapshot().unwrap().last().unwrap().seq;
    let read = fake_board(|_| {
        let _lock = state.lock("scheduler", Duration::ZERO).unwrap();
        run(&state, NEW, Some(457), "test");
        Ok("done".into())
    });
    collect(&state, &read, &References::default(), true).unwrap();
    let lines = done_lines(&state);
    assert_eq!(lines.len(), 1);
    assert_eq!(lines[0].boundary, boundary);
    assert_ne!(lines[0].seq, boundary);
    assert!(!old.exists());
    assert!(state.path(format!("runs/{NEW}")).unwrap().exists());
}

#[test]
fn dry_run_leaves_dead_job_and_ledger_untouched_with_scheduler_held() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let path = run(&state, OLD, Some(457), "test");
    let job = state.path(format!("jobs/{NEW}")).unwrap();
    state.write(job.join("marker"), b"keep for recovery").unwrap();
    let mut entry = Event::path("job", NEW, &job);
    state.ledger().unwrap().record(&mut entry, Op::Intent).unwrap();
    let ledger = state.path("state/ledger.jsonl").unwrap();
    let before = fs::read(&ledger).unwrap();
    let _scheduler = state.lock("scheduler", Duration::ZERO).unwrap();
    let planned = collect(&state, &board("done"), &References::default(), false).unwrap();
    assert_eq!(planned.len(), 1);
    assert!(path.exists());
    assert_eq!(fs::read(&ledger).unwrap(), before);
    assert_eq!(fs::read(job.join("marker")).unwrap(), b"keep for recovery");
    assert!(!state.path("state/cards").unwrap().exists());
}

#[test]
fn main_build_outputs_survive_done_and_follow_main() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let path = run(&state, BUILD_OLD, Some(457), "build");
    let target = state
        .path("artifacts/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa")
        .unwrap();
    fs::create_dir_all(&target).unwrap();
    state
        .ledger()
        .unwrap()
        .record(
            &mut Event::path(
                "artifact",
                "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
                &target,
            ),
            Op::Created,
        )
        .unwrap();
    let mut refs = References {
        main_tree: Some(TREE.into()),
        objects: Some(Objects {
            artifacts_by_run: BTreeMap::from([(
                BUILD_OLD.into(),
                BTreeSet::from(["aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa".into()]),
            )]),
            ..Objects::default()
        }),
        ..References::default()
    };
    collect(&state, &board("done"), &refs, true).unwrap();
    assert!(path.exists() && target.exists());
    refs.main_tree = Some("b".repeat(40));
    collect(&state, &board("in_progress"), &refs, true).unwrap();
    assert!(!path.exists() && !target.exists());
}

#[test]
fn board_failure_keeps_card_evidence() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let path = run(&state, OLD, Some(457), "test");
    let board = fake_board(|_| Err(io::Error::other("fake timeout")));
    let Err(error) = collect(&state, &board, &References::default(), true) else {
        panic!("board failure must return infra");
    };
    assert_eq!(error.code, 4);
    assert!(path.exists());
    assert!(done_lines(&state).is_empty());
}

fn toolchain(state: &State) -> PathBuf {
    let target = state
        .path("toolchain/dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd")
        .unwrap();
    fs::create_dir_all(&target).unwrap();
    let mut event = Event::path(
        "toolchain",
        "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd",
        &target,
    );
    event.owner = Some("fixture".into());
    state.ledger().unwrap().record(&mut event, Op::Created).unwrap();
    target
}

#[test]
fn legacy_toolchain_without_provenance_is_kept_and_needs_attention() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let digest = "d".repeat(64);
    let path = state.path(format!("toolchain/{digest}")).unwrap();
    fs::create_dir_all(&path).unwrap();
    state
        .ledger()
        .unwrap()
        .record(&mut Event::path("toolchain", &digest, &path), Op::Created)
        .unwrap();

    let refs = References {
        toolchains: Some(BTreeSet::new()),
        ..References::default()
    };
    assert!(collect(&state, &board("done"), &refs, true).unwrap().is_empty());
    assert!(path.exists());
    assert!(job::status(&state).unwrap().attention.iter().any(|entry| {
        entry.kind == "toolchain" && entry.id == digest && entry.reason == "missing import provenance"
    }));
}

#[test]
fn skipped_toolchain_is_never_journaled_or_recovered_away() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let path = toolchain(&state);
    let lock = state.try_toolchain_lock().unwrap().unwrap();
    let refs = References {
        toolchains: Some(BTreeSet::new()),
        ..References::default()
    };
    collect(&state, &board("done"), &refs, true).unwrap();
    drop(lock);
    assert!(
        state
            .ledger_snapshot()
            .unwrap()
            .iter()
            .all(|entry| entry.op != Op::Removing)
    );
    drop(state.scheduler().unwrap());
    assert!(path.exists());
}

fn wip_ref(state: &State) -> Event {
    let reference = format!("refs/wip/457-1/{TREE}");
    let mut entry = Event::path("wip-ref", &reference, Path::new(""));
    entry.path = None;
    entry.git_ref = Some(reference);
    state.ledger().unwrap().record(&mut entry, Op::Created).unwrap();
    entry
}

#[test]
fn new_job_pins_wip_ref_after_local_plan() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let entry = wip_ref(&state);
    let (_, mut planned) = plan(
        &state,
        &mut Inventory::read(&state).unwrap(),
        &[],
        &References::default(),
        &mut ArtifactChecks::default(),
    )
    .unwrap();
    assert_eq!(planned.len(), 1);
    let spec = Pending::from(&job::tests::spec(NEW));
    state
        .json(
            format!("jobs/{NEW}/job.json"),
            &serde_json::json!({
                "state": "admitted", "spec": spec, "resources": [],
            }),
        )
        .unwrap();
    finish_refs(&state, &mut planned).unwrap();
    assert_eq!(state.ledger().unwrap().current(&entry).unwrap().op, Op::Created);
}

#[test]
fn base_tree_pins_wip_ref_for_queued_and_newly_open_jobs() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let entry = wip_ref(&state);
    let refs = References::default();
    let (_, mut planned) = plan(
        &state,
        &mut Inventory::read(&state).unwrap(),
        &[],
        &refs,
        &mut ArtifactChecks::default(),
    )
    .unwrap();
    assert_eq!(planned.len(), 1);
    let mut spec = Pending::from(&job::tests::spec(NEW));
    spec.inputs.tree = "b".repeat(40);
    spec.inputs.base_tree = Some(TREE.into());
    let queue_path = format!("state/queue/{NEW}.json");
    state.json(&queue_path, &spec).unwrap();
    assert!(collect(&state, &board("done"), &refs, false).unwrap().is_empty());

    state.remove(queue_path).unwrap();
    state
        .json(
            format!("jobs/{NEW}/job.json"),
            &serde_json::json!({"state": "admitted", "spec": spec, "resources": []}),
        )
        .unwrap();
    finish_refs(&state, &mut planned).unwrap();
    assert_eq!(state.ledger().unwrap().current(&entry).unwrap().op, Op::Created);
}

#[test]
fn base_tree_of_kept_run_pins_wip_ref_in_both_plans() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let entry = wip_ref(&state);
    let path = run(&state, OLD, Some(457), "test").join("result.json");
    let mut result = read_json::<Document>(&path).unwrap().unwrap();
    result.inputs.tree = "b".repeat(40);
    result.inputs.base_tree = Some(TREE.into());
    state.write(path, &result.encode().unwrap()).unwrap();

    for apply in [false, true] {
        assert!(
            collect(&state, &board("review"), &References::default(), apply)
                .unwrap()
                .is_empty()
        );
        assert_eq!(state.ledger().unwrap().current(&entry).unwrap().op, Op::Created);
    }
}

#[test]
fn toolchain_mount_preflight_runs_before_removal_journal() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let path = toolchain(&state);
    let nested = path.join("nested");
    fs::create_dir(&nested).unwrap();
    fs::write(nested.join("keep"), b"keep").unwrap();
    let refs = References {
        toolchains: Some(BTreeSet::new()),
        ..References::default()
    };

    crate::state::TEST_FOREIGN_DEVICE.with(|device| device.replace(Some(nested.clone())));
    let result = collect(&state, &board("done"), &refs, true);
    crate::state::TEST_FOREIGN_DEVICE.with(|device| device.replace(None));
    assert!(
        state
            .ledger_snapshot()
            .unwrap()
            .iter()
            .all(|entry| entry.op != Op::Removing),
        "toolchain removal was journaled despite the mount"
    );
    assert_eq!(result.err().expect("mount must block removal").code, 4);
    assert_eq!(fs::read(nested.join("keep")).unwrap(), b"keep");
    assert!(!toolchain_removed_path(&state, &path).unwrap().exists());
    collect(&state, &board("done"), &refs, true).unwrap();
    assert!(!path.exists());
}

#[test]
fn new_job_pins_toolchain_after_local_plan() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let target = toolchain(&state);
    let refs = References {
        toolchains: Some(BTreeSet::new()),
        ..References::default()
    };
    let (_, mut planned) = plan(
        &state,
        &mut Inventory::read(&state).unwrap(),
        &[],
        &refs,
        &mut ArtifactChecks::default(),
    )
    .unwrap();
    assert_eq!(planned.len(), 1);
    let mut spec = Pending::from(&job::tests::spec(NEW));
    spec.inputs.toolchain = "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd".into();
    state
        .json(
            format!("jobs/{NEW}/job.json"),
            &serde_json::json!({
                "state": "admitted", "spec": spec, "resources": [],
            }),
        )
        .unwrap();
    finish_toolchains(&state, &mut planned).unwrap();
    assert!(target.exists());
    assert_eq!(planned[0].entry.op, Op::Created);
}

#[test]
fn keeps_shared_objects_and_unledgered_paths() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let old = run(&state, OLD, Some(457), "test");
    let new = run(&state, NEW, None, "test");
    let neighbor = state.path("runs/unledgered").unwrap();
    fs::create_dir(&neighbor).unwrap();
    let artifact = state
        .path("artifacts/bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb")
        .unwrap();
    fs::create_dir_all(&artifact).unwrap();
    state
        .ledger()
        .unwrap()
        .record(
            &mut Event::path(
                "artifact",
                "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",
                &artifact,
            ),
            Op::Created,
        )
        .unwrap();
    let refs = References {
        posted: BTreeMap::from([(NEW.into(), BTreeSet::from([458]))]),
        objects: Some(Objects {
            artifacts_by_run: BTreeMap::from([
                (
                    OLD.into(),
                    BTreeSet::from(["bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb".into()]),
                ),
                (
                    NEW.into(),
                    BTreeSet::from(["bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb".into()]),
                ),
            ]),
            ..Objects::default()
        }),
        ..References::default()
    };
    let read = fake_board(|card| Ok(if card == 457 { "done" } else { "in_progress" }.into()));
    collect(&state, &read, &refs, true).unwrap();
    assert!(!old.exists());
    assert!(new.exists() && artifact.exists() && neighbor.exists());
}

#[test]
fn gc_crash_worker() {
    let Some(root) = std::env::var_os("ROUNDS_GC_TEST_ROOT") else {
        return;
    };
    let step = std::env::var("ROUNDS_TEST_CHECKPOINT").unwrap();
    let checkpoint = step.clone();
    job::CHECKPOINT_HOOK.replace(Some((
        step,
        Box::new(move || {
            let mut stdout = io::stdout().lock();
            writeln!(stdout, "\ncheckpoint:{checkpoint}").unwrap();
            stdout.flush().unwrap();
            drop(stdout);
            // The parent keeps the pipe open until it has killed the worker.
            let _ = io::stdin().read(&mut [0]).unwrap();
        }),
    )));
    let state = State::open(Path::new(&root)).unwrap();
    let refs = References {
        toolchains: Some(BTreeSet::new()),
        ..References::default()
    };
    collect(&state, &board("done"), &refs, true).unwrap();
}

#[test]
fn killed_apply_recovers_each_durable_local_step() {
    for step in [
        "gc-board-read",
        "gc-recovered",
        "gc-planned",
        "gc-card-cache",
        "gc-card-done",
        "gc-removing",
        "gc-unlinked",
        "gc-removed",
        "gc-scheduler-released",
        "gc-toolchain-removing",
        "gc-toolchain-renamed",
        "gc-toolchain-unlinked",
        "gc-toolchain-removed",
        "gc-ref-removing",
        "gc-ref-unlinked",
        "gc-ref-removed",
        "gc-mirror-maintained",
    ] {
        let fixture = Fixture::new();
        let state = fixture.state();
        let path = run(&state, OLD, Some(457), "test");
        let toolchain_path = toolchain(&state);
        wip_ref(&state);
        let mut child = Command::new(std::env::current_exe().unwrap())
            .args(["--exact", "gc::tests::gc_crash_worker", "--nocapture"])
            .env("ROUNDS_GC_TEST_ROOT", &fixture.0)
            .env("ROUNDS_TEST_CHECKPOINT", step)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .spawn()
            .unwrap();
        let checkpoint = BufReader::new(child.stdout.take().unwrap())
            .lines()
            .find_map(|line| match line {
                Ok(line) if !line.starts_with("checkpoint:") => None,
                result => Some(result),
            });
        child.kill().unwrap();
        child.wait().unwrap();
        assert_eq!(
            checkpoint
                .unwrap_or_else(|| panic!("worker exited before {step}"))
                .unwrap(),
            format!("checkpoint:{step}")
        );
        if !step.starts_with("gc-toolchain-") && !step.starts_with("gc-ref-") {
            drop(state.scheduler().unwrap());
        }
        let refs = References {
            toolchains: Some(BTreeSet::new()),
            ..References::default()
        };
        collect(&state, &board("done"), &refs, true).unwrap();
        assert!(!path.exists() && !toolchain_path.exists(), "{step}");
        assert_eq!(
            state
                .ledger_snapshot()
                .unwrap()
                .iter()
                .filter(|e| e.kind == "wip-ref" && e.op == Op::Removed)
                .count(),
            1
        );
        assert_eq!(done_lines(&state).len(), 1, "{step}");
        assert_eq!(
            state
                .ledger_snapshot()
                .unwrap()
                .iter()
                .filter(|e| e.kind == "run" && e.op == Op::Removed)
                .count(),
            1
        );
    }
}

#[test]
fn kept_dead_job_holds_its_run_and_toolchain_after_done() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let evidence = run(&state, OLD, Some(457), "test");
    let target = toolchain(&state);
    let mut spec = Pending::from(&job::tests::spec(OLD));
    spec.inputs.toolchain = "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd".into();
    let job_path = state.path(format!("jobs/{OLD}")).unwrap();
    fs::create_dir_all(&job_path).unwrap();
    let archived = evidence.join("logs/job.json");
    state
        .json(
            &archived,
            &serde_json::json!({
                "state": "done:infra", "spec": spec, "resources": [],
            }),
        )
        .unwrap();
    let mut event = Event::path("job", OLD, &job_path);
    event.keep = Some(true);
    event.detail = Some(job::WineStopDetail {
        reason: "wine-stop".into(),
        cause: "server-alive".into(),
        digest: "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd".into(),
        processes: Vec::new(),
        message: "fixture".into(),
        retries: 0,
    });
    state.ledger().unwrap().record(&mut event, Op::Failed).unwrap();
    let refs = References {
        toolchains: Some(BTreeSet::new()),
        ..References::default()
    };
    collect(&state, &board("done"), &refs, true).unwrap();
    assert!(archived.exists(), "a kept job lost its archived job record");
    assert!(target.exists(), "a kept job lost its toolchain");
}

#[test]
fn legacy_done_line_covers_no_run_until_refreshed() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let path = run(&state, OLD, Some(457), "test");
    let mut event = Event::path("card", "457", Path::new(""));
    event.path = None;
    event.card = Some(457);
    event.ts = crate::state::utc_now();
    state.ledger().unwrap().record(&mut event, Op::CardDone).unwrap();

    collect(&state, &board("in_progress"), &References::default(), true).unwrap();
    assert!(path.exists());
    collect(&state, &board("done"), &References::default(), true).unwrap();
    assert!(!path.exists());
    let lines = done_lines(&state);
    assert_eq!(lines.len(), 2);
    assert!(lines[1].boundary > 0);
}

#[test]
fn lower_later_done_line_does_not_reduce_boundary() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let path = run(&state, OLD, Some(457), "test");
    let high = state.ledger_snapshot().unwrap().last().unwrap().seq;
    for boundary in [high, 0] {
        let mut event = Event::path("card", "457", Path::new(""));
        event.path = None;
        event.card = Some(457);
        event.boundary = boundary;
        state.ledger().unwrap().record(&mut event, Op::CardDone).unwrap();
    }
    collect(&state, &board("in_progress"), &References::default(), true).unwrap();
    assert!(!path.exists());
}

#[test]
fn artifact_is_kept_by_lock_or_job_record() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let path = state
        .path("artifacts/cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc")
        .unwrap();
    fs::create_dir_all(&path).unwrap();
    state
        .ledger()
        .unwrap()
        .record(
            &mut Event::path(
                "artifact",
                "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc",
                &path,
            ),
            Op::Created,
        )
        .unwrap();
    let refs = References {
        objects: Some(Objects::default()),
        ..References::default()
    };
    let lock = state
        .lock(
            "artifact-cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc",
            Duration::ZERO,
        )
        .unwrap();
    collect(&state, &board("done"), &refs, true).unwrap();
    assert!(path.exists());
    drop(lock);

    // Keep recovery from interpreting this producer's directory as a dead job.
    let job_lock = state
        .lock_path(&state.path(format!("jobs/{NEW}/job.lock")).unwrap(), Duration::ZERO)
        .unwrap();
    state
        .json(
            format!("jobs/{NEW}/job.json"),
            &serde_json::json!({"artifact_keys": ["cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc"]}),
        )
        .unwrap();
    collect(&state, &board("done"), &refs, true).unwrap();
    assert!(path.exists());
    drop(job_lock);
    state.remove(format!("jobs/{NEW}")).unwrap();
    collect(&state, &board("done"), &refs, true).unwrap();
    assert!(!path.exists());
}

fn git(mirror: &Path, args: &[&str]) -> String {
    let output = Command::new("/usr/bin/git")
        .current_dir(mirror)
        .args(["-c", "user.name=GC fixture", "-c", "user.email=gc@example.invalid"])
        .args(args)
        .output()
        .unwrap();
    assert!(output.status.success(), "{:?}", output);
    String::from_utf8(output.stdout).unwrap().trim().into()
}

#[test]
fn moving_main_during_board_read_defers_build_removal() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let mirror = state.path("mirror/vgpu-drivers.git").unwrap();
    fs::create_dir_all(&mirror).unwrap();
    git(&mirror, &["init", "--bare", "--initial-branch=main"]);
    let tree = git(&mirror, &["mktree"]);
    let before = git(&mirror, &["commit-tree", &tree, "-m", "before"]);
    let after = git(&mirror, &["commit-tree", &tree, "-m", "after"]);
    git(&mirror, &["update-ref", "refs/heads/main", &before]);
    let path = run(&state, BUILD_OLD, Some(457), "build");
    let board = fake_board(|_| {
        git(&mirror, &["update-ref", "refs/heads/main", &after]);
        Ok("done".into())
    });
    let report = collect_report(&state, &board, &References::default(), None, true).unwrap();
    assert!(path.exists());
    let moved = report.main_moved.unwrap();
    assert_eq!(moved.before, before);
    assert_eq!(moved.after.as_deref(), Some(after.as_str()));
}

#[test]
fn host_runner_input_retention_counts_only_pending_builds() {
    let fixture = Fixture::new();
    let root = fixture.0.join("tmp");
    let input = root.join("inputs/runner/tool-1/rounds-runner.exe");
    fs::create_dir_all(input.parent().unwrap()).unwrap();
    fs::write(&input, b"runner").unwrap();
    let ledger = root.join("ledger.jsonl");
    let entries = [
        serde_json::json!({"seq": 1, "id": "custody/rounds", "kind": "custody", "op": "created"}),
        serde_json::json!({"seq": 2, "id": "input/runner/tool-1", "kind": "input", "op": "created", "paths": [input]}),
        serde_json::json!({"seq": 3, "id": "build/b0004", "kind": "build", "op": "created", "runner_input": "input/runner/tool-1"}),
    ];
    let mut content = entries.iter().map(|event| format!("{event}\n")).collect::<String>();
    fs::write(&ledger, &content).unwrap();
    assert!(crate::host::plan_runner_inputs(&root).unwrap().is_empty());
    assert!(!root.join("ledger.lock").exists());
    assert!(crate::host::gc_runner_inputs(&root).unwrap().is_empty());
    assert!(input.exists());
    content.push_str("{\"seq\":4,\"id\":\"build/b0004\",\"kind\":\"build\",\"op\":\"failed\",\"keep\":false}\n");
    let snapshot = root.join("bases/b0003/snapshots/keep");
    fs::create_dir_all(&snapshot).unwrap();
    content.push_str(&format!(
        "{}\n",
        serde_json::json!({
            "seq": 5, "id": "snapshot/keep", "kind": "snapshot", "op": "created", "paths": [snapshot],
        })
    ));
    fs::write(&ledger, &content).unwrap();
    assert_eq!(crate::host::plan_runner_inputs(&root).unwrap(), ["input/runner/tool-1"]);
    assert_eq!(fs::read_to_string(&ledger).unwrap(), content);
    assert!(input.exists());
    assert_eq!(crate::host::gc_runner_inputs(&root).unwrap(), ["input/runner/tool-1"]);
    assert!(!root.join("inputs").exists());
    assert!(snapshot.exists());
    let latest = crate::host::ledger(&fs::read_to_string(ledger).unwrap()).unwrap();
    assert_eq!(latest["input/runner/tool-1"]["op"], "removed");
    assert_eq!(latest["input/runner/tool-1"]["seq"], 7);
    assert!(crate::host::gc_runner_inputs(&root).unwrap().is_empty());
}

fn completed_post() -> PostRecord {
    let mut post = PostRecord::pending(&job::tests::spec(OLD), 457, b"");
    post.attempts = 1;
    post.comment = crate::board::PostState::Done;
    post.attachment = crate::board::PostState::Done;
    post
}

#[test]
fn pending_post_keeps_done_card_result_until_delivery_or_expiry() {
    use crate::board::PostState;

    for expires in [false, true] {
        let fixture = Fixture::new();
        let state = fixture.state();
        let result = run(&state, OLD, None, "test").join("result.json");
        let bytes = fs::read(&result).unwrap();
        let mut post = PostRecord::pending(&job::tests::spec(OLD), 457, &bytes);
        let path = format!("state/posts/{OLD}.json");
        let collect = |apply| super::collect(&state, &board("done"), &References::default(), apply).unwrap();

        state.json(&path, &post).unwrap();
        assert!(collect(false).is_empty());
        assert!(collect(true).is_empty());
        assert_eq!(fs::read(&result).unwrap(), bytes);

        post.save_first_attempt(&state).unwrap();
        post.attempts = 1;
        post.comment = PostState::Done;
        post.attachment = PostState::Started;
        state.json(&path, &post).unwrap();
        assert!(collect(true).is_empty());
        assert_eq!(fs::read(&result).unwrap(), bytes);

        if expires {
            let aged = SystemTime::now() - Duration::from_secs(25 * 60 * 60);
            state
                .write(
                    format!("state/posts/{OLD}.first-attempt"),
                    crate::state::utc_at(aged).as_bytes(),
                )
                .unwrap();
        } else {
            post.attachment = PostState::Done;
            state.json(&path, &post).unwrap();
        }
        assert_eq!(collect(false).len(), 1);
        assert_eq!(collect(true).len(), 1);
        assert!(!result.exists());
    }
}

#[test]
fn post_record_holds_a_cardless_run() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let path = run(&state, OLD, None, "test");
    state
        .json(format!("state/posts/{OLD}.json"), &completed_post())
        .unwrap();
    collect(&state, &board("in_progress"), &References::default(), true).unwrap();
    assert!(path.exists());
    collect(&state, &board("done"), &References::default(), true).unwrap();
    assert!(!path.exists());
}

#[test]
fn managed_mirror_deletes_only_ledgered_wip_refs() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let mirror = state.path("mirror/vgpu-drivers.git").unwrap();
    fs::create_dir_all(&mirror).unwrap();
    git(&mirror, &["init", "--bare", "--initial-branch=main"]);
    let tree = git(&mirror, &["mktree"]);
    let commit = git(&mirror, &["commit-tree", &tree, "-m", "main"]);
    let wip = format!("refs/wip/457-1/{tree}");
    let other = format!("refs/wip/457-2/{tree}");
    git(&mirror, &["update-ref", "refs/heads/main", &commit]);
    git(&mirror, &["update-ref", &wip, &commit]);
    git(&mirror, &["update-ref", &other, &commit]);
    let mut entry = Event::path("wip-ref", &wip, Path::new(""));
    entry.path = None;
    entry.git_ref = Some(wip.clone());
    state.ledger().unwrap().record(&mut entry, Op::Created).unwrap();
    state
        .ledger()
        .unwrap()
        .record(&mut Event::path("mirror", "vgpu-drivers", &mirror), Op::Created)
        .unwrap();
    collect(&state, &board("done"), &References::default(), true).unwrap();
    let refs = git(&mirror, &["for-each-ref", "--format=%(refname)"]);
    assert!(!refs.lines().any(|reference| reference == wip));
    assert!(refs.lines().any(|reference| reference == other));
    assert!(refs.lines().any(|reference| reference == "refs/heads/main"));
}

const ARTIFACT_KEY: &str = "eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee";
fn artifact(state: &State, id: &str, path: &str) -> PathBuf {
    let target = state.path(path).unwrap();
    fs::create_dir_all(&target).unwrap();
    fs::write(target.join("payload"), b"payload").unwrap();
    state
        .ledger()
        .unwrap()
        .record(&mut Event::path("artifact", id, &target), Op::Created)
        .unwrap();
    target
}

#[test]
fn artifact_entry_pointing_at_a_run_is_refused() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let evidence = run(&state, OLD, Some(457), "test");
    // A ledger artifact entry whose path is a kept run directory.
    state
        .ledger()
        .unwrap()
        .record(&mut Event::path("artifact", ARTIFACT_KEY, &evidence), Op::Created)
        .unwrap();
    let refs = References {
        objects: Some(Objects::default()),
        ..References::default()
    };
    let _ = collect(&state, &board("in_progress"), &refs, true);
    assert!(
        evidence.join("result.json").exists(),
        "artifact entry removed a run directory"
    );
}

#[test]
fn artifact_named_references_cannot_remove_captures() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let capture = state
        .path("artifacts/references/ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff")
        .unwrap();
    fs::create_dir_all(&capture).unwrap();
    fs::write(capture.join("capture.json"), b"{}").unwrap();
    let mut entry = Event::path(
        "reference",
        "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff",
        &capture,
    );
    entry.card = Some(457);
    state.ledger().unwrap().record(&mut entry, Op::Created).unwrap();
    let _ = artifact(&state, "references", "artifacts/references");
    let refs = References {
        objects: Some(Objects::default()),
        ..References::default()
    };
    let error = collect(&state, &board("in_progress"), &refs, true).err().unwrap();
    assert!(error.reason.contains("references"));
    assert!(
        capture.join("capture.json").exists(),
        "an artifact keyed 'references' removed every capture held by an open card"
    );
    let mut entry = Event::path("artifact", "references", &state.path("artifacts/references").unwrap());
    state.ledger().unwrap().record(&mut entry, Op::Removing).unwrap();
    assert!(state.scheduler().is_err(), "recovery must reject the same reserved ID");
    assert!(capture.join("capture.json").exists());
}

#[test]
fn live_job_without_artifact_keys_holds_every_artifact() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let path = artifact(&state, ARTIFACT_KEY, &format!("artifacts/{ARTIFACT_KEY}"));
    let _job_lock = state
        .lock_path(&state.path(format!("jobs/{NEW}/job.lock")).unwrap(), Duration::ZERO)
        .unwrap();
    let spec = Pending::from(&job::tests::spec(NEW));
    // job.json as written before artifact_keys existed (16.10: absent means unknown).
    state
        .json(
            format!("jobs/{NEW}/job.json"),
            &serde_json::json!({"state": "running:build", "spec": spec, "resources": []}),
        )
        .unwrap();
    let job_path = state.path(format!("jobs/{NEW}/job.json")).unwrap();
    let record = read_json::<JobRecord>(&job_path).unwrap().unwrap();
    state.json(&job_path, &record).unwrap();
    assert!(
        read_json::<serde_json::Value>(&job_path)
            .unwrap()
            .unwrap()
            .get("artifact_keys")
            .is_none()
    );
    let refs = References {
        objects: Some(Objects::default()),
        ..References::default()
    };
    collect(&state, &board("done"), &refs, true).unwrap();
    assert!(
        path.exists(),
        "16.10: job.json without artifact_keys must keep every artifact while the job is live"
    );
    let mut record = record;
    record.artifact_keys = Some(Vec::new());
    state.json(&job_path, &record).unwrap();
    collect(&state, &board("done"), &refs, true).unwrap();
    assert!(!path.exists(), "an explicitly empty inventory permits collection");
}

#[test]
fn unreadable_job_record_holds_artifacts() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let path = artifact(&state, ARTIFACT_KEY, &format!("artifacts/{ARTIFACT_KEY}"));
    let _job_lock = state
        .lock_path(&state.path(format!("jobs/{NEW}/job.lock")).unwrap(), Duration::ZERO)
        .unwrap();
    let refs = References {
        objects: Some(Objects::default()),
        ..References::default()
    };
    // job directory exists, job.json not yet written.
    collect(&state, &board("done"), &refs, true).unwrap();
    assert!(path.exists(), "a live job without job.json must keep artifacts");
}

#[test]
fn in_flight_post_lock_keeps_cardless_run() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let path = run(&state, OLD, None, "test");
    let _post = state.lock(&format!("post-{OLD}"), Duration::ZERO).unwrap();
    collect(&state, &board("done"), &References::default(), true).unwrap();
    assert!(path.exists(), "run removed while its post was in flight");
}

#[test]
fn recovery_completes_renamed_toolchain_only() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let target = toolchain(&state);
    let other = state.path("toolchain/other").unwrap();
    fs::create_dir_all(&other).unwrap();
    fs::write(other.join("MANIFEST"), b"x").unwrap();
    let mut entry = state
        .ledger()
        .unwrap()
        .current(&Event::path(
            "toolchain",
            "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd",
            &target,
        ))
        .unwrap()
        .clone();
    state.ledger().unwrap().record(&mut entry, Op::Removing).unwrap();
    let renamed = toolchain_removed_path(&state, &target).unwrap();
    fs::rename(&target, &renamed).unwrap();
    drop(state.scheduler().unwrap());
    assert!(!renamed.exists(), "recovery left the renamed toolchain");
    assert!(!target.exists());
    assert!(other.join("MANIFEST").exists());
    assert_eq!(state.ledger().unwrap().current(&entry).unwrap().op, Op::Removed);
}

#[test]
fn mount_boundary_leaves_run_intact_and_retryable() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let path = run(&state, OLD, None, "test");
    let mount = path.join("nested");
    fs::create_dir(&mount).unwrap();
    fs::write(mount.join("keep"), b"keep").unwrap();
    crate::state::TEST_FOREIGN_DEVICE.with(|device| device.replace(Some(mount.clone())));
    let result = collect(&state, &board("done"), &References::default(), true);
    crate::state::TEST_FOREIGN_DEVICE.with(|device| device.replace(None));
    let err = result.err().expect("a foreign filesystem must block removal");
    assert_eq!(err.code, 4);
    assert!(err.reason.contains("unmount it before retrying"));
    assert!(path.join("result.json").exists());
    assert_eq!(fs::read(mount.join("keep")).unwrap(), b"keep");
    let event = Event::path("run", OLD, &path);
    assert_eq!(state.ledger().unwrap().current(&event).unwrap().op, Op::Created);
    collect(&state, &board("done"), &References::default(), true).unwrap();
    assert!(!path.exists());
}

#[test]
#[ignore = "requires unshare -rm and a private mount namespace"]
fn bind_mount_inside_run_leaves_both_trees_intact() {
    // The test launcher records its namespace before calling unshare -rm.
    let outer_namespace = std::env::var_os("ROUNDS_TEST_OUTER_MNT_NS")
        .expect("record the outer mount namespace before running this test");
    assert_ne!(
        fs::read_link("/proc/self/ns/mnt").unwrap(),
        PathBuf::from(outer_namespace)
    );
    let fixture = Fixture::new();
    let state = fixture.state();
    let source = fixture.0.join("outside");
    fs::create_dir(&source).unwrap();
    fs::write(source.join("keep"), b"keep").unwrap();
    let path = run(&state, OLD, None, "test");
    let mount = path.join("nested");
    fs::create_dir(&mount).unwrap();
    assert!(
        Command::new("/usr/bin/mount")
            .arg("--bind")
            .arg(&source)
            .arg(&mount)
            .status()
            .unwrap()
            .success()
    );
    let result = collect(&state, &board("done"), &References::default(), true);
    assert!(Command::new("/usr/bin/umount").arg(&mount).status().unwrap().success());
    let error = result.err().expect("a same-device bind mount must block removal");
    assert_eq!(error.code, 4);
    assert!(error.reason.contains("unmount it before retrying"));
    assert_eq!(fs::read(source.join("keep")).unwrap(), b"keep");
    assert!(path.join("result.json").exists());
    collect(&state, &board("done"), &References::default(), true).unwrap();
    assert!(!path.exists());
}

#[test]
fn recovery_refuses_journaled_removal_through_a_mount() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let path = run(&state, OLD, None, "test");
    let mut event = Event::path("run", OLD, &path);
    state.ledger().unwrap().record(&mut event, Op::Removing).unwrap();
    crate::state::TEST_FOREIGN_DEVICE.with(|device| device.replace(Some(path.clone())));
    let recovery = state.scheduler();
    crate::state::TEST_FOREIGN_DEVICE.with(|device| device.replace(None));

    assert_eq!(
        recovery.err().expect("recovery must refuse the mount").kind(),
        io::ErrorKind::CrossesDevices
    );
    assert!(path.join("result.json").exists());
    drop(state.scheduler().unwrap());
    assert!(!path.exists());
    assert_eq!(state.ledger().unwrap().current(&event).unwrap().op, Op::Removed);
}

#[test]
fn recovery_rejects_malformed_wip_ref_removing_line() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let mut event = Event::path("wip-ref", "refs/heads/main", Path::new(""));
    event.path = None;
    event.git_ref = Some("refs/heads/main".into());
    state.ledger().unwrap().record(&mut event, Op::Removing).unwrap();
    let error = state.scheduler().err().expect("recovery must reject a non-WIP ref");
    assert!(error.to_string().contains("WIP"));
    assert_eq!(state.ledger().unwrap().current(&event).unwrap().op, Op::Removing);
}

#[test]
fn dry_run_omits_held_artifact() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let path = artifact(&state, ARTIFACT_KEY, &format!("artifacts/{ARTIFACT_KEY}"));
    let refs = References {
        objects: Some(Objects::default()),
        ..References::default()
    };
    let job_path = state.path(format!("jobs/{NEW}/job.json")).unwrap();
    let spec = Pending::from(&job::tests::spec(NEW));
    state
        .json(
            &job_path,
            &serde_json::json!({
                "state": "running:build",
                "spec": spec,
                "resources": [],
                "artifact_keys": [ARTIFACT_KEY],
            }),
        )
        .unwrap();
    assert!(collect(&state, &board("done"), &refs, false).unwrap().is_empty());
    let mut record = read_json::<JobRecord>(&job_path).unwrap().unwrap();
    record.artifact_keys = Some(Vec::new());
    state.json(&job_path, &record).unwrap();
    assert_eq!(collect(&state, &board("done"), &refs, false).unwrap().len(), 1);
    assert!(path.exists());
}

#[test]
fn queue_created_job_holds_every_artifact_until_it_ends() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let path = artifact(&state, ARTIFACT_KEY, &format!("artifacts/{ARTIFACT_KEY}"));
    let refs = References {
        objects: Some(Objects::default()),
        ..References::default()
    };
    let scheduler = state.scheduler().unwrap();
    let job = scheduler.create_admitted(job::tests::spec(NEW)).unwrap();
    drop(scheduler);
    collect(&state, &board("done"), &refs, true).unwrap();
    assert!(
        path.exists(),
        "an admitted job with unknown keys must hold the artifact"
    );
    job.finish(crate::result::Status::Pass, "completed").unwrap();
    collect(&state, &board("done"), &refs, true).unwrap();
    assert!(!path.exists());
}

#[test]
fn queue_and_posted_results_hold_distinct_cardless_runs() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let gate = "gate-20261204T033000Z-00000001";
    let queue_run = run(&state, gate, None, "gate");
    let posted_run = run(&state, OLD, None, "test");
    let review_gate = "gate-20261204T033000Z-00000002";
    let reviewed = run(&state, review_gate, None, "gate");
    let reference = "refs/queue/457/1";
    state
        .json(
            "state/queue-refs/457/1.json",
            &serde_json::json!({
                "schema": "rounds.queue-ref/1", "ref": reference, "card": 457, "n": 1,
                "commit": TREE, "tree": TREE, "base_commit": TREE, "submitter": "test",
                "state": "gated", "state_reason": null, "gate_job": gate, "reviews": [],
                "native_jobs": [], "merge_job": null,
            }),
        )
        .unwrap();
    state
        .json(
            format!("state/reviews/{TREE}/1.json"),
            &serde_json::json!({
                "schema": "rounds.review/1", "review_id": format!("{TREE}/1"), "tree": TREE,
                "ref": reference, "commit": TREE, "patch_id": TREE, "verdict": "accepted",
                "reviewer": {"role": "reviewer", "agent": "independent"}, "submitter": "test",
                "findings_sha256": "a".repeat(64), "findings": "accepted", "gate_job": review_gate,
                "native_jobs": [], "created_utc": "2026-12-04T03:30:01Z", "carried_from": null,
            }),
        )
        .unwrap();
    let mut event = Event::path("queue-ref", reference, Path::new(""));
    event.path = None;
    event.git_ref = Some(reference.into());
    state.ledger().unwrap().record(&mut event, Op::Created).unwrap();
    state
        .json(format!("state/posts/{OLD}.json"), &completed_post())
        .unwrap();
    let config = fixture.0.join("absent.toml");
    let planned = collect_live(&state, &board("in_progress"), &config, false).unwrap();
    assert!(planned.removals.is_empty(), "queue or posted run lost its open card");
    let planned = collect_live(&state, &board("done"), &config, false).unwrap();
    assert_eq!(planned.removals.len(), 3);
    collect_live(&state, &board("done"), &config, true).unwrap();
    assert!(!queue_run.exists() && !posted_run.exists() && !reviewed.exists());
}

#[test]
fn live_work_inventory_requires_a_done_card_and_clean_owned_clone() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let source = fixture.0.join("src");
    git(&source, &["init", "-b", "main"]);
    git(&source, &["config", "user.email", "gc@example.invalid"]);
    git(&source, &["commit", "--allow-empty", "-m", "fixture"]);
    let caller = crate::result::Caller {
        role: crate::result::Role::Worker,
        agent: "test".into(),
        card: Some(457),
    };
    let clean = crate::work::start(&state, &caller, 457, None).unwrap().path;
    let dirty = crate::work::start(&state, &caller, 457, None).unwrap().path;
    fs::write(dirty.join("unsubmitted"), b"keep").unwrap();
    let config = fixture.0.join("absent.toml");
    assert!(
        collect_live(&state, &board("in_progress"), &config, false)
            .unwrap()
            .removals
            .is_empty()
    );
    let planned = collect_live(&state, &board("done"), &config, false).unwrap();
    assert_eq!(planned.removals.len(), 1);
    assert_eq!(planned.removals[0].entry.path.as_ref(), Some(&clean));
    let reservation = state.lock("work-457-1", Duration::ZERO).unwrap();
    assert!(
        collect_live(&state, &board("done"), &config, true)
            .unwrap()
            .removals
            .is_empty()
    );
    drop(reservation);
    collect_live(&state, &board("done"), &config, true).unwrap();
    assert!(!clean.exists());
    assert_eq!(fs::read(dirty.join("unsubmitted")).unwrap(), b"keep");
}

#[test]
fn live_job_inventory_holds_artifact_key_and_toolchain() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let mirror = state.path("mirror/vgpu-drivers.git").unwrap();
    fs::create_dir_all(&mirror).unwrap();
    git(&mirror, &["init", "--bare", "--initial-branch=main"]);
    let tree = git(&mirror, &["mktree"]);
    let commit = git(&mirror, &["commit-tree", &tree, "-m", "main"]);
    git(&mirror, &["update-ref", "refs/heads/main", &commit]);

    let artifact = artifact(&state, ARTIFACT_KEY, &format!("artifacts/{ARTIFACT_KEY}"));
    let toolchain = "b".repeat(64);
    state
        .json(
            artifact.join("manifest.json"),
            &serde_json::json!({
                "schema": "rounds.artifact/1", "key": ARTIFACT_KEY, "tree": "d".repeat(40),
                "toolchain": "e".repeat(64),
            }),
        )
        .unwrap();
    let tool_path = state.path(format!("toolchain/{toolchain}")).unwrap();
    fs::create_dir_all(&tool_path).unwrap();
    let mut event = Event::path("toolchain", &toolchain, &tool_path);
    event.owner = Some("fixture".into());
    state.ledger().unwrap().record(&mut event, Op::Created).unwrap();
    let config = fixture.0.join("config.toml");
    fs::write(
        &config,
        format!(
            "[toolchain]\ndriver = \"{}\"\nrust = \"rust-1.100.0\"\n",
            "a".repeat(64)
        ),
    )
    .unwrap();
    let job_path = state.path(format!("jobs/{NEW}")).unwrap();
    let job_lock = state.lock_path(&job_path.join("job.lock"), Duration::ZERO).unwrap();
    let spec = Pending::from(&job::tests::spec(NEW));
    assert_eq!(spec.inputs.toolchain, toolchain);
    state
        .json(
            job_path.join("job.json"),
            &serde_json::json!({
                "state": "running:build", "spec": spec, "resources": [], "artifact_keys": [ARTIFACT_KEY],
            }),
        )
        .unwrap();

    let read = fake_board(|_| panic!("fixture has no card links"));
    assert!(collect_live(&state, &read, &config, false).unwrap().removals.is_empty());
    assert!(collect_live(&state, &read, &config, true).unwrap().removals.is_empty());
    drop(job_lock);
    state.remove(job_path).unwrap();
    assert_eq!(collect_live(&state, &read, &config, true).unwrap().removals.len(), 2);
    assert!(!artifact.exists() && !tool_path.exists());
}

#[test]
#[cfg(target_os = "linux")]
fn live_result_bindings_hold_artifacts_and_captures_until_done() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let mirror = state.path("mirror/vgpu-drivers.git").unwrap();
    fs::create_dir_all(&mirror).unwrap();
    git(&mirror, &["init", "--bare", "--initial-branch=main"]);
    let tree = git(&mirror, &["mktree"]);
    let commit = git(&mirror, &["commit-tree", &tree, "-m", "main"]);
    git(&mirror, &["update-ref", "refs/heads/main", &commit]);

    let mut result = Document::decode(include_bytes!("../../../../tests/fixtures/results/run.json")).unwrap();
    result.caller.card = Some(457);
    let id = &result.job_id;
    let key = result.binding_block().unwrap().artifact_key;
    let run_path = state.path(format!("runs/{id}")).unwrap();
    state.json(run_path.join("result.json"), &result).unwrap();
    state
        .ledger()
        .unwrap()
        .record(&mut Event::path("run", id, &run_path), Op::Created)
        .unwrap();
    let artifact = artifact(&state, &key, &format!("artifacts/{key}"));
    state
        .json(
            artifact.join("manifest.json"),
            &serde_json::json!({
                "schema": "rounds.artifact/1", "key": key, "tree": result.inputs.tree,
                "toolchain": result.inputs.toolchain,
            }),
        )
        .unwrap();
    let capture = crate::reference_cache::publish(
        &state,
        &key,
        id,
        &crate::reference_cache::Capture {
            stdout: b"reference output".to_vec(),
            stderr: vec![],
            exit_code: 0,
        },
        None,
    )
    .unwrap();
    let capture = capture.files.parent().unwrap();
    let config = fixture.0.join("absent.toml");
    assert!(
        collect_live(&state, &board("in_progress"), &config, false)
            .unwrap()
            .removals
            .is_empty()
    );
    assert_eq!(
        collect_live(&state, &board("done"), &config, true)
            .unwrap()
            .removals
            .len(),
        3
    );
    assert!(!artifact.exists() && !capture.exists() && !run_path.exists());
}

#[test]
fn live_inventory_accepts_recovered_build_with_empty_result_block() {
    let fixture = Fixture::new();
    let state = fixture.state();
    let path = run(&state, BUILD_OLD, None, "build");
    let config = fixture.0.join("absent.toml");
    let read = fake_board(|_| panic!("fixture has no card links"));
    assert!(collect_live(&state, &read, &config, false).unwrap().removals.is_empty());
    assert!(path.exists());
}

#[test]
fn injected_inventory_keeps_snapshot_artifact_capture_and_toolchain() {
    let fixture = Fixture::new();
    let state = fixture.state();
    run(&state, OLD, Some(457), "test");

    let snapshot_artifact = artifact(&state, ARTIFACT_KEY, &format!("artifacts/{ARTIFACT_KEY}"));
    let capture_key = "d".repeat(64);
    let pinned_toolchain = "e".repeat(64);
    let orphan_key = "f".repeat(64);
    let capture = state.path(format!("artifacts/references/{capture_key}")).unwrap();
    let toolchain = state.path(format!("toolchain/{pinned_toolchain}")).unwrap();
    for (kind, key, path) in [
        ("reference", &capture_key, &capture),
        ("toolchain", &pinned_toolchain, &toolchain),
    ] {
        fs::create_dir_all(path).unwrap();
        let mut event = Event::path(kind, key, path);
        if kind == "toolchain" {
            event.owner = Some("fixture".into());
        }
        state.ledger().unwrap().record(&mut event, Op::Created).unwrap();
    }
    let orphan = artifact(&state, &orphan_key, &format!("artifacts/{orphan_key}"));
    let refs = References {
        objects: Some(Objects {
            artifacts_by_live_snapshot: BTreeSet::from([ARTIFACT_KEY.into()]),
            captures_by_run: BTreeMap::from([(OLD.into(), BTreeSet::from([capture_key]))]),
            ..Objects::default()
        }),
        toolchains: Some(BTreeSet::from([pinned_toolchain])),
        ..References::default()
    };

    let plan = collect(&state, &board("in_progress"), &refs, false).unwrap();
    assert_eq!(
        plan.iter().map(Removal::target).collect::<Vec<_>>(),
        [orphan.to_str().unwrap()]
    );
    collect(&state, &board("in_progress"), &refs, true).unwrap();
    assert!(!orphan.exists());
    assert!(snapshot_artifact.exists() && capture.exists() && toolchain.exists());
}
