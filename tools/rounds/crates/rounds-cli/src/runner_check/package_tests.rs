use super::*;
use rounds_core::runner_client::send_stream;
use rounds_core::runner_session::{ErrorCode, refusal, response};
use rounds_core::runner_wire::Frame;
use std::collections::BTreeMap;
use std::io::Cursor;

const JOB: &str = "child-20261204T000000Z-00000001";
const BUILD: &str = "26100.123";
const SYS: &str = r"C:\Windows\System32\drivers\fixture.sys";
const UMD: &str = r"C:\Windows\System32\fixture.dll";

const NATIVE_DRIVER_VER: &str = "12/06/2026,2026.12.6.20000";
const NATIVE_PNPUTIL: &str = include_str!("../../../../tests/fixtures/fu542/pnputil.txt");

thread_local! {
    // Every request op the fake runner receives on this test thread.
    static WIRE_OPS: std::cell::RefCell<Vec<String>> = Default::default();
    static PACKAGE_BOOT: Cell<char> = const { Cell::new('b') };
    static PACKAGE_PROVIDER: Cell<bool> = const { Cell::new(false) };
    static RINGLOG_BOOT: Cell<Option<char>> = const { Cell::new(None) };
    static INSTALLER_EXIT: Cell<u8> = const { Cell::new(0) };
}

fn fixture_restart(_: &State, _: &str, _: &str, args: &[&str], _: Duration) -> io::Result<HostReply> {
    let step = match args {
        ["child", "stop", "c04", "--require-clean"] => "host-stop",
        ["child", "start", "c04"] => {
            PACKAGE_BOOT.set('c');
            "host-start"
        }
        _ => panic!("unexpected host command {args:?}"),
    };
    WIRE_OPS.with(|ops| ops.borrow_mut().push(step.into()));
    Ok(HostReply {
        exit: 0,
        data: json!({}),
        error: None,
        refused_reason: None,
    })
}

#[derive(Clone, Copy)]
enum RestartFailure {
    Refused,
    Cancelled,
    MissingFingerprint,
    ForeignChange,
}

thread_local! {
    static RESTART_FAILURE: Cell<RestartFailure> = const { Cell::new(RestartFailure::Refused) };
}

fn failing_restart(state: &State, slot: &str, since: &str, args: &[&str], timeout: Duration) -> io::Result<HostReply> {
    let mut reply = fixture_restart(state, slot, since, args, timeout)?;
    if args[1] == "stop" {
        if matches!(RESTART_FAILURE.get(), RestartFailure::Cancelled) {
            state.write(format!("jobs/{JOB}/cancel"), b"")?;
        }
        return Ok(reply);
    }

    match RESTART_FAILURE.get() {
        RestartFailure::Refused => {
            reply.exit = 2;
            reply.refused_reason = Some("start refused".into());
        }
        RestartFailure::Cancelled => panic!("a cancelled start must not reach the host"),
        RestartFailure::MissingFingerprint => {}
        RestartFailure::ForeignChange => {
            reply.exit = 2;
            reply.refused_reason = Some("foreign-change".into());
            reply.data = json!({"foreign_change": {"expected": "stopped", "observed": "foreign"}});
        }
    }
    queue::child_step_fingerprint(Some("stopped"), &reply)?;
    Ok(reply)
}

#[derive(Default)]
struct Fixture<const EOF: bool> {
    request: Value,
    upload: Vec<u8>,
    reply: Cursor<Vec<u8>>,
    files: BTreeMap<String, Vec<u8>>,
    bad_put_receipt: bool,
    desktop_polls: Option<usize>,
    boot: Option<char>,
}

impl<const EOF: bool> Fixture<EOF> {
    fn connect(_: &str, tool: &str, _: Rc<Cell<Instant>>, _: &Path) -> io::Result<Client<Self>> {
        Client::connect(
            Self {
                boot: Some(PACKAGE_BOOT.get()),
                ..Self::default()
            },
            tool,
            |_| Ok(()),
        )
    }

    fn connect_bad_receipt(_: &str, tool: &str, _: Rc<Cell<Instant>>, _: &Path) -> io::Result<Client<Self>> {
        Client::connect(
            Self {
                bad_put_receipt: true,
                ..Self::default()
            },
            tool,
            |_| Ok(()),
        )
    }

    fn send(&mut self, stream: u8, data: &[u8]) -> Value {
        let id = self.request["id"].as_u64().unwrap();
        let data = send_stream(self.reply.get_mut(), id, stream, data).unwrap();
        json!({"bytes":data.bytes(), "sha256":data.digest()})
    }

    fn exec(&mut self) -> Result<Value, ErrorCode> {
        let args = &self.request["args"];
        let interactive = args["session"] == "interactive";
        let path = args["path"].as_str().unwrap();
        let argv = args["args"].as_array().unwrap();
        if interactive
            && !self
                .desktop_polls
                .is_some_and(|polls| polls >= 2 && path.ends_with("whoami.exe"))
        {
            return Err(ErrorCode::NoInteractiveSession);
        }
        let (exit, stdout, stderr): (u32, &[u8], &[u8]) = if interactive {
            (0, b"vm\\micky\r\n", b"")
        } else if path.ends_with("whoami.exe") {
            (0, b"nt authority\\system\r\n", b"")
        } else if path.ends_with("schtasks.exe") {
            return Err(ErrorCode::Io);
        } else if path.ends_with("findstr.exe") {
            if args["stdin"]["sha256"] != rounds_core::sha256(self.upload.as_slice()).unwrap() {
                return Err(ErrorCode::DigestMismatch);
            }
            (0, &self.upload, b"")
        } else if path.ends_with("ping.exe") {
            return Err(ErrorCode::Timeout);
        } else if path.ends_with("tasklist.exe") {
            (
                0,
                b"INFO: No tasks are running which match the specified criteria.\r\n",
                b"",
            )
        } else if argv[1] == "exit" {
            (if argv[2] == "3" { 3 } else { 3221225477 }, b"", b"")
        } else if argv[1] == "echo %Rounds_Check%" {
            (0, JOB.as_bytes(), b"")
        } else {
            assert_eq!(argv, &["/c", "echo out& echo err 1>&2"]);
            (0, b"out\r\n", b"err \r\n")
        };
        let stdout = stdout.to_vec();
        let stdout = self.send(1, &stdout);
        let stderr = self.send(2, stderr);
        Ok(json!({
            "exit_code":exit, "stdout_bytes":stdout["bytes"], "stdout_sha256":stdout["sha256"],
            "stderr_bytes":stderr["bytes"], "stderr_sha256":stderr["sha256"]
        }))
    }

