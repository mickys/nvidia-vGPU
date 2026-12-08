use rounds_core::base::build::HostReply;
use rounds_core::exchange::process;
use rounds_core::run::Lifecycle;
use rounds_core::runner_client::Client;
use rounds_core::state::{State, invalid};
use serde::Deserialize;
use serde_json::Value;
use std::io::{self, Read, Write};
use std::os::fd::OwnedFd;
use std::os::unix::net::UnixStream;
use std::process::{Child, Command, Stdio};
use std::time::{Duration, Instant};

#[derive(Clone, Deserialize)]
pub(crate) struct Edi {
    ssh_host: String,
    scheduler_identity: Option<String>,
    tool_dir: String,
}

impl Edi {
    pub(crate) fn runner_check() -> Self {
        Self {
            ssh_host: "edi".into(),
            scheduler_identity: None,
            tool_dir: "/usr/local/libexec/rounds".into(),
        }
    }

    pub(crate) fn validate(&self) -> io::Result<()> {
        if self.ssh_host.starts_with('-')
            || self.ssh_host.is_empty()
            || !self
                .ssh_host
                .bytes()
                .all(|b| b.is_ascii_alphanumeric() || b"-_.@".contains(&b))
            || self.scheduler_identity.as_deref().is_some_and(|path| {
                path.is_empty()
                    || path.starts_with('-')
                    || !path.bytes().all(|b| b.is_ascii_alphanumeric() || b"-_./~".contains(&b))
            })
            || self.tool_dir != "/usr/local/libexec/rounds"
        {
            return Err(invalid("invalid Edi SSH configuration"));
        }
        Ok(())
    }

    pub(crate) fn ssh(&self) -> Command {
        self.ssh_with_identity(None)
    }

    fn ssh_with_identity(&self, identity: Option<&str>) -> Command {
        let mut ssh = Command::new("ssh");
        ssh.args(["-o", "BatchMode=yes", "-o", "ConnectTimeout=30"]);
        if let Some(path) = identity {
            ssh.args(["-i", path, "-o", "IdentitiesOnly=yes"]);
        }
        ssh.arg(&self.ssh_host);
        ssh
    }

    fn machine_command(&self) -> Command {
        let mut ssh = self.ssh_with_identity(self.scheduler_identity.as_deref());
        ssh.arg(format!("{}/current/rounds", self.tool_dir))
            .args(crate::host::MACHINE_ARGS);
        ssh
    }

    fn stream(&self, args: &[&str], timeout: Duration) -> io::Result<Relay> {
        let mut relay = Relay::spawn(self.machine_command(), timeout)?;
        crate::host::write_operands(&mut relay, args)?;
        Ok(relay)
    }

    pub(crate) fn request(
        &self,
        args: &[&str],
        contents: &[u8],
        timeout: Duration,
    ) -> io::Result<rounds_core::base::build::HostReply> {
        request_wire(self.machine_command(), args, contents, timeout)
    }

    pub(crate) fn mutate_child(
        &self,
        state: &State,
        slot: &str,
        action: &str,
        released_utc: Option<&str>,
        timeout: Duration,
    ) -> io::Result<HostReply> {
        mutate_child_with(
            slot,
            action,
            released_utc,
            timeout,
            |args, timeout| self.child_request(state, slot, args, timeout),
            crate::host::permit::issue,
        )
    }

    pub(super) fn reset_child_until(
        &self,
        state: &State,
        slot: &str,
        released_utc: Option<&str>,
        deadline: Instant,
    ) -> io::Result<HostReply> {
        mutate_child_with_budget(
            slot,
            "reset",
            released_utc,
            CallBudget::Until(deadline),
            |args, timeout| self.child_request(state, slot, args, timeout),
            crate::host::permit::issue,
        )
    }

