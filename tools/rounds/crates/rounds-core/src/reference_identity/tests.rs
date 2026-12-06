use super::*;
use crate::runner_client::send_stream;
use crate::runner_session::response;
use crate::runner_wire::Frame;
use std::io::Cursor;

const PATH: &str = r"W:\Rounds\jobs\test\tests\probe.exe";
const DEVICE: &[u8] = b"Microsoft Basic Render Driver\r\n1414:008c\r\n";

struct Replay<'a> {
    replies: Cursor<Vec<u8>>,
    requests: &'a mut Vec<u8>,
}

impl Read for Replay<'_> {
    fn read(&mut self, data: &mut [u8]) -> io::Result<usize> {
        self.replies.read(data)
    }
}

impl Write for Replay<'_> {
    fn write(&mut self, data: &[u8]) -> io::Result<usize> {
        self.requests.write(data)
    }

    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

fn replay(
    kind: Reference,
    session: Session,
    stdout: &[u8],
    exit: u32,
    truncated: bool,
    version: Option<Value>,
) -> (Option<ReferenceIdentity>, Vec<Value>) {
    let mut replies = Vec::new();
    response(
        0,
        json!({
            "protocol": 1, "runner_tool_id": "1".repeat(40), "runner_sha256": "2".repeat(64),
            "windows_build": "26100.123", "boot_id": "3".repeat(32),
            "session_ids":{"console": 1}, "work_volume":"W"
        }),
    )
    .write(&mut replies)
    .unwrap();
    let output = send_stream(&mut replies, 1, 1, stdout).unwrap();
    let error = send_stream(&mut replies, 1, 2, &b""[..]).unwrap();
    response(
        1,
        json!({
            "exit_code": exit, "stdout_truncated": truncated, "stderr_truncated": false,
            "stdout_bytes": output.bytes(), "stdout_sha256": output.digest(),
            "stderr_bytes": error.bytes(), "stderr_sha256": error.digest(),
        }),
    )
    .write(&mut replies)
    .unwrap();
    if let Some(version) = version {
        response(2, version).write(&mut replies).unwrap();
    }
    let mut requests = Vec::new();
    let mut client = Client::connect(
        Replay {
            replies: Cursor::new(replies),
            requests: &mut requests,
        },
        &"4".repeat(40),
        |_| Ok(()),
    )
    .unwrap();
    let identity = resolve(&mut client, PATH, kind, session).unwrap();
    let mut requests = &requests[..];
    let mut calls = Vec::new();
    while let Some(Frame::Request(request)) = Frame::read(&mut requests).unwrap() {
        calls.push(request);
    }
    (identity, calls)
}

fn version(minor: Value, ubr: u32) -> Value {
    json!({"values": [
        {"name":"CurrentMajorVersionNumber","type":"REG_DWORD","value":10},
        {"name":"CurrentMinorVersionNumber","type":"REG_DWORD","value":minor},
        {"name":"CurrentBuild","type":"REG_SZ","value":"26100"},
        {"name":"UBR","type":"REG_DWORD","value":ubr}
    ]})
}

#[test]
fn identity_replays_warp_system_and_basic_render_interactive() {
    for (kind, session, kind_arg, session_arg) in [
        (Reference::Warp, Session::System, "warp", "system"),
        (
            Reference::BasicRender,
            Session::Interactive,
            "basic-render",
            "interactive",
        ),
    ] {
        let (identity, requests) = replay(kind, session, DEVICE, 0, false, Some(version(json!(7), 123)));
        assert_eq!(
            identity.unwrap(),
            ReferenceIdentity {
                windows_build: "10.7.26100.123".into(),
                kind,
                session,
                description: "Microsoft Basic Render Driver".into(),
                vendor_id: 0x1414,
                device_id: 0x008c,
            }
        );
        assert_eq!(requests.len(), 3);
        assert_eq!(requests[1]["op"], "exec");
        assert_eq!(
            requests[1]["args"],
            json!({
                "path":PATH, "args":["--reference-identity", kind_arg], "env":{},
                "cwd":r"W:\Rounds\jobs\test\tests", "session":session_arg, "stdin":null
            })
        );
        assert_eq!(requests[2]["op"], "registry_get");
        assert_eq!(
            requests[2]["args"],
            json!({
                "key":r"HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion",
                "values":["CurrentMajorVersionNumber", "CurrentMinorVersionNumber", "CurrentBuild", "UBR"]
            })
        );
    }
}

#[test]
fn unavailable_identity_supplies_no_cache_key_input() {
    for (stdout, exit, truncated) in [(&b""[..], 0, false), (DEVICE, 2, false), (DEVICE, 0, true)] {
        let (identity, requests) = replay(
            Reference::BasicRender,
            Session::Interactive,
            stdout,
            exit,
            truncated,
            Some(version(json!(0), 123)),
        );
        assert_eq!(identity, None);
        assert_eq!(requests.len(), 2);
    }
    for registry in [version(Value::Null, 123), version(json!(0), 124)] {
        let (identity, _) = replay(Reference::Warp, Session::System, DEVICE, 0, false, Some(registry));
        assert_eq!(identity, None);
    }
}