    fn reply(&mut self) -> Result<Value, ErrorCode> {
        let args = &self.request["args"];
        WIRE_OPS.with(|ops| ops.borrow_mut().push(self.request["op"].as_str().unwrap().into()));
        Ok(match self.request["op"].as_str().unwrap() {
            "hello" => json!({
                "protocol":1, "runner_tool_id":"fixture", "runner_sha256":"a".repeat(64),
                "windows_build":BUILD, "boot_id":self.boot.unwrap_or('b').to_string().repeat(32), "session_ids":{"console":null},
                "work_volume":"W"
            }),
            "adapters" => {
                json!({"adapters":[{"vendor_id":"10DE","luid":"0:42","instance_id":"fixture","problem_code":0}],"unmatched_luids":[]})
            }
            "registry_get" => json!({"values":[{"name":"CurrentBuild","value":"26100"},{"name":"UBR","value":123}]}),
            "exec" => self.exec()?,
            "put" => {
                let digest = rounds_core::sha256(self.upload.as_slice()).unwrap();
                if args["sha256"] != digest {
                    return Err(ErrorCode::DigestMismatch);
                }
                let bytes = std::mem::take(&mut self.upload);
                let length = bytes.len();
                self.files.insert(args["guest_path"].as_str().unwrap().into(), bytes);
                let digest = if self.bad_put_receipt { "0".repeat(64) } else { digest };
                json!({"bytes":length, "sha256":digest})
            }
            "get" => {
                let path = args["guest_path"].as_str().unwrap();
                if path.ends_with("SAM") {
                    return Err(ErrorCode::AccessDenied);
                }
                let bytes = self.files.get(path).ok_or(ErrorCode::NotFound)?;
                if bytes.len() as u64 > args["max_bytes"].as_u64().unwrap() {
                    return Err(ErrorCode::TooLarge);
                }
                self.send(0, &bytes.clone())
            }
            "hash" => {
                let files: Vec<_> = args["guest_paths"]
                    .as_array()
                    .unwrap()
                    .iter()
                    .map(|path| {
                        let path = path.as_str().unwrap();
                        let bytes = match path {
                            SYS => b"sys",
                            UMD => b"umd",
                            _ => self.files[path].as_slice(),
                        };
                        json!({"path":path,"bytes":bytes.len(),"sha256":rounds_core::sha256(bytes).unwrap()})
                    })
                    .collect();
                json!({"files":files})
            }
            "eventlog" => {
                let mut result = self.send(0, b"ElfFile\0");
                result["format"] = json!("evtx");
                result
            }
            "desktop" => match &mut self.desktop_polls {
                Some(polls) => {
                    *polls += 1;
                    if *polls >= 2 {
                        json!({"ready":true, "console_session":1, "user":"micky"})
                    } else {
                        json!({"ready":false, "console_session":1, "user":null})
                    }
                }
                None => json!({"ready":false}),
            },
            "screenshot" => return Err(ErrorCode::NoInteractiveSession),
            "dumps" => {
                let path = r"W:\rounds\fixture.dmp";
                let bytes = b"fixture dump".to_vec();
                let size = bytes.len();
                self.files.insert(path.into(), bytes);
                json!({"dumps":[{"guest_path":path,"bytes":size,"mtime_utc":"9999-12-31T23:59:59Z"}]})
            }
            "install" => {
                let native = self
                    .files
                    .iter()
                    .any(|(path, bytes)| path.ends_with("DRIVER-VER") && bytes == NATIVE_DRIVER_VER.as_bytes());
                let published = if native {
                    // Match the version token the same way as the runner baked into b0015.
                    let field = |name| {
                        NATIVE_PNPUTIL.lines().find_map(|line| {
                            let (key, value) = line.split_once(':')?;
                            (key.trim() == name).then_some(value.trim())
                        })
                    };
                    (field("Driver Version").unwrap().split_whitespace().last() == args["driver_ver"].as_str())
                        .then(|| field("Published Name").unwrap())
                } else {
                    Some("oem1.inf")
                };
                PACKAGE_PROVIDER.set(self.files.keys().any(|path| path.ends_with("osvgpu-ringlog.exe")));
                json!({"installer_exit":INSTALLER_EXIT.get(),"published_name":published})
            }
            "driver_files" => json!({"sys_path":SYS,"umd_paths":[UMD]}),
            "device" => json!({"problem_code":0}),
            "verifier" => json!({}),
            "trace" if args["action"] == "start" => json!({}),
            "trace" => {
                let mut result = self.send(0, b"fixture etl");
                result["format"] = json!("etl");
                result
            }
            "ringlog"
                if PACKAGE_PROVIDER.get() || self.files.keys().any(|path| path.ends_with("osvgpu-ringlog.exe")) =>
            {
                return Err(ErrorCode::ToolFailed);
            }
            "ringlog" => return Err(ErrorCode::NoProvider),
            "power" => json!({"accepted":true}),
            "cleanup" => json!({"removed":[]}),
            op => panic!("unexpected operation {op}"),
        })
    }
}

impl<const EOF: bool> Read for Fixture<EOF> {
    fn read(&mut self, output: &mut [u8]) -> io::Result<usize> {
        self.reply.read(output)
    }
}

