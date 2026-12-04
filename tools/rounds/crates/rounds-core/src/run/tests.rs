use super::*;
use crate::host::xid;
use crate::job::Measurement;
use crate::queue;
use crate::result::Document;
use crate::runner_client::send_stream;
use crate::runner_session::{refusal, response};
use crate::runner_wire::Frame;
use std::io::Cursor;
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::{Arc, Mutex};

const TEST: &str = "d3d11-bgra-vertex";
const PROGRAM: &str = "test_d3d11_bgra_vertex.exe";
const PROBE: &str = r"W:\tests\test_d3d11_bgra_vertex.exe";
const SYS: &str = r"C:\Windows\System32\DriverStore\FileRepository\osvgpu-wddm.inf_amd64_a\osvgpu.sys";
const DIGEST: &str = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";

#[derive(Clone, Copy, Eq, PartialEq)]
enum Case {
    Pass,
    Fail,
    Boot,
    Binding,
    BindingTimeout,
    Cancel,
    LateCancel,
    XidAtRestart,
    XidOnRestartDrop,
    XidOnFinalDrop,
    XidOnFinalDropWithEventlogTimeout,
    XidAfterFinalStop,
    Timeout,
}

struct Replay<'a> {
    input: Cursor<Vec<u8>>,
    calls: &'a Mutex<Vec<String>>,
    binding_elapsed: Option<&'a AtomicUsize>,
    incident: Option<(&'a State, &'a str)>,
    fault_on_drop: Option<Arc<AtomicBool>>,
    connected: &'a AtomicBool,
}

impl Drop for Replay<'_> {
    fn drop(&mut self) {
        assert!(self.connected.swap(false, Ordering::Relaxed));
        if let Some(published) = &self.fault_on_drop {
            published.store(true, Ordering::Release);
        }
    }
}

struct DelayedFeed {
    slots: BTreeMap<String, String>,
    published: Arc<AtomicBool>,
    pending: Option<xid::Row>,
}

impl xid::Feed for DelayedFeed {
    fn begin_boundary(&mut self) -> io::Result<()> {
        if self.published.swap(false, Ordering::AcqRel) {
            self.pending = Some(xid::Row {
                message: include_str!("../../../../tests/fixtures/xid/fault.txt").into(),
                historical: false,
                timestamp_us: None,
            });
        }
        Ok(())
    }

    fn boundary_reached(&self) -> bool {
        self.pending.is_none()
    }

    fn slots(&self) -> &BTreeMap<String, String> {
        &self.slots
    }

    fn next(&mut self) -> io::Result<Option<xid::Row>> {
        std::thread::sleep(Duration::from_millis(5));
        Ok(self.pending.take())
    }
}

impl Read for Replay<'_> {
    fn read(&mut self, data: &mut [u8]) -> io::Result<usize> {
        self.input.read(data)
    }
}

impl Write for Replay<'_> {
    fn write(&mut self, data: &[u8]) -> io::Result<usize> {
        if let Some(Frame::Request(request)) = Frame::read(data)? {
            self.calls.lock().unwrap().push(request["op"].as_str().unwrap().into());
            if let Some(elapsed) = self.binding_elapsed {
                match request["op"].as_str() {
                    Some("driver_files") => {
                        assert_eq!(request["timeout_ms"], 120_000);
                        elapsed.fetch_add(70, Ordering::Relaxed);
                    }
                    Some("hash") => {
                        // The runner returns a matching reply after another 70 s.
                        // Even if a transport accepts that late reply, the run must time out.
                        assert_eq!(request["timeout_ms"], 50_000, "hash received a fresh binding budget");
                        elapsed.fetch_add(70, Ordering::Relaxed);
                    }
                    _ => {}
                }
            }
            if request["op"] == "install"
                && let Some((state, id)) = self.incident
            {
                crate::host::xid::preserve(state, id, "xid-unattributed", None, "test journal")?;
            }
            if request["op"] == "exec" {
                assert_eq!(request["args"]["path"], PROBE);
                assert_eq!(request["args"]["session"], "system");
                assert_eq!(request["timeout_ms"], 600_000);
            }
        }
        Ok(data.len())
    }

    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

