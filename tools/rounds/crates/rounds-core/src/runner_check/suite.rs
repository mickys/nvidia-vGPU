//! The ordered DESIGN §9.7 checks, independent of host lifecycle and transport.
use super::{Call, exec, no_console_ping, service_kill_plan};
use crate::result::Status;
use crate::runner_client::Refusal;
use crate::runner_session::{ErrorCode, Hello, WorkVolume};
use serde::Serialize;
use serde_json::{Value, json};
use std::io;
use std::time::Instant;

pub struct Reply {
    pub result: Value,
    pub stdout: Vec<u8>,
    pub stderr: Vec<u8>,
    pub payload: Vec<u8>,
}

pub fn screenshot_request() -> Call {
    request("screenshot", json!({}), 60_000)
}

pub fn valid_screenshot(result: &Value, payload: &[u8]) -> bool {
    crate::png::dimensions(payload).is_ok_and(|(w, h)| result["width"] == w && result["height"] == h)
}

pub type Response = io::Result<Result<Reply, Refusal>>;

pub trait Runner {
    fn open(&mut self) -> io::Result<Hello>;
    fn close(&mut self);
    fn prepare_console(&mut self, _hello: &mut Hello) -> io::Result<()> {
        Ok(())
    }
    fn call(&mut self, call: Call, upload: Option<&[u8]>) -> Response;
    fn cold_start(&mut self) -> io::Result<()>;
    fn install(&mut self) -> io::Result<Result<(), String>>;
    fn evidence(&mut self, name: &str, bytes: &[u8]) -> io::Result<()>;
}

#[derive(Serialize)]
pub struct Case {
    name: &'static str,
    status: &'static str,
    detail: Option<String>,
    duration_ms: u64,
}

#[derive(Serialize)]
pub struct Report {
    pub cases: Vec<Case>,
    pub hello: Value,
    #[serde(skip)]
    pub infra_kind: Option<&'static str>,
}

enum Problem {
    Fail(String),
    Infra(io::Error),
}

impl From<io::Error> for Problem {
    fn from(error: io::Error) -> Self {
        Self::Infra(error)
    }
}

type Check = Result<Option<&'static str>, Problem>;

fn require(ok: bool, detail: &str) -> Result<(), Problem> {
    if ok { Ok(()) } else { Err(Problem::Fail(detail.into())) }
}

fn request(op: &'static str, args: Value, timeout_ms: u64) -> Call {
    Call { op, args, timeout_ms }
}

fn success(response: Response) -> Result<Reply, Problem> {
    response?.map_err(|error| Problem::Fail(format!("{:?}: {}", error.code, error.message)))
}

fn refusal(response: Response, expected: ErrorCode) -> Result<(), Problem> {
    require(
        response?.is_err_and(|error| error.code == expected),
        &format!("expected {expected:?}"),
    )
}

fn op(runner: &mut impl Runner, name: &'static str, args: Value) -> Result<Reply, Problem> {
    success(runner.call(request(name, args, 30_000), None))
}

fn command(runner: &mut impl Runner, program: &str, args: &[&str], session: &str) -> Result<Reply, Problem> {
    success(runner.call(exec(program, args, session, 30_000), None))
}

fn exit(reply: &Reply, number: u32) -> Result<(), Problem> {
    require(reply.result["exit_code"] == number, &format!("expected exit {number}"))
}

fn user(output: &[u8]) -> &str {
    std::str::from_utf8(output).unwrap_or_default().trim()
}

fn bytes_vector() -> Vec<u8> {
    let mut bytes = Vec::with_capacity(3 * 1024 * 1024);
    for line in 0..3072 {
        bytes.extend((0..1022).map(|column| 0x21 + ((line + column) % 94) as u8));
        bytes.extend_from_slice(b"\r\n");
    }
    bytes
}

fn put(runner: &mut impl Runner, path: &str, bytes: &[u8], digest: &str) -> Response {
    runner.call(
        request(
            "put",
            json!({"guest_path": path, "bytes": bytes.len(), "sha256": digest}),
            120_000,
        ),
        Some(bytes),
    )
}

fn get(path: &str, max_bytes: usize) -> Call {
    request("get", json!({"guest_path": path, "max_bytes": max_bytes}), 120_000)
}

