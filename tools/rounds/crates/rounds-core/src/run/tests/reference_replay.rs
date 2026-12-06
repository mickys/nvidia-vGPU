use super::*;
use crate::reference_cache;

const ADAPTER: &str = "Microsoft Basic Render Driver";
const PASS_LINE: &str = "PASS: pictures=6 of 6 failures=0";
const PASS: &[u8] = b"PASS: pictures=6 of 6 failures=0\r\nRESULT bgra pictures PASS\r\nEXIT 0\r\n";
const MISSING: &[u8] = b"RESULT bgra pictures PASS\r\nEXIT 0\r\n";
const STDERR: &[u8] = b"reference diagnostics\r\n";
const FILE: &[u8] = b"\x00\xff\x01";

#[derive(Clone, Copy, Eq, PartialEq)]
pub(super) enum ReferenceCase {
    Miss,
    Hit,
    ChangedExe,
    ChangedBuild,
    Nonzero,
    MissingLine,
    WindowsAccessViolation,
    TruncatedStdout,
    TruncatedStderr,
    NoIdentity,
}

impl ReferenceCase {
    pub(super) fn binary_digest(self) -> String {
        if self == Self::ChangedExe {
            crate::sha256(b"changed probe binary".as_slice()).unwrap()
        } else {
            DIGEST.into()
        }
    }

    pub(super) fn ubr(self) -> u32 {
        match self {
            Self::ChangedBuild => 2,
            Self::Nonzero => 3,
            Self::MissingLine => 4,
            _ => 1,
        }
    }

    fn failure(self) -> bool {
        matches!(
            self,
            Self::Nonzero
                | Self::MissingLine
                | Self::WindowsAccessViolation
                | Self::TruncatedStdout
                | Self::TruncatedStderr
        )
    }

