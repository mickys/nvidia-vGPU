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
    tool_dir: String,
}

impl Edi {
    pub(crate) fn runner_check() -> Self {
        Self {
            ssh_host: "edi".into(),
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
            || self.tool_dir != "/usr/local/libexec/rounds"
        {
            return Err(invalid("invalid Edi SSH configuration"));
        }
        Ok(())
    }

    pub(crate) fn ssh(&self) -> Command {
        let mut ssh = Command::new("ssh");
        ssh.args(["-o", "BatchMode=yes", "-o", "ConnectTimeout=30", &self.ssh_host]);
        ssh
    }

    fn command(&self, args: &[&str]) -> Command {
        let mut ssh = self.ssh();
        ssh.arg(format!("{}/current/rounds", self.tool_dir)).args(args);
        ssh
    }

    pub(super) fn request(
        &self,
        args: &[&str],
        contents: &[u8],
        timeout: Duration,
    ) -> io::Result<rounds_core::base::build::HostReply> {
        let mut input = serde_json::to_vec(args)?;
        Self::request_input(self, args, &mut input, contents, timeout)
    }

    fn request_input(
        &self,
        args: &[&str],
        input: &mut Vec<u8>,
        contents: &[u8],
        timeout: Duration,
    ) -> io::Result<HostReply> {
        input.push(b'\n');
        input.extend_from_slice(contents);
        let wire = ["--json", "host", "--stdin-argv"];
        let report = process::run_with_input(
            self.command(&wire),
            args.iter().take(2).map(|arg| (*arg).into()).collect(),
            input,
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

    pub(crate) fn child_request(
        &self,
        state: &State,
        slot: &str,
        args: &[&str],
        timeout: Duration,
    ) -> io::Result<HostReply> {
        rounds_core::queue::child_host_step(state, slot, |fingerprint| {
            let mut input = serde_json::to_vec(&crate::host::ChildInvocation {
                args: args.iter().map(|arg| (*arg).into()).collect(),
                fingerprint: fingerprint.map(str::to_owned),
            })?;
            self.request_input(args, &mut input, &[], timeout)
        })
    }

    pub(super) fn lifecycle(&self, state: &State, slot: &str, action: Lifecycle, timeout: Duration) -> io::Result<()> {
        if !rounds_core::host::SLOTS[1..].contains(&slot) {
            return Err(invalid("invalid lifecycle slot"));
        }
        let args: &[&str] = match action {
            Lifecycle::Start => &["child", "start", slot],
            Lifecycle::Stop => &["child", "stop", slot, "--require-clean"],
            Lifecycle::InsertMedia => return Err(unsupported("PT-18 host media staging is unavailable")),
        };
        let reply = self.child_request(state, slot, args, timeout)?;
        if reply.exit != 0 {
            return Err(io::Error::other(format!(
                "host child {action:?} failed: {}",
                reply.data
            )));
        }
        Ok(())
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

pub(super) fn unsupported(reason: &str) -> io::Error {
    io::Error::new(io::ErrorKind::Unsupported, reason)
}

trait RelayTransport {
    fn open(&self, slot: &str, timeout: Duration) -> io::Result<Relay>;
}

impl RelayTransport for Edi {
    fn open(&self, slot: &str, timeout: Duration) -> io::Result<Relay> {
        if !rounds_core::host::SLOTS[1..].contains(&slot) {
            return Err(invalid("invalid relay slot"));
        }
        Relay::spawn(self.command(&["host", "runner", slot]), timeout)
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

    fn check_health(&mut self) -> io::Result<()> {
        if Instant::now() < self.next_probe {
            return Ok(());
        }
        self.next_probe = Instant::now() + Duration::from_secs(60);
        let args = ["--json", "host", "status"];
        let status = process::run(
            self.edi.command(&args),
            args.map(str::to_owned).to_vec(),
            b"",
            Duration::from_secs(15),
        )
        .and_then(|report| {
            if report.exit != Some(0) {
                return Err(io::Error::other("host status failed"));
            }
            serde_json::from_str::<Value>(report.stdout.as_deref().unwrap_or_default()).map_err(Into::into)
        });
        let status = match status {
            Ok(status) => {
                self.failed_probes = 0;
                status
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
        let status = &status["data"];
        if status["manager_state"] != "active" {
            return Err(invalid("nvidia-vgpu-mgr unit is not active"));
        }
        if self.boot.as_deref().is_some_and(|boot| status["boot"] != boot) {
            return Err(invalid("journal host rebooted"));
        }
        Ok(())
    }

    fn follow(&self) -> io::Result<BufReader<Relay>> {
        let cursor = quote_cursor(&self.cursor)?;
        let cmd = self.edi.command(&["host", "journal", "follow", "--since", &cursor]);
        Ok(BufReader::new(Relay::spawn(cmd, Duration::from_secs(30))?))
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
                quote_cursor(cursor)?;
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
        if self.last_row.elapsed() >= Duration::from_secs(30) {
            return Err(io::Error::new(io::ErrorKind::TimedOut, "journal follow silent"));
        }
        let Some(row) = self.line()? else { return Ok(None) };
        self.last_row = Instant::now();
        if let Some(cursor) = row["__CURSOR"].as_str() {
            self.cursor = cursor.into();
        }
        self.reconnects = 0;
        let message = match &row["MESSAGE"] {
            Value::String(message) => message.clone(),
            Value::Array(bytes) => {
                let bytes = bytes
                    .iter()
                    .map(|value| value.as_u64().and_then(|byte| u8::try_from(byte).ok()))
                    .collect::<Option<Vec<_>>>()
                    .ok_or_else(|| invalid("invalid journal message bytes"))?;
                String::from_utf8_lossy(&bytes).into_owned()
            }
            _ => return Ok(None),
        };
        let timestamp_us = row["__REALTIME_TIMESTAMP"]
            .as_str()
            .and_then(|timestamp| timestamp.parse::<u64>().ok());
        let historical = timestamp_us.is_none_or(|timestamp| timestamp < self.since_us);
        let message = if row["SYSLOG_IDENTIFIER"] == "nvidia-vgpu-mgr" {
            let pid = row["SYSLOG_PID"]
                .as_str()
                .or_else(|| row["_PID"].as_str())
                .unwrap_or_default();
            format!("nvidia-vgpu-mgr[{pid}]: {message}")
        } else {
            message
        };
        Ok(Some(Row {
            message,
            historical,
            timestamp_us,
        }))
    }
}

fn quote_cursor(cursor: &str) -> io::Result<String> {
    if cursor.is_empty()
        || !cursor
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b";=_-".contains(&b))
    {
        return Err(invalid("invalid journal cursor"));
    }
    Ok(format!("'{cursor}'"))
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
        self.check_health()?;
        match self.poll() {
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
    fn relay_uses_bidirectional_stdio_and_honors_deadline() {
        let mut relay = Relay::spawn(Command::new("/usr/bin/cat"), Duration::from_secs(5)).unwrap();
        relay.arm(Duration::from_secs(150)).unwrap();
        relay.write_all(b"\0\xffframe").unwrap();
        let mut echo = [0; 7];
        relay.read_exact(&mut echo).unwrap();
        assert_eq!(&echo, b"\0\xffframe");
        relay.arm(Duration::from_millis(50)).unwrap();
        assert_eq!(relay.read(&mut echo).unwrap_err().kind(), io::ErrorKind::TimedOut);
    }
}
