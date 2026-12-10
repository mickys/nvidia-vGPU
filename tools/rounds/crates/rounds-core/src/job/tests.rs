use super::*;
use crate::result::{Caller, Inputs, Role, Timings, Tool};
use crate::state::utc_at;
use std::os::unix::fs::{FileTypeExt, PermissionsExt, symlink};
use std::sync::atomic::{AtomicU32, Ordering};
use std::time::SystemTime;

static FIXTURE_SEQUENCE: AtomicU32 = AtomicU32::new(0);

struct Fixture(PathBuf, String);

impl Fixture {
    fn new() -> Self {
        let n = FIXTURE_SEQUENCE.fetch_add(1, Ordering::Relaxed);
        let root = std::env::temp_dir().join(format!("rounds-job-test-{}-{n}", std::process::id()));
        fs::create_dir(&root).unwrap();
        fs::create_dir(root.join("tmp")).unwrap();
        fs::create_dir_all(root.join("src/.git")).unwrap();
        let pid = std::process::id();
        assert!(pid < 1 << 22 && n < 1 << 10);
        let suffix = (pid << 10) | n;
        Self(root, format!("test-20261203T125900Z-{suffix:08x}"))
    }
}

impl Drop for Fixture {
    fn drop(&mut self) {
        let cleanup = || -> io::Result<()> {
            let toolchains = self.0.join("tmp/toolchain");
            if let Ok(entries) = fs::read_dir(toolchains) {
                for entry in entries {
                    let root = entry?.path();
                    if root.is_dir() {
                        fs::set_permissions(&root, fs::Permissions::from_mode(0o700))?;
                        fs::set_permissions(root.join("bin"), fs::Permissions::from_mode(0o700))?;
                    }
                }
            }
            fs::remove_dir_all(&self.0)
        };
        let result = cleanup();
        if !std::thread::panicking() {
            result.unwrap();
        }
    }
}

pub(crate) fn spec(id: &str) -> Document {
    let planned = Bounds { cpus: 4, mem_gib: 8 };
    let (_, admission) = Measurement {
        cpu_percent: 5.0,
        cpus: 22,
        total_memory: 117 * GIB,
        available_memory: 110 * GIB,
        free_bytes: 110 * GIB,
    }
    .evaluate(planned, &[], 0);
    Document {
        schema: "rounds.result/1".into(),
        kind: "test".into(),
        job_id: id.into(),
        status: Status::Infra,
        exit_code: 4,
        summary: String::new(),
        created_utc: utc_now(),
        started_utc: utc_now(),
        finished_utc: String::new(),
        tool: Tool {
            tool_id: "dev".into(),
            commit: "a".repeat(40),
            binary_sha256: "b".repeat(64),
            rust_toolchain: "c".repeat(64),
        },
        caller: Caller {
            role: Role::Worker,
            agent: "test".into(),
            card: Some(457),
        },
        request: serde_json::json!({"tree": "main", "profile": "default"}),
        inputs: Inputs {
            tree: "a".repeat(40),
            commit: None,
            base_tree: None,
            profile: Some("default".into()),
            toolchain: "b".repeat(64),
        },
        admission,
        timings: Timings {
            total_ms: 0,
            steps: Vec::new(),
        },
        infra_events: Vec::new(),
        evidence: Vec::new(),
        binding: None,
        block: std::collections::BTreeMap::from([("test".into(), serde_json::json!({}))]),
    }
}

fn wait_for_job_unlock(state: &State, job_dir: &Path) {
    let path = job_dir.join("job.lock");
    let deadline = Instant::now() + Duration::from_secs(2);
    loop {
        match state.lock_existing_path(&path) {
            Ok(lock) => {
                // Release the flock even if a concurrent fork inherited this probe.
                drop(lock);
                return;
            }
            // A sibling test's fork may briefly retain the close-on-exec fd.
            Err(error) if error.kind() == io::ErrorKind::TimedOut && Instant::now() < deadline => {
                std::thread::sleep(Duration::from_millis(10));
            }
            Err(error) => panic!("waiting for {}: {error}", path.display()),
        }
    }
}

#[test]
fn rejects_output_escapes_and_repairs_torn_ledger_tail() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let within_state = state.tmp().join("state");
    symlink(within_state, state.tmp().join("state-alias")).unwrap();
    assert!(state.path("state-alias/ledger.jsonl").is_err());
    let outside = fixture.0.join("src");
    symlink(&outside, state.tmp().join("escape")).unwrap();
    for path in [
        Path::new("../src/file"),
        &outside.join("file"),
        Path::new("escape/file"),
    ] {
        assert!(state.write(path, b"wrong").is_err());
    }
    assert!(!outside.join("file").exists());
    let path = state.path("state/ledger.jsonl").unwrap();
    {
        let mut ledger = state.ledger().unwrap();
        let mut event = Event::path("cache", "first", &state.path("cache/first").unwrap());
        ledger.record(&mut event, Op::Intent).unwrap();
        let mut file = fs::OpenOptions::new().append(true).open(&path).unwrap();
        file.write_all(b"{\"seq\":2,\"ts\":").unwrap();
        file.sync_all().unwrap();
    }
    let mut ledger = state.ledger().unwrap();
    assert_eq!(ledger.events().len(), 1);
    let mut event = Event::path("cache", "second", &state.path("cache/second").unwrap());
    ledger.record(&mut event, Op::Intent).unwrap();
    let events = read_lines::<Event>(&path).unwrap();
    assert_eq!(events.iter().map(|e| e.seq).collect::<Vec<_>>(), [1, 2]);
}

#[test]
fn projected_admission_includes_recent_jobs_and_disk_floor() {
    let mut measured = Measurement {
        cpu_percent: 45.0,
        cpus: 10,
        total_memory: 100 * GIB,
        available_memory: 23 * GIB,
        free_bytes: 100 * GIB,
    };
    let planned = Bounds { cpus: 4, mem_gib: 8 };
    assert!(measured.evaluate(planned, &[], 0).0);
    let recent = [("recent".into(), Bounds { cpus: 1, mem_gib: 1 })];
    let (allowed, record) = measured.evaluate(planned, &recent, 0);
    assert!(!allowed);
    assert_eq!(record.recent_admitted, ["recent"]);
    measured.cpu_percent = 10.0;
    assert!(!measured.evaluate(planned, &recent, 0).0);
    measured.available_memory = 99 * GIB;
    measured.free_bytes -= 1;
    assert!(!measured.evaluate(planned, &[], 0).0);
}

#[test]
fn recovery_cleans_exact_intents_and_queue_mismatches() {
    let fixture = Fixture::new();
    let id = fixture.1.as_str();
    let state = State::open(&fixture.0).unwrap();
    let work = state.path("work/457-1").unwrap();
    let key = "a".repeat(64);
    let partial = state.path(format!("artifacts/{key}.partial.{id}")).unwrap();
    let partial_id = format!("{key}.{id}");
    let removing = state.path("work/457-2").unwrap();
    {
        let mut ledger = state.ledger().unwrap();
        for (kind, id, path, op) in [
            ("work", "457-1", &work, Op::Intent),
            ("work", "457-2", &removing, Op::Removing),
            ("artifact-partial", &partial_id, &partial, Op::Intent),
        ] {
            ledger.record(&mut Event::path(kind, id, path), op).unwrap();
            fs::create_dir_all(path).unwrap();
        }
    }
    fs::write(work.join("orphan.tmp.0.00000000"), b"orphan").unwrap();
    fs::write(work.join("preserve.tmp.0.0000000G"), b"keep").unwrap();
    let scheduler = state.scheduler().unwrap();
    assert!(work.is_dir());
    assert!(!removing.exists());
    assert!(!partial.exists());
    assert!(work.join("orphan.tmp.0.00000000").exists());
    assert!(work.join("preserve.tmp.0.0000000G").exists());
    assert_eq!(
        state
            .ledger()
            .unwrap()
            .events()
            .iter()
            .find(|e| e.op == Op::Failed)
            .unwrap()
            .keep,
        None
    );
    let job = scheduler.create_admitted(spec(id)).unwrap();
    state.write(format!("state/queue/{id}.json"), b"{}").unwrap();
    state.write("state/queue/waiting.json", b"{}").unwrap();
    drop(scheduler);
    drop(state.scheduler().unwrap());
    assert!(!state.path(format!("state/queue/{id}.json")).unwrap().exists());
    assert!(state.path("state/queue/waiting.json").unwrap().exists());
    job.finish(Status::Pass, "passed").unwrap();
    state.write(format!("state/queue/{id}.json"), b"{}").unwrap();
    drop(state.scheduler().unwrap());
    assert!(!state.path(format!("state/queue/{id}.json")).unwrap().exists());
}

const PUBLISH_KEY: &str = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";

#[test]
fn artifact_publish_child() {
    let Some(root) = std::env::var_os("ROUNDS_TEST_RECOVERY_ROOT") else {
        return;
    };
    let state = State::open(Path::new(&root)).unwrap();
    crate::build::reuse_or_build(&state, PUBLISH_KEY, "job", ("tree", Some("commit")), || {
        let scratch = state.path("fixture-artifact")?;
        fs::create_dir_all(scratch.join("package"))?;
        fs::write(scratch.join("manifest.json"), b"{}")?;
        fs::write(scratch.join("package/payload"), b"complete")?;
        Ok(scratch)
    })
    .unwrap();
}

#[test]
fn killed_publications_recover_at_each_rename_and_intent() {
    for stage in ["artifact-staged", "artifact-intent", "artifact-published"] {
        let fixture = Fixture::new();
        let state = State::open(&fixture.0).unwrap();
        let marker = state.path("checkpoint").unwrap();
        let mut child = checkpoint_child(&fixture, "artifact_publish_child", stage, &marker);
        wait_marker(&mut child, &marker, stage);
        child.0.kill().unwrap();
        child.0.wait().unwrap();

        let destination = state.path(format!("artifacts/{PUBLISH_KEY}")).unwrap();
        let partial = state.path(format!("artifacts/{PUBLISH_KEY}.partial.job")).unwrap();
        let artifact_event = Event::path("artifact", PUBLISH_KEY, &destination);
        let partial_event = Event::path("artifact-partial", &format!("{PUBLISH_KEY}.job"), &partial);
        for _ in 0..2 {
            assert!(state.scheduler().unwrap().recovery_errors.is_empty(), "{stage}");
        }
        let ledger = state.ledger().unwrap();
        assert_eq!(ledger.current(&partial_event).unwrap().op, Op::Failed, "{stage}");
        assert!(!partial.exists(), "{stage}");
        let expected = match stage {
            "artifact-staged" => None,
            "artifact-intent" => Some(Op::Failed),
            _ => Some(Op::Created),
        };
        assert_eq!(
            ledger.current(&artifact_event).map(|event| event.op),
            expected,
            "{stage}"
        );
        if expected == Some(Op::Created) {
            assert_eq!(fs::read(destination.join("package/payload")).unwrap(), b"complete");
            use crate::artifact::BuildProvenance;
            let provenance: BuildProvenance =
                serde_json::from_slice(&fs::read(destination.join(BuildProvenance::FILE)).unwrap()).unwrap();
            assert_eq!(provenance.tree, "tree");
            assert_eq!(provenance.commit.as_deref(), Some("commit"));
            assert_eq!(provenance.manifest_sha256, crate::sha256(b"{}".as_slice()).unwrap());
            for path in ["", "package", "package/payload", "manifest.json", BuildProvenance::FILE] {
                let path = destination.join(path);
                let metadata = fs::metadata(&path).unwrap();
                assert_eq!(metadata.permissions().mode() & 0o222, 0, "unsealed {}", path.display());
            }
            crate::toolchain::remove_import_partial(&state, &destination).unwrap();
        } else {
            assert!(!destination.exists(), "{stage}");
        }
    }
}

#[test]
fn killed_jobs_recover_at_transaction_boundaries() {
    for stage in [
        "intent",
        "mkdir",
        "locked",
        "atomic-before-rename",
        "atomic-after-rename",
        "admitted",
        "created",
        "running",
        "gate-spawned",
        "multi-member",
        "leader-exited",
        "marker-only",
        "step-recorded",
        "mid-step",
        "step-ended",
        "finishing",
        "end-1-wait",
        "end-1-checked",
        "done",
        "run-intent",
        "steps-archived",
        "job-archived",
        "wine-stopped",
        "scratch-removed",
        "result-published",
        "result",
        "end-5-wait",
        "end-5-locked",
        "removing",
        "job-removed",
    ] {
        let fixture = Fixture::new();
        let id = fixture.1.as_str();
        let state = State::open(&fixture.0).unwrap();
        let marker = state.path("checkpoint").unwrap();
        let _guard = MarkerCleanup(format!("{id}:0"));
        let _finish_guard = MarkerCleanup(format!("{id}:1"));
        let mut child = checkpoint_child(&fixture, "job_child", stage, &marker);
        wait_marker(&mut child, &marker, stage);
        let paths = JobPaths::new(&state, id).unwrap();
        if stage == "job-archived" {
            assert!(paths.log.join("steps.jsonl").is_file(), "job archived before steps");
        }
        if stage == "steps-archived" {
            assert!(paths.job.join("job.json").is_file(), "job archived before steps");
        }
        let steps = steps_for(&paths).unwrap();
        let group = steps.last().and_then(|step| {
            step.process.as_ref().map(|process| process.pgid).or_else(|| {
                step.marker
                    .as_ref()
                    .and_then(|marker| marked_groups(marker).unwrap().first().copied())
            })
        });
        let cleanup = GroupCleanup(group);
        child.0.kill().unwrap();
        child.0.wait().unwrap();
        let completed_result = fs::read(paths.run.join("result.json")).ok();
        for _ in 0..2 {
            let scheduler = state.scheduler().unwrap_or_else(|e| panic!("recovery at {stage}: {e}"));
            assert!(
                scheduler.recovery_errors.is_empty(),
                "{stage}: {:?}",
                scheduler.recovery_errors
            );
        }
        if let Some(group) = group {
            assert!(
                live_members(group).is_empty(),
                "{stage}: live members: {:?}",
                live_members(group)
            );
        }
        drop(cleanup);
        if let Some(result) = completed_result {
            assert_eq!(fs::read(paths.run.join("result.json")).unwrap(), result, "{stage}");
        }
        assert!(!paths.job.exists(), "{stage}");
        let result = paths.run.join("result.json");
        let before_start = matches!(
            stage,
            "intent" | "mkdir" | "locked" | "atomic-before-rename" | "atomic-after-rename" | "admitted"
        );
        let expected = if before_start {
            &[Op::Intent, Op::Failed][..]
        } else {
            &[Op::Intent, Op::Created, Op::Removing, Op::Removed][..]
        };
        assert_eq!(job_ops(&state, id), expected, "{stage}");
        if stage == "intent" {
            assert!(!result.exists());
            continue;
        }
        let parsed: Document = serde_json::from_slice(&fs::read(result).unwrap()).unwrap();
        let completed = matches!(
            stage,
            "done"
                | "run-intent"
                | "job-archived"
                | "steps-archived"
                | "wine-stopped"
                | "scratch-removed"
                | "result-published"
                | "result"
                | "end-5-wait"
                | "end-5-locked"
                | "removing"
                | "job-removed"
        );
        assert_eq!(
            parsed.status,
            if completed { Status::Pass } else { Status::Infra },
            "{stage}"
        );
        if completed {
            assert_eq!(parsed.summary, "passed", "{stage}");
        }
        if !completed {
            assert!(
                parsed
                    .infra_events
                    .iter()
                    .any(|e| e.kind == "tool-recovered" && (!before_start || e.detail == "before-start")),
                "{stage}"
            );
        }
        if matches!(
            stage,
            "mid-step" | "multi-member" | "leader-exited" | "marker-only" | "finishing"
        ) {
            assert!(parsed.infra_events.iter().any(|e| e.kind == "orphan-killed"));
        }
    }
}

#[test]
fn job_child() {
    let Some(root) = std::env::var_os("ROUNDS_TEST_ROOT") else {
        return;
    };
    let id = std::env::var("ROUNDS_TEST_JOB_ID").unwrap();
    let id = id.as_str();
    let state = State::open(Path::new(&root)).unwrap();
    let scheduler = state.scheduler().unwrap();
    let mut document = spec(id);
    if let Ok(digest) = std::env::var("ROUNDS_TEST_WINE_TOOLCHAIN") {
        document.inputs.toolchain = digest;
    }
    let mut job = scheduler.create_admitted(document).unwrap();
    drop(scheduler);
    let stage = std::env::var("ROUNDS_TEST_CHECKPOINT").unwrap();
    let (program, args): (&str, &[&str]) = match stage.as_str() {
        "mid-step" | "marker-only" => ("/usr/bin/sleep", &["300"]),
        "multi-member" => ("/bin/sh", &["-c", "/usr/bin/sleep 300 & /usr/bin/sleep 300 & wait"]),
        "leader-exited" => ("/bin/sh", &["-c", "/usr/bin/sleep 300 & exit 0"]),
        _ => ("/usr/bin/true", &[]),
    };
    let step = LocalStep {
        wine: true,
        name: "test".into(),
        program: program.into(),
        args: args.iter().map(Into::into).collect(),
        env: vec![],
        timeout: Duration::from_secs(10),
        failure: Status::Infra,
    };
    assert!(
        matches!(job.run_step(&step, Path::new("/bin/bash")).unwrap(), StepOutcome::Exited(status) if status.success())
    );
    if stage == "finishing" {
        // Exercise the transition after normal finish has stopped an unfinished step.
        let marker = format!("{id}:1");
        let child = ChildCleanup(
            Command::new("/usr/bin/sleep")
                .arg("300")
                .env("ROUNDS_STEP", &marker)
                .process_group(0)
                .spawn()
                .unwrap(),
        );
        let pid = i32::try_from(child.0.id()).unwrap();
        append(
            &job.paths.job.join("steps.jsonl"),
            &Step {
                exit_code: None,
                step: "unfinished".into(),
                ts: utc_now(),
                op: StepOp::Start,
                marker: Some(marker),
                process: Some(Process {
                    pid,
                    pgid: pid,
                    starttime: proc_starttime(pid).unwrap().unwrap(),
                }),
            },
        )
        .unwrap();
        job.finish(Status::Pass, "passed").unwrap();
        return;
    }
    job.finish(Status::Pass, "passed").unwrap();
}

/// Independent /proc scan adapted from the reviewer's experiment.
fn live_members(pgid: i32) -> Vec<i32> {
    let mut members = Vec::new();
    for entry in fs::read_dir("/proc").unwrap().flatten() {
        let Ok(pid) = entry.file_name().to_string_lossy().parse::<i32>() else {
            continue;
        };
        let Ok(stat) = fs::read_to_string(format!("/proc/{pid}/stat")) else {
            continue;
        };
        let Some((_, rest)) = stat.rsplit_once(") ") else {
            continue;
        };
        let mut fields = rest.split_whitespace();
        if fields.next() != Some("Z") && fields.nth(1).and_then(|s| s.parse().ok()) == Some(pgid) {
            members.push(pid);
        }
    }
    members
}

struct GroupCleanup(Option<i32>);

impl Drop for GroupCleanup {
    fn drop(&mut self) {
        if let Some(group) = self.0
            && !live_members(group).is_empty()
        {
            let _ = kill_group(group, libc::SIGKILL);
            let _ = wait_empty(group);
        }
    }
}

// Fallback for a worker that fails before the test can read the group ID.
// Declared before the worker so the worker is stopped before scanning.
struct MarkerCleanup(String);

impl Drop for MarkerCleanup {
    fn drop(&mut self) {
        for group in marked_groups(&self.0).unwrap_or_default() {
            drop(GroupCleanup(Some(group)));
        }
    }
}

struct ChildCleanup(Child);

impl Drop for ChildCleanup {
    fn drop(&mut self) {
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}

#[test]
fn disk_limit_stops_running_group() {
    let fixture = Fixture::new();
    let id = fixture.1.as_str();
    let state = State::open(&fixture.0).unwrap();
    let scheduler = state.scheduler().unwrap();
    let mut request = spec(id);
    request.job_id = "test-20261203T125900Z-12345679".into();
    request.admission.job_dir_gib_max = 1.0 / 1024.0;
    let mut job = scheduler.create_admitted(request).unwrap();
    drop(scheduler);
    let limit = 1 << 20;
    job.disk_limit = limit;
    let step = LocalStep {
        wine: true,
        name: "disk".into(),
        program: "/bin/sh".into(),
        args: ["-c", "/usr/bin/truncate -s 8M sparse && /usr/bin/dd if=/dev/zero of=big bs=1M count=2 status=none && exec /usr/bin/sleep 300"].into_iter().map(Into::into).collect(),
        env: vec![],
        timeout: DISK_POLL + Duration::from_secs(5),
        failure: Status::Infra,
    };
    let outcome = job.run_step(&step, Path::new("/bin/bash")).unwrap();
    assert!(matches!(outcome, StepOutcome::DiskLimit { bytes, .. } if bytes > limit && bytes < 3 * limit));
    let doc = job.finish(Status::Infra, "disk").unwrap();
    assert!(doc.infra_events.iter().any(|e| e.kind == "disk-limit"));
}

#[test]
fn directory_size_tolerates_concurrent_removal() {
    use std::sync::atomic::AtomicBool;

    let fixture = Fixture::new();
    let root = fixture.0.join("tmp/race");
    fs::create_dir(&root).unwrap();
    let stop = AtomicBool::new(false);
    std::thread::scope(|scope| {
        let writer = scope.spawn(|| {
            let child = root.join("child");
            let nested = child.join("nested");
            while !stop.load(Ordering::Relaxed) {
                fs::create_dir_all(&nested).unwrap();
                fs::remove_dir_all(&child).unwrap();
                fs::write(&child, b"replacement").unwrap();
                fs::remove_file(&child).unwrap();
            }
        });
        let outcome = (0..20_000).try_for_each(|_| directory_size(&root).map(|_| ()));
        stop.store(true, Ordering::Relaxed);
        writer.join().unwrap();
        outcome.unwrap();
    });
}

#[test]
fn publishes_directory_once_and_removes_loser() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let lock = state.lock("publication", Duration::ZERO).unwrap();
    let first = state.path("stage/first").unwrap();
    let second = state.path("stage/second").unwrap();
    let dest = state.path("stage/destination").unwrap();
    state.write(first.join("content"), b"winner").unwrap();
    state.write(second.join("content"), b"loser").unwrap();
    assert!(state.publish(&first, &dest, &lock).unwrap());
    assert!(!first.exists());
    assert!(!state.publish(&second, &dest, &lock).unwrap());
    assert!(!second.exists());
    assert_eq!(fs::read(dest.join("content")).unwrap(), b"winner");
}

#[test]
fn malformed_queue_ref_is_reported_without_blocking_listing_or_admission() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let relative = "state/queue-refs/458/1.json";
    let path = state.path(relative).unwrap();
    fs::create_dir_all(path.parent().unwrap()).unwrap();
    fs::write(&path, b"{").unwrap();

    let scheduler = state.scheduler().unwrap();
    scheduler.listing(false).unwrap();
    let spec = spec(&fixture.1);
    scheduler.enqueue(&Pending::from(&spec)).unwrap();
    let job = scheduler.create_admitted(spec).unwrap();
    assert!(job.paths.job.join("job.json").is_file());
    drop(job);
    drop(scheduler);

    let attention = status(&state).unwrap().attention;
    let records: Vec<_> = attention.iter().filter(|item| item.kind == "queue-ref").collect();
    assert_eq!(records.len(), 1);
    assert_eq!(records[0].id, "refs/queue/458/1");
    assert_eq!(records[0].path.as_deref(), Some(Path::new(relative)));
    assert_eq!(records[0].reason, "internal");
    assert_eq!(fs::read(path).unwrap(), b"{");
}

#[test]
fn admission_removes_pending_queue_entry_and_records_only_pending_fields() {
    let fixture = Fixture::new();
    let id = fixture.1.as_str();
    let state = State::open(&fixture.0).unwrap();
    let spec = spec(id);
    let queue = state.path(format!("state/queue/{id}.json")).unwrap();
    let scheduler = state.scheduler().unwrap();
    scheduler.enqueue(&Pending::from(&spec)).unwrap();
    let job = scheduler.create_admitted(spec).unwrap();
    assert!(!queue.exists());
    let record: serde_json::Value = read_json(&job.paths.job.join("job.json")).unwrap().unwrap();
    let ledger = state.ledger().unwrap();
    assert_eq!(record["spec"], ledger.events()[0].spec.clone().unwrap());
    assert_eq!(record["resources"], serde_json::json!([]));
    let pending = record["spec"].as_object().unwrap();
    for field in [
        "status",
        "exit_code",
        "summary",
        "started_utc",
        "finished_utc",
        "timings",
        "infra_events",
        "evidence",
        "binding",
        "test",
    ] {
        assert!(!pending.contains_key(field), "{field}");
    }
}

#[test]
fn unfinished_group_is_stopped_before_normal_and_done_recovery_cleanup() {
    for recover in [false, true] {
        let fixture = Fixture::new();
        let id = fixture.1.as_str();
        let state = State::open(&fixture.0).unwrap();
        let scheduler = state.scheduler().unwrap();
        let mut job = scheduler.create_admitted(spec(id)).unwrap();
        drop(scheduler);
        fs::create_dir(&job.paths.scratch).unwrap();
        let mut child = ChildCleanup(
            Command::new("/usr/bin/sleep")
                .arg("300")
                .current_dir(&job.paths.scratch)
                .process_group(0)
                .spawn()
                .unwrap(),
        );
        let pid = i32::try_from(child.0.id()).unwrap();
        append(
            &job.paths.job.join("steps.jsonl"),
            &Step {
                exit_code: None,
                step: "unended".into(),
                op: StepOp::Start,
                ts: utc_now(),
                marker: None,
                process: Some(Process {
                    pid,
                    pgid: pid,
                    starttime: proc_starttime(pid).unwrap().unwrap(),
                }),
            },
        )
        .unwrap();
        let scratch = job.paths.scratch.clone();
        if recover {
            set_completion(&mut job.record, &mut job.result, Status::Pass, "completed");
            job.record.completed = Some(job.result.clone());
            state.json(job.paths.job.join("job.json"), &job.record).unwrap();
            drop(job);
            wait_for_job_unlock(&state, scratch.parent().unwrap());
            assert!(state.scheduler().unwrap().recovery_errors.is_empty());
        } else {
            job.finish(Status::Infra, "after error").unwrap();
        }
        assert!(live_members(pid).is_empty());
        assert!(!scratch.exists());
        child.0.wait().unwrap();
    }
}

struct TestHook;

impl crate::recovery::RecoveryHook for TestHook {
    fn kind(&self) -> &'static str {
        "test-resource"
    }

    fn recover(
        &self,
        _job: &JobRecord,
        res: &Resource,
        ctx: &mut RecoveryCtx<'_>,
    ) -> io::Result<crate::recovery::HookOutcome> {
        // Recovery holds neither mirror nor ledger custody during hooks.
        let _mirror = ctx.state.lock("mirror", Duration::from_secs(2))?;
        let _ledger = ctx.state.lock("ledger", Duration::from_secs(2))?;
        Ok(crate::recovery::HookOutcome {
            quarantine: Some(res.slot.clone()),
            ..Default::default()
        })
    }
}

#[test]
fn missing_hook_stops_only_its_job_and_registered_hook_runs_without_ledger_lock() {
    let fixture = Fixture::new();
    let id = fixture.1.as_str();
    let state = State::open(&fixture.0).unwrap();
    let scheduler = state.scheduler().unwrap();
    let mut stuck = scheduler.create_admitted(spec(id)).unwrap();
    stuck
        .record_resource(Resource {
            kind: "test-resource".into(),
            slot: "fixture".into(),
            since_utc: utc_now(),
        })
        .unwrap();
    let saved = fs::read(stuck.paths.job.join("job.json")).unwrap();
    let stuck_path = stuck.paths.job.clone();
    let other_fixture = Fixture::new();
    let other = spec(&other_fixture.1);
    let other_path = JobPaths::new(&state, &other.job_id).unwrap().run;
    let other_job = scheduler.create_admitted(other).unwrap();
    let other_job_dir = other_job.paths.job.clone();
    drop(other_job);
    wait_for_job_unlock(&state, &other_job_dir);
    drop(stuck);
    wait_for_job_unlock(&state, &stuck_path);
    drop(scheduler);
    let scheduler = state.scheduler().unwrap();
    assert!(scheduler.recovery_errors.contains_key(id));
    assert!(other_path.join("result.json").exists());
    assert_eq!(fs::read(stuck_path.join("job.json")).unwrap(), saved);
    drop(scheduler);
    let registry = Registry::new(vec![Box::new(TestHook)]);
    assert!(state.scheduler_with(&registry).unwrap().recovery_errors.is_empty());
    let result: Document = read_json(&JobPaths::new(&state, id).unwrap().run.join("result.json"))
        .unwrap()
        .unwrap();
    assert_eq!(result.status, Status::Quarantined);
}

#[test]
fn leaderless_group_without_marker_is_left_alive_with_scratch() {
    let fixture = Fixture::new();
    let id = fixture.1.as_str();
    let state = State::open(&fixture.0).unwrap();
    let scheduler = state.scheduler().unwrap();
    let job = scheduler.create_admitted(spec(id)).unwrap();
    drop(scheduler);
    fs::create_dir(&job.paths.scratch).unwrap();
    let mut child = ChildCleanup(
        Command::new("/bin/sh")
            .args(["-c", "/usr/bin/sleep 300 & exit 0"])
            .env_remove("ROUNDS_STEP")
            .current_dir(&job.paths.scratch)
            .process_group(0)
            .spawn()
            .unwrap(),
    );
    let pid = i32::try_from(child.0.id()).unwrap();
    let _cleanup = GroupCleanup(Some(pid));
    let identity = Process {
        pid,
        pgid: pid,
        starttime: proc_starttime(pid).unwrap().unwrap(),
    };
    child.0.wait().unwrap();
    assert!(proc_stat(pid).unwrap().is_none());
    assert!(!live_members(pid).is_empty());
    append(
        &job.paths.job.join("steps.jsonl"),
        &Step {
            exit_code: None,
            step: "unmarked".into(),
            ts: utc_now(),
            op: StepOp::Start,
            marker: Some(format!("{id}:0")),
            process: Some(identity),
        },
    )
    .unwrap();
    let scratch = job.paths.scratch.clone();
    drop(job);
    wait_for_job_unlock(&state, scratch.parent().unwrap());
    let scheduler = state.scheduler().unwrap();
    let detail = scheduler.recovery_errors[id].to_string();
    assert!(detail.contains("has no step marker"));
    for member in live_members(pid) {
        assert!(
            detail.contains(&format!("PID {member} (/usr/bin/sleep 300)")),
            "{detail}"
        );
    }
    assert!(scratch.exists());
    assert!(!live_members(pid).is_empty());
}