struct Fake<'a> {
    state: &'a State,
    case: Case,
    id: String,
    caller: result::Caller,
    starts: AtomicUsize,
    connections: AtomicUsize,
    calls: Mutex<Vec<String>>,
    binding_clock: Instant,
    running: AtomicBool,
    connected: AtomicBool,
    published: Arc<AtomicBool>,
    binding_elapsed: AtomicUsize,
}

fn reply(wire: &mut Vec<u8>, id: u64, result: Value) {
    response(id, result).write(wire).unwrap();
}

impl<'a> Backend for &'a Fake<'a> {
    type Transport = Replay<'a>;

    fn binding_now(&self) -> Instant {
        self.binding_clock + Duration::from_secs(self.binding_elapsed.load(Ordering::Relaxed) as u64)
    }

    fn slots(&self) -> &[&str] {
        &["c01"]
    }

    fn journal(&self, _: &str) -> io::Result<Option<Box<dyn xid::Feed>>> {
        if !matches!(
            self.case,
            Case::XidOnRestartDrop
                | Case::XidOnFinalDrop
                | Case::XidOnFinalDropWithEventlogTimeout
                | Case::XidAfterFinalStop
        ) {
            return Ok(None);
        }
        let manager = include_str!("../../../../tests/fixtures/xid/first-manager.txt");
        Ok(Some(Box::new(DelayedFeed {
            slots: [("c01".into(), "d09191a1-9f2a-4b1e-aa85-1eb870637d73".into())].into(),
            published: self.published.clone(),
            pending: Some(xid::Row {
                message: manager.into(),
                historical: true,
                timestamp_us: None,
            }),
        })))
    }

    fn gate_passed(&self, _: &Pending) -> io::Result<bool> {
        Ok(true)
    }

    fn artifact(&self, job: &mut Job<'_>, _: &Plan, timeout: Duration) -> io::Result<Package> {
        assert_eq!(timeout, Duration::from_secs(3600));
        self.calls.lock().unwrap().push("artifact".into());
        let directory = job.scratch().join("package");
        self.state.write(
            directory.join("osvgpu-wddm.inf"),
            b"[Manufacturer]\nM=Models\n[Models]\nD=Install,PCI\n[Install]\n",
        )?;
        let test = format!("tests/{PROGRAM}");
        Ok(Package {
            artifact: serde_json::from_value(json!({
                "schema":"rounds.artifact/1","tree":job.result_mut().inputs.tree,"key":DIGEST,"key_text":"",
                "commit":null,"profile":{"name":"default"},"toolchain":DIGEST,"recipe":1,"source_date_epoch":0,
                "versions":{"driver_ver":"1.0.0.0"},"build_log":null,"built_utc":utc_now(),"duration_ms":0,
                "files":[{"path":"package/osvgpu.sys","sha256":DIGEST,"bytes":1,"role":"sys"},
                         {"path":test,"sha256":DIGEST,"bytes":1,"role":"test"}]
            }))?,
            directory,
            guest_directory: r"W:\package".into(),
            test_paths: [(test, PROBE.into())].into(),
        })
    }

    fn prepare(&self, slot: &str, _: bool, cold: bool, timeout: Duration) -> io::Result<Child> {
        assert_eq!(slot, "c01");
        assert!(cold);
        assert_eq!(timeout, Duration::from_secs(300));
        self.calls.lock().unwrap().push("prepare".into());
        Ok(Child {
            base_id: "b0003".into(),
            base_recorded: true,
            snapshot: None,
            instance_id: "PCI".into(),
            runner_path: r"C:\Windows\RoundsRunner.exe".into(),
            expected_runner_sha256: DIGEST.into(),
            host: BoundHost {
                nvidia_driver_version: "1".into(),
                vgpu_manager_version: "1".into(),
                mdev_type: "nvidia-1".into(),
            },
        })
    }

    fn lifecycle(&self, _: &str, action: Lifecycle, timeout: Duration) -> io::Result<()> {
        self.calls.lock().unwrap().push(format!("{action:?}"));
        if action == Lifecycle::Stop {
            assert!(!self.connected.load(Ordering::Relaxed), "runner still holds the slot");
            self.running.store(false, Ordering::Relaxed);
            if self.case == Case::XidAfterFinalStop && self.starts.load(Ordering::Relaxed) == 2 {
                self.published.store(true, Ordering::Release);
            }
        }
        if action == Lifecycle::Start {
            self.running.store(true, Ordering::Relaxed);
            assert_eq!(timeout, Duration::from_secs(1080));
            let start = self.starts.fetch_add(1, Ordering::Relaxed);
            if start == 0 && self.case == Case::Boot {
                return Err(io::Error::other("boot retries exhausted"));
            }
            if start == 1 && self.case == Case::Cancel {
                self.state.scheduler()?.cancel(&self.caller, &self.id)?;
            }
        }
        Ok(())
    }

    fn pull_evidence(&self, _: &str, timeout: Duration) -> io::Result<Vec<PulledEvidence>> {
        assert_eq!(timeout, Duration::from_secs(600));
        assert!(!self.connected.load(Ordering::Relaxed), "runner still holds the slot");
        self.calls.lock().unwrap().push("PullEvidence".into());
        if self.case == Case::LateCancel {
            self.state.scheduler()?.cancel(&self.caller, &self.id)?;
        }
        Ok(vec![PulledEvidence {
            path: "evidence/host/qemu.log".into(),
            data: b"fake host log".to_vec(),
            kind: "log".into(),
        }])
    }

    fn connect(&self, _: &str, tool_id: &str, timeout: Duration) -> io::Result<Client<Self::Transport>> {
        let reconnect = timeout == Duration::from_secs(30);
        if reconnect {
            self.calls.lock().unwrap().push("incident-reconnect".into());
            if !self.running.load(Ordering::Relaxed) {
                return Err(io::Error::other("fake guest is powered off"));
            }
        } else {
            assert_eq!(timeout, Duration::from_secs(120));
        }
        let boot = self.connections.fetch_add(1, Ordering::Relaxed);
        let mut wire = vec![];
        reply(
            &mut wire,
            0,
            json!({
                "protocol":1,"runner_tool_id":tool_id,"runner_sha256":DIGEST,"windows_build":"26100.1",
                "boot_id":format!("{boot:032x}"),"session_ids":{"console":1},"work_volume":"W",
            }),
        );
        if reconnect {
            let mut id = 1;
            refusal(id, ErrorCode::NoProvider, "no ring provider", Value::Null).write(&mut wire)?;
            id += 1;
            if self.case != Case::XidOnFinalDrop {
                let capture = send_stream(&mut wire, id, 0, b"recorded event data".as_slice())?;
                reply(
                    &mut wire,
                    id,
                    json!({"bytes":capture.bytes(),"sha256":capture.digest()}),
                );
                id += 1;
            }
            reply(
                &mut wire,
                id,
                json!({"dumps":[{
                    "mtime_utc": "2099-01-01T00:00:00Z", "guest_path": r"C:\Windows\MEMORY.DMP", "bytes": 9
                }]}),
            );
            let capture = send_stream(&mut wire, id + 1, 0, b"fake dump".as_slice())?;
            reply(
                &mut wire,
                id + 1,
                json!({"bytes":capture.bytes(),"sha256":capture.digest()}),
            );
        } else if boot == 0 {
            reply(
                &mut wire,
                1,
                json!({"installer_exit":3,"reboot_required":true,"published_name":"oem1.inf"}),
            );
            if self.case == Case::XidAtRestart {
                refusal(2, ErrorCode::NoProvider, "no ring provider", Value::Null).write(&mut wire)?;
                let capture = send_stream(&mut wire, 3, 0, b"recorded event data".as_slice())?;
                reply(&mut wire, 3, json!({"bytes":capture.bytes(),"sha256":capture.digest()}));
                reply(&mut wire, 4, json!({"dumps":[]}));
            }
        } else {
            reply(&mut wire, 1, json!({"sys_path":SYS,"umd_paths":[]}));
            let sys_digest = if self.case == Case::Binding {
                "b".repeat(64)
            } else {
                DIGEST.into()
            };
            reply(
                &mut wire,
                2,
                json!({"files":[{"path":SYS,"bytes":1,"sha256":sys_digest},{"path":PROBE,"bytes":1,"sha256":DIGEST}]}),
            );
            let mut id = 3;
            if !matches!(self.case, Case::Binding | Case::BindingTimeout) {
                reply(&mut wire, id, json!({"problem_code":0}));
                id += 1;
            }
            if self.case == Case::Timeout {
                refusal(id, ErrorCode::Timeout, "probe deadline", Value::Null).write(&mut wire)?;
                id += 1;
            } else if !matches!(self.case, Case::Binding | Case::BindingTimeout) {
                let recording = include_str!("../../../../tests/fixtures/pt24/bgra-legacy.txt");
                let (_, stdout) = recording.split_once("--stdout--\n").unwrap();
                let (stdout, _) = stdout.split_once("--stderr--").unwrap();
                // The old recording predates the harness trailers in the current manifest.
                let stdout = if self.case == Case::Fail {
                    "FAIL: picture mismatch\nEXIT 0\n".into()
                } else {
                    format!("{stdout}RESULT bgra pictures PASS\nEXIT 0\n")
                };
                let log = send_stream(&mut wire, id, 1, stdout.as_bytes())?;
                let error = send_stream(&mut wire, id, 2, b"".as_slice())?;
                reply(
                    &mut wire,
                    id,
                    json!({"exit_code":0,"stdout_bytes":log.bytes(),"stdout_sha256":log.digest(),
                    "stderr_bytes":error.bytes(),"stderr_sha256":error.digest()}),
                );
                id += 1;
            }
            refusal(id, ErrorCode::NoProvider, "no ring provider", Value::Null).write(&mut wire)?;
            if self.case == Case::XidOnFinalDropWithEventlogTimeout {
                refusal(id + 1, ErrorCode::Timeout, "eventlog timed out", Value::Null).write(&mut wire)?;
            } else {
                let capture = send_stream(&mut wire, id + 1, 0, b"recorded event data".as_slice())?;
                reply(
                    &mut wire,
                    id + 1,
                    json!({"bytes":capture.bytes(),"sha256":capture.digest()}),
                );
            }
        }
        assert!(
            !self.connected.swap(true, Ordering::Relaxed),
            "runner already connected"
        );
        Client::connect(
            Replay {
                input: Cursor::new(wire),
                calls: &self.calls,
                connected: &self.connected,
                binding_elapsed: (self.case == Case::BindingTimeout).then_some(&self.binding_elapsed),
                incident: (self.case == Case::XidAtRestart).then_some((self.state, &self.id)),
                fault_on_drop: (!reconnect
                    && matches!(
                        (self.case, boot),
                        (Case::XidOnRestartDrop, 0)
                            | (Case::XidOnFinalDrop | Case::XidOnFinalDropWithEventlogTimeout, 1)
                    ))
                .then(|| self.published.clone()),
            },
            tool_id,
            |_| Ok(()),
        )
    }
}

