use super::*;
use crate::runner_client::send_stream;
use crate::runner_session::response;
use crate::runner_wire::Frame;
use std::io::Cursor;

const JOB: &str = "run-20261206T150000Z-01234567";
const TEST: &str = "pixel-probe";
const PROBE: &str = r"W:\rounds\media\probe.exe";
const FILES: [(&str, &[u8]); 2] = [(r"images\frame.bin", b"\x00\xff\x01"), ("summary.txt", b"")];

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

fn exec_reply(replies: &mut Vec<u8>, id: u64, stdout: &[u8]) {
    let output = send_stream(replies, id, 1, stdout).unwrap();
    let error = send_stream(replies, id, 2, &b""[..]).unwrap();
    response(
        id,
        json!({
            "exit_code": 0, "stdout_truncated":false, "stderr_truncated":false,
            "stdout_bytes": output.bytes(), "stdout_sha256": output.digest(),
            "stderr_bytes": error.bytes(), "stderr_sha256": error.digest(),
        }),
    )
    .write(replies)
    .unwrap();
}

fn probe(client: &mut Client<Replay<'_>>, env: BTreeMap<String, String>, args: &[&str], deadline: Instant) {
    call(
        client,
        "exec",
        json!({"path":PROBE,"args":args,"env":env,"cwd":r"W:\rounds\media","session":"interactive","stdin":null}),
        Transfers::default(),
        deadline,
    )
    .unwrap();
}