fn wine_toolchain(state: &State, script: &str) -> String {
    let hash = crate::sha256(script.as_bytes()).unwrap();
    let manifest = format!("file  {hash}  555  bin/wineserver-stable\nlink  wineserver-stable  bin/wineserver\n");
    install_wine_toolchain(state, &manifest, Path::new("wineserver-stable"), Some(script))
}

fn install_wine_toolchain(state: &State, manifest: &str, target: &Path, script: Option<&str>) -> String {
    let digest = crate::sha256(manifest.as_bytes()).unwrap();
    let root = state.tmp().join("toolchain").join(&digest);
    fs::create_dir_all(root.join("bin")).unwrap();
    if let Some(script) = script {
        let target = root.join("bin/wineserver-stable");
        // Open the script for writing in the shell, outside the parallel test harness.
        assert!(
            std::process::Command::new("/bin/sh")
                .args(["-c", r#"printf '%s' "$1" > "$2""#, "write-fixture", script])
                .arg(&target)
                .status()
                .unwrap()
                .success()
        );
        fs::set_permissions(target, fs::Permissions::from_mode(0o555)).unwrap();
    }
    symlink(target, root.join("bin/wineserver")).unwrap();
    for (name, contents) in [("MANIFEST", manifest), ("MANIFEST.sha256", &digest)] {
        let path = root.join(name);
        fs::write(&path, contents).unwrap();
        fs::set_permissions(path, fs::Permissions::from_mode(0o444)).unwrap();
    }
    for path in [root.join("bin"), root] {
        fs::set_permissions(path, fs::Permissions::from_mode(0o555)).unwrap();
    }
    digest
}

fn job_ops(state: &State, id: &str) -> Vec<Op> {
    state
        .ledger()
        .unwrap()
        .events()
        .iter()
        .filter(|e| e.kind == "job" && e.id == id)
        .map(|e| e.op)
        .collect()
}

/// X1 (S6): a leaderless unmarked group must survive even when an unrelated
/// process in another group carries the step's marker.
#[test]
fn marker_on_foreign_group_does_not_authorize_kill() {
    let fixture = Fixture::new();
    let id = fixture.1.as_str();
    let state = State::open(&fixture.0).unwrap();
    let scheduler = state.scheduler().unwrap();
    let job = scheduler.create_admitted(spec(id)).unwrap();
    drop(scheduler);
    fs::create_dir(&job.paths.scratch).unwrap();
    let marker = format!("{id}:0");
    let mut unmarked = ChildCleanup(
        Command::new("/bin/sh")
            .args(["-c", "/usr/bin/sleep 300 & exit 0"])
            .env_remove("ROUNDS_STEP")
            .process_group(0)
            .spawn()
            .unwrap(),
    );
    let pid = i32::try_from(unmarked.0.id()).unwrap();
    let _c1 = GroupCleanup(Some(pid));
    let identity = Process {
        pid,
        pgid: pid,
        starttime: proc_starttime(pid).unwrap().unwrap(),
    };
    unmarked.0.wait().unwrap();
    let marked = ChildCleanup(
        Command::new("/usr/bin/sleep")
            .arg("300")
            .env("ROUNDS_STEP", &marker)
            .process_group(0)
            .spawn()
            .unwrap(),
    );
    let other = i32::try_from(marked.0.id()).unwrap();
    let _c2 = GroupCleanup(Some(other));
    std::thread::sleep(Duration::from_millis(100));
    assert!(marked_groups(&marker).unwrap().contains(&other));
    append(
        &job.paths.job.join("steps.jsonl"),
        &Step {
            exit_code: None,
            step: "s".into(),
            ts: utc_now(),
            op: StepOp::Start,
            marker: Some(marker),
            process: Some(identity),
        },
    )
    .unwrap();
    let scratch = job.paths.scratch.clone();
    drop(job);
    wait_for_job_unlock(&state, scratch.parent().unwrap());
    let scheduler = state.scheduler().unwrap();
    assert!(
        scheduler.recovery_errors.contains_key(id),
        "{:?}",
        scheduler.recovery_errors
    );
    assert!(scratch.exists());
    assert!(!live_members(pid).is_empty(), "unmarked group was killed");
    assert!(!live_members(other).is_empty(), "foreign marked group was killed");
}

/// X2 (S6): pgid <= 1 is refused at every entry, and the tool's own group is
/// never selected even when it carries the marker.
#[test]
fn special_and_own_groups_are_never_selected() {
    for pgid in [1, 0, -1] {
        assert!(
            recorded_group(
                &Process {
                    pid: pgid,
                    pgid,
                    starttime: 0
                },
                Some("x:0")
            )
            .is_err()
        );
    }
    let fixture = Fixture::new();
    let marker = format!("{}:0", fixture.1);
    let own = ChildCleanup(
        Command::new("/usr/bin/sleep")
            .arg("300")
            .env("ROUNDS_STEP", &marker)
            .spawn()
            .unwrap(),
    );
    std::thread::sleep(Duration::from_millis(100));
    assert!(marked_groups(&marker).unwrap().is_empty(), "own group selected");
    stop_active_steps(
        &[Step {
            exit_code: None,
            step: "s".into(),
            ts: utc_now(),
            op: StepOp::Spawning,
            marker: Some(marker),
            process: None,
        }],
        &mut Vec::new(),
        |_| Ok(()),
    )
    .unwrap();
    let pid = i32::try_from(own.0.id()).unwrap();
    assert!(proc_stat(pid).unwrap().is_some_and(|s| !s.zombie));
}

/// X3 (V5): a live leader with a different start time (simulated PID reuse) is foreign.
#[test]
fn reused_leader_pid_is_not_killed() {
    let child = ChildCleanup(
        Command::new("/usr/bin/sleep")
            .arg("300")
            .process_group(0)
            .spawn()
            .unwrap(),
    );
    let pid = i32::try_from(child.0.id()).unwrap();
    let _c = GroupCleanup(Some(pid));
    let starttime = proc_starttime(pid).unwrap().unwrap() + 1;
    assert_eq!(
        recorded_group(
            &Process {
                pid,
                pgid: pid,
                starttime
            },
            None
        )
        .unwrap(),
        None
    );
    stop_active_steps(
        &[Step {
            exit_code: None,
            step: "s".into(),
            ts: utc_now(),
            op: StepOp::Start,
            marker: None,
            process: Some(Process {
                pid,
                pgid: pid,
                starttime,
            }),
        }],
        &mut Vec::new(),
        |_| Ok(()),
    )
    .unwrap();
    assert!(!live_members(pid).is_empty());
}

#[test]
fn recovery_child() {
    let Some(root) = std::env::var_os("ROUNDS_TEST_RECOVERY_ROOT") else {
        return;
    };
    let state = State::open(Path::new(&root)).unwrap();
    let scheduler = state.scheduler().unwrap();
    assert!(scheduler.recovery_errors.is_empty(), "{:?}", scheduler.recovery_errors);
}

fn checkpoint_child(fixture: &Fixture, test: &str, stage: &str, marker: &Path) -> ChildCleanup {
    let root_var = if test == "job_child" {
        "ROUNDS_TEST_ROOT"
    } else {
        "ROUNDS_TEST_RECOVERY_ROOT"
    };
    let mut command = Command::new(std::env::current_exe().unwrap());
    if marker.ends_with("short-end-wait") {
        command.env("ROUNDS_TEST_SHORT_END_WAIT", "1");
    }
    if test == "job_child"
        && let Ok(entries) = fs::read_dir(fixture.0.join("tmp/toolchain"))
    {
        let digests = entries.map(|entry| entry.unwrap().file_name()).collect::<Vec<_>>();
        assert_eq!(digests.len(), 1, "expected exactly one test toolchain");
        command.env("ROUNDS_TEST_WINE_TOOLCHAIN", &digests[0]);
    }
    ChildCleanup(
        command
            .args(["--exact", &format!("job::tests::{test}"), "--nocapture"])
            .env(root_var, &fixture.0)
            .env("ROUNDS_TEST_JOB_ID", &fixture.1)
            .env("ROUNDS_TEST_CHECKPOINT", stage)
            .env("ROUNDS_TEST_MARKER", marker)
            .env("ROUNDS_TEST_RESUME", marker.with_extension("resume"))
            .stdout(Stdio::null())
            .stderr(fs::File::create(marker.with_extension("stderr")).unwrap())
            .spawn()
            .unwrap(),
    )
}

fn wait_marker(child: &mut ChildCleanup, marker: &Path, what: &str) {
    // Recovery can wait for both the scheduler lock and process group cleanup.
    // Give the fixture time to observe the checkpoint beyond those budgets.
    const TIMEOUT: Duration = Duration::from_secs(90);
    let start = Instant::now();
    while fs::read_to_string(marker).as_deref().ok() != Some(what) {
        let status = child.0.try_wait().unwrap();
        if status.is_some() || start.elapsed() >= TIMEOUT {
            let stderr = fs::read_to_string(marker.with_extension("stderr")).unwrap_or_default();
            panic!(
                "did not reach {what} after {:?} (child status: {status:?})\n{stderr}",
                start.elapsed()
            );
        }
        std::thread::sleep(Duration::from_millis(10));
    }
}

#[test]
fn first_post_attempt_child() {
    let Some(root) = std::env::var_os("ROUNDS_TEST_RECOVERY_ROOT") else {
        return;
    };
    let id = std::env::var("ROUNDS_TEST_JOB_ID").unwrap();
    let state = State::open(Path::new(&root)).unwrap();
    let _lock = state.lock(&format!("post-{id}"), Duration::ZERO).unwrap();
    let path = state.path(format!("state/posts/{id}.json")).unwrap();
    let mut post: crate::board::PostRecord = read_json(&path).unwrap().unwrap();
    post.save_first_attempt(&state).unwrap();
    post.attempts = 1;
    post.comment = crate::board::PostState::Started;
    state.json(&path, &post).unwrap();
}

#[test]
fn first_post_attempt_recovers_after_kill_before_sync() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let id = &fixture.1;
    let path = state.path(format!("state/posts/{id}.json")).unwrap();
    let clock = state.path(format!("state/posts/{id}.first-attempt")).unwrap();
    let post = crate::board::PostRecord::pending(&spec(id), 457, b"result");
    state.json(&path, &post).unwrap();

    let marker = fixture.0.join("checkpoint");
    let stage = "atomic-before-sync";
    let mut child = checkpoint_child(&fixture, "first_post_attempt_child", stage, &marker);
    wait_marker(&mut child, &marker, stage);
    child.0.kill().unwrap();
    child.0.wait().unwrap();

    assert!(!clock.exists(), "unsynced first-attempt clock was published");
    let interrupted: crate::board::PostRecord = read_json(&path).unwrap().unwrap();
    assert_eq!(interrupted.attempts, 0);

    // Replay the same attempt, then simulate losing the separate lock entry.
    let mut replay = checkpoint_child(&fixture, "first_post_attempt_child", "no-checkpoint", &marker);
    assert!(replay.0.wait().unwrap().success());
    fs::remove_file(state.path(format!("state/locks/post-{id}.lock")).unwrap()).unwrap();
    let attempted: crate::board::PostRecord = read_json(&path).unwrap().unwrap();
    assert_eq!(attempted.attempts, 1);
    let now = SystemTime::now();
    assert!(!attempted.retry_expired(&state, now).unwrap());
    assert!(
        attempted
            .retry_expired(&state, now + Duration::from_secs(25 * 60 * 60))
            .unwrap()
    );
}

/// X4 (R1/N3): kill the *recovery* at each of its finish steps after a
/// mid-step kill, then recover twice more.
#[test]
fn recovery_killed_at_each_finish_step() {
    for stage in [
        "recovery-before-kill",
        "recovery-after-signal",
        "recovery-after-kill",
        "recovery-done",
        "run-intent",
        "steps-archived",
        "job-archived",
        "wine-spawned",
        "wine-stopped",
        "scratch-removed",
        "result-published",
        "result",
        "removing",
        "job-removed",
    ] {
        let fixture = Fixture::new();
        let id = fixture.1.as_str();
        let state = State::open(&fixture.0).unwrap();
        let marker = state.path("checkpoint").unwrap();
        let _guard = MarkerCleanup(format!("{id}:0"));
        let _wine_guard = MarkerCleanup(format!("{id}:wine-stop-retry:0"));
        let wine = matches!(stage, "wine-spawned" | "wine-stopped");
        if wine {
            wine_toolchain(&state, "#!/bin/sh\nexit 0\n");
        }
        let mut job = checkpoint_child(&fixture, "job_child", "multi-member", &marker);
        wait_marker(&mut job, &marker, "multi-member");
        let paths = JobPaths::new(&state, id).unwrap();
        let group = steps_for(&paths)
            .unwrap()
            .last()
            .unwrap()
            .process
            .as_ref()
            .unwrap()
            .pgid;
        let _cleanup = GroupCleanup(Some(group));
        drop(job);
        if wine {
            fs::create_dir_all(paths.scratch.join("wine")).unwrap();
        }
        let client = (stage == "wine-spawned").then(|| prefix_client(&paths, "300"));
        fs::remove_file(&marker).unwrap();
        let mut recovery = checkpoint_child(&fixture, "recovery_child", stage, &marker);
        wait_marker(&mut recovery, &marker, stage);
        drop(recovery);
        drop(client);
        let first = fs::read(paths.run.join("result.json")).ok();
        for _ in 0..2 {
            let s = state.scheduler().unwrap();
            assert!(s.recovery_errors.is_empty(), "{stage}: {:?}", s.recovery_errors);
        }
        assert!(live_members(group).is_empty(), "{stage}");
        assert!(!paths.job.exists(), "{stage}");
        let bytes = fs::read(paths.run.join("result.json")).unwrap();
        if let Some(first) = first {
            assert_eq!(first, bytes, "{stage}: result overwritten");
        }
        let parsed: Document = serde_json::from_slice(&bytes).unwrap();
        assert_eq!(parsed.status, Status::Infra, "{stage}");
        let kinds: Vec<_> = parsed.infra_events.iter().map(|e| e.kind.as_str()).collect();
        assert_eq!(
            kinds.iter().filter(|k| **k == "orphan-killed").count(),
            1,
            "{stage}: {kinds:?}"
        );
        assert!(!kinds.contains(&"orphan-kill-intent"), "{stage}: {kinds:?}");
        assert_eq!(
            kinds.iter().filter(|k| **k == "tool-recovered").count(),
            1,
            "{stage}: {kinds:?}"
        );
        let ops = job_ops(&state, id);
        assert!(!ops.contains(&Op::Failed), "{stage}: {ops:?}");
        assert_eq!(ops.last(), Some(&Op::Removed), "{stage}: {ops:?}");
    }
}

#[test]
fn journal_notes_do_not_make_an_intent_look_started() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let paths = JobPaths::new(&state, &fixture.1).unwrap();
    fs::create_dir_all(&paths.job).unwrap();
    let journal = paths.job.join("steps.jsonl");
    let event = Event::path("job", &fixture.1, &paths.job);
    assert_eq!(event.op, Op::Intent);
    let at = utc_now();
    append(
        &journal,
        &serde_json::json!({"step":"end-1-scheduler","op":"retry","ts":at}),
    )
    .unwrap();
    append(
        &journal,
        &serde_json::json!({
            "step":"compile","op":"admission","ts":at,"admission":spec(&fixture.1).admission
        }),
    )
    .unwrap();
    assert!(matches!(classify_dead_job(&paths, &event), Ok(DeadJob::BeforeStart)));
}

/// X7 / v6 case 5: replay on both sides of removing the never-started job.
#[test]
fn before_start_recovery_killed_after_publish() {
    for stage in ["result-published", "before-start-removed"] {
        let fixture = Fixture::new();
        let id = fixture.1.as_str();
        let state = State::open(&fixture.0).unwrap();
        let marker = state.path("checkpoint").unwrap();
        let mut job = checkpoint_child(&fixture, "job_child", "locked", &marker);
        wait_marker(&mut job, &marker, "locked");
        drop(job);
        fs::remove_file(&marker).unwrap();
        let mut recovery = checkpoint_child(&fixture, "recovery_child", stage, &marker);
        wait_marker(&mut recovery, &marker, stage);
        drop(recovery);
        let paths = JobPaths::new(&state, id).unwrap();
        let first = fs::read(paths.run.join("result.json")).unwrap();
        assert_eq!(paths.job.is_dir(), stage == "result-published", "{stage}");
        let result = Document::decode(&first).unwrap();
        assert_eq!(result.status, Status::Infra);
        assert!(
            result
                .infra_events
                .iter()
                .any(|e| e.kind == "tool-recovered" && e.detail == "before-start")
        );
        for _ in 0..2 {
            assert!(state.scheduler().unwrap().recovery_errors.is_empty());
        }
        assert_eq!(fs::read(paths.run.join("result.json")).unwrap(), first);
        assert!(!paths.job.exists());
        assert_eq!(job_ops(&state, id), [Op::Intent, Op::Failed]);
    }
}

#[test]
fn published_result_with_scratch_takes_precedence_over_job_records() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let id = &fixture.1;
    let scheduler = state.scheduler().unwrap();
    let mut document = spec(id);
    document.inputs.toolchain = wine_toolchain(&state, "#!/bin/sh\n[ -f retry ]\n");
    let mut job = scheduler.create_admitted(document).unwrap();
    drop(scheduler);
    set_completion(&mut job.record, &mut job.result, Status::Pass, "published");
    write_result(&state, &job.paths, &job.result).unwrap();
    let published = job.paths.run.join("result.json");
    let bytes = fs::read(&published).unwrap();
    let archived = job.paths.log.join("job.json");
    state.write(&archived, b"preserve this archived file").unwrap();
    let journal = job.paths.log.join("steps.jsonl");
    state.write(&journal, b"preserve this archived journal").unwrap();
    fs::create_dir_all(job.paths.scratch.join("wine")).unwrap();
    let paths = JobPaths::new(&state, id).unwrap();
    drop(job);
    wait_for_job_unlock(&state, &paths.job);
    assert!(state.scheduler().unwrap().recovery_errors.is_empty());
    assert!(!paths.job.exists());
    assert_eq!(fs::read(published).unwrap(), bytes);
    assert_eq!(fs::read(archived).unwrap(), b"preserve this archived file");
    assert_eq!(fs::read(journal).unwrap(), b"preserve this archived journal");
}

#[test]
fn intent_with_unreadable_job_record_is_preserved() {
    let fixture = Fixture::new();
    let id = &fixture.1;
    let state = State::open(&fixture.0).unwrap();
    let paths = JobPaths::new(&state, id).unwrap();
    let mut event = Event::path("job", id, &paths.job);
    event.spec = Some(serde_json::to_value(Pending::from(&spec(id))).unwrap());
    state.ledger().unwrap().record(&mut event, Op::Intent).unwrap();
    let record = paths.job.join("job.json");
    state.write(&record, b"invalid json").unwrap();
    assert!(state.scheduler().unwrap().recovery_errors.contains_key(id));
    assert_eq!(fs::read(record).unwrap(), b"invalid json");
    assert!(!paths.run.join("result.json").exists());
    assert!(!paths.job.join("job.lock").exists(), "recovery created the job lock");
    assert_eq!(job_ops(&state, id), [Op::Intent]);
}

#[test]
fn finish_publishes_the_archived_completion() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let id = &fixture.1;
    let scheduler = state.scheduler().unwrap();
    let mut job = scheduler.create_admitted(spec(id)).unwrap();
    drop(scheduler);
    let mut event = Event::path("job", id, &job.paths.job);
    let archived_file = job.paths.log.join("job.json");
    fs::remove_file(job.paths.job.join("job.json")).unwrap();
    assert!(publish_finished(&state, &mut event, &job.paths, &job.result, false).is_err());
    state.json(&archived_file, &job.record).unwrap();
    assert!(publish_finished(&state, &mut event, &job.paths, &job.result, false).is_err());
    assert!(!job.paths.run.join("result.json").exists());
    let mut archived = job.result.clone();
    set_completion(&mut job.record, &mut archived, Status::Pass, "archived completion");
    job.record.completed = Some(archived.clone());
    state.json(&archived_file, &job.record).unwrap();
    let journal = job.paths.log.join("steps.jsonl");
    fs::remove_file(&journal).unwrap();
    let error = publish_finished(&state, &mut event, &job.paths, &job.result, false).unwrap_err();
    assert!(error.to_string().contains("missing live and archived steps.jsonl"));
    state.write(journal, b"").unwrap();
    publish_finished(&state, &mut event, &job.paths, &job.result, false).unwrap();
    assert_eq!(
        fs::read(job.paths.run.join("result.json")).unwrap(),
        archived.encode().unwrap()
    );
}

#[test]
fn recovery_rechecks_ledger_after_taking_job_lock() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let scheduler = state.scheduler().unwrap();
    let job = scheduler.create_admitted(spec(&fixture.1)).unwrap();
    let mut snapshot = state.ledger().unwrap().events().last().unwrap().clone();
    assert_eq!(snapshot.kind, "job");
    let mut latest = snapshot.clone();
    let paths = JobPaths::new(&state, &fixture.1).unwrap();
    let mut ledger = RecoveryLedger::prepare(&state).unwrap();
    state.ledger().unwrap().record(&mut latest, Op::Removing).unwrap();
    drop(job);
    wait_for_job_unlock(&state, &paths.job);
    scheduler
        .recover_job(&mut snapshot, &Registry::default(), &mut ledger)
        .unwrap();
    assert!(paths.job.is_dir());
    assert_eq!(job_ops(&state, &fixture.1), [Op::Intent, Op::Created, Op::Removing]);
}

#[test]
fn owner_and_recovery_append_removed_once() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let marker = state.path("checkpoint").unwrap();
    let mut owner = checkpoint_child(&fixture, "job_child", "job-removed", &marker);
    wait_marker(&mut owner, &marker, "job-removed");
    let paths = JobPaths::new(&state, &fixture.1).unwrap();
    assert!(!paths.job.exists());
    let mut snapshot = state
        .ledger()
        .unwrap()
        .latest()
        .remove(&("job".into(), fixture.1.clone()))
        .unwrap();
    assert_eq!(snapshot.op, Op::Removing);
    assert_eq!(
        state.lock("scheduler", Duration::ZERO).unwrap_err().kind(),
        io::ErrorKind::TimedOut
    );
    owner.0.kill().unwrap();
    owner.0.wait().unwrap();
    assert!(state.scheduler().unwrap().recovery_errors.is_empty());
    // Replay the remaining owner operation using its pre-recovery snapshot.
    remove_job(&state, &mut snapshot, &paths).unwrap();
    assert_eq!(
        job_ops(&state, &fixture.1),
        [Op::Intent, Op::Created, Op::Removing, Op::Removed]
    );
}

#[test]
fn published_result_recovery_stops_orphaned_wine_retry() {
    let fixture = Fixture::new();
    let id = &fixture.1;
    let state = State::open(&fixture.0).unwrap();
    let marker = state.path("checkpoint").unwrap();
    wine_toolchain(&state, "#!/bin/sh\n[ -f retry ] || exec /usr/bin/sleep 300\n");
    let mut owner = checkpoint_child(&fixture, "job_child", "result", &marker);
    wait_marker(&mut owner, &marker, "result");
    drop(owner);
    let paths = JobPaths::new(&state, id).unwrap();
    let published = paths.run.join("result.json");
    let original = fs::read(&published).unwrap();
    fs::create_dir_all(paths.scratch.join("wine")).unwrap();
    let process = prefix_client(&paths, "300");
    fs::remove_file(&marker).unwrap();
    let mut recovery = checkpoint_child(&fixture, "recovery_child", "wine-spawned", &marker);
    wait_marker(&mut recovery, &marker, "wine-spawned");
    let journal = read_lines::<Step>(&paths.job.join("steps.jsonl")).unwrap();
    let step_marker = journal.last().unwrap().marker.as_ref().unwrap();
    let _cleanup = MarkerCleanup(step_marker.clone());
    // The parent checkpoint can be reached before the child exec exposes its
    // environment in /proc.
    let deadline = Instant::now() + Duration::from_secs(2);
    let groups = loop {
        let groups = marked_groups(step_marker).unwrap();
        if !groups.is_empty() {
            break groups;
        }
        assert!(Instant::now() < deadline, "wine retry did not expose its marker");
        std::thread::sleep(Duration::from_millis(10));
    };
    assert_eq!(groups.len(), 1);
    drop(recovery);
    drop(process);
    assert!(state.scheduler().unwrap().recovery_errors.is_empty());
    assert!(
        live_members(*groups.first().unwrap()).is_empty(),
        "orphan Wine retry survived"
    );
    assert!(!paths.job.exists());
    assert!(!paths.scratch.exists());
    assert_eq!(fs::read(published).unwrap(), original);
    assert_eq!(
        job_ops(&state, id),
        [Op::Intent, Op::Created, Op::Removing, Op::Removed]
    );
}

#[test]
fn dropping_state_guards_unlocks_inherited_file_descriptions() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let lock = state.try_toolchain_lock().unwrap().unwrap();
    let _inherited = lock.inherited_file().unwrap();
    assert!(state.try_toolchain_lock().unwrap().is_none());
    drop(lock);
    assert!(state.try_toolchain_lock().unwrap().is_some());
}

#[test]
fn zombie_leader_with_worker_is_not_exited() {
    let fixture = Fixture::new();
    let root = fixture.0.join("proc");
    let leader = root.join("42");
    let tasks = leader.join("task");
    fs::create_dir_all(tasks.join("42")).unwrap();
    fs::create_dir(tasks.join("43")).unwrap();
    fs::write(
        leader.join("stat"),
        format!("42 (zombie leader) Z 1 42 {}99\n", "0 ".repeat(16)),
    )
    .unwrap();
    let process = Process {
        pid: 42,
        pgid: 42,
        starttime: 99,
    };
    assert_eq!(recorded_group_at(&root, &process, None).unwrap(), Some(42));
    fs::remove_dir(tasks.join("43")).unwrap();
    assert_eq!(recorded_group_at(&root, &process, None).unwrap(), None);
}

#[test]
fn toolchain_recovery_skips_settled_entries() {
    let temp = Fixture::new();
    let state = State::open(&temp.0).unwrap();
    let mut ledger = state.ledger().unwrap();
    for (kind, op) in [
        ("toolchain", Op::Created),
        ("toolchain", Op::Failed),
        ("toolchain", Op::Removed),
        ("toolchain-partial", Op::Failed),
        ("toolchain-partial", Op::Removed),
    ] {
        let path = state.path(format!("toolchain/{kind}-{op:?}")).unwrap();
        ledger
            .record(&mut Event::path(kind, &format!("{op:?}"), &path), op)
            .unwrap();
    }
    drop(ledger);
    state.scheduler().unwrap();
    assert!(
        !state.path("state/locks/toolchain.lock").unwrap().exists(),
        "recovery tried to take the toolchain lock for settled entries"
    );
}

fn prefix_client(paths: &JobPaths, seconds: &str) -> ChildCleanup {
    let child = ChildCleanup(
        Command::new("/usr/bin/sleep")
            .arg(seconds)
            .env_clear()
            .env("WINEPREFIX", paths.scratch.join("wine"))
            .spawn()
            .unwrap(),
    );
    wait_for_prefix(paths);
    child
}

fn wait_for_prefix(paths: &JobPaths) {
    let start = Instant::now();
    loop {
        if !wine::scan(&paths.scratch.join("wine")).unwrap().is_empty() {
            return;
        }
        assert!(start.elapsed() < Duration::from_secs(2), "prefix process did not start");
        std::thread::sleep(Duration::from_millis(10));
    }
}

fn real_wine_toolchain(state: &State, modified: bool) -> String {
    let binary = Path::new("/usr/bin/wineserver");
    let mut path = binary.to_path_buf();
    let mut manifest = format!("link  {}  bin/wineserver\n", path.display());
    while let Ok(target) = fs::read_link(&path) {
        manifest.push_str(&format!("link  {}  {}\n", target.display(), path.display()));
        path = path.parent().unwrap().join(target);
    }
    let hash = if modified {
        "0".repeat(64)
    } else {
        crate::sha256_file(&path).unwrap()
    };
    let mode = fs::metadata(&path).unwrap().permissions().mode() & 0o777;
    manifest.push_str(&format!("system  {hash}  {mode:03o}  {}\n", path.display()));
    install_wine_toolchain(state, &manifest, binary, None)
}

fn wine_job<'a>(state: &'a State, id: &str, digest: String) -> Job<'a> {
    let scheduler = state.scheduler().unwrap();
    let mut document = spec(id);
    document.inputs.toolchain = digest;
    let job = scheduler.create_admitted(document).unwrap();
    for dir in ["wine", "tmp", "home"] {
        fs::create_dir_all(job.paths.scratch.join(dir)).unwrap();
    }
    job
}

fn real_wine_command(paths: &JobPaths, temp: &Path) -> Command {
    let mut cmd = wine::private_server(Path::new("/usr/bin/wineserver"), &paths.scratch);
    cmd.env_clear()
        .env("HOME", paths.scratch.join("home"))
        .env("WINEPREFIX", paths.scratch.join("wine"))
        .env("TMPDIR", temp)
        .stdin(Stdio::null())
        .process_group(0);
    cmd
}

fn start_real_wine(paths: &JobPaths, temp: &Path) -> ChildCleanup {
    fs::create_dir_all(temp).unwrap();
    let child = ChildCleanup(real_wine_command(paths, temp).args(["-f", "-p30"]).spawn().unwrap());
    wait_for_prefix(paths);
    // Wine creates a Unix socket under its per-user temporary directory.
    let start = Instant::now();
    while !fs::read_dir(temp).unwrap().filter_map(Result::ok).any(|entry| {
        entry.file_name().as_encoded_bytes().starts_with(b"wine-")
            && fs::read_dir(entry.path())
                .unwrap()
                .filter_map(Result::ok)
                .any(|server| {
                    fs::symlink_metadata(server.path().join("socket"))
                        .is_ok_and(|metadata| metadata.file_type().is_socket())
                })
    }) {
        assert!(start.elapsed() < Duration::from_secs(2), "Wine socket did not appear");
        std::thread::sleep(Duration::from_millis(10));
    }
    child
}