fn check(case: Case, status: Status, test: TestStatus, events: &[&str], expected: &[&str]) {
    static NEXT: AtomicUsize = AtomicUsize::new(0);
    let root = std::env::temp_dir().join(format!(
        "rounds-run-{}-{}",
        std::process::id(),
        NEXT.fetch_add(1, Ordering::Relaxed)
    ));
    fs::create_dir(&root).unwrap();
    struct Temp(PathBuf);
    impl Drop for Temp {
        fn drop(&mut self) {
            fs::remove_dir_all(&self.0).unwrap();
        }
    }
    let _temp = Temp(root.clone());
    fs::create_dir_all(root.join("src/.git")).unwrap();
    fs::create_dir(root.join("tmp")).unwrap();
    let state = State::open(&root).unwrap();
    state.json("state/custody.json", &json!({})).unwrap();
    let source = Path::new(env!("CARGO_MANIFEST_DIR")).ancestors().nth(4).unwrap();
    let plan = plans(source, Selection::Tests(TEST), None, true)
        .unwrap()
        .remove("default")
        .unwrap();
    let fixture = Document::decode(include_bytes!("../../../../tests/fixtures/results/run.json")).unwrap();
    let fake = Fake {
        state: &state,
        case,
        caller: fixture.caller.clone(),
        id: fixture.job_id.clone(),
        starts: AtomicUsize::new(0),
        connections: AtomicUsize::new(0),
        calls: Mutex::new(vec![]),
        binding_clock: Instant::now(),
        running: AtomicBool::new(false),
        connected: AtomicBool::new(false),
        published: Arc::default(),
        binding_elapsed: AtomicUsize::new(0),
    };
    let backend = &fake;
    let dispatcher = Dispatcher {
        state: &state,
        backend: &backend,
        plan: &plan,
    };
    let spec = Pending::from(&fixture);
    let result = queue::run_local_with(
        &state,
        &dispatcher,
        spec,
        None,
        || {
            Ok((
                state.scheduler()?,
                Some(Measurement {
                    cpu_percent: 5.0,
                    cpus: 22,
                    total_memory: 117 << 30,
                    available_memory: 90 << 30,
                    free_bytes: 500 << 30,
                }),
            ))
        },
        || panic!("unexpected admission wait"),
    )
    .unwrap();
    assert_eq!(result.status, status);
    assert_eq!(result.exit_code, status.exit_code());
    assert_eq!(result.run_block().unwrap().tests[0].status, test);
    if case == Case::BindingTimeout {
        assert!(result.binding.is_none());
        assert!(
            result
                .infra_events
                .iter()
                .any(|event| event.kind == "timeout" && event.step == "binding")
        );
    }
    for kind in events {
        assert!(result.infra_events.iter().any(|event| event.kind == *kind));
    }
    let path = state.path(format!("runs/{}", fixture.job_id)).unwrap();
    let written = Document::decode(&fs::read(path.join("result.json")).unwrap()).unwrap();
    assert_eq!(written.status, status);
    assert!(written.verify_evidence(&path).is_empty());
    assert_eq!(fs::read(path.join("evidence/host/qemu.log")).unwrap(), b"fake host log");
    assert_eq!(fake.calls.lock().unwrap().as_slice(), expected);
    assert!(!state.path(format!("jobs/{}", fixture.job_id)).unwrap().exists());
    if matches!(
        case,
        Case::XidOnRestartDrop
            | Case::XidOnFinalDrop
            | Case::XidOnFinalDropWithEventlogTimeout
            | Case::XidAfterFinalStop
    ) {
        assert_eq!(result.block["run"]["quarantine"]["reason"], "xid");
        assert!(
            result
                .evidence
                .iter()
                .any(|entry| entry.path == result.block["run"]["quarantine"]["journal"])
        );
        let host_only = result.infra_events.iter().any(|event| {
            event
                .detail
                .as_str()
                .is_some_and(|detail| detail.contains("host evidence only"))
        });
        assert_eq!(host_only, case == Case::XidAfterFinalStop);
    }
    if matches!(
        case,
        Case::XidOnRestartDrop | Case::XidOnFinalDrop | Case::XidOnFinalDropWithEventlogTimeout
    ) {
        assert_eq!(fs::read(path.join("evidence/guest/dump-0.dmp")).unwrap(), b"fake dump");
    }
    if matches!(
        case,
        Case::XidAtRestart | Case::XidOnRestartDrop | Case::XidOnFinalDrop | Case::XidOnFinalDropWithEventlogTimeout
    ) {
        assert_eq!(
            fs::read(path.join("evidence/guest/eventlog/System.evtx")).unwrap(),
            b"recorded event data"
        );
    }
    let slot: Value = serde_json::from_slice(&fs::read(state.path("state/slots/c01.json").unwrap()).unwrap()).unwrap();
    assert_eq!(
        slot["state"],
        match status {
            Status::Pass | Status::Fail => "free",
            Status::Quarantined => "quarantined",
            _ => "needs-reset",
        }
    );
}

