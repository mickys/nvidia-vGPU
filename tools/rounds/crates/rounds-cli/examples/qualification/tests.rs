use super::*;
use rounds_core::runner_client::send_stream;
use rounds_core::runner_session::{refusal, response};
use rounds_core::runner_wire::Frame;
use std::io::Cursor;
use std::path::PathBuf;

const BOOT: &str = "0123456789abcdef0123456789abcdef";
const INSTANCE: &str = r"PCI\VEN_10DE&DEV_13F2\1";
const T0: &str = "2026-12-07T04:00:00Z";
const EVTX: &[u8] = b"mock EVTX payload";
const LISTING: &[u8] = b"scratch listing\r\n";

struct MockRelay<'a> {
    replies: Cursor<Vec<u8>>,
    requests: &'a mut Vec<u8>,
}

impl Read for MockRelay<'_> {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        self.replies.read(buf)
    }
}

impl Write for MockRelay<'_> {
    fn write(&mut self, buf: &[u8]) -> io::Result<usize> {
        self.requests.write(buf)
    }

    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

struct Output(PathBuf);

impl Output {
    fn new(name: &str) -> Self {
        let path = std::env::temp_dir().join(format!("pnp-qualification-{}-{name}", std::process::id()));
        fs::create_dir(&path).unwrap();
        Self(path)
    }

    fn json(&self, name: &str) -> Value {
        serde_json::from_slice(&fs::read(self.0.join(name)).unwrap()).unwrap()
    }
}

impl Drop for Output {
    fn drop(&mut self) {
        fs::remove_dir_all(&self.0).unwrap();
    }
}

fn mock_replies(
    refusal_code: ErrorCode,
    scratch_exit: u32,
    inventory: Value,
    restart_problem: u32,
    format: &str,
    truncated: bool,
) -> Vec<u8> {
    let mut replies = Vec::new();
    for frame in [
        response(
            0,
            json!({
                "protocol":1,"runner_tool_id":"mock","runner_sha256":"a".repeat(64),
                "windows_build":"26100.1","boot_id":BOOT,"session_ids":{"console":1},"work_volume":"W"
            }),
        ),
        response(1, inventory),
        response(2, json!({"problem_code":restart_problem})),
    ] {
        frame.write(&mut replies).unwrap();
    }
    let stream = send_stream(&mut replies, 3, 0, EVTX).unwrap();
    response(
        3,
        json!({"format":format,"bytes":stream.bytes(),"sha256":stream.digest()}),
    )
    .write(&mut replies)
    .unwrap();
    let missing = refusal(5, refusal_code, "channel missing", json!({"exit_code":15007}));
    for id in [4, 6] {
        if id == 6 {
            missing.write(&mut replies).unwrap();
        }
        let stdout = send_stream(&mut replies, id, 1, LISTING).unwrap();
        let stderr = send_stream(&mut replies, id, 2, &b""[..]).unwrap();
        response(
            id,
            json!({
                "exit_code":if id == 6 { scratch_exit } else { 0 },
                "stdout_bytes":stdout.bytes(),"stdout_sha256":stdout.digest(),"stdout_truncated":id == 6 && truncated,
                "stderr_bytes":stderr.bytes(),"stderr_sha256":stderr.digest(),"stderr_truncated":false
            }),
        )
        .write(&mut replies)
        .unwrap();
    }
    replies
}

fn target() -> Value {
    json!({"instance_id":INSTANCE,"vendor_id":"10DE","luid":"0:1","problem_code":0})
}

fn inventory() -> Value {
    json!({"adapters":[
        {"instance_id":"ROOT\\DISPLAY","vendor_id":"1414","luid":"0:2","problem_code":0},
        {"instance_id":"PCI\\DISABLED","vendor_id":"10DE","luid":"0:3","problem_code":22},
        {"instance_id":"PCI\\NO-LUID","vendor_id":"10DE","luid":null,"problem_code":0},
        target()
    ]})
}

