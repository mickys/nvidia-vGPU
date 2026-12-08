//! Edge qualification over the bound runner connection.
use super::{Capture, Custody, Input, Judgment, Outcome, Request};
use crate::edge_desktop::{self, Activity, BrowserPin, Display, Launch, ManagedWorker, Process, StreamZero, Window};
use crate::managed_browser::{BrowserLauncher, DesktopObservation, download_diagnostics};
use crate::result::Evidence;
use crate::run::{Child, binding_budget, invalid, response};
use crate::runner_client::{Client, Transfers};
use serde_json::{Value, json};
use std::io::{self, Read, Write};
use std::time::{Duration, Instant};

struct Worker<'a, T> {
    client: &'a mut Client<T>,
    custody: &'a Custody,
    runner_path: &'a str,
    directory: String,
    page: &'a [u8],
    captures: Vec<StreamZero>,
    terminal: Value,
}

impl<T: Read + Write> Worker<'_, T> {
    fn call(&mut self, op: &str, args: Value, deadline: Instant, transfers: Transfers<'_>) -> io::Result<Value> {
        response(self.client.call_with_transfers_until(
            op,
            args,
            binding_budget(Instant::now(), deadline)?.min(30_000),
            deadline,
            transfers,
        ))
    }
}

impl<T: Read + Write> ManagedWorker for Worker<'_, T> {
    fn display(&mut self, device: Option<&str>, deadline: Instant) -> io::Result<Display> {
        let mut stdout = Vec::new();
        let cwd = self
            .runner_path
            .rsplit_once('\\')
            .ok_or_else(|| invalid("invalid bound runner path"))?
            .0;
        let reply = self.call(
            "exec",
            json!({
                "path":self.runner_path, "args":["--edge-displays"],
                "cwd":cwd,"session":"interactive","env":{},"stdin":null
            }),
            deadline,
            Transfers {
                stdout: Some(&mut stdout),
                ..Transfers::default()
            },
        )?;
        if reply["exit_code"] != 0 || reply["stdout_truncated"] != false {
            return Err(io::Error::other("Edge display inventory failed"));
        }
        let inventory: Value = serde_json::from_slice(&stdout)?;
        let name = device
            .or_else(|| inventory["primary"].as_str())
            .ok_or_else(|| invalid("Edge primary display unavailable"))?;
        inventory["displays"]
            .as_array()
            .into_iter()
            .flatten()
            .find(|display| {
                display["device"]
                    .as_str()
                    .is_some_and(|device| name.eq_ignore_ascii_case(device))
            })
            .ok_or_else(|| invalid("Edge display unavailable"))
            .and_then(|display| Ok(serde_json::from_value(display.clone())?))
    }

    fn stage_page(&mut self, source_path: &str, deadline: Instant) -> io::Result<String> {
        if source_path != edge_desktop::PAGE {
            return Err(invalid("unexpected Edge page"));
        }
        let file = format!("{}\\edge-{}.html", self.directory, self.custody.attempt);
        let mut page = self.page;
        self.call(
            "put",
            json!({"guest_path":file,"sha256":crate::sha256(self.page)?,"bytes":self.page.len()}),
            deadline,
            Transfers {
                upload: Some(&mut page),
                ..Transfers::default()
            },
        )?;
        Ok(format!("file:///{}", file.replace('\\', "/")))
    }

    fn start(&mut self, pin: &BrowserPin, args: &[String], deadline: Instant) -> io::Result<Launch> {
        let start_id = self.client.next_request_id();
        let lifetime_ms = binding_budget(Instant::now(), deadline)?;
        let reply = self.call(
            "exec",
            json!({
                "action":"start","browser":"edge","expected_sha256":pin.sha256,"lifetime_ms":lifetime_ms,
                "path":pin.path,"args":args,"env":{},"cwd":self.directory,"session":"interactive","stdin":null
            }),
            deadline,
            Transfers::default(),
        )?;
        let launcher: BrowserLauncher = serde_json::from_value(reply)?;
        if launcher.session_id != self.custody.console_session {
            self.stop(start_id, deadline)?;
            return Err(invalid("Edge launcher console mismatch"));
        }
        Ok(Launch {
            start_id,
            boot: self.custody.boot.clone(),
            session_id: launcher.session_id,
            launcher: Process {
                pid: launcher.pid,
                birth_filetime: launcher.birth_filetime,
                image: launcher.image,
            },
        })
    }

    fn delay(&mut self, duration: Duration, deadline: Instant) -> io::Result<()> {
        if deadline.saturating_duration_since(Instant::now()) <= duration {
            return Err(io::Error::from(io::ErrorKind::TimedOut));
        }
        std::thread::sleep(duration);
        Ok(())
    }

    fn activity(&mut self, start_id: u64, deadline: Instant) -> io::Result<Activity> {
        edge_desktop::runner_activity(self.client, start_id, deadline)
    }

    fn window(&mut self, start_id: u64, deadline: Instant) -> io::Result<Window> {
        let reply = self.call(
            "desktop",
            json!(DesktopObservation::Window { start_id }),
            deadline,
            Transfers::default(),
        )?;
        Ok(serde_json::from_value(reply)?)
    }

    fn screenshot(&mut self, display: &str, deadline: Instant) -> io::Result<StreamZero> {
        let mut bytes = Vec::new();
        let reply = self.call(
            "screenshot",
            json!({"display":display}),
            deadline,
            Transfers {
                payload: Some(&mut bytes),
                ..Transfers::default()
            },
        )?;
        if reply["boot_id"] != self.custody.boot || reply["session_id"] != self.custody.console_session {
            return Err(invalid("Edge screenshot custody mismatch"));
        }
        let sha256 = reply["sha256"]
            .as_str()
            .ok_or_else(|| invalid("missing screenshot digest"))?
            .to_owned();
        let byte_count = reply["bytes"]
            .as_u64()
            .ok_or_else(|| invalid("missing screenshot length"))?;
        self.captures.push(StreamZero {
            bytes: bytes.clone(),
            sha256: sha256.clone(),
            byte_count,
        });
        Ok(StreamZero {
            bytes,
            sha256,
            byte_count,
        })
    }

    fn stop(&mut self, start_id: u64, deadline: Instant) -> io::Result<()> {
        self.terminal = self.call(
            "exec",
            json!({"action":"stop","start_id":start_id}),
            deadline,
            Transfers::default(),
        )?;
        Ok(())
    }
}

