#![cfg(unix)]

mod firefox_checkpoint;
use rounds_core::runner_client::{Client, Transfers};
use rounds_core::runner_session::{ErrorCode, Hello, SessionIds, WorkVolume, request};
use rounds_core::runner_wire::{Frame, MAX_DATA_PAYLOAD};
use rounds_runner::{
    Browser, BrowserLauncher, BrowserStart, DesktopObservation, Exec, Execution, Failure, Output, Platform, Reply,
    Screenshot, Session, Upload, serve,
};
use serde_json::{Value, json};
use sha2::{Digest, Sha256};
use std::io::{self, Cursor, Read, Write};
use std::sync::mpsc::{self, Receiver, Sender};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

const WAIT: Duration = Duration::from_secs(5);

#[derive(Default)]
struct Fixture {
    file: Arc<Mutex<Vec<u8>>>,
    shutdown: bool,
    capture: Option<Vec<u8>>,
    browser: Option<u64>,
    session_ended: Arc<Mutex<bool>>,
    wait_probe: Option<(Sender<()>, Receiver<()>)>,
    host_lost: bool,
    fake_lifetime: bool,
    launched: Option<(Instant, Duration, Duration)>,
    hwnd: Option<u64>,
}

struct Pending(Vec<u8>, Arc<Mutex<Vec<u8>>>);
impl Write for Pending {
    fn write(&mut self, data: &[u8]) -> io::Result<usize> {
        self.0.write(data)
    }

    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

impl Upload for Pending {
    fn commit(self: Box<Self>) -> Result<(), Failure> {
        *self.1.lock().unwrap() = self.0;
        Ok(())
    }
}

impl Platform for Fixture {
    fn exec(
        &mut self,
        args: Exec,
        input: Option<Vec<u8>>,
        started: Instant,
        timeout: Duration,
        output: &dyn Output,
    ) -> Result<Execution, Failure> {
        assert!(started.elapsed() < timeout);
        let session = match args.session {
            Session::System => b"system".to_vec(),
            Session::Interactive => b"interactive".to_vec(),
        };
        for bytes in input.as_deref().unwrap_or(&session).chunks(MAX_DATA_PAYLOAD) {
            output.chunk(1, bytes)?;
        }
        output.chunk(1, &[])?;
        output.chunk(2, &[0, 255, 10])?;
        output.chunk(2, &[])?;
        Ok(Execution {
            pid: None,
            exit_code: 0xc0000005,
            watchdog_expired: false,
            stdout: Vec::new(),
            stderr: Vec::new(),
            stdout_truncated: false,
            stderr_truncated: false,
        })
    }

    fn browser_start(
        &mut self,
        id: u64,
        args: BrowserStart,
        received: Instant,
        timeout: Duration,
    ) -> Result<BrowserLauncher, Failure> {
        assert_eq!(args.browser, Browser::Firefox);
        assert_eq!(args.path, FIREFOX_IMAGE);
        assert_eq!(args.args, [FIREFOX_URL]);
        assert_eq!(args.cwd, FIREFOX_CWD);
        assert!(args.env.is_empty());
        assert!(received.elapsed() < timeout);
        assert_eq!(timeout, Duration::from_secs(1));
        assert_eq!(args.lifetime_ms, 10_000);
        self.browser = Some(id);
        self.launched = Some((received, timeout, Duration::from_millis(args.lifetime_ms)));
        Ok(BrowserLauncher {
            session_id: 3,
            image: args.path,
            pid: 40,
            birth_filetime: 500,
        })
    }

    fn browser_terminal(
        &mut self,
        start_id: u64,
        stop: bool,
        _: Instant,
        _: Duration,
    ) -> Result<rounds_runner::ManagedTerminal, Failure> {
        if self.browser != Some(start_id) {
            return Err(Failure::new(ErrorCode::NotFound, "unknown browser start"));
        }
        if let Some((entered, connected)) = &self.wait_probe {
            let (_send, receive) = mpsc::channel::<()>();
            entered.send(()).unwrap();
            let start = Instant::now();
            return rounds_runner::portable::wait_managed(
                &receive,
                || Duration::from_secs(3).saturating_sub(start.elapsed()),
                || match connected.try_recv() {
                    Err(mpsc::TryRecvError::Disconnected) => {
                        self.host_lost = true;
                        Err(io::ErrorKind::BrokenPipe.into())
                    }
                    _ => Ok(()),
                },
            )
            .map(|()| unreachable!());
        }
        let forced_by_lifetime = if self.fake_lifetime {
            let (started, start_budget, lifetime) = self.launched.unwrap();
            let deadline = started + lifetime;
            let running = || self.browser == Some(start_id);
            assert!(!rounds_runner::portable::managed_tree_expired(
                started + start_budget + Duration::from_millis(1),
                deadline,
                running,
            ));
            rounds_runner::portable::managed_tree_expired(deadline, deadline, running)
        } else {
            false
        };
        self.browser = None;
        Ok(rounds_runner::ManagedTerminal {
            output: Execution {
                pid: None,
                exit_code: 0,
                watchdog_expired: false,
                stdout: b"browser stdout".to_vec(),
                stderr: b"browser stderr".to_vec(),
                stdout_truncated: false,
                stderr_truncated: false,
            },
            forced: stop || forced_by_lifetime,
            evidence_dir: String::new(),
            evidence: vec![],
        })
    }

    fn terminal_session_lost(&self) -> bool {
        self.host_lost
    }