const NORMAL: &[&str] = &[
    "artifact",
    "prepare",
    "Start",
    "InsertMedia",
    "hello",
    "install",
    "Stop",
    "Start",
    "hello",
    "driver_files",
    "hash",
    "device",
    "exec",
    "ringlog",
    "eventlog",
    "Stop",
    "PullEvidence",
];

#[test]
fn pass() {
    check(Case::Pass, Status::Pass, TestStatus::Pass, &[], NORMAL);
}

#[test]
fn fail() {
    check(Case::Fail, Status::Fail, TestStatus::Fail, &[], NORMAL);
}

#[test]
fn boot_failure() {
    check(
        Case::Boot,
        Status::Infra,
        TestStatus::NotRun,
        &["host-command-failed"],
        &["artifact", "prepare", "Start", "Stop", "PullEvidence"],
    );
}

#[test]
fn invalid_binding() {
    let calls: Vec<_> = NORMAL
        .iter()
        .copied()
        .filter(|op| !matches!(*op, "exec" | "device"))
        .collect();
    check(Case::Binding, Status::Invalid, TestStatus::NotRun, &[], &calls);
}

#[test]
fn binding_uses_one_deadline_for_both_calls() {
    let calls: Vec<_> = NORMAL
        .iter()
        .copied()
        .filter(|op| !matches!(*op, "exec" | "device"))
        .collect();
    check(
        Case::BindingTimeout,
        Status::Infra,
        TestStatus::NotRun,
        &["timeout"],
        &calls,
    );
}

