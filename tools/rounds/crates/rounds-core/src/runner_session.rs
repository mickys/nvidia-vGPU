//! Shared handshake messages for the host and guest runner (DESIGN §9.3).

use crate::runner_wire::{Frame, SCHEMA};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use std::io::{self, Read, Write};

pub const PROTOCOL: u64 = 1;

#[derive(Clone, Debug, Deserialize, Serialize, PartialEq, Eq)]
pub struct Hello {
    pub protocol: u64,
    pub runner_tool_id: String,
    pub runner_sha256: String,
    pub windows_build: String,
    pub boot_id: String,
    pub session_ids: SessionIds,
    pub work_volume: WorkVolume,
}

#[derive(Clone, Debug, Deserialize, Serialize, PartialEq, Eq)]
pub struct SessionIds {
    pub console: Option<u32>,
}

#[derive(Clone, Debug, Deserialize, Serialize, PartialEq, Eq)]
pub enum WorkVolume {
    W,
    C,
}

#[derive(Debug, Deserialize, Serialize, PartialEq, Eq)]
#[serde(rename_all = "kebab-case")]
pub enum ErrorCode {
    BadRequest,
    ProtocolMismatch,
    NotFound,
    AccessDenied,
    TooLarge,
    DigestMismatch,
    Timeout,
    NoInteractiveSession,
    NoProvider,
    Io,
    ToolFailed,
    Internal,
}

pub fn request(id: u64, op: &str, args: Value, timeout_ms: u64) -> Frame {
    Frame::Request(json!({"schema": SCHEMA, "id": id, "op": op, "args": args, "timeout_ms": timeout_ms}))
}

pub fn response(id: u64, result: Value) -> Frame {
    Frame::Response(json!({"schema": SCHEMA, "id": id, "ok": true, "result": result}))
}

pub fn refusal(id: u64, code: ErrorCode, message: &str, detail: Value) -> Frame {
    Frame::Response(json!({
        "schema": SCHEMA, "id": id, "ok": false,
        "error": {"code": code, "message": message, "detail": detail}
    }))
}

/// Performs the host half of hello. The caller must enforce the transport
/// deadline and discard the transport on any error.
pub fn host_hello(transport: &mut (impl Read + Write), host_tool_id: &str) -> io::Result<Hello> {
    host_hello_with_events(transport, host_tool_id, |_| Ok(()))
}

pub fn host_hello_with_events(
    transport: &mut (impl Read + Write),
    host_tool_id: &str,
    mut event: impl FnMut(Value) -> io::Result<()>,
) -> io::Result<Hello> {
    request(
        0,
        "hello",
        json!({"protocol": PROTOCOL, "host_tool_id": host_tool_id}),
        120_000,
    )
    .write(&mut *transport)?;
    transport.flush()?;
    let value = loop {
        match Frame::read(&mut *transport)? {
            Some(Frame::Event(value)) => event(value)?,
            Some(Frame::Response(value)) => break value,
            None => return Err(io::Error::new(io::ErrorKind::UnexpectedEof, "hello response missing")),
            _ => return Err(protocol_error("expected hello response")),
        }
    };
    if value["id"] != 0 {
        return Err(protocol_error("wrong hello response id"));
    }
    if value["ok"] == false && value["error"]["code"] == "protocol-mismatch" {
        return Err(protocol_error(format!(
            "hello protocol mismatch: host {PROTOCOL}, runner supports {}",
            value["error"]["detail"]["supported"]
        )));
    }
    if value["ok"] != true {
        return Err(protocol_error(format!("hello refused: {}", value["error"])));
    }
    let result = &value["result"];
    let protocol = result["protocol"]
        .as_u64()
        .ok_or_else(|| protocol_error("missing or invalid hello protocol"))?;
    if protocol != PROTOCOL {
        return Err(protocol_error(format!(
            "hello protocol mismatch: host {PROTOCOL}, runner {protocol}"
        )));
    }
    let hello: Hello = serde_json::from_value(result.clone()).map_err(protocol_error)?;
    let hex = |value: &str, len| {
        value.len() == len && value.bytes().all(|c| c.is_ascii_digit() || (b'a'..=b'f').contains(&c))
    };
    if !hex(&hello.boot_id, 32)
        || !hex(&hello.runner_sha256, 64)
        || result["session_ids"].get("console").is_none()
        || !hello
            .windows_build
            .split_once('.')
            .is_some_and(|(build, ubr)| build.parse::<u32>().is_ok() && ubr.parse::<u32>().is_ok())
    {
        return Err(protocol_error("invalid hello identity"));
    }
    Ok(hello)
}