fn wine_end(journal: &Path, name: &str, code: i32) {
    let rows = read_lines::<serde_json::Value>(journal).unwrap();
    let steps = rows.iter().filter(|row| row["step"] == name).collect::<Vec<_>>();
    assert_eq!(
        steps.iter().map(|row| row["op"].as_str().unwrap()).collect::<Vec<_>>(),
        ["spawning", "start", "end"]
    );
    assert_eq!(steps[2]["exit_code"], code);
}

#[test]
#[cfg_attr(not(host_wineserver), ignore = "/usr/bin/wineserver is unavailable")]
fn wine_stop_empty_prefix_records_real_exit_one() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let digest = real_wine_toolchain(&state, false);
    let job = wine_job(&state, &fixture.1, digest);
    let paths = JobPaths::new(&state, &fixture.1).unwrap();
    let mut client = ChildCleanup(
        Command::new("/usr/bin/bash")
            .args(["-c", "printf R; IFS= read -r release"])
            .env_clear()
            .env("WINEPREFIX", paths.scratch.join("wine"))
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .spawn()
            .unwrap(),
    );
    let mut ready = [0];
    client.0.stdout.take().unwrap().read_exact(&mut ready).unwrap();
    assert_eq!(ready, [b'R']);
    // Keep the client visible to the initial scan, then reap it before the
    // post-stop scan. The real wineserver still has no server to stop.
    CHECKPOINT_HOOK.replace(Some((
        "wine-spawned".into(),
        Box::new(move || {
            client.0.stdin.take().unwrap().write_all(b"release\n").unwrap();
            assert!(client.0.wait().unwrap().success());
        }),
    )));
    let result = job.finish(Status::Pass, "passed");
    assert!(CHECKPOINT_HOOK.take().is_none(), "wineserver was not spawned");
    assert_eq!(result.unwrap().status, Status::Pass);
    wine_end(&paths.log.join("steps.jsonl"), "wineserver -k", 1);
    assert!(!paths.job.exists());
    assert!(paths.run.join("result.json").is_file());
    assert!(
        read_json::<JobRecord>(&paths.log.join("job.json"))
            .unwrap()
            .unwrap()
            .state
            .starts_with("done:")
    );
}

#[test]
#[cfg_attr(not(host_wineserver), ignore = "/usr/bin/wineserver is unavailable")]
fn wine_stop_kills_real_server_with_matching_tmpdir() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let digest = real_wine_toolchain(&state, false);
    let job = wine_job(&state, &fixture.1, digest);
    let paths = JobPaths::new(&state, &fixture.1).unwrap();
    let mut server = start_real_wine(&paths, &paths.scratch.join("tmp"));
    job.finish(Status::Pass, "passed").unwrap();
    assert!(server.0.try_wait().unwrap().is_some());
    assert!(wine::scan(&paths.scratch.join("wine")).unwrap().is_empty());
    assert!(!paths.scratch.exists());
    wine_end(&paths.log.join("steps.jsonl"), "wineserver -k", 0);
}

#[test]
fn wine_stop_empty_scan_does_not_open_missing_toolchain() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let job = wine_job(&state, &fixture.1, "0".repeat(64));
    let paths = JobPaths::new(&state, &fixture.1).unwrap();
    // A longer prefix must not be mistaken for the exact one.
    let _client = ChildCleanup(
        Command::new("/usr/bin/sleep")
            .arg("30")
            .env_clear()
            .env("WINEPREFIX", paths.scratch.join("wine-other"))
            .spawn()
            .unwrap(),
    );
    job.finish(Status::Pass, "passed").unwrap();
    assert!(read_lines::<Step>(&paths.log.join("steps.jsonl")).unwrap().is_empty());
    assert!(!paths.scratch.exists());
}

fn coordinator() -> Caller {
    Caller {
        role: Role::Coordinator,
        agent: "test".into(),
        card: None,
    }
}

fn latest_job(state: &State, id: &str) -> Event {
    state.ledger().unwrap().latest()[&("job".into(), id.into())].clone()
}

#[test]
#[cfg_attr(not(host_wineserver), ignore = "/usr/bin/wineserver is unavailable")]
fn wine_stop_wrong_tmpdir_keeps_job_until_retry_releases_case_two() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let id = &fixture.1;
    let digest = real_wine_toolchain(&state, false);
    let job = wine_job(&state, id, digest);
    let paths = JobPaths::new(&state, id).unwrap();
    let temp = paths.scratch.join("other-tmp");
    let mut server = start_real_wine(&paths, &temp);
    let error = job.finish(Status::Pass, "passed").unwrap_err();
    let document = error.get_ref().unwrap().downcast_ref::<WineStopError>().unwrap();
    let encoded = serde_json::to_value(document).unwrap();
    assert_eq!(
        encoded,
        serde_json::json!({
            "schema": "rounds.error/1", "exit_code": 70, "name": "internal",
            "reason": error.to_string(), "usage": null, "job_id": id, "detail": null
        })
    );
    assert!(error.to_string().contains("server-alive"));
    wine_end(&paths.log.join("steps.jsonl"), "wineserver -k", 1);
    assert!(state.scheduler().unwrap().recovery_errors.contains_key(id));
    let journal = read_lines::<Step>(&paths.log.join("steps.jsonl")).unwrap();
    assert_eq!(journal.len(), 6);
    assert_eq!(journal[5].step, "wineserver -k");
    assert_eq!(journal[5].op, StepOp::End);
    assert!(!paths.job.join("steps.jsonl").exists());
    let kept = latest_job(&state, id);
    assert_eq!(kept.keep, Some(true));
    assert_eq!(kept.detail.unwrap().retries, 0);
    assert!(paths.scratch.exists());
    assert!(!paths.run.join("result.json").exists());
    for retries in 1..=2 {
        let before = latest_job(&state, id).seq;
        assert!(state.scheduler().unwrap().recovery_errors.is_empty());
        assert_eq!(latest_job(&state, id).seq, before);
        let retry = recover_retry(&state, &coordinator(), id).unwrap();
        assert_eq!((retry.exit_code, retry.outcome, retry.retries), (4, "kept", retries));
        assert_eq!(retry.wine_stop.as_ref().unwrap().exit_code, Some(1));
        assert_eq!(retry.wine_stop.as_ref().unwrap().cause, Some("server-alive"));
        let output = serde_json::to_value(&retry).unwrap();
        assert_eq!(output["schema"], "rounds.recover/1");
        assert_eq!(output["job_id"], *id);
        assert_eq!(output["exit_code"], 4);
        assert_eq!(output["wine_stop"]["ran_wineserver"], true);
        assert!(output["result"].is_null());
        assert_eq!(latest_job(&state, id).detail.unwrap().retries, retries);
        assert!(paths.scratch.exists());
    }
    assert!(real_wine_command(&paths, &temp).arg("-k").status().unwrap().success());
    assert!(server.0.wait().unwrap().success());
    let record = read_json::<JobRecord>(&paths.log.join("job.json")).unwrap().unwrap();
    let expected = completed_result(&record).unwrap().encode().unwrap();
    let retry = recover_retry(&state, &coordinator(), id).unwrap();
    assert_eq!((retry.exit_code, retry.outcome, retry.case), (0, "released", 2));
    assert!(!retry.wine_stop.as_ref().unwrap().ran_wineserver);
    let output = serde_json::to_value(&retry).unwrap();
    assert_eq!(output["wine_stop"]["processes"], serde_json::json!([]));
    assert!(output["wine_stop"]["exit_code"].is_null());
    assert_eq!(output["result"]["sha256"], crate::sha256(&expected[..]).unwrap());
    assert_eq!(fs::read(&retry.result.unwrap().path).unwrap(), expected);
    assert!(!paths.job.exists());
    let ops = [
        Op::Intent,
        Op::Created,
        Op::Failed,
        Op::Failed,
        Op::Failed,
        Op::Removing,
        Op::Removed,
    ];
    assert_eq!(job_ops(&state, id), ops);
    assert!(state.scheduler().unwrap().recovery_errors.is_empty());
    assert_eq!(job_ops(&state, id), ops);
}

#[test]
#[cfg_attr(not(host_wineserver), ignore = "/usr/bin/wineserver is unavailable")]
fn wine_stop_modified_toolchain_keeps_live_prefix() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let id = &fixture.1;
    let digest = real_wine_toolchain(&state, true);
    let job = wine_job(&state, id, digest.clone());
    let paths = JobPaths::new(&state, id).unwrap();
    let temp = paths.scratch.join("tmp");
    let mut server = start_real_wine(&paths, &temp);
    assert!(
        job.finish(Status::Pass, "passed")
            .unwrap_err()
            .to_string()
            .contains("toolchain-unverified")
    );
    assert!(state.scheduler().unwrap().recovery_errors.contains_key(id));
    let event = latest_job(&state, id);
    let detail = event.detail.unwrap();
    assert_eq!(event.keep, Some(true));
    assert_eq!((detail.cause.as_str(), detail.digest), ("toolchain-unverified", digest));
    assert!(!detail.processes.is_empty());
    assert!(paths.scratch.exists());
    assert!(real_wine_command(&paths, &temp).arg("-k").status().unwrap().success());
    server.0.wait().unwrap();
}

fn kept_job(state: &State, id: &str, digest: String, published: bool) -> JobPaths {
    let mut job = wine_job(state, id, digest.clone());
    set_completion(&mut job.record, &mut job.result, Status::Pass, "passed");
    job.record.completed = Some(job.result.clone());
    state.json(job.paths.log.join("job.json"), &job.record).unwrap();
    fs::rename(job.paths.job.join("steps.jsonl"), job.paths.log.join("steps.jsonl")).unwrap();
    if published {
        write_result(state, &job.paths, &job.result).unwrap();
    }
    let mut event = latest_job(state, id);
    event.keep = Some(true);
    event.detail = Some(WineStopDetail {
        reason: "wine-stop".into(),
        cause: "server-alive".into(),
        digest,
        processes: vec![],
        message: "kept test job".into(),
        retries: 0,
    });
    state.ledger().unwrap().record(&mut event, Op::Failed).unwrap();
    JobPaths::new(state, id).unwrap()
}

#[test]
fn retry_releases_case_one_without_rewriting_result() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let id = &fixture.1;
    let paths = kept_job(&state, id, "0".repeat(64), true);
    let path = paths.run.join("result.json");
    let mut bytes = fs::read(&path).unwrap();
    bytes.extend_from_slice(b"   \n");
    state.write(&path, &bytes).unwrap();
    let inode = fs::metadata(&path).unwrap().ino();
    fs::remove_file(paths.job.join("job.lock")).unwrap();
    let result = recover_retry(&state, &coordinator(), id).unwrap();
    assert_eq!((result.case, result.outcome, result.exit_code), (1, "released", 0));
    assert_eq!(result.result.unwrap().sha256, crate::sha256(&bytes[..]).unwrap());
    assert_eq!(fs::read(&path).unwrap(), bytes);
    assert_eq!(fs::metadata(path).unwrap().ino(), inode);
    assert_eq!(
        job_ops(&state, id),
        [Op::Intent, Op::Created, Op::Failed, Op::Removing, Op::Removed]
    );
    assert_eq!(recover_retry(&state, &coordinator(), id).unwrap_err().code, 2);
}

#[test]
fn retry_refuses_ineligible_entries_and_held_lock() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let id = &fixture.1;
    let refuse = |caller: &Caller, id: &str, code, reason: &str| {
        let path = state.path("state/ledger.jsonl").unwrap();
        let before = fs::read(&path).ok();
        let error = recover_retry(&state, caller, id).unwrap_err();
        assert_eq!(error.code, code);
        assert!(error.reason.contains(reason), "{error:?}");
        assert_eq!(fs::read(path).ok(), before);
    };
    let caller = coordinator();
    refuse(&caller, "bad", 64, "invalid job ID");
    refuse(&caller, id, 2, "is not a job kept");
    let mut work = Event::path("work", id, &state.path("test-work").unwrap());
    work.keep = Some(true);
    state.ledger().unwrap().record(&mut work, Op::Failed).unwrap();
    refuse(&caller, id, 2, "is not a job kept");
    let finished_id = "test-20261204T041000Z-12345678";
    let job = state.scheduler().unwrap().create_admitted(spec(finished_id)).unwrap();
    job.finish(Status::Pass, "passed").unwrap();
    refuse(&caller, finished_id, 2, "is not a job kept");
    let paths = kept_job(&state, id, "0".repeat(64), false);
    let mut worker = coordinator();
    worker.role = Role::Worker;
    refuse(&worker, id, 2, "role");
    let lock = state.lock_existing_path(&paths.job.join("job.lock")).unwrap();
    refuse(&caller, id, 2, "job lock held");
    drop(lock);
    state.remove(&paths.job).unwrap();
    refuse(&caller, id, 2, "is missing");
}

#[test]
fn retry_child() {
    let Some(root) = std::env::var_os("ROUNDS_TEST_RECOVERY_ROOT") else {
        return;
    };
    let id = std::env::var("ROUNDS_TEST_JOB_ID").unwrap();
    let state = State::open(Path::new(&root)).unwrap();
    recover_retry(&state, &coordinator(), &id).unwrap();
}

#[test]
fn killed_retry_resumes_at_each_boundary() {
    for (stage, published) in [
        ("wine-spawned", false),
        ("wine-spawned", true),
        ("scratch-removed", false),
        ("result", false),
        ("removing", false),
    ] {
        let fixture = Fixture::new();
        let state = State::open(&fixture.0).unwrap();
        let id = &fixture.1;
        let digest = wine_toolchain(&state, "#!/bin/sh\nexec /usr/bin/sleep 300\n");
        let paths = kept_job(&state, id, digest, published);
        let result_path = paths.run.join("result.json");
        let before = published.then(|| {
            (
                fs::read(&result_path).unwrap(),
                fs::metadata(&result_path).unwrap().ino(),
            )
        });
        let matching = (stage == "wine-spawned").then(|| prefix_client(&paths, "300"));
        let marker = state.path("checkpoint").unwrap();
        let mut retry = checkpoint_child(&fixture, "retry_child", stage, &marker);
        wait_marker(&mut retry, &marker, stage);
        let cleanup = matching.as_ref().map(|_| {
            let directory = if published { &paths.job } else { &paths.log };
            let journal = read_lines::<Step>(&directory.join("steps.jsonl")).unwrap();
            MarkerCleanup(journal.last().unwrap().marker.clone().unwrap())
        });
        drop(retry);
        drop(matching);
        if stage == "removing" {
            assert!(state.scheduler().unwrap().recovery_errors.is_empty());
        } else {
            let output = recover_retry(&state, &coordinator(), id).unwrap();
            assert_eq!(
                output.case,
                if published || stage == "result" { 1 } else { 2 },
                "{stage}"
            );
            assert_eq!(output.exit_code, 0, "{stage}");
        }
        if let Some((bytes, inode)) = before {
            assert_eq!(fs::read(&result_path).unwrap(), bytes);
            assert_eq!(fs::metadata(&result_path).unwrap().ino(), inode);
        }
        if let Some(marker) = cleanup {
            assert!(marked_groups(&marker.0).unwrap().is_empty(), "{stage}");
        }
        assert!(!paths.job.exists(), "{stage}");
        assert_eq!(
            job_ops(&state, id),
            [Op::Intent, Op::Created, Op::Failed, Op::Removing, Op::Removed],
            "{stage}"
        );
    }
}

#[test]
fn status_lists_kept_and_internal_jobs_read_only() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let kept = kept_job(&state, &fixture.1, "0".repeat(64), false);
    let id = "test-20261204T041000Z-12345678";
    let scheduler = state.scheduler().unwrap();
    let job = scheduler.create_admitted(spec(id)).unwrap();
    drop(scheduler);
    let broken = job.paths.job.join("job.json");
    state.write(&broken, b"{").unwrap();
    let mut work = Event::path("work", "retained", &state.path("retained").unwrap());
    work.keep = Some(true);
    state.ledger().unwrap().record(&mut work, Op::Failed).unwrap();

    let ledger = state.ledger().unwrap();
    let locked = status(&state).unwrap();
    assert_eq!(locked.attention.len(), 2);
    drop(job);
    let actual = serde_json::to_value(status(&state).unwrap()).unwrap();
    let error = read_json::<JobRecord>(&broken).err().unwrap();
    let detail = ledger
        .events()
        .iter()
        .find(|event| event.kind == "job" && event.op == Op::Failed)
        .unwrap()
        .detail
        .as_ref()
        .unwrap();
    let mut attention = vec![
        serde_json::json!({"kind":"job", "id":fixture.1, "path":kept.job, "reason":"kept", "detail":detail}),
        serde_json::json!({"kind":"job", "id":id, "path":broken.parent(), "reason":"internal", "detail":{"message":error.to_string()}}),
    ];
    attention.sort_by(|a, b| a["id"].as_str().cmp(&b["id"].as_str()));
    attention
        .push(serde_json::json!({"kind":"work", "id":"retained", "path":work.path, "reason":"kept", "detail":null}));
    assert_eq!(
        actual,
        serde_json::json!({"schema":"rounds.status/1", "attention":attention, "exit_code":0})
    );
    assert_eq!(fs::read(&broken).unwrap(), b"{");
    drop(ledger);
    assert!(
        matches!(show_result(&state, &fixture.1), Err(err) if err.code == 2 && err.reason.contains("rounds recover --retry"))
    );
    recover_retry(&state, &coordinator(), &fixture.1).unwrap();
    assert!(matches!(show_result(&state, &fixture.1), Ok(ShownResult::Complete)));
}

#[test]
fn wine_steps_share_job_prefix_and_temp() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let scheduler = state.scheduler().unwrap();
    let mut job = scheduler.create_admitted(spec(&fixture.1)).unwrap();
    let scratch = &JobPaths::new(&state, &fixture.1).unwrap().scratch;
    for (name, side_home, wine) in [
        ("wine-first", None, true),
        ("wine-second", Some(scratch.join("verify/home")), true),
        ("host-only", None, false),
    ] {
        let mut step = LocalStep {
            wine,
            name: name.into(),
            program: "/bin/sh".into(),
            args: [
                "-c",
                r#"printf '%s\n' "$WINEPREFIX" "$TMPDIR" "$TMP" "$TEMP" "$HOME" > "$1""#,
                "wine-test",
                name,
            ]
            .into_iter()
            .map(Into::into)
            .collect(),
            env: vec![
                ("TMPDIR".into(), scratch.join(name).into()),
                ("WINEPREFIX".into(), scratch.join(name).into()),
            ],
            timeout: Duration::from_secs(2),
            failure: Status::Infra,
        };
        if let Some(home) = &side_home {
            step.env.push(("HOME".into(), home.into()));
        }
        assert!(
            matches!(job.run_step(&step, Path::new("/bin/bash")).unwrap(), StepOutcome::Exited(status) if status.success())
        );
        assert_eq!(
            fs::read_to_string(scratch.join(name)).unwrap(),
            format!(
                "{}\n{tmp}\n{tmp}\n{tmp}\n{}\n",
                if wine {
                    scratch.join("wine").display().to_string()
                } else {
                    String::new()
                },
                side_home.unwrap_or_else(|| scratch.join("home")).display(),
                tmp = scratch.join("tmp").display()
            )
        );
    }
    drop(scheduler);
    job.finish(Status::Pass, "passed").unwrap();
}

#[test]
fn wine_stop_uses_job_prefix_toolchain_and_journal() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let digest = wine_toolchain(&state, "#!/bin/sh\nexit 13\n");
    let mut job = wine_job(&state, &fixture.1, digest);
    assert!(!job.stop_wine().unwrap().ran_wineserver);
    let _client = prefix_client(&job.paths, "1");
    let report = job.stop_wine().unwrap();
    assert!(report.ran_wineserver);
    assert_eq!(report.exit_code, Some(13));
    assert!(report.cause.is_none());
    let steps = read_lines::<Step>(&job.paths.job.join("steps.jsonl")).unwrap();
    assert_eq!(steps.last().unwrap().step, "wineserver -k");
    assert_eq!(steps.last().unwrap().exit_code, Some(serde_json::json!(13)));
    job.finish(Status::Pass, "passed").unwrap();
}

#[test]
fn show_result_leaves_unfinished_job_to_recovery() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let id = &fixture.1;
    let scheduler = state.scheduler().unwrap();
    let partial = "test-20261204T041000Z-12345678";
    let paths = JobPaths::new(&state, partial).unwrap();
    let mut event = Event::path("job", partial, &paths.job);
    event.spec = Some(serde_json::to_value(Pending::from(&spec(partial))).unwrap());
    state.ledger().unwrap().record(&mut event, Op::Intent).unwrap();
    assert!(matches!(
        show_result(&state, partial),
        Ok(ShownResult::Pending { state: "admitted", .. })
    ));
    let job = scheduler.create_admitted(spec(id)).unwrap();
    assert!(matches!(
        show_result(&state, id),
        Ok(ShownResult::Pending { state: "admitted", .. })
    ));
    drop(job);
    assert!(matches!(show_result(&state, id), Ok(ShownResult::Pending { .. })));
    assert_eq!(job_ops(&state, id), [Op::Intent, Op::Created]);
    drop(scheduler);
    state.scheduler().unwrap();
    assert!(matches!(show_result(&state, id), Ok(ShownResult::Complete)));
}

#[test]
fn show_result_refuses_run_journaled_removing() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let id = &fixture.1;
    let scheduler = state.scheduler().unwrap();
    let job = scheduler.create_admitted(spec(id)).unwrap();
    drop(scheduler);
    job.finish(Status::Pass, "completed").unwrap();

    let paths = JobPaths::new(&state, id).unwrap();
    assert!(matches!(show_result(&state, id), Ok(ShownResult::Complete)));
    let mut ledger = state.ledger().unwrap();
    let mut event = ledger.current(&Event::path("run", id, &paths.run)).unwrap().clone();
    ledger.record(&mut event, Op::Removing).unwrap();
    drop(ledger);

    assert!(paths.run.join("result.json").is_file());
    assert!(matches!(
        show_result(&state, id),
        Err(error) if error.code == 2 && error.reason == "removed by gc; see the card comment"
    ));
}

#[test]
fn scheduler_recovery_cleans_orphan_card_temps() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let card = state.path("state/cards/457.json").unwrap();
    fs::create_dir_all(card.parent().unwrap()).unwrap();
    fs::write(&card, b"card snapshot").unwrap();
    let orphan = card.with_file_name("457.json.tmp.0.00000000");
    let active = card.with_file_name(format!("457.json.tmp.{}.00000000", std::process::id()));
    fs::write(&orphan, b"incomplete").unwrap();
    fs::write(&active, b"in progress").unwrap();

    drop(state.scheduler().unwrap());

    assert!(!orphan.exists(), "scheduler left an orphan card temp");
    assert_eq!(fs::read(active).unwrap(), b"in progress");
    assert_eq!(fs::read(card).unwrap(), b"card snapshot");
}

/// PT-15-8 review: a step HOME outside the job's scratch is refused before any spawn.
#[test]
fn step_home_outside_job_scratch_is_refused() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let scheduler = state.scheduler().unwrap();
    let mut job = scheduler.create_admitted(spec(&fixture.1)).unwrap();
    let paths = JobPaths::new(&state, &fixture.1).unwrap();
    let outside = state.path("home-outside-scratch").unwrap();
    let step = LocalStep {
        wine: true,
        name: "home-outside".into(),
        program: "/usr/bin/true".into(),
        args: Vec::new(),
        env: vec![("HOME".into(), outside.clone().into())],
        timeout: Duration::from_secs(2),
        failure: Status::Infra,
    };
    let error = job.run_step(&step, Path::new("/bin/bash")).unwrap_err();
    assert!(
        error.to_string().contains("step HOME must be inside job scratch"),
        "{error}"
    );
    assert!(!outside.exists());
    assert!(
        read_lines::<Step>(&paths.job.join("steps.jsonl"))
            .unwrap_or_default()
            .is_empty()
    );
    drop(scheduler);
    job.finish(Status::Pass, "passed").unwrap();
}

mod pt22 {
    use super::*;
    use crate::queue::{SlotBackend, SlotLeaseRecovery, schedule_with};
    use serde_json::{Value, json};
    use std::collections::BTreeSet;
    use std::sync::Mutex;
    use std::sync::atomic::{AtomicBool, AtomicUsize};

    const FIXTURE_TIMEOUT: Duration = Duration::from_secs(60);

    fn state(fixture: &Fixture) -> State {
        let state = State::open_with_registry(&fixture.0, Registry::new(vec![Box::new(SlotLeaseRecovery)])).unwrap();
        state
            .json(
                "state/custody.json",
                &json!({
                    "schema": "rounds.custody/1", "taken_utc": utc_now(), "agent": "fixture",
                    "reason": "offline test", "edi_seq": 1, "slots": ["c01", "c02", "c03", "c04"], "builder": "c00"
                }),
            )
            .unwrap();
        state
    }

    fn queued(index: u32) -> Pending {
        let id = format!("run-20261204T000000Z-{index:08x}");
        let mut spec = spec(&id);
        spec.kind = "run".into();
        Pending::from(&spec)
    }

    fn bind_fixture(job: &mut Job<'_>, slot: &str) -> io::Result<()> {
        let doc: Document = serde_json::from_str(include_str!("../../../../tests/fixtures/results/run.json"))?;
        let mut run = doc.run_block()?;
        run.slot = slot.into();
        job.record_binding(&doc.binding_block()?)?;
        job.result_mut().block.insert("run".into(), serde_json::to_value(run)?);
        if slot == "c01" {
            job.record_slot_reset(slot);
        }
        Ok(())
    }

    #[derive(Default)]
    struct Fake {
        active: Mutex<BTreeSet<String>>,
        start: Mutex<Vec<String>>,
        finished: AtomicUsize,
        release_c01_once: AtomicBool,
        release: AtomicBool,
    }

    impl SlotBackend for Fake {
        fn slots(&self) -> &[&str] {
            &["c01", "c02", "c03", "c04"]
        }

        fn run(&self, slot: &str, _: bool, job: &mut Job<'_>) -> io::Result<(Status, String)> {
            bind_fixture(job, slot)?;
            let deadline = Instant::now() + FIXTURE_TIMEOUT;
            assert!(self.active.lock().unwrap().insert(slot.into()), "two writers on {slot}");
            self.start.lock().unwrap().push(slot.into());
            while !(self.release.load(Ordering::Acquire)
                || slot == "c01" && self.release_c01_once.swap(false, Ordering::AcqRel))
            {
                assert!(Instant::now() < deadline, "worker on {slot} was never released");
                std::thread::sleep(Duration::from_millis(5));
            }
            assert!(self.active.lock().unwrap().remove(slot));
            self.finished.fetch_add(1, Ordering::Release);
            Ok((Status::Pass, "fixture complete".into()))
        }
    }

    fn measurement(memory: u64) -> Measurement {
        Measurement {
            cpu_percent: 5.0,
            cpus: 22,
            total_memory: 117 * GIB,
            available_memory: memory * GIB,
            free_bytes: 110 * GIB,
        }
    }

