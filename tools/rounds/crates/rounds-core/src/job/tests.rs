use super::*;
use crate::result::{Caller, Inputs, Role, Timings, Tool};
use std::os::unix::fs::{PermissionsExt, symlink};
use std::sync::atomic::{AtomicU32, Ordering};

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
        let toolchains = self.0.join("tmp/toolchain");
        if let Ok(entries) = fs::read_dir(toolchains) {
            for entry in entries {
                let root = entry.unwrap().path();
                if root.is_dir() {
                    fs::set_permissions(&root, fs::Permissions::from_mode(0o700)).unwrap();
                    fs::set_permissions(root.join("bin"), fs::Permissions::from_mode(0o700)).unwrap();
                }
            }
        }
        fs::remove_dir_all(&self.0).unwrap();
    }
}

fn spec(id: &str) -> Document {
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
                lock.unlock().unwrap();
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
    let partial = state.path(format!("artifacts/key.partial.{id}")).unwrap();
    let removing = state.path("work/457-2").unwrap();
    {
        let mut ledger = state.ledger().unwrap();
        for (kind, id, path, op) in [
            ("work", "457-1", &work, Op::Intent),
            ("work", "457-2", &removing, Op::Removing),
            ("artifact-partial", "partial", &partial, Op::Intent),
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
        "done",
        "run-intent",
        "steps-archived",
        "job-archived",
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
    let mode = match stage.as_str() {
        "mid-step" => "wait",
        "multi-member" => "fork",
        "leader-exited" => "orphan",
        "marker-only" => "marker-only",
        _ => "exit",
    };
    let step = LocalStep {
        name: "test".into(),
        program: PathBuf::from("/usr/bin/true"),
        args: vec![],
        env: vec![("ROUNDS_TEST_STEP_MODE".into(), mode.into())],
        timeout: Duration::from_secs(10),
        failure: Status::Infra,
    };
    assert!(
        matches!(job.run_step(&step, &std::env::current_exe().unwrap()).unwrap(), StepOutcome::Exited(status) if status.success())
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

#[test]
fn step_child() {
    let Ok(mode) = std::env::var("ROUNDS_TEST_STEP_MODE") else {
        return;
    };
    let argv: Vec<&str> = match mode.as_str() {
        "wait" | "marker-only" => vec!["/usr/bin/sleep", "300"],
        "fork" => vec!["/bin/sh", "-c", "/usr/bin/sleep 300 & /usr/bin/sleep 300 & wait"],
        "orphan" => vec!["/bin/sh", "-c", "/usr/bin/sleep 300 & exit 0"],
        "disk" => vec![
            "/bin/sh",
            "-c",
            "/usr/bin/truncate -s 11G big && exec /usr/bin/sleep 300",
        ],
        _ => vec!["/usr/bin/true"],
    };
    let error = step_gate(argv.into_iter().map(std::ffi::OsString::from));
    assert_eq!(error.kind(), io::ErrorKind::InvalidInput);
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
    let mut job = scheduler.create_admitted(request).unwrap();
    drop(scheduler);
    let step = LocalStep {
        name: "disk".into(),
        program: "/usr/bin/true".into(),
        args: vec![],
        env: vec![("ROUNDS_TEST_STEP_MODE".into(), "disk".into())],
        timeout: DISK_POLL + Duration::from_secs(5),
        failure: Status::Infra,
    };
    let outcome = job.run_step(&step, &std::env::current_exe().unwrap()).unwrap();
    assert!(matches!(outcome, StepOutcome::DiskLimit { bytes, .. } if bytes > 10 * GIB));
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
        let _mirror = ctx.state.lock("mirror", Duration::ZERO)?;
        let _ledger = ctx.state.lock("ledger", Duration::ZERO)?;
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

#[derive(Clone, Copy)]
enum WineTarget {
    Copied,
    System,
    UnlistedSystem,
}

fn wine_toolchain(state: &State, script: &str, target_kind: WineTarget) -> String {
    let target = state.tmp().join("wineserver-stable");
    let link = state.tmp().join("wineserver-link");
    let hash = crate::sha256(script.as_bytes()).unwrap();
    let (manifest, bin_link) = match target_kind {
        WineTarget::Copied => (
            format!("file  {hash}  555  bin/wineserver-stable\nlink  wineserver-stable  bin/wineserver\n"),
            PathBuf::from("wineserver-stable"),
        ),
        WineTarget::System | WineTarget::UnlistedSystem => {
            // PT-07 import links bin/wineserver through the host's recorded links.
            fs::write(&target, script).unwrap();
            fs::set_permissions(&target, fs::Permissions::from_mode(0o555)).unwrap();
            symlink(&target, &link).unwrap();
            let links = format!(
                "link  {}  {}\nlink  {}  bin/wineserver\n",
                target.display(),
                link.display(),
                link.display(),
            );
            let manifest = if matches!(target_kind, WineTarget::System) {
                format!("{links}system  {hash}  555  {}\n", target.display())
            } else {
                links
            };
            (manifest, link)
        }
    };
    let digest = crate::sha256(manifest.as_bytes()).unwrap();
    let root = state.tmp().join("toolchain").join(&digest);
    fs::create_dir_all(root.join("bin")).unwrap();
    if matches!(target_kind, WineTarget::Copied) {
        let target = root.join("bin/wineserver-stable");
        fs::write(&target, script).unwrap();
        fs::set_permissions(&target, fs::Permissions::from_mode(0o555)).unwrap();
    }
    symlink(bin_link, root.join("bin/wineserver")).unwrap();
    for (name, contents) in [("MANIFEST", manifest.as_str()), ("MANIFEST.sha256", &digest)] {
        let path = root.join(name);
        fs::write(&path, contents).unwrap();
        fs::set_permissions(path, fs::Permissions::from_mode(0o444)).unwrap();
    }
    for path in [root.join("bin"), root] {
        fs::set_permissions(path, fs::Permissions::from_mode(0o555)).unwrap();
    }
    digest
}

#[test]
fn wine_cleanup_runs_inventoried_server_with_private_prefix() {
    for target in [WineTarget::System, WineTarget::Copied] {
        let fixture = Fixture::new();
        let state = State::open(&fixture.0).unwrap();
        let mut document = spec(&fixture.1);
        document.inputs.toolchain = wine_toolchain(
            &state,
            concat!(
                "#!/bin/sh\n",
                "[ \"$#\" = 1 ] && [ \"$1\" = -k ] && [ \"$WINEPREFIX\" = \"$PWD/wine\" ] ",
                "&& [ -d \"$WINEPREFIX\" ] || exit 1\n",
                "printf invoked > ../../../../wine-stopped\n"
            ),
            target,
        );
        let scheduler = state.scheduler().unwrap();
        let job = scheduler.create_admitted(document).unwrap();
        drop(scheduler);
        let paths = JobPaths::new(&state, &fixture.1).unwrap();
        fs::create_dir_all(paths.scratch.join("wine")).unwrap();
        assert_eq!(job.finish(Status::Pass, "passed").unwrap().status, Status::Pass);
        assert_eq!(fs::read_to_string(fixture.0.join("wine-stopped")).unwrap(), "invoked");
        assert!(paths.run.join("result.json").is_file());
        assert!(!paths.job.exists());
    }
}

#[test]
fn wine_cleanup_refuses_unlisted_system_target() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let mut document = spec(&fixture.1);
    document.inputs.toolchain = wine_toolchain(&state, "#!/bin/sh\nexit 0\n", WineTarget::UnlistedSystem);
    let scheduler = state.scheduler().unwrap();
    let job = scheduler.create_admitted(document).unwrap();
    drop(scheduler);
    let scratch = job.paths.scratch.clone();
    fs::create_dir_all(scratch.join("wine")).unwrap();
    let error = job.finish(Status::Pass, "passed").unwrap_err();
    assert!(error.to_string().ends_with(": bin/wineserver"), "{error}");
    assert!(scratch.is_dir());
}

#[test]
fn wine_cleanup_requires_success_before_scratch_removal() {
    let fixture = Fixture::new();
    let id = fixture.1.as_str();
    let state = State::open(&fixture.0).unwrap();
    let scheduler = state.scheduler().unwrap();
    let mut document = spec(id);
    document.inputs.toolchain = wine_toolchain(&state, "#!/bin/sh\n[ -f retry ]\n", WineTarget::System);
    let job = scheduler.create_admitted(document).unwrap();
    drop(scheduler);
    let scratch = job.paths.scratch.clone();
    let archived = job.paths.log.join("job.json");
    fs::create_dir_all(scratch.join("wine")).unwrap();
    assert!(job.finish(Status::Pass, "passed").is_err());
    wait_for_job_unlock(&state, scratch.parent().unwrap());
    assert!(archived.is_file(), "Wine stopped before job archiving");
    assert!(scratch.is_dir());
    assert!(state.scheduler().unwrap().recovery_errors.contains_key(id));
    assert!(scratch.is_dir());
    fs::write(scratch.join("retry"), "").unwrap();
    assert!(state.scheduler().unwrap().recovery_errors.is_empty());
    assert!(!scratch.exists());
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
    drop(state.scheduler().unwrap());
}

fn checkpoint_child(fixture: &Fixture, test: &str, stage: &str, marker: &Path) -> ChildCleanup {
    let root_var = if test == "job_child" {
        "ROUNDS_TEST_ROOT"
    } else {
        "ROUNDS_TEST_RECOVERY_ROOT"
    };
    let mut command = Command::new(std::env::current_exe().unwrap());
    // Wine tests install exactly one toolchain before spawning the job owner.
    if root_var == "ROUNDS_TEST_ROOT"
        && let Ok(mut entries) = fs::read_dir(fixture.0.join("tmp/toolchain"))
        && let Some(root) = entries.next()
    {
        command.env("ROUNDS_TEST_WINE_TOOLCHAIN", root.unwrap().file_name());
    }
    ChildCleanup(
        command
            .args(["--exact", &format!("job::tests::{test}"), "--nocapture"])
            .env(root_var, &fixture.0)
            .env("ROUNDS_TEST_JOB_ID", &fixture.1)
            .env("ROUNDS_TEST_CHECKPOINT", stage)
            .env("ROUNDS_TEST_MARKER", marker)
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .spawn()
            .unwrap(),
    )
}

fn wait_marker(child: &mut ChildCleanup, marker: &Path, what: &str) {
    let start = Instant::now();
    while fs::read_to_string(marker).as_deref().ok() != Some(what) {
        if child.0.try_wait().unwrap().is_some() || start.elapsed() >= Duration::from_secs(10) {
            panic!("did not reach {what}");
        }
        std::thread::sleep(Duration::from_millis(10));
    }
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
        let _wine_guard = MarkerCleanup(format!("{id}:1"));
        let wine = matches!(stage, "wine-spawned" | "wine-stopped");
        if wine {
            wine_toolchain(&state, "#!/bin/sh\nexit 0\n", WineTarget::System);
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
        fs::remove_file(&marker).unwrap();
        let mut recovery = checkpoint_child(&fixture, "recovery_child", stage, &marker);
        wait_marker(&mut recovery, &marker, stage);
        drop(recovery);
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
        let result: Document = serde_json::from_slice(&first).unwrap();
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
    document.inputs.toolchain = wine_toolchain(&state, "#!/bin/sh\n[ -f retry ]\n", WineTarget::System);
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
    let scheduler = state.scheduler().unwrap();
    let errors = &scheduler.recovery_errors;
    assert!(errors[id].to_string().contains("wineserver -k failed"), "{errors:?}");
    drop(scheduler);
    assert!(paths.scratch.exists());
    fs::write(paths.scratch.join("retry"), "").unwrap();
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
    assert!(finish(&state, &mut event, &job.paths, &job.result).is_err());
    state.json(&archived_file, &job.record).unwrap();
    assert!(finish(&state, &mut event, &job.paths, &job.result).is_err());
    assert!(!job.paths.run.join("result.json").exists());
    let mut archived = job.result.clone();
    set_completion(&mut job.record, &mut archived, Status::Pass, "archived completion");
    job.record.completed = Some(archived.clone());
    state.json(&archived_file, &job.record).unwrap();
    let journal = job.paths.log.join("steps.jsonl");
    fs::remove_file(&journal).unwrap();
    let error = finish(&state, &mut event, &job.paths, &job.result).unwrap_err();
    assert!(error.to_string().contains("missing live and archived steps.jsonl"));
    state.write(journal, b"").unwrap();
    finish(&state, &mut event, &job.paths, &job.result).unwrap();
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
    state.ledger().unwrap().record(&mut latest, Op::Removing).unwrap();
    drop(job);
    wait_for_job_unlock(&state, &paths.job);
    scheduler.recover_job(&mut snapshot, &Registry::default()).unwrap();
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
    wine_toolchain(
        &state,
        "#!/bin/sh\n[ -f retry ] || exec /usr/bin/sleep 300\n",
        WineTarget::System,
    );
    let mut owner = checkpoint_child(&fixture, "job_child", "result", &marker);
    wait_marker(&mut owner, &marker, "result");
    drop(owner);
    let paths = JobPaths::new(&state, id).unwrap();
    let published = paths.run.join("result.json");
    let original = fs::read(&published).unwrap();
    fs::create_dir_all(paths.scratch.join("wine")).unwrap();
    fs::remove_file(&marker).unwrap();
    let mut recovery = checkpoint_child(&fixture, "recovery_child", "wine-spawned", &marker);
    wait_marker(&mut recovery, &marker, "wine-spawned");
    let journal = read_lines::<Step>(&paths.job.join("steps.jsonl")).unwrap();
    let step_marker = journal.last().unwrap().marker.as_ref().unwrap();
    let _cleanup = MarkerCleanup(step_marker.clone());
    let groups = marked_groups(step_marker).unwrap();
    assert_eq!(groups.len(), 1);
    drop(recovery);
    fs::write(paths.scratch.join("retry"), "").unwrap();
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
fn simulated_owner_exit_waits_for_inherited_lock() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let scheduler = state.scheduler().unwrap();
    let job = scheduler.create_admitted(spec(&fixture.1)).unwrap();
    let job_dir = job.paths.job.clone();
    let inherited = job._lock.try_clone().unwrap();
    drop(job);
    assert_eq!(
        state.lock_existing_path(&job_dir.join("job.lock")).unwrap_err().kind(),
        io::ErrorKind::TimedOut
    );
    let releaser = std::thread::spawn(move || {
        std::thread::sleep(Duration::from_millis(100));
        drop(inherited);
    });
    wait_for_job_unlock(&state, &job_dir);
    assert!(state.lock_existing_path(&job_dir.join("job.lock")).is_ok());
    releaser.join().unwrap();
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