    pub(super) fn release_child(
        &self,
        slot: &str,
        action: &str,
        released_utc: &str,
        fingerprint: Option<&str>,
        timeout: Duration,
    ) -> io::Result<HostReply> {
        let mut expected = fingerprint.map(str::to_owned);
        mutate_child_with(
            slot,
            action,
            Some(released_utc),
            timeout,
            |args, timeout| {
                let reply = self.request_child(expected.as_deref(), args, &[], timeout)?;
                if let Some(after) = rounds_core::queue::child_step_fingerprint(expected.as_deref(), &reply)? {
                    expected = Some(after.to_owned());
                }
                Ok(reply)
            },
            crate::host::permit::issue,
        )
    }

    fn request_child(
        &self,
        fingerprint: Option<&str>,
        args: &[&str],
        contents: &[u8],
        timeout: Duration,
    ) -> io::Result<HostReply> {
        let input = serde_json::to_vec(&crate::host::ChildInvocation {
            args: args.iter().map(|arg| (*arg).into()).collect(),
            fingerprint: fingerprint.map(str::to_owned),
        })?;
        request_input(self.machine_command(), args, input, contents, timeout)
    }

    pub(crate) fn child_request(
        &self,
        state: &State,
        slot: &str,
        args: &[&str],
        timeout: Duration,
    ) -> io::Result<HostReply> {
        rounds_core::queue::child_host_step(state, slot, |fingerprint| {
            self.request_child(fingerprint, args, &[], timeout)
        })
    }

    pub(super) fn stage_media(
        &self,
        state: &State,
        slot: &str,
        package: &rounds_core::run::Package,
        timeout: Duration,
    ) -> io::Result<String> {
        let deadline = Instant::now() + timeout;
        let path = crate::host::media::wire_path(slot);
        let (iso, contents) = candidate_iso(package)?;
        let size = contents.len().to_string();
        let reply = rounds_core::queue::child_host_step(state, slot, |fingerprint| {
            let remaining = deadline.saturating_duration_since(Instant::now());
            if remaining.is_zero() {
                return Err(io::Error::new(io::ErrorKind::TimedOut, "media staging deadline"));
            }
            self.request_child(fingerprint, &["put", &path, &size, &iso.sha256], &contents, remaining)
        })?;
        if reply.exit != 0 || reply.data["sha256"] != iso.sha256 {
            return Err(io::Error::other(format!("host media staging failed: {reply:?}")));
        }
        Ok(iso.sha256.clone())
    }

    pub(super) fn lifecycle(
        &self,
        state: &State,
        slot: &str,
        action: Lifecycle<'_>,
        timeout: Duration,
    ) -> io::Result<()> {
        let path = crate::host::media::wire_path(slot);
        let args: &[&str] = match action {
            Lifecycle::Start => return Err(invalid("Start requires job admission handling")),
            Lifecycle::Stop => return Err(invalid("Stop requires a job journal boundary")),
            Lifecycle::InsertMedia(digest) => &["media", "insert", slot, &path, digest],
            Lifecycle::EjectMedia => &["media", "eject", slot],
        };
        let reply = self.child_request(state, slot, args, timeout)?;
        if reply.exit != 0 {
            return Err(io::Error::other(format!("host lifecycle {action:?} failed: {reply:?}")));
        }
        Ok(())
    }

    pub(super) fn stop(
        &self,
        state: &State,
        slot: &str,
        since: &str,
        timeout: Duration,
    ) -> io::Result<Option<rounds_core::host::xid::StopFault>> {
        let reply = self.stop_request(state, slot, since, Some("--require-clean"), timeout)?;
        stop_fault(reply)
    }

    pub(crate) fn stop_request(
        &self,
        state: &State,
        slot: &str,
        since: &str,
        mode: Option<&str>,
        timeout: Duration,
    ) -> io::Result<HostReply> {
        let since =
            rounds_core::state::parse_utc_seconds(since).ok_or_else(|| invalid("invalid job journal boundary"))?;
        let since_us = since.as_micros().to_string();
        let mut args = vec!["child", "stop", slot, "--since-us", &since_us];
        args.extend(mode);
        self.child_request(state, slot, &args, timeout)
    }
}