    #[test]
    fn four_distinct_slots_then_fifth_on_release() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let fake = Fake::default();
        {
            let scheduler = state.scheduler().unwrap();
            for index in 0..5 {
                scheduler.submit(queued(index), None).unwrap();
            }
        }
        let deadline = Instant::now() + FIXTURE_TIMEOUT;
        let mut released_c01 = false;
        schedule_with(&state, &fake, || Ok(measurement(110)), &mut || {
            let count = fake.start.lock().unwrap().len();
            if count == 4 && !released_c01 {
                assert_eq!(fake.active.lock().unwrap().len(), 4);
                for slot in ["c01", "c02", "c03", "c04"] {
                    assert!(
                        matches!(
                            state.lock(&format!("slot-{slot}"), Duration::ZERO),
                            Err(error) if error.kind() == io::ErrorKind::TimedOut
                        ),
                        "worker failed to lock {slot}"
                    );
                }
                let listing = serde_json::to_value(state.scheduler()?.listing(false)?)?;
                assert_eq!(listing["waiting"].as_array().unwrap().len(), 1);
                assert_eq!(listing["running"].as_array().unwrap().len(), 4);
                released_c01 = true;
                fake.release_c01_once.store(true, Ordering::Release);
            }
            if count == 5 {
                fake.release.store(true, Ordering::Release);
                return Ok(false);
            }
            if Instant::now() >= deadline {
                fake.release.store(true, Ordering::Release);
                panic!("fifth job did not start after a slot became free");
            }
            Ok(true)
        })
        .unwrap();
        let started = fake.start.lock().unwrap();
        assert!(released_c01);
        assert_eq!(started[4], "c01");
        let listing = serde_json::to_value(state.scheduler().unwrap().listing(true).unwrap()).unwrap();
        let results = listing["finished"].as_array().unwrap();
        assert_eq!(results.len(), 5);
        assert!(results.iter().all(|row| row["exit_code"] == 0));
        for row in results {
            let result = finished_result(&state, row);
            assert!(result["admission"]["edi"].is_null());
            assert_eq!(result["admission"]["job_dir_gib_max"], 10.0);
        }
    }

    #[test]
    fn pressure_keeps_job_waiting() {
        for measured in [
            measurement(5),
            Measurement {
                cpu_percent: 86.0,
                ..measurement(110)
            },
            Measurement {
                free_bytes: 99 * GIB,
                ..measurement(110)
            },
        ] {
            let fixture = Fixture::new();
            let state = state(&fixture);
            let fake = Fake::default();
            fake.release.store(true, Ordering::Release);
            state.scheduler().unwrap().submit(queued(0), None).unwrap();
            let mut polls = 0;
            schedule_with(&state, &fake, || Ok(measured.clone()), &mut || {
                polls += 1;
                Ok(polls < 3)
            })
            .unwrap();
            assert!(
                fake.start.lock().unwrap().is_empty(),
                "admitted under resource pressure"
            );
            let listing = serde_json::to_value(state.scheduler().unwrap().listing(true).unwrap()).unwrap();
            assert_eq!(listing["waiting"].as_array().unwrap().len(), 1);
            assert!(listing["finished"].as_array().unwrap().is_empty());
        }
    }

    #[test]
    fn priority_fifo_and_waiting_cancellation() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let scheduler = state.scheduler().unwrap();
        let caller = queued(0).caller;
        let coordinator = Caller {
            role: Role::Coordinator,
            ..caller.clone()
        };
        scheduler.submit(queued(5), None).unwrap();
        scheduler.submit(queued(6), None).unwrap();
        scheduler.submit(queued(4), Some(9)).unwrap();
        let listing = serde_json::to_value(scheduler.listing(false).unwrap()).unwrap();
        let waiting = listing["waiting"].as_array().unwrap();
        for (row, index) in waiting.iter().zip([4, 5, 6]) {
            assert_eq!(row["job_id"], queued(index).job_id);
            assert_eq!(row["admission"], Value::Null);
        }
        assert!(scheduler.priority(&caller, &queued(5).job_id, 9).is_err());
        scheduler.priority(&coordinator, &queued(5).job_id, 9).unwrap();
        let owner = Caller {
            role: Role::Owner,
            agent: "owner".into(),
            ..caller.clone()
        };
        scheduler.priority(&owner, &queued(6).job_id, 8).unwrap();
        let publisher = Caller {
            role: Role::Publisher,
            ..caller.clone()
        };
        assert!(scheduler.cancel(&publisher, &queued(4).job_id).is_err());
        assert!(
            scheduler
                .cancel(
                    &Caller {
                        agent: "other".into(),
                        ..caller.clone()
                    },
                    &queued(4).job_id
                )
                .is_err()
        );
        scheduler.cancel(&caller, &queued(4).job_id).unwrap();
        drop(scheduler);
        let listing = serde_json::to_value(state.scheduler().unwrap().listing(true).unwrap()).unwrap();
        assert_eq!(listing["waiting"][0]["job_id"], queued(5).job_id);
        assert_eq!(listing["waiting"][1]["job_id"], queued(6).job_id);
        assert!(listing["finished"].as_array().unwrap().is_empty());
    }

    fn prepared(kind: &str, index: u32, request: Value) -> Pending {
        let mut queued = queued(index);
        queued.job_id = queued.job_id.replacen("run-", &format!("{kind}-"), 1);
        queued.kind = kind.into();
        queued.request = request;
        queued
    }

    struct AllKinds {
        state: State,
        host_refused: bool,
        observed: Mutex<Vec<String>>,
    }

    impl SlotBackend for AllKinds {
        fn slots(&self) -> &[&str] {
            &["c04", "c02", "c03", "c01"]
        }

        fn supports(&self, _: &str) -> bool {
            true
        }

        fn run(&self, slot: &str, reset: bool, job: &mut Job<'_>) -> io::Result<(Status, String)> {
            bind_fixture(job, slot)?;
            assert_eq!(slot, "c01");
            assert!(reset);
            Ok((Status::Pass, "fixture".into()))
        }

        fn execute(&self, slots: &[crate::queue::LeasedSlot], job: &mut Job<'_>) -> io::Result<(Status, String)> {
            let kind = job.result_mut().kind.clone();
            self.observed.lock().unwrap().push(kind.clone());
            assert!(
                slots
                    .iter()
                    .all(|slot| slot_state(&self.state, &slot.slot)["state"] == "leased")
            );
            match kind.as_str() {
                "run" => self.run(&slots[0].slot, slots[0].reset, job),
                "base" => {
                    assert_eq!(
                        slots.iter().map(|slot| slot.slot.as_str()).collect::<Vec<_>>(),
                        ["c01", "c02", "c03", "c04"]
                    );
                    assert!(slots.iter().all(|slot| !slot.reset));
                    if self.host_refused {
                        job.record_base_host_refusal("slot c03 is not shut off");
                    }
                    Ok((Status::Infra, "fixture base refusal".into()))
                }
                "child" => {
                    let action = job.result_mut().request["action"].as_str().unwrap().to_owned();
                    assert_eq!(slots[0].reset, action == "reset");
                    Ok((Status::Infra, "fixture child exit".into()))
                }
                _ => {
                    assert!(slots.is_empty());
                    Ok((Status::Infra, "fixture slotless exit".into()))
                }
            }
        }
    }

    fn set_needs_reset(state: &State, slot: &str) {
        state
            .json(
                format!("state/slots/{slot}.json"),
                &json!({
                    "schema":"rounds.slot/1", "slot":slot, "state":"needs-reset", "updated_utc":utc_now()
                }),
            )
            .unwrap();
    }

    fn dispatch_once(state: &State, backend: &impl SlotBackend) {
        let mut first = true;
        crate::queue::schedule_with_sample(
            state,
            backend,
            || {
                // Sampling would time out here if dispatch already held the lock.
                drop(state.lock("scheduler", Duration::ZERO)?);
                Ok(())
            },
            |()| Ok(Some(measurement(110))),
            &mut || Ok(std::mem::take(&mut first)),
        )
        .unwrap();
    }

    #[test]
    fn base_admits_all_slots_and_restores_admission_only_after_host_exit_two() {
        for host_refused in [true, false] {
            let fixture = Fixture::new();
            let state = state(&fixture);
            let backend = AllKinds {
                state: self::state(&fixture),
                host_refused,
                observed: Mutex::new(Vec::new()),
            };
            set_needs_reset(&state, "c02");
            let scheduler = state.scheduler().unwrap();
            let base = prepared("base", 9, json!({"recipe":"fixture"}));
            scheduler.submit(base.clone(), None).unwrap();
            scheduler.submit(queued(7), None).unwrap();
            drop(scheduler);
            dispatch_once(&state, &backend);
            assert_eq!(*backend.observed.lock().unwrap(), ["base"]);
            assert_eq!(slot_state(&state, "c02")["state"], "needs-reset");
            for slot in ["c01", "c03", "c04"] {
                assert_eq!(
                    slot_state(&state, slot)["state"],
                    if host_refused { "free" } else { "needs-reset" }
                );
            }
            let archived: Value = read_json(&state.path(format!("runs/{}/logs/job.json", base.job_id)).unwrap())
                .unwrap()
                .unwrap();
            assert_eq!(
                archived["admitted_slot_states"],
                json!({
                    "c01":"free", "c02":"needs-reset", "c03":"free", "c04":"free"
                })
            );
        }
    }

    #[test]
    fn base_slot_write_error_leaves_only_the_failed_record_leased() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let pending = prepared("base", 10, json!({}));
        state.scheduler().unwrap().submit(pending.clone(), None).unwrap();
        let marker = fixture.0.join("checkpoint");
        let stage = "queue-before-slot-release";
        let mut child = checkpoint_child(&fixture, "pt22::base_slot_write_error_child", stage, &marker);
        wait_marker(&mut child, &marker, stage);
        let slot = state.path("state/slots/c02.json").unwrap();
        let retained = slot.with_extension("retained");
        fs::rename(&slot, &retained).unwrap();
        fs::create_dir(&slot).unwrap();
        fs::write(marker.with_extension("resume"), b"").unwrap();
        assert!(child.0.wait().unwrap().success());
        fs::remove_dir(&slot).unwrap();
        fs::rename(retained, slot).unwrap();
        assert_eq!(slot_state(&state, "c02")["lease_job"], pending.job_id);
        for slot in ["c01", "c03", "c04"] {
            assert_eq!(slot_state(&state, slot)["state"], "free", "{slot}");
        }
        drop(state.scheduler().unwrap());
        assert_eq!(slot_state(&state, "c02")["state"], "needs-reset");
    }

    #[test]
    fn base_slot_write_error_child() {
        let Some(root) = std::env::var_os("ROUNDS_TEST_RECOVERY_ROOT") else {
            return;
        };
        let state = State::open(Path::new(&root)).unwrap();
        let backend = AllKinds {
            state: State::open(Path::new(&root)).unwrap(),
            host_refused: true,
            observed: Mutex::new(Vec::new()),
        };
        let mut first = true;
        let error = schedule_with(&state, &backend, || Ok(measurement(110)), &mut || {
            Ok(std::mem::take(&mut first))
        })
        .unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::IsADirectory);
    }

    #[test]
    fn blocked_base_drains_slots_but_leaves_slotless_build_eligible() {
        for c04 in ["available", "corrupt", "quarantined"] {
            let fixture = Fixture::new();
            let state = state(&fixture);
            let backend = AllKinds {
                state: self::state(&fixture),
                host_refused: false,
                observed: Mutex::new(Vec::new()),
            };
            let busy = state.lock("slot-c02", Duration::ZERO).unwrap();
            set_needs_reset(&state, "c01");
            match c04 {
                "corrupt" => state.write("state/slots/c04.json", b"{bad").unwrap(),
                "quarantined" => state
                    .json(
                        "state/slots/c04.json",
                        &json!({
                            "schema":"rounds.slot/1", "slot":"c04", "state":"quarantined", "updated_utc":utc_now(),
                            "quarantine":{"reason":"fixture", "at_utc":utc_now()}
                        }),
                    )
                    .unwrap(),
                _ => {}
            }
            let scheduler = state.scheduler().unwrap();
            scheduler.submit(prepared("base", 9, json!({})), None).unwrap();
            scheduler.submit(queued(7), None).unwrap();
            scheduler.submit(prepared("build", 6, json!({})), None).unwrap();
            drop(scheduler);
            dispatch_once(&state, &backend);
            drop(busy);
            let mut observed = backend.observed.into_inner().unwrap();
            observed.sort();
            if c04 == "available" {
                assert_eq!(observed, ["build"]);
                assert_eq!(slot_state(&state, "c01")["state"], "needs-reset");
            } else {
                assert_eq!(observed, ["build", "run"], "{c04}");
                assert_eq!(slot_state(&state, "c01")["state"], "free", "completed reset");
            }
            if c04 == "corrupt" {
                assert_eq!(fs::read(state.path("state/slots/c04.json").unwrap()).unwrap(), b"{bad");
            }
        }
    }

    #[test]
    fn local_child_stop_bypasses_waiting_base_and_local_waiter_keeps_its_sequence() {
        use std::os::fd::AsRawFd;
        use std::os::unix::net::UnixListener;
        let fixture = Fixture::new();
        let state = state(&fixture);
        let backend = AllKinds {
            state: self::state(&fixture),
            host_refused: false,
            observed: Mutex::new(Vec::new()),
        };
        let dir = fs::File::open(state.path("state").unwrap()).unwrap();
        let serve = state.lock("serve", Duration::ZERO).unwrap();
        let listener = UnixListener::bind(format!("/proc/self/fd/{}/rounds.sock", dir.as_raw_fd())).unwrap();
        let measure = || Ok((state.scheduler()?, Some(measurement(110))));
        let base = prepared("base", 9, json!({"recipe":"fixture"}));
        let queued = crate::queue::submit_background(&state, base.clone(), None).unwrap();
        assert_eq!(queued["queue_position"], 1);
        assert_eq!(queued["exit_code"], 7);
        let child = prepared("child", 8, json!({"slot":"c03", "action":"reset"}));
        let refusal = crate::queue::run_local_with(&state, &backend, child.clone(), None, measure, || unreachable!())
            .unwrap_err();
        assert!(refusal.to_string().contains("slot c03 is wanted by waiting job"));
        set_needs_reset(&state, "c03");
        let stopped = crate::queue::run_local_with(
            &state,
            &backend,
            prepared("child", 7, json!({"slot":"c03", "action":"stop"})),
            None,
            || Ok((state.scheduler()?, None)),
            || unreachable!(),
        )
        .unwrap();
        assert_eq!(stopped.summary, "fixture child exit");
        assert_eq!(stopped.admission.cpu_percent, None);
        assert_eq!(stopped.admission.planned.cpus, 0);
        state.scheduler().unwrap().cancel(&coordinator(), &base.job_id).unwrap();
        let samples = std::cell::Cell::new(0);
        let build = prepared("build", 6, json!({}));
        let result = crate::queue::run_local_with(
            &state,
            &backend,
            build,
            None,
            || {
                let attempt = samples.replace(samples.get() + 1);
                assert!(attempt < 2, "local waiter lost its ordering");
                Ok((
                    state.scheduler()?,
                    // The retry has room for one build, so the saved sequence matters.
                    Some(measurement(if attempt == 0 { 5 } else { 30 })),
                ))
            },
            || {
                state
                    .scheduler()
                    .unwrap()
                    .submit(prepared("build", 5, json!({})), None)
                    .unwrap()
            },
        )
        .unwrap();
        assert_eq!(result.infra_events[0].step, "admission");
        assert_eq!(result.infra_events[0].detail["last_reason"], "memory");
        let local = prepared("run", 11, json!({"slot":"c01"}));
        let waiting = prepared("run", 12, json!({"slot":"c01"}));
        let samples = std::cell::Cell::new(0);
        let retries = std::cell::Cell::new(0);
        crate::queue::run_local_with(
            &state,
            &backend,
            local,
            None,
            || {
                let attempt = samples.replace(samples.get() + 1);
                assert!(attempt < 3, "equal-sequence waiter never made progress");
                Ok((
                    state.scheduler()?,
                    Some(measurement(if attempt == 0 { 5 } else { 110 })),
                ))
            },
            || {
                let scheduler = state.scheduler().unwrap();
                let attempt = retries.replace(retries.get() + 1);
                if attempt == 0 {
                    set_needs_reset(&state, "c01");
                    scheduler.submit(waiting.clone(), None).unwrap();
                    let host: Value = read_json(&state.path("state/host.json").unwrap()).unwrap().unwrap();
                    let path = format!("state/queue/{}.json", waiting.job_id);
                    let mut entry: Value = read_json(&state.path(&path).unwrap()).unwrap().unwrap();
                    entry["queue_seq"] = json!(host["queue_seq_next"].as_u64().unwrap() - 2);
                    state.json(path, &entry).unwrap();
                } else {
                    scheduler.cancel(&coordinator(), &waiting.job_id).unwrap();
                }
            },
        )
        .unwrap();
        assert_eq!(retries.get(), 2, "local job passed an equal-sequence waiter");
        let scheduler = state.scheduler().unwrap();
        scheduler.submit(prepared("build", 13, json!({})), Some(9)).unwrap();
        drop(scheduler);
        crate::queue::run_local_with(
            &state,
            &backend,
            prepared("build", 14, json!({})),
            None,
            measure,
            || panic!("headroom allows both the waiting and local builds"),
        )
        .unwrap();
        drop(listener);
        drop(serve);
        crate::queue::run_local_with(&state, &backend, child, None, measure, || unreachable!()).unwrap();
        let err = crate::queue::submit_background(&state, prepared("base", 10, json!({})), None).unwrap_err();
        assert_eq!(err.kind(), io::ErrorKind::PermissionDenied);
    }

    #[test]
    fn listing_limits_finished_to_the_newest_two_hundred() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        for index in 0..201 {
            let id = queued(index).job_id;
            let at = crate::state::utc_at(std::time::UNIX_EPOCH + Duration::from_secs(u64::from(index)));
            state
                .json(
                    format!("runs/{id}/result.json"),
                    &json!({"job_id":id, "kind":"run", "status":"pass", "exit_code":0, "finished_utc":at}),
                )
                .unwrap();
        }
        let listing = serde_json::to_value(state.scheduler().unwrap().listing(true).unwrap()).unwrap();
        let finished = listing["finished"].as_array().unwrap();
        assert_eq!(finished.len(), 200);
        for (row, index) in finished.iter().zip((1..=200).rev()) {
            assert_eq!(row["job_id"], queued(index).job_id);
        }
    }

    #[test]
    fn cancel_refuses_locked_job_without_live_record() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let id = &fixture.1;
        let scheduler = state.scheduler().unwrap();
        let _job = scheduler.create_admitted(spec(id)).unwrap();
        state.remove(format!("jobs/{id}/job.json")).unwrap();
        let error = scheduler.cancel(&coordinator(), id).unwrap_err();
        assert_eq!(error.to_string(), format!("{id} finished"));
        assert!(!state.path("state/audit.jsonl").unwrap().exists());
        assert!(!state.path(format!("jobs/{id}/cancel")).unwrap().exists());
    }

    #[test]
    fn quarantine_copies_xid_to_slot_record() {
        struct Xid;

        impl SlotBackend for Xid {
            fn slots(&self) -> &[&str] {
                &["c01"]
            }

            fn run(&self, slot: &str, _: bool, job: &mut Job<'_>) -> io::Result<(Status, String)> {
                bind_fixture(job, slot)?;
                job.result_mut().block.get_mut("run").unwrap()["quarantine"] = json!({
                    "reason": "xid", "xid": 31, "pid": null, "mdev": null, "journal": null
                });
                Ok((Status::Quarantined, "fixture Xid".into()))
            }
        }

        let fixture = Fixture::new();
        let state = state(&fixture);
        state.scheduler().unwrap().submit(queued(0), None).unwrap();
        dispatch_once(&state, &Xid);
        let slot = slot_state(&state, "c01");
        assert_eq!(slot["state"], "quarantined");
        assert_eq!(slot["quarantine"]["xid"], 31);
    }

    #[test]
    fn queue_sequence_recovers_high_water_mark_and_orders_legacy_first() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let scheduler = state.scheduler().unwrap();
        scheduler.submit(queued(9), None).unwrap();
        scheduler.submit(queued(8), None).unwrap();
        state.remove("state/host.json").unwrap();
        scheduler.submit(queued(7), None).unwrap();
        scheduler.submit(queued(6), None).unwrap();
        let path = format!("state/queue/{}.json", queued(6).job_id);
        let mut legacy: Value = read_json(&state.path(&path).unwrap()).unwrap().unwrap();
        legacy.as_object_mut().unwrap().remove("queue_seq");
        state.json(path, &legacy).unwrap();
        let listing = serde_json::to_value(scheduler.listing(false).unwrap()).unwrap();
        for (position, (index, seq)) in [(6, None), (9, Some(1)), (8, Some(2)), (7, Some(3))]
            .into_iter()
            .enumerate()
        {
            let item = &listing["waiting"][position];
            assert_eq!(item["job_id"], queued(index).job_id);
            assert_eq!(item["queue_seq"].as_u64(), seq);
            assert_eq!(item["queue_position"], position + 1);
        }
    }

    #[test]
    fn terminal_ledger_record_cannot_be_retried_with_a_queue_file() {
        for terminal in [Op::Created, Op::Removed] {
            let fixture = Fixture::new();
            let state = state(&fixture);
            let scheduler = state.scheduler().unwrap();
            let document = spec(&fixture.1);
            scheduler.submit(Pending::from(&document), None).unwrap();
            let path = state.path(format!("jobs/{}", fixture.1)).unwrap();
            let mut event = Event::path("job", &fixture.1, &path);
            state.ledger().unwrap().record(&mut event, terminal).unwrap();
            assert!(scheduler.create_admitted(document).is_err());
        }
    }

    #[test]
    fn recent_file_drives_admission_and_excludes_expired_or_dead_jobs() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let job = state.scheduler().unwrap().create_admitted(spec(&fixture.1)).unwrap();
        let cutoff = crate::state::utc_at(std::time::SystemTime::now() - Duration::from_secs(120));
        state
            .json(
                "state/recent-admissions.json",
                &json!({
                    "schema": "rounds.recent/1",
                    "entries": [
                        {"job_id": fixture.1, "step":"admission", "at_utc": utc_now(), "cpus": 22, "mem_gib": 0},
                        {"job_id": fixture.1, "step":"old-step", "at_utc":cutoff, "cpus": 4, "mem_gib": 8},
                        {"job_id":queued(1).job_id, "step":"admission", "at_utc":utc_now(), "cpus":4, "mem_gib":8}
                    ]
                }),
            )
            .unwrap();
        assert_eq!(crate::admission::Recent::read(&state).unwrap().bounds().len(), 1);
        let bounds = crate::admission::Recent::read(&state).unwrap().bounds();
        assert_eq!(
            measurement(110)
                .evaluate_with_reason(Bounds { cpus: 0, mem_gib: 0 }, &bounds, 0)
                .0,
            Some("cpu")
        );
        drop(job);
        assert!(crate::admission::Recent::read(&state).unwrap().bounds().is_empty());
    }

    #[test]
    fn corrupt_recent_admissions_is_reported_without_stopping_dispatch() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let backend = Fake {
            release: AtomicBool::new(true),
            ..Fake::default()
        };
        state.write("state/recent-admissions.json", b"{bad").unwrap();
        let report = super::super::status(&state).unwrap();
        assert!(report.attention.iter().any(|item| item.id == "recent-admissions"));
        state.scheduler().unwrap().submit(queued(0), None).unwrap();
        dispatch_once(&state, &backend);
        assert!(
            state
                .path(format!("runs/{}/result.json", queued(0).job_id))
                .unwrap()
                .exists()
        );
    }

    #[test]
    fn a_build_admitted_by_the_cli_after_serve_sees_that_job_in_recent_admitted() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let fake = Fake::default();
        let id = queued(0).job_id;
        state.scheduler().unwrap().submit(queued(0), None).unwrap();
        let deadline = Instant::now() + FIXTURE_TIMEOUT;
        let mut check = None;
        let cli = prepared("build", 2, json!({}));
        schedule_with(&state, &fake, || Ok(measurement(110)), &mut || {
            if fake.start.lock().unwrap().is_empty() && Instant::now() < deadline {
                return Ok(true);
            }
            let mut document = spec(&cli.job_id);
            document.kind = cli.kind.clone();
            let build = state.scheduler()?.create_admitted(document)?;
            check = Some(crate::admission::check_with(
                &state,
                &cli.job_id,
                "build",
                Bounds { cpus: 4, mem_gib: 8 },
                None,
                || Ok(Duration::MAX),
                (
                    |_| {
                        Ok(CpuSample {
                            percent: 5.0,
                            cpus: 22,
                            ended: Instant::now(),
                        })
                    },
                    Measurement::read,
                ),
            ));
            drop(build);
            fake.release.store(true, Ordering::Release);
            Ok(false)
        })
        .unwrap();
        let crate::admission::Decision::Admitted(admission) = check.unwrap().unwrap() else {
            panic!("build admission was refused");
        };
        assert_eq!(admission.recent_admitted, [id, cli.job_id]);
    }

    #[test]
    fn utc_reader_rejects_noncanonical_calendar_dates() {
        assert!(crate::state::parse_utc_seconds("2026-02-31T00:00:00Z").is_none());
        assert!(crate::state::parse_utc_seconds("2026-12-04X00:00:00Z").is_none());
    }

    #[test]
    fn queue_crash_child() {
        let Some(root) = std::env::var_os("PT22_TEST_ROOT") else {
            return;
        };
        let state = State::open(Path::new(&root)).unwrap();
        match std::env::var("PT22_TEST_OPERATION").unwrap().as_str() {
            "submit" => state.scheduler().unwrap().submit(queued(0), None).unwrap(),
            "priority" => {
                let coordinator = Caller {
                    role: Role::Coordinator,
                    ..queued(0).caller
                };
                state
                    .scheduler()
                    .unwrap()
                    .priority(&coordinator, &queued(0).job_id, 9)
                    .unwrap();
            }
            "cancel" => state
                .scheduler()
                .unwrap()
                .cancel(&queued(0).caller, &queued(0).job_id)
                .unwrap(),
            "cancel-running" => {
                let id = std::env::var("PT22_TEST_JOB_ID").unwrap();
                state.scheduler().unwrap().cancel(&coordinator(), &id).unwrap();
            }
            "start-local" => {
                let id = std::env::var("PT22_TEST_JOB_ID").unwrap();
                state.scheduler().unwrap().create_admitted(spec(&id)).unwrap();
            }
            "xid-lease" => {
                struct Interrupted<'a>(&'a State);
                impl SlotBackend for Interrupted<'_> {
                    fn slots(&self) -> &[&str] {
                        &["c01"]
                    }
                    fn run(&self, slot: &str, _: bool, job: &mut Job<'_>) -> io::Result<(Status, String)> {
                        bind_fixture(job, slot)?;
                        crate::host::xid::preserve(
                            self.0,
                            &job.result_mut().job_id,
                            "xid-unattributed",
                            None,
                            "test journal",
                        )?;
                        Ok((Status::Infra, "interrupted".into()))
                    }
                }
                schedule_with(&state, &Interrupted(&state), || Ok(measurement(110)), &mut || Ok(true)).unwrap();
            }
            "lease" => schedule_with(
                &state,
                &Fake {
                    release: AtomicBool::new(true),
                    ..Fake::default()
                },
                || Ok(measurement(110)),
                &mut || Ok(true),
            )
            .unwrap(),
            _ => panic!("unknown queue operation"),
        }
        panic!("checkpoint was not reached");
    }

    #[test]
    fn recovers_completed_quarantine_after_end_one() {
        for retained_resource in [false, true] {
            let fixture = Fixture::new();
            let state = state(&fixture);
            let id = queued(0).job_id;
            state.scheduler().unwrap().submit(queued(0), None).unwrap();
            let paths = JobPaths::new(&state, &id).unwrap();
            let marker = fixture.0.join("checkpoint");
            let mut child = ChildCleanup(
                Command::new(std::env::current_exe().unwrap())
                    .args(["--exact", "job::tests::pt22::queue_crash_child"])
                    .env("PT22_TEST_ROOT", &fixture.0)
                    .env("PT22_TEST_OPERATION", "xid-lease")
                    .env("ROUNDS_TEST_CHECKPOINT", "end-1-written")
                    .env("ROUNDS_TEST_MARKER", &marker)
                    .stdout(Stdio::null())
                    .spawn()
                    .unwrap(),
            );
            wait_marker(&mut child, &marker, "end-1-written");
            child.0.kill().unwrap();
            child.0.wait().unwrap();
            assert!(!paths.run.join("result.json").exists());
            let record_path = paths.job.join("job.json");
            let mut record: JobRecord = read_json(&record_path).unwrap().unwrap();
            assert_eq!(record.state, "done:quarantined");
            if retained_resource {
                record.resources.push(Resource {
                    kind: "slot-lease".into(),
                    slot: "c01".into(),
                    since_utc: utc_now(),
                });
                state.json(&record_path, &record).unwrap();
            }
            let scheduler = state.scheduler().unwrap();
            assert!(scheduler.recovery_errors.is_empty(), "{:?}", scheduler.recovery_errors);
            let result = verified_run(&state, &id);
            assert_eq!(result.status, Status::Quarantined);
            assert_eq!(slot_state(&state, "c01")["state"], "quarantined");
        }
    }

    #[test]
    fn recovers_atomic_queue_and_dead_lease() {
        for (operation, checkpoint, priority, finished) in [
            ("submit", "queue-sequence", None, false),
            ("submit", "queue-submitted", Some(5), false),
            ("priority", "atomic-before-rename", Some(5), false),
            ("priority", "atomic-after-rename", Some(9), false),
            ("cancel", "queue-cancel-audited", None, false),
            ("lease", "intent", Some(5), false),
            ("lease", "mkdir", None, true),
            ("lease", "locked", None, true),
            ("lease", "admitted", None, true),
            ("lease", "created", None, true),
            ("lease", "queue-resource-recorded", None, true),
            ("lease", "queue-leased", None, true),
            ("lease", "queue-before-slot-release", None, true),
            ("lease", "end-5-locked", None, true),
            ("start-local", "mkdir", None, true),
        ] {
            let fixture = Fixture::new();
            let state = state(&fixture);
            if operation == "start-local" {
                state
                    .scheduler()
                    .unwrap()
                    .submit(Pending::from(&spec(&fixture.1)), None)
                    .unwrap();
                let path = format!("state/queue/{}.json", fixture.1);
                let mut value: Value = read_json(&state.path(&path).unwrap()).unwrap().unwrap();
                let utc = utc_now();
                value["wait"] = json!({"first_utc": utc, "last_utc": utc, "count": 1, "last_reason": "memory"});
                state.json(path, &value).unwrap();
            } else if operation != "submit" {
                state.scheduler().unwrap().submit(queued(0), None).unwrap();
            }
            if operation == "lease" {
                let mut first = true;
                schedule_with(&state, &Fake::default(), || Ok(measurement(5)), &mut || {
                    Ok(std::mem::take(&mut first))
                })
                .unwrap();
            }
            let marker = fixture.0.join("checkpoint");
            let mut child = Command::new(std::env::current_exe().unwrap())
                .args(["--exact", "job::tests::pt22::queue_crash_child"])
                .env("PT22_TEST_ROOT", &fixture.0)
                .env("PT22_TEST_OPERATION", operation)
                .env("PT22_TEST_JOB_ID", &fixture.1)
                .env("ROUNDS_TEST_CHECKPOINT", checkpoint)
                .env("ROUNDS_TEST_MARKER", &marker)
                .stdout(Stdio::null())
                .spawn()
                .unwrap();
            let deadline = Instant::now() + FIXTURE_TIMEOUT;
            let reached_checkpoint = || fs::read_to_string(&marker).as_deref().ok() == Some(checkpoint);
            while !reached_checkpoint() && Instant::now() < deadline && child.try_wait().unwrap().is_none() {
                std::thread::sleep(Duration::from_millis(5));
            }
            let reached = marker.exists();
            let release_unlocked =
                reached && checkpoint == "queue-before-slot-release" && state.lock("scheduler", Duration::ZERO).is_ok();
            let _ = child.kill();
            child.wait().unwrap();
            assert!(reached, "{operation} did not reach {checkpoint}");
            assert!(!release_unlocked, "slot release must hold scheduler");
            if checkpoint == "queue-leased" {
                let id = queued(0).job_id;
                let paths = JobPaths::new(&state, &id).unwrap();
                wait_for_job_unlock(&state, &paths.job);
                assert!(!paths.run.join("result.json").exists());
                let attention = super::super::status(&state).unwrap().attention;
                assert!(
                    attention.iter().any(|entry| entry.kind == "job"
                        && entry.id == id
                        && entry.reason == "internal"
                        && entry
                            .detail
                            .as_ref()
                            .is_some_and(|detail| detail["message"] == "run interrupted before binding was recorded")),
                    "missing interruption attention for {id}"
                );
            }
            for _ in 0..2 {
                let scheduler = state.scheduler().unwrap();
                assert!(
                    scheduler.recovery_errors.is_empty(),
                    "{checkpoint}: {:?}",
                    scheduler.recovery_errors
                );
                if operation == "lease"
                    && finished
                    && !matches!(checkpoint, "queue-before-slot-release" | "end-5-locked")
                {
                    let result = verified_run(&state, &queued(0).job_id);
                    // Before the ledger created line, recovery has only the intent spec;
                    // the slot was selected but never leased (admit leases after creation).
                    let slot = if matches!(checkpoint, "mkdir" | "locked" | "admitted") {
                        ""
                    } else {
                        "c01"
                    };
                    assert_unbound_run(&result, slot);
                    assert!(result.infra_events.iter().any(|event| event.kind == "tool-recovered"));
                    assert!(!state.path(format!("jobs/{}", result.job_id)).unwrap().exists());
                    if checkpoint == "queue-resource-recorded" || checkpoint == "queue-leased" {
                        assert!(slot_state(&state, "c01")["lease_job"].is_null());
                    }
                }
                let listing = serde_json::to_value(scheduler.listing(true).unwrap()).unwrap();
                assert_eq!(
                    listing["waiting"][0]["priority"].as_u64(),
                    priority,
                    "{operation}/{checkpoint}"
                );
                assert_eq!(
                    !listing["finished"].as_array().unwrap().is_empty(),
                    finished,
                    "{operation}/{checkpoint}"
                );
                if operation == "lease" || operation == "start-local" {
                    if finished {
                        let result = finished_result(&state, &listing["finished"][0]);
                        let events = result["infra_events"].as_array().unwrap();
                        let waits: Vec<_> = events
                            .iter()
                            .filter(|event| event["kind"] == "admission-wait")
                            .collect();
                        assert_eq!(waits.len(), 1, "{checkpoint}");
                        assert_eq!(waits[0]["detail"]["count"], 1);
                    } else if priority.is_some() {
                        assert_eq!(listing["waiting"][0]["wait"]["count"], 1, "{checkpoint}");
                    }
                }
                if operation == "lease" && checkpoint == "end-5-locked" {
                    let slot = slot_state(&state, "c01");
                    assert_eq!(slot["state"], "free");
                    assert!(slot["lease_job"].is_null());
                    assert!(!state.path(format!("jobs/{}", queued(0).job_id)).unwrap().exists());
                }
                if checkpoint.starts_with("queue-") && operation == "lease" {
                    let slot: Value = read_json(&state.path("state/slots/c01.json").unwrap())
                        .unwrap()
                        .unwrap();
                    assert_eq!(slot["state"], "needs-reset");
                }
            }
        }
    }

    struct Recording {
        slots: Vec<&'static str>,
        order: Mutex<Vec<(String, bool)>>,
        checkpoint: Option<&'static str>,
    }

    impl SlotBackend for Recording {
        fn slots(&self) -> &[&str] {
            &self.slots
        }

        fn run(&self, slot: &str, reset: bool, job: &mut Job<'_>) -> io::Result<(Status, String)> {
            bind_fixture(job, slot)?;
            self.order
                .lock()
                .unwrap()
                .push((job.result_mut().job_id.clone(), reset));
            if let Some(stage) = self.checkpoint {
                crate::job::checkpoint(stage);
            }
            Ok((Status::Pass, "probe".into()))
        }
    }

    fn finished_result(state: &State, row: &Value) -> Value {
        let id = row["job_id"].as_str().unwrap();
        read_json(&state.path(format!("runs/{id}/result.json")).unwrap())
            .unwrap()
            .unwrap()
    }

    fn slot_state(state: &State, slot: &str) -> Value {
        read_json::<Value>(&state.path(format!("state/slots/{slot}.json")).unwrap())
            .unwrap()
            .unwrap_or(Value::Null)
    }

    /// Under 8.2 and D5, workers may wait for scheduler while holding their slot locks.
    /// Slots remain leased and results stay unpublished until the holder releases scheduler.
    #[test]
    fn review_workers_release_slots_after_scheduler_is_dropped() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let fake = Fake::default();
        {
            let scheduler = state.scheduler().unwrap();
            for index in 0..4 {
                scheduler.submit(queued(index), None).unwrap();
            }
        }
        let done = AtomicBool::new(false);
        std::thread::scope(|scope| {
            scope.spawn(|| {
                let deadline = Instant::now() + Duration::from_secs(10);
                while fake.start.lock().unwrap().len() < 4 {
                    assert!(Instant::now() < deadline, "workers did not start");
                    std::thread::sleep(Duration::from_millis(5));
                }
                let held = state.lock("scheduler", Duration::from_secs(10)).unwrap();
                fake.release.store(true, Ordering::Release);
                while fake.finished.load(Ordering::Acquire) < 4 {
                    assert!(Instant::now() < deadline, "backends did not finish");
                    std::thread::sleep(Duration::from_millis(5));
                }
                let states = ["c01", "c02", "c03", "c04"].map(|slot| slot_state(&state, slot)["state"].clone());
                let results = (0..4)
                    .map(|index| {
                        state
                            .path(format!("runs/{}/result.json", queued(index).job_id))
                            .unwrap()
                            .exists()
                    })
                    .collect::<Vec<_>>();
                drop(held);
                done.store(true, Ordering::Release);
                assert_eq!(states, std::array::from_fn(|_| json!("leased")));
                assert_eq!(results, vec![false; 4]);
            });
            schedule_with(&state, &fake, || Ok(measurement(110)), &mut || {
                Ok(!done.load(Ordering::Acquire))
            })
            .unwrap();
        });
        for slot in ["c01", "c02", "c03", "c04"] {
            assert_eq!(slot_state(&state, slot)["state"], "free");
        }
        for index in 0..4 {
            assert!(
                state
                    .path(format!("runs/{}/result.json", queued(index).job_id))
                    .unwrap()
                    .is_file()
            );
        }
    }

    #[test]
    fn run_finish_checkpoint_child() {
        let Some(root) = std::env::var_os("ROUNDS_TEST_RECOVERY_ROOT") else {
            return;
        };
        let state = State::open(Path::new(&root)).unwrap();
        let backend = Fake {
            release: AtomicBool::new(true),
            ..Fake::default()
        };
        let mut first = true;
        schedule_with(&state, &backend, || Ok(measurement(110)), &mut || {
            Ok(std::mem::take(&mut first))
        })
        .unwrap();
    }

    #[test]
    fn run_post_intent_survives_kill_at_result_publication() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let mut spec = queued(0);
        spec.caller.card = Some(476);
        let id = spec.job_id.clone();
        let paths = JobPaths::new(&state, &id).unwrap();
        state.scheduler().unwrap().submit(spec, None).unwrap();
        let marker = fixture.0.join("checkpoint");
        let mut child = checkpoint_child(
            &fixture,
            "pt22::run_finish_checkpoint_child",
            "result-published",
            &marker,
        );
        wait_marker(&mut child, &marker, "result-published");
        drop(child);

        assert!(state.scheduler().unwrap().recovery_errors.is_empty());
        let bytes = fs::read(paths.run.join("result.json")).unwrap();
        let intent: crate::board::PostRecord = read_json(&state.path(format!("state/posts/{id}.json")).unwrap())
            .unwrap()
            .expect("published run must have a durable post intent");
        assert_eq!(intent.card, 476);
        assert_eq!(intent.result_sha256, crate::exchange::stdin_digest(&bytes));
        assert_eq!(intent.attempts, 0);
    }

    #[test]
    fn cancel_first_seen_at_end_step_one_leaves_slot_needing_reset() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let spec = queued(0);
        let paths = JobPaths::new(&state, &spec.job_id).unwrap();
        state.scheduler().unwrap().submit(spec, None).unwrap();
        let marker = fixture.0.join("checkpoint");
        let mut child = checkpoint_child(&fixture, "pt22::run_finish_checkpoint_child", "end-1-wait", &marker);
        wait_marker(&mut child, &marker, "end-1-wait");
        assert_eq!(cancel_fixture(&state, &paths), 0);
        fs::write(marker.with_extension("resume"), b"").unwrap();
        assert!(child.0.wait().unwrap().success());
        let result = read_json::<Document>(&paths.run.join("result.json")).unwrap().unwrap();
        assert_eq!(result.status, Status::Infra);
        let cancelled: Vec<_> = result
            .infra_events
            .iter()
            .filter(|event| event.kind == "cancelled")
            .collect();
        assert_eq!(cancelled.len(), 1);
        assert_eq!(cancelled[0].step, "end-1");
        assert_eq!(slot_state(&state, "c01")["state"], "needs-reset");
        assert!(slot_state(&state, "c01")["lease_job"].is_null());
    }

    #[test]
    fn queue_cancel_refuses_done_job_while_job_lock_is_held() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let pending = queued(0);
        let id = pending.job_id.clone();
        let paths = JobPaths::new(&state, &id).unwrap();
        state.scheduler().unwrap().submit(pending, None).unwrap();
        let marker = fixture.0.join("checkpoint");
        let mut child = checkpoint_child(&fixture, "pt22::run_finish_checkpoint_child", "done", &marker);
        wait_marker(&mut child, &marker, "done");
        assert!(job_lock_held(&state, &paths.job).unwrap());
        let record = read_json::<JobRecord>(&paths.job.join("job.json")).unwrap().unwrap();
        assert_eq!(record.state, "done:pass");
        let cancel = state.scheduler().unwrap().cancel(&coordinator(), &id);
        let marked = paths.job.join("cancel").exists();
        fs::write(marker.with_extension("resume"), b"").unwrap();
        assert!(child.0.wait().unwrap().success());
        let error = cancel.unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::PermissionDenied);
        assert_eq!(error.to_string(), format!("{id} finished"));
        assert!(!marked);
        assert!(!state.path("state/audit.jsonl").unwrap().exists());
    }

    #[test]
    fn slot_unlock_follows_record_write_inside_end_step_five() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        state.scheduler().unwrap().submit(queued(0), None).unwrap();
        let marker = fixture.0.join("checkpoint");
        let mut child = checkpoint_child(&fixture, "pt22::run_finish_checkpoint_child", "end-5-locked", &marker);
        wait_marker(&mut child, &marker, "end-5-locked");
        let slot = slot_state(&state, "c01");
        assert_eq!(slot["state"], "free");
        assert!(slot["lease_job"].is_null());
        let paths = JobPaths::new(&state, &queued(0).job_id).unwrap();
        assert!(paths.job.is_dir());
        drop(state.lock("slot-c01", Duration::ZERO).unwrap());
        assert!(
            matches!(state.lock("scheduler", Duration::ZERO), Err(error) if error.kind() == io::ErrorKind::TimedOut)
        );
        fs::write(marker.with_extension("resume"), b"").unwrap();
        assert!(child.0.wait().unwrap().success());
    }

    #[test]
    fn stale_cpu_samples_retry_three_times_before_refusal() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        state.scheduler().unwrap().submit(queued(0), None).unwrap();
        let samples = std::cell::Cell::new(0);
        crate::queue::schedule_with_sample(
            &state,
            &Fake::default(),
            || {
                samples.set(samples.get() + 1);
                Ok(CpuSample {
                    percent: 5.0,
                    cpus: 22,
                    ended: Instant::now() - Duration::from_secs(6),
                })
            },
            |sample| crate::queue::read_measurement(&state, &sample),
            &mut || {
                let pending = state.scheduler()?.listing(false)?;
                let row = serde_json::to_value(pending)?;
                if row["waiting"][0]["wait"]["last_reason"] == "cpu" {
                    return Ok(false);
                }
                assert!(samples.get() < 3, "missing CPU refusal");
                Ok(true)
            },
        )
        .unwrap();
        assert_eq!(samples.get(), 3);
    }

    #[test]
    fn recovery_keeps_a_live_jobs_durable_lease() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let id = queued(0).job_id;
        let pending = queued(0);
        let (_, admission) = measurement(110).evaluate(Bounds { cpus: 0, mem_gib: 0 }, &[], 0);
        let job = state
            .scheduler()
            .unwrap()
            .create_admitted(pending.result(admission))
            .unwrap();
        state
            .json(
                "state/slots/c01.json",
                &json!({"schema":"rounds.slot/1", "slot":"c01", "state":"leased", "lease_job":id,
                "leased_utc":utc_now(), "updated_utc":utc_now()}),
            )
            .unwrap();
        let paths = JobPaths::new(&state, &id).unwrap();
        fs::create_dir_all(&paths.run).unwrap();
        let mut result = queued(0).result(spec(&id).admission);
        result.initialize_unbound_run().unwrap();
        state
            .write(paths.run.join("result.json"), &result.encode().unwrap())
            .unwrap();
        // Admission created the durable lease, but the worker has yet to take its slot lock.
        drop(state.scheduler().unwrap());
        assert_eq!(slot_state(&state, "c01")["lease_job"], id);
        fs::remove_dir_all(paths.run).unwrap();
        drop(job);
        let attention = super::super::status(&state).unwrap().attention;
        assert!(attention.iter().any(|entry| entry.kind == "slot" && entry.id == "c01"));
        drop(state.scheduler().unwrap());
        assert_eq!(slot_state(&state, "c01")["state"], "needs-reset");
    }

    #[test]
    fn released_slot_pass_keeps_lease_until_result_exists() {
        for status in [Status::Infra, Status::Quarantined] {
            let fixture = Fixture::new();
            let state = state(&fixture);
            let id = queued(0).job_id;
            let paths = JobPaths::new(&state, &id).unwrap();
            fs::create_dir_all(&paths.job).unwrap();
            state
                .json(
                    "state/slots/c01.json",
                    &json!({"schema":"rounds.slot/1", "slot":"c01", "state":"leased", "lease_job":id,
                "leased_utc":utc_now(), "updated_utc":utc_now()}),
                )
                .unwrap();

            let mut errors = Default::default();
            crate::queue::recover_released_slots(&state, &mut errors).unwrap();
            assert!(errors.is_empty());
            let record = slot_state(&state, "c01");
            assert_eq!(record["state"], "leased", "D8: a released lease waits for the result");
            assert_eq!(record["lease_job"], id);

            let mut result = queued(0).result(spec(&id).admission);
            result.initialize_unbound_run().unwrap();
            result.status = status;
            result.exit_code = status.exit_code();
            result.summary = "recovered fixture".into();
            if status == Status::Quarantined {
                result.block.get_mut("run").unwrap()["quarantine"] =
                    json!({"reason":"xid", "xid":79, "pid":null, "mdev":null, "journal":null});
            }
            state
                .write(paths.run.join("result.json"), &result.encode().unwrap())
                .unwrap();
            crate::queue::recover_released_slots(&state, &mut errors).unwrap();
            let record = slot_state(&state, "c01");
            assert!(record["lease_job"].is_null());
            if status == Status::Quarantined {
                assert_eq!(record["state"], "quarantined");
                assert_eq!(record["quarantine"]["job_id"], id);
                assert_eq!(record["quarantine"]["xid"], 79);
            } else {
                assert_eq!(record["state"], "needs-reset");
            }
        }
    }

    #[test]
    fn released_slot_pass_reports_malformed_result_and_continues() {
        let mut invalid_envelope = queued(0).result(spec(&queued(0).job_id).admission);
        invalid_envelope.schema = "invalid".into();
        let invalid_envelope = serde_json::to_vec(&invalid_envelope).unwrap();
        for malformed in [b"{".as_slice(), b"{bad", b"{}", &invalid_envelope] {
            let fixture = Fixture::new();
            let state = state(&fixture);
            let broken = queued(0).job_id;
            let good = queued(1).job_id;
            for (slot, id) in [("c01", &broken), ("c02", &good)] {
                state
                    .json(
                        format!("state/slots/{slot}.json"),
                        &json!({"schema":"rounds.slot/1", "slot":slot, "state":"leased", "lease_job":id,
                        "leased_utc":utc_now(), "updated_utc":utc_now()}),
                    )
                    .unwrap();
            }
            let broken_path = format!("runs/{broken}/result.json");
            state.write(&broken_path, malformed).unwrap();
            let mut result = queued(1).result(spec(&good).admission);
            result.initialize_unbound_run().unwrap();
            state
                .write(format!("runs/{good}/result.json"), &result.encode().unwrap())
                .unwrap();

            let scheduler = state.scheduler().unwrap();
            assert_eq!(scheduler.recovery_errors.len(), 1);
            let error = &scheduler.recovery_errors["c01"];
            assert!(error.to_string().contains(&broken_path), "{error}");
            assert_eq!(slot_state(&state, "c01")["lease_job"], broken);
            assert_eq!(slot_state(&state, "c02")["state"], "needs-reset");
            assert!(slot_state(&state, "c02")["lease_job"].is_null());
        }
    }

    fn orphaned_slot_fixture(state: &State, slot: &str, index: u32) -> String {
        let id = queued(index).job_id;
        state
            .json(
                format!("state/slots/{slot}.json"),
                &json!({"schema":"rounds.slot/1", "slot":slot, "state":"leased", "lease_job":id,
                "leased_utc":utc_now(), "updated_utc":utc_now()}),
            )
            .unwrap();
        format!("runs/{id}/result.json")
    }

    #[test]
    fn orphaned_slot_status_reports_result_error_once() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let path = orphaned_slot_fixture(&state, "c01", 0);
        state.write(&path, b"{").unwrap();

        let error = Document::decode(b"{").unwrap_err();
        let status = super::super::status(&state).unwrap();
        let matching: Vec<_> = status
            .attention
            .iter()
            .filter(|item| item.kind == "slot" && item.id == "c01")
            .collect();
        assert_eq!(matching.len(), 1);
        assert_eq!(
            matching[0].detail.as_ref().unwrap()["message"],
            format!("{path}: {error}")
        );
        assert_eq!(slot_state(&state, "c01")["state"], "leased");
    }

    #[test]
    fn released_slot_pass_reports_result_read_error_and_continues() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let broken = orphaned_slot_fixture(&state, "c01", 0);
        fs::create_dir_all(state.path(&broken).unwrap()).unwrap();
        let good = orphaned_slot_fixture(&state, "c02", 1);
        let pending = queued(1);
        let admission = spec(&pending.job_id).admission;
        let mut result = pending.result(admission);
        result.initialize_unbound_run().unwrap();
        state.write(good, &result.encode().unwrap()).unwrap();

        let scheduler = state.scheduler().unwrap();
        assert_eq!(scheduler.recovery_errors.len(), 1);
        let error = &scheduler.recovery_errors["c01"];
        assert_eq!(error.kind(), io::ErrorKind::IsADirectory);
        assert!(error.to_string().contains(&broken), "{error}");
        assert_eq!(slot_state(&state, "c01")["lease_job"], queued(0).job_id);
        assert_eq!(slot_state(&state, "c02")["state"], "needs-reset");
    }

    #[test]
    fn incomplete_leased_slot_record_is_invalid_and_unleasable() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let id = queued(0).job_id;
        let backend = Recording {
            slots: vec!["c01"],
            order: Mutex::new(Vec::new()),
            checkpoint: None,
        };
        for (index, (key, absent)) in [
            ("lease_job", false),
            ("lease_job", true),
            ("leased_utc", false),
            ("leased_utc", true),
        ]
        .into_iter()
        .enumerate()
        {
            let request = prepared("run", index as u32 + 1, json!({"slot":"c01"}));
            let mut record = json!({"schema":"rounds.slot/1", "slot":"c01", "state":"leased", "lease_job":id,
                    "leased_utc":utc_now(), "updated_utc":utc_now()});
            if absent {
                record.as_object_mut().unwrap().remove(key);
            } else {
                record[key] = Value::Null;
            }
            state.json("state/slots/c01.json", &record).unwrap();
            let attention = super::super::status(&state).unwrap().attention;
            assert!(
                attention.iter().any(|entry| entry.kind == "slot"
                    && entry.id == "c01"
                    && entry
                        .detail
                        .as_ref()
                        .is_some_and(|detail| detail["message"] == "invalid slot record")),
                "{key}, absent={absent}: missing invalid-record attention"
            );
            let scheduler = state.scheduler().unwrap();
            assert_eq!(scheduler.recovery_errors["c01"].kind(), io::ErrorKind::InvalidData);
            scheduler.submit(request.clone(), None).unwrap();
            drop(scheduler);
            dispatch_once(&state, &backend);
            assert!(backend.order.lock().unwrap().is_empty());
            assert_eq!(slot_state(&state, "c01"), record);
            state
                .scheduler()
                .unwrap()
                .cancel(&request.caller, &request.job_id)
                .unwrap();
        }
    }

    #[test]
    fn unsupported_slotless_job_does_not_block_a_supported_run() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let backend = Fake {
            release: AtomicBool::new(true),
            ..Fake::default()
        };
        let build = prepared("build", 1, json!({}));
        let scheduler = state.scheduler().unwrap();
        scheduler.submit(build.clone(), Some(9)).unwrap();
        scheduler.submit(queued(0), None).unwrap();
        drop(scheduler);
        dispatch_once(&state, &backend);
        assert_eq!(backend.start.lock().unwrap().len(), 1);
        let listing = serde_json::to_value(state.scheduler().unwrap().listing(false).unwrap()).unwrap();
        assert_eq!(listing["waiting"][0]["job_id"], build.job_id);
        let error = crate::queue::run_local_with(&state, &backend, build, None, || unreachable!(), || unreachable!())
            .unwrap_err();
        assert_eq!(error.to_string(), "no backend for this job kind");
    }

    #[test]
    fn in_process_projection_skips_unsupported_waiting_job() {
        use std::os::fd::AsRawFd;
        use std::os::unix::net::UnixListener;

        let fixture = Fixture::new();
        let state = state(&fixture);
        struct RunOnly;
        impl SlotBackend for RunOnly {
            fn slots(&self) -> &[&str] {
                &["c01"]
            }

            fn planned(&self, kind: &str) -> Bounds {
                Bounds {
                    cpus: 0,
                    mem_gib: if kind == "run" { 4 } else { 8 },
                }
            }

            fn run(&self, slot: &str, _: bool, job: &mut Job<'_>) -> io::Result<(Status, String)> {
                bind_fixture(job, slot)?;
                Ok((Status::Pass, "fixture complete".into()))
            }
        }
        let dir = fs::File::open(state.path("state").unwrap()).unwrap();
        let _serve = state.lock("serve", Duration::ZERO).unwrap();
        let _listener = UnixListener::bind(format!("/proc/self/fd/{}/rounds.sock", dir.as_raw_fd())).unwrap();
        assert!(crate::queue::serve_running(&state).unwrap());
        let draft = Document::decode(include_bytes!("../../../../tests/fixtures/results/build.json")).unwrap();
        historical_ledger(&state, &draft);
        {
            let mut ledger = state.ledger().unwrap();
            for index in 1..=59 {
                let id = format!("585-{index}");
                let mut event = Event::path("work", &id, &state.path(format!("work/{id}")).unwrap());
                ledger.record(&mut event, Op::Removing).unwrap();
                ledger.record(&mut event, Op::Removed).unwrap();
            }
        }
        let build = prepared("build", 1, json!({}));
        state.scheduler().unwrap().submit(build.clone(), Some(9)).unwrap();
        // The 85% limit leaves just over 10 GiB. Each job fits on its own.
        let reads_before = state.ledger_reads.load(Ordering::Relaxed);
        let started = Instant::now();
        let result = crate::queue::run_local_with(
            &state,
            &RunOnly,
            queued(0),
            None,
            || Ok((state.scheduler()?, Some(measurement(28)))),
            || panic!("unsupported waiting job blocked local admission"),
        )
        .unwrap();
        let elapsed = started.elapsed();
        let reads = state.ledger_reads.load(Ordering::Relaxed) - reads_before;
        eprintln!("ordered run with free c01: {reads} ledger reads, {elapsed:?}");
        assert!(reads <= 16, "historical ledger replayed {reads} times");
        assert!(
            elapsed < Duration::from_secs(1),
            "ordered admission exceeded 1 s: {elapsed:?}"
        );
        assert_eq!(result.status, Status::Pass);
        let listing = serde_json::to_value(state.scheduler().unwrap().listing(false).unwrap()).unwrap();
        assert_eq!(listing["waiting"][0]["job_id"], build.job_id);
    }

    #[test]
    fn local_admission_is_reported_once_before_the_backend_runs() {
        use crate::queue::Admitted;

        struct Observed<'a> {
            slots: &'a [&'a str],
            lines: &'a Mutex<Vec<String>>,
        }
        impl SlotBackend for Observed<'_> {
            fn slots(&self) -> &[&str] {
                self.slots
            }

            fn supports(&self, kind: &str) -> bool {
                matches!(kind, "run" | "build")
            }

            fn execute(&self, slots: &[crate::queue::LeasedSlot], job: &mut Job<'_>) -> io::Result<(Status, String)> {
                assert_eq!(self.lines.lock().unwrap().len(), 1, "backend ran before the report");
                match slots {
                    [slot] => self.run(&slot.slot, slot.reset, job),
                    _ => Ok((Status::Pass, "fixture complete".into())),
                }
            }

            fn run(&self, slot: &str, _: bool, job: &mut Job<'_>) -> io::Result<(Status, String)> {
                bind_fixture(job, slot)?;
                Ok((Status::Pass, "fixture complete".into()))
            }
        }
        let fixture = Fixture::new();
        let state = state(&fixture);
        let lines = Mutex::new(Vec::new());
        let report = |admitted: &Admitted<'_>| lines.lock().unwrap().push(admitted.to_string());

        // A run that waits one retry is reported with its slot and the recorded wait.
        let run = queued(0);
        let id = run.job_id.clone();
        let attempts = AtomicU32::new(0);
        let result = crate::queue::run_local_admission(
            &state,
            &Observed {
                slots: &["c02"],
                lines: &lines,
            },
            run,
            None,
            || {
                let memory = if attempts.fetch_add(1, Ordering::Relaxed) == 0 {
                    1
                } else {
                    28
                };
                Ok((state.scheduler()?, Some(measurement(memory))))
            },
            || {
                assert!(
                    lines.lock().unwrap().is_empty(),
                    "refused attempt was reported admitted"
                );
                std::thread::sleep(Duration::from_millis(3));
                Ok(())
            },
            crate::queue::Watch {
                shutdown: &|| false,
                admitted: &report,
            },
        )
        .unwrap();
        assert_eq!(result.status, Status::Pass);
        assert!(result.admission.waited_ms >= 3);
        assert_eq!(
            *lines.lock().unwrap(),
            [format!(
                "admitted {id} slot=c02 waited_ms={}",
                result.admission.waited_ms
            )]
        );

        // A job without a slot omits `slot=`.
        lines.lock().unwrap().clear();
        let build = prepared("build", 1, json!({}));
        let id = build.job_id.clone();
        crate::queue::run_local_admission(
            &state,
            &Observed {
                slots: &[],
                lines: &lines,
            },
            build,
            None,
            || Ok((state.scheduler()?, Some(measurement(28)))),
            || panic!("unexpected admission wait"),
            crate::queue::Watch {
                shutdown: &|| false,
                admitted: &report,
            },
        )
        .unwrap();
        assert_eq!(*lines.lock().unwrap(), [format!("admitted {id} waited_ms=0")]);
    }

    #[test]
    fn dispatch_reports_unsupported_jobs_once_each() {
        const CHILD: &str = "PT22_TEST_UNSUPPORTED_DISPATCH";
        if let Some(root) = std::env::var_os(CHILD) {
            let state = State::open(Path::new(&root)).unwrap();
            let backend = Recording {
                slots: vec!["c01"],
                order: Mutex::new(Vec::new()),
                checkpoint: None,
            };
            let passes = std::cell::Cell::new(0);
            let mut queued_second = false;
            schedule_with(
                &state,
                &backend,
                || {
                    passes.set(passes.get() + 1);
                    Ok(measurement(110))
                },
                &mut || match passes.get() {
                    0 => Ok(true),
                    1 => {
                        assert!(!queued_second, "queue change did not wake dispatch");
                        queued_second = true;
                        state.scheduler()?.submit(prepared("build", 2, json!({})), None)?;
                        Ok(true)
                    }
                    _ => Ok(false),
                },
            )
            .unwrap();
            assert_eq!(passes.get(), 2);
            return;
        }

        let fixture = Fixture::new();
        let state = state(&fixture);
        let first = prepared("build", 1, json!({}));
        state.scheduler().unwrap().submit(first.clone(), None).unwrap();
        let output = Command::new(std::env::current_exe().unwrap())
            .args([
                "--exact",
                "job::tests::pt22::dispatch_reports_unsupported_jobs_once_each",
                "--nocapture",
            ])
            .env(CHILD, &fixture.0)
            .output()
            .unwrap();
        assert!(output.status.success(), "{}", String::from_utf8_lossy(&output.stdout));
        let stderr = String::from_utf8(output.stderr).unwrap();
        for id in [first.job_id, prepared("build", 2, json!({})).job_id] {
            assert_eq!(
                stderr
                    .matches(&format!("internal: no backend for waiting build job {id}"))
                    .count(),
                1,
                "{stderr}"
            );
        }
    }

    #[test]
    fn dispatch_forgets_reported_jobs_removed_from_queue() {
        check_reported_job_across_queue_change(
            "job::tests::pt22::dispatch_forgets_reported_jobs_removed_from_queue",
            true,
        );
    }

    #[test]
    fn dispatch_remembers_reported_jobs_with_unreadable_records() {
        check_reported_job_across_queue_change(
            "job::tests::pt22::dispatch_remembers_reported_jobs_with_unreadable_records",
            false,
        );
    }

    fn check_reported_job_across_queue_change(test: &str, remove: bool) {
        const CHILD: &str = "PT22_TEST_PRUNE_DISPATCH";
        let job = prepared("build", 1, json!({}));
        if let Some(root) = std::env::var_os(CHILD) {
            let state = State::open(Path::new(&root)).unwrap();
            let backend = Recording {
                slots: vec!["c01"],
                order: Mutex::new(Vec::new()),
                checkpoint: None,
            };
            let queue = state.path("state/queue").unwrap();
            let entry = queue.join(format!("{}.json", job.job_id));
            let bytes = fs::read(&entry).unwrap();
            let passes = std::cell::Cell::new(0);
            let mut next_pass = 0;
            schedule_with(
                &state,
                &backend,
                || {
                    passes.set(passes.get() + 1);
                    Ok(measurement(110))
                },
                &mut || {
                    assert_eq!(passes.get(), next_pass, "queue change did not wake dispatch");
                    match next_pass {
                        0 => {}
                        1 if remove => fs::remove_file(&entry)?,
                        1 => fs::write(&entry, b"{")?,
                        2 => fs::write(&entry, &bytes)?,
                        _ => return Ok(false),
                    }
                    // Make the queue change visible even on filesystems with coarse timestamps.
                    fs::File::open(&queue)?.set_modified(SystemTime::UNIX_EPOCH + Duration::from_secs(next_pass))?;
                    next_pass += 1;
                    Ok(true)
                },
            )
            .unwrap();
            return;
        }

        let fixture = Fixture::new();
        let state = state(&fixture);
        state.scheduler().unwrap().submit(job.clone(), None).unwrap();
        let broken = orphaned_slot_fixture(&state, "c01", 0);
        state.write(&broken, b"{").unwrap();
        let output = Command::new(std::env::current_exe().unwrap())
            .args(["--exact", test, "--nocapture"])
            .env(CHILD, &fixture.0)
            .output()
            .unwrap();
        let stderr = String::from_utf8(output.stderr).unwrap();
        assert!(
            output.status.success(),
            "{}
{stderr}",
            String::from_utf8_lossy(&output.stdout)
        );
        assert_eq!(
            stderr
                .matches(&format!("internal: no backend for waiting build job {}", job.job_id))
                .count(),
            if remove { 2 } else { 1 },
            "{stderr}"
        );
        if !remove {
            assert!(stderr.contains("warning: skipping queue file"), "{stderr}");
        }
        assert_eq!(stderr.matches("internal: recovery of c01:").count(), 1, "{stderr}");
    }

    #[test]
    fn serve_pass_reads_recent_from_live_admission() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let backend = AllKinds {
            state: self::state(&fixture),
            host_refused: false,
            observed: Mutex::new(Vec::new()),
        };
        let scheduler = state.scheduler().unwrap();
        let _live = scheduler.create_admitted(spec(&fixture.1)).unwrap();
        let candidate = prepared("build", 1, json!({}));
        scheduler.submit(candidate.clone(), None).unwrap();
        drop(scheduler);
        let mut first = true;
        schedule_with(&state, &backend, || Ok(measurement(30)), &mut || {
            Ok(std::mem::take(&mut first))
        })
        .unwrap();
        assert!(backend.observed.lock().unwrap().is_empty());
        let listing = serde_json::to_value(state.scheduler().unwrap().listing(false).unwrap()).unwrap();
        assert_eq!(listing["waiting"][0]["job_id"], candidate.job_id);
        assert_eq!(listing["waiting"][0]["wait"]["last_reason"], "memory");
    }

    #[test]
    fn in_process_admission_reads_recent_from_live_admission() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let backend = AllKinds {
            state: self::state(&fixture),
            host_refused: false,
            observed: Mutex::new(Vec::new()),
        };
        let mut live = Some(state.scheduler().unwrap().create_admitted(spec(&fixture.1)).unwrap());
        let result = crate::queue::run_local_with(
            &state,
            &backend,
            prepared("build", 1, json!({})),
            None,
            || Ok((state.scheduler()?, Some(measurement(30)))),
            || {
                assert!(backend.observed.lock().unwrap().is_empty());
                live.take()
                    .expect("one memory refusal")
                    .finish(Status::Pass, "fixture complete")
                    .unwrap();
            },
        )
        .unwrap();
        assert!(live.is_none(), "D7: admission must wait for the live job's memory");
        let event = result
            .infra_events
            .iter()
            .find(|event| event.kind == "admission-wait")
            .unwrap();
        assert_eq!(event.detail["last_reason"], "memory");
    }

    #[test]
    fn in_pass_recent_projection_charges_a_waiting_build() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let backend = AllKinds {
            state: self::state(&fixture),
            host_refused: false,
            observed: Mutex::new(Vec::new()),
        };
        let scheduler = state.scheduler().unwrap();
        scheduler.submit(prepared("build", 1, json!({})), None).unwrap();
        scheduler.submit(prepared("build", 2, json!({})), None).unwrap();
        drop(scheduler);
        let mut first = true;
        schedule_with(&state, &backend, || Ok(measurement(30)), &mut || {
            Ok(std::mem::take(&mut first))
        })
        .unwrap();
        assert_eq!(*backend.observed.lock().unwrap(), ["build"]);
        let listing = serde_json::to_value(state.scheduler().unwrap().listing(false).unwrap()).unwrap();
        assert_eq!(listing["waiting"][0]["wait"]["last_reason"], "memory");
    }

    /// FIFO/priority at dispatch (4.10): with one slot, the priority-9 job that
    /// was queued last runs first; equal priorities run in queue order.
    #[test]
    fn review_dispatch_follows_priority_then_fifo() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        {
            let scheduler = state.scheduler().unwrap();
            scheduler.submit(queued(1), Some(1)).unwrap();
            scheduler.submit(queued(4), None).unwrap();
            scheduler.submit(queued(3), None).unwrap();
            scheduler.submit(queued(2), None).unwrap();
            scheduler.submit(queued(5), Some(9)).unwrap();
            for index in 1..=5 {
                let path = state
                    .path(format!("state/queue/{}.json", queued(index).job_id))
                    .unwrap();
                let mut record: Value = read_json(&path).unwrap().unwrap();
                record["queued_utc"] = json!("2026-12-04T00:00:00Z");
                state.json(path, &record).unwrap();
            }
        }
        let backend = Recording {
            slots: vec!["c01"],
            order: Mutex::new(Vec::new()),
            checkpoint: None,
        };
        let deadline = Instant::now() + FIXTURE_TIMEOUT;
        schedule_with(&state, &backend, || Ok(measurement(110)), &mut || {
            assert!(Instant::now() < deadline, "dispatch stalled");
            Ok(backend.order.lock().unwrap().len() < 5)
        })
        .unwrap();
        let order: Vec<String> = backend.order.lock().unwrap().iter().map(|(id, _)| id.clone()).collect();
        let expected: Vec<String> = [5, 4, 3, 2, 1].iter().map(|index| queued(*index).job_id).collect();
        assert_eq!(order, expected);
    }

    #[test]
    fn review_crash_child() {
        let Some(root) = std::env::var_os("REVIEW_TEST_ROOT") else {
            return;
        };
        let state = State::open(Path::new(&root)).unwrap();
        let backend = Recording {
            slots: vec!["c01"],
            order: Mutex::new(Vec::new()),
            checkpoint: Some("review-in-run"),
        };
        schedule_with(&state, &backend, || Ok(measurement(110)), &mut || Ok(true)).unwrap();
        panic!("checkpoint was not reached");
    }

    /// Rule 7: SIGKILL inside the backend's run, and inside Job::finish after
    /// the slot-lease resource was released, recovers to a published `infra`
    /// result and a `needs-reset` slot; the next job on that slot gets reset = true.
    #[test]
    fn review_kill_in_run_and_finish_recovers_and_resets() {
        for stage in [
            "binding",
            "review-in-run",
            "finishing",
            "done",
            "result-published",
            "end-5-locked",
            "removing",
            "job-removed",
        ] {
            let fixture = Fixture::new();
            let state = state(&fixture);
            state.scheduler().unwrap().submit(queued(0), None).unwrap();
            let marker = fixture.0.join("checkpoint");
            let mut child = Command::new(std::env::current_exe().unwrap())
                .args(["--exact", "job::tests::pt22::review_crash_child"])
                .env("REVIEW_TEST_ROOT", &fixture.0)
                .env("ROUNDS_TEST_CHECKPOINT", stage)
                .env("ROUNDS_TEST_MARKER", &marker)
                .stdout(Stdio::null())
                .spawn()
                .unwrap();
            let deadline = Instant::now() + FIXTURE_TIMEOUT;
            while !marker.exists() && Instant::now() < deadline && child.try_wait().unwrap().is_none() {
                std::thread::sleep(Duration::from_millis(5));
            }
            let reached = marker.exists();
            let _ = child.kill();
            child.wait().unwrap();
            assert!(reached, "child did not reach {stage}");
            let released = matches!(stage, "end-5-locked" | "removing" | "job-removed");
            let mut first = None;
            for pass in 0..2 {
                let scheduler = state.scheduler().unwrap();
                assert!(
                    scheduler.recovery_errors.is_empty(),
                    "{stage}: {:?}",
                    scheduler.recovery_errors
                );
                let listing = serde_json::to_value(scheduler.listing(true).unwrap()).unwrap();
                assert!(listing["waiting"].as_array().unwrap().is_empty(), "{stage}");
                assert!(listing["running"].as_array().unwrap().is_empty(), "{stage}: {listing}");
                let finished = listing["finished"].as_array().unwrap();
                assert_eq!(finished.len(), 1, "{stage}");
                if matches!(stage, "binding" | "review-in-run" | "finishing") {
                    assert_eq!(finished[0]["status"], "infra", "{stage}");
                    let result = verified_run(&state, &queued(0).job_id);
                    let expected: Document =
                        serde_json::from_str(include_str!("../../../../tests/fixtures/results/run.json")).unwrap();
                    assert_eq!(
                        result.binding, expected.binding,
                        "{stage}: recovery lost the durable binding"
                    );
                }
                let slot = slot_state(&state, "c01");
                assert_eq!(
                    slot["state"],
                    if released { "free" } else { "needs-reset" },
                    "{stage} pass {pass}: {slot}"
                );
                assert!(slot["lease_job"].is_null(), "{stage}");
                let snapshot = (listing.clone(), slot);
                if let Some(first) = &first {
                    assert_eq!(first, &snapshot, "{stage}: recovery not stable");
                }
                first = Some(snapshot);
            }
            state.scheduler().unwrap().submit(queued(1), None).unwrap();
            let backend = Recording {
                slots: vec!["c01"],
                order: Mutex::new(Vec::new()),
                checkpoint: None,
            };
            let deadline = Instant::now() + FIXTURE_TIMEOUT;
            schedule_with(&state, &backend, || Ok(measurement(110)), &mut || {
                assert!(Instant::now() < deadline, "{stage}: next job not dispatched");
                Ok(backend.order.lock().unwrap().is_empty())
            })
            .unwrap();
            assert_eq!(
                backend.order.lock().unwrap()[0],
                (queued(1).job_id, !released),
                "{stage}"
            );
        }
    }

    #[test]
    fn recovery_encode_failure_clears_slot_resource_without_completing_job() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let pending = queued(0);
        let paths = JobPaths::new(&state, &pending.job_id).unwrap();
        let scheduler = state.scheduler().unwrap();
        let mut job = scheduler
            .create_admitted(pending.clone().result(spec(&pending.job_id).admission))
            .unwrap();
        job.record_resource(Resource {
            kind: "slot-lease".into(),
            slot: "c01".into(),
            since_utc: utc_now(),
        })
        .unwrap();
        state
            .json(
                "state/slots/c01.json",
                &json!({"schema":"rounds.slot/1", "slot":"c01", "state":"leased", "lease_job":pending.job_id,
                "leased_utc":utc_now(), "updated_utc":utc_now()}),
            )
            .unwrap();
        // The old record is readable, but its event cannot be encoded in a published result.
        job.record.recovery_events.push(InfraEvent {
            kind: "invalid-fixture-event".into(),
            at_utc: utc_now(),
            step: "before-start".into(),
            detail: Value::Null,
            evidence: None,
        });
        let record_path = paths.job.join("job.json");
        let original_state = job.record.state.clone();
        state.json(&record_path, &job.record).unwrap();
        drop(job);
        drop(scheduler);

        let scheduler = state.scheduler().unwrap();
        let error = &scheduler.recovery_errors[&pending.job_id];
        assert!(error.to_string().contains("invalid-fixture-event"), "{error}");
        let record: JobRecord = read_json(&record_path).unwrap().unwrap();
        assert!(
            record.resources.is_empty(),
            "slot release must be persisted on encode failure"
        );
        assert_eq!(record.state, original_state);
        assert!(record.completed.is_none());
        assert_eq!(record.recovery_events.len(), 1);
        assert!(!paths.run.join("result.json").exists());
        assert_eq!(slot_state(&state, "c01")["state"], "needs-reset");
    }

    #[test]
    fn exact_admission_boundaries() {
        let measured = Measurement {
            cpu_percent: 85.0,
            total_memory: 100 * GIB,
            available_memory: 15 * GIB,
            free_bytes: 100 * GIB,
            ..measurement(110)
        };
        let planned = Bounds { cpus: 0, mem_gib: 0 };
        assert!(measured.evaluate(planned, &[], 0).0);
        let recent = [("fixture".into(), Bounds { cpus: 1, mem_gib: 0 })];
        assert!(!measured.evaluate(planned, &recent, 0).0);
    }

    fn verified_run(state: &State, id: &str) -> Document {
        let path = state.path(format!("runs/{id}/result.json")).unwrap();
        let document = Document::decode(&fs::read(&path).unwrap()).unwrap();
        assert!(document.verify_evidence(path.parent().unwrap()).is_empty());
        document
    }

    fn assert_unbound_run(result: &Document, slot: &str) {
        assert_eq!(result.status, Status::Infra);
        assert_eq!(result.exit_code, 4);
        assert!(result.binding.is_none());
        let run = &result.block["run"];
        assert_eq!(run["slot"], slot);
        assert_eq!(run["base_id"], "");
        assert_eq!(run["cold"], false);
        assert_eq!(run["tests"], json!([]));
        assert_eq!(run["collectors"], json!([]));
        for key in ["snapshot", "ring_log", "batch", "quarantine"] {
            assert_eq!(run.get(key), Some(&Value::Null), "{key}");
        }
    }

    #[test]
    fn backend_error_before_binding_publishes_and_releases_slot() {
        struct InstallError;
        impl SlotBackend for InstallError {
            fn slots(&self) -> &[&str] {
                &["c01"]
            }

            fn run(&self, _: &str, _: bool, _: &mut Job<'_>) -> io::Result<(Status, String)> {
                Err(io::Error::other("install failed"))
            }
        }

        let fixture = Fixture::new();
        let state = state(&fixture);
        let id = queued(0).job_id;
        state.scheduler().unwrap().submit(queued(0), None).unwrap();
        let deadline = Instant::now() + FIXTURE_TIMEOUT;
        schedule_with(&state, &InstallError, || Ok(measurement(110)), &mut || {
            assert!(Instant::now() < deadline);
            Ok(slot_state(&state, "c01")["state"] != "needs-reset")
        })
        .unwrap();
        let result = verified_run(&state, &id);
        assert_unbound_run(&result, "c01");
        assert_eq!(result.summary, "install failed");
        assert!(slot_state(&state, "c01")["lease_job"].is_null());
        let scheduler = state.scheduler().unwrap();
        assert!(scheduler.recovery_errors.is_empty());
        let listing = serde_json::to_value(scheduler.listing(true).unwrap()).unwrap();
        assert_eq!(listing["running"], json!([]));
        assert_eq!(listing["finished"][0]["job_id"], id);
    }

    #[test]
    fn completion_status_checks_unbound_run_verdicts() {
        let mut result: Document =
            Document::decode(include_bytes!("../../../../tests/fixtures/results/run.json")).unwrap();
        result.binding = None;
        let test = &mut result.block.get_mut("run").unwrap()["tests"][0];
        test["status"] = json!("not-run");
        test["exit_code"] = Value::Null;
        for status in [Status::Infra, Status::Quarantined] {
            assert_eq!(
                result.completion_status(Status::Pass, status, "early stop").unwrap().0,
                status
            );
        }
        for status in [Status::Pass, Status::Fail, Status::Invalid] {
            assert!(
                result
                    .completion_status(Status::Pass, status, "missing binding")
                    .is_err(),
                "{status:?}"
            );
        }
        result.block.get_mut("run").unwrap()["tests"][0]["status"] = json!("pass");
        for status in [Status::Infra, Status::Quarantined] {
            assert!(
                result
                    .completion_status(Status::Pass, status, "missing binding")
                    .is_err(),
                "{status:?}"
            );
        }
    }

    #[test]
    fn completion_status_uses_binding_for_verdicts_only() {
        let mut result = Document::decode(include_bytes!("../../../../tests/fixtures/results/run.json")).unwrap();
        let binding = result.binding.as_mut().unwrap();
        binding["binaries"][0]["match"] = json!(false);
        for status in [Status::Pass, Status::Fail, Status::Invalid] {
            assert_eq!(
                result.completion_status(status, Status::Pass, "verdict").unwrap().0,
                Status::Invalid
            );
        }
        assert_eq!(
            result
                .completion_status(Status::Quarantined, Status::Pass, "verdict")
                .unwrap()
                .0,
            Status::Quarantined,
        );
        let binding = result.binding.as_mut().unwrap();
        binding["base_recorded"] = json!(false);
        for status in [Status::Infra, Status::Quarantined] {
            assert_eq!(
                result.completion_status(Status::Pass, status, "job error").unwrap(),
                (status, "job error")
            );
        }
    }

    fn publish_timeout_with_swapped_binary(job_status: Status) -> Document {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let spec = queued(0);
        let id = spec.job_id.clone();
        let mut job = state
            .scheduler()
            .unwrap()
            .create_admitted(spec.clone().result(super::spec(&id).admission))
            .unwrap();
        bind_fixture(&mut job, "c01").unwrap();
        let mut binding = job.result_mut().binding_block().unwrap();
        binding.binaries[0].sha256 = Some("b".repeat(64));
        binding.binaries[0].r#match = false;
        job.record_binding(&binding).unwrap();
        let mut run = job.result_mut().run_block().unwrap();
        run.tests[0].status = crate::result::TestStatus::Infra;
        run.tests[0].exit_code = None;
        job.result_mut()
            .block
            .insert("run".into(), serde_json::to_value(run).unwrap());
        job.finish(job_status, "test timed out").unwrap();
        let published = verified_run(&state, &id);
        assert_eq!(published.run_block().unwrap().verdict_status(), Status::Infra);
        published
    }

    #[test]
    fn timed_out_test_with_swapped_binary_publishes_invalid() {
        let result = publish_timeout_with_swapped_binary(Status::Pass);
        assert_eq!(result.status, Status::Invalid);
        assert_eq!(result.summary, "binary binding mismatch");
    }

    #[test]
    fn quarantined_job_with_swapped_binary_stays_quarantined() {
        let result = publish_timeout_with_swapped_binary(Status::Quarantined);
        assert_eq!(result.status, Status::Quarantined);
    }

    #[test]
    fn result_encoding_failure_releases_slot_for_reset() {
        check_result_encoding_failure(Status::Pass, "needs-reset");
    }

    #[test]
    fn quarantined_result_encoding_failure_quarantines_slot() {
        check_result_encoding_failure(Status::Quarantined, "quarantined");
    }

    struct InvalidResult(Status);

    impl SlotBackend for InvalidResult {
        fn slots(&self) -> &[&str] {
            &["c01"]
        }

        fn run(&self, slot: &str, _: bool, job: &mut Job<'_>) -> io::Result<(Status, String)> {
            bind_fixture(job, slot)?;
            job.result_mut().block.get_mut("run").unwrap()["tests"] = Value::Null;
            Ok((self.0, "invalid result".into()))
        }
    }

    #[test]
    fn result_encoding_failure_checkpoint_child() {
        let Some(root) = std::env::var_os("ROUNDS_TEST_RECOVERY_ROOT") else {
            return;
        };
        let state = State::open(Path::new(&root)).unwrap();
        let mut first = true;
        let error = schedule_with(
            &state,
            &InvalidResult(Status::Pass),
            || Ok(measurement(110)),
            &mut || Ok(std::mem::take(&mut first)),
        )
        .unwrap_err();
        assert!(error.to_string().contains("expected a sequence"), "{error}");
    }

    #[test]
    fn encoding_error_retires_slot_under_scheduler() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let pending = queued(0);
        let paths = JobPaths::new(&state, &pending.job_id).unwrap();
        state.scheduler().unwrap().submit(pending, None).unwrap();
        let marker = fixture.0.join("checkpoint");
        let mut child = checkpoint_child(
            &fixture,
            "pt22::result_encoding_failure_checkpoint_child",
            "queue-error-slot-unlocked",
            &marker,
        );
        wait_marker(&mut child, &marker, "queue-error-slot-unlocked");
        assert!(
            matches!(state.lock("scheduler", Duration::ZERO), Err(error) if error.kind() == io::ErrorKind::TimedOut)
        );
        assert!(paths.job.is_dir());
        assert!(!paths.run.join("result.json").exists());
        let slot = slot_state(&state, "c01");
        assert_eq!(slot["state"], "needs-reset");
        assert!(slot["lease_job"].is_null());
        drop(state.lock("slot-c01", Duration::ZERO).unwrap());
        fs::write(marker.with_extension("resume"), b"").unwrap();
        assert!(child.0.wait().unwrap().success());
    }

    #[test]
    fn quarantined_slot_write_failure_child() {
        let Some(root) = std::env::var_os("ROUNDS_TEST_RECOVERY_ROOT") else {
            return;
        };
        let state = State::open(Path::new(&root)).unwrap();
        let mut first = true;
        let error = schedule_with(
            &state,
            &InvalidResult(Status::Quarantined),
            || Ok(measurement(110)),
            &mut || Ok(std::mem::take(&mut first)),
        )
        .unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::NotADirectory);
    }

    #[test]
    fn quarantined_slot_write_failure_preserves_quarantine_for_recovery() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let pending = queued(0);
        let paths = JobPaths::new(&state, &pending.job_id).unwrap();
        state.scheduler().unwrap().submit(pending, None).unwrap();
        let marker = fixture.0.join("checkpoint");
        let stage = "queue-error-before-slot-write";
        let mut child = checkpoint_child(&fixture, "pt22::quarantined_slot_write_failure_child", stage, &marker);
        wait_marker(&mut child, &marker, stage);
        let slots = state.path("state/slots").unwrap();
        let retained = state.path("state/fixture-slots").unwrap();
        fs::rename(&slots, &retained).unwrap();
        fs::write(&slots, b"not a directory").unwrap();
        fs::write(marker.with_extension("resume"), b"").unwrap();
        assert!(child.0.wait().unwrap().success());
        fs::remove_file(&slots).unwrap();
        fs::rename(&retained, &slots).unwrap();
        assert_eq!(slot_state(&state, "c01")["state"], "leased");
        assert!(!paths.run.join("result.json").exists());
        drop(state.lock("slot-c01", Duration::ZERO).unwrap());
        let scheduler = state.scheduler().unwrap();
        assert!(scheduler.recovery_errors.is_empty(), "{:?}", scheduler.recovery_errors);
        assert_eq!(verified_run(&state, &queued(0).job_id).status, Status::Quarantined);
        let slot = slot_state(&state, "c01");
        assert_eq!(slot["state"], "quarantined");
        assert!(slot["lease_job"].is_null());
    }

    const PUBLICATION_EVIDENCE: &str = "evidence/fixture.txt";

    struct PublicationEvidence;

    impl SlotBackend for PublicationEvidence {
        fn slots(&self) -> &[&str] {
            &["c01"]
        }

        fn run(&self, slot: &str, _: bool, job: &mut Job<'_>) -> io::Result<(Status, String)> {
            bind_fixture(job, slot)?;
            let bytes = b"publication evidence";
            job.state.write(job.paths.run.join(PUBLICATION_EVIDENCE), bytes)?;
            job.result_mut().evidence.push(crate::result::Evidence {
                path: PUBLICATION_EVIDENCE.into(),
                sha256: crate::sha256(&bytes[..])?,
                bytes: bytes.len() as u64,
                kind: "log".into(),
            });
            Ok((Status::Pass, "fixture complete".into()))
        }
    }

    #[test]
    fn result_publish_failure_checkpoint_child() {
        let Some(root) = std::env::var_os("ROUNDS_TEST_RECOVERY_ROOT") else {
            return;
        };
        let state = State::open(Path::new(&root)).unwrap();
        let mut first = true;
        let error = schedule_with(&state, &PublicationEvidence, || Ok(measurement(110)), &mut || {
            Ok(std::mem::take(&mut first))
        })
        .unwrap_err();
        assert!(
            error.to_string().contains("result evidence failed verification"),
            "{error}"
        );
    }

    #[test]
    fn publication_error_holds_scheduler_before_retiring_slot() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let pending = queued(0);
        let paths = JobPaths::new(&state, &pending.job_id).unwrap();
        state.scheduler().unwrap().submit(pending, None).unwrap();
        let marker = fixture.0.join("checkpoint");
        let before_write = "queue-error-before-slot-write";
        let mut child = ChildCleanup(
            Command::new(std::env::current_exe().unwrap())
                .args(["--exact", "job::tests::pt22::result_publish_failure_checkpoint_child"])
                .env("ROUNDS_TEST_RECOVERY_ROOT", &fixture.0)
                .env("ROUNDS_TEST_CHECKPOINT", "scratch-removed")
                .env("ROUNDS_TEST_SECOND_CHECKPOINT", before_write)
                .env("ROUNDS_TEST_MARKER", &marker)
                .env("ROUNDS_TEST_RESUME", marker.with_extension("resume"))
                .stdout(Stdio::null())
                .spawn()
                .unwrap(),
        );
        wait_marker(&mut child, &marker, "scratch-removed");
        fs::remove_file(paths.run.join(PUBLICATION_EVIDENCE)).unwrap();
        fs::write(marker.with_extension("resume"), b"").unwrap();
        wait_marker(&mut child, &marker.with_extension("second"), before_write);
        assert!(
            matches!(state.lock("scheduler", Duration::ZERO), Err(error) if error.kind() == io::ErrorKind::TimedOut)
        );
        let leased = slot_state(&state, "c01");
        assert_eq!(leased["state"], "leased");
        assert_eq!(leased["lease_job"], queued(0).job_id);
        assert!(
            matches!(state.lock("slot-c01", Duration::ZERO), Err(error) if error.kind() == io::ErrorKind::TimedOut)
        );
        fs::write(marker.with_extension("second-resume"), b"").unwrap();
        assert!(child.0.wait().unwrap().success());
        let retired = slot_state(&state, "c01");
        assert_eq!(retired["state"], "needs-reset");
        assert!(retired["lease_job"].is_null());
        drop(state.lock("slot-c01", Duration::ZERO).unwrap());
        assert!(!paths.run.join("result.json").exists());
        assert!(paths.job.is_dir());
    }

    fn check_result_encoding_failure(status: Status, expected_slot_state: &str) {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let id = queued(0).job_id;
        state.scheduler().unwrap().submit(queued(0), None).unwrap();
        let mut first = true;
        let error = schedule_with(&state, &InvalidResult(status), || Ok(measurement(110)), &mut || {
            Ok(std::mem::take(&mut first))
        })
        .unwrap_err();
        assert!(error.to_string().contains("expected a sequence"), "{error}");
        let slot = slot_state(&state, "c01");
        assert_eq!(slot["state"], expected_slot_state);
        assert!(slot["lease_job"].is_null());
        assert!(!state.path(format!("runs/{id}/result.json")).unwrap().exists());
    }

    #[test]
    fn result_publication_failure_releases_slot_for_reset() {
        struct BadEvidence;

        impl SlotBackend for BadEvidence {
            fn slots(&self) -> &[&str] {
                &["c01"]
            }

            fn run(&self, slot: &str, _: bool, job: &mut Job<'_>) -> io::Result<(Status, String)> {
                bind_fixture(job, slot)?;
                job.state
                    .write(job.paths.run.join("evidence/uncatalogued.log"), b"fixture")?;
                Ok((Status::Pass, "fixture complete".into()))
            }
        }

        let fixture = Fixture::new();
        let state = state(&fixture);
        let id = queued(0).job_id;
        state.scheduler().unwrap().submit(queued(0), None).unwrap();
        let mut first = true;
        let error = schedule_with(&state, &BadEvidence, || Ok(measurement(110)), &mut || {
            Ok(std::mem::take(&mut first))
        })
        .unwrap_err();
        assert!(
            error.to_string().contains("result evidence failed verification"),
            "{error}"
        );
        let slot = slot_state(&state, "c01");
        assert_eq!(slot["state"], "needs-reset");
        assert!(slot["lease_job"].is_null());
        assert!(!state.path(format!("runs/{id}/result.json")).unwrap().exists());
    }

    #[test]
    fn cli_job_accepts_running_cancel_and_refuses_finished_cancel() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let id = fixture.1.as_str();
        let job = state.scheduler().unwrap().create_admitted(spec(id)).unwrap();
        let scheduler = state.scheduler().unwrap();
        let recent = crate::admission::Recent::read(&state).unwrap().bounds();
        assert_eq!(recent.len(), 1);
        assert_eq!(recent[0].0, id);
        assert_eq!((recent[0].1.cpus, recent[0].1.mem_gib), (4, 8));
        drop(scheduler);
        state.scheduler().unwrap().cancel(&coordinator(), id).unwrap();
        let marker = state.path(format!("jobs/{id}/cancel")).unwrap();
        assert_eq!(fs::read(marker).unwrap(), b"");
        assert!(job.cancellation_requested().unwrap());
        let result = job.finish(Status::Pass, "fixture complete").unwrap();
        assert_eq!(result.status, Status::Infra);
        assert_eq!(
            result
                .infra_events
                .iter()
                .filter(|event| event.kind == "cancelled")
                .count(),
            1
        );
        let err = state.scheduler().unwrap().cancel(&coordinator(), id).unwrap_err();
        assert_eq!(err.to_string(), format!("{id} finished"));
        let audit = fs::read_to_string(state.path("state/audit.jsonl").unwrap()).unwrap();
        assert_eq!(audit.lines().count(), 1);
        let line: Value = serde_json::from_str(audit.trim()).unwrap();
        assert_eq!(line["cancelled"], "running");
    }

    #[test]
    fn running_cancel_kill_at_audit_and_marker_has_defined_commit_point() {
        for (stage, committed) in [("queue-running-cancel-audited", false), ("queue-cancel-marker", true)] {
            let fixture = Fixture::new();
            let state = state(&fixture);
            let job = state.scheduler().unwrap().create_admitted(spec(&fixture.1)).unwrap();
            let marker = fixture.0.join("checkpoint");
            let mut child = Command::new(std::env::current_exe().unwrap())
                .args(["--exact", "job::tests::pt22::queue_crash_child"])
                .env("PT22_TEST_ROOT", &fixture.0)
                .env("PT22_TEST_OPERATION", "cancel-running")
                .env("PT22_TEST_JOB_ID", &fixture.1)
                .env("ROUNDS_TEST_CHECKPOINT", stage)
                .env("ROUNDS_TEST_MARKER", &marker)
                .stdout(Stdio::null())
                .spawn()
                .unwrap();
            let deadline = Instant::now() + FIXTURE_TIMEOUT;
            while !marker.exists() && Instant::now() < deadline && child.try_wait().unwrap().is_none() {
                std::thread::sleep(Duration::from_millis(5));
            }
            let reached = marker.exists();
            let _ = child.kill();
            child.wait().unwrap();
            assert!(reached, "{stage}");
            assert_eq!(job.cancellation_requested().unwrap(), committed);
            if !committed {
                state.scheduler().unwrap().cancel(&coordinator(), &fixture.1).unwrap();
            }
            let result = job.finish(Status::Fail, "fixture").unwrap();
            assert_eq!(result.status, Status::Infra);
            assert_eq!(
                result
                    .infra_events
                    .iter()
                    .filter(|event| event.kind == "cancelled")
                    .count(),
                1
            );
        }
    }

    #[test]
    fn running_cancel_publishes_infra_and_needs_reset() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let fake = Fake::default();
        let id = queued(0).job_id;
        state.scheduler().unwrap().submit(queued(0), None).unwrap();
        let deadline = Instant::now() + FIXTURE_TIMEOUT;
        schedule_with(&state, &fake, || Ok(measurement(110)), &mut || {
            assert!(Instant::now() < deadline);
            if fake.start.lock().unwrap().is_empty() {
                return Ok(true);
            }
            let cancellation = state.scheduler()?.cancel(&coordinator(), &id);
            fake.release.store(true, Ordering::Release);
            cancellation?;
            Ok(false)
        })
        .unwrap();
        let listing = serde_json::to_value(state.scheduler().unwrap().listing(true).unwrap()).unwrap();
        let result = finished_result(&state, &listing["finished"][0]);
        assert_eq!(result["status"], "infra");
        assert_eq!(result["infra_events"][0]["kind"], "cancelled");
        assert_eq!(slot_state(&state, "c01")["state"], "needs-reset");
    }

    #[test]
    fn refusal_history_survives_restart_and_global_pressure_ends_pass() {
        let fixture = Fixture::new();
        let original = state(&fixture);
        {
            let scheduler = original.scheduler().unwrap();
            scheduler.submit(queued(1), Some(1)).unwrap();
            scheduler.submit(queued(0), Some(9)).unwrap();
        }
        let backend = Recording {
            slots: vec!["c01"],
            order: Mutex::new(Vec::new()),
            checkpoint: None,
        };
        for _ in 0..2 {
            let state = State::open(&fixture.0).unwrap();
            let samples = std::cell::Cell::new(0);
            let mut first = true;
            schedule_with(
                &state,
                &backend,
                || {
                    let sampled = samples.replace(samples.get() + 1);
                    Ok(measurement(if sampled == 0 { 5 } else { 110 }))
                },
                &mut || Ok(std::mem::take(&mut first)),
            )
            .unwrap();
            assert_eq!(samples.get(), 1);
            assert!(backend.order.lock().unwrap().is_empty());
        }
        let state = State::open(&fixture.0).unwrap();
        let listing = serde_json::to_value(state.scheduler().unwrap().listing(false).unwrap()).unwrap();
        let high = &listing["waiting"][0];
        assert_eq!(high["queued_utc"].as_str().unwrap().len(), 20);
        assert_eq!(high["wait"]["count"], 2);
        assert_eq!(high["wait"]["last_reason"], "memory");
        assert!(listing["waiting"][1]["wait"].is_null());
        let deadline = Instant::now() + FIXTURE_TIMEOUT;
        schedule_with(&state, &backend, || Ok(measurement(110)), &mut || {
            assert!(Instant::now() < deadline);
            Ok(backend.order.lock().unwrap().len() < 2)
        })
        .unwrap();
        let listing = serde_json::to_value(state.scheduler().unwrap().listing(true).unwrap()).unwrap();
        let row = listing["finished"]
            .as_array()
            .unwrap()
            .iter()
            .find(|row| row["job_id"] == queued(0).job_id)
            .unwrap();
        let result = finished_result(&state, row);
        let events = result["infra_events"].as_array().unwrap();
        assert_eq!(events.len(), 1);
        assert_eq!(events[0]["kind"], "admission-wait");
        assert_eq!(events[0]["step"], "admission");
        assert_eq!(events[0]["detail"], high["wait"]);
    }

    #[test]
    fn corrupt_state_isolated_and_guest_submission_requires_custody() {
        let fixture = Fixture::new();
        let state = State::open(&fixture.0).unwrap();
        assert_eq!(
            state.scheduler().unwrap().submit(queued(0), None).unwrap_err().kind(),
            io::ErrorKind::PermissionDenied
        );
        let state = self::state(&fixture);
        state.write("state/slots/c01.json", b"{bad").unwrap();
        state.write("state/audit.jsonl", b"{bad\n").unwrap();
        let scheduler = state.scheduler().unwrap();
        assert!(scheduler.recovery_errors.contains_key("c01"));
        assert!(scheduler.recovery_errors.contains_key("audit.jsonl:1"));
        let attention = serde_json::to_value(super::super::status(&state).unwrap()).unwrap();
        let items = attention["attention"].as_array().unwrap();
        assert!(
            items
                .iter()
                .any(|item| item["kind"] == "slot" && item["id"] == "c01" && item["path"] == "state/slots/c01.json")
        );
        assert!(
            items
                .iter()
                .any(|item| item["kind"] == "audit" && item["id"] == "1" && item["path"] == "state/audit.jsonl")
        );

        assert_eq!(fs::read(state.path("state/slots/c01.json").unwrap()).unwrap(), b"{bad");
        scheduler.submit(queued(0), None).unwrap();
        scheduler.cancel(&queued(0).caller, &queued(0).job_id).unwrap();
        drop(scheduler);
        let scheduler = state.scheduler().unwrap();
        let listing = serde_json::to_value(scheduler.listing(false).unwrap()).unwrap();
        assert!(listing["waiting"].as_array().unwrap().is_empty());
    }

    /// 4.10: timestamps take precedence over job IDs within a priority.
    #[test]
    fn review2_fifo_across_second_boundary() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let scheduler = state.scheduler().unwrap();
        scheduler.submit(queued(6), None).unwrap();
        scheduler.submit(queued(5), None).unwrap();
        for (index, utc) in [(6, "2026-12-04T00:00:00Z"), (5, "2026-12-04T00:00:01Z")] {
            let path = format!("state/queue/{}.json", queued(index).job_id);
            let mut value: Value = read_json(&state.path(&path).unwrap()).unwrap().unwrap();
            value["queued_utc"] = json!(utc);
            value.as_object_mut().unwrap().remove("queue_seq");
            state.json(path, &value).unwrap();
        }
        let listing = serde_json::to_value(scheduler.listing(false).unwrap()).unwrap();
        let ids: Vec<_> = listing["waiting"]
            .as_array()
            .unwrap()
            .iter()
            .map(|row| row["job_id"].as_str().unwrap().to_owned())
            .collect();
        assert_ne!(listing["waiting"][0]["queued_utc"], listing["waiting"][1]["queued_utc"]);
        assert_eq!(ids, vec![queued(6).job_id, queued(5).job_id], "FIFO across seconds");
    }

    /// 8.6: wait.first_utc is set once; admission.waited_ms is admission time
    /// minus queued_utc.
    #[test]
    fn review2_wait_first_utc_kept_and_waited_ms() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        state.scheduler().unwrap().submit(queued(0), None).unwrap();
        let backend = Recording {
            slots: vec!["c01"],
            order: Mutex::new(Vec::new()),
            checkpoint: None,
        };
        for _ in 0..2 {
            let mut first = true;
            schedule_with(&state, &backend, || Ok(measurement(5)), &mut || {
                Ok(std::mem::take(&mut first))
            })
            .unwrap();
            std::thread::sleep(Duration::from_millis(1100));
        }
        let deadline = Instant::now() + FIXTURE_TIMEOUT;
        schedule_with(&state, &backend, || Ok(measurement(110)), &mut || {
            assert!(Instant::now() < deadline);
            Ok(backend.order.lock().unwrap().is_empty())
        })
        .unwrap();
        let listing = serde_json::to_value(state.scheduler().unwrap().listing(true).unwrap()).unwrap();
        let result = finished_result(&state, &listing["finished"][0]);
        let wait = &result["infra_events"][0]["detail"];
        assert_eq!(wait["count"], 2);
        assert!(
            wait["first_utc"].as_str().unwrap() < wait["last_utc"].as_str().unwrap(),
            "{wait}"
        );
        assert!(result["admission"]["waited_ms"].as_u64().unwrap() >= 2000, "{result}");
    }

    #[test]
    fn review2_refuse_crash_child() {
        let Some(root) = std::env::var_os("REVIEW2_TEST_ROOT") else {
            return;
        };
        let state = State::open(Path::new(&root)).unwrap();
        let backend = Recording {
            slots: vec!["c01"],
            order: Mutex::new(Vec::new()),
            checkpoint: None,
        };
        schedule_with(&state, &backend, || Ok(measurement(5)), &mut || Ok(true)).unwrap();
        panic!("checkpoint was not reached");
    }

    /// Rule 7: SIGKILL while the scheduler rewrites the queue file's wait record.
    #[test]
    fn review2_kill_during_refusal_write() {
        for (stage, count) in [("atomic-before-rename", 1), ("atomic-after-rename", 2)] {
            let fixture = Fixture::new();
            let state = state(&fixture);
            state.scheduler().unwrap().submit(queued(0), None).unwrap();
            let backend = Recording {
                slots: vec!["c01"],
                order: Mutex::new(Vec::new()),
                checkpoint: None,
            };
            let mut first = true;
            schedule_with(&state, &backend, || Ok(measurement(5)), &mut || {
                Ok(std::mem::take(&mut first))
            })
            .unwrap();
            let marker = fixture.0.join("checkpoint");
            let mut child = Command::new(std::env::current_exe().unwrap())
                .args(["--exact", "job::tests::pt22::review2_refuse_crash_child"])
                .env("REVIEW2_TEST_ROOT", &fixture.0)
                .env("ROUNDS_TEST_CHECKPOINT", stage)
                .env("ROUNDS_TEST_MARKER", &marker)
                .stdout(Stdio::null())
                .spawn()
                .unwrap();
            let deadline = Instant::now() + FIXTURE_TIMEOUT;
            while !marker.exists() && Instant::now() < deadline && child.try_wait().unwrap().is_none() {
                std::thread::sleep(Duration::from_millis(5));
            }
            let reached = marker.exists();
            let _ = child.kill();
            child.wait().unwrap();
            assert!(reached, "child did not reach {stage}");
            let mut first = None;
            for _ in 0..2 {
                let scheduler = state.scheduler().unwrap();
                assert!(
                    scheduler.recovery_errors.is_empty(),
                    "{stage}: {:?}",
                    scheduler.recovery_errors
                );
                let listing = serde_json::to_value(scheduler.listing(true).unwrap()).unwrap();
                assert_eq!(listing["waiting"].as_array().unwrap().len(), 1, "{stage}");
                assert_eq!(listing["waiting"][0]["wait"]["count"], count, "{stage}");
                assert!(listing["finished"].as_array().unwrap().is_empty());
                let temps: Vec<_> = fs::read_dir(state.path("state/queue").unwrap())
                    .unwrap()
                    .map(|entry| entry.unwrap().file_name())
                    .filter(|name| name.to_string_lossy().contains(".tmp."))
                    .collect();
                assert!(temps.is_empty(), "{stage}: {temps:?}");
                if let Some(first) = &first {
                    assert_eq!(first, &listing, "{stage}: recovery not stable");
                }
                first = Some(listing);
            }
        }
    }

    /// An unreadable queue file or invalid timestamp must leave other jobs runnable.
    #[test]
    fn review2_corrupt_queue_file_is_isolated() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        state.scheduler().unwrap().submit(queued(1), None).unwrap();
        state
            .write(format!("state/queue/{}.json", queued(0).job_id), b"{bad")
            .unwrap();
        let scheduler = state.scheduler().unwrap();
        scheduler.submit(queued(2), None).unwrap();
        let path = format!("state/queue/{}.json", queued(2).job_id);
        let mut invalid: Value = read_json(&state.path(&path).unwrap()).unwrap().unwrap();
        invalid["queued_utc"] = json!("invalid");
        state.json(path, &invalid).unwrap();
        let listing = serde_json::to_value(scheduler.listing(false).unwrap()).unwrap();
        assert_eq!(listing["waiting"].as_array().unwrap().len(), 1);
        assert_eq!(listing["waiting"][0]["job_id"], queued(1).job_id);
        let status = serde_json::to_value(super::super::status(&state).unwrap()).unwrap();
        let attention = status["attention"].as_array().unwrap();
        assert_eq!(
            attention
                .iter()
                .filter(|item| item["kind"] == "queue" && item["reason"] == "internal")
                .count(),
            2
        );
        for index in [0, 2] {
            let id = queued(index).job_id;
            assert!(
                attention
                    .iter()
                    .any(|item| item["id"] == id && item["path"] == format!("state/queue/{id}.json"))
            );
        }
        drop(scheduler);
        let backend = Recording {
            slots: vec!["c01"],
            order: Mutex::new(Vec::new()),
            checkpoint: None,
        };
        let deadline = Instant::now() + FIXTURE_TIMEOUT;
        let outcome = schedule_with(&state, &backend, || Ok(measurement(110)), &mut || {
            Ok(Instant::now() < deadline && backend.order.lock().unwrap().is_empty())
        });
        outcome.unwrap();
        assert_eq!(*backend.order.lock().unwrap(), vec![(queued(1).job_id, false)]);
    }

    /// S7 (custody in the dispatch path): a queued run is not leased once
    /// custody.json is absent.
    #[test]
    fn review2_dispatch_requires_custody() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        state.scheduler().unwrap().submit(queued(0), None).unwrap();
        state.remove("state/custody.json").unwrap();
        let backend = Recording {
            slots: vec!["c01"],
            order: Mutex::new(Vec::new()),
            checkpoint: None,
        };
        let mut polls = 0;
        schedule_with(&state, &backend, || Ok(measurement(110)), &mut || {
            polls += 1;
            Ok(polls < 3)
        })
        .unwrap();
        assert!(backend.order.lock().unwrap().is_empty(), "leased without custody");
    }

    /// A job killed at `intent` returns to the queue; the next pass must run it
    /// (create_admitted's retry path after a `failed` ledger line).
    #[test]
    fn review2_intent_kill_is_dispatched_again() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        state.scheduler().unwrap().submit(queued(0), None).unwrap();
        let marker = fixture.0.join("checkpoint");
        let mut child = Command::new(std::env::current_exe().unwrap())
            .args(["--exact", "job::tests::pt22::queue_crash_child"])
            .env("PT22_TEST_ROOT", &fixture.0)
            .env("PT22_TEST_OPERATION", "lease")
            .env("ROUNDS_TEST_CHECKPOINT", "intent")
            .env("ROUNDS_TEST_MARKER", &marker)
            .stdout(Stdio::null())
            .spawn()
            .unwrap();
        let deadline = Instant::now() + FIXTURE_TIMEOUT;
        while !marker.exists() && Instant::now() < deadline && child.try_wait().unwrap().is_none() {
            std::thread::sleep(Duration::from_millis(5));
        }
        let reached = marker.exists();
        let _ = child.kill();
        child.wait().unwrap();
        assert!(reached);
        let backend = Recording {
            slots: vec!["c01"],
            order: Mutex::new(Vec::new()),
            checkpoint: None,
        };
        let deadline = Instant::now() + FIXTURE_TIMEOUT;
        schedule_with(&state, &backend, || Ok(measurement(110)), &mut || {
            assert!(Instant::now() < deadline, "not dispatched again");
            Ok(backend.order.lock().unwrap().is_empty())
        })
        .unwrap();
        let listing = serde_json::to_value(state.scheduler().unwrap().listing(true).unwrap()).unwrap();
        assert_eq!(listing["finished"][0]["status"], "pass", "{listing}");
    }

    #[test]
    fn pinned_no_slot_allows_other_slot() {
        let fixture = Fixture::new();
        let state = state(&fixture);
        let scheduler = state.scheduler().unwrap();
        let mut pinned = queued(0);
        pinned.request = json!({"slot": "c02"});
        scheduler.submit(pinned, None).unwrap();
        scheduler.submit(queued(1), None).unwrap();
        drop(scheduler);
        let backend = Recording {
            slots: vec!["c01"],
            order: Mutex::new(Vec::new()),
            checkpoint: None,
        };
        let mut first = true;
        schedule_with(&state, &backend, || Ok(measurement(110)), &mut || {
            Ok(std::mem::take(&mut first))
        })
        .unwrap();
        let listing = serde_json::to_value(state.scheduler().unwrap().listing(false).unwrap()).unwrap();
        let row = &listing["waiting"][0];
        assert_eq!(row["job_id"], queued(0).job_id);
        assert_eq!(row["wait"]["count"], 1, "{row}");
        assert_eq!(row["wait"]["last_reason"], "no-slot", "{row}");
        assert_eq!(listing["waiting"].as_array().unwrap().len(), 1);
    }
}