#[test]
fn cancel() {
    check(
        Case::Cancel,
        Status::Infra,
        TestStatus::NotRun,
        &["cancelled"],
        &[
            "artifact",
            "prepare",
            "Start",
            "InsertMedia",
            "hello",
            "install",
            "Stop",
            "Start",
            "Stop",
            "PullEvidence",
        ],
    );
}

#[test]
fn xid_at_restart_captures_before_destructive_lifecycle() {
    check(
        Case::XidAtRestart,
        Status::Quarantined,
        TestStatus::NotRun,
        &[],
        &[
            "artifact",
            "prepare",
            "Start",
            "InsertMedia",
            "hello",
            "install",
            "ringlog",
            "eventlog",
            "dumps",
            "PullEvidence",
        ],
    );
}

#[test]
fn xid_on_restart_runner_drop_captures_before_stop() {
    check(
        Case::XidOnRestartDrop,
        Status::Quarantined,
        TestStatus::NotRun,
        &[],
        &[
            "artifact",
            "prepare",
            "Start",
            "InsertMedia",
            "hello",
            "install",
            "incident-reconnect",
            "hello",
            "ringlog",
            "eventlog",
            "dumps",
            "get",
            "PullEvidence",
        ],
    );
}

#[test]
fn xid_on_final_runner_drop_captures_before_stop() {
    let calls = [
        &NORMAL[..NORMAL.len() - 2],
        &["incident-reconnect", "hello", "ringlog", "dumps", "get", "PullEvidence"],
    ]
    .concat();
    check(Case::XidOnFinalDrop, Status::Quarantined, TestStatus::Pass, &[], &calls);
}