pub fn run(
    runner: &mut impl Runner,
    job: &str,
    expected_sha: &str,
    expected_build: &str,
    cycle: bool,
    package: bool,
) -> (Status, Report) {
    let mut report = Report {
        cases: Vec::new(),
        hello: json!({}),
        infra_kind: None,
    };
    let mut status = Status::Pass;
    let mut hello = None;
    let mut desktop = Value::Null;
    let names = [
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
        "cleanup",
    ];
    for name in names {
        if (name == "cycle" && !cycle) || (name == "install" && !package) {
            continue;
        }
        let started = Instant::now();
        let result = if name == "hello" {
            checked_hello(runner, expected_sha, expected_build).map(|value| {
                report.hello = json!(value);
                hello = Some(value);
                None
            })
        } else {
            let identity = hello.as_mut().expect("hello checked before cases");
            if name == "cycle" {
                cold_cycle(runner, identity, expected_sha, expected_build).map(|value| {
                    hello = Some(value);
                    desktop = Value::Null;
                    None
                })
            } else {
                let prepared = if name == "exec-interactive" {
                    runner.prepare_console(identity).inspect_err(|error| {
                        if error.kind() == io::ErrorKind::TimedOut {
                            report.infra_kind = Some("timeout");
                        }
                    })
                } else {
                    Ok(())
                };
                prepared
                    .map_err(Problem::from)
                    .and_then(|()| check(runner, name, job, identity, &mut desktop))
            }
        };
        let (case_status, detail) = match result {
            Ok(None) => ("pass", None),
            Ok(Some(reason)) => ("skipped", Some(reason.into())),
            Err(Problem::Fail(reason)) => {
                status = Status::Fail;
                ("fail", Some(reason))
            }
            Err(Problem::Infra(error)) => {
                status = Status::Infra;
                ("fail", Some(error.to_string()))
            }
        };
        report.cases.push(Case {
            name,
            status: case_status,
            detail,
            duration_ms: started.elapsed().as_millis() as u64,
        });
        if status == Status::Infra {
            break;
        }
    }
    runner.close();
    (status, report)
}

fn checked_hello(runner: &mut impl Runner, sha: &str, build: &str) -> Result<Hello, Problem> {
    let hello = runner.open()?;
    if hello.protocol != 1 || hello.runner_sha256 != sha || hello.windows_build != build {
        return Err(io::Error::other("runner hello does not match the recorded base").into());
    }
    Ok(hello)
}

fn cold_cycle(runner: &mut impl Runner, hello: &Hello, sha: &str, build: &str) -> Result<Hello, Problem> {
    let reply = op(runner, "power", json!({"action":"shutdown"}))?;
    if reply.result["accepted"] != true {
        return Err(io::Error::other("shutdown was not accepted").into());
    }
    runner.close();
    runner.cold_start()?;
    let fresh = checked_hello(runner, sha, build)?;
    if fresh.boot_id == hello.boot_id {
        return Err(io::Error::other("boot ID unchanged after cold cycle").into());
    }
    Ok(fresh)
}