    fn stdout(self) -> &'static [u8] {
        if self == Self::MissingLine { MISSING } else { PASS }
    }

    fn exit(self) -> u32 {
        match self {
            Self::Nonzero => 9,
            Self::WindowsAccessViolation => 0xC0000005,
            _ => 0,
        }
    }

    fn expected_key(self) -> String {
        let text = format!(
            "rounds-reference-key v1\ntest-binary {}\nargs [\"--size\",\"4\",\"--reference\",\"warp\"]\n\
             windows-build 10.0.26100.{}\nreference warp\ndevice {ADAPTER}|1414|008c\nsession system\n",
            self.binary_digest(),
            self.ubr()
        );
        crate::sha256(text.as_bytes()).unwrap()
    }

    pub(super) fn replies(self, wire: &mut Vec<u8>, mut id: u64) -> io::Result<u64> {
        let identity = format!("{ADAPTER}\r\n1414:008c\r\n");
        exec_reply(
            wire,
            id,
            identity.as_bytes(),
            b"",
            u32::from(self == Self::NoIdentity),
            (false, false),
        )?;
        id += 1;
        if self != Self::NoIdentity {
            reply(
                wire,
                id,
                json!({"values":[
                    {"name":"CurrentMajorVersionNumber","type":"REG_DWORD","value":10},
                    {"name":"CurrentMinorVersionNumber","type":"REG_DWORD","value":0},
                    {"name":"CurrentBuild","type":"REG_SZ","value":"26100"},
                    {"name":"UBR","type":"REG_DWORD","value":self.ubr()}
                ]}),
            );
            id += 1;
        }
        let digest = crate::sha256(FILE)?;
        if self != Self::Hit {
            exec_reply(wire, id, b"", b"", 0, (false, false))?;
            exec_reply(
                wire,
                id + 1,
                self.stdout(),
                STDERR,
                self.exit(),
                (self == Self::TruncatedStdout, self == Self::TruncatedStderr),
            )?;
            let listing = serde_json::to_vec(&json!([{"components":["images","frame.bin"],"bytes":FILE.len()}]))?;
            exec_reply(wire, id + 2, &listing, b"", 0, (false, false))?;
            send_stream(wire, id + 3, 0, FILE)?;
            reply(wire, id + 3, json!({"bytes":FILE.len(),"sha256":digest}));
            id += 4;
        }
        if !self.failure() {
            exec_reply(wire, id, b"", b"", 0, (false, false))?;
            exec_reply(wire, id + 1, b"", b"", 0, (false, false))?;
            reply(wire, id + 2, json!({"bytes":FILE.len(),"sha256":digest}));
            exec_reply(wire, id + 3, PASS, b"", 0, (false, false))?;
            id += 4;
        }
        Ok(id)
    }

    pub(super) fn check_request(self, request: &Value, job: &str, calls: &Mutex<Vec<String>>) {
        let args = &request["args"];
        let base = format!(r"W:\rounds\tests\{job}\{TEST}");
        let reference_out = format!(r"{base}\out\reference");
        let test_out = format!(r"{base}\out\test");
        let reference_input = format!(r"{base}\reference");
        let op = match request["op"].as_str().unwrap() {
            "exec" => match args["args"][0].as_str().unwrap() {
                "--reference-identity" => {
                    assert_eq!(args["path"], PROBE);
                    assert_eq!(args["args"], json!(["--reference-identity", "warp"]));
                    assert_eq!(args["session"], "system");
                    "identity"
                }
                "--create-output-dir" | "--list-output-files" => {
                    assert_eq!(args["path"], r"C:\ProgramData\rounds\bin\rounds-runner.exe");
                    let path = args["args"][1].as_str().unwrap();
                    if args["args"][0] == "--list-output-files" {
                        assert_eq!(path, reference_out);
                        "list-reference"
                    } else if path == reference_out {
                        "create-reference"
                    } else if path == test_out {
                        "create-test"
                    } else {
                        assert_eq!(path, reference_input);
                        "create-restore"
                    }
                }
                "--size" => {
                    assert_eq!(args["path"], PROBE);
                    assert_eq!(args["session"], "system");
                    if args["args"] == json!(["--size", "4", "--reference", "warp"]) {
                        assert!(self != Self::Hit, "cache hit executed the measured reference");
                        assert_eq!(args["env"], json!({"ROUNDS_OUT_DIR":reference_out}));
                        "measure-reference"
                    } else {
                        assert_eq!(args["args"], json!(["--size", "4"]));
                        assert_eq!(
                            args["env"],
                            json!({"ROUNDS_OUT_DIR":test_out,"ROUNDS_REFERENCE_DIR":reference_input})
                        );
                        "measure-test"
                    }
                }
                other => panic!("unexpected exec {other}"),
            },
            "get" => {
                assert_eq!(
                    *args,
                    json!({"guest_path":format!(r"{reference_out}\images\frame.bin"),"max_bytes":FILE.len()})
                );
                "download"
            }
            "put" => {
                assert_eq!(
                    *args,
                    json!({"guest_path":format!(r"{reference_input}\images\frame.bin"),"bytes":FILE.len(),"sha256":crate::sha256(FILE).unwrap()})
                );
                "restore"
            }
            _ => return,
        };
        calls.lock().unwrap().push(op.into());
    }
}

fn exec_reply(
    wire: &mut Vec<u8>,
    id: u64,
    stdout: &[u8],
    stderr: &[u8],
    exit: u32,
    truncated: (bool, bool),
) -> io::Result<()> {
    let output = send_stream(&mut *wire, id, 1, stdout)?;
    let error = send_stream(&mut *wire, id, 2, stderr)?;
    reply(
        wire,
        id,
        json!({
            "exit_code":exit, "stdout_truncated":truncated.0, "stderr_truncated":truncated.1,
            "stdout_bytes":output.bytes(),"stdout_sha256":output.digest(),
            "stderr_bytes":error.bytes(),"stderr_sha256":error.digest()
        }),
    );
    Ok(())
}

fn replay(state: &State, case: ReferenceCase) -> Document {
    let mut calls = vec!["exec", "identity"];
    if case != ReferenceCase::NoIdentity {
        calls.push("registry_get");
    }
    if case != ReferenceCase::Hit {
        calls.extend([
            "exec",
            "create-reference",
            "exec",
            "measure-reference",
            "exec",
            "list-reference",
            "get",
            "download",
        ]);
    }
    if !case.failure() {
        calls.extend([
            "exec",
            "create-test",
            "exec",
            "create-restore",
            "put",
            "restore",
            "exec",
            "measure-test",
        ]);
    }
    let mut expected = NORMAL.to_vec();
    expected.splice(12..13, calls);
    check_run_in_state(
        state,
        Case::Reference(case),
        if case.failure() { Status::Infra } else { Status::Pass },
        if case.failure() {
            TestStatus::Infra
        } else {
            TestStatus::Pass
        },
        &[],
        &expected,
        ("b0003", true, None),
    )
}