fn exercise(output: &Output, replies: Vec<u8>) -> (io::Result<()>, Vec<Value>) {
    let mut requests = Vec::new();
    let result = qualify(
        MockRelay {
            replies: Cursor::new(replies),
            requests: &mut requests,
        },
        &output.0,
        || T0.into(),
    );
    let mut input = Cursor::new(requests);
    let mut calls = Vec::new();
    while let Some(frame) = Frame::read(&mut input).unwrap() {
        let Frame::Request(value) = frame else {
            panic!("expected request")
        };
        calls.push(value);
    }
    (result, calls)
}

#[test]
fn qualification_preserves_export_refusal_and_same_session_scratch_checks() {
    let output = Output::new("success");
    let (result, calls) = exercise(
        &output,
        mock_replies(ErrorCode::ToolFailed, 0, inventory(), 0, "evtx", false),
    );
    result.unwrap();
    let ops: Vec<_> = calls.iter().map(|call| call["op"].as_str().unwrap()).collect();
    assert_eq!(
        ops,
        ["hello", "adapters", "device", "eventlog", "exec", "eventlog", "exec"]
    );
    assert!(calls.iter().enumerate().all(|(id, call)| call["id"] == id));
    assert_eq!(calls[2]["args"], json!({"instance_id":INSTANCE,"action":"restart"}));
    assert_eq!(
        calls[3]["args"],
        json!({"channel":"Microsoft-Windows-Kernel-PnP/Configuration","since_utc":T0})
    );
    assert_eq!(calls[5]["args"], json!({"channel":ABSENT_CHANNEL,"since_utc":T0}));
    for args in [&calls[4]["args"], &calls[6]["args"]] {
        assert_eq!(args["session"], "system");
        let script = args["args"][3].as_str().unwrap();
        assert!(script.contains(r"W:\rounds\scratch"));
        assert!(script.contains(&format!("'{BOOT}-*'")));
        assert!(script.contains("'events.evtx'"));
        assert!(script.contains("exit 1"));
    }
    assert_eq!(output.json("hello.json")["work_root"], r"W:\rounds");
    assert_eq!(output.json("hello.json")["result"]["boot_id"], BOOT);
    assert_eq!(output.json("restart-input.json")["t0"], T0);
    assert_eq!(fs::read(output.0.join("kernel-pnp.evtx")).unwrap(), EVTX);
    assert_eq!(
        output.json("kernel-pnp.json")["result"]["sha256"],
        rounds_core::sha256(EVTX).unwrap()
    );
    assert_eq!(
        output.json("absent-channel.json")["error"]["detail"]["exit_code"],
        15007
    );
    for label in ["scratch-after-export", "scratch-after-refusal"] {
        assert_eq!(fs::read(output.0.join(format!("{label}.stdout"))).unwrap(), LISTING);
    }
}

#[test]
fn qualification_rejects_bad_refusal_and_unclean_scratch() {
    for (name, code, exit, truncated, expected) in [
        ("bad-request", ErrorCode::BadRequest, 0, false, "expected tool-failed"),
        ("scratch-leak", ErrorCode::ToolFailed, 1, false, "scratch check failed"),
        (
            "scratch-truncated",
            ErrorCode::ToolFailed,
            0,
            true,
            "scratch check failed",
        ),
    ] {
        let output = Output::new(name);
        let (result, calls) = exercise(&output, mock_replies(code, exit, inventory(), 0, "evtx", truncated));
        assert!(result.unwrap_err().to_string().contains(expected));
        assert_eq!(calls.len(), 7);
        assert!(output.0.join("scratch-after-refusal.json").is_file());
    }
}

#[test]
fn qualification_stops_on_ambiguous_adapter_failed_restart_or_invalid_receipt() {
    for (name, adapters, problem, format, n_calls) in [
        ("missing", json!({"adapters":[]}), 0, "evtx", 2),
        ("ambiguous", json!({"adapters":[target(),target()]}), 0, "evtx", 2),
        ("restart-failed", inventory(), 43, "evtx", 3),
        ("wrong-format", inventory(), 0, "xml", 4),
    ] {
        let output = Output::new(name);
        let (result, calls) = exercise(
            &output,
            mock_replies(ErrorCode::ToolFailed, 0, adapters, problem, format, false),
        );
        assert!(result.is_err());
        assert_eq!(calls.len(), n_calls);
        assert!(!output.0.join("kernel-pnp.evtx").exists());
    }
}