pub(super) fn acquire<T: Read + Write>(
    runner: &mut Client<T>,
    request: &Request<'_>,
    child: &Child,
    page: &[u8],
    browsers: &crate::base::Browsers,
) -> io::Result<Capture> {
    let root = match runner.hello.work_volume {
        crate::runner_session::WorkVolume::W => r"W:\rounds",
        crate::runner_session::WorkVolume::C => r"C:\ProgramData\rounds\work",
    };
    let directory = format!(r"{root}\media\{}", request.custody.job);
    let mut worker = Worker {
        client: runner,
        custody: request.custody,
        runner_path: &child.runner_path,
        directory,
        page,
        captures: Vec::new(),
        terminal: Value::Null,
    };
    let mut device = None;
    let mut seconds = edge_desktop::DEFAULT_SECONDS;
    for pair in request.manifest.args.as_chunks::<2>().0 {
        match pair[0].as_str() {
            "--display" => device = Some(pair[1].as_str()),
            "--seconds" => seconds = pair[1].parse().map_err(io::Error::other)?,
            _ => return Err(invalid("unexpected Edge manifest argument")),
        }
    }
    let report = edge_desktop::run(&mut worker, &json!(browsers), device, seconds, request.deadline);
    let diagnostics = download_diagnostics(worker.client, &worker.terminal, request.deadline);
    let mut workload = match report {
        Ok(report) => {
            let passed = report.passed();
            Judgment {
                outcome: if passed { Outcome::Pass } else { Outcome::Fail },
                reason: if passed {
                    "Edge desktop captures passed"
                } else {
                    "Edge desktop capture mismatch"
                }
                .into(),
                detail: json!({"renderer":report.renderer,"title":report.title,"activity":report.activity,"captures":report.captures}),
            }
        }
        Err(error) if diagnostics.is_empty() => return Err(error),
        Err(error) => Judgment::new(Outcome::Infra, error.to_string()),
    };
    workload.detail["browser_evidence"] = json!(diagnostics.iter().map(|(file, _)| file).collect::<Vec<_>>());
    let mut inputs: Vec<_> = worker
        .captures
        .into_iter()
        .enumerate()
        .map(|(index, shot)| Input {
            custody: request.custody.clone(),
            inventory: Evidence {
                path: format!(
                    "evidence/tests/{}/qualification/edge-{}.png",
                    request.custody.test,
                    index + 1
                ),
                sha256: shot.sha256,
                bytes: shot.byte_count,
                kind: "screenshot".into(),
            },
            bytes: shot.bytes,
            collectors: vec![],
        })
        .collect();
    inputs.extend(diagnostics.into_iter().map(|(file, bytes)| Input {
        custody: request.custody.clone(),
        inventory: Evidence {
            path: format!("evidence/tests/{}/qualification/{}", request.custody.test, file.name),
            sha256: file.sha256,
            bytes: file.bytes,
            kind: if file.name == "chrome_debug.log" { "log" } else { "dump" }.into(),
        },
        bytes,
        collectors: vec![],
    }));
    Ok(Capture {
        plan: request.plan,
        custody: request.custody.clone(),
        workload: Some(workload),
        inputs,
        exec: None,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::path::Path;

    #[test]
    fn edge_manifest_is_selectable_with_the_job_page() {
        let source = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../..");
        let plans = crate::run::plans(&source, crate::run::Selection::Tests("edge-desktop"), None, false).unwrap();
        let plan = &plans["default"];
        assert_eq!(plan.tests(), ["edge-desktop"]);
        let manifest = &plan.manifests["edge-desktop"].0;
        assert_eq!(manifest.qualification, Some(super::super::Qualification::EdgeDesktop));
        assert!(plan.programs().is_empty());
        assert_eq!(
            plan.edge_page.as_deref(),
            Some(std::fs::read(source.join(edge_desktop::PAGE)).unwrap().as_slice())
        );
    }

    #[test]
    fn managed_edge_adapter_uses_the_start_request_id() {
        use crate::runner_session::response;
        use crate::runner_wire::Frame;
        use std::os::unix::net::UnixStream;
        let (wire, mut fake_worker) = UnixStream::pair().unwrap();
        let image = r"C:\Edge\msedge.exe";
        let boot = "a".repeat(32);
        let empty = crate::sha256(&b""[..]).unwrap();
        let launcher = json!({"pid":42,"birth_filetime":123,"image":image,"session_id":2});
        let owner = json!({"pid":42,"birth_filetime":123,"image":image,"parent":41,"role":"root","command":"edge"});
        let page = b"job page";
        let log = b"GPU process terminated";
        let guest_evidence = r"W:\rounds\scratch\browser-2\evidence";
        let log_sha = crate::sha256(log.as_slice()).unwrap();
        for (id, reply) in [
            (
                0,
                json!({"protocol":1,"runner_tool_id":"a".repeat(12),"runner_sha256":"b".repeat(64),
                "windows_build":"26100.1","boot_id":boot,"session_ids":{"console":2},"work_volume":"W"}),
            ),
            (
                1,
                json!({"sha256":crate::sha256(&page[..]).unwrap(),"bytes":page.len()}),
            ),
            (2, launcher.clone()),
            (
                3,
                json!({"boot_id":boot,"session_id":2,"utc":"now","engine_utc":"now",
                "display":{"device":"display","x":0,"y":0,"width":640,"height":480},
                "dxgi":[],"gpu_engine":[],"gpu_processes":[],
                "processes":{"launcher":{"pid":42,"birth_filetime":123,"image":image,"session_id":2,"parent":41,"role":"launcher"},
                    "root":owner,"related":[],"profile":"profile"},
                "system_info":{"start_id":2,"result":{"gpu":{},"modelName":"managed"}}}),
            ),
            (
                4,
                json!({"exit_code":0,"stdout_sha256":empty,"stderr_sha256":empty,"stdout_bytes":0,"stderr_bytes":0,
                    "browser_evidence_dir":guest_evidence,"browser_evidence":[{"name":"chrome_debug.log","bytes":log.len(),"sha256":log_sha}]}),
            ),
            (5, json!({"bytes":log.len(),"sha256":log_sha})),
        ] {
            if id == 4 {
                for stream in [1, 2] {
                    Frame::Data {
                        request_id: id,
                        stream,
                        sequence: 0,
                        bytes: Vec::new(),
                    }
                    .write(&mut fake_worker)
                    .unwrap();
                }
            }
            if id == 5 {
                for (sequence, bytes) in [log.as_slice(), &[]].into_iter().enumerate() {
                    Frame::Data {
                        request_id: id,
                        stream: 0,
                        sequence: sequence as u32,
                        bytes: bytes.to_vec(),
                    }
                    .write(&mut fake_worker)
                    .unwrap();
                }
            }
            response(id, reply).write(&mut fake_worker).unwrap();
        }
        let custody = Custody {
            job: "run-test".into(),
            test: "edge-desktop".into(),
            attempt: 1,
            manifest_sha256: "a".repeat(64),
            child: "child".into(),
            boot,
            console_session: 2,
        };
        let mut client = Client::connect(wire, "c00000000000", |_| Ok(())).unwrap();
        let mut worker = Worker {
            client: &mut client,
            custody: &custody,
            runner_path: r"C:\rounds-runner.exe",
            directory: r"W:\rounds\media\run-test".into(),
            page,
            captures: Vec::new(),
            terminal: Value::Null,
        };
        let deadline = Instant::now() + Duration::from_secs(30);
        let url = worker.stage_page(edge_desktop::PAGE, deadline).unwrap();
        let args = [
            "--window-position=0,0".into(),
            "--window-size=640,420".into(),
            format!("--app={url}"),
        ];
        let pin = BrowserPin {
            path: image.into(),
            sha256: "a".repeat(64),
        };
        let launch = worker.start(&pin, &args, deadline).unwrap();
        assert_eq!(launch.start_id, 2);
        let activity = worker.activity(launch.start_id, deadline).unwrap();
        assert_eq!(activity.system_info.result["modelName"], "managed");
        worker.stop(launch.start_id, deadline).unwrap();
        let diagnostics = download_diagnostics(worker.client, &worker.terminal, deadline);
        assert_eq!(diagnostics.len(), 1);
        assert_eq!(diagnostics[0].0.name, "chrome_debug.log");
        assert_eq!(diagnostics[0].0.sha256, log_sha);
        assert_eq!(diagnostics[0].1, log);
        drop(client);

        Frame::read(&mut fake_worker).unwrap().unwrap(); // hello
        for (op, expected) in [
            ("put", json!({"guest_path":r"W:\rounds\media\run-test\edge-1.html"})),
            (
                "exec",
                json!({"action":"start","browser":"edge","path":image,"args":args,"expected_sha256":pin.sha256}),
            ),
            ("desktop", json!({"observe":"activity","start_id":2})),
            ("exec", json!({"action":"stop","start_id":2})),
            (
                "get",
                json!({"guest_path":format!(r"{guest_evidence}\chrome_debug.log"),"max_bytes":log.len()}),
            ),
        ] {
            let Some(Frame::Request(frame)) = Frame::read(&mut fake_worker).unwrap() else {
                panic!("missing {op}")
            };
            assert_eq!(frame["op"], op);
            for (field, value) in expected.as_object().unwrap() {
                assert_eq!(&frame["args"][field], value);
            }
            if op == "put" {
                assert_eq!(
                    Frame::read(&mut fake_worker).unwrap(),
                    Some(Frame::Data {
                        request_id: 1,
                        stream: 0,
                        sequence: 0,
                        bytes: page.to_vec(),
                    })
                );
                assert_eq!(
                    Frame::read(&mut fake_worker).unwrap(),
                    Some(Frame::Data {
                        request_id: 1,
                        stream: 0,
                        sequence: 1,
                        bytes: Vec::new()
                    }),
                );
            }
        }
        assert!(Frame::read(&mut fake_worker).unwrap().is_none());
    }
}