impl<const EOF: bool> Write for Fixture<EOF> {
    fn write(&mut self, mut input: &[u8]) -> io::Result<usize> {
        let length = input.len();
        match Frame::read(&mut input)?.unwrap() {
            Frame::Request(request) => {
                self.request = request;
                self.upload.clear();
            }
            Frame::Data { bytes, .. } => self.upload.extend(bytes),
            _ => panic!("expected request or upload"),
        }
        assert!(input.is_empty());
        Ok(length)
    }

    fn flush(&mut self) -> io::Result<()> {
        self.reply = Cursor::default();
        if self.request["op"] == "ringlog" {
            RINGLOG_BOOT.set(Some(self.boot.unwrap_or('b')));
            if EOF {
                return Ok(());
            }
        }
        let id = self.request["id"].as_u64().unwrap();
        let frame = match self.reply() {
            Ok(result) => response(id, result),
            Err(code) => refusal(id, code, "fixture refusal", Value::Null),
        };
        frame.write(self.reply.get_mut())
    }
}

fn fixture_document() -> Document {
    serde_json::from_value(json!({
        "schema":"rounds.result/1", "kind":"child", "job_id":JOB, "created_utc":"",
        "status":"infra", "exit_code":4, "summary":"", "started_utc":"", "finished_utc":"",
        "timings":{"total_ms":0,"steps":[]}, "infra_events":[], "evidence":[], "binding":null, "child":{},
        "tool":{"tool_id":"fixture","commit":"","binary_sha256":"","rust_toolchain":""},
        "caller":{"role":"coordinator","agent":"fixture","card":null}, "request":{},
        "inputs":{"tree":"","commit":null,"base_tree":null,"profile":null,"toolchain":"none"},
        "admission":{"checked_utc":"","cpu_percent":0,"mem_percent":0,"mem_available_gib":0,
            "free_gib":0,"job_dir_gib_max":0,"waited_ms":0,"planned":{"cpus":0,"mem_gib":0},
            "recent_admitted":[],"edi":null}
    }))
    .unwrap()
}

struct Temp(PathBuf);
impl Drop for Temp {
    fn drop(&mut self) {
        fs::remove_dir_all(&self.0).unwrap();
    }
}

fn fixture_state(name: &str) -> (State, Temp) {
    let root = std::env::temp_dir().join(format!("rounds-{name}-{}", std::process::id()));
    fs::create_dir(&root).unwrap();
    let temp = Temp(root.clone());
    fs::create_dir_all(root.join("src/.git")).unwrap();
    fs::create_dir(root.join("tmp")).unwrap();
    (State::open(&root).unwrap(), temp)
}

fn with_package<const EOF: bool, R>(
    layout: &str,
    edit: impl FnOnce(&Path, &mut Vec<Value>),
    check: impl FnOnce(&mut Session<'_, '_, Fixture<EOF>>) -> R,
) -> R {
    use std::sync::atomic::{AtomicUsize, Ordering};
    static NEXT: AtomicUsize = AtomicUsize::new(0);
    WIRE_OPS.with(|ops| ops.borrow_mut().clear());
    PACKAGE_BOOT.set('b');
    PACKAGE_PROVIDER.set(false);
    RINGLOG_BOOT.set(None);
    INSTALLER_EXIT.set(0);
    let (state, _temp) = fixture_state(&format!("package-check-{}", NEXT.fetch_add(1, Ordering::Relaxed)));
    let key = "a".repeat(64);
    let artifact = PathBuf::from("artifacts").join(&key);
    let mut files = Vec::new();
    let media = media_recording();
    for (name, value) in media[layout]["files"].as_object().unwrap() {
        // The artifact manifest takes the place of the legacy SHA256SUMS receipt.
        if name != "SHA256SUMS" {
            files.push(artifact_file(
                &state,
                &artifact,
                name,
                "other",
                value.as_str().unwrap().as_bytes(),
            ));
        }
    }
    for (name, role, bytes) in [
        ("DRIVER-VER", "metadata", b"fixture".as_slice()),
        ("fixture.sys", "sys", b"sys"),
        ("fixture.dll", "umd", b"umd"),
    ] {
        files.push(artifact_file(&state, &artifact, name, role, bytes));
    }
    edit(&state.path(&artifact).unwrap(), &mut files);
    state
        .json(artifact.join("manifest.json"), &json!({"key":key,"files":files}))
        .unwrap();
    let document = fixture_document();
    let mut job = state.scheduler().unwrap().create_admitted(document).unwrap();
    let mut session = Session {
        slot: "c04",
        tool: "fixture".into(),
        id: JOB.into(),
        state: &state,
        job: &mut job,
        client: None,
        connect: Fixture::<EOF>::connect,
        restart_request: fixture_restart,
        package: Some(&key),
        console_wait: None,
        deadline: Rc::new(Cell::new(Instant::now() + Duration::from_secs(30))),
        foreign_change: Default::default(),
        restart_outcome: Default::default(),
    };
    check(&mut session)
}

fn media_recording() -> Value {
    serde_json::from_str(include_str!("../../../../tests/fixtures/pt39-delivery/media.json")).unwrap()
}

fn artifact_file(state: &State, artifact: &Path, name: &str, role: &str, bytes: &[u8]) -> Value {
    let path = format!("package/{name}");
    state.write(artifact.join(&path), bytes).unwrap();
    json!({"path":path,"role":role,"bytes":bytes.len(),"sha256":rounds_core::sha256(bytes).unwrap()})
}