fn candidate_iso(package: &rounds_core::run::Package) -> io::Result<(&rounds_core::artifact::ArtifactFile, Vec<u8>)> {
    let mut isos = package.artifact.files.iter().filter(|file| file.role == "iso");
    let iso = isos.next().ok_or_else(|| invalid("artifact has no install ISO"))?;
    let name = std::path::Path::new(&iso.path);
    if isos.next().is_some()
        || name.parent() != Some(std::path::Path::new("iso"))
        || name.extension().is_none_or(|ext| ext != "iso")
        || !(1..=crate::host::media::MAX_BYTES).contains(&iso.bytes)
    {
        return Err(invalid("invalid artifact install ISO entry"));
    }
    let path = package.directory.join(name);
    if !std::fs::symlink_metadata(&path)?.is_file() {
        return Err(invalid("artifact install ISO is not a regular file"));
    }
    let file = std::fs::File::open(path)?;
    let mut contents = Vec::new();
    file.take(iso.bytes + 1).read_to_end(&mut contents)?;
    if contents.len() as u64 != iso.bytes || rounds_core::sha256(contents.as_slice())? != iso.sha256 {
        return Err(invalid("artifact install ISO does not match its manifest"));
    }
    Ok((iso, contents))
}

pub(crate) fn request_wire(
    command: Command,
    args: &[&str],
    contents: &[u8],
    timeout: Duration,
) -> io::Result<HostReply> {
    request_input(command, args, serde_json::to_vec(args)?, contents, timeout)
}

pub(crate) fn request_input(
    command: Command,
    args: &[&str],
    mut input: Vec<u8>,
    contents: &[u8],
    timeout: Duration,
) -> io::Result<HostReply> {
    input.push(b'\n');
    input.extend_from_slice(contents);
    let report = process::run_with_input(
        command,
        args.iter().take(2).map(|arg| (*arg).into()).collect(),
        &input,
        timeout,
        true,
    )?;
    let value: Value = serde_json::from_str(report.stdout.as_deref().unwrap_or_default())?;
    if value["schema"] != "rounds.host/1"
        || value["exit"].as_i64() != report.exit.map(i64::from)
        || value["ok"] != (report.exit == Some(0))
    {
        return Err(invalid("invalid host response envelope"));
    }
    Ok(serde_json::from_value(value)?)
}

#[derive(Clone, Copy)]
pub(crate) enum CallBudget {
    Fixed(Duration),
    Until(Instant),
}

impl CallBudget {
    pub(super) fn duration(self) -> io::Result<Duration> {
        match self {
            Self::Fixed(timeout) => Ok(timeout),
            Self::Until(deadline) => super::prepare::remaining(deadline),
        }
    }

    fn permit_step(self, cap: Duration) -> io::Result<Duration> {
        match self {
            Self::Fixed(_) => Ok(cap),
            Self::Until(_) => Ok(self.duration()?.min(cap)),
        }
    }
}

pub(crate) fn mutate_child_with(
    slot: &str,
    action: &str,
    released_utc: Option<&str>,
    timeout: Duration,
    request: impl FnMut(&[&str], Duration) -> io::Result<HostReply>,
    issue: impl FnOnce(&str, &str, crate::host::permit::Scope, Option<&str>, Duration) -> io::Result<(String, String)>,
) -> io::Result<HostReply> {
    mutate_child_with_budget(slot, action, released_utc, CallBudget::Fixed(timeout), request, issue)
}