/// Performs the runner half of hello. A false result means a refusal was
/// sent and the connection must end. A framing error sends nothing.
pub fn runner_hello(transport: &mut (impl Read + Write), hello: &Hello) -> io::Result<bool> {
    let value = match Frame::read(&mut *transport)? {
        Some(Frame::Request(value)) => value,
        None => return Ok(false),
        _ => return Err(protocol_error("expected hello request")),
    };
    if value["id"] != 0 || value["op"] != "hello" {
        return Err(protocol_error("expected hello at id 0"));
    }
    if !value["timeout_ms"].is_u64() {
        return Err(protocol_error("missing or invalid request timeout_ms"));
    }
    let valid_envelope = value.as_object().is_some_and(|object| object.len() == 5);
    let valid_args = value["args"].as_object().is_some_and(|object| {
        object.len() == 2 && value["args"]["protocol"] == PROTOCOL && value["args"]["host_tool_id"].is_string()
    });
    let (accepted, reply) = if value["args"]["protocol"] != PROTOCOL {
        (
            false,
            refusal(
                0,
                ErrorCode::ProtocolMismatch,
                "unsupported runner protocol",
                json!({"supported": [PROTOCOL]}),
            ),
        )
    } else if !valid_envelope || !valid_args {
        (
            false,
            refusal(
                0,
                ErrorCode::BadRequest,
                "invalid hello arguments or envelope",
                Value::Null,
            ),
        )
    } else {
        (
            true,
            response(0, serde_json::to_value(hello).map_err(io::Error::other)?),
        )
    };
    reply.write(&mut *transport)?;
    transport.flush()?;
    Ok(accepted)
}

pub fn protocol_error(message: impl std::fmt::Display) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, message.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn hello() -> Hello {
        Hello {
            protocol: PROTOCOL,
            runner_tool_id: "fixture-runner".into(),
            runner_sha256: "1".repeat(64),
            windows_build: "26100.1".into(),
            boot_id: "2".repeat(32),
            session_ids: SessionIds { console: None },
            work_volume: WorkVolume::W,
        }
    }

    struct Pipe {
        input: std::sync::mpsc::Receiver<Vec<u8>>,
        output: std::sync::mpsc::Sender<Vec<u8>>,
        buffered: std::io::Cursor<Vec<u8>>,
    }

    impl Read for Pipe {
        fn read(&mut self, bytes: &mut [u8]) -> io::Result<usize> {
            if self.buffered.position() == self.buffered.get_ref().len() as u64 {
                let frame = self
                    .input
                    .recv_timeout(std::time::Duration::from_secs(5))
                    .map_err(io::Error::other)?;
                self.buffered = std::io::Cursor::new(frame);
            }
            self.buffered.read(bytes)
        }
    }

    impl Write for Pipe {
        fn write(&mut self, bytes: &[u8]) -> io::Result<usize> {
            self.output.send(bytes.to_vec()).map_err(io::Error::other)?;
            Ok(bytes.len())
        }

        fn flush(&mut self) -> io::Result<()> {
            Ok(())
        }
    }

    #[test]
    fn hello_round_trip_and_host_rejects_other_version() {
        for protocol in [PROTOCOL, PROTOCOL + 1] {
            let (to_runner, runner_input) = std::sync::mpsc::channel();
            let (to_host, host_input) = std::sync::mpsc::channel();
            let mut runner = Pipe {
                input: runner_input,
                output: to_host,
                buffered: Default::default(),
            };
            let mut host = Pipe {
                input: host_input,
                output: to_runner,
                buffered: Default::default(),
            };

            std::thread::scope(|scope| {
                scope.spawn(move || {
                    let mut info = hello();
                    info.protocol = protocol;
                    assert!(runner_hello(&mut runner, &info).unwrap());
                });
                let result = host_hello(&mut host, "fixture-host");
                if protocol == PROTOCOL {
                    assert_eq!(result.unwrap(), hello());
                } else {
                    assert!(result.unwrap_err().to_string().contains("host 1, runner 2"));
                }
            });
        }
    }

    #[test]
    fn runner_refuses_other_version() {
        let mut bytes = Vec::new();
        request(0, "hello", json!({"protocol": 2, "host_tool_id": "fixture"}), 120_000)
            .write(&mut bytes)
            .unwrap();
        let boundary = bytes.len() as u64;
        let mut transport = std::io::Cursor::new(bytes);
        assert!(!runner_hello(&mut transport, &hello()).unwrap());
        transport.set_position(boundary);
        assert_eq!(
            Frame::read(&mut transport).unwrap(),
            Some(refusal(
                0,
                ErrorCode::ProtocolMismatch,
                "unsupported runner protocol",
                json!({"supported": [1]})
            ))
        );
    }
}