#[test]
fn xid_on_final_runner_drop_retries_failed_eventlog() {
    let calls = [
        &NORMAL[..NORMAL.len() - 2],
        &[
            "incident-reconnect",
            "hello",
            "ringlog",
            "eventlog",
            "dumps",
            "get",
            "PullEvidence",
        ],
    ]
    .concat();
    check(
        Case::XidOnFinalDropWithEventlogTimeout,
        Status::Quarantined,
        TestStatus::Pass,
        &["timeout"],
        &calls,
    );
}

#[test]
fn xid_after_final_stop_quarantines_with_host_evidence_only() {
    check(
        Case::XidAfterFinalStop,
        Status::Quarantined,
        TestStatus::Pass,
        &[],
        NORMAL,
    );
}

#[test]
fn timeout() {
    check(Case::Timeout, Status::Fail, TestStatus::Fail, &["timeout"], NORMAL);
}

#[test]
fn late_cancel_preserves_test_verdict() {
    check(
        Case::LateCancel,
        Status::Infra,
        TestStatus::Pass,
        &["cancelled"],
        NORMAL,
    );
}

#[test]
fn selected_prerequisites_are_artifact_inputs_without_result_rows() {
    let source = Path::new(env!("CARGO_MANIFEST_DIR")).ancestors().nth(4).unwrap();
    let plan = plans(source, Selection::Tests("wddm-virtual-native-copy"), None, false)
        .unwrap()
        .remove("d3d12-overlap-trace")
        .unwrap();
    assert!(plan.cold);
    assert_eq!(plan.tests, ["wddm-virtual-native-copy"]);
    assert_eq!(plan.programs(), ["test_wddm_virtual_native.exe"].into());
    let reference = &plan.manifests["wddm-virtual-native-context-only"].0;
    let capture = Capture {
        stdout: b"trace GpuVaOverlapVerdictTrace=0x1
VIRTUAL_NATIVE=CONTEXT_ONLY exit=0
RESULT virtual native PASS
EXIT 0
"
        .to_vec(),
        stderr: vec![],
        exit: Some(0),
    };
    assert_eq!(judge_prerequisite(reference, &capture).status, verdict::Status::Pass);
}

#[test]
fn preflight_refuses_unreviewed_risky_tree() {
    check_refusal(true);
}

#[test]
fn preflight_refuses_wrong_pinned_tree() {
    check_refusal(false);
}