fn mutate_child_with_budget(
    slot: &str,
    action: &str,
    released_utc: Option<&str>,
    budget: CallBudget,
    mut request: impl FnMut(&[&str], Duration) -> io::Result<HostReply>,
    issue: impl FnOnce(&str, &str, crate::host::permit::Scope, Option<&str>, Duration) -> io::Result<(String, String)>,
) -> io::Result<HostReply> {
    let reply = request(
        &["child", "permit-scope", slot],
        budget.permit_step(Duration::from_secs(30))?,
    )?;
    if reply.exit != 0 {
        return Ok(reply);
    }
    let scope = serde_json::from_value(reply.data)?;
    let (body, signature) = issue(
        slot,
        action,
        scope,
        released_utc,
        budget.permit_step(crate::host::permit::CRYPTO_TIMEOUT)?,
    )?;
    request(
        &["child", action, slot, "--permit", &body, &signature],
        budget.duration()?,
    )
}

#[cfg(test)]
#[test]
fn expired_preparation_deadline_prevents_reset() {
    let deadline = Instant::now() + Duration::from_millis(250);
    let mut signed = false;
    let error = mutate_child_with_budget(
        "c04",
        "reset",
        None,
        CallBudget::Until(deadline),
        |args, budget| {
            assert_eq!(args, ["child", "permit-scope", "c04"], "reset after deadline");
            assert!(budget <= Duration::from_millis(250));
            Ok(HostReply {
                exit: 0,
                data: serde_json::json!({"child":"child/rounds/c04","seq":1,"hold_seq":null}),
                refused_reason: None,
                error: None,
            })
        },
        |_, _, _, _, _| {
            signed = true;
            std::thread::sleep(deadline.saturating_duration_since(Instant::now()));
            Ok(("permit".into(), "signature".into()))
        },
    )
    .unwrap_err();
    assert!(signed, "fixture did not reach signing before the deadline");
    assert_eq!(error.kind(), io::ErrorKind::TimedOut);
}

#[cfg(test)]
#[test]
fn quarantine_release_keeps_its_full_mutation_budget() {
    let timeout = Duration::from_secs(120);
    let released = "2026-12-07T00:00:00Z";
    let mut calls = 0;
    mutate_child_with(
        "c04",
        "release",
        Some(released),
        timeout,
        |args, budget| {
            calls += 1;
            let data = match args {
                ["child", "permit-scope", "c04"] => {
                    assert_eq!(budget, Duration::from_secs(30));
                    serde_json::json!({"child":"child/rounds/c04","seq":1,"hold_seq":1})
                }
                ["child", "release", "c04", "--permit", "permit", "signature"] => {
                    assert_eq!(budget, timeout, "signing consumed the mutation budget");
                    serde_json::Value::Null
                }
                _ => panic!("unexpected child request: {args:?}"),
            };
            Ok(HostReply {
                exit: 0,
                data,
                refused_reason: None,
                error: None,
            })
        },
        |_, _, _, release, budget| {
            assert_eq!(release, Some(released));
            assert_eq!(budget, crate::host::permit::CRYPTO_TIMEOUT);
            std::thread::sleep(Duration::from_millis(25));
            Ok(("permit".into(), "signature".into()))
        },
    )
    .unwrap();
    assert_eq!(calls, 2);
}

pub(crate) fn stop_fault(reply: HostReply) -> io::Result<Option<rounds_core::host::xid::StopFault>> {
    match reply.exit {
        0 => Ok(None),
        2 if !reply.data["stop_fault"].is_null() => Ok(Some(serde_json::from_value(reply.data["stop_fault"].clone())?)),
        _ => Err(io::Error::other(format!("host child stop failed: {reply:?}"))),
    }
}

impl rounds_core::base::build::Host for &Edi {
    fn put_runner(&mut self, path: &str, contents: &[u8]) -> io::Result<rounds_core::base::build::HostReply> {
        let digest = rounds_core::sha256(contents)?;
        self.request(
            &["put", path, &contents.len().to_string(), &digest],
            contents,
            Duration::from_secs(120),
        )
    }

