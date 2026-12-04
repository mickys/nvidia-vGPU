use super::*;
use std::collections::BTreeMap;

const JOB: &str = "child-20261204T000000Z-00000001";

#[derive(Default)]
struct Fake {
    connected: bool,
    opens: usize,
    boot: u8,
    failed_exit: bool,
    lost: bool,
    no_console: bool,
    files: BTreeMap<String, Vec<u8>>,
    evidence: Vec<String>,
    installed: bool,
}

fn refused(code: ErrorCode) -> Response {
    Ok(Err(Refusal {
        code,
        message: "fixture".into(),
        detail: Value::Null,
    }))
}

impl Runner for Fake {
    fn open(&mut self) -> io::Result<Hello> {
        assert!(!self.connected);
        self.connected = true;
        self.opens += 1;
        Ok(Hello {
            protocol: 1,
            runner_tool_id: "fixture".into(),
            runner_sha256: "1".repeat(64),
            windows_build: "26100.123".into(),
            boot_id: self.boot.to_string(),
            session_ids: crate::runner_session::SessionIds {
                console: (!self.no_console).then_some(1),
            },
            work_volume: WorkVolume::W,
        })
    }

    fn close(&mut self) {
        self.connected = false;
    }

    fn call(&mut self, call: Call, upload: Option<&[u8]>) -> Response {
        assert!(self.connected);
        let mut reply = Reply {
            result: Value::Null,
            stdout: vec![],
            stderr: vec![],
            payload: vec![],
        };
        let args = call.args;
        match call.op {
            "adapters" if self.lost => return Err(io::Error::new(io::ErrorKind::UnexpectedEof, "runner lost")),
            "adapters" => reply.result = json!({"adapters":[{"vendor_id":"10DE","luid":"0:42"}],"unmatched_luids":[]}),
            "registry_get" => {
                reply.result = json!({"values":[{"name":"CurrentBuild","value":"26100"},{"name":"UBR","value":123}]})
            }
            "desktop" => reply.result = json!({"ready":!self.no_console,"user":"tester"}),
            "dumps" => reply.result = json!({"dumps":[]}),
            "power" => reply.result = json!({"accepted":true}),
            "eventlog" => {
                assert_eq!(args["channel"], "System");
                reply.result = json!({"format":"evtx"});
                reply.payload = b"ElfFile\0".to_vec();
            }
            "screenshot" if self.no_console => return refused(ErrorCode::NoInteractiveSession),
            "screenshot" => {
                crate::png::write_bgrx(&mut reply.payload, 1, 1, &[0; 4])?;
                reply.result = json!({"width":1,"height":1});
            }
            "cleanup" => {
                self.files.clear();
                reply.result = json!({"removed":[]});
            }
            "put" => {
                let bytes = upload.expect("put upload");
                if args["sha256"] != crate::sha256(bytes)? {
                    return refused(ErrorCode::DigestMismatch);
                }
                self.files
                    .insert(args["guest_path"].as_str().unwrap().into(), bytes.to_vec());
            }
            "get" => {
                let path = args["guest_path"].as_str().unwrap();
                if path.ends_with("SAM") {
                    return refused(ErrorCode::AccessDenied);
                }
                if path.ends_with("tasklist.csv") {
                    assert_eq!(self.opens, 2);
                    reply.payload = format!("{}\r\n", super::super::EMPTY_TASKLIST).into_bytes();
                } else {
                    let Some(bytes) = self.files.get(path) else {
                        return refused(ErrorCode::NotFound);
                    };
                    if args["max_bytes"].as_u64().unwrap() < bytes.len() as u64 {
                        return refused(ErrorCode::TooLarge);
                    }
                    reply.payload = bytes.clone();
                }
            }
            "hash" => {
                let path = args["guest_paths"][0].as_str().unwrap();
                let bytes = &self.files[path];
                reply.result =
                    json!({"files":[{"path":path,"bytes":bytes.len(),"sha256":crate::sha256(bytes.as_slice())?}]});
            }
            "exec" => {
                let cmd = args["args"].as_array().unwrap();
                let path = args["path"].as_str().unwrap();
                let interactive = args["session"] == "interactive";
                let mut exit = 0u32;
                if interactive && self.no_console {
                    return refused(ErrorCode::NoInteractiveSession);
                }
                if path.ends_with("whoami.exe") {
                    reply.stdout = if interactive {
                        b"vm\\tester\r\n".to_vec()
                    } else {
                        b"nt authority\\system\r\n".to_vec()
                    };
                } else if path.ends_with("schtasks.exe") {
                    assert!(!cmd.contains(&json!("/tr")));
                } else if path.ends_with("findstr.exe") {
                    let bytes = upload.unwrap();
                    assert_eq!(bytes.len(), 3 * 1024 * 1024);
                    assert!(bytes.as_chunks::<1024>().0.iter().all(|line| line.ends_with(b"\r\n")));
                    if args["stdin"]["sha256"] != crate::sha256(bytes)? {
                        return refused(ErrorCode::DigestMismatch);
                    }
                    reply.stdout = bytes.to_vec();
                } else if path.ends_with("ping.exe") {
                    assert_eq!(call.timeout_ms, 3000);
                    return refused(ErrorCode::Timeout);
                } else if path.ends_with("tasklist.exe") {
                    reply.stdout = format!("{}\r\n", super::super::EMPTY_TASKLIST).into_bytes();
                } else if interactive {
                    return Err(io::Error::new(io::ErrorKind::UnexpectedEof, "service crashed"));
                } else if cmd.get(1) == Some(&json!("exit")) {
                    exit = if cmd[2] == "3" {
                        if self.failed_exit { 0 } else { 3 }
                    } else {
                        3221225477
                    };
                } else if cmd.get(1) == Some(&json!("echo %Rounds_Check%")) {
                    reply.stdout = args["env"]["ROUNDS_CHECK"].as_str().unwrap().as_bytes().to_vec();
                } else {
                    assert_eq!(cmd, &["/c", "echo out& echo err 1>&2"]);
                    reply.stdout = b"out\r\n".to_vec();
                    reply.stderr = b"err \r\n".to_vec();
                }
                reply.result = json!({"exit_code":exit});
            }
            _ => panic!("unexpected operation {}", call.op),
        }
        Ok(Ok(reply))
    }

