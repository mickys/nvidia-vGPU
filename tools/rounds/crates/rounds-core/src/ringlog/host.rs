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

/// Attach a collection to an initialized run result without changing its status.
/// Record capture failures in the result and also return client errors, which
/// can leave the runner session unusable.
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
    let capture = match fetch(client, package_guest_dir, event) {
        Ok(capture) => capture,
        Err(error) => {
            let message = error.to_string();
            let detail = match error.kind() {
                io::ErrorKind::TimedOut => ("timeout", json!({"message": message})),
                io::ErrorKind::InvalidData => ringlog_failure("protocol", None, message),
                _ => ("runner-lost", json!({"message": message})),
            };
            record_failure(document, detail);
            return Err(error);
        }
    };
    match capture.and_then(|capture| {
        let Some((raw, reported_events)) = capture else {
            return Ok(None);
        };
        let mut write_evidence = |path: &str, bytes: &[u8]| {
            state
                .write(job_dir.join(path), bytes)
                .map_err(|error| ringlog_failure("write", None, error.to_string()))?;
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
        let (events, text) = decode(&raw).map_err(|error| ringlog_failure("decode", None, error.to_string()))?;
        if reported_events != Some(u64::from(events)) {
            return Err(ringlog_failure("decode", None, "ring log event count mismatch"));
        }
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
        Err(detail) => record_failure(document, detail),
    }
    Ok(())
}

fn record_failure(document: &mut Document, detail: CollectionError) {
    document.infra_events.push(InfraEvent {
        kind: detail.0.into(),
        at_utc: utc_now(),
        step: "ringlog".into(),
        detail: detail.1,
        evidence: None,
    });
}

type CollectionError = (&'static str, Value);
type Capture = Result<Option<(Vec<u8>, Option<u64>)>, CollectionError>;

fn ringlog_failure(code: impl serde::Serialize, exit_code: Option<i64>, message: impl AsRef<str>) -> CollectionError {
    (
        "ringlog-failed",
        json!({"code": code, "exit_code": exit_code, "message": message.as_ref()}),
    )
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
) -> io::Result<Capture> {
    let mut payload = Payload(Vec::new());
    let reply = client.call(
        "ringlog",
        json!({"package_guest_dir": package_guest_dir}),
        TIMEOUT_MS,
        Transfers {
            payload: Some(&mut payload),
            ..Transfers::default()
        },
        event,
    )?;
    Ok(match reply {
        Ok(result) => Ok(Some((payload.0, result["events"].as_u64()))),
        Err(refusal) if refusal.code == ErrorCode::NoProvider => Ok(None),
        Err(refusal) if refusal.code == ErrorCode::Timeout => Err((
            "timeout",
            json!({"code":refusal.code, "message":refusal.message, "detail":refusal.detail}),
        )),
        Err(refusal) => Err(ringlog_failure(
            refusal.code,
            refusal.detail["exit_code"].as_i64(),
            refusal.message,
        )),
    })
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
        let full = super::super::fixture(67);
        assert_eq!(full.len(), 2_080);
        let oversized = vec![0; MAX_BYTES + 1];
        for case in [
            "success",
            "full",
            "no-provider",
            "timeout",
            "wrong-count",
            "missing-events",
            "digest-mismatch",
            "io",
            "oversize",
            "tool-failed",
            "deadline",
            "lost",
            "invalid-snapshot",
            "text-write",
        ] {
            let raw = match case {
                "full" => full.clone(),
                "invalid-snapshot" => vec![0; MAX_BYTES],
                _ => super::super::fixture(2),
            };
            let events = if case == "full" { 64 } else { 2 };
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
            if !matches!(case, "deadline" | "lost") {
                let reply = match case {
                    "no-provider" => refusal(1, ErrorCode::NoProvider, "absent", Value::Null),
                    "timeout" => refusal(1, ErrorCode::Timeout, "expired", Value::Null),
                    "io" => refusal(1, ErrorCode::Io, "provider lookup failed", Value::Null),
                    "tool-failed" => refusal(1, ErrorCode::ToolFailed, "escape failed", json!({"exit_code":1})),
                    _ => {
                        let payload = if case == "oversize" { &oversized } else { &raw };
                        let stream = send_stream(&mut replies, 1, 0, payload.as_slice()).unwrap();
                        let digest = if case == "digest-mismatch" {
                            crate::sha256(b"other payload".as_slice()).unwrap()
                        } else {
                            stream.digest().to_string()
                        };
                        let mut result = json!({"bytes": stream.bytes(), "sha256": digest});
                        // §9.4.4: "The runner streams the file and returns `events = n`."
                        if case != "missing-events" {
                            result["events"] = json!(if case == "wrong-count" { 1 } else { events });
                        }
                        response(1, result)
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
            let pending = serde_json::from_value::<Pending>(json!({
                "schema":"rounds.result/1", "kind":"run", "job_id":case, "created_utc":"",
                "tool":{"tool_id":"","commit":"","binary_sha256":"","rust_toolchain":""},
                "caller":{"role":"worker","agent":"","card":473}, "request":{},
                "inputs":{"tree":"","commit":null,"base_tree":null,"profile":null,"toolchain":""},
                "admission":{"checked_utc":"","cpu_percent":0,"mem_percent":0,
                    "mem_available_gib":0,"free_gib":0,"job_dir_gib_max":0,
                    "waited_ms":0,"planned":{"cpus":0,"mem_gib":0},"recent_admitted":[],"edi":null}
            }))
            .unwrap();
            let admission = pending.admission.clone().unwrap();
            let mut document = pending.result(admission);
            document.status = Status::Pass;
            document.exit_code = 0;
            let job = Path::new("runs").join(case);
            if case == "text-write" {
                fs::create_dir_all(state.tmp().join(&job).join(TEXT)).unwrap();
            }
            let collected = collect(&mut client, &state, &job, &mut document, r"W:\package", |_| Ok(()));
            match case {
                "deadline" => assert_eq!(collected.unwrap_err().kind(), io::ErrorKind::TimedOut),
                "lost" => assert_eq!(collected.unwrap_err().kind(), io::ErrorKind::UnexpectedEof),
                "oversize" | "digest-mismatch" => {
                    assert_eq!(collected.unwrap_err().kind(), io::ErrorKind::InvalidData)
                }
                _ => collected.unwrap(),
            }
            assert_eq!(document.status, Status::Pass);
            assert_eq!(document.exit_code, 0);
            let expected_failure = match case {
                "oversize" => Some(("protocol", None, "ring log too large")),
                "digest-mismatch" => Some(("protocol", None, "runner stream length or digest mismatch")),
                "io" => Some(("io", None, "provider lookup failed")),
                "wrong-count" | "missing-events" => Some(("decode", None, "ring log event count mismatch")),
                "invalid-snapshot" => Some(("decode", None, "")),
                "tool-failed" => Some(("tool-failed", Some(1), "escape failed")),
                "text-write" => Some(("write", None, "")),
                _ => None,
            };
            if let Some((code, exit_code, message)) = expected_failure {
                assert_eq!(document.infra_events.len(), 1, "{case}");
                let failure = &document.infra_events[0];
                assert_eq!(failure.kind, "ringlog-failed", "{case}");
                assert_eq!(failure.step, "ringlog");
                let actual = failure.detail["message"].as_str().unwrap();
                assert!(!actual.is_empty(), "{case}");
                if !message.is_empty() {
                    assert_eq!(actual, message, "{case}");
                }
                assert_eq!(
                    failure.detail,
                    json!({"code":code, "exit_code":exit_code, "message":actual}),
                    "{case}"
                );
            }
            if matches!(case, "success" | "full") {
                assert!(
                    document.infra_events.is_empty(),
                    "{case}: {:?}",
                    document.infra_events[0].detail
                );
                assert_eq!(fs::read(state.tmp().join(&job).join(RAW)).unwrap(), raw);
                let text = fs::read_to_string(state.tmp().join(&job).join("evidence/guest/ringlog.txt")).unwrap();
                assert_eq!(text, decode(&raw).unwrap().1);
                let sha256 = crate::sha256(raw.as_slice()).unwrap();
                assert_eq!(
                    document.block["run"]["ring_log"],
                    json!({"path":"evidence/guest/ringlog.bin","sha256":sha256,"events":events})
                );
                assert_eq!(document.evidence.len(), 2);
                for entry in &document.evidence {
                    assert_eq!(entry.kind, "ringlog");
                    let path = state.tmp().join(&job).join(&entry.path);
                    assert_eq!(entry.sha256, crate::sha256_file(&path).unwrap());
                    assert_eq!(entry.bytes, fs::metadata(path).unwrap().len());
                }
            } else if matches!(
                case,
                "text-write" | "wrong-count" | "missing-events" | "invalid-snapshot"
            ) {
                assert_eq!(document.block["run"]["ring_log"], Value::Null);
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
                    "lost" => assert_eq!(document.infra_events[0].kind, "runner-lost"),
                    _ => assert!(expected_failure.is_some(), "{case}"),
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