    fn build(&mut self, args: &[&str]) -> io::Result<rounds_core::base::build::HostReply> {
        self.request(args, &[], Duration::from_secs(7200))
    }
}

trait RelayTransport {
    fn open(&self, slot: &str, timeout: Duration) -> io::Result<Relay>;
}

impl RelayTransport for Edi {
    fn open(&self, slot: &str, timeout: Duration) -> io::Result<Relay> {
        if !rounds_core::host::SLOTS[1..].contains(&slot) {
            return Err(invalid("invalid relay slot"));
        }
        self.stream(&["runner", slot], timeout)
    }
}

pub(super) fn connect(edi: &Edi, slot: &str, tool_id: &str, timeout: Duration) -> io::Result<Client<Relay>> {
    connect_transport(edi, slot, tool_id, timeout)
}

fn connect_transport(
    transport: &impl RelayTransport,
    slot: &str,
    tool_id: &str,
    timeout: Duration,
) -> io::Result<Client<Relay>> {
    Client::connect_with_deadlines(transport.open(slot, timeout)?, tool_id, Relay::arm, |_| Ok(()))
}

pub(crate) struct Relay {
    child: Child,
    stream: UnixStream,
    deadline: Instant,
    first_arm: bool,
}

impl Relay {
    fn spawn(mut command: Command, timeout: Duration) -> io::Result<Self> {
        let deadline = Instant::now() + timeout;
        let (stream, remote) = UnixStream::pair()?;
        let input: OwnedFd = remote.try_clone()?.into();
        let output: OwnedFd = remote.into();
        let child = command.stdin(Stdio::from(input)).stdout(Stdio::from(output)).spawn()?;
        Ok(Self {
            child,
            stream,
            deadline,
            first_arm: true,
        })
    }

    fn arm(&mut self, timeout: Duration) -> io::Result<()> {
        let deadline = Instant::now() + timeout;
        self.deadline = if self.first_arm {
            deadline.min(self.deadline)
        } else {
            deadline
        };
        self.first_arm = false;
        Ok(())
    }

    fn remaining(&self) -> io::Result<Duration> {
        let remaining = self.deadline.saturating_duration_since(Instant::now());
        if remaining.is_zero() {
            Err(io::Error::new(io::ErrorKind::TimedOut, "runner relay deadline"))
        } else {
            Ok(remaining)
        }
    }

    fn timed<T>(result: io::Result<T>) -> io::Result<T> {
        result.map_err(|err| {
            if err.kind() == io::ErrorKind::WouldBlock {
                io::Error::new(io::ErrorKind::TimedOut, "runner relay deadline")
            } else {
                err
            }
        })
    }
}

impl Read for Relay {
    fn read(&mut self, bytes: &mut [u8]) -> io::Result<usize> {
        self.stream.set_read_timeout(Some(self.remaining()?))?;
        Self::timed(self.stream.read(bytes))
    }
}

impl Write for Relay {
    fn write(&mut self, bytes: &[u8]) -> io::Result<usize> {
        self.stream.set_write_timeout(Some(self.remaining()?))?;
        Self::timed(self.stream.write(bytes))
    }

    fn flush(&mut self) -> io::Result<()> {
        self.stream.flush()
    }
}

