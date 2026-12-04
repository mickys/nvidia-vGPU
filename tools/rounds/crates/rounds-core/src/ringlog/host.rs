use super::{MAX_BYTES, decode};
use crate::result::{Document, Evidence, InfraEvent};
use crate::runner_client::{Client, Transfers};
use crate::runner_session::ErrorCode;
use crate::state::{State, utc_now};
use serde_json::{Value, json};
use std::io::{self, Read, Write};
use std::path::Path;

const TIMEOUT_MS: u64 = 300_000;
const RAW: &str = "evidence/guest/ringlog.bin";
const TEXT: &str = "evidence/guest/ringlog.txt";

/// Attach a best-effort collection to an initialized run result.
pub fn collect<T: Read + Write>(
    client: &mut Client<T>,
    state: &State,
    job_dir: &Path,
    document: &mut Document,
    package_guest_dir: &str,
    event: impl FnMut(Value) -> io::Result<()>,
) -> io::Result<()> {
    let block = document
        .block
        .get_mut(&document.kind)
        .and_then(Value::as_object_mut)
        .ok_or_else(|| crate::state::invalid("missing result block"))?;
    block.insert("ring_log".into(), Value::Null);
    match fetch(client, package_guest_dir, event).and_then(|capture| {
        let Some((raw, text, events)) = capture else {
            return Ok(None);
        };
        let mut write_evidence = |path: &str, bytes: &[u8]| {
            state.write(job_dir.join(path), bytes).map_err(io_detail)?;
            let sha256 = crate::sha256(bytes).expect("in-memory SHA-256");
            document.evidence.retain(|entry| entry.path != path);
            document.evidence.push(Evidence {
                path: path.into(),
                sha256: sha256.clone(),
                bytes: bytes.len() as u64,
                kind: "ringlog".into(),
            });
            Ok(sha256)
        };
        let sha256 = write_evidence(RAW, &raw)?;
        write_evidence(TEXT, text.as_bytes())?;
        Ok(Some((sha256, events)))
    }) {
        Ok(Some((sha256, events))) => {
            block.insert(
                "ring_log".into(),
                json!({
                    "path": RAW, "sha256": sha256, "events": events,
                }),
            );
        }
        Ok(None) => {}
        Err(detail) => document.infra_events.push(InfraEvent {
            kind: detail.0.into(),
            at_utc: utc_now(),
            step: "ringlog".into(),
            detail: detail.1,
            evidence: None,
        }),
    }
    Ok(())
}