// Stand-in for the PT-22 running-cancel transaction, sharing its lock and commit order.
fn cancel_fixture(state: &State, paths: &JobPaths) -> u8 {
    let _lock = state.lock("scheduler", LOCK_WAIT).unwrap();
    cancel_fixture_locked(state, paths)
}

fn cancel_fixture_locked(state: &State, paths: &JobPaths) -> u8 {
    if !job_lock_held(state, &paths.job).unwrap()
        || !read_json::<JobRecord>(&paths.job.join("job.json"))
            .unwrap()
            .is_some_and(|record| !record.state.starts_with("done:"))
    {
        return 2;
    }
    append(&state.path("cancel-audit.jsonl").unwrap(), &"cancelled").unwrap();
    state.write(paths.job.join("cancel"), b"").unwrap();
    0
}

#[test]
fn cancel_is_serialized_with_the_end_decision() {
    for stage in ["end-1-wait", "end-1-checked", "end-1-written", "done"] {
        let fixture = Fixture::new();
        let state = State::open(&fixture.0).unwrap();
        let paths = JobPaths::new(&state, &fixture.1).unwrap();
        let marker = state
            .path(if stage == "end-1-wait" {
                "short-end-wait"
            } else {
                "checkpoint"
            })
            .unwrap();
        let mut owner = checkpoint_child(&fixture, "job_child", stage, &marker);
        wait_marker(&mut owner, &marker, stage);
        let code = if stage == "end-1-wait" {
            let scheduler = state.lock("scheduler", LOCK_WAIT).unwrap();
            fs::write(marker.with_extension("resume"), b"").unwrap();
            wait_for_scheduler_retry(&paths);
            let code = cancel_fixture_locked(&state, &paths);
            drop(scheduler);
            code
        } else if matches!(stage, "end-1-checked" | "end-1-written") {
            let record = read_json::<JobRecord>(&paths.job.join("job.json")).unwrap().unwrap();
            assert_eq!(
                record.state,
                if stage == "end-1-written" {
                    "done:pass"
                } else {
                    "finishing"
                }
            );
            let competing = state.lock("scheduler", Duration::ZERO);
            std::thread::scope(|scope| {
                let cancel_state = State::open(&fixture.0).unwrap();
                let cancel_paths = JobPaths::new(&cancel_state, &fixture.1).unwrap();
                let cancel = scope.spawn(move || cancel_fixture(&cancel_state, &cancel_paths));
                // Always release the child, including when checking a lock mutant.
                let lock_held = matches!(&competing, Err(error) if error.kind() == io::ErrorKind::TimedOut);
                drop(competing);
                fs::write(marker.with_extension("resume"), b"").unwrap();
                let code = cancel.join().unwrap();
                assert!(lock_held, "scheduler was free inside end step 1");
                code
            })
        } else {
            let code = cancel_fixture(&state, &paths);
            fs::write(marker.with_extension("resume"), b"").unwrap();
            code
        };
        assert!(owner.0.wait().unwrap().success(), "{stage}");
        let result = read_json::<Document>(&paths.run.join("result.json")).unwrap().unwrap();
        let was_cancelled = stage == "end-1-wait";
        assert_eq!(code, if was_cancelled { 0 } else { 2 }, "{stage}");
        assert_eq!(
            result.status,
            if was_cancelled { Status::Infra } else { Status::Pass },
            "{stage}"
        );
        assert_eq!(
            result
                .infra_events
                .iter()
                .filter(|event| event.kind == "cancelled")
                .count(),
            usize::from(was_cancelled)
        );
        assert_eq!(state.path("cancel-audit.jsonl").unwrap().exists(), was_cancelled);
    }
}