fn check_refusal(risky: bool) {
    const CHILD: &str = "ROUNDS_RUN_REFUSAL_INSTALLED";
    let name = if risky {
        "preflight_refuses_unreviewed_risky_tree"
    } else {
        "preflight_refuses_wrong_pinned_tree"
    };
    let root = std::env::temp_dir().join(format!("rounds-{name}-{}", std::process::id()));
    fs::create_dir_all(root.join("src/.git")).unwrap();
    let mirror = root.join("tmp/mirror/vgpu-drivers.git");
    fs::create_dir_all(&mirror).unwrap();
    let state = State::open(&root).unwrap();
    if std::env::var_os(CHILD).is_none() {
        let installed = state.tmp().join("tool/test");
        fs::create_dir_all(installed.join("config")).unwrap();
        fs::write(
            installed.join("config/risk.toml"),
            include_str!("../../../../risk.toml"),
        )
        .unwrap();
        let executable = installed.join("rounds-test");
        fs::copy(std::env::current_exe().unwrap(), &executable).unwrap();
        let output = std::process::Command::new(executable)
            .env(CHILD, "1")
            .args(["--exact", &format!("run::tests::{name}")])
            .output()
            .unwrap();
        fs::remove_dir_all(root).unwrap();
        assert!(output.status.success(), "{}", String::from_utf8_lossy(&output.stdout));
        return;
    }
    use crate::work::{git, git_text};
    git(&mirror, ["init", "-q"]).unwrap();
    let base = git_text(&mirror, ["write-tree"]).unwrap();
    let changed = if risky {
        "windrivers2/src/kmd/osvgpu_wddm_gpuva_host.inc"
    } else {
        "readme"
    };
    let file = mirror.join(changed);
    fs::create_dir_all(file.parent().unwrap()).unwrap();
    fs::write(file, "candidate\n").unwrap();
    git(&mirror, ["add", "--", changed]).unwrap();
    let tree = git_text(&mirror, ["write-tree"]).unwrap();

    let source = Path::new(env!("CARGO_MANIFEST_DIR")).ancestors().nth(4).unwrap();
    let plan = plans(source, Selection::Tests(TEST), None, false)
        .unwrap()
        .remove("default")
        .unwrap();
    let fixture = Document::decode(include_bytes!("../../../../tests/fixtures/results/run.json")).unwrap();
    let fake = Fake {
        state: &state,
        case: Case::Pass,
        caller: fixture.caller.clone(),
        id: fixture.job_id.clone(),
        starts: AtomicUsize::new(0),
        connections: AtomicUsize::new(0),
        calls: Mutex::new(vec![]),
        binding_clock: Instant::now(),
        running: AtomicBool::new(false),
        connected: AtomicBool::new(false),
        published: Arc::default(),
        binding_elapsed: AtomicUsize::new(0),
    };
    let backend = &fake;
    let dispatcher = Dispatcher {
        state: &state,
        backend: &backend,
        plan: &plan,
    };
    let mut spec = Pending::from(&fixture);
    spec.inputs.base_tree = Some(base.clone());
    spec.inputs.tree = tree;
    state.json("state/custody.json", &json!({})).unwrap();
    if !risky {
        let artifact_key = "b".repeat(64);
        state
            .json(
                format!("artifacts/{artifact_key}/manifest.json"),
                &json!({
                    "schema":"rounds.artifact/1", "key":artifact_key, "key_text":"", "tree":base, "commit":null,
                    "profile":{"name":"default"}, "toolchain":spec.inputs.toolchain, "recipe":1, "source_date_epoch":0,
                    "versions":{}, "files":[], "build_log":{}, "built_utc":utc_now(), "duration_ms":0
                }),
            )
            .unwrap();
        spec.request["artifact_key"] = json!(artifact_key);
    }
    let refusal = dispatcher.preflight(&spec).unwrap_err();
    assert_eq!(refusal.code, 2);
    let expected = if risky {
        "accepted review"
    } else {
        "differs from requested tree"
    };
    assert!(refusal.reason.contains(expected), "{}", refusal.reason);
    assert!(fake.calls.lock().unwrap().is_empty());
    assert!(!state.path("jobs").unwrap().exists());
    assert!(!state.path("state/queue").unwrap().exists());
    fs::remove_dir_all(root).unwrap();
}