type CollectionError = (&'static str, Value);
type Capture = (Vec<u8>, String, u32);

fn io_detail(error: io::Error) -> CollectionError {
    let kind = if error.kind() == io::ErrorKind::TimedOut {
        "timeout"
    } else {
        "host-command-failed"
    };
    (kind, json!({"message": error.to_string()}))
}

struct Payload(Vec<u8>);

impl Write for Payload {
    fn write(&mut self, data: &[u8]) -> io::Result<usize> {
        if data.len() > MAX_BYTES - self.0.len() {
            return Err(io::Error::new(io::ErrorKind::InvalidData, "ring log too large"));
        }
        self.0.extend_from_slice(data);
        Ok(data.len())
    }

    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

fn fetch<T: Read + Write>(
    client: &mut Client<T>,
    package_guest_dir: &str,
    event: impl FnMut(Value) -> io::Result<()>,
) -> Result<Option<Capture>, CollectionError> {
    let mut payload = Payload(Vec::new());
    let reply = client
        .call(
            "ringlog",
            json!({"package_guest_dir": package_guest_dir}),
            TIMEOUT_MS,
            Transfers {
                payload: Some(&mut payload),
                ..Transfers::default()
            },
            event,
        )
        .map_err(|error| {
            let (kind, detail) = io_detail(error);
            (if kind == "timeout" { kind } else { "runner-lost" }, detail)
        })?;
    match reply {
        Ok(result) => {
            let (events, text) = decode(&payload.0).map_err(io_detail)?;
            if result["events"].as_u64() != Some(u64::from(events)) {
                return Err((
                    "host-command-failed",
                    json!({"message":"ring log event count mismatch"}),
                ));
            }
            Ok(Some((payload.0, text, events)))
        }
        Err(refusal) if refusal.code == ErrorCode::NoProvider => Ok(None),
        Err(refusal) => Err((
            if refusal.code == ErrorCode::Timeout {
                "timeout"
            } else {
                "host-command-failed"
            },
            json!({"code":refusal.code, "message":refusal.message, "detail":refusal.detail}),
        )),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::result::{Pending, Status};
    use crate::runner_client::send_stream;
    use crate::runner_session::{Hello, SessionIds, WorkVolume, refusal, response};
    use crate::runner_wire::Frame;
    use std::{fs, io::Cursor};

    struct Replay<'a> {
        replies: Cursor<Vec<u8>>,
        requests: &'a mut Vec<u8>,
        expire: bool,
    }

    impl Read for Replay<'_> {
        fn read(&mut self, data: &mut [u8]) -> io::Result<usize> {
            let n = self.replies.read(data)?;
            if n == 0 && self.expire {
                return Err(io::Error::new(io::ErrorKind::TimedOut, "client deadline"));
            }
            Ok(n)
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

    #[test]
    fn ringlog_replayed_guest_replies() {
        let root = std::env::temp_dir().join(format!("ringlog-replay-{}", std::process::id()));
        fs::create_dir(&root).unwrap();
        struct Temp(std::path::PathBuf);
        impl Drop for Temp {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Temp(root.clone());
        fs::create_dir_all(root.join("src/.git")).unwrap();
        fs::create_dir(root.join("tmp")).unwrap();
        let state = State::open(&root).unwrap();
        let raw = super::super::fixture(2);
        let oversized = vec![0; MAX_BYTES + 1];
        for case in [
            "success",
            "no-provider",
            "timeout",
            "wrong-count",
            "oversize",
            "tool-failed",
            "deadline",
            "text-write",
        ] {
            let mut replies = Vec::new();
            let hello = Hello {
                protocol: 1,
                runner_tool_id: "fixture".into(),
                runner_sha256: "a".repeat(64),
                windows_build: "26100.1".into(),
                boot_id: "b".repeat(32),
                session_ids: SessionIds { console: None },
                work_volume: WorkVolume::W,
            };
            response(0, json!(hello)).write(&mut replies).unwrap();
            if case != "deadline" {
                let reply = match case {
                    "no-provider" => refusal(1, ErrorCode::NoProvider, "absent", Value::Null),
                    "timeout" => refusal(1, ErrorCode::Timeout, "expired", Value::Null),
                    "tool-failed" => refusal(1, ErrorCode::ToolFailed, "escape failed", json!({"exit_code":1})),
                    _ => {
                        let payload = if case == "oversize" { &oversized } else { &raw };
                        let stream = send_stream(&mut replies, 1, 0, payload.as_slice()).unwrap();
                        response(
                            1,
                            json!({
                                "bytes": stream.bytes(), "sha256": stream.digest(),
                                "events": if case == "wrong-count" { 1 } else { 2 },
                            }),
                        )
                    }
                };
                reply.write(&mut replies).unwrap();
            }
            let mut requests = Vec::new();
            let replay = Replay {
                replies: Cursor::new(replies),
                requests: &mut requests,
                expire: case == "deadline",
            };
            let mut client = Client::connect(replay, "fixture", |_| Ok(())).unwrap();
            let mut document = serde_json::from_value::<Pending>(json!({
                "schema":"rounds.result/1", "kind":"run", "job_id":case, "created_utc":"",
                "tool":{"tool_id":"","commit":"","binary_sha256":"","rust_toolchain":""},
                "caller":{"role":"worker","agent":"","card":473}, "request":{},
                "inputs":{"tree":"","toolchain":""},
                "admission":{"checked_utc":"","cpu_percent":0,"mem_percent":0,
                    "mem_available_gib":0,"free_gib":0,"job_dir_gib_max":0,
                    "waited_ms":0,"planned":{"cpus":0,"mem_gib":0},"recent_admitted":[]}
            }))
            .unwrap()
            .result();
            document.status = Status::Pass;
            document.exit_code = 0;
            let job = Path::new("runs").join(case);
            if case == "text-write" {
                fs::create_dir_all(state.tmp().join(&job).join(TEXT)).unwrap();
            }
            collect(&mut client, &state, &job, &mut document, r"W:\package", |_| Ok(())).unwrap();
            assert_eq!(document.status, Status::Pass);
            assert_eq!(document.exit_code, 0);
            if case == "success" {
                assert_eq!(fs::read(state.tmp().join(&job).join(RAW)).unwrap(), raw);
                let text = fs::read_to_string(state.tmp().join(&job).join("evidence/guest/ringlog.txt")).unwrap();
                assert_eq!(text, decode(&raw).unwrap().1);
                let sha256 = crate::sha256(raw.as_slice()).unwrap();
                assert_eq!(
                    document.block["run"]["ring_log"],
                    json!({"path":"evidence/guest/ringlog.bin","sha256":sha256,"events":2})
                );
                assert_eq!(document.evidence.len(), 2);
                for entry in &document.evidence {
                    assert_eq!(entry.kind, "ringlog");
                    let path = state.tmp().join(&job).join(&entry.path);
                    assert_eq!(entry.sha256, crate::sha256_file(&path).unwrap());
                    assert_eq!(entry.bytes, fs::metadata(path).unwrap().len());
                }
                assert!(document.infra_events.is_empty());
            } else if case == "text-write" {
                assert_eq!(document.block["run"]["ring_log"], Value::Null);
                assert_eq!(document.infra_events[0].kind, "host-command-failed");
                assert_eq!(document.evidence.len(), 1);
                let entry = &document.evidence[0];
                assert_eq!(entry.path, "evidence/guest/ringlog.bin");
                assert_eq!(entry.sha256, crate::sha256(raw.as_slice()).unwrap());
                assert_eq!(entry.bytes, raw.len() as u64);
                assert_eq!(fs::read(state.tmp().join(&job).join(&entry.path)).unwrap(), raw);
                let guest = state.tmp().join(&job).join("evidence/guest");
                let files: Vec<_> = fs::read_dir(guest)
                    .unwrap()
                    .map(|entry| entry.unwrap())
                    .filter(|entry| entry.file_type().unwrap().is_file())
                    .map(|entry| entry.file_name())
                    .collect();
                assert_eq!(files, ["ringlog.bin"]);
            } else {
                assert_eq!(document.block["run"]["ring_log"], Value::Null);
                assert!(document.evidence.is_empty());
                assert!(!state.tmp().join(&job).exists());
                match case {
                    "no-provider" => assert!(document.infra_events.is_empty()),
                    "timeout" | "deadline" => assert_eq!(document.infra_events[0].kind, "timeout"),
                    "oversize" => assert_eq!(document.infra_events[0].kind, "runner-lost"),
                    _ => assert_eq!(document.infra_events[0].kind, "host-command-failed"),
                }
            }
            drop(client);
            let mut requests = requests.as_slice();
            assert!(
                matches!(Frame::read(&mut requests).unwrap(), Some(Frame::Request(hello)) if hello["op"] == "hello")
            );
            let Some(Frame::Request(request)) = Frame::read(&mut requests).unwrap() else {
                panic!("expected ringlog request");
            };
            assert_eq!(request["op"], "ringlog");
            assert_eq!(request["args"], json!({"package_guest_dir":r"W:\package"}));
            assert_eq!(request["timeout_ms"], 300_000);
            assert!(requests.is_empty());
        }
    }
}