#[test]
fn reference_run_miss_hit_and_invalidation() {
    with_run_state(|state| {
        for case in [
            ReferenceCase::Miss,
            ReferenceCase::Hit,
            ReferenceCase::ChangedExe,
            ReferenceCase::ChangedBuild,
            ReferenceCase::NoIdentity,
        ] {
            let result = replay(state, case);
            let key = case.expected_key();
            let run = result.run_block().unwrap();
            let test = &run.tests[0];
            let cached = case != ReferenceCase::NoIdentity;
            assert_eq!(test.reference.capture_key.as_deref(), cached.then_some(key.as_str()));
            assert_eq!(test.reference.reused, case == ReferenceCase::Hit);
            let binding = result.binding_block().unwrap();
            assert_eq!(
                binding.reference_capture_keys,
                if cached { vec![key.clone()] } else { vec![] }
            );
            assert_eq!(test.judged_lines[0].reference_line.as_deref(), Some(PASS_LINE));
            let directory = state
                .path(format!("runs/{}/evidence/tests/{TEST}/reference", result.job_id))
                .unwrap();
            assert_eq!(fs::read(directory.join("stdout.txt")).unwrap(), PASS);
            assert_eq!(fs::read(directory.join("stderr.txt")).unwrap(), STDERR);
            if cached {
                let entry = reference_cache::lookup(state, &key).unwrap().unwrap();
                assert_eq!(entry.capture.stdout, PASS);
                assert_eq!(entry.capture.stderr, STDERR);
                assert_eq!(entry.capture.exit_code, 0);
                assert_eq!(fs::read(entry.files.join("images/frame.bin")).unwrap(), FILE);
            }
        }
        assert_eq!(
            fs::read_dir(state.path("artifacts/references").unwrap())
                .unwrap()
                .count(),
            3
        );
    });
}

#[test]
fn reference_run_failure_retains_evidence_without_publishing() {
    with_run_state(|state| {
        for case in [
            ReferenceCase::Nonzero,
            ReferenceCase::MissingLine,
            ReferenceCase::WindowsAccessViolation,
        ] {
            let result = replay(state, case);
            let run = result.run_block().unwrap();
            let test = &run.tests[0];
            assert_eq!(test.reference.capture_key, None);
            assert!(!test.reference.reused);
            assert!(result.binding_block().unwrap().reference_capture_keys.is_empty());
            assert!(reference_cache::lookup(state, &case.expected_key()).unwrap().is_none());
            let prefix = format!("evidence/tests/{TEST}/reference");
            let read = |file: &str| {
                let relative = format!("{prefix}/{file}");
                assert!(test.evidence.contains(&relative));
                fs::read(state.path(format!("runs/{}/{relative}", result.job_id)).unwrap()).unwrap()
            };
            assert_eq!(read("stdout.txt"), case.stdout());
            assert_eq!(read("stderr.txt"), STDERR);
            assert_eq!(read("exit.txt"), format!("Some({})\n", case.exit()).as_bytes());
            assert_eq!(read("files/images/frame.bin"), FILE);
        }
        assert!(!state.path("artifacts/references").unwrap().exists());
    });
}

#[test]
fn reference_run_truncation_retains_partial_streams_without_publishing() {
    with_run_state(|state| {
        for (case, receipt) in [
            (
                ReferenceCase::TruncatedStdout,
                "stdout_truncated=true\nstderr_truncated=false\n",
            ),
            (
                ReferenceCase::TruncatedStderr,
                "stdout_truncated=false\nstderr_truncated=true\n",
            ),
        ] {
            let result = replay(state, case);
            let run = result.run_block().unwrap();
            let test = &run.tests[0];
            assert_eq!(test.reference.capture_key, None);
            assert!(result.binding_block().unwrap().reference_capture_keys.is_empty());
            let prefix = format!("evidence/tests/{TEST}/reference");
            for (file, expected) in [
                ("stdout.txt", PASS),
                ("stderr.txt", STDERR),
                ("exit.txt", b"Some(0)\n".as_slice()),
                ("truncation.txt", receipt.as_bytes()),
            ] {
                let relative = format!("{prefix}/{file}");
                assert!(test.evidence.contains(&relative));
                assert_eq!(
                    fs::read(state.path(format!("runs/{}/{relative}", result.job_id)).unwrap()).unwrap(),
                    expected
                );
            }
        }
        assert!(!state.path("artifacts/references").unwrap().exists());
    });
}