fn package_check<const EOF: bool>(interrupt: bool) -> (Status, Value, Vec<InfraEvent>) {
    with_package::<EOF, _>(
        "flat",
        |root, files| {
            let bytes = b"provider".as_slice();
            let path = "package/osvgpu-ringlog.exe";
            fs::write(root.join(path), bytes).unwrap();
            files.push(
                json!({"path":path,"role":"tool","bytes":bytes.len(),"sha256":rounds_core::sha256(bytes).unwrap()}),
            );
        },
        |session| {
            if interrupt {
                session
                    .state
                    .json(
                        format!("jobs/{JOB}/xid.json"),
                        &json!({
                            "reason":"xid", "slot":"c04", "xid":31, "pid":null, "mdev":null,
                            "journal":{"path":"evidence/host/journal.txt","sha256":"", "bytes":0, "kind":"journal"}
                        }),
                    )
                    .unwrap();
            }
            let (status, report) = suite::run(session, JOB, &"a".repeat(64), BUILD, false, true);
            if interrupt {
                assert!(
                    session.client.is_none(),
                    "test expects the interrupted suite to close its session"
                );
                assert!(session.job.host_interruption_requested().unwrap());
                let reconnect = WIRE_OPS.with(|ops| ops.borrow().len());
                session.capture_interruption();
                for path in ["eventlog/System.evtx", "dump-0.dmp"] {
                    let path = format!("evidence/guest/{path}");
                    assert!(
                        session.job.result_mut().evidence.iter().any(|entry| entry.path == path),
                        "{path}: {:?}",
                        session
                            .job
                            .result_mut()
                            .infra_events
                            .iter()
                            .map(|event| &event.detail)
                            .collect::<Vec<_>>()
                    );
                }
                let log = fs::read_to_string(
                    session
                        .state
                        .path(format!("runs/{JOB}/evidence/guest/runner.jsonl"))
                        .unwrap(),
                )
                .unwrap();
                assert_eq!(log.lines().filter(|line| line.starts_with("{\"hello\"")).count(), 2);
                assert!(
                    WIRE_OPS.with(|ops| ops.borrow()[reconnect..].iter().any(|op| op == "ringlog")),
                    "ring log was not attempted"
                );
            }
            (
                status,
                json!(report),
                std::mem::take(&mut session.job.result_mut().infra_events),
            )
        },
    )
}

fn requests(session: &Session<'_, '_, Fixture<false>>) -> Vec<Value> {
    let path = session
        .state
        .path(session.run_dir().join("evidence/guest/runner.jsonl"))
        .unwrap();
    fs::read_to_string(path)
        .unwrap()
        .lines()
        .filter_map(|line| serde_json::from_str::<Value>(line).unwrap().get("request").cloned())
        .collect()
}

fn check_delivery(layout: &str, edit: impl FnOnce(&Path, &mut Vec<Value>), bad_receipt: bool) -> (String, Vec<Value>) {
    with_package::<false, _>(layout, edit, |session| {
        if bad_receipt {
            session.connect = Fixture::connect_bad_receipt;
        }
        session.open().unwrap();
        let error = session
            .install_package()
            .err()
            .map(|error| error.to_string())
            .unwrap_or_default();
        (error, requests(session))
    })
}

fn assert_no_install(error: &str, expected: &str, calls: &[Value]) {
    assert!(error.contains(expected), "expected {expected:?}, got {error:?}");
    assert!(calls.iter().all(|call| call["op"] == "put"), "{calls:?}");
}

#[test]
fn test_nested_paths_and_received_hashes() {
    let (error, calls) = check_delivery("nested", |_, _| {}, false);
    assert!(error.is_empty(), "{error}");
    let recorded = media_recording();
    for pair in recorded["nested"]["push"].as_array().unwrap() {
        let relative = pair[0].as_str().unwrap();
        let path = format!(r"W:\rounds\media\{JOB}\{}", relative.replace('/', "\\"));
        let put = calls.iter().find(|call| call["args"]["guest_path"] == path).unwrap();
        let bytes = recorded["nested"]["files"][relative].as_str().unwrap().as_bytes();
        assert_eq!(put["op"], "put");
        assert_eq!(put["args"]["sha256"], rounds_core::sha256(bytes).unwrap());
        assert_eq!(put["args"]["bytes"], bytes.len());
    }
}