fn replay(volume: WorkVolume, root: &str, files: &[(&str, &[u8])]) {
    let workspace = Scratch::new(root);
    let source = workspace.0.join("guest-fixture");
    let destination = workspace.0.join("capture-files");
    super::super::create_output_dir(&source).unwrap();
    for (name, bytes) in files {
        let local = source.join(name.replace('\\', "/"));
        fs::create_dir_all(local.parent().unwrap()).unwrap();
        fs::write(local, bytes).unwrap();
    }
    let mut listing = Vec::new();
    super::super::write_listing(&source, &mut listing).unwrap();

    let mut replies = Vec::new();
    response(
        0,
        json!({
            "protocol": 1, "runner_tool_id": "1".repeat(40), "runner_sha256": "2".repeat(64),
            "windows_build":"26100.123","boot_id":"3".repeat(32),"session_ids":{"console":1},"work_volume":volume,
        }),
    )
    .write(&mut replies)
    .unwrap();
    exec_reply(&mut replies, 1, b"");
    exec_reply(&mut replies, 2, b"EXIT 0\r\n");
    exec_reply(&mut replies, 3, &listing);

    let mut id = 4;
    for (_, bytes) in files {
        let payload = send_stream(&mut replies, id, 0, *bytes).unwrap();
        response(id, json!({"bytes":payload.bytes(),"sha256":payload.digest()}))
            .write(&mut replies)
            .unwrap();
        id += 1;
    }
    exec_reply(&mut replies, id, b"");
    id += 1;
    if !files.is_empty() {
        exec_reply(&mut replies, id, b"");
        id += 1;
        for (_, bytes) in files {
            response(id, json!({"bytes":bytes.len(),"sha256":crate::sha256(*bytes).unwrap()}))
                .write(&mut replies)
                .unwrap();
            id += 1;
        }
    }
    exec_reply(&mut replies, id, b"EXIT 0\r\n");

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
    let deadline = Instant::now() + Duration::from_secs(30);
    let outputs = GuestOutputs::new(&client.hello.work_volume, JOB, TEST).unwrap();
    let env = outputs.prepare_reference(&mut client, deadline).unwrap();
    probe(&mut client, env, &["--reference", "warp"], deadline);
    outputs.collect(&mut client, &destination, deadline).unwrap();
    assert_eq!(inspect(&destination).unwrap().len(), files.len());
    for (name, bytes) in files {
        assert_eq!(fs::read(destination.join(name.replace('\\', "/"))).unwrap(), *bytes);
    }
    let env = outputs.prepare_test(&mut client, Some(&destination), deadline).unwrap();
    probe(&mut client, env, &[], deadline);

    let base = format!(r"{root}\tests\{JOB}\{TEST}");
    let reference_out = format!(r"{base}\out\reference");
    let test_out = format!(r"{base}\out\test");
    let reference_input = format!(r"{base}\reference");
    let mut wire = &requests[..];
    let mut calls = Vec::new();
    let mut uploads = Vec::new();
    while let Some(frame) = Frame::read(&mut wire).unwrap() {
        match frame {
            Frame::Request(request) => calls.push((request["op"].clone(), request["args"].clone())),
            Frame::Data {
                request_id: id,
                stream,
                sequence,
                bytes,
            } => {
                assert_eq!(stream, 0);
                uploads.push((id, sequence, bytes));
            }
            other => panic!("unexpected frame {other:?}"),
        }
    }
    let helper = |mode: &str, path: &str| {
        (
            json!("exec"),
            json!({"path":RUNNER,"args":[mode,path],"env":{},"cwd":RUNNER_CWD,"session":"system","stdin":null}),
        )
    };
    let measured = |args: Value, env: Value| {
        (
            json!("exec"),
            json!({"path":PROBE,"args":args,"env":env,"cwd":r"W:\rounds\media","session":"interactive","stdin":null}),
        )
    };
    let mut expected = vec![
        calls[0].clone(),
        helper("--create-output-dir", &reference_out),
        measured(json!(["--reference", "warp"]), json!({"ROUNDS_OUT_DIR":reference_out})),
        helper("--list-output-files", &reference_out),
    ];
    assert_eq!(calls[0].0, "hello");
    for (name, bytes) in files {
        expected.push((
            json!("get"),
            json!({"guest_path":format!(r"{reference_out}\{name}"),"max_bytes":bytes.len()}),
        ));
    }
    expected.push(helper("--create-output-dir", &test_out));
    let mut expected_uploads = Vec::new();
    let mut env = json!({"ROUNDS_OUT_DIR":test_out});
    if !files.is_empty() {
        expected.push(helper("--create-output-dir", &reference_input));
        for (name, bytes) in files {
            let id = expected.len() as u64;
            if !bytes.is_empty() {
                expected_uploads.push((id, 0, bytes.to_vec()));
            }
            expected_uploads.push((id, u32::from(!bytes.is_empty()), Vec::new()));
            expected.push((
                json!("put"),
                json!({"guest_path":format!(r"{reference_input}\{name}"),"sha256":crate::sha256(*bytes).unwrap(),"bytes":bytes.len()}),
            ));
        }
        env["ROUNDS_REFERENCE_DIR"] = json!(reference_input);
    }
    expected.push(measured(json!([]), env));
    assert_eq!(calls, expected);
    assert_eq!(uploads, expected_uploads);
}

#[test]
fn reference_file_replay_transfers_exact_nested_and_empty_files() {
    replay(WorkVolume::W, r"W:\rounds", &FILES);
}

#[test]
fn empty_reference_file_replay_omits_restore() {
    replay(WorkVolume::C, r"C:\ProgramData\rounds\work", &[]);
}

#[test]
fn output_directory_creation_refuses_stale_files() {
    let temp = Scratch::new("fresh");
    let out = temp.0.join("out").join("reference");
    super::super::create_output_dir(&out).unwrap();
    fs::write(out.join("stale"), b"keep").unwrap();
    assert_eq!(
        super::super::create_output_dir(&out).unwrap_err().kind(),
        io::ErrorKind::AlreadyExists
    );
    assert_eq!(fs::read(out.join("stale")).unwrap(), b"keep");
}

struct Scratch(PathBuf);

impl Scratch {
    fn new(name: &str) -> Self {
        let path = std::env::temp_dir().join(format!(
            "reference-files-{}-{}",
            std::process::id(),
            crate::sha256(name.as_bytes()).unwrap(),
        ));
        fs::create_dir(&path).unwrap();
        Self(path)
    }
}

impl Drop for Scratch {
    fn drop(&mut self) {
        fs::remove_dir_all(&self.0).unwrap();
    }
}