    fn desktop_observe(&mut self, observation: DesktopObservation, _: Instant, _: Duration) -> Result<Value, Failure> {
        use rounds_core::managed_browser::{
            ActivityObservation, BrowserProcesses, ModuleObservation, Monitor, ObservationStamp, ObservedLauncher,
            ObservedProcess, ProcessObservation,
        };
        let stamp = || ObservationStamp {
            boot_id: hello().boot_id,
            session_id: 3,
            utc: "2026-12-03T00:00:00Z".into(),
        };
        let root = || ObservedProcess {
            pid: 41,
            parent: 40,
            birth_filetime: 501,
            image: r"C:\Firefox\firefox.exe".into(),
            role: "root".into(),
            command: r#"C:\Firefox\firefox.exe -profile "C:\profile""#.into(),
        };
        let processes = || BrowserProcesses {
            launcher: ObservedLauncher {
                identity: BrowserLauncher {
                    session_id: 3,
                    image: root().image,
                    pid: 40,
                    birth_filetime: 500,
                },
                parent: 1,
                role: "launcher".into(),
            },
            root: root(),
            related: Vec::new(),
            profile: r"C:\profile".into(),
        };
        match observation {
            DesktopObservation::Processes { start_id } if self.browser == Some(start_id) => {
                Ok(json!(ProcessObservation {
                    stamp: stamp(),
                    processes: processes()
                }))
            }
            DesktopObservation::Modules {
                start_id,
                pid: 41,
                birth_filetime: 501,
            } if self.browser == Some(start_id) => Ok(json!(ModuleObservation {
                stamp: stamp(),
                process: root(),
                modules: Vec::new()
            })),
            DesktopObservation::Activity { start_id } if self.browser == Some(start_id) => {
                let stamp = stamp();
                Ok(json!(ActivityObservation {
                    engine_utc: stamp.utc.clone(),
                    stamp,
                    processes: processes(),
                    display: Monitor {
                        device: "DISPLAY2".into(),
                        x: 0,
                        y: 0,
                        width: 1,
                        height: 1
                    },
                    dxgi: Vec::new(),
                    gpu_engine: Vec::new()
                }))
            }
            DesktopObservation::Window { start_id } if self.browser == Some(start_id) => {
                Ok(rounds_runner::qualification::window_handles(self.hwnd.unwrap_or(41)))
            }
            DesktopObservation::Invoke { start_id, hwnd } if self.browser == Some(start_id) => {
                if self.hwnd.is_some_and(|current| current != hwnd) {
                    return Err(Failure::new(ErrorCode::NotFound, "stale HWND"));
                }
                let (pid, birth, live) = match hwnd {
                    41 | 45 => (41, 501, true),
                    42 => (41, 502, true),
                    43 => (45, 501, true),
                    _ => (41, 501, false),
                };
                rounds_runner::qualification::verify_window_owner(pid, birth, 41, 501, live)?;
                if self.hwnd.is_some() {
                    self.hwnd = Some(45);
                }
                Ok(json!({"invoked":true,"utc":"2026-12-03T00:00:00Z"}))
            }
            _ => Err(Failure::new(ErrorCode::NotFound, "unknown process birth")),
        }
    }

    fn session_ended(&mut self) {
        self.browser = None;
        *self.session_ended.lock().unwrap() = true;
    }

    fn open_put(&mut self, path: &str) -> Result<Box<dyn Upload>, Failure> {
        if path != "fixture" {
            return Err(Failure::new(ErrorCode::AccessDenied, "fixture path refused"));
        }
        Ok(Box::new(Pending(Vec::new(), Arc::clone(&self.file))))
    }

    fn operation(&mut self, _: u64, op: &str, args: Value, _: Instant, _: Duration) -> Result<Reply, Failure> {
        match op {
            "get" => Ok(Reply {
                result: json!({}),
                payload: Some(Box::new(io::Cursor::new(self.file.lock().unwrap().clone()))),
            }),
            "screenshot" if let Some(png) = self.capture.take() => {
                let selector: Screenshot = serde_json::from_value(args).unwrap();
                assert_eq!(selector.display.as_deref(), Some("DISPLAY2"));
                Ok(Reply {
                    result: json!({"width":1,"height":1,"format":"png"}),
                    payload: Some(Box::new(Cursor::new(png))),
                })
            }
            "screenshot" => Ok(Reply {
                result: json!({}),
                payload: Some(Box::new(b"prefix".as_slice().chain(BrokenPayload))),
            }),
            "hash" => Ok(json!({"files": []}).into()),
            "base_browser_pin" => rounds_runner::file_policy::base_browser_pin(args, |path| {
                Ok(json!({"file":{"path":path,"bytes":123,"sha256":"a".repeat(64)}}))
            })
            .map(Reply::from),
            _ => Err(Failure::new(ErrorCode::BadRequest, "unsupported test operation")),
        }
    }

    fn shutdown(&mut self) -> Result<(), Failure> {
        self.shutdown = true;
        Ok(())
    }