#[test]
fn test_flat_media_without_manifest() {
    let (error, calls) = check_delivery("flat", |_, _| {}, false);
    assert!(error.is_empty(), "{error}");
    let root = format!(r"W:\rounds\media\{JOB}\");
    let puts: Vec<_> = calls.iter().filter(|call| call["op"] == "put").collect();
    // Four legacy payloads plus three fixture metadata/binding files.
    assert_eq!(puts.len(), 7);
    assert!(puts.iter().all(|call| {
        let relative = call["args"]["guest_path"]
            .as_str()
            .unwrap()
            .strip_prefix(&root)
            .unwrap();
        !relative.contains('\\') && relative != "SHA256SUMS"
    }));
}

#[test]
fn test_received_hash_failure_prevents_install() {
    let (error, calls) = check_delivery("nested", |_, _| {}, true);
    assert_no_install(&error, "runner put length or digest mismatch", &calls);
    // The bad put reply fails protocol validation before the request can be logged.
    assert!(calls.is_empty());
}

#[test]
fn test_install_checks_hashes_first() {
    let (_, calls) = check_delivery("nested", |_, _| {}, false);
    let install = calls.iter().position(|call| call["op"] == "install").unwrap();
    assert_eq!(install, 8);
    assert!(calls[..install].iter().all(|call| call["op"] == "put"));
    assert_eq!(
        calls[install]["args"]["package_guest_dir"],
        format!(r"W:\rounds\media\{JOB}")
    );
}

#[test]
fn test_matched_markers_require_inf_before_transfer() {
    for name in ["osvgpu-wddm.inf", "osvgpu-install-wddm.exe"] {
        let (error, calls) = check_delivery(
            "nested",
            |_, files| {
                files.retain(|entry| entry["path"] != format!("package/{name}"));
            },
            false,
        );
        assert_no_install(&error, &format!("artifact package is missing {name}"), &calls);
        assert!(calls.is_empty());
    }
}

#[test]
fn test_nested_requires_manifest() {
    with_package::<false, _>(
        "nested",
        |_, _| {},
        |session| {
            let key = session.package.unwrap();
            fs::remove_file(session.state.path(format!("artifacts/{key}/manifest.json")).unwrap()).unwrap();
            session.open().unwrap();
            let error = session.install_package().unwrap_err().to_string();
            assert!(error.contains("published artifact has no manifest"), "{error}");
            assert!(requests(session).is_empty());
        },
    );
}

#[test]
fn test_nested_hash_mismatch() {
    let (error, calls) = check_delivery(
        "nested",
        |root, _| {
            fs::write(root.join("package/wow64/umd32.dll"), b"bad").unwrap();
        },
        false,
    );
    assert_no_install(&error, "artifact digest mismatch: wow64/umd32.dll", &calls);
}

#[test]
fn test_flattened_nested_file() {
    let (error, calls) = check_delivery(
        "nested",
        |root, _| {
            fs::rename(root.join("package/wow64/umd32.dll"), root.join("package/umd32.dll")).unwrap();
        },
        false,
    );
    assert_no_install(&error, "No such file or directory", &calls);
}

#[test]
fn test_unlisted_top_level_file() {
    let (_, calls) = check_delivery(
        "nested",
        |root, _| {
            fs::write(root.join("package/extra.dll"), b"extra").unwrap();
        },
        false,
    );
    assert!(calls.iter().any(|call| call["op"] == "install"));
    assert!(!calls.iter().any(|call| {
        call["args"]["guest_path"]
            .as_str()
            .is_some_and(|p| p.ends_with("extra.dll"))
    }));
}

#[test]
fn test_disk_case_collision() {
    let (_, calls) = check_delivery(
        "nested",
        |root, _| {
            fs::write(root.join("package/wow64/UMD32.DLL"), b"extra").unwrap();
        },
        false,
    );
    let paths = calls.iter().filter_map(|call| call["args"]["guest_path"].as_str());
    assert_eq!(
        paths
            .filter(|path| path.to_ascii_lowercase().ends_with(r"wow64\umd32.dll"))
            .count(),
        1
    );
    assert!(calls.iter().any(|call| call["op"] == "install"));
}

#[test]
fn test_manifest_case_collision() {
    let (error, calls) = check_delivery(
        "nested",
        |root, files| {
            fs::write(root.join("package/wow64/UMD32.DLL"), b"x86").unwrap();
            files.push(
                json!({"path":"package/wow64/UMD32.DLL","bytes":3,"sha256":rounds_core::sha256(b"x86".as_slice()).unwrap()}),
            );
        },
        false,
    );
    assert_no_install(&error, "case-insensitive artifact package collision", &calls);
    assert!(calls.is_empty());
}

#[test]
fn test_path_aliases_and_traversal() {
    for name in [
        "../bad",
        "wow64/../bad",
        "/bad",
        r"wow64\bad",
        "bad:ads",
        "bad.",
        "bad ",
        "bad\0",
    ] {
        let (error, calls) = check_delivery(
            "nested",
            |_, files| {
                files.push(json!({"path":format!("package/{name}")}));
            },
            false,
        );
        assert_no_install(&error, "invalid artifact package path", &calls);
        assert!(calls.is_empty(), "{name:?}: {calls:?}");
    }
}

#[test]
fn test_symlink_payload() {
    let (error, calls) = check_delivery(
        "nested",
        |root, _| {
            let path = root.join("package/wow64/umd32.dll");
            fs::remove_file(&path).unwrap();
            std::os::unix::fs::symlink("../osvgpu-wddm.sys", path).unwrap();
        },
        false,
    );
    assert_no_install(&error, "symlink in output path", &calls);
}

#[test]
fn package_install_checks_use_the_fresh_boot() {
    for installer_exit in [0, 3] {
        with_package::<false, _>(
            "flat",
            |_, _| {},
            |session| {
                INSTALLER_EXIT.set(installer_exit);
                session.open().unwrap();
                session.install_package().unwrap();

                WIRE_OPS.with(|ops| {
                    let ops = ops.borrow();
                    let install = ops.iter().position(|op| op == "install").unwrap();
                    assert_eq!(
                        &ops[install..],
                        [
                            "install",
                            "host-stop",
                            "host-start",
                            "hello",
                            "adapters",
                            "driver_files",
                            "hash",
                            "verifier",
                            "trace",
                            "trace",
                            "ringlog"
                        ]
                    );
                });
                assert_eq!(RINGLOG_BOOT.get(), Some('c'));
                let evidence = session.run_dir().join("evidence/guest/install-boot.json");
                let fresh: Value =
                    serde_json::from_slice(&fs::read(session.state.path(evidence).unwrap()).unwrap()).unwrap();
                assert_eq!(fresh["boot_id"], "c".repeat(32));
            },
        );
    }
}

fn check_restart_failure(
    failure: RestartFailure,
    expected_state: &str,
    expected_status: Status,
    expected_kind: &str,
    diagnostic: &str,
) {
    with_package::<false, _>(
        "flat",
        |_, _| {},
        |session| {
            RESTART_FAILURE.set(failure);
            session.restart_request = failing_restart;
            let (verdict, report) = suite::run(session, JOB, &"a".repeat(64), BUILD, false, true);
            let report = json!(report);
            let last = report["cases"].as_array().unwrap().last().unwrap();
            assert_eq!(last["name"], "install", "{report}");
            assert!(last["detail"].as_str().unwrap().contains(diagnostic), "{last}");
            assert_eq!(verdict, Status::Infra);
            let mut after = "running".into();
            let mut host_exit = 0;
            session.restart_outcome.update_child(&mut after, &mut host_exit);
            let result = session.finish_suite(verdict, "runner-lost", &report);
            let (status, _) = session.finish_host_result(result, &mut host_exit);
            assert_eq!(status, expected_status);
            assert_eq!(after, expected_state);
            assert_ne!(host_exit, 0);
            let events = &session.job.result_mut().infra_events;
            let event = events.last().unwrap();
            assert_eq!(event.kind, expected_kind, "{events:?}");
            if expected_status == Status::Infra {
                assert_eq!(event.step, "install");
            }
            WIRE_OPS.with(|ops| {
                let ops = ops.borrow();
                let install = ops.iter().position(|op| op == "install").unwrap();
                let expected = if matches!(failure, RestartFailure::Cancelled) {
                    &["install", "host-stop"][..]
                } else {
                    &["install", "host-stop", "host-start"][..]
                };
                assert_eq!(&ops[install..], expected);
            });
        },
    );
}

#[test]
fn refused_install_restart_reports_unknown_and_infra() {
    check_restart_failure(
        RestartFailure::Refused,
        "unknown",
        Status::Infra,
        "host-command-failed",
        "start refused",
    );
}

#[test]
fn cancelled_install_restart_reports_shut_off_and_infra() {
    check_restart_failure(
        RestartFailure::Cancelled,
        "shut off",
        Status::Infra,
        "host-command-failed",
        "child start interrupted",
    );
}

#[test]
fn install_restart_missing_fingerprint_stops_at_install() {
    check_restart_failure(
        RestartFailure::MissingFingerprint,
        "unknown",
        Status::Infra,
        "host-command-failed",
        "missing post-step Edi fingerprint",
    );
}

#[test]
fn install_restart_foreign_change_quarantines() {
    check_restart_failure(
        RestartFailure::ForeignChange,
        "unknown",
        Status::Quarantined,
        "foreign-change",
        "foreign-change",
    );
}

#[test]
fn runner_check_without_package_leaves_the_guest_boot_unchanged() {
    with_package::<false, _>(
        "flat",
        |_, _| {},
        |session| {
            let (status, report) = suite::run(session, JOB, &"a".repeat(64), BUILD, false, false);
            assert_eq!(status, Status::Pass, "{}", json!(report));
            let report = json!(report);
            assert_eq!(report["hello"]["boot_id"], "b".repeat(32));
            let cases = report["cases"].as_array().unwrap();
            assert_eq!(cases.last().unwrap()["name"], "cleanup");
            assert!(
                !cases
                    .iter()
                    .any(|case| case["name"] == "install" || case["name"] == "cycle")
            );
            WIRE_OPS.with(|ops| {
                assert!(
                    !ops.borrow()
                        .iter()
                        .any(|op| matches!(op.as_str(), "power" | "host-stop" | "host-start" | "install"))
                );
            });
        },
    );
}

#[test]
fn ringlog_eof_stops_runner_check_at_install() {
    let (status, report, events) = package_check::<true>(false);
    assert_eq!(status, Status::Infra, "{report}");
    let cases = report["cases"].as_array().unwrap();
    let install = cases.last().unwrap();
    assert_eq!(install["name"], "install", "{report}");
    assert_eq!(install["status"], "fail");
    assert_eq!(install["detail"], "ringlog: runner response missing");
    assert!(!cases.iter().any(|case| case["name"] == "cleanup"));
    assert_eq!(events.len(), 1);
    assert_eq!(events[0].kind, "runner-lost");
}

#[test]
fn ringlog_refusal_fails_install_and_runs_cleanup() {
    let (status, report, events) = package_check::<false>(false);
    assert_eq!(status, Status::Fail, "{report}");
    let cases = report["cases"].as_array().unwrap();
    assert_eq!(cases.last().unwrap()["name"], "cleanup", "{report}");
    assert_eq!(cases.last().unwrap()["status"], "pass");
    let install = cases.iter().find(|case| case["name"] == "install").unwrap();
    assert_eq!(install["status"], "fail");
    assert_eq!(events.len(), 1);
    assert_eq!(events[0].detail["code"], "tool-failed");
}

#[test]
fn test_trial_receipt_uses_selected_package() {
    let receipt: Value =
        serde_json::from_str(include_str!("../../../../tests/fixtures/pt39-delivery/receipt.json")).unwrap();
    let version = receipt["DRIVER-VER"].as_str().unwrap();
    let argv = receipt["osvgpu-wddm/VULKAN-ICD-ARGV"].as_str().unwrap();
    let (error, calls) = check_delivery(
        "flat",
        |root, files| {
            let stale = root.with_file_name("b".repeat(64));
            fs::create_dir_all(stale.join("package")).unwrap();
            fs::write(
                stale.join("package/DRIVER-VER"),
                receipt["wddm/osvgpu-wddm.inf"]
                    .as_str()
                    .unwrap()
                    .trim_start_matches("DriverVer="),
            )
            .unwrap();
            fs::write(stale.join("manifest.json"), b"{}").unwrap();
            files.retain(|file| file["path"] != "package/DRIVER-VER");
            for (name, data) in [("DRIVER-VER", version), ("VULKAN-ICD-ARGV", argv)] {
                let path = format!("package/{name}");
                fs::write(root.join(&path), data).unwrap();
                files.push(
                    json!({"path":path,"bytes":data.len(),"sha256":rounds_core::sha256(data.as_bytes()).unwrap()}),
                );
            }
        },
        false,
    );
    assert!(error.is_empty(), "{error}");
    let install = calls.iter().find(|call| call["op"] == "install").unwrap();
    assert_eq!(install["args"]["driver_ver"], version.split_once(',').unwrap().1.trim());
    for (name, data) in [("DRIVER-VER", version), ("VULKAN-ICD-ARGV", argv)] {
        let path = format!(r"W:\rounds\media\{JOB}\{name}");
        let put = calls.iter().find(|call| call["args"]["guest_path"] == path).unwrap();
        assert_eq!(put["args"]["sha256"], rounds_core::sha256(data.as_bytes()).unwrap());
        assert_eq!(put["args"]["bytes"], data.len());
    }
}

#[test]
fn interrupted_runner_check_reopens_and_captures_guest_evidence() {
    // package_check asserts that the ring-log request reached the fake runner after the reconnect.
    let (status, report, _) = package_check::<false>(true);
    assert_eq!(status, Status::Infra, "{report}");
}

#[test]
fn cold_cycle_checks_pending_xid_before_power() {
    let (state, _temp) = fixture_state("cold-cycle-xid");
    use rounds_core::host::xid;
    use std::sync::atomic::{AtomicBool, Ordering};
    struct Feed {
        slots: BTreeMap<String, String>,
        boundary: usize,
        pending: bool,
    }
    impl xid::Feed for Feed {
        fn begin_boundary(&mut self) -> io::Result<()> {
            self.boundary += 1;
            self.pending = self.boundary <= 2;
            Ok(())
        }
        fn boundary_reached(&self) -> bool {
            !self.pending
        }
        fn slots(&self) -> &BTreeMap<String, String> {
            &self.slots
        }
        fn next(&mut self) -> io::Result<Option<xid::Row>> {
            Ok(std::mem::take(&mut self.pending).then(|| xid::Row {
                historical: self.boundary == 1,
                message: if self.boundary == 1 {
                    include_str!("../../../../tests/fixtures/xid/first-manager.txt")
                } else {
                    include_str!("../../../../tests/fixtures/xid/fault.txt")
                }
                .into(),
                timestamp_us: None,
            }))
        }
    }
    struct Local<'a>(&'a State, AtomicBool);
    impl SlotBackend for Local<'_> {
        fn slots(&self) -> &[&str] {
            &["c04"]
        }
        fn supports(&self, kind: &str) -> bool {
            kind == "child"
        }
        fn journal(&self, _: &str) -> io::Result<Option<Box<dyn xid::Feed>>> {
            Ok(Some(Box::new(Feed {
                slots: [("c04".into(), "d09191a1-9f2a-4b1e-aa85-1eb870637d73".into())].into(),
                boundary: 0,
                pending: false,
            })))
        }
        fn run(&self, slot: &str, _: bool, job: &mut Job<'_>) -> io::Result<(Status, String)> {
            let mut session = Session {
                slot,
                job,
                tool: "fixture".into(),
                id: JOB.into(),
                state: self.0,
                client: None,
                connect: Fixture::<false>::connect,
                restart_request: fixture_restart,
                package: None,
                console_wait: None,
                deadline: Rc::new(Cell::new(Instant::now() + Duration::from_secs(30))),
                foreign_change: Default::default(),
                restart_outcome: Default::default(),
            };
            session.open()?;
            // This is the Runner::call path used by suite::cold_cycle.
            let reply = session.call_ok("power", json!({"action":"shutdown"}), 30_000, None);
            if let Ok(reply) = reply {
                self.1.store(reply.result["accepted"] == true, Ordering::Release);
            }
            session.job.catch_up_host_journal()?;
            if session.job.host_interruption_requested()? {
                session.capture_interruption();
            }
            session.index_log("evidence/guest/runner-events.jsonl")?;
            session.index_log("evidence/guest/runner.jsonl")?;
            session.job.result_mut().block.insert(
                "child".into(),
                json!({
                    "slot":slot, "action":"runner-check", "domain_state_before":"running",
                    "domain_state_after":"running", "attempts":0, "host_exit":0,
                    "runner_check":{"cases":[],"hello":{}}
                }),
            );
            Ok((Status::Infra, "cold-cycle replay".into()))
        }
    }
    state.json("state/custody.json", &json!({})).unwrap();
    let mut spec = Pending::from(&fixture_document());
    spec.request = json!({"slot":"c04","action":"runner-check"});
    let backend = Local(&state, AtomicBool::new(false));
    let result = queue::run_local_with(
        &state,
        &backend,
        spec,
        None,
        || {
            Ok((
                state.scheduler()?,
                Some(rounds_core::job::Measurement {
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
    assert!(
        !backend.1.load(Ordering::Acquire),
        "shutdown reached guest before the pending Xid was drained"
    );
    assert_eq!(result.status, Status::Quarantined);
    for path in ["eventlog/System.evtx", "dump-0.dmp"] {
        assert!(
            result
                .evidence
                .iter()
                .any(|entry| entry.path == format!("evidence/guest/{path}"))
        );
    }
}

#[cfg(target_os = "linux")]
#[test]
fn documented_host_stop_veto_reaches_scheduler_guest_capture() {
    use crate::host::wire_tests::{HostFixture, stop_veto};

    struct Backend<'a> {
        state: &'a State,
        host: HostFixture,
    }

    impl SlotBackend for Backend<'_> {
        fn slots(&self) -> &[&str] {
            &["c04"]
        }
        fn supports(&self, kind: &str) -> bool {
            kind == "child"
        }

        fn run(&self, slot: &str, _: bool, job: &mut Job<'_>) -> io::Result<(Status, String)> {
            job.record_stop_fault(stop_veto(&self.host)?)?;
            capture_stop_veto_with(self.state, slot, job, Fixture::<false>::connect)?;
            job.result_mut().block.insert(
                "child".into(),
                json!({
                    "slot":slot, "action":"runner-check", "domain_state_before":"running",
                    "domain_state_after":"running", "attempts":0, "host_exit":2,
                    "runner_check":{"cases":[],"hello":{}}
                }),
            );
            Ok((Status::Infra, "host stop veto replay".into()))
        }
    }

    let (state, _temp) = fixture_state("host-stop-veto");
    state.json("state/custody.json", &json!({})).unwrap();
    let mut spec = Pending::from(&fixture_document());
    spec.request = json!({"slot":"c04","action":"runner-check"});
    let backend = Backend {
        state: &state,
        host: HostFixture::new(),
    };
    let result = queue::run_local_with(
        &state,
        &backend,
        spec,
        None,
        || {
            Ok((
                state.scheduler()?,
                Some(rounds_core::job::Measurement {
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
    assert_eq!(result.status, Status::Quarantined, "{}", result.summary);
    for path in [
        "evidence/guest/eventlog/System.evtx",
        "evidence/guest/dump-0.dmp",
        "evidence/host/journal.txt",
    ] {
        assert!(result.evidence.iter().any(|entry| entry.path == path), "{path}");
    }
}

#[test]
fn native_driver_ver_matches_pnputil_published_inf() {
    let (error, calls) = check_delivery(
        "flat",
        |root, files| {
            let path = "package/DRIVER-VER";
            fs::write(root.join(path), NATIVE_DRIVER_VER).unwrap();
            let entry = files.iter_mut().find(|file| file["path"] == path).unwrap();
            entry["bytes"] = json!(NATIVE_DRIVER_VER.len());
            entry["sha256"] = json!(rounds_core::sha256(NATIVE_DRIVER_VER.as_bytes()).unwrap());
        },
        false,
    );
    assert!(error.is_empty(), "{error}");
    let install = calls.iter().find(|call| call["op"] == "install").unwrap();
    assert_eq!(install["args"]["driver_ver"], "2026.12.6.20000");
}

#[test]
fn runner_check_retries_a_firmware_shutdown() {
    use rounds_core::base::build::HostReply;
    with_package::<false, _>(
        "flat",
        |_, _| {},
        |session| {
            let (status, _) = session.start_with(&mut |args, _| {
            let (exit, data) = match args {
                ["child", "start", "c04", "--job", JOB, "--attempt", "1"] => (3, json!({
                    "start":{"cleanup":"tpm-stopped","reason":"shut off (shutdown)","settled_state":"shut off"}
                })),
                ["get", path] if path.contains("/start-1/") => (0, json!({
                    "contents":"firmware shutdown","sha256":rounds_core::sha256(b"firmware shutdown".as_slice()).unwrap()
                })),
                ["child", "start", "c04", "--job", JOB, "--attempt", "2"] => (0, Value::Null),
                _ => panic!("unexpected host call {args:?}"),
            };
            Ok(HostReply { exit, data, error: None, refused_reason: None })
        }).unwrap();
            assert_eq!(status, Status::Pass);
            let document = session.job.result_mut();
            assert_eq!(document.block["child"]["attempts"], 2);
            assert!(document.infra_events.iter().any(|event| event.kind == "boot-retry"));
        },
    );
}

#[test]
fn runner_check_error_summary_preserves_full_event() {
    with_package::<false, _>(
        "flat",
        |_, _| {},
        |session| {
            let message = format!("host failed\r\n{{\n  \"detail\": \"{}\"\n}}", "é".repeat(220));
            let summary = session.host_failure(&io::Error::other(message.clone()));
            assert!(summary.starts_with("host failed  {   \"detail\": \""));
            assert!(!summary.contains(['\r', '\n']));
            assert_eq!(summary.chars().count(), 200);
            let event = session.job.result_mut().infra_events.last().unwrap();
            assert_eq!(event.kind, "host-command-failed");
            assert_eq!(event.detail["message"], message);
        },
    );
}

#[test]
fn cold_runner_check_waits_for_autologon_before_interactive_exec() {
    with_package::<false, _>(
        "flat",
        |_, _| {},
        |session| {
            session.console_wait = Some(Duration::from_secs(5));
            session.connect = |_, tool, _, _| {
                Client::connect(
                    Fixture {
                        desktop_polls: Some(0),
                        ..Fixture::default()
                    },
                    tool,
                    |_| Ok(()),
                )
            };
            let (_, report) = suite::run(session, JOB, &"a".repeat(64), BUILD, false, false);
            let report = serde_json::to_value(report).unwrap();
            let interactive = &report["cases"][4];
            assert_eq!(interactive["name"], "exec-interactive");
            assert_eq!(interactive["status"], "pass", "{interactive}");
        },
    );
}

#[test]
fn cold_runner_check_times_out_before_interactive_exec() {
    with_package::<false, _>(
        "flat",
        |_, _| {},
        |session| {
            session.console_wait = Some(Duration::from_millis(100));
            WIRE_OPS.with(|ops| ops.borrow_mut().clear());
            let (status, report) = suite::run(session, JOB, &"a".repeat(64), BUILD, false, false);
            assert_eq!(status, Status::Infra);
            assert_eq!(report.infra_kind, Some("timeout"));
            let report = serde_json::to_value(report).unwrap();
            assert_eq!(report["cases"].as_array().unwrap().len(), 5);
            assert_eq!(
                report["cases"][4]["detail"],
                "autologon console desktop did not become ready"
            );
            WIRE_OPS.with(|ops| assert_eq!(*ops.borrow(), ["hello", "adapters", "registry_get", "exec", "desktop"]));
        },
    );
}

#[test]
fn native_install_verifies_every_reported_file_including_the_icd_manifest() {
    let capture: Value =
        serde_json::from_str(include_str!("../../../../tests/fixtures/fu546/installed-files.json")).unwrap();
    let driver = &capture["driver_files"];
    let paths = std::iter::once(&driver["sys_path"])
        .chain(driver["umd_paths"].as_array().unwrap())
        .map(|path| path.as_str().unwrap())
        .collect::<Vec<_>>();
    let files = capture["artifact_files"].as_array().unwrap();
    let actual = capture["hash"]["files"].as_array().unwrap();
    verify_installed_hashes(files, &paths, actual).unwrap();

    let icd_path = paths
        .iter()
        .position(|path| path.ends_with("osvgpu-vulkan-x64.json"))
        .unwrap();
    let icd_file = files
        .iter()
        .position(|file| file["path"] == "package/osvgpu-vulkan-x64.json")
        .unwrap();
    assert_eq!(files[icd_file]["role"], "other");

    let mut wrong_hash = actual.clone();
    wrong_hash[icd_path]["sha256"] = json!("0".repeat(64));
    assert!(verify_installed_hashes(files, &paths, &wrong_hash).is_err());

    let mut outside_package = files.clone();
    outside_package[icd_file]["path"] = json!("tests/osvgpu-vulkan-x64.json");
    assert!(verify_installed_hashes(&outside_package, &paths, actual).is_err());

    let mut wrong_name = files.clone();
    wrong_name[icd_file]["path"] = json!("package/unregistered.json");
    assert!(verify_installed_hashes(&wrong_name, &paths, actual).is_err());

    let mut wrong_path = actual.clone();
    wrong_path[icd_path]["path"] = json!(r"C:\unrelated\osvgpu-vulkan-x64.json");
    assert!(verify_installed_hashes(files, &paths, &wrong_path).is_err());
    assert!(verify_installed_hashes(files, &paths, &actual[..actual.len() - 1]).is_err());
}
