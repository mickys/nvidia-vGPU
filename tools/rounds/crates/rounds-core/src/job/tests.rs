use super::*;
use crate::result::{Caller, Inputs, Role, Timings, Tool};
use std::os::unix::fs::symlink;
use std::sync::atomic::{AtomicU32, Ordering};

const ID: &str = "test-20261203T125900Z-12345678";
static FIXTURE_SEQUENCE: AtomicU32 = AtomicU32::new(0);

struct Fixture(PathBuf);

impl Fixture {
    fn new() -> Self {
        let n = FIXTURE_SEQUENCE.fetch_add(1, Ordering::Relaxed);
        let root = std::env::temp_dir().join(format!("rounds-job-test-{}-{n}", std::process::id()));
        fs::create_dir(&root).unwrap();
        fs::create_dir(root.join("tmp")).unwrap();
        fs::create_dir_all(root.join("src/.git")).unwrap();
        Self(root)
    }
}

impl Drop for Fixture {
    fn drop(&mut self) {
        fs::remove_dir_all(&self.0).unwrap();
    }
}

fn spec() -> Document {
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
        job_id: ID.into(),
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

#[test]
fn rejects_output_escapes_and_repairs_torn_ledger_tail() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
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
    let state = State::open(&fixture.0).unwrap();
    let work = state.path("work/457-1").unwrap();
    let partial = state.path(format!("artifacts/key.partial.{ID}")).unwrap();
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
    let job = scheduler.create_admitted(spec()).unwrap();
    state.write(format!("state/queue/{ID}.json"), b"{}").unwrap();
    state.write("state/queue/waiting.json", b"{}").unwrap();
    drop(scheduler);
    drop(state.scheduler().unwrap());
    assert!(!state.path(format!("state/queue/{ID}.json")).unwrap().exists());
    assert!(state.path("state/queue/waiting.json").unwrap().exists());
    job.finish(Status::Pass, "passed").unwrap();
    state.write(format!("state/queue/{ID}.json"), b"{}").unwrap();
    drop(state.scheduler().unwrap());
    assert!(!state.path(format!("state/queue/{ID}.json")).unwrap().exists());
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
        "job-archived",
        "steps-archived",
        "scratch-removed",
        "result-published",
        "result",
        "removing",
        "job-removed",
    ] {
        let fixture = Fixture::new();
        let state = State::open(&fixture.0).unwrap();
        let marker = state.path("checkpoint").unwrap();
        let mut child = ChildCleanup(
            Command::new(std::env::current_exe().unwrap())
                .args(["--exact", "job::tests::job_child", "--nocapture"])
                .env("ROUNDS_TEST_ROOT", &fixture.0)
                .env("ROUNDS_TEST_CHECKPOINT", stage)
                .env("ROUNDS_TEST_MARKER", &marker)
                .stdout(Stdio::null())
                .stderr(Stdio::null())
                .spawn()
                .unwrap(),
        );
        let start = Instant::now();
        while !marker.is_file() {
            if child.0.try_wait().unwrap().is_some() || start.elapsed() >= Duration::from_secs(5) {
                let _ = child.0.kill();
                let _ = child.0.wait();
                panic!("worker did not reach {stage}");
            }
            std::thread::sleep(Duration::from_millis(10));
        }
        let paths = JobPaths::new(&state, ID).unwrap();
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
        if !completed {
            assert!(
                parsed.infra_events.iter().any(|e| e.kind == "tool-recovered"),
                "{stage}"
            );
        }
        if matches!(stage, "mid-step" | "multi-member" | "leader-exited" | "marker-only") {
            assert!(parsed.infra_events.iter().any(|e| e.kind == "orphan-killed"));
        }
    }
}

#[test]
fn job_child() {
    let Some(root) = std::env::var_os("ROUNDS_TEST_ROOT") else {
        return;
    };
    let state = State::open(Path::new(&root)).unwrap();
    let scheduler = state.scheduler().unwrap();
    let mut job = scheduler.create_admitted(spec()).unwrap();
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
    let state = State::open(&fixture.0).unwrap();
    let scheduler = state.scheduler().unwrap();
    let mut request = spec();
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
    let state = State::open(&fixture.0).unwrap();
    let spec = spec();
    let queue = state.path(format!("state/queue/{ID}.json")).unwrap();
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
        let state = State::open(&fixture.0).unwrap();
        let scheduler = state.scheduler().unwrap();
        let mut job = scheduler.create_admitted(spec()).unwrap();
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
        // A hook must be able to append its own ledger events.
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
    let state = State::open(&fixture.0).unwrap();
    let scheduler = state.scheduler().unwrap();
    let mut stuck = scheduler.create_admitted(spec()).unwrap();
    stuck
        .record_resource(Resource {
            kind: "test-resource".into(),
            slot: "fixture".into(),
            since_utc: utc_now(),
        })
        .unwrap();
    let saved = fs::read(stuck.paths.job.join("job.json")).unwrap();
    let stuck_path = stuck.paths.job.clone();
    let mut other = spec();
    other.job_id = "test-20261203T125900Z-12345680".into();
    let other_path = JobPaths::new(&state, &other.job_id).unwrap().run;
    drop(scheduler.create_admitted(other).unwrap());
    drop(stuck);
    drop(scheduler);
    let scheduler = state.scheduler().unwrap();
    assert!(scheduler.recovery_errors.contains_key(ID));
    assert!(other_path.join("result.json").exists());
    assert_eq!(fs::read(stuck_path.join("job.json")).unwrap(), saved);
    drop(scheduler);
    let registry = Registry::new(vec![Box::new(TestHook)]);
    assert!(state.scheduler_with(&registry).unwrap().recovery_errors.is_empty());
    let result: Document = read_json(&JobPaths::new(&state, ID).unwrap().run.join("result.json"))
        .unwrap()
        .unwrap();
    assert_eq!(result.status, Status::Quarantined);
}

#[test]
fn leaderless_group_without_marker_is_left_alive_with_scratch() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let scheduler = state.scheduler().unwrap();
    let job = scheduler.create_admitted(spec()).unwrap();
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
            marker: Some("test-20261203T125900Z-87654321:0".into()),
            process: Some(identity),
        },
    )
    .unwrap();
    let scratch = job.paths.scratch.clone();
    drop(job);
    let scheduler = state.scheduler().unwrap();
    assert!(scheduler.recovery_errors[ID].to_string().contains("has no step marker"));
    assert!(scratch.exists());
    assert!(!live_members(pid).is_empty());
}

#[test]
fn wine_cleanup_requires_success_before_scratch_removal() {
    let fixture = Fixture::new();
    let state = State::open(&fixture.0).unwrap();
    let scheduler = state.scheduler().unwrap();
    let job = scheduler.create_admitted(spec()).unwrap();
    drop(scheduler);
    let server = state
        .path(format!("toolchain/{}/bin/wineserver", job.record.spec.inputs.toolchain))
        .unwrap();
    fs::create_dir_all(server.parent().unwrap()).unwrap();
    fs::copy("/usr/bin/false", &server).unwrap();
    let scratch = job.paths.scratch.clone();
    fs::create_dir_all(scratch.join("wine")).unwrap();
    assert!(job.finish(Status::Pass, "passed").is_err());
    assert!(scratch.is_dir());
    assert!(state.scheduler().unwrap().recovery_errors.contains_key(ID));
    assert!(scratch.is_dir());
    fs::copy("/usr/bin/true", &server).unwrap();
    assert!(state.scheduler().unwrap().recovery_errors.is_empty());
    assert!(!scratch.exists());
}