#[test]
fn scheduler_held_through_retry_does_not_change_job_result() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let paths = JobPaths::new(&state, &fixture.1).unwrap();
    let marker = state.path("short-end-wait").unwrap();
    let mut owner = checkpoint_child(&fixture, "job_child", "end-1-wait", &marker);
    wait_marker(&mut owner, &marker, "end-1-wait");
    let scheduler = state.lock("scheduler", LOCK_WAIT).unwrap();
    fs::write(marker.with_extension("resume"), b"").unwrap();
    // The former 40 s hold outlasted the 30 s production scheduler wait to force a Retry. "short-end-wait" sets
    // the 100 ms fixture wait instead, and the lock is released only after the Retry is recorded, so the test
    // still checks that end step 1 retries and never abandons the job.
    wait_for_scheduler_retry(&paths);
    drop(scheduler);
    assert!(owner.0.wait().unwrap().success(), "job abandoned end step 1");
    let result = read_json::<Document>(&paths.run.join("result.json")).unwrap().unwrap();
    assert_eq!(result.status, Status::Pass);
    assert_eq!(
        steps_for(&paths)
            .unwrap()
            .iter()
            .filter(|step| step.op == StepOp::Retry)
            .count(),
        1
    );
}

fn wait_for_scheduler_retry(paths: &JobPaths) {
    let deadline = Instant::now() + Duration::from_secs(5);
    while !steps_for(paths).unwrap().iter().any(|step| step.op == StepOp::Retry) {
        assert!(Instant::now() < deadline, "no scheduler retry");
        std::thread::sleep(Duration::from_millis(10));
    }
}

