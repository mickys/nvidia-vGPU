use super::*;
use crate::{
    result::{BoundBinary, BoundHost, BoundRunner},
    runner_session::{refusal, response},
    runner_wire::Frame,
};
use std::{cell::RefCell, io, rc::Rc};

const BOOT: &str = "11111111111111111111111111111111";
const DIGEST: &str = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
const STORE: &str = r"C:\Windows\System32\DriverStore\FileRepository\osvgpu-wddm.inf_amd64_fixture";
const UMD_PATH: &str = r"C:\Windows\System32\osvgpu-wddm-umd.dll";
const JOB: &str = r"W:\tests\job\out";
const DEVICE: &str = "PCI\\VGPU";

struct Transcript {
    replies: io::Cursor<Vec<u8>>,
    outgoing: Rc<RefCell<Vec<u8>>>,
}

impl Read for Transcript {
    fn read(&mut self, data: &mut [u8]) -> io::Result<usize> {
        self.replies.read(data)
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
        self.stream(1, b"");
        self.stream(2, b"");
        self.plain(json!({"exit_code":0,"forced":false,"stdout_bytes":0,"stderr_bytes":0,
            "stdout_sha256":digest(b""),"stderr_sha256":digest(b"")}));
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

fn fake(row: &Value, case: &str) -> (Transcript, Rc<RefCell<Vec<u8>>>) {
    let trace = &row["trace"];
    let file = |name| trace[name].as_str().unwrap();
    let journal: Value = serde_json::from_str(file("launch.json")).unwrap();
    let args = &row["args"];
    let native: Value = serde_json::from_str(args["module_receipt"].as_str().unwrap()).unwrap();
    let observed_process: Value = serde_json::from_str(file("launch-receipt.json")).unwrap();
    let process = |role: &str| {
        let p = &observed_process[role];
        json!({"pid":p["pid"],"image":p["image"],"birth_filetime":p["create_time"].as_str().unwrap().parse::<u64>().unwrap(),
            "role":if role == "worker" { "gpu" } else { "root" },"parent":p["parent"].as_u64().unwrap_or(42)})
    };
    let mut launcher = process("root");
    launcher["pid"] = json!(42);
    launcher["birth_filetime"] = json!(launcher["birth_filetime"].as_u64().unwrap() - 1);
    let mut started = launcher.clone();
    started["session_id"] = json!(1);
    let mut before = journal["ci_before"].clone();
    before["boot_id"] = json!(BOOT);
    let mut after = journal["ci_after"].clone();
    after["boot_id"] = json!(BOOT);
    let mut replies = Replies::default();
    replies.plain(
        json!({"protocol":1,"runner_tool_id":"fixture","runner_sha256":DIGEST,"windows_build":"26100.1",
        "boot_id":BOOT,"session_ids":{"console":1},"work_volume":"W"}),
    );
    replies.plain(
        json!({"adapters":[{"instance_id":DEVICE,"vendor_id":"10DE","problem_code":0,
        "luid":args["expected_luid"],"luid_error":null}]}),
    );
    replies.plain(json!({"sys_path":format!("{STORE}\\osvgpu.sys"),"umd_paths":[UMD_PATH]}));
    replies.plain(before);
    replies.plain(json!({"capture_utc":journal["start"]}));
    replies.plain(started);
    replies.plain(json!({"start_id":5,"boot_id":BOOT,"session_id":1,"launcher":launcher,
        "root":process("root"),"profile":args["profile"],"processes":[process("worker")]}));
    let mut worker = process("worker");
    if case == "birth" {
        worker["birth_filetime"] = json!(worker["birth_filetime"].as_u64().unwrap() + 1);
    }
    replies.plain(json!({"start_id":5,"boot_id":if case == "boot" {"wrong"} else {BOOT},
        "session_id":if case == "session" {2} else {1},"worker":worker,"modules":native["modules"],
        "observed_utc":native["observed_utc"]}));
    let etl = file("kernel.etl").as_bytes();
    if matches!(case, "birth" | "boot" | "session") {
        replies.stop();
        replies.payload(etl, json!({"capture_utc":journal["end"]}));
        return transcript(replies);
    }
    for (name, path) in [(UMD, UMD_PATH.into()), (COMPILER, format!("{STORE}\\{COMPILER}"))] {
        replies.hash(&path, DIGEST, 42);
        replies.plain(json!({"boot_id":BOOT,"member_path":path,"member_sha256":DIGEST,
            "catalog_sha256":if case == "catalog" {"other"} else {DIGEST},
            "nt_path":format!(r"\Device\HarddiskVolume3\Driver\{name}"),"trusted_member":true,"signer_sha256":if case=="signer" {"wrong signer"} else {DIGEST}}));
        if matches!(case, "catalog" | "signer") {
            replies.stop();
            replies.payload(etl, json!({"capture_utc":journal["end"]}));
            return transcript(replies);
        }
    }
    replies.plain(json!({"start_id":5,"boot_id":BOOT,"session_id":1,"desktop":args["desktop_before"],"process":args["process_before"]}));
    replies.plain(json!({"start_id":5,"boot_id":BOOT,"session_id":1,"hwnd":77}));
    replies.plain(json!({"start_id":5,"boot_id":BOOT,"session_id":1,"invoked":true,"utc":args["start"]}));
    let mut activity = args.clone();
    activity["start_id"] = json!(5);
    activity["boot_id"] = json!(BOOT);
    activity["session_id"] = json!(1);
    activity["desktop"] = args["desktop_after"].clone();
    activity["process"] = args["process_after"].clone();
    replies.plain(activity);
    replies.stop();
    replies.payload(etl, json!({"capture_utc":journal["end"]}));
    if case == "timeout" {
        refusal(
            replies.id,
            ErrorCode::Timeout,
            "ending CI bookmark deadline expired",
            Value::Null,
        )
        .write(&mut replies.bytes)
        .unwrap();
        return transcript(replies);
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
        replies.hash(&format!("{JOB}\\{name}"), &digest(data), data.len());
        replies.payload(if case == "transfer" { b"substituted" } else { data }, json!({}));
        if case == "transfer" {
            break;
        }
    }
    if case == "tdh" {
        replies.hash(
            &format!("{JOB}\\native-payload.jsonl"),
            &digest(bogus_tdh),
            bogus_tdh.len(),
        );
    }
    transcript(replies)
}

fn transcript(replies: Replies) -> (Transcript, Rc<RefCell<Vec<u8>>>) {
    let outgoing = Rc::new(RefCell::new(Vec::new()));
    (
        Transcript {
            replies: io::Cursor::new(replies.bytes),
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
    let base: Value =
        serde_json::from_str(include_str!("../../../../tests/fixtures/strict_firefox/base.json")).unwrap();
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
    let (transport, sent) = fake(&row, case);
    let mut client = Client::connect(transport, "fixture", |_| Ok(())).unwrap();
    let directory = Path::new(case);
    let result = acquire(
        &mut client,
        Acquisition {
            state: &state,
            attempt: Attempt {
                evidence_dir: directory,
                guest_dir: JOB,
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
        },
        Instant::now() + std::time::Duration::from_secs(120),
        &mut |_, _, _| Ok("2026-11-19T19:44:20Z".into()),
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
    assert!(dir.join("launch-receipt.json").is_file(), "{case}");
    assert_eq!(
        evidence("kernel.etl"),
        row["trace"]["kernel.etl"].as_str().unwrap().as_bytes(),
        "{case}"
    );
    match case {
        "pass" => {
            assert!(result.is_ok(), "{result:?}");
            assert!(action("ci-export") && action("render"));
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
}

macro_rules! replay {
    ($($test:ident: $case:literal),+ $(,)?) => {
        $(#[test] fn $test() { managed_exchange($case); })+
    };
}

replay!(
    managed_verified_export: "pass",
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