#[cfg(test)]
mod review_tests {
    use super::*;
    use std::io::Cursor;

    fn run_host(reply: Frame) -> io::Error {
        struct Transport(Cursor<Vec<u8>>);
        impl Read for Transport {
            fn read(&mut self, data: &mut [u8]) -> io::Result<usize> {
                self.0.read(data)
            }
        }
        impl Write for Transport {
            fn write(&mut self, data: &[u8]) -> io::Result<usize> {
                Ok(data.len())
            }
            fn flush(&mut self) -> io::Result<()> {
                Ok(())
            }
        }
        let mut bytes = Vec::new();
        reply.write(&mut bytes).unwrap();
        host_hello(&mut Transport(Cursor::new(bytes)), "fixture-host").unwrap_err()
    }

    fn fixture() -> Hello {
        Hello {
            protocol: 1,
            runner_tool_id: "fixture".into(),
            runner_sha256: "a".repeat(64),
            windows_build: "26100.1".into(),
            boot_id: "b".repeat(32),
            session_ids: SessionIds { console: None },
            work_volume: WorkVolume::C,
        }
    }

    fn run_runner(frame: Frame) -> io::Result<Option<Frame>> {
        let mut bytes = Vec::new();
        frame.write(&mut bytes).unwrap();
        let boundary = bytes.len() as u64;
        let mut transport = Cursor::new(bytes);
        runner_hello(&mut transport, &fixture())?;
        transport.set_position(boundary);
        Frame::read(&mut transport)
    }

    #[test]
    fn host_checks_response_id_and_both_mismatch_shapes() {
        let result = serde_json::to_value(fixture()).unwrap();
        assert_eq!(run_host(response(1, result)).to_string(), "wrong hello response id");
        let err = run_host(response(0, json!({"protocol":2,"future":[]})));
        assert_eq!(err.to_string(), "hello protocol mismatch: host 1, runner 2");
        let err = run_host(refusal(
            0,
            ErrorCode::ProtocolMismatch,
            "unsupported",
            json!({"supported":[2,3]}),
        ));
        assert_eq!(
            err.to_string(),
            "hello protocol mismatch: host 1, runner supports [2,3]"
        );
    }

    #[test]
    fn runner_checks_op_id_and_shape_after_version() {
        let args = json!({"protocol":1,"host_tool_id":"fixture"});
        for frame in [
            request(0, "exec", args.clone(), 42),
            request(1, "hello", args.clone(), 42),
        ] {
            assert_eq!(run_runner(frame).unwrap_err().kind(), io::ErrorKind::InvalidData);
        }
        assert_eq!(
            run_runner(request(0, "hello", args.clone(), 42)).unwrap(),
            Some(response(0, serde_json::to_value(fixture()).unwrap()))
        );
        let Frame::Request(mut extra) = request(0, "hello", args, 42) else {
            unreachable!()
        };
        extra["extra"] = true.into();
        let Some(Frame::Response(value)) = run_runner(Frame::Request(extra)).unwrap() else {
            panic!("expected response");
        };
        assert_eq!(value["error"]["code"], "bad-request");
        let Some(Frame::Response(value)) =
            run_runner(request(0, "hello", json!({"protocol":2,"future":[]}), 42)).unwrap()
        else {
            panic!("expected response");
        };
        assert_eq!(value["error"]["code"], "protocol-mismatch");
        assert_eq!(value["error"]["detail"]["supported"], json!([1]));
    }
}

#[cfg(test)]
mod hello_events {
    use super::*;
    use std::io::Cursor;

    struct Scripted(Cursor<Vec<u8>>);
    impl Read for Scripted {
        fn read(&mut self, data: &mut [u8]) -> io::Result<usize> {
            self.0.read(data)
        }
    }
    impl Write for Scripted {
        fn write(&mut self, data: &[u8]) -> io::Result<usize> {
            Ok(data.len())
        }
        fn flush(&mut self) -> io::Result<()> {
            Ok(())
        }
    }

    #[test]
    fn logs_pre_hello_event_and_classifies_clean_eof() {
        let event = json!({"schema":SCHEMA,"id":null,"event":"log","at_utc":"2026-12-03T00:00:00Z","level":"info","message":"fixture"});
        let mut bytes = Vec::new();
        Frame::Event(event.clone()).write(&mut bytes).unwrap();
        let mut transport = Scripted(Cursor::new(bytes));
        let mut observed = Vec::new();
        let error = host_hello_with_events(&mut transport, "host", |value| {
            observed.push(value);
            Ok(())
        })
        .unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::UnexpectedEof);
        assert_eq!(observed, vec![event]);
    }
}
