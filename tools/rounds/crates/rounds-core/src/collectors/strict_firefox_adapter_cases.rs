use super::*;
use crate::{
    result::{BoundBinary, BoundHost, BoundRunner},
    runner_session::{refusal, response},
    runner_wire::Frame,
};
use std::{cell::RefCell, io, rc::Rc};

pub(crate) const BOOT: &str = "11111111111111111111111111111111";
const DIGEST: &str = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
pub(crate) const STORE: &str = r"C:\Windows\System32\DriverStore\FileRepository\osvgpu-wddm.inf_amd64_fixture";
pub(crate) const UMD_PATH: &str = r"C:\Windows\System32\osvgpu-wddm-umd.dll";
const JOB: &str = r"W:\tests\job\out";
pub(crate) const DEVICE: &str = "PCI\\VGPU";

struct Transcript {
    replies: io::Cursor<Vec<u8>>,
    relay_timeout_at_eof: bool,
    outgoing: Rc<RefCell<Vec<u8>>>,
}

impl Read for Transcript {
    fn read(&mut self, data: &mut [u8]) -> io::Result<usize> {
        let n = self.replies.read(data)?;
        if n == 0 && self.relay_timeout_at_eof {
            return Err(io::Error::new(io::ErrorKind::TimedOut, "runner relay deadline"));
        }
        Ok(n)
    }
}
impl Write for Transcript {
    fn write(&mut self, data: &[u8]) -> io::Result<usize> {
        self.outgoing.borrow_mut().write(data)
    }
    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

#[derive(Default)]
struct Replies {
    bytes: Vec<u8>,
    id: u64,
}

impl Replies {
    fn plain(&mut self, value: Value) {
        response(self.id, value).write(&mut self.bytes).unwrap();
        self.id += 1;
    }

    fn stream(&mut self, stream: u8, bytes: &[u8]) {
        for (sequence, data) in bytes.chunks(64 * 1024).chain([&[][..]]).enumerate() {
            Frame::Data {
                request_id: self.id,
                stream,
                sequence: sequence as u32,
                bytes: data.to_vec(),
            }
            .write(&mut self.bytes)
            .unwrap();
        }
    }

    fn payload(&mut self, bytes: &[u8], mut meta: Value) {
        self.stream(0, bytes);
        meta["bytes"] = json!(bytes.len());
        meta["sha256"] = json!(digest(bytes));
        self.plain(meta);
    }

    fn uploaded(&mut self, bytes: &[u8]) {
        self.plain(json!({"bytes":bytes.len(),"sha256":digest(bytes)}));
    }

    fn stop(&mut self) {
        self.stop_with_logs(false);
    }

    fn failure_screen(&mut self) {
        let mut png = Vec::new();
        crate::png::write_bgrx(&mut png, 1, 1, &[0; 4]).unwrap();
        self.payload(&png, json!({"format":"png","width":1,"height":1}));
    }

    fn stop_with_logs(&mut self, diagnostics: bool) {
        self.stream(1, b"");
        self.stream(2, b"");
        let mut terminal = json!({"exit_code":0,"forced":false,"stdout_bytes":0,"stderr_bytes":0,
            "stdout_sha256":digest(b""),"stderr_sha256":digest(b"")});
        if diagnostics {
            terminal["browser_evidence_dir"] = json!(JOB);
            terminal["browser_evidence"] = json!([
                {"name":"firefox-gpu-child.7964.moz_log","bytes":3,"sha256":digest(b"gpu")}
            ]);
        }
        self.plain(terminal);
        if diagnostics {
            self.payload(b"gpu", json!({}));
        }
    }