#[test]
fn killed_after_scheduler_retry_recovers_last_work_step() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let paths = JobPaths::new(&state, &fixture.1).unwrap();
    let marker = state.path("short-end-wait").unwrap();
    let mut owner = checkpoint_child(&fixture, "job_child", "end-1-wait", &marker);
    wait_marker(&mut owner, &marker, "end-1-wait");
    let scheduler = state.lock("scheduler", LOCK_WAIT).unwrap();
    fs::write(marker.with_extension("resume"), b"").unwrap();
    wait_for_scheduler_retry(&paths);
    owner.0.kill().unwrap();
    owner.0.wait().unwrap();
    drop(scheduler);
    wait_for_job_unlock(&state, &paths.job);
    drop(state.scheduler().unwrap());
    let result = read_json::<Document>(&paths.run.join("result.json")).unwrap().unwrap();
    assert_eq!(result.status, Status::Infra);
    let recovered = result
        .infra_events
        .iter()
        .find(|event| event.kind == "tool-recovered")
        .unwrap();
    assert_eq!(recovered.step, "test");
}

#[test]
fn finish_refuses_a_scheduler_lock_held_by_the_caller() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let scheduler = state.scheduler().unwrap();
    let job = scheduler.create_admitted(spec(&fixture.1)).unwrap();
    let error = job.finish(Status::Pass, "passed").unwrap_err();
    assert!(error.to_string().contains("job operation while holding"));
    assert!(error.to_string().ends_with("scheduler.lock"));
}

#[test]
fn heavy_step_admission_counts_live_reservations_and_prunes_by_age() {
    use crate::admission::{Decision, Recent, check_with};
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let scheduler = state.scheduler().unwrap();
    let _job = scheduler.create_admitted(spec(&fixture.1)).unwrap();
    drop(scheduler);
    let planned = Bounds { cpus: 1, mem_gib: 0 };
    let sample = || {
        Ok(CpuSample {
            percent: 60.0,
            cpus: 10,
            ended: Instant::now(),
        })
    };
    assert!(matches!(
        check_with(
            &state,
            &fixture.1,
            "compile",
            planned,
            None,
            || Ok(Duration::MAX),
            (|_| sample(), Measurement::read)
        )
        .unwrap(),
        Decision::Wait("cpu")
    ));

    let path = "state/recent-admissions.json";
    let scheduler = state.scheduler().unwrap();
    let mut file: serde_json::Value = read_json(&state.path(path).unwrap()).unwrap().unwrap();
    file["entries"][0]["at_utc"] = serde_json::json!(utc_at(SystemTime::now() - Duration::from_secs(61)));
    state.json(path, &file).unwrap();
    assert!(Recent::read(&state).unwrap().bounds().is_empty());
    drop(scheduler);

    let mut samples = 0;
    let mut stale = || {
        samples += 1;
        Ok(CpuSample {
            percent: 0.0,
            cpus: 10,
            ended: Instant::now() - Duration::from_secs(6),
        })
    };
    assert!(matches!(
        check_with(
            &state,
            &fixture.1,
            "compile",
            planned,
            None,
            || Ok(Duration::MAX),
            (|_| stale(), Measurement::read)
        )
        .unwrap(),
        Decision::Wait("cpu")
    ));
    assert_eq!(samples, 3);

    let Decision::Admitted(admission) = check_with(
        &state,
        &fixture.1,
        "compile",
        planned,
        None,
        || Ok(Duration::MAX),
        (|_| sample(), Measurement::read),
    )
    .unwrap() else {
        panic!("expired admission still affected the decision");
    };
    assert!(admission.recent_admitted.is_empty());
    let file: serde_json::Value = read_json(&state.path(path).unwrap()).unwrap().unwrap();
    let entries = file["entries"].as_array().unwrap();
    assert_eq!(entries.len(), 1);
    assert_eq!(entries[0]["job_id"], fixture.1);
    assert_eq!(entries[0]["step"], "compile");
}

#[test]
fn optional_runtime_fields_read_legacy_documents() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let scheduler = state.scheduler().unwrap();
    let job = scheduler.create_admitted(spec(&fixture.1)).unwrap();
    let mut record = serde_json::to_value(&job.record).unwrap();
    let object = record.as_object_mut().unwrap();
    object.remove("artifact_keys");
    object.insert("future".into(), serde_json::json!({"field": true}));
    let decoded: JobRecord = serde_json::from_value(record.clone()).unwrap();
    assert!(decoded.artifact_keys.is_none());
    assert!(decoded.admitted_slot_states.is_none());
    assert!(decoded.completed.is_none());
    let mut invalid_record = record.clone();
    invalid_record["admitted_slot_states"] = serde_json::Value::Null;
    assert!(serde_json::from_value::<JobRecord>(invalid_record).is_err());
    let mut invalid_record = record.clone();
    invalid_record["spec"]["schema"] = "rounds.result/2".into();
    assert!(serde_json::from_value::<JobRecord>(invalid_record).is_err());
    let mut invalid_record = record;
    invalid_record["state"] = 0.into();
    assert!(serde_json::from_value::<JobRecord>(invalid_record).is_err());
    let mut line = serde_json::to_value(Event::path("card", "457", &job.paths.job)).unwrap();
    line["op"] = serde_json::json!("card-done");
    let decoded: Event = serde_json::from_value(line.clone()).unwrap();
    assert_eq!(decoded.card_done_boundary(), 0);
    assert!(decoded.detail.is_none());
    line["detail"] = serde_json::json!({"reason":"wine-stop","cause":"server-alive","digest":"digest","processes":[],"message":"still running"});
    let decoded: Event = serde_json::from_value(line).unwrap();
    assert_eq!(decoded.detail.unwrap().retries, 0);
}

#[test]
fn cancel_at_step_boundary_keeps_quarantine_and_emits_one_event() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let scheduler = state.scheduler().unwrap();
    let mut job = scheduler.create_admitted(spec(&fixture.1)).unwrap();
    drop(scheduler);
    assert_eq!(cancel_fixture(&state, &job.paths), 0);
    let step = LocalStep {
        wine: true,
        name: "must-not-run".into(),
        program: "/missing".into(),
        args: vec![],
        env: vec![],
        timeout: Duration::from_secs(1),
        failure: Status::Infra,
    };
    assert!(matches!(
        job.run_step(&step, Path::new("/missing")),
        Ok(StepOutcome::Cancelled)
    ));
    assert!(matches!(
        job.check_admission("build", Bounds { cpus: 4, mem_gib: 8 }),
        Ok(crate::admission::Decision::Cancelled)
    ));
    let result = job.finish(Status::Quarantined, "quarantined").unwrap();
    assert_eq!(result.status, Status::Quarantined);
    assert_eq!(
        result
            .infra_events
            .iter()
            .filter(|event| event.kind == "cancelled")
            .count(),
        1
    );
}

#[test]
fn serial_gate_replaces_its_reservation_and_releases_it_while_waiting() {
    use crate::admission::{Decision, Recent, check_with};
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let gate_id = fixture.1.replacen("test-", "gate-", 1);
    let mut doc = spec(&gate_id);
    doc.kind = "gate".into();
    let planned = doc.admission.planned;
    let scheduler = state.scheduler().unwrap();
    let _gate = scheduler.create_admitted(doc).unwrap();
    let _peer = scheduler.create_admitted(spec(&fixture.1)).unwrap();
    drop(scheduler);
    let check = |busy| {
        check_with(
            &state,
            &gate_id,
            "manifests",
            planned,
            Some(&gate_id),
            || Ok(Duration::MAX),
            (
                |_| {
                    Ok(CpuSample {
                        percent: busy,
                        cpus: 10,
                        ended: Instant::now(),
                    })
                },
                |_, _| {
                    Ok(Measurement {
                        cpu_percent: busy,
                        cpus: 10,
                        total_memory: 100 * GIB,
                        available_memory: 100 * GIB,
                        free_bytes: 110 * GIB,
                    })
                },
            ),
        )
        .unwrap()
    };
    // Two 4-CPU reservations plus five percent measured load fit exactly.
    // The superseded 4-CPU reservation must not be added a second time.
    for _ in 0..2 {
        let Decision::Admitted(note) = check(5.0) else {
            panic!("serial gate refused")
        };
        assert_eq!(note.recent_admitted, [fixture.1.as_str()]);
        assert_eq!(Recent::read(&state).unwrap().bounds().len(), 2);
    }
    assert!(matches!(check(6.0), Decision::Wait("cpu")));
    let left = Recent::read(&state).unwrap().bounds();
    assert_eq!(left.len(), 1);
    assert_eq!(left[0].0, fixture.1);
}