    fn cold_start(&mut self) -> io::Result<()> {
        assert!(!self.connected);
        self.boot += 1;
        Ok(())
    }

    fn install(&mut self) -> io::Result<Result<(), String>> {
        assert!(self.connected);
        self.installed = true;
        Ok(Ok(()))
    }

    fn evidence(&mut self, name: &str, _: &[u8]) -> io::Result<()> {
        self.evidence.push(name.into());
        Ok(())
    }
}

fn check(fake: &mut Fake) -> (Status, Report) {
    run(fake, JOB, &"1".repeat(64), "26100.123", true, true)
}

#[test]
fn all_runner_check_cases_pass() {
    let mut fake = Fake::default();
    let (status, report) = check(&mut fake);
    assert_eq!(status.exit_code(), 0, "{}", json!(report));
    assert_eq!(
        report.cases.iter().map(|case| case.name).collect::<Vec<_>>(),
        [
            "hello",
            "adapters",
            "registry",
            "exec-system",
            "exec-interactive",
            "exec-service-kill",
            "exec-exit",
            "exec-env",
            "exec-streams",
            "exec-stdin",
            "exec-timeout",
            "put-get-hash",
            "paths",
            "eventlog",
            "desktop",
            "screenshot",
            "dumps",
            "cycle",
            "install",
            "cleanup"
        ]
    );
    assert!(report.cases.iter().all(|case| case.status == "pass"));
    assert_eq!(fake.opens, 3);
    assert_eq!(fake.boot, 1);
    assert!(fake.installed && !fake.connected && fake.files.is_empty());
    assert_eq!(
        fake.evidence,
        ["task.xml", "tasklist.csv", "eventlog/System.evtx", "screenshot.png"]
    );
}

#[test]
fn runner_check_case_failure_exits_one_and_keeps_checking() {
    let mut fake = Fake {
        failed_exit: true,
        ..Fake::default()
    };
    let (status, report) = check(&mut fake);
    assert_eq!(status.exit_code(), 1);
    let failed = report
        .cases
        .iter()
        .filter(|case| case.status == "fail")
        .collect::<Vec<_>>();
    assert_eq!(failed.len(), 1);
    assert_eq!(failed[0].name, "exec-exit");
    assert_eq!(failed[0].detail.as_deref(), Some("expected exit 3"));
    assert_eq!(report.cases.last().unwrap().name, "cleanup");
}

#[test]
fn runner_check_lost_or_mismatched_hello_exits_four() {
    let (status, report) = check(&mut Fake {
        lost: true,
        ..Fake::default()
    });
    assert_eq!(status.exit_code(), 4);
    assert_eq!(report.cases.len(), 2);
    assert_eq!(report.cases[1].name, "adapters");

    let (status, report) = run(&mut Fake::default(), JOB, &"2".repeat(64), "26100.123", false, false);
    assert_eq!(status.exit_code(), 4);
    assert_eq!(report.cases.len(), 1);
    assert_eq!(report.cases[0].name, "hello");
}

#[test]
fn runner_check_without_console_requires_refusals() {
    let (status, report) = check(&mut Fake {
        no_console: true,
        ..Fake::default()
    });
    assert_eq!(status.exit_code(), 0, "{}", json!(report));
    assert_eq!(
        report
            .cases
            .iter()
            .filter(|case| case.status == "skipped")
            .map(|case| case.name)
            .collect::<Vec<_>>(),
        ["exec-interactive", "exec-service-kill", "screenshot"]
    );
}