    fn utc_now(&self) -> String {
        "2026-12-03T00:00:00Z".into()
    }
}

struct BrokenPayload;
impl Read for BrokenPayload {
    fn read(&mut self, _: &mut [u8]) -> io::Result<usize> {
        Err(io::Error::other("fixture read failure"))
    }
}

struct Pipe {
    incoming: Receiver<Vec<u8>>,
    outgoing: Sender<Vec<u8>>,
    buffered: Cursor<Vec<u8>>,
}

impl Read for Pipe {
    fn read(&mut self, data: &mut [u8]) -> io::Result<usize> {
        if self.buffered.position() == self.buffered.get_ref().len() as u64 {
            self.buffered = match self.incoming.recv_timeout(WAIT) {
                Ok(bytes) => Cursor::new(bytes),
                Err(mpsc::RecvTimeoutError::Disconnected) => return Ok(0),
                Err(mpsc::RecvTimeoutError::Timeout) => return Err(io::ErrorKind::TimedOut.into()),
            };
        }
        self.buffered.read(data)
    }
}

impl Write for Pipe {
    fn write(&mut self, data: &[u8]) -> io::Result<usize> {
        self.outgoing
            .send(data.to_vec())
            .map_err(|_| io::ErrorKind::BrokenPipe)?;
        Ok(data.len())
    }

    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

fn pair() -> (Pipe, Pipe) {
    let (to_runner, runner) = mpsc::channel();
    let (to_host, host) = mpsc::channel();
    (
        Pipe {
            incoming: host,
            outgoing: to_runner,
            buffered: Cursor::default(),
        },
        Pipe {
            incoming: runner,
            outgoing: to_host,
            buffered: Cursor::default(),
        },
    )
}

fn hello() -> Hello {
    Hello {
        protocol: 1,
        runner_tool_id: "fixture".into(),
        runner_sha256: "a".repeat(64),
        windows_build: "26100.1".into(),
        boot_id: "b".repeat(32),
        session_ids: SessionIds { console: Some(2) },
        work_volume: WorkVolume::W,
    }
}

fn stdin_meta(data: &[u8]) -> Value {
    json!({"sha256":format!("{:x}",Sha256::digest(data)),"bytes":data.len()})
}

fn exec_args(session: &str, stdin: Value) -> Value {
    json!({"path":"fixture","args":[],"env":{},"cwd":"fixture","session":session,"stdin":stdin})
}

#[test]
fn ordinary_session_refuses_caller_selected_browser_files() {
    let (host, mut guest) = pair();
    std::thread::scope(|scope| {
        let runner = scope.spawn(move || serve(&mut guest, &hello(), &mut Fixture::default()).unwrap());
        let mut client = Client::connect(host, "host", |_| Ok(())).unwrap();
        let other = r"C:\Program Files\Other\msedge.exe";
        let fixture = include_str!("../../../tests/fixtures/base/fake-recipe.toml");
        let text = format!(
            "{fixture}\n[browsers.edge]\npath = '{other}'\nsha256 = '{}'\n",
            "a".repeat(64)
        );
        let recipe = rounds_core::base::recipe::Recipe::parse("test", &text).unwrap();
        let canonical = String::from_utf8(recipe.canonical().unwrap()).unwrap();
        let installed = r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe";
        for (args, code) in [
            (
                json!({"browser":"edge","path":installed,"recipe":canonical}),
                ErrorCode::BadRequest,
            ),
            (json!({"browser":"edge","path":other}), ErrorCode::AccessDenied),
        ] {
            let refusal = client
                .call("base_browser_pin", args, 3000, Transfers::default(), |_| Ok(()))
                .unwrap()
                .unwrap_err();
            assert_eq!(refusal.code, code);
        }
        let measured = client
            .call(
                "base_browser_pin",
                json!({"browser":"edge","path":installed}),
                3000,
                Transfers::default(),
                |_| Ok(()),
            )
            .unwrap()
            .unwrap();
        assert_eq!(measured["file"]["path"], installed);
        drop(client);
        runner.join().unwrap();
    });
}

#[test]
fn exact_exit_code_and_session_selection() {
    let (host, mut guest) = pair();
    std::thread::scope(|scope| {
        let runner = scope.spawn(move || serve(&mut guest, &hello(), &mut Fixture::default()).unwrap());
        let mut client = Client::connect(host, "host", |_| Ok(())).unwrap();
        for session in ["system", "interactive"] {
            let mut stdout = Vec::new();
            let mut stderr = Vec::new();
            let result = client
                .call(
                    "exec",
                    exec_args(session, Value::Null),
                    3000,
                    Transfers {
                        stdout: Some(&mut stdout),
                        stderr: Some(&mut stderr),
                        ..Default::default()
                    },
                    |_| Ok(()),
                )
                .unwrap()
                .unwrap();
            assert_eq!(result["exit_code"], 3221225477u32);
            assert_eq!(stdout, session.as_bytes());
            assert_eq!(stderr, [0, 255, 10]);
        }
        drop(client);
        runner.join().unwrap();
    });
}

#[test]
fn upload_timeout_and_refusal_drain_before_next_request() {
    let (host, mut guest) = pair();
    std::thread::scope(|scope| {
        scope.spawn(move || serve(&mut guest, &hello(), &mut Fixture::default()).unwrap());
        let mut client = Client::connect(host, "host", |_| Ok(())).unwrap();
        let data = vec![0x81; MAX_DATA_PAYLOAD + 21];
        let mut input = data.as_slice();
        let reply = client
            .call(
                "exec",
                exec_args("system", stdin_meta(&data)),
                0,
                Transfers {
                    upload: Some(&mut input),
                    ..Default::default()
                },
                |_| Ok(()),
            )
            .unwrap()
            .unwrap_err();
        assert_eq!(reply.code, ErrorCode::Timeout);
        let mut input = data.as_slice();
        let reply = client
            .call(
                "exec",
                exec_args("invalid", stdin_meta(&data)),
                3000,
                Transfers {
                    upload: Some(&mut input),
                    ..Default::default()
                },
                |_| Ok(()),
            )
            .unwrap()
            .unwrap_err();
        assert_eq!(reply.code, ErrorCode::BadRequest);
        let mut input = data.as_slice();
        let mut output = Vec::new();
        client
            .call(
                "exec",
                exec_args("interactive", stdin_meta(&data)),
                3000,
                Transfers {
                    upload: Some(&mut input),
                    stdout: Some(&mut output),
                    ..Default::default()
                },
                |_| Ok(()),
            )
            .unwrap()
            .unwrap();
        assert_eq!(output, data);
        let mut denied = stdin_meta(&data);
        denied["guest_path"] = "denied".into();
        let mut input = data.as_slice();
        let reply = client
            .call(
                "put",
                denied,
                3000,
                Transfers {
                    upload: Some(&mut input),
                    ..Default::default()
                },
                |_| Ok(()),
            )
            .unwrap()
            .unwrap_err();
        assert_eq!(reply.code, ErrorCode::AccessDenied);
        client
            .call(
                "hash",
                json!({"guest_paths":[]}),
                3000,
                Transfers::default(),
                |_| Ok(()),
            )
            .unwrap()
            .unwrap();
    });
}

#[test]
fn put_get_digest_and_shutdown() {
    let (host, mut guest) = pair();
    std::thread::scope(|scope| {
        let runner = scope.spawn(move || {
            let mut platform = Fixture::default();
            serve(&mut guest, &hello(), &mut platform).unwrap();
            assert!(platform.shutdown);
        });
        let mut client = Client::connect(host, "host", |_| Ok(())).unwrap();
        for payload in [Vec::new(), vec![1; MAX_DATA_PAYLOAD + 1]] {
            let mut args = stdin_meta(&payload);
            args["guest_path"] = "fixture".into();
            let mut input = payload.as_slice();
            client
                .call(
                    "put",
                    args.clone(),
                    3000,
                    Transfers {
                        upload: Some(&mut input),
                        ..Default::default()
                    },
                    |_| Ok(()),
                )
                .unwrap()
                .unwrap();
            args["sha256"] = "bogus".into();
            let mut input = payload.as_slice();
            let refusal = client
                .call(
                    "put",
                    args,
                    3000,
                    Transfers {
                        upload: Some(&mut input),
                        ..Default::default()
                    },
                    |_| Ok(()),
                )
                .unwrap()
                .unwrap_err();
            assert_eq!(refusal.code, ErrorCode::DigestMismatch);
            let mut output = Vec::new();
            client
                .call(
                    "get",
                    json!({"guest_path":"fixture","max_bytes":payload.len()}),
                    3000,
                    Transfers {
                        payload: Some(&mut output),
                        ..Default::default()
                    },
                    |_| Ok(()),
                )
                .unwrap()
                .unwrap();
            assert_eq!(output, payload);
        }
        let mut events = Vec::new();
        let result = client
            .call(
                "power",
                json!({"action":"shutdown"}),
                3000,
                Transfers::default(),
                |event| {
                    events.push(event);
                    Ok(())
                },
            )
            .unwrap()
            .unwrap();
        assert_eq!(result, json!({"accepted":true}));
        assert_eq!(events.len(), 1);
        assert_eq!(events[0]["event"], "session-closing");
        assert_eq!(events[0]["reason"], "power");
        assert!(
            client
                .call("hash", json!({}), 1000, Transfers::default(), |_| Ok(()))
                .is_err()
        );
        runner.join().unwrap();
    });
}

#[test]
fn protocol_error_event_on_non_hello() {
    let (mut host, mut guest) = pair();
    std::thread::scope(|scope| {
        scope.spawn(move || {
            let error = serve(&mut guest, &hello(), &mut Fixture::default()).unwrap_err();
            assert_eq!(error.kind(), io::ErrorKind::InvalidData);
        });
        request(0, "get", json!({}), 3000).write(&mut host).unwrap();
        let Some(Frame::Event(event)) = Frame::read(host).unwrap() else {
            panic!("missing event");
        };
        assert_eq!(event["event"], "session-closing");
        assert_eq!(event["reason"], "protocol-error");
    });
}

#[derive(Default)]
struct PendingReadPort {
    input: Cursor<Vec<u8>>,
    output: Vec<u8>,
    reaped: bool,
}

impl Read for PendingReadPort {
    fn read(&mut self, data: &mut [u8]) -> io::Result<usize> {
        let bytes = self.input.read(data)?;
        if bytes != 0 {
            return Ok(bytes);
        }
        let mut cancel_and_reap = || self.reaped = true;
        rounds_runner::portable::check_pending_read(Ok(true), &mut cancel_and_reap)
            .expect("idle host is still connected");
        assert!(!self.reaped, "an idle connected host keeps its pending read");
        rounds_runner::portable::check_pending_read(Ok(false), || self.reaped = true)?;
        panic!("a disconnected host cannot keep its pending read");
    }
}

impl Write for PendingReadPort {
    fn write(&mut self, data: &[u8]) -> io::Result<usize> {
        self.output.write(data)
    }

    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

#[test]
fn pending_read_disconnect_cleans_up_and_allows_fresh_hello() {
    let identity = hello();
    for _ in 0..2 {
        let mut port = PendingReadPort::default();
        request(0, "hello", json!({"protocol":1,"host_tool_id":"host"}), 120000)
            .write(port.input.get_mut())
            .unwrap();
        let mut fixture = Fixture {
            browser: Some(1),
            ..Fixture::default()
        };
        let error = serve(&mut port, &identity, &mut fixture).unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::BrokenPipe);
        assert!(port.reaped);
        assert!(*fixture.session_ended.lock().unwrap());
        assert_eq!(fixture.browser, None);

        let mut output = port.output.as_slice();
        let Some(Frame::Response(reply)) = Frame::read(&mut output).unwrap() else {
            panic!("missing hello reply");
        };
        assert_eq!(reply["id"], 0);
        assert_eq!(reply["ok"], true);
        assert_eq!(reply["result"]["boot_id"], identity.boot_id);
        assert!(output.is_empty());
    }
}

#[test]
fn active_session_rejects_repeated_hello_with_next_id() {
    let (mut host, mut guest) = pair();
    let hello_args = json!({"protocol":1,"host_tool_id":"host"});
    std::thread::scope(|scope| {
        let runner = scope.spawn(move || serve(&mut guest, &hello(), &mut Fixture::default()));
        request(0, "hello", hello_args.clone(), 120000)
            .write(&mut host)
            .unwrap();
        assert!(matches!(Frame::read(&mut host).unwrap(), Some(Frame::Response(reply)) if reply["ok"] == true));

        request(1, "hello", hello_args, 120000).write(&mut host).unwrap();
        let Some(Frame::Event(event)) = Frame::read(&mut host).unwrap() else {
            panic!("missing protocol-error event");
        };
        assert_eq!(event["event"], "session-closing");
        assert_eq!(event["reason"], "protocol-error");
        assert_eq!(runner.join().unwrap().unwrap_err().kind(), io::ErrorKind::InvalidData);
        assert!(Frame::read(&mut host).unwrap().is_none());
    });
}

#[test]
fn malformed_stdin_shapes_keep_session_in_sync() {
    let (host, mut guest) = pair();
    std::thread::scope(|scope| {
        scope.spawn(move || serve(&mut guest, &hello(), &mut Fixture::default()).unwrap());
        let mut client = Client::connect(host, "host", |_| Ok(())).unwrap();
        for bad in [json!({"sha256":5}), json!("abc"), json!([])] {
            let mut input = b"discard me".as_slice();
            let upload = if bad.is_object() {
                Some(&mut input as &mut dyn Read)
            } else {
                None
            };
            let refused = client
                .call(
                    "exec",
                    exec_args("system", bad),
                    1000,
                    Transfers {
                        upload,
                        ..Default::default()
                    },
                    |_| Ok(()),
                )
                .unwrap()
                .unwrap_err();
            assert_eq!(refused.code, ErrorCode::BadRequest);
            client
                .call("hash", json!({}), 1000, Transfers::default(), |_| Ok(()))
                .unwrap()
                .unwrap();
        }
    });
}

#[test]
fn bad_timeout_is_a_protocol_error() {
    let (mut host, mut guest) = pair();
    std::thread::scope(|scope| {
        scope.spawn(move || {
            assert_eq!(
                serve(&mut guest, &hello(), &mut Fixture::default()).unwrap_err().kind(),
                io::ErrorKind::InvalidData
            )
        });
        let Frame::Request(mut frame) = request(0, "hello", json!({"protocol":1,"host_tool_id":"host"}), 1000) else {
            unreachable!()
        };
        frame["timeout_ms"] = json!(-1);
        Frame::Request(frame).write(&mut host).unwrap();
        let Some(Frame::Event(event)) = Frame::read(host).unwrap() else {
            panic!("missing closing event");
        };
        assert_eq!(event["reason"], "protocol-error");
    });
}

#[test]
fn wrong_upload_direction_closes_session() {
    let (mut host, mut guest) = pair();
    std::thread::scope(|scope| {
        scope.spawn(move || {
            assert_eq!(
                serve(&mut guest, &hello(), &mut Fixture::default()).unwrap_err().kind(),
                io::ErrorKind::InvalidData
            )
        });
        rounds_core::runner_session::host_hello(&mut host, "host").unwrap();
        request(
            1,
            "put",
            json!({"guest_path":"fixture","sha256":"bogus","bytes":0}),
            1000,
        )
        .write(&mut host)
        .unwrap();
        Frame::Data {
            request_id: 1,
            stream: 3,
            sequence: 0,
            bytes: Vec::new(),
        }
        .write(&mut host)
        .unwrap();
        let Some(Frame::Event(event)) = Frame::read(host).unwrap() else {
            panic!("missing closing event");
        };
        assert_eq!(event["reason"], "protocol-error");
    });
}

#[test]
fn rejects_sequence_gaps_repeats_and_data_after_end() {
    for sequences in [
        vec![(1, b"x".as_slice())],
        vec![(0, b"x"), (0, b"y")],
        vec![(0, b""), (1, b"x")],
    ] {
        let (mut host, mut guest) = pair();
        std::thread::scope(|scope| {
            scope.spawn(move || {
                assert_eq!(
                    serve(&mut guest, &hello(), &mut Fixture::default()).unwrap_err().kind(),
                    io::ErrorKind::InvalidData
                );
            });
            rounds_core::runner_session::host_hello(&mut host, "host").unwrap();
            request(
                1,
                "put",
                json!({"guest_path":"fixture","sha256":"bogus","bytes":2}),
                1000,
            )
            .write(&mut host)
            .unwrap();
            for (sequence, data) in sequences {
                Frame::Data {
                    request_id: 1,
                    stream: 0,
                    sequence,
                    bytes: data.into(),
                }
                .write(&mut host)
                .unwrap();
            }
            let mut frame = Frame::read(&mut host).unwrap();
            if matches!(frame, Some(Frame::Response(_))) {
                frame = Frame::read(&mut host).unwrap();
            }
            let Some(Frame::Event(event)) = frame else {
                panic!("missing closing event")
            };
            assert_eq!(event["reason"], "protocol-error");
            assert!(Frame::read(&mut host).unwrap().is_none());
        });
    }
}

#[test]
fn requires_sequential_requests() {
    for wrong in [1, 3] {
        let (mut host, mut guest) = pair();
        std::thread::scope(|scope| {
            scope.spawn(move || {
                assert_eq!(
                    serve(&mut guest, &hello(), &mut Fixture::default()).unwrap_err().kind(),
                    io::ErrorKind::InvalidData
                );
            });
            rounds_core::runner_session::host_hello(&mut host, "host").unwrap();
            request(1, "hash", json!({}), 1000).write(&mut host).unwrap();
            let Some(Frame::Response(reply)) = Frame::read(&mut host).unwrap() else {
                panic!("missing hash response")
            };
            assert_eq!(reply["id"], 1);
            request(wrong, "hash", json!({}), 1000).write(&mut host).unwrap();
            let Some(Frame::Event(event)) = Frame::read(host).unwrap() else {
                panic!("missing closing event")
            };
            assert_eq!(event["reason"], "protocol-error");
        });
    }
}

#[test]
fn stdin_cap_and_digest_are_checked_after_drain() {
    let (host, mut guest) = pair();
    std::thread::scope(|scope| {
        scope.spawn(move || serve(&mut guest, &hello(), &mut Fixture::default()).unwrap());
        let mut client = Client::connect(host, "host", |_| Ok(())).unwrap();
        for (meta, code) in [
            (
                json!({"bytes":64 * 1024 * 1024 + 1,"sha256":"a".repeat(64)}),
                ErrorCode::TooLarge,
            ),
            (stdin_meta(b"b"), ErrorCode::DigestMismatch),
        ] {
            let refusal = client
                .call(
                    "exec",
                    exec_args("system", meta),
                    1000,
                    Transfers {
                        upload: Some(&mut b"a".as_slice()),
                        ..Default::default()
                    },
                    |_| Ok(()),
                )
                .unwrap()
                .unwrap_err();
            assert_eq!(refusal.code, code);
            client
                .call("hash", json!({}), 1000, Transfers::default(), |_| Ok(()))
                .unwrap()
                .unwrap();
        }
    });
}

#[test]
fn rejects_lying_transfer_results() {
    use rounds_core::runner_client::send_stream;
    use rounds_core::runner_session::{response, runner_hello};
    for op in ["put", "get"] {
        for field in ["sha256", "bytes"] {
            let (host, mut guest) = pair();
            std::thread::scope(|scope| {
                scope.spawn(move || {
                    assert!(runner_hello(&mut guest, &hello()).unwrap());
                    assert!(matches!(Frame::read(&mut guest).unwrap(), Some(Frame::Request(_))));
                    if op == "put" {
                        for sequence in 0..=1 {
                            let Some(Frame::Data {
                                bytes,
                                sequence: actual,
                                ..
                            }) = Frame::read(&mut guest).unwrap()
                            else {
                                panic!("missing upload")
                            };
                            assert_eq!(actual, sequence);
                            assert_eq!(bytes, if sequence == 0 { b"data".as_slice() } else { b"" });
                        }
                    } else {
                        send_stream(&mut guest, 1, 0, b"data".as_slice()).unwrap();
                    }
                    let mut result = stdin_meta(b"data");
                    result[field] = if field == "sha256" {
                        json!("0".repeat(64))
                    } else {
                        json!(5)
                    };
                    response(1, result).write(guest).unwrap();
                });
                let mut client = Client::connect(host, "host", |_| Ok(())).unwrap();
                let mut data = b"data".as_slice();
                let error = client
                    .call(
                        op,
                        json!({}),
                        1000,
                        Transfers {
                            upload: (op == "put").then_some(&mut data),
                            ..Default::default()
                        },
                        |_| Ok(()),
                    )
                    .unwrap_err();
                assert_eq!(error.kind(), io::ErrorKind::InvalidData);
                assert!(error.to_string().contains("length or digest mismatch"));
            });
        }
    }
}

#[test]
fn interactive_exec_followed_by_typed_screenshot() {
    let (host, mut guest) = pair();
    let mut expected = Vec::new();
    rounds_core::png::write_bgrx(&mut expected, 1, 1, &[10, 20, 30, 0]).unwrap();
    let mut fixture = Fixture {
        capture: Some(expected.clone()),
        ..Default::default()
    };
    std::thread::scope(|scope| {
        scope.spawn(move || serve(&mut guest, &hello(), &mut fixture).unwrap());
        let mut client = Client::connect(host, "host", |_| Ok(())).unwrap();
        let mut stdout = Vec::new();
        client
            .call(
                "exec",
                exec_args("interactive", Value::Null),
                1000,
                Transfers {
                    stdout: Some(&mut stdout),
                    ..Default::default()
                },
                |_| Ok(()),
            )
            .unwrap()
            .unwrap();
        assert_eq!(stdout, b"interactive");
        let bad = client
            .call(
                "screenshot",
                json!({"path":"ignored"}),
                1000,
                Transfers::default(),
                |_| Ok(()),
            )
            .unwrap()
            .unwrap_err();
        assert_eq!(bad.code, ErrorCode::BadRequest);
        let mut png = Vec::new();
        let args = serde_json::to_value(Screenshot {
            display: Some("DISPLAY2".into()),
        })
        .unwrap();
        assert_eq!(args, json!({"display":"DISPLAY2"}));
        let reply = client
            .call(
                "screenshot",
                args,
                1000,
                Transfers {
                    payload: Some(&mut png),
                    ..Default::default()
                },
                |_| Ok(()),
            )
            .unwrap()
            .unwrap();
        assert_eq!(reply["format"], "png");
        assert_eq!(reply["width"], 1);
        assert_eq!(reply["height"], 1);
        assert_eq!(png, expected);
    });
}

const FIREFOX_URL: &str = "file:///W:/rounds/media/job/firefox-attempt/angle.html?webgl=2&capture=firefox&run=0123456789abcdef0123456789abcdef";
const FIREFOX_IMAGE: &str = r"C:\Program Files\Mozilla Firefox\firefox.exe";
const FIREFOX_CWD: &str = r"W:\rounds\media\job\firefox-attempt";

fn firefox_start() -> Value {
    rounds_core::managed_browser::firefox_start_request(
        FIREFOX_IMAGE,
        &"ab".repeat(32),
        10_000,
        &[FIREFOX_URL.into()],
        FIREFOX_CWD,
    )
}

#[test]
fn managed_browser_rejects_caller_environment_and_non_workload_args() {
    let (host, mut guest) = pair();
    std::thread::scope(|scope| {
        scope.spawn(move || serve(&mut guest, &hello(), &mut Fixture::default()).unwrap());
        let mut client = Client::connect(host, "host", |_| Ok(())).unwrap();
        for (field, replacement) in [
            ("env", json!({"ROUNDS_OUT_DIR":r"W:\rounds\tests\job\out"})),
            ("args", json!([FIREFOX_URL, "-profile"])),
            ("args", json!(["https://example.invalid/angle.html"])),
        ] {
            let mut request = firefox_start();
            request[field] = replacement;
            let refusal = client
                .call("exec", request, 1000, Transfers::default(), |_| Ok(()))
                .unwrap()
                .unwrap_err();
            assert_eq!(refusal.code, ErrorCode::BadRequest);
            assert_eq!(refusal.message, "expected one local browser workload URL");
        }
    });
}

#[test]
fn managed_browser_terminal_owns_output_and_observations_require_birth() {
    let (host, mut guest) = pair();
    let mut fixture = Fixture::default();
    std::thread::scope(|scope| {
        scope.spawn(move || serve(&mut guest, &hello(), &mut fixture).unwrap());
        let mut client = Client::connect(host, "host", |_| Ok(())).unwrap();
        let launch = client
            .call("exec", firefox_start(), 1000, Transfers::default(), |_| Ok(()))
            .unwrap()
            .unwrap();
        assert_eq!(launch["pid"], 40);
        let processes = client
            .call(
                "desktop",
                json!({"observe":"processes","start_id":1}),
                1000,
                Transfers::default(),
                |_| Ok(()),
            )
            .unwrap()
            .unwrap();
        use rounds_core::managed_browser::{ActivityObservation, ModuleObservation, ProcessObservation};
        let processes: ProcessObservation = serde_json::from_value(processes).unwrap();
        assert_eq!(processes.processes.root.pid, 41);
        assert_eq!(processes.processes.launcher.identity.session_id, 3);
        assert!(processes.processes.root.image.starts_with("C:"));
        for birth in [500, 501] {
            let reply = client
                .call(
                    "desktop",
                    json!({"observe":"modules","start_id":1,"pid":41,"birth_filetime":birth}),
                    1000,
                    Transfers::default(),
                    |_| Ok(()),
                )
                .unwrap();
            assert_eq!(reply.is_ok(), birth == 501);
            if let Ok(reply) = reply {
                let module: ModuleObservation = serde_json::from_value(reply).unwrap();
                assert_eq!(module.process.birth_filetime, 501);
                assert_eq!(module.stamp.boot_id, processes.stamp.boot_id);
            }
        }
        for hwnd in [41, 42, 43, 44] {
            let reply = client
                .call(
                    "desktop",
                    json!({"observe":"invoke","start_id":1,"hwnd":hwnd}),
                    1000,
                    Transfers::default(),
                    |_| Ok(()),
                )
                .unwrap();
            assert_eq!(reply.is_ok(), hwnd == 41);
        }
        let activity: ActivityObservation = serde_json::from_value(
            client
                .call(
                    "desktop",
                    json!(DesktopObservation::Activity { start_id: 1 }),
                    1000,
                    Transfers::default(),
                    |_| Ok(()),
                )
                .unwrap()
                .unwrap(),
        )
        .unwrap();
        assert_eq!(
            activity.processes.root.birth_filetime,
            processes.processes.root.birth_filetime
        );
        let mut stdout = Vec::new();
        let mut stderr = Vec::new();
        let terminal = client
            .call(
                "exec",
                json!({"action":"stop","start_id":1}),
                1000,
                Transfers {
                    stdout: Some(&mut stdout),
                    stderr: Some(&mut stderr),
                    ..Default::default()
                },
                |_| Ok(()),
            )
            .unwrap()
            .unwrap();
        assert_eq!(terminal["forced"], true);
        assert_eq!(stdout, b"browser stdout");
        assert_eq!(stderr, b"browser stderr");
        let repeated = client
            .call(
                "exec",
                json!({"action":"wait","start_id":1}),
                1000,
                Transfers::default(),
                |_| Ok(()),
            )
            .unwrap()
            .unwrap_err();
        assert_eq!(repeated.code, ErrorCode::NotFound);
    });
}

#[test]
fn managed_browser_session_loss_calls_platform_cleanup() {
    let (host, mut guest) = pair();
    let mut fixture = Fixture::default();
    let session_ended = Arc::clone(&fixture.session_ended);
    std::thread::scope(|scope| {
        let server = scope.spawn(|| serve(&mut guest, &hello(), &mut fixture).unwrap());
        let mut client = Client::connect(host, "host", |_| Ok(())).unwrap();
        let mut invalid = firefox_start();
        invalid["lifetime_ms"] = json!(0);
        let refusal = client
            .call("exec", invalid, 1000, Transfers::default(), |_| Ok(()))
            .unwrap()
            .unwrap_err();
        assert_eq!(refusal.code, ErrorCode::BadRequest);
        client
            .call("exec", firefox_start(), 1000, Transfers::default(), |_| Ok(()))
            .unwrap()
            .unwrap();
        drop(client);
        server.join().unwrap();
    });
    assert!(*session_ended.lock().unwrap());
    assert_eq!(fixture.browser, None);
}

#[test]
fn managed_browser_disconnect_during_wait_cleans_up_session() {
    let (mut host, mut guest) = pair();
    let (entered, waiting) = mpsc::channel();
    let (connected, probe) = mpsc::channel();
    let mut fixture = Fixture {
        wait_probe: Some((entered, probe)),
        ..Default::default()
    };
    let (done, ended) = mpsc::channel();
    std::thread::scope(|scope| {
        scope.spawn(|| {
            let result = serve(&mut guest, &hello(), &mut fixture);
            done.send(result).unwrap();
        });
        rounds_core::runner_session::host_hello(&mut host, "host").unwrap();
        request(1, "exec", firefox_start(), 1000).write(&mut host).unwrap();
        assert!(matches!(Frame::read(&mut host).unwrap(), Some(Frame::Response(value)) if value["ok"] == true));
        request(2, "exec", json!({"action":"wait","start_id":1}), 10_000)
            .write(&mut host)
            .unwrap();
        waiting.recv_timeout(WAIT).unwrap();
        drop(host);
        drop(connected);
        let error = ended.recv_timeout(Duration::from_secs(2)).unwrap().unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::BrokenPipe);
    });
    assert!(fixture.host_lost);
    assert!(*fixture.session_ended.lock().unwrap());
    assert_eq!(fixture.browser, None);
}

#[test]
fn managed_browser_outlives_start_budget_and_is_forced_at_lifetime_expiry() {
    let (host, mut guest) = pair();
    let mut fixture = Fixture {
        fake_lifetime: true,
        ..Default::default()
    };
    std::thread::scope(|scope| {
        scope.spawn(|| serve(&mut guest, &hello(), &mut fixture).unwrap());
        let mut client = Client::connect(host, "host", |_| Ok(())).unwrap();
        client
            .call("exec", firefox_start(), 1000, Transfers::default(), |_| Ok(()))
            .unwrap()
            .unwrap();
        let reply = client
            .call(
                "exec",
                json!({"action":"wait","start_id":1}),
                1000,
                Transfers::default(),
                |_| Ok(()),
            )
            .unwrap()
            .unwrap();
        assert_eq!(reply["forced"], true);
    });
}

#[test]
fn observed_window_handle_can_be_echoed_to_invoke_and_then_becomes_stale() {
    let (host, mut guest) = pair();
    let mut fixture = Fixture {
        hwnd: Some(41),
        ..Default::default()
    };
    std::thread::scope(|scope| {
        scope.spawn(|| serve(&mut guest, &hello(), &mut fixture).unwrap());
        let mut client = Client::connect(host, "host", |_| Ok(())).unwrap();
        client
            .call("exec", firefox_start(), 1000, Transfers::default(), |_| Ok(()))
            .unwrap()
            .unwrap();
        let observed = client
            .call(
                "desktop",
                json!({"observe":"window","start_id":1}),
                1000,
                Transfers::default(),
                |_| Ok(()),
            )
            .unwrap()
            .unwrap();
        assert_eq!(observed["hwnd"], 41);
        assert_eq!(observed["foregroundHwnd"], observed["hwnd"]);
        let invoke = json!({"observe":"invoke","start_id":1,"hwnd":observed["hwnd"]});
        let reply = client
            .call("desktop", invoke.clone(), 1000, Transfers::default(), |_| Ok(()))
            .unwrap()
            .unwrap();
        assert_eq!(reply["invoked"], true);
        let new_window = client
            .call(
                "desktop",
                json!({"observe":"window","start_id":1}),
                1000,
                Transfers::default(),
                |_| Ok(()),
            )
            .unwrap()
            .unwrap();
        assert_eq!(new_window["hwnd"], 45);
        let stale = client
            .call("desktop", invoke, 1000, Transfers::default(), |_| Ok(()))
            .unwrap()
            .unwrap_err();
        assert_eq!(stale.code, ErrorCode::NotFound);
    });
}

#[test]
fn payload_read_failure_ends_stream_and_keeps_session() {
    let (host, mut guest) = pair();
    std::thread::scope(|scope| {
        scope.spawn(move || serve(&mut guest, &hello(), &mut Fixture::default()).unwrap());
        let mut client = Client::connect(host, "host", |_| Ok(())).unwrap();
        let mut prefix = Vec::new();
        let refusal = client
            .call(
                "screenshot",
                json!({}),
                1000,
                Transfers {
                    payload: Some(&mut prefix),
                    ..Default::default()
                },
                |_| Ok(()),
            )
            .unwrap()
            .unwrap_err();
        assert_eq!(refusal.code, ErrorCode::Io);
        assert_eq!(refusal.message, "fixture read failure");
        assert_eq!(prefix, b"prefix");
        client
            .call("hash", json!({}), 1000, Transfers::default(), |_| Ok(()))
            .unwrap()
            .unwrap();
    });
}

#[test]
fn post_upload_grace_is_armed_after_the_end_frame() {
    struct TimedPipe {
        pipe: Pipe,
        upload_ended: bool,
        response_budget: Option<Duration>,
    }

    impl Read for TimedPipe {
        fn read(&mut self, data: &mut [u8]) -> io::Result<usize> {
            if self.upload_ended {
                assert!(
                    self.response_budget
                        .is_some_and(|budget| budget >= Duration::from_secs(30))
                );
            }
            self.pipe.read(data)
        }
    }

    impl Write for TimedPipe {
        fn write(&mut self, data: &[u8]) -> io::Result<usize> {
            if matches!(Frame::read(data).unwrap(), Some(Frame::Data { bytes, .. }) if bytes.is_empty()) {
                self.upload_ended = true;
            }
            self.pipe.write(data)
        }

        fn flush(&mut self) -> io::Result<()> {
            self.pipe.flush()
        }
    }

    let (pipe, mut guest) = pair();
    let host = TimedPipe {
        pipe,
        upload_ended: false,
        response_budget: None,
    };
    std::thread::scope(|scope| {
        scope.spawn(move || serve(&mut guest, &hello(), &mut Fixture::default()).unwrap());
        let mut client = Client::connect_with_deadlines(
            host,
            "host",
            |host, budget| {
                if host.upload_ended {
                    host.response_budget = Some(budget);
                }
                Ok(())
            },
            |_| Ok(()),
        )
        .unwrap();
        let data = b"upload";
        let mut args = stdin_meta(data);
        args["guest_path"] = "fixture".into();
        client
            .call(
                "put",
                args,
                1000,
                Transfers {
                    upload: Some(&mut data.as_slice()),
                    ..Default::default()
                },
                |_| Ok(()),
            )
            .unwrap()
            .unwrap();
    });
}

#[test]
fn paint_exec_receipt_preserves_exit_and_stream_proof() {
    let (host, mut guest) = pair();
    std::thread::scope(|scope| {
        scope.spawn(move || serve(&mut guest, &hello(), &mut Fixture::default()).unwrap());
        let mut client = Client::connect(host, "host", |_| Ok(())).unwrap();
        let digest = "a".repeat(64);
        let mut args = exec_args("interactive", Value::Null);
        args["args"] = json!(["display-1", "25", "out/result.frames"]);
        args["paint"] = json!({"expected_sha256":digest,"watchdog_ms":0});
        let refusal = client
            .call("exec", args.clone(), 3000, Transfers::default(), |_| Ok(()))
            .unwrap()
            .unwrap_err();
        assert_eq!(refusal.code, ErrorCode::BadRequest);
        args["paint"]["watchdog_ms"] = json!(1000);
        let mut stdout = Vec::new();
        let mut stderr = Vec::new();
        let response = client
            .call(
                "exec",
                args,
                3000,
                Transfers {
                    stdout: Some(&mut stdout),
                    stderr: Some(&mut stderr),
                    ..Default::default()
                },
                |_| Ok(()),
            )
            .unwrap()
            .unwrap();
        assert_eq!(
            response["paint"],
            json!({
                "task_result":0,"launched":true,"exit_code":0xc0000005_u32,
                "watchdog_expired":false,"worker_error":false,"image_sha256":digest
            })
        );
        assert_eq!(stdout, b"interactive");
        assert_eq!(stderr, [0, 255, 10]);
    });
}