    fn hash(&mut self, path: &str, digest: &str, bytes: usize) {
        self.plain(json!({"files":[{"path":path,"bytes":bytes,"sha256":digest}]}));
    }
}

fn fixture() -> Value {
    serde_json::from_str(
        include_str!("../../../../tests/fixtures/collectors/firefox_launch_boundary/strict.jsonl")
            .lines()
            .next()
            .unwrap(),
    )
    .unwrap()
}

pub(crate) const BROWSER_PATH: &str = r"C:\Browser\firefox.exe";

fn fake(row: &Value, case: &str, plan: Option<(&str, u8)>) -> (Transcript, Rc<RefCell<Vec<u8>>>) {
    let mut replies = Replies::default();
    replies.plain(
        json!({"protocol":1,"runner_tool_id":"fixture","runner_sha256":DIGEST,"windows_build":"26100.1",
        "boot_id":BOOT,"session_ids":{"console":1},"work_volume":"W"}),
    );
    let (mut transport, outgoing) = transcript(fake_replies(row, case, plan, replies, JOB, DIGEST));
    transport.relay_timeout_at_eof = case == "plan-module-relay-timeout";
    (transport, outgoing)
}

fn fake_replies(
    row: &Value,
    case: &str,
    plan: Option<(&str, u8)>,
    mut replies: Replies,
    guest_dir: &str,
    catalog_digest: &str,
) -> Replies {
    let trace = &row["trace"];
    let file = |name| trace[name].as_str().unwrap();
    let journal: Value = serde_json::from_str(file("launch.json")).unwrap();
    let args = &row["args"];
    let native: Value = serde_json::from_str(args["module_receipt"].as_str().unwrap()).unwrap();
    let observed_process: Value = serde_json::from_str(file("launch-receipt.json")).unwrap();
    use crate::managed_browser::{
        BrowserProcesses, DxgiAdapter, DxgiOutput, EngineCounter, MappedModule, ModuleSignature, Monitor,
        ObservedLauncher,
    };
    let process = |role: &str| {
        let p = &observed_process[role];
        ObservedProcess {
            pid: p["pid"].as_u64().unwrap() as u32,
            image: BROWSER_PATH.into(),
            birth_filetime: p["create_time"].as_str().unwrap().parse().unwrap(),
            role: if role == "worker" { "gpu" } else { "root" }.into(),
            parent: p["parent"].as_u64().unwrap_or(42) as u32,
            command: if role == "worker" {
                format!("{BROWSER_PATH} -contentproc - 1 gpu")
            } else {
                format!("{BROWSER_PATH} -profile \"{}\"", args["profile"].as_str().unwrap())
            },
        }
    };
    let mut root = process("root");
    if case == "root-parent" {
        root.parent = 99;
    }
    let worker = process("worker");
    let launcher = ObservedProcess {
        pid: if case == "launcher-root" { root.pid } else { 42 },
        birth_filetime: if case == "launcher-root" {
            root.birth_filetime
        } else {
            root.birth_filetime - 1
        },
        role: "launcher".into(),
        command: String::new(),
        ..root.clone()
    };
    let started = BrowserLauncher {
        session_id: 1,
        image: launcher.image.clone(),
        pid: launcher.pid,
        birth_filetime: launcher.birth_filetime,
    };
    let processes = BrowserProcesses {
        launcher: ObservedLauncher {
            identity: started.clone(),
            parent: launcher.parent,
            role: launcher.role,
        },
        root,
        related: vec![worker.clone()],
        profile: args["profile"].as_str().unwrap().into(),
    };
    let stamp = |utc: &str| ObservationStamp {
        boot_id: BOOT.into(),
        session_id: 1,
        utc: utc.into(),
    };
    let modules = native["modules"]
        .as_array()
        .unwrap()
        .iter()
        .map(|value| MappedModule {
            path: format!(r"C:\Driver\{}", value["name"].as_str().unwrap()),
            base: u64::from_str_radix(value["base"].as_str().unwrap().trim_start_matches("0x"), 16).unwrap(),
            size: value["size"].as_u64().unwrap() as u32,
            sha256: value["installed_sha256"].as_str().unwrap().into(),
            signature: ModuleSignature {
                valid: true,
                signer: None,
            },
        })
        .collect();
    let activity = |utc: &str, engine_utc: &str, value: f64| ActivityObservation {
        stamp: stamp(utc),
        display: Monitor {
            device: r"\\.\DISPLAY1".into(),
            x: 0,
            y: 0,
            width: 1920,
            height: 1080,
        },
        dxgi: vec![DxgiAdapter {
            description: "OSVGPU".into(),
            vendor: 0x10de,
            device: 0x26b1,
            luid: args["expected_luid"].as_str().unwrap().into(),
            software: case == "plan-no-activity",
            displays: vec![DxgiOutput {
                device: r"\\.\DISPLAY1".into(),
                desktop: [0, 0, 1920, 1080],
                attached: true,
                rotation: 1,
            }],
        }],
        processes: processes.clone(),
        gpu_engine: vec![EngineCounter {
            instance: "pid_2536_luid_0x00000000_0x000071d9_phys_0_eng_1_engtype_3d".into(),
            value,
        }],
        engine_utc: engine_utc.into(),
    };
    let mut before = journal["ci_before"].clone();
    before["boot_id"] = json!(BOOT);
    let mut after = journal["ci_after"].clone();
    after["boot_id"] = json!(BOOT);
    replies.plain(
        json!({"adapters":[{"instance_id":DEVICE,"vendor_id":"10DE","problem_code":0,
        "luid":args["expected_luid"],"luid_error":null}]}),
    );
    replies.plain(json!({"sys_path":format!("{STORE}\\osvgpu.sys"),"umd_paths":[UMD_PATH]}));
    replies.plain(before);
    replies.plain(json!({"capture_utc":journal["start"]}));
    replies.plain(json!(started));
    replies.plain(json!({"boot_id":BOOT,"drives":{"C:":r"\Device\HarddiskVolume3"}}));
    if case == "readiness" {
        refusal(
            replies.id,
            ErrorCode::NotFound,
            "browser profile root unavailable",
            Value::Null,
        )
        .write(&mut replies.bytes)
        .unwrap();
        replies.id += 1;
    }
    replies.plain(json!(ProcessObservation {
        stamp: stamp("2026-11-19T19:44:03Z"),
        processes: processes.clone()
    }));
    if case == "root-parent" {
        replies.stop();
        replies.payload(file("kernel.etl").as_bytes(), json!({"capture_utc":journal["end"]}));
        return replies;
    }
    if case == "plan-module-relay-timeout" {
        return replies;
    }
    if case == "plan-module-timeout" {
        refusal(
            replies.id,
            ErrorCode::Timeout,
            "managed worker request expired",
            Value::Null,
        )
        .write(&mut replies.bytes)
        .unwrap();
        replies.id += 1;
        replies.failure_screen();
        replies.stop_with_logs(true);
        replies.payload(file("kernel.etl").as_bytes(), json!({"capture_utc":journal["end"]}));
        return replies;
    }
    let mut observed_worker = worker;
    if matches!(case, "birth" | "plan-stale-receipt") {
        observed_worker.birth_filetime += 1;
    }
    let mut module_stamp = stamp(native["observed_utc"].as_str().unwrap());
    if case == "boot" {
        module_stamp.boot_id = "wrong".into();
    }
    if case == "session" {
        module_stamp.session_id = 2;
    }
    if case == "readiness" {
        replies.plain(json!(ModuleObservation {
            stamp: module_stamp.clone(),
            process: observed_worker.clone(),
            modules: Vec::new()
        }));
    }
    replies.plain(json!(ModuleObservation {
        stamp: module_stamp,
        process: observed_worker,
        modules
    }));
    let etl = file("kernel.etl").as_bytes();
    if matches!(case, "birth" | "boot" | "session" | "plan-stale-receipt") {
        replies.stop();
        replies.payload(etl, json!({"capture_utc":journal["end"]}));
        return replies;
    }
    for (name, path) in [(UMD, UMD_PATH.into()), (COMPILER, format!("{STORE}\\{COMPILER}"))] {
        replies.hash(&path, DIGEST, 42);
        let mut receipt = json!({"boot_id":BOOT,"member_path":path,"member_sha256":DIGEST,
            "catalog_sha256":if case == "catalog" {"other"} else {catalog_digest},
            "nt_path":format!(r"\Device\HarddiskVolume3\Driver\{name}"),"trusted_member":true,"signer_sha256":if case=="signer" {"wrong signer"} else {DIGEST}});
        if case == "plan-test-signer" {
            test_signer_receipt(&mut receipt);
        }
        replies.plain(receipt);
        if matches!(case, "catalog" | "signer") {
            replies.stop();
            replies.payload(etl, json!({"capture_utc":journal["end"]}));
            return replies;
        }
    }
    if case == "readiness" {
        refusal(
            replies.id,
            ErrorCode::NotFound,
            "GetForegroundWindow returned no window",
            Value::Null,
        )
        .write(&mut replies.bytes)
        .unwrap();
        replies.id += 1;
    }
    replies.plain(json!(activity("2026-11-19T19:44:03Z", "2026-11-19T19:44:04Z", 0.0)));
    replies.plain(json!({"boot_id":BOOT,"session_id":1,"hwnd":77,"utc":"2026-11-19T19:44:09Z"}));
    replies.plain(json!({"boot_id":BOOT,"session_id":1,"invoked":true,"utc":args["start"]}));
    if case == "plan-frame1-timeout" {
        refusal(
            replies.id,
            ErrorCode::Timeout,
            "managed worker request expired",
            Value::Null,
        )
        .write(&mut replies.bytes)
        .unwrap();
        replies.id += 1;
        replies.failure_screen();
        replies.stop_with_logs(true);
        replies.payload(etl, json!({"capture_utc":journal["end"]}));
        return replies;
    }
    if let Some((marker, webgl)) = plan {
        let abort = matches!(case, "plan-stale" | "plan-owner");
        if case == "plan-pass" {
            refusal(
                replies.id, ErrorCode::NotFound,
                "Firefox window readiness MoveToPrimary: rect=[-32000, -32000, -31800, -31800] show=normal cloaked=false on_monitor=false",
                Value::Null,
            ).write(&mut replies.bytes).unwrap();
            replies.id += 1;
        }
        if case == "plan-pass" {
            replies.plain(
                json!({"boot_id":BOOT,"session_id":1,"hwnd":77,"ownerPid":processes.root.pid,
                "birth_filetime":processes.root.birth_filetime,"title":"vGPU ANGLE — ready","page":null}),
            );
        }
        plan_checkpoint(&mut replies, marker, webgl, processes.root.birth_filetime, 0, case);
        if abort {
            replies.stop();
            replies.payload(etl, json!({"capture_utc":journal["end"]}));
            return replies;
        }
        if case == "plan-pass" {
            refusal(
                replies.id, ErrorCode::NotFound,
                "invalid GPU Engine utilization: instance=pid_1234_luid_0x00000000_0x00006d96_phys_0_eng_0_engtype_3D value=\"-1\"",
                Value::Null,
            ).write(&mut replies.bytes).unwrap();
            replies.id += 1;
        }
        replies.plain(json!(activity("2026-11-19T19:44:15Z", "2026-11-19T19:44:15Z", 3.0)));
        replies.plain(
            json!({"boot_id":BOOT,"session_id":1,"hwnd":77,"ownerPid":processes.root.pid,
            "birth_filetime":processes.root.birth_filetime,"page":null}),
        );
        replies.plain(json!(activity("2026-11-19T19:44:16Z", "2026-11-19T19:44:16Z", 3.0)));
        plan_checkpoint(&mut replies, marker, webgl, processes.root.birth_filetime, 1, case);
    } else {
        replies.plain(json!(activity("2026-11-19T19:44:10Z", "2026-11-19T19:44:10Z", 0.0)));
        replies.plain(json!(activity("2026-11-19T19:44:11Z", "2026-11-19T19:44:11Z", 3.0)));
    }
    replies.plain(json!(activity("2026-11-19T19:44:23Z", "2026-11-19T19:44:24Z", 0.0)));
    replies.stop();
    replies.payload(etl, json!({"capture_utc":journal["end"]}));
    if matches!(case, "timeout" | "plan-no-launch") {
        refusal(
            replies.id,
            ErrorCode::Timeout,
            "ending CI bookmark deadline expired",
            Value::Null,
        )
        .write(&mut replies.bytes)
        .unwrap();
        if case == "plan-no-launch" {
            replies.id += 1;
            replies.failure_screen();
        }
        return replies;
    }
    replies.plain(after);
    let evtx = file("ci.evtx").as_bytes();
    replies.payload(evtx, json!({}));
    replies.uploaded(etl);
    replies.uploaded(evtx);
    let mut metadata: Value = serde_json::from_str(file("capture.json")).unwrap();
    metadata["boot_id"] = json!(BOOT);
    if case == "loss" {
        metadata["events_lost"] = json!(1);
    }
    if case == "render-hash" {
        metadata["kernel_sha256"] = json!(DIGEST);
    }
    let bogus_tdh = b"fixture not matching its declared TDH digest";
    if case == "tdh" {
        metadata["native_payload_sha256"] = json!(DIGEST);
    }
    replies.plain(metadata);
    for name in ["kernel.xml.txt", "ci.xml.txt"] {
        let data = file(name).as_bytes();
        replies.hash(&format!("{guest_dir}\\{name}"), &digest(data), data.len());
        replies.payload(if case == "transfer" { b"substituted" } else { data }, json!({}));
        if case == "transfer" {
            break;
        }
    }
    if case == "tdh" {
        replies.hash(
            &format!("{guest_dir}\\native-payload.jsonl"),
            &digest(bogus_tdh),
            bogus_tdh.len(),
        );
    }
    replies
}

#[cfg(unix)]
pub(crate) const CATALOG_BYTES: &[u8] = b"fixture catalog";

fn test_signer_receipt(receipt: &mut Value) {
    receipt["trusted_member"] = json!(false);
    receipt["signer_sha256"] = json!(crate::collectors::strict_firefox::TEST_CATALOG_SIGNER);
    receipt["trust_status"] = json!(0x800B_0109u32);
}

#[cfg(unix)]
pub(crate) fn catalog_receipt(case: &str) -> Value {
    let mut receipt = json!({"boot_id":BOOT,"member_path":UMD_PATH,"member_sha256":DIGEST,
        "catalog_sha256":digest(CATALOG_BYTES),"trusted_member":true,"signer_sha256":DIGEST});
    match case {
        "pass" => {}
        "test-signer" => test_signer_receipt(&mut receipt),
        "catalog-boot" => receipt["boot_id"] = json!("wrong boot"),
        "catalog-path" => receipt["member_path"] = json!(r"C:\Other\osvgpu-wddm-umd.dll"),
        "catalog-member-digest" => receipt["member_sha256"] = json!("b".repeat(64)),
        "catalog-digest" => receipt["catalog_sha256"] = json!("b".repeat(64)),
        "catalog-untrusted" => {
            receipt["trusted_member"] = json!(false);
            receipt["trust_status"] = json!(0x800B_010Du32);
        }
        "catalog-bad-signature" => {
            test_signer_receipt(&mut receipt);
            receipt["trust_status"] = json!(0x8009_6010u32); // TRUST_E_BAD_DIGEST
        }
        "catalog-signer" => receipt["signer_sha256"] = json!("malformed"),
        _ => panic!("unexpected Firefox catalog case: {case}"),
    }
    receipt
}

#[cfg(unix)]
pub(crate) fn append_managed(
    wire: &mut Vec<u8>,
    id: u64,
    custody: &crate::run::qualification::Custody,
    page: &[u8],
    case: &str,
) -> u64 {
    let mut replies = Replies { bytes: Vec::new(), id };
    let passes = matches!(case, "pass" | "test-signer");
    if passes || case.starts_with("catalog-") {
        replies.uploaded(CATALOG_BYTES);
        replies.plain(catalog_receipt(case));
        if passes {
            replies.uploaded(page);
            let marker = crate::run::firefox::attempt_marker(custody);
            let output_dir = format!(r"W:\rounds\tests\{}\{}\out\firefox-{marker}", custody.job, custody.test);
            replies = fake_replies(
                &fixture(),
                if case == "test-signer" {
                    "plan-test-signer"
                } else {
                    "plan-pass"
                },
                Some((&marker, 2)),
                replies,
                &output_dir,
                &digest(CATALOG_BYTES),
            );
        }
    }
    wire.extend(replies.bytes);
    replies.id
}

fn transcript(replies: Replies) -> (Transcript, Rc<RefCell<Vec<u8>>>) {
    let outgoing = Rc::new(RefCell::new(Vec::new()));
    (
        Transcript {
            replies: io::Cursor::new(replies.bytes),
            relay_timeout_at_eof: false,
            outgoing: Rc::clone(&outgoing),
        },
        outgoing,
    )
}

fn managed_exchange(case: &str) {
    let root = std::env::temp_dir().join(format!("strict-firefox-adapter-{}-{case}", std::process::id()));
    std::fs::create_dir_all(root.join("src/.git")).unwrap();
    std::fs::create_dir(root.join("tmp")).unwrap();
    struct Cleanup(std::path::PathBuf);
    impl Drop for Cleanup {
        fn drop(&mut self) {
            std::fs::remove_dir_all(&self.0).unwrap();
        }
    }
    let cleanup = Cleanup(root);
    let state = State::open(&cleanup.0).unwrap();
    let row = fixture();
    let mut base: Value =
        serde_json::from_str(include_str!("../../../../tests/fixtures/strict_firefox/base.json")).unwrap();
    base["components"]["browsers"]["firefox"]["path"] = json!(BROWSER_PATH);
    let artifact: Artifact = decode(json!({"schema":"fixture","key":"artifact","key_text":"","tree":"tree","commit":null,
        "profile":{},"toolchain":"","recipe":1,"source_date_epoch":0,"versions":{},"build_log":{},"built_utc":"","duration_ms":0,
        "files":([UMD,COMPILER,"osvgpu.cat","browser-etl-loss.exe"].map(|name| json!({"path":format!("package/{name}"),
            "sha256":DIGEST,"bytes":42,"role":"package","unsigned_sha256":null})))})).unwrap();
    let binding = crate::result::Binding {
        artifact_key: "artifact".into(),
        tree: "tree".into(),
        profile: "default".into(),
        binaries: vec![BoundBinary {
            role: BinaryRole::Umd,
            guest_path: Some(UMD_PATH.into()),
            sha256: Some(DIGEST.into()),
            expected_sha256: DIGEST.into(),
            r#match: true,
        }],
        driver_store_path: Some(STORE.into()),
        runner: BoundRunner {
            tool_id: "fixture".into(),
            sha256: DIGEST.into(),
        },
        base_id: "base".into(),
        base_recorded: true,
        windows_build: "26100.1".into(),
        host: BoundHost {
            nvidia_driver_version: String::new(),
            vgpu_manager_version: String::new(),
            mdev_type: String::new(),
        },
        reference_capture_keys: Vec::new(),
        tree_is_ancestor_of_candidate: None,
        checked_utc: String::new(),
    };
    let directory = Path::new(case);
    let acquisition = Acquisition {
        state: &state,
        attempt: Attempt {
            evidence_dir: directory,
            guest_dir: JOB,
            output_dir: JOB,
            logger: "OSVGPU-browser-test",
            instance_id: DEVICE,
            browser_args: &[],
            tdh_reader: (case == "tdh").then_some((r"W:\tests\job\out\browser-etl-loss.exe", DIGEST)),
        },
        base: &base,
        artifact: &artifact,
        binding: &binding,
        catalog: VerifiedCatalog {
            guest_path: r"W:\tests\job\out\osvgpu.cat",
            artifact_path: "package/osvgpu.cat",
            signer: DIGEST,
        },
    };
    if case.starts_with("plan-") {
        plan_exchange(case, &row, acquisition);
        return;
    }
    let (transport, sent) = fake(&row, case, None);
    let mut client = Client::connect(transport, "fixture", |_| Ok(())).unwrap();
    let result = acquire(
        &mut client,
        acquisition,
        Instant::now() + std::time::Duration::from_secs(120),
        &mut |client, start_id, deadline| {
            Ok(WorkloadCapture {
                end_utc: "2026-11-19T19:44:20Z".into(),
                samples: vec![
                    sample_activity(client, start_id, deadline)?,
                    sample_activity(client, start_id, deadline)?,
                ],
            })
        },
    );
    let dir = state.tmp().join(case);
    let evidence = |name| std::fs::read(dir.join(name)).unwrap();
    let outcome: Value = serde_json::from_slice(&evidence("outcome.json")).unwrap();
    let outgoing = sent.borrow();
    let mut frames = io::Cursor::new(outgoing.as_slice());
    let requests: Vec<_> = std::iter::from_fn(|| Frame::read(&mut frames).unwrap())
        .filter_map(|frame| match frame {
            Frame::Request(value) => Some(value),
            _ => None,
        })
        .collect();
    let action = |name| requests.iter().any(|request| request["args"]["action"] == name);
    if case == "root-parent" {
        assert!(matches!(result, Err(Failure::Invalid(_))), "{result:?}");
        assert!(!dir.join("launch-receipt.json").exists());
        return;
    }
    assert!(dir.join("launch-receipt.json").is_file(), "{case}");
    assert_eq!(
        evidence("kernel.etl"),
        row["trace"]["kernel.etl"].as_str().unwrap().as_bytes(),
        "{case}"
    );
    match case {
        "pass" | "launcher-root" | "readiness" => {
            assert!(result.is_ok(), "{result:?}");
            assert!(action("ci-export") && action("render"));
            let mapped: Value = serde_json::from_slice(&evidence("module-receipt.json")).unwrap();
            assert!(mapped["modules"].as_array().unwrap().iter().all(|module| {
                module["path"]
                    .as_str()
                    .unwrap()
                    .starts_with(r"\Device\HarddiskVolume3\Driver\")
            }));
            if case == "readiness" {
                assert_eq!(
                    requests
                        .iter()
                        .filter(|request| request["args"]["observe"] == "processes")
                        .count(),
                    2
                );
                assert_eq!(
                    requests
                        .iter()
                        .filter(|request| request["args"]["observe"] == "modules")
                        .count(),
                    2
                );
                let before_invoke: Vec<_> = requests
                    .iter()
                    .filter_map(|request| request["args"]["observe"].as_str())
                    .take_while(|observe| *observe != "invoke")
                    .collect();
                assert!(before_invoke.ends_with(&["activity", "activity", "window"]));
            }
            let journal: Value = serde_json::from_slice(&evidence("launch.json")).unwrap();
            let activity: Value = serde_json::from_slice(&evidence("activity.json")).unwrap();
            let capture_run: Value = serde_json::from_str(activity["capture_run"].as_str().unwrap()).unwrap();
            assert_eq!(journal["receipt_sha256"], digest(&evidence("launch-receipt.json")));
            assert_eq!(
                capture_run["moduleReceiptSha256"],
                digest(&evidence("module-receipt.json"))
            );
            for name in ["ci.evtx", "kernel.xml.txt", "ci.xml.txt"] {
                assert_eq!(evidence(name), row["trace"][name].as_str().unwrap().as_bytes());
            }
        }
        "timeout" => {
            assert!(matches!(result, Err(Failure::Infra(_))), "{result:?}");
            assert_eq!(outcome["status"], "infra");
            assert!(dir.join("module-receipt.json").is_file());
            assert!(!action("ci-export") && !action("render"));
        }
        "loss" => assert!(matches!(result, Err(Failure::Infra(_))), "{result:?}"),
        _ => {
            assert!(matches!(result, Err(Failure::Invalid(_))), "{case}: {result:?}");
            if matches!(case, "birth" | "boot" | "session") {
                assert!(!dir.join("module-receipt.json").exists());
            }
            if matches!(case, "catalog" | "signer") {
                assert!(!requests.iter().any(|request| request["args"]["observe"] == "invoke"));
            }
            if case == "catalog" {
                assert!(!dir.join(format!("{UMD}.trust.json")).exists());
            }
            if case == "signer" {
                assert!(!requests.iter().any(|request| request["op"] == "hash"
                    && request["args"]["guest_paths"][0] == format!("{STORE}\\{COMPILER}")));
            }
            if case == "render-hash" {
                assert!(!requests.iter().any(|request| request["op"] == "get"));
            }
            if matches!(case, "transfer" | "render-hash") {
                assert!(!dir.join("kernel.xml.txt").exists());
            }
            if case == "tdh" {
                assert!(!requests.iter().any(|request| request["op"] == "get"
                    && request["args"]["guest_path"] == format!("{JOB}\\native-payload.jsonl")));
            }
        }
    }
    let modules = requests
        .iter()
        .find(|request| request["args"]["observe"] == "modules")
        .unwrap();
    assert_eq!(modules["args"]["start_id"], 5);
    assert_eq!(modules["args"]["pid"], 2536);
    assert_eq!(modules["args"]["birth_filetime"], 134395910410000000u64);
    let module_requests = requests
        .iter()
        .filter(|request| request["args"]["observe"] == "modules");
    for request in module_requests {
        assert_module_wire_budget(request);
    }
}

macro_rules! replay {
    ($($test:ident: $case:literal),+ $(,)?) => {
        $(#[test] fn $test() { managed_exchange($case); })+
    };
}

replay!(
    managed_verified_export: "pass",
    managed_launcher_can_be_root: "launcher-root",
    managed_rejects_unrelated_root: "root-parent",
    managed_waits_for_receipt_readiness: "readiness",
    managed_timeout_retains_partial_evidence: "timeout",
    managed_rejects_replaced_birth: "birth",
    managed_rejects_wrong_boot: "boot",
    managed_rejects_wrong_session: "session",
    managed_rejects_wrong_catalog: "catalog",
    managed_rejects_wrong_signer: "signer",
    managed_rejects_changed_transfer: "transfer",
    managed_rejects_render_digest_mismatch: "render-hash",
    managed_rejects_changed_tdh: "tdh",
    managed_rejects_incomplete_etl: "loss",
);

const RENDERER: &str = "ANGLE (NVIDIA, Open Source vGPU WDDM Miniport Direct3D11 vs_5_0 ps_5_0)";

fn plan_checkpoint(replies: &mut Replies, marker: &str, webgl: u8, birth: u64, index: usize, case: &str) {
    let fixture: Value = serde_json::from_str(include_str!(
        "../../../../tests/fixtures/collectors/visible_canvas/case.json"
    ))
    .unwrap();
    let check = &fixture["checks"][index];
    let mut meta = check["meta"].clone();
    let offset = index * 8;
    let dx = u32::from_str_radix(&marker[offset..offset + 8], 16).unwrap() as usize % 280;
    let dx = (dx as f64) / 2.0;
    for i in [0, 2] {
        let x = meta["page"]["presentation"]["marker"][i].as_f64().unwrap() + dx;
        meta["page"]["presentation"]["marker"][i] = json!(x);
    }
    let x = meta["page"]["presentation"]["samples"][4][0].as_f64().unwrap() + dx;
    meta["page"]["presentation"]["samples"][4][0] = json!(x);
    let shift = |value: &mut Value| {
        let stamp = value.as_str().unwrap();
        let second = stamp[17..19].parse::<u8>().unwrap() + 7;
        *value = json!(format!("{}{second:02}Z", &stamp[..17]));
    };
    for key in ["publishedUtc", "expiresUtc"] {
        shift(&mut meta["page"]["presentation"][key]);
    }
    for key in ["captureStartUtc", "captureEndUtc"] {
        shift(&mut meta[key]);
    }
    meta["page"]["startUtc"] = json!("2026-11-19T19:44:10.250Z");
    if index == 1 {
        meta["page"]["endUtc"] = json!("2026-11-19T19:44:20Z");
    }
    meta["page"]["runId"] = json!(marker);
    meta["page"]["webgl"] = json!(webgl);
    let rgba = "/wAA/wD/AP8AAP////8A//////8AAAD/";
    meta["page"]["actualRGBA"] = json!(if (index == 0 && case == "plan-readback-first")
        || (index == 1 && case == "plan-readback-last")
    {
        "AAAAAA==".to_owned()
    } else {
        rgba.repeat(index + 1)
    });
    meta["page"]["renderer"] = json!(match (case, index) {
        ("plan-renderer", _) => "ANGLE (Microsoft, Microsoft Basic Render Driver Direct3D11)",
        ("plan-renderer-disagreement", 0) => "ANGLE (NVIDIA, Open Source vGPU WDDM Miniport Direct3D11 vs_4_1 ps_4_1)",
        _ => RENDERER,
    });
    let wire = |side: &str| {
        let mut window = meta[side].clone();
        shift(&mut window["utc"]);
        window["boot_id"] = json!(BOOT);
        window["session_id"] = json!(1);
        window["hwnd"] = json!(77);
        window["foregroundHwnd"] = json!(77);
        window["birth_filetime"] = json!(if case == "plan-owner" { birth + 1 } else { birth });
        window["ownerCreatedUtc"] = json!(filetime_utc(birth).unwrap());
        window["dpi_awareness"] = json!(2);
        window["visible"] = json!(true);
        window["cloaked"] = json!(false);
        window["minimized"] = json!(false);
        window["title"] = json!("vGPU ANGLE");
        window["screen"]["device"] = json!(r"\\.\DISPLAY1");
        window["page"] = meta["page"].clone();
        window
    };
    replies.plain(wire("before"));
    if matches!(case, "plan-stale" | "plan-owner") {
        return;
    }
    let mut pixels = vec![0; 320 * 180 * 4];
    if !(case == "plan-frame1" && index == 0 || case == "plan-complete" && index == 1) {
        for (i, shape) in check["shapes"].as_array().unwrap().iter().enumerate() {
            let ([mut l, t, mut r, b], [red, green, blue]): ([usize; 4], [u8; 3]) =
                serde_json::from_value(shape.clone()).unwrap();
            if i == 4 {
                l += dx.round() as usize;
                r += dx.round() as usize;
            }
            for y in t..b {
                for x in l..r {
                    let offset = (y * 320 + x) * 4;
                    pixels[offset..offset + 4].copy_from_slice(&[blue, green, red, 0]);
                }
            }
        }
    }
    let mut png = Vec::new();
    crate::png::write_bgrx(&mut png, 320, 180, &pixels).unwrap();
    replies.payload(
        &png,
        json!({"boot_id":BOOT,"session_id":1,"format":"png","width":320,"height":180,
        "capture_start_utc":meta["captureStartUtc"],"capture_end_utc":meta["captureEndUtc"]}),
    );
    replies.plain(wire("after"));
}

fn plan_exchange(case: &str, row: &Value, acquisition: Acquisition<'_>) {
    use crate::run::{
        firefox,
        qualification::{Custody, Outcome, Qualification, Request},
    };
    let profiles =
        crate::profile::Profiles::load(&Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../../windrivers2")).unwrap();
    let mut text = r#"
schema = 1
name = "firefox-qualification"
profile = "default"
qualification = "firefox"
session = "interactive"
precondition = "desktop"
reference = "none"
reference_args = []
compare = []
cold = false
steps = []
timeout_s = 120
risk = "user-mode"
judged = []
cards = [478]
collectors = ["visible_canvas", "firefox_launch_boundary", "firefox_gpu_activity"]
"#
    .to_owned();
    if case == "plan-webgl1" {
        text.push_str("args = [\"--webgl\", \"1\"]\n");
    }
    if case != "plan-webgl1" {
        text.push_str("args = []\n");
    }
    let manifest =
        crate::manifests::TestManifest::parse(Path::new("firefox-qualification.test.toml"), &text, &profiles).unwrap();
    let custody = Custody {
        job: "run-fixture".into(),
        test: manifest.name.clone(),
        attempt: 2,
        manifest_sha256: digest(text.as_bytes()),
        child: "child-fixture".into(),
        boot: BOOT.into(),
        console_session: 1,
    };
    let request = Request {
        plan: manifest.qualification.unwrap(),
        slot: "c01",
        manifest: &manifest,
        custody: &custody,
        binding: acquisition.binding,
        program: None,
        deadline: Instant::now() + Duration::from_secs(120),
    };
    assert_eq!(request.plan, Qualification::Firefox);
    let marker = firefox::attempt_marker(&Custody {
        attempt: if case == "plan-stale" { 1 } else { custody.attempt },
        ..custody.clone()
    });
    let webgl = if case == "plan-webgl1" { 1 } else { 2 };
    let (transport, outgoing) = fake(row, case, Some((&marker, webgl)));
    let mut client = Client::connect(transport, "fixture", |_| Ok(())).unwrap();
    let state = acquisition.state;
    let guest_dir = acquisition.attempt.guest_dir;
    let browser_digest = acquisition.base["components"]["browsers"]["firefox"]["sha256"].clone();
    let output = state.tmp().join("published");
    let retained_etl = acquisition.attempt.evidence_dir.join("kernel.etl");
    let original_etl = row["trace"]["kernel.etl"].as_str().unwrap().as_bytes();
    let mut substituted = false;
    let source = "file:///W:/tests/job/out/angle.html";
    let (judgment, reports) = firefox::execute(&mut client, &request, acquisition, source, |path, bytes, _kind| {
        if case == "plan-substituted-etl" && path.ends_with("/kernel.etl") {
            assert_eq!(bytes, original_etl);
            // The registry has judged the sealed inputs and is publishing
            // evidence. Replace the retained file without changing its size.
            state.write(&retained_etl, &vec![b'x'; original_etl.len()])?;
            substituted = true;
        }
        state.write(output.join(path), bytes)
    })
    .unwrap();
    let published: Value = serde_json::from_slice(
        &std::fs::read(output.join(format!("evidence/tests/{}/qualification.json", custody.test))).unwrap(),
    )
    .unwrap();
    assert_eq!(published["custody"], json!(custody));
    assert_eq!(published["judgment"], json!(judgment));
    let report = |name| -> Value {
        serde_json::from_slice(
            &std::fs::read(output.join(format!("evidence/collectors/{name}/{}.json", custody.test))).unwrap(),
        )
        .unwrap()
    };
    if case == "plan-substituted-etl" {
        assert!(substituted);
        assert_eq!(judgment.outcome, Outcome::Invalid, "{}", judgment.reason);
        assert_eq!(judgment.reason, "retained Firefox evidence changed: kernel.etl");
        assert!(reports.is_empty());
        assert!(!output.join("evidence/collectors").exists());
        return;
    }
    assert_eq!(reports.len(), 3);
    let canvas = report("visible_canvas");
    let launch = report("firefox_launch_boundary");
    let strict = report("firefox_gpu_activity");
    assert_eq!(canvas["custody"], json!(custody));
    assert_eq!(launch["custody"], json!(custody));
    assert_eq!(strict["custody"], json!(custody));
    match case {
        "plan-pass" | "plan-webgl1" => {
            assert_eq!(judgment.outcome, Outcome::Pass, "{}", judgment.reason);
            assert_eq!(judgment.detail, json!({"renderer":RENDERER,"readback":[6,12]}));
            for phase in ["frame1", "complete"] {
                assert_eq!(canvas["judgment"]["detail"][phase]["quad"], json!([80, 45, 240, 135]));
            }
            assert_eq!(launch["judgment"]["detail"]["root"]["pid"], 4824);
            assert_eq!(strict["judgment"]["detail"][0]["luid"], "00000000:000071d9");
            let scope = output.join(format!("evidence/tests/{}/qualification/2", custody.test));
            let activity: Value = serde_json::from_slice(&std::fs::read(scope.join("activity.json")).unwrap()).unwrap();
            assert_eq!(activity["start"], "2026-11-19T19:44:10.250Z");
            assert_eq!(activity["end"], "2026-11-19T19:44:20Z");
        }
        "plan-frame1" | "plan-complete" => {
            assert_eq!(judgment.outcome, Outcome::Fail, "{}", judgment.reason);
            assert_eq!(canvas["judgment"]["outcome"], "fail");
            assert_eq!(strict["judgment"]["outcome"], "pass");
        }
        "plan-readback-first" | "plan-readback-last" | "plan-renderer" | "plan-renderer-disagreement" => {
            assert_eq!(judgment.outcome, Outcome::Fail, "{}", judgment.reason);
            if case == "plan-renderer-disagreement" {
                assert_eq!(judgment.reason, "wrong or inconsistent Firefox renderer");
            }
            assert_eq!(canvas["judgment"]["outcome"], "pass", "{canvas}");
            assert_eq!(strict["judgment"]["outcome"], "pass");
        }
        "plan-stale" | "plan-owner" => {
            assert_eq!(judgment.outcome, Outcome::Invalid, "{}", judgment.reason);
            let reason = if case == "plan-stale" {
                "different attempt"
            } else {
                "owner disagrees"
            };
            assert!(judgment.reason.contains(reason), "{}", judgment.reason);
        }
        "plan-stale-receipt" => {
            assert_eq!(judgment.outcome, Outcome::Invalid, "{}", judgment.reason);
            assert!(judgment.reason.contains("worker"), "{}", judgment.reason);
        }
        "plan-module-relay-timeout" => {
            assert_eq!(judgment.outcome, Outcome::Infra);
            assert!(
                judgment
                    .reason
                    .starts_with("runner relay deadline: firefox desktop modules after ")
            );
            assert!(judgment.reason.contains("runner budget"));
        }
        "plan-module-timeout" | "plan-frame1-timeout" => {
            assert_eq!(judgment.outcome, Outcome::Infra, "{}", judgment.reason);
            let stage = if case == "plan-module-timeout" {
                "firefox desktop modules"
            } else {
                "firefox checkpoint frame1"
            };
            assert!(judgment.reason.contains(stage), "{}", judgment.reason);
            assert!(judgment.reason.contains("runner budget"), "{}", judgment.reason);
            assert_eq!(canvas["judgment"]["reason"], judgment.reason);
            let scope = output.join(format!("evidence/tests/{}/qualification/2", custody.test));
            let terminal: Value =
                serde_json::from_slice(&std::fs::read(scope.join("browser-terminal.json")).unwrap()).unwrap();
            assert_eq!(terminal["exit_code"], 0);
            let png = std::fs::read(scope.join("infra-screen.png")).unwrap();
            assert_eq!(crate::png::dimensions(&png).unwrap(), (1, 1));
            assert_eq!(
                std::fs::read(scope.join("firefox-gpu-child.7964.moz_log")).unwrap(),
                b"gpu"
            );
        }
        "plan-no-launch" => {
            assert_eq!(judgment.outcome, Outcome::Infra);
            assert_eq!(launch["judgment"]["outcome"], "infra");
            assert_eq!(
                strict["judgment"]["reason"],
                "strict Firefox activity requires a verified launch boundary"
            );
        }
        "plan-no-activity" => {
            assert_ne!(judgment.outcome, Outcome::Pass);
            assert_eq!(launch["judgment"]["outcome"], "pass");
            assert_ne!(strict["judgment"]["outcome"], "pass");
            let path = output.join(format!("evidence/tests/{}/qualification/2/activity.json", custody.test));
            let activity = std::fs::read(path).unwrap();
            let activity: Value = serde_json::from_slice(&activity).unwrap();
            let input = super::super::firefox_gpu_activity::Input::deserialize(&activity).unwrap();
            let diagnostic = super::super::firefox_gpu_activity::collect(&input).unwrap();
            assert!(diagnostic.iter().any(|adapter| adapter.software && adapter.samples > 0));
        }
        _ => unreachable!(),
    }
    let outgoing = outgoing.borrow();
    let mut frames = io::Cursor::new(outgoing.as_slice());
    let requests: Vec<_> = std::iter::from_fn(|| Frame::read(&mut frames).unwrap())
        .filter_map(|frame| match frame {
            Frame::Request(value) => Some(value),
            _ => None,
        })
        .collect();
    if case.starts_with("plan-module-") {
        let modules = requests
            .iter()
            .find(|request| request["args"]["observe"] == "modules")
            .unwrap();
        assert_module_wire_budget(modules);
        if case == "plan-module-relay-timeout" {
            assert_eq!(requests.last(), Some(modules));
        }
    }
    for request in requests
        .iter()
        .filter(|request| request["args"]["observe"] == "activity")
    {
        assert_eq!(request["timeout_ms"], json!(super::ACTIVITY_BUDGET_MS));
    }
    if case == "plan-pass" {
        let first = requests
            .iter()
            .position(|request| request["args"]["observe"] == "invoke")
            .unwrap()
            + 1;
        let checkpoint = requests[first..]
            .iter()
            .take_while(|request| request["op"] != "screenshot");
        assert_eq!(
            checkpoint
                .map(|request| request["args"]["observe"].as_str().unwrap())
                .collect::<Vec<_>>(),
            ["window", "window", "window"]
        );
    }
    let starts: Vec<_> = requests
        .iter()
        .filter(|request| request["args"]["action"] == "start" && request["op"] == "exec")
        .collect();
    assert_eq!(starts.len(), 1);
    let args = format!(
        "{source}?webgl={webgl}&capture=firefox&run={}",
        firefox::attempt_marker(&custody)
    );
    let start = &starts[0]["args"];
    let lifetime = start["lifetime_ms"].as_u64().unwrap();
    assert!((1..=120_000).contains(&lifetime));
    assert_eq!(
        *start,
        json!({"action":"start","browser":"firefox","expected_sha256":browser_digest,
            "lifetime_ms":lifetime,"path":BROWSER_PATH,"args":[args],"env":{},"cwd":guest_dir,
            "session":"interactive","stdin":null})
    );
    assert_eq!(
        requests
            .iter()
            .filter(|request| request["args"]["observe"] == "invoke")
            .count(),
        usize::from(!matches!(
            case,
            "plan-stale-receipt" | "plan-module-timeout" | "plan-module-relay-timeout"
        ))
    );
}

replay!(
    qualification_registry_pass: "plan-pass",
    qualification_registry_webgl1: "plan-webgl1",
    qualification_registry_first_pixels: "plan-frame1",
    qualification_registry_final_pixels: "plan-complete",
    qualification_registry_first_readback: "plan-readback-first",
    qualification_registry_final_readback: "plan-readback-last",
    qualification_registry_renderer: "plan-renderer",
    qualification_registry_renderer_disagreement: "plan-renderer-disagreement",
    qualification_registry_substituted_etl: "plan-substituted-etl",
    qualification_registry_stale: "plan-stale",
    qualification_registry_stale_receipt: "plan-stale-receipt",
    qualification_registry_owner: "plan-owner",
    qualification_registry_launch_required: "plan-no-launch",
    qualification_registry_module_timeout_evidence: "plan-module-timeout",
    qualification_registry_module_relay_deadline: "plan-module-relay-timeout",
    qualification_registry_checkpoint_timeout_evidence: "plan-frame1-timeout",
    qualification_registry_activity_required: "plan-no-activity",
);

fn assert_module_wire_budget(request: &Value) {
    let ms = request["timeout_ms"].as_u64().unwrap();
    // Allow time to construct and serialize the request after picking the deadline.
    assert!(
        (14_800..=15_000).contains(&ms),
        "unexpected module wire budget: {ms} ms"
    );
}

#[test]
fn firefox_module_poll_with_51_ms_left_still_gets_its_full_request_budget() {
    let start = Instant::now();
    let readiness = start + Duration::from_secs(15);
    let work = start + Duration::from_secs(100);
    let late = readiness - Duration::from_millis(51);
    assert_eq!(
        super::module_request_deadline(start, readiness, work).unwrap() - start,
        Duration::from_secs(17)
    );
    assert_eq!(
        super::module_request_deadline(late, readiness, work).unwrap() - late,
        Duration::from_secs(17)
    );
    assert!(matches!(super::module_request_deadline(readiness, readiness, work),
        Err(Failure::Infra(reason)) if reason.contains("readiness window")));
    assert!(
        matches!(super::module_request_deadline(late, readiness, late + Duration::from_millis(51)),
        Err(Failure::Infra(reason)) if reason.contains("insufficient attempt budget"))
    );
}

#[test]
fn activity_request_admission_does_not_shrink_near_readiness_or_attempt_end() {
    let now = Instant::now();
    let readiness = now + Duration::from_secs(15);
    let late = readiness - Duration::from_millis(655);
    let work = late + super::ACTIVITY_REQUEST;
    assert_eq!(
        super::activity_request_deadline(late, readiness, work).unwrap() - late,
        Duration::from_secs(8)
    );
    assert!(
        matches!(super::activity_request_deadline(late, readiness, late + Duration::from_millis(655)),
        Err(Failure::Infra(reason)) if reason.contains("insufficient attempt budget"))
    );
    assert!(matches!(super::activity_request_deadline(readiness, readiness, work),
        Err(Failure::Infra(reason)) if reason.contains("readiness window expired")));
}