fn check(runner: &mut impl Runner, name: &str, job: &str, hello: &Hello, desktop: &mut Value) -> Check {
    let console = hello.session_ids.console.is_some();
    match name {
        "adapters" => {
            let reply = op(runner, "adapters", json!({}))?;
            let nvidia: Vec<_> = reply.result["adapters"]
                .as_array()
                .into_iter()
                .flatten()
                .filter(|adapter| {
                    adapter["vendor_id"]
                        .as_str()
                        .is_some_and(|id| id.eq_ignore_ascii_case("10de"))
                })
                .collect();
            require(nvidia.len() == 1, "expected one NVIDIA display adapter")?;
            let luid = &nvidia[0]["luid"];
            require(
                luid.is_string()
                    && reply.result["unmatched_luids"]
                        .as_array()
                        .is_some_and(|ids| !ids.contains(luid)),
                "NVIDIA adapter has no matched LUID",
            )?;
        }
        "registry" => {
            let reply = op(
                runner,
                "registry_get",
                json!({
                    "key": r"HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion",
                    "values": ["CurrentBuild", "UBR"]
                }),
            )?;
            let value = |name| {
                reply.result["values"]
                    .as_array()
                    .into_iter()
                    .flatten()
                    .find(|entry| entry["name"] == name)
                    .map(|entry| &entry["value"])
            };
            let build = value("CurrentBuild").and_then(Value::as_str);
            let ubr = value("UBR").and_then(Value::as_u64);
            require(
                build
                    .zip(ubr)
                    .is_some_and(|(build, ubr)| hello.windows_build == format!("{build}.{ubr}")),
                "registry build differs from hello",
            )?;
        }
        "exec-system" => {
            let reply = command(runner, "whoami.exe", &[], "system")?;
            exit(&reply, 0)?;
            require(
                user(&reply.stdout).eq_ignore_ascii_case(r"nt authority\system"),
                "unexpected system identity",
            )?;
        }
        "exec-interactive" => {
            let reply = runner.call(exec("whoami.exe", &[], "interactive", 30_000), None);
            if !console {
                refusal(reply, ErrorCode::NoInteractiveSession)?;
                return Ok(Some("no console session"));
            }
            let reply = success(reply)?;
            exit(&reply, 0)?;
            *desktop = op(runner, "desktop", json!({"umd_name":"osvgpu-wddm-umd.dll"}))?.result;
            require(
                desktop["user"].as_str().is_some_and(|name| {
                    user(&reply.stdout)
                        .rsplit('\\')
                        .next()
                        .is_some_and(|actual| actual.eq_ignore_ascii_case(name))
                }),
                "interactive identity differs from console user",
            )?;
        }
        "exec-service-kill" => {
            let Some(plan) = service_kill_plan(hello, job)? else {
                return Ok(Some("no console session"));
            };
            let console_user = desktop["user"]
                .as_str()
                .ok_or_else(|| Problem::Fail("desktop user unavailable".into()))?;
            runner.evidence("task.xml", &plan.task_xml)?;
            success(runner.call(plan.put, Some(&plan.task_xml)))?;
            exit(&success(runner.call(plan.create, None))?, 0)?;
            exit(&success(runner.call(plan.run, None))?, 0)?;
            let interrupted = runner.call(plan.interrupt, None);
            runner.close();
            if !matches!(
                interrupted,
                Err(_)
                    | Ok(Err(Refusal {
                        code: ErrorCode::Timeout,
                        ..
                    }))
            ) {
                return Err(io::Error::other("interactive command survived service kill").into());
            }
            let fresh = checked_hello(runner, &hello.runner_sha256, &hello.windows_build)?;
            if fresh.boot_id != plan.expected_boot_id {
                return Err(io::Error::other("guest rebooted during service kill").into());
            }
            let csv = runner.call(plan.get, None);
            exit(&success(runner.call(plan.delete, None))?, 0)?;
            let csv = success(csv)?.payload;
            runner.evidence("tasklist.csv", &csv)?;
            let csv = std::str::from_utf8(&csv).map_err(io::Error::other)?;
            require(
                no_console_ping(csv, console_user)?,
                "console ping survived service kill",
            )?;
        }
        "exec-exit" => {
            for (argument, expected) in [("3", 3), ("-1073741819", 3221225477)] {
                exit(
                    &command(runner, "cmd.exe", &["/c", "exit", argument], "system")?,
                    expected,
                )?;
            }
        }
        "exec-env" => {
            let mut call = exec("cmd.exe", &["/c", "echo %Rounds_Check%"], "system", 30_000);
            call.args["env"] = json!({"ROUNDS_CHECK":job});
            let reply = success(runner.call(call, None))?;
            exit(&reply, 0)?;
            require(user(&reply.stdout) == job, "environment override missing")?;
        }
        "exec-streams" => {
            let reply = command(runner, "cmd.exe", &["/c", "echo out& echo err 1>&2"], "system")?;
            exit(&reply, 0)?;
            require(
                reply.stdout == b"out\r\n" && reply.stderr == b"err \r\n",
                "stream bytes differ",
            )?;
        }
        "exec-stdin" => {
            let bytes = bytes_vector();
            let mut call = exec("findstr.exe", &["/r", "^"], "system", 120_000);
            call.args["stdin"] = json!({"sha256": crate::sha256(bytes.as_slice())?, "bytes":bytes.len()});
            let reply = success(runner.call(request(call.op, call.args.clone(), call.timeout_ms), Some(&bytes)))?;
            exit(&reply, 0)?;
            require(reply.stdout == bytes, "stdin round trip differs")?;
            call.args["stdin"]["sha256"] = json!("0".repeat(64));
            refusal(runner.call(call, Some(&bytes)), ErrorCode::DigestMismatch)?;
        }
        "exec-timeout" => {
            refusal(
                runner.call(exec("ping.exe", &["-n", "120", "127.0.0.1"], "system", 3000), None),
                ErrorCode::Timeout,
            )?;
            let reply = command(
                runner,
                "tasklist.exe",
                &["/fi", "imagename eq ping.exe", "/fo", "csv", "/nh"],
                "system",
            )?;
            exit(&reply, 0)?;
            if user(&reply.stdout) != super::EMPTY_TASKLIST {
                return Err(io::Error::other("ping process remains after timeout").into());
            }
        }
        "put-get-hash" => {
            let work = match hello.work_volume {
                WorkVolume::W => r"W:\rounds",
                WorkVolume::C => r"C:\ProgramData\rounds\work",
            };
            let path = format!(r"{work}\tests\{job}\transfer\out\vector.bin");
            for bytes in [Vec::new(), bytes_vector()] {
                let digest = crate::sha256(bytes.as_slice())?;
                success(put(runner, &path, &bytes, &digest))?;
                let reply = success(runner.call(get(&path, bytes.len().max(1)), None))?;
                require(reply.payload == bytes, "file round trip differs")?;
                let result = op(runner, "hash", json!({"guest_paths":[path]}))?.result;
                require(
                    result["files"][0]["sha256"] == digest && result["files"][0]["bytes"] == bytes.len(),
                    "guest hash or length differs",
                )?;
            }
            refusal(runner.call(get(&path, 1), None), ErrorCode::TooLarge)?;
            let bad = format!(r"{work}\tests\{job}\transfer\out\bad.bin");
            refusal(put(runner, &bad, b"bad", &"0".repeat(64)), ErrorCode::DigestMismatch)?;
            refusal(runner.call(get(&bad, 16), None), ErrorCode::NotFound)?;
        }
        "paths" => refusal(
            runner.call(get(r"C:\Windows\System32\config\SAM", 1024), None),
            ErrorCode::AccessDenied,
        )?,
        "eventlog" => {
            let since = crate::state::utc_at(std::time::SystemTime::now() - std::time::Duration::from_secs(600));
            let reply = success(runner.call(
                request("eventlog", json!({"channel":"System","since_utc":since}), 120_000),
                None,
            ))?;
            runner.evidence("eventlog/System.evtx", &reply.payload)?;
            require(
                reply.result["format"] == "evtx" && !reply.payload.is_empty(),
                "empty or invalid EVTX",
            )?;
        }
        "desktop" => {
            *desktop = op(runner, "desktop", json!({"umd_name":"osvgpu-wddm-umd.dll"}))?.result;
            require(!console || desktop["ready"] == true, "console desktop is not ready")?;
        }
        "screenshot" => {
            let call = screenshot_request();
            if !console {
                refusal(runner.call(call, None), ErrorCode::NoInteractiveSession)?;
                return Ok(Some("no console session"));
            }
            if desktop["ready"] != true {
                return Ok(Some("desktop is not ready"));
            }
            let reply = success(runner.call(call, None))?;
            runner.evidence("screenshot.png", &reply.payload)?;
            require(
                valid_screenshot(&reply.result, &reply.payload),
                "screenshot dimensions or PNG length differ",
            )?;
        }
        "dumps" => require(
            op(runner, "dumps", json!({}))?.result["dumps"].is_array(),
            "missing dump list",
        )?,
        "install" => runner.install()?.map_err(Problem::Fail)?,
        "cleanup" => {
            op(runner, "cleanup", json!({"keep_job_id":null}))?;
            let reply = op(runner, "cleanup", json!({"keep_job_id":null}))?;
            require(
                reply.result["removed"].as_array().is_some_and(Vec::is_empty),
                "guest work remains after cleanup",
            )?;
        }
        _ => unreachable!("unknown runner check"),
    }
    Ok(None)
}

#[cfg(test)]
mod tests;