impl Drop for Relay {
    fn drop(&mut self) {
        let _ = self.stream.shutdown(std::net::Shutdown::Both);
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

use rounds_core::host::xid::{Feed, Row};
use std::collections::BTreeMap;
use std::io::{BufRead, BufReader};

pub(crate) struct Journal {
    edi: Edi,
    stream: Option<BufReader<Relay>>,
    slots: BTreeMap<String, String>,
    boot: Option<String>,
    cursor: String,
    boundary: Option<String>,
    since_us: u64,
    partial: Vec<u8>,
    last_row: Instant,
    reconnects: u8,
    next_probe: Instant,
    failed_probes: u8,
}

impl Journal {
    pub(crate) fn open(edi: Edi, since: &str) -> io::Result<Box<dyn Feed>> {
        let since_us = rounds_core::state::parse_utc_seconds(since)
            .ok_or_else(|| invalid("invalid job start time"))?
            .as_micros()
            .try_into()
            .map_err(io::Error::other)?;
        Ok(Box::new(Self {
            edi,
            stream: None,
            slots: BTreeMap::new(),
            boot: None,
            cursor: "boot".into(),
            boundary: None,
            since_us,
            partial: Vec::new(),
            last_row: Instant::now(),
            reconnects: 0,
            next_probe: Instant::now() + Duration::from_secs(60),
            failed_probes: 0,
        }))
    }

    fn line(&mut self) -> io::Result<Option<Value>> {
        let stream = self.stream.as_mut().expect("journal connection");
        stream.get_mut().arm(Duration::from_millis(100))?;
        let limit = (1 << 20) - self.partial.len();
        if limit == 0 {
            return Err(invalid("oversized journal row"));
        }
        let read = stream.take(limit as u64).read_until(b'\n', &mut self.partial);
        match read {
            Ok(0) => Err(io::Error::new(io::ErrorKind::UnexpectedEof, "journal disconnected")),
            Ok(_) if self.partial.ends_with(b"\n") => {
                let row = serde_json::from_slice(&self.partial)?;
                self.partial.clear();
                Ok(Some(row))
            }
            Ok(_) => Err(invalid("incomplete or oversized journal row")),
            Err(error) if error.kind() == io::ErrorKind::TimedOut => Ok(None),
            Err(error) => Err(error),
        }
    }

    fn status(edi: &Edi) -> io::Result<Value> {
        let reply = edi.request(&["status"], &[], Duration::from_secs(15))?;
        if reply.exit != 0 {
            return Err(io::Error::other("host status failed"));
        }
        Ok(reply.data)
    }

    fn check_health(
        &mut self,
        now: Instant,
        silent: bool,
        status: impl FnOnce(&Edi) -> io::Result<Value>,
    ) -> io::Result<()> {
        if !silent && now < self.next_probe {
            return Ok(());
        }
        self.next_probe = now + Duration::from_secs(60);
        let status = status(&self.edi);
        let status = match status {
            Ok(status) => {
                self.failed_probes = 0;
                status
            }
            Err(_) if silent => {
                return Err(io::Error::new(io::ErrorKind::TimedOut, "journal follow silent"));
            }
            Err(error) => {
                self.failed_probes += 1;
                return if self.failed_probes >= 3 {
                    Err(invalid(format!("three host health probes failed: {error}")))
                } else {
                    Ok(())
                };
            }
        };
        if status["manager_state"] != "active" {
            return Err(invalid("nvidia-vgpu-mgr unit is not active"));
        }
        if self.boot.as_deref().is_some_and(|boot| status["boot"] != boot) {
            return Err(invalid("journal host rebooted"));
        }
        Ok(())
    }

    fn follow(&self) -> io::Result<BufReader<Relay>> {
        validate_cursor(&self.cursor)?;
        let stream = self
            .edi
            .stream(&["journal", "follow", "--since", &self.cursor], Duration::from_secs(30))?;
        Ok(BufReader::new(stream))
    }

    fn header(&mut self, stream: &mut BufReader<Relay>) -> io::Result<()> {
        stream.get_mut().arm(Duration::from_secs(30))?;
        let mut line = String::new();
        (&mut *stream).take(16_384).read_line(&mut line)?;
        let header: Value = serde_json::from_str(&line)?;
        let boot = header["boot"]
            .as_str()
            .ok_or_else(|| invalid("missing journal boot ID"))?;
        if self.boot.as_deref().is_some_and(|previous| previous != boot) {
            return Err(invalid("journal host rebooted"));
        }
        self.slots = serde_json::from_value(header["slots"].clone())?;
        self.boot = Some(boot.into());
        self.boundary = match &header["tail"] {
            Value::Null if header.get("tail").is_some() => None,
            Value::String(cursor) => {
                validate_cursor(cursor)?;
                Some(cursor.clone())
            }
            _ => return Err(invalid("missing journal tail")),
        };
        Ok(())
    }

    fn begin_follow(&mut self) -> io::Result<()> {
        let mut stream = self.follow()?;
        let old_boundary = self.boundary.take();
        self.header(&mut stream)?;
        self.boundary = old_boundary;
        self.stream = Some(stream);
        self.last_row = Instant::now();
        Ok(())
    }

    fn poll(&mut self) -> io::Result<Option<Row>> {
        if self.stream.is_none() {
            self.begin_follow()?;
        }
        let row = self.line()?;
        self.poll_row(row, Instant::now, Self::status)
    }

    fn poll_row(
        &mut self,
        row: Option<Value>,
        now: impl Fn() -> Instant,
        status: impl FnOnce(&Edi) -> io::Result<Value>,
    ) -> io::Result<Option<Row>> {
        let at = now();
        let Some(row) = row else {
            if at.duration_since(self.last_row) >= Duration::from_secs(30) {
                self.check_health(at, true, status)?;
                self.last_row = now();
            }
            return Ok(None);
        };
        self.last_row = at;
        if let Some(cursor) = row["__CURSOR"].as_str() {
            self.cursor = cursor.into();
        }
        self.reconnects = 0;
        rounds_core::host::xid::journal_row(&row, self.since_us)
    }
}

fn validate_cursor(cursor: &str) -> io::Result<()> {
    if cursor.is_empty()
        || !cursor
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b";=_-".contains(&b))
    {
        return Err(invalid("invalid journal cursor"));
    }
    Ok(())
}

impl Feed for Journal {
    fn begin_boundary(&mut self) -> io::Result<()> {
        let mut sample = self.follow()?;
        self.header(&mut sample)?;
        if self.stream.is_none() {
            self.stream = Some(sample);
            self.last_row = Instant::now();
        }
        Ok(())
    }