#[test]
fn shared_recent_admissions_influence_the_next_cli_job() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let scheduler = state.scheduler().unwrap();
    let live = scheduler.create_admitted(spec(&fixture.1)).unwrap();
    let mut recent = crate::admission::Recent::read(&state).unwrap();
    let planned = Bounds { cpus: 0, mem_gib: 0 };
    recent
        .record(&state, "test-20261204T000000Z-00000001", "admission", planned)
        .unwrap();
    drop(scheduler);
    let id = "test-20261204T000000Z-00000002";
    let sample = CpuSample {
        percent: 0.0,
        cpus: 22,
        ended: Instant::now(),
    };
    let scheduler = state.scheduler().unwrap();
    let cli = scheduler
        .create(spec(id), planned, &sample, 0, vec!["artifact".into()])
        .unwrap()
        .unwrap();
    assert_eq!(cli.result.admission.recent_admitted, std::slice::from_ref(&fixture.1));
    assert_eq!(cli.record.artifact_keys.as_deref().unwrap(), ["artifact"]);
    assert_eq!(crate::admission::Recent::read(&state).unwrap().bounds().len(), 2);
    drop(scheduler);
    drop(live);
    drop(cli);
}

#[test]
fn missing_tree_prevents_the_first_work_step() {
    missing_tree_case(false, Status::Pass, Status::Infra);
}

#[test]
fn missing_compare_base_prevents_the_first_work_step() {
    missing_tree_case(true, Status::Pass, Status::Infra);
}

#[test]
fn missing_tree_preserves_quarantine() {
    missing_tree_case(false, Status::Quarantined, Status::Quarantined);
}

fn missing_tree_case(compare: bool, status: Status, expected: Status) {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let scheduler = state.scheduler().unwrap();
    let id = "build-20261204T000000Z-00000003";
    let mut document = spec(id);
    document.kind = "build".into();
    let build = Document::decode(include_bytes!("../../../../tests/fixtures/results/build.json")).unwrap();
    document.block = build.block;
    document.inputs.tree = "a".repeat(40);
    let mirror = state.path("mirror/vgpu-drivers.git").unwrap();
    fs::create_dir_all(&mirror).unwrap();
    assert!(
        Command::new("/usr/bin/git")
            .current_dir(&mirror)
            .args(["init", "--bare", "--quiet"])
            .status()
            .unwrap()
            .success()
    );
    if compare {
        let output = Command::new("/usr/bin/git")
            .current_dir(&mirror)
            .args(["mktree"])
            .stdin(Stdio::null())
            .output()
            .unwrap();
        assert!(output.status.success());
        document.inputs.tree = String::from_utf8(output.stdout).unwrap().trim().into();
    }
    let missing = if compare { "b".repeat(40) } else { "a".repeat(40) };
    document.inputs.base_tree = Some("b".repeat(40));
    let mut job = scheduler.create_with_artifacts(document, Vec::new()).unwrap();
    drop(scheduler);
    for name in ["mirror", "artifact-fixture"] {
        let lock = state.lock(name, LOCK_WAIT).unwrap();
        let error = job.check_tree().unwrap_err();
        assert!(error.to_string().contains("job operation while holding"));
        assert!(steps_for(&job.paths).unwrap().is_empty());
        drop(lock);
    }
    let step = LocalStep {
        wine: true,
        name: "compile".into(),
        program: "/missing".into(),
        args: vec![],
        env: vec![],
        timeout: Duration::from_secs(1),
        failure: Status::Infra,
    };
    assert!(matches!(
        job.run_step(&step, Path::new("/missing")),
        Ok(StepOutcome::TreeRemoved)
    ));
    let result = job.finish(status, "finished").unwrap();
    assert_eq!(result.status, expected);
    assert_eq!(result.timings.steps[0].name, "tree-check");
    assert_eq!(result.infra_events[0].detail, serde_json::json!({"tree": missing}));
}

#[test]
fn recovery_clears_the_renamed_toolchain_under_its_lock() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let digest = "a".repeat(64);
    let original = state.path(format!("toolchain/{digest}")).unwrap();
    let renamed = state.path(format!("toolchain/.removing-{digest}")).unwrap();
    fs::create_dir_all(&renamed).unwrap();
    state
        .ledger()
        .unwrap()
        .record(&mut Event::path("toolchain", &digest, &original), Op::Removing)
        .unwrap();
    let lock = state.try_toolchain_lock().unwrap().unwrap();
    drop(state.scheduler().unwrap());
    assert!(renamed.exists());
    drop(lock);
    drop(state.scheduler().unwrap());
    assert!(!renamed.exists());
    assert_eq!(state.ledger().unwrap().events().last().unwrap().op, Op::Removed);
}

#[test]
fn corrupt_recent_admissions_are_reported_and_do_not_block_creation() {
    for data in [b"{".as_slice(), br#"{"schema":"rounds.recent/99","entries":[]}"#] {
        let fixture = Fixture::new();
        let state = State::open(&fixture.0).unwrap();
        let path = crate::admission::RECENT_PATH;
        state.write(path, data).unwrap();
        assert!(
            status(&state)
                .unwrap()
                .attention
                .iter()
                .any(|entry| { entry.id == "recent-admissions" && entry.reason == "internal" })
        );
        let scheduler = state.scheduler().unwrap();
        assert!(crate::admission::Recent::read(&state).unwrap().bounds().is_empty());
        let job = scheduler.create_admitted(spec(&fixture.1)).unwrap();
        let record: serde_json::Value = read_json(&job.paths.job.join("job.json")).unwrap().unwrap();
        assert!(record.get("artifact_keys").is_none());
        assert_eq!(crate::admission::Recent::read(&state).unwrap().bounds().len(), 1);
        assert!(status(&state).unwrap().attention.is_empty());
    }
}

#[test]
fn heavy_step_admission_refuses_incompatible_lock_before_sampling() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    for lock in [
        "mirror",
        "artifact-fixture",
        "scheduler",
        "versions",
        "ledger",
        "post-test",
        "work-test",
    ] {
        let _held = state.lock(lock, LOCK_WAIT).unwrap();
        let error = crate::admission::check_with(
            &state,
            &fixture.1,
            "build",
            Bounds { cpus: 1, mem_gib: 1 },
            None,
            || Ok(Duration::MAX),
            (
                |_| {
                    panic!("sampled while holding {lock}");
                },
                Measurement::read,
            ),
        )
        .err()
        .unwrap();
        assert!(error.to_string().contains("job operation while holding"));
    }
}

#[test]
fn allocated_size_counts_sparse_files_and_hard_links_by_blocks() {
    let fixture = Fixture::new();
    let path = fixture.0.join("sparse");
    let alias = fixture.0.join("alias");
    let mut file = File::create(&path).unwrap();
    file.set_len(GIB).unwrap();
    file.write_all(&[1; 4096]).unwrap();
    file.sync_all().unwrap();
    fs::hard_link(&path, &alias).unwrap();
    let first = allocated_size([&path, &alias]).unwrap();
    assert_eq!(first, fs::metadata(&path).unwrap().blocks() * 512);
    assert!(first < (1 << 20));
    file.write_all(&vec![1; 2 << 20]).unwrap();
    file.sync_all().unwrap();
    assert!(allocated_size([&path]).unwrap() > (1 << 20));
}

#[test]
fn build_wine_stop_skips_an_idle_prefix_without_a_toolchain() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let id = fixture.1.replacen("test-", "build-", 1);
    let mut document = spec(&id);
    document.kind = "build".into();
    let mut job = state.scheduler().unwrap().create_admitted(document).unwrap();
    let prefix = job.scratch().join("wine");
    fs::create_dir_all(&prefix).unwrap();
    job.stop_build_wine().unwrap();
    assert!(prefix.is_dir());
    assert!(steps_for(&job.paths).unwrap().is_empty());
}

#[test]
fn build_wine_stop_waits_for_live_prefix_without_a_toolchain() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let id = fixture.1.replacen("test-", "build-", 1);
    let mut document = spec(&id);
    document.kind = "build".into();
    let mut job = state.scheduler().unwrap().create_admitted(document).unwrap();
    fs::create_dir_all(job.scratch().join("wine")).unwrap();
    let mut client = prefix_client(&job.paths, "1");
    job.stop_build_wine().unwrap();
    assert!(
        client.0.try_wait().unwrap().is_some(),
        "Wine prefix process still running"
    );
    assert!(steps_for(&job.paths).unwrap().is_empty());
}

#[test]
fn logged_build_deadline_records_infra_timing() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let id = fixture.1.replacen("test-", "build-", 1);
    let mut document = spec(&id);
    document.kind = "build".into();
    document.block = std::collections::BTreeMap::from([("build".into(), serde_json::json!({}))]);
    let mut job = state.scheduler().unwrap().create_admitted(document).unwrap();
    fs::create_dir_all(job.scratch()).unwrap();
    // This fixture isolates timeout handling after the resolved-tree check.
    job.tree_checked = true;
    let log = File::create(job.scratch().join("build.log")).unwrap();
    let input = job.scratch().join("bwrap.args");
    fs::write(&input, b"").unwrap();
    let step = LocalStep {
        wine: true,
        name: "build".into(),
        program: "/usr/bin/sleep".into(),
        args: vec!["30".into()],
        env: vec![],
        timeout: Duration::from_secs(1),
        failure: Status::Fail,
    };
    let outcome = job.run_logged_step(&step, Path::new("/bin/bash"), &log, &input);
    assert!(matches!(outcome, Ok(StepOutcome::Timeout)), "{outcome:?}");
    let result = job.finish(Status::Infra, "make timed out").unwrap();
    assert_eq!(result.timings.steps.last().unwrap().status, "infra");
    assert_eq!(result.exit_code, 4);
}

#[test]
fn admission_journal_allows_another_step_and_finish() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let document = spec(&fixture.1);
    let admission = document.admission.clone();
    let mut job = state.scheduler().unwrap().create_admitted(document).unwrap();
    let mut step = LocalStep {
        wine: true,
        name: "first".into(),
        program: "/usr/bin/true".into(),
        args: vec![],
        env: vec![],
        timeout: Duration::from_secs(10),
        failure: Status::Infra,
    };
    assert!(matches!(job.run_step(&step, Path::new("/bin/bash")).unwrap(),
        StepOutcome::Exited(status) if status.success()));
    job.record_build_admission("second", &admission).unwrap();
    step.name = "second".into();
    assert!(matches!(job.run_step(&step, Path::new("/bin/bash")).unwrap(),
        StepOutcome::Exited(status) if status.success()));
    job.record_build_admission("third", &admission).unwrap();
    assert_eq!(job.finish(Status::Pass, "passed").unwrap().exit_code, 0);
}

#[test]
fn recent_admissions_only_counts_fresh_live_jobs() {
    let fixture = Fixture::new();
    let old = Fixture::new();
    let dead = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let scheduler = state.scheduler().unwrap();
    let document = spec(&fixture.1);
    let planned = document.admission.planned;
    let live_job = scheduler.create_admitted(document).unwrap();
    let old_job = scheduler.create_admitted(spec(&old.1)).unwrap();
    drop(scheduler.create_admitted(spec(&dead.1)).unwrap());

    let path = state.path(crate::admission::RECENT_PATH).unwrap();
    let mut recent: serde_json::Value = serde_json::from_slice(&fs::read(path).unwrap()).unwrap();
    recent["entries"][1]["at_utc"] = serde_json::json!("2000-01-01T00:00:00Z");
    state.json(crate::admission::RECENT_PATH, &recent).unwrap();
    let recent = crate::admission::Recent::read(&state).unwrap().bounds();
    assert_eq!(recent.len(), 1);
    assert_eq!(recent[0].0, fixture.1);
    assert_eq!(recent[0].1.cpus, planned.cpus);
    assert_eq!(recent[0].1.mem_gib, planned.mem_gib);
    let sample = CpuSample::fixture(5.0);
    let measured = Measurement::read(state.tmp(), &sample).unwrap();
    let (_, side_a) = crate::build::measure_build(&scheduler, &measured, planned, 0).unwrap();
    assert_eq!(side_a.recent_admitted, std::slice::from_ref(&fixture.1));
    drop((live_job, old_job));
}

#[test]
fn cpu_fixture_requires_a_marker_at_a_temporary_test_root() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    assert!(fixture_cpu(&state).unwrap().is_none());

    let marker = state.tmp().join("test-admission-cpu");
    fs::write(&marker, "5\n").unwrap();
    let sample = Measurement::sample_cpu(&state).unwrap();
    assert_eq!(sample.percent, 5.0);
    assert_eq!(sample.cpus, 32);

    let nested = fixture.0.join("rounds-other-site");
    fs::create_dir_all(nested.join("src/.git")).unwrap();
    fs::create_dir_all(nested.join("tmp")).unwrap();
    fs::copy(&marker, nested.join("tmp/test-admission-cpu")).unwrap();
    assert!(fixture_cpu(&State::open(&nested).unwrap()).unwrap().is_none());
}

#[test]
fn admission_refuses_symlinked_outputs() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let scheduler = state.scheduler().unwrap();
    let paths = JobPaths::new(&state, &fixture.1).unwrap();
    fs::create_dir_all(&paths.run).unwrap();
    symlink(fixture.0.join("src"), &paths.log).unwrap();
    let error = scheduler.create_admitted(spec(&fixture.1)).err().unwrap();
    assert_eq!(error.to_string(), "symlink in output path");
    assert_eq!(crate::work::Error::from(error).code, 2);
    assert!(!paths.job.exists());
    assert!(state.ledger_snapshot().unwrap().is_empty());
}

#[test]
fn removal_refuses_symlink_and_parent_escapes() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let outside = fixture.0.join("src");
    fs::write(outside.join("evidence"), b"keep").unwrap();
    symlink(&outside, state.tmp().join("escape")).unwrap();
    for target in ["escape", "escape/evidence", "../src/evidence"] {
        assert_eq!(state.remove(target).unwrap_err().kind(), io::ErrorKind::InvalidInput);
    }
    assert_eq!(fs::read(outside.join("evidence")).unwrap(), b"keep");
}

#[test]
fn disk_usage_counts_sparse_blocks_and_shared_inodes() {
    let fixture = Fixture::new();
    let job = fixture.0.join("tmp/job");
    let run = fixture.0.join("tmp/run");
    fs::create_dir(&job).unwrap();
    fs::create_dir(&run).unwrap();

    let data = job.join("data");
    let mut file = File::create(&data).unwrap();
    file.write_all(&[1; 4096]).unwrap();
    file.set_len(GIB).unwrap();
    fs::hard_link(&data, run.join("linked")).unwrap();
    symlink(&data, run.join("symlink")).unwrap();
    let measure = || allocated_size([&job, &run]).unwrap();
    let allocated = [&job, &run, &data, &run.join("symlink")]
        .iter()
        .map(|path| fs::symlink_metadata(path).unwrap().blocks() * 512)
        .sum::<u64>();
    assert_eq!(measure(), allocated);
    assert!(measure() < 1 << 20);
    file.write_all(&vec![1; 2 << 20]).unwrap();
    file.sync_all().unwrap();
    assert!(measure() > 1 << 20);
}

#[test]
fn usage_report_uses_ledger_sizes_and_terminal_state() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let mut ledger = state.ledger().unwrap();
    let mut add = |kind, id, path, bytes| {
        let mut event = Event::path(kind, id, &state.tmp().join(path));
        ledger.record(&mut event, Op::Intent).unwrap();
        event.bytes = Some(bytes);
        ledger.record(&mut event, Op::Created).unwrap();
        event
    };
    let mut kept = add("job", "kept", "jobs/kept", 100);
    let mut removed = add("job", "removed", "jobs/removed", 200);
    let mut removing = add("run", "removing", "runs/removing", 300);
    add("reference", "ref", "artifacts/references/ref", 400);
    add("artifact", "artifact", "artifacts/artifact", 500);
    kept.keep = Some(true);
    ledger.record(&mut kept, Op::Failed).unwrap();
    ledger.record(&mut removed, Op::Removing).unwrap();
    removed.bytes = Some(250);
    ledger.record_removed(&mut removed).unwrap();
    ledger.record(&mut removing, Op::Removing).unwrap();
    drop(ledger);

    fs::create_dir(state.tmp().join("jobs")).unwrap();
    fs::write(state.tmp().join("jobs/unrecorded"), [1; 1024]).unwrap();
    let usage = state.usage_by_category().unwrap();
    assert_eq!(usage["jobs"], 100);
    assert_eq!(usage["runs"], 300);
    assert_eq!(usage["artifacts/references"], 400);
    assert_eq!(usage["artifacts"], 500);
    assert_eq!(usage["toolchain"], 0);
}

#[test]
fn legacy_wine_stop_detail_defaults_missing_retries() {
    let detail: WineStopDetail = serde_json::from_value(serde_json::json!({
        "reason": "wine-stop",
        "cause": "scan-error",
        "digest": "example",
        "processes": [],
        "message": "failed",
        "future_field": true,
    }))
    .unwrap();
    assert_eq!(detail.retries, 0);
    assert_eq!(serde_json::to_value(detail).unwrap()["retries"], 0);
}

#[test]
fn removed_tree_prevents_first_build_step() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let mut document = spec("build-20261204T041000Z-12345678");
    document.kind = "build".into();
    document.block = std::collections::BTreeMap::from([("build".into(), serde_json::json!({}))]);
    let scheduler = state.scheduler().unwrap();
    let mut job = scheduler.create_admitted(document).unwrap();
    drop(scheduler);
    let output = job.paths.scratch.join("unexpected-build");
    let step = LocalStep {
        name: "build".into(),
        wine: false,
        program: "/usr/bin/touch".into(),
        args: vec![output.clone().into_os_string()],
        env: Vec::new(),
        timeout: Duration::from_secs(3),
        failure: Status::Infra,
    };
    assert!(matches!(
        job.run_step(&step, Path::new("/bin/bash")).unwrap(),
        StepOutcome::TreeRemoved
    ));
    assert!(!output.exists());
    let result = job.finish(Status::Pass, "passed").unwrap();
    assert_eq!(result.status, Status::Infra);
    assert_eq!(result.infra_events[0].kind, "tree-removed");
    assert_eq!(result.infra_events[0].detail["tree"], result.inputs.tree);
}

thread_local! {
    pub(super) static ADMISSION_DECISION: std::cell::Cell<Option<crate::admission::Decision>> =
        const { std::cell::Cell::new(None) };
}

#[test]
fn scheduler_refuses_an_otherwise_admissible_stale_cpu_sample() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let scheduler = state.scheduler().unwrap();
    let planned = Bounds { cpus: 1, mem_gib: 1 };
    let mut sample = CpuSample {
        percent: 0.0,
        cpus: 10,
        ended: Instant::now(),
    };
    let measure = |_: &Path, sample: &CpuSample| {
        Ok(Measurement {
            cpu_percent: sample.percent,
            cpus: sample.cpus,
            total_memory: 16 * GIB,
            available_memory: 16 * GIB,
            free_bytes: 200 * GIB,
        })
    };
    let (fresh, _) = scheduler.measure_admission_with(planned, &sample, 0, measure).unwrap();
    assert_eq!(fresh, None);

    sample.ended = Instant::now() - Duration::from_secs(6);
    let (stale, _) = scheduler.measure_admission_with(planned, &sample, 0, measure).unwrap();
    assert_eq!(stale, Some("cpu"));
}

#[test]
fn heavy_step_admission_applies_disk_refusal_and_journals_admission() {
    use crate::admission::Decision;
    use serde_json::{Value, json};

    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let doc = spec(&fixture.1);
    let planned = doc.admission.planned;
    let mut job = state.scheduler().unwrap().create_admitted(doc.clone()).unwrap();
    let journal = job.paths.job.join("steps.jsonl");
    let notes = || {
        read_lines::<Value>(&journal)
            .unwrap()
            .into_iter()
            .filter(|row| row["op"] == "admission")
            .collect::<Vec<_>>()
    };

    let (expected_bytes, _) = job.disk_usage().unwrap();
    ADMISSION_DECISION.set(Some(Decision::Wait("disk")));
    let decision = job.check_admission("manifests", planned).unwrap();
    let (_, measured_free) = job.disk_usage().unwrap();
    match decision {
        Decision::DiskLimit { bytes, free_bytes } => {
            assert_eq!(bytes, expected_bytes);
            // Free space can move between measurements on a shared filesystem.
            assert!(free_bytes.abs_diff(measured_free) < GIB);
        }
        _ => panic!("expected DiskLimit"),
    }
    assert!(notes().is_empty());

    ADMISSION_DECISION.set(Some(Decision::Admitted(doc.admission.clone())));
    assert!(matches!(
        job.check_admission("manifests", planned).unwrap(),
        Decision::Admitted(_)
    ));
    assert_eq!(
        notes(),
        [json!({"op":"admission","step":"manifests","ts":doc.admission.checked_utc,"admission":doc.admission})]
    );
    job.finish(Status::Pass, "passed").unwrap();
}

#[test]
fn job_end_mount_refused_before_removing() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let id = &fixture.1;
    let scheduler = state.scheduler().unwrap();
    let job = scheduler.create_admitted(spec(id)).unwrap();
    drop(scheduler);
    let path = job.paths.job.clone();
    let mount = path.join("nested");
    fs::create_dir(&mount).unwrap();
    crate::state::TEST_FOREIGN_DEVICE.with(|device| device.replace(Some(mount.clone())));
    let result = job.finish(Status::Pass, "completed");
    let recovery = state.scheduler();
    let attention = status(&state);
    crate::state::TEST_FOREIGN_DEVICE.with(|device| device.replace(None));

    let error = crate::work::Error::from(result.unwrap_err());
    assert_eq!(error.code, 70);
    assert!(error.reason.contains("unmount it before retrying"));
    assert!(mount.is_dir());
    assert_eq!(job_ops(&state, id), [Op::Intent, Op::Created]);
    drop(recovery.unwrap());
    assert!(
        attention
            .unwrap()
            .attention
            .iter()
            .any(|entry| entry.id == *id && entry.reason == "internal")
    );

    drop(state.scheduler().unwrap());
    assert!(!path.exists());
    assert_eq!(
        job_ops(&state, id),
        [Op::Intent, Op::Created, Op::Removing, Op::Removed]
    );
}

#[test]
#[cfg(target_os = "linux")]
#[ignore = "requires a private mount namespace"]
fn job_root_bind_refuses_archival_until_unmounted() {
    let outer_namespace = std::env::var_os("ROUNDS_TEST_OUTER_MNT_NS")
        .expect("record the outer mount namespace before running this test");
    assert_ne!(
        fs::read_link("/proc/self/ns/mnt").unwrap(),
        PathBuf::from(outer_namespace)
    );
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let id = &fixture.1;
    let job = state.scheduler().unwrap().create_admitted(spec(id)).unwrap();
    let path = job.paths.job.clone();
    assert!(
        Command::new("/usr/bin/mount")
            .arg("--bind")
            .arg(&path)
            .arg(&path)
            .status()
            .unwrap()
            .success()
    );

    let finish = job.finish(Status::Pass, "completed");
    let recovery = state.scheduler();
    let attention = status(&state);
    let live_record_kept = path.join("job.json").is_file();
    let before_unmount = job_ops(&state, id);
    assert!(Command::new("/usr/bin/umount").arg(&path).status().unwrap().success());

    drop(recovery.unwrap());
    let error = crate::work::Error::from(finish.unwrap_err());
    assert_eq!(error.code, 70);
    assert!(live_record_kept);
    assert_eq!(before_unmount, [Op::Intent, Op::Created]);
    assert!(
        attention.unwrap().attention.iter().any(|entry| {
            entry.kind == "job"
                && entry.id == *id
                && entry.reason == "internal"
                && entry.detail.as_ref().is_some_and(|detail| {
                    detail["message"]
                        .as_str()
                        .is_some_and(|message| message.contains("unmount it before retrying"))
                })
        }),
        "mounted job missing from status attention"
    );

    drop(state.scheduler().unwrap());
    assert!(!path.exists());
    assert_eq!(
        job_ops(&state, id),
        [Op::Intent, Op::Created, Op::Removing, Op::Removed]
    );
}

mod paint_recovery;

#[test]
#[cfg(target_os = "linux")]
fn reference_publish_child() {
    let Some(root) = std::env::var_os("ROUNDS_TEST_RECOVERY_ROOT") else {
        return;
    };
    let state = State::open(Path::new(&root)).unwrap();
    crate::reference_cache::publish(
        &state,
        PUBLISH_KEY,
        "run-20261206T150000Z-00000468",
        &crate::reference_cache::Capture {
            stdout: b"reference".to_vec(),
            stderr: vec![],
            exit_code: 0,
        },
        None,
    )
    .unwrap();
}

#[test]
#[cfg(target_os = "linux")]
fn killed_reference_publication_recovers_complete_entries_only() {
    for stage in ["reference-staged", "reference-published"] {
        let fixture = Fixture::new();
        let state = State::open(&fixture.0).unwrap();
        let marker = state.path("checkpoint").unwrap();
        let mut child = checkpoint_child(&fixture, "reference_publish_child", stage, &marker);
        wait_marker(&mut child, &marker, stage);
        let published = stage == "reference-published";
        assert_eq!(
            crate::reference_cache::lookup(&state, PUBLISH_KEY).unwrap().is_some(),
            published
        );
        assert!(state.scheduler().unwrap().recovery_errors.is_empty());
        let latest = state.ledger().unwrap().latest();
        assert_eq!(
            latest
                .values()
                .find(|event| event.kind == "artifact-partial")
                .unwrap()
                .op,
            Op::Intent
        );

        child.0.kill().unwrap();
        child.0.wait().unwrap();
        assert!(state.scheduler().unwrap().recovery_errors.is_empty());
        let latest = state.ledger().unwrap().latest();
        let partial = latest.values().find(|event| event.kind == "artifact-partial").unwrap();
        assert_eq!(partial.op, Op::Failed);
        assert!(!partial.path.as_ref().unwrap().exists());
        assert_eq!(
            latest
                .values()
                .find(|event| event.kind == "reference")
                .map(|event| event.op),
            published.then_some(Op::Created),
        );
        assert_eq!(
            crate::reference_cache::lookup(&state, PUBLISH_KEY).unwrap().is_some(),
            published
        );
    }
}

fn historical_ledger(state: &State, draft: &Document) -> u64 {
    let ledger = state.path("state/ledger.jsonl").unwrap();
    fs::create_dir_all(ledger.parent().unwrap()).unwrap();
    let mut log = io::BufWriter::new(File::create(&ledger).unwrap());
    let mut seq = 0;
    let pending = serde_json::to_value(Pending::from(draft)).unwrap();
    for n in 0..400 {
        let id = format!("build-20261201T000000Z-{n:08x}");
        let paths = JobPaths::new(state, &id).unwrap();
        fs::create_dir_all(&paths.run).unwrap();
        let mut job = Event::path("job", &id, &paths.job);
        let mut run = Event::path("run", &id, &paths.run);
        for (is_job, op) in [
            (true, Op::Intent),
            (true, Op::Created),
            (false, Op::Intent),
            (false, Op::Created),
            (true, Op::Removing),
            (true, Op::Removed),
        ] {
            seq += 1;
            let event = if is_job { &mut job } else { &mut run };
            event.seq = seq;
            event.ts = "2026-12-01T00:00:00Z".into();
            event.op = op;
            event.spec = (event.kind == "job" && op == Op::Intent).then(|| pending.clone());
            serde_json::to_writer(&mut log, &event).unwrap();
            writeln!(log).unwrap();
        }
    }
    log.flush().unwrap();
    seq
}

#[test]
fn historical_ledger_admission() {
    struct Build;
    impl crate::queue::SlotBackend for Build {
        fn slots(&self) -> &[&str] {
            &[]
        }

        fn supports(&self, kind: &str) -> bool {
            kind == "build"
        }

        fn run(&self, _: &str, _: bool, _: &mut Job<'_>) -> io::Result<(Status, String)> {
            unreachable!("slotless build")
        }

        fn execute(&self, _: &[crate::queue::LeasedSlot], _: &mut Job<'_>) -> io::Result<(Status, String)> {
            Ok((Status::Infra, "fixture backend".into()))
        }
    }

    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let draft = Document::decode(include_bytes!("../../../../tests/fixtures/results/build.json")).unwrap();
    let seq = historical_ledger(&state, &draft);
    let ledger = state.path("state/ledger.jsonl").unwrap();

    let started = Instant::now();
    let result = crate::queue::run_local_with(
        &state,
        &Build,
        Pending::from(&draft),
        None,
        || {
            let reads_before = state.ledger_reads.load(Ordering::Relaxed);
            let scheduler = state.scheduler()?;
            let reads = state.ledger_reads.load(Ordering::Relaxed) - reads_before;
            assert_eq!(reads, 1, "full reads per recovery pass");
            Ok((
                scheduler,
                Some(Measurement {
                    cpu_percent: 5.0,
                    cpus: 22,
                    total_memory: 117 * GIB,
                    available_memory: 110 * GIB,
                    free_bytes: 110 * GIB,
                }),
            ))
        },
        || panic!("fixture build was refused admission"),
    )
    .unwrap();
    let elapsed = started.elapsed();
    let reads = state.ledger_reads.load(Ordering::Relaxed);
    eprintln!(
        "{seq} ledger rows, {} bytes, {reads} ledger reads, local admission and finish: {elapsed:?}",
        fs::metadata(ledger).unwrap().len()
    );
    assert!(reads <= 16, "historical ledger replayed {reads} times");
    assert_eq!(result.summary, "fixture backend");
    assert!(elapsed < Duration::from_secs(1), "admission exceeded 1 s: {elapsed:?}");
}

#[test]
fn scheduler_preloads_ledger_without_holding_scheduler() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let root = fixture.0.clone();
    CHECKPOINT_HOOK.replace(Some((
        "recovery-ledger-preload".into(),
        Box::new(move || {
            let state = State::open(&root).unwrap();
            let _scheduler = state.lock("scheduler", Duration::ZERO).unwrap();
        }),
    )));
    let _scheduler = state.scheduler().unwrap();
    assert!(CHECKPOINT_HOOK.take().is_none(), "ledger preload was bypassed");
}