    fn boundary_reached(&self) -> bool {
        self.boundary.as_ref().is_none_or(|tail| tail == &self.cursor)
    }

    fn slots(&self) -> &BTreeMap<String, String> {
        &self.slots
    }

    fn next(&mut self) -> io::Result<Option<Row>> {
        self.check_health(Instant::now(), false, Self::status)?;
        self.poll_with_reconnect(Self::poll)
    }
}

impl Journal {
    fn poll_with_reconnect(
        &mut self,
        poll: impl FnOnce(&mut Self) -> io::Result<Option<Row>>,
    ) -> io::Result<Option<Row>> {
        match poll(self) {
            Ok(row) => Ok(row),
            Err(error) if error.kind() != io::ErrorKind::InvalidInput && self.reconnects < 3 => {
                self.reconnects += 1;
                self.stream = None;
                self.partial.clear();
                Ok(None)
            }
            Err(error) => Err(error),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn install_iso_is_selected_and_verified_from_artifact_manifest() {
        let directory = std::env::temp_dir().join(format!("fu552-candidate-{}", std::process::id()));
        let path = "iso/OSVGPU_20261207_1.iso";
        std::fs::create_dir_all(directory.join("iso")).unwrap();
        std::fs::write(directory.join(path), b"iso").unwrap();
        let package = rounds_core::run::Package {
            artifact: serde_json::from_value(serde_json::json!({
                "schema":"rounds.artifact/1","tree":"","key":"","key_text":"","commit":null,
                "profile":{},"toolchain":"","recipe":1,"source_date_epoch":0,"versions":{},
                "build_log":null,"built_utc":"","duration_ms":0,"files":[
                    {"path":path,"role":"iso","bytes":3,"sha256":rounds_core::sha256(&b"iso"[..]).unwrap()}
                ]
            }))
            .unwrap(),
            directory: directory.clone(),
            guest_directory: String::new(),
            test_paths: BTreeMap::new(),
        };
        assert_eq!(candidate_iso(&package).unwrap().1, b"iso");
        std::fs::write(directory.join(path), b"bad").unwrap();
        assert!(candidate_iso(&package).is_err());
        std::fs::remove_dir_all(directory).unwrap();
    }

    fn journal_replay(start: Instant) -> Journal {
        Journal {
            edi: Edi::runner_check(),
            stream: None,
            slots: BTreeMap::new(),
            boot: Some("initial".into()),
            cursor: "boot".into(),
            boundary: None,
            since_us: 0,
            partial: Vec::new(),
            last_row: start,
            reconnects: 0,
            next_probe: start + Duration::from_secs(60),
            failed_probes: 0,
        }
    }

    #[test]
    fn quiet_journal_continues_after_healthy_probe() {
        let start = Instant::now();
        let mut journal = journal_replay(start);
        let quiet = start + Duration::from_secs(31);
        let result = journal.poll_with_reconnect(|journal| {
            journal.poll_row(
                None,
                || quiet,
                |_| Ok(serde_json::json!({"manager_state": "active", "boot": "initial"})),
            )
        });
        assert!(result.unwrap().is_none());
        assert_eq!(journal.last_row, quiet, "successful probe restarts the silence timer");
        assert_eq!(journal.reconnects, 0);
        assert!(
            journal
                .poll_row(None, || quiet + Duration::from_secs(29), |_| panic!("unexpected probe"))
                .unwrap()
                .is_none()
        );
    }

    #[test]
    fn quiet_journal_with_failed_probe_exhausts_reconnects() {
        let start = Instant::now();
        let mut journal = journal_replay(start);
        for attempt in 0..=3 {
            // A re-established follower starts a fresh silence interval.
            journal.last_row = start + Duration::from_secs(31 * attempt);
            let quiet = journal.last_row + Duration::from_secs(31);
            let result = journal
                .poll_with_reconnect(|journal| journal.poll_row(None, || quiet, |_| Err(io::Error::other("offline"))));
            if attempt < 3 {
                assert!(result.unwrap().is_none());
            } else {
                let error = result.err().expect("journal must report instability");
                assert_eq!(error.kind(), io::ErrorKind::TimedOut);
                assert_eq!(error.to_string(), "journal follow silent");
            }
        }
    }

    #[test]
    fn quiet_journal_with_changed_boot_reports_instability_immediately() {
        let start = Instant::now();
        let mut journal = journal_replay(start);
        let quiet = start + Duration::from_secs(31);
        let result = journal.poll_with_reconnect(|journal| {
            journal.poll_row(
                None,
                || quiet,
                |_| Ok(serde_json::json!({"manager_state": "active", "boot": "rebooted"})),
            )
        });
        assert_eq!(
            result.err().expect("reboot must report instability").to_string(),
            "journal host rebooted"
        );
        assert_eq!(journal.reconnects, 0);
    }

    #[test]
    fn relay_uses_bidirectional_stdio_and_honors_deadline() {
        let mut relay = Relay::spawn(Command::new("/usr/bin/cat"), Duration::from_secs(5)).unwrap();
        let spawn_deadline = relay.deadline;
        relay.arm(Duration::from_secs(150)).unwrap();
        assert_eq!(relay.deadline, spawn_deadline);
        relay.arm(Duration::from_secs(30)).unwrap();
        assert!(relay.deadline > spawn_deadline);
        relay.write_all(b"\0\xffframe").unwrap();
        let mut echo = [0; 7];
        relay.read_exact(&mut echo).unwrap();
        assert_eq!(&echo, b"\0\xffframe");
        relay.arm(Duration::from_millis(50)).unwrap();
        assert_eq!(relay.read(&mut echo).unwrap_err().kind(), io::ErrorKind::TimedOut);
    }
}
