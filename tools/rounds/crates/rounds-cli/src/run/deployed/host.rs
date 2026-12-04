use rounds_core::exchange::process;
use rounds_core::run::Lifecycle;
use rounds_core::runner_client::Client;
use rounds_core::state::invalid;
use serde::Deserialize;
use serde_json::Value;
use std::io::{self, Read, Write};
use std::os::fd::OwnedFd;
use std::os::unix::net::UnixStream;
use std::process::{Child, Command, Stdio};
use std::time::{Duration, Instant};

#[derive(Deserialize)]
pub(super) struct Edi {
    ssh_host: String,
    tool_dir: String,
}

impl Edi {
    pub(super) fn validate(&self) -> io::Result<()> {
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

    fn command(&self, args: &[&str]) -> Command {
        let mut ssh = Command::new("ssh");
        ssh.args(["-o", "BatchMode=yes", "-o", "ConnectTimeout=30", &self.ssh_host])
            .arg(format!("{}/current/rounds", self.tool_dir))
            .args(args);
        ssh
    }

    pub(super) fn request(
        &self,
        args: &[&str],
        contents: &[u8],
        timeout: Duration,
    ) -> io::Result<rounds_core::base::build::HostReply> {
        let mut input = serde_json::to_vec(args)?;
        input.push(b'\n');
        input.extend_from_slice(contents);
        let wire = ["--json", "host", "--stdin-argv"];
        let report = process::run_with_input(
            self.command(&wire),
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

    pub(super) fn lifecycle(&self, slot: &str, action: Lifecycle, timeout: Duration) -> io::Result<()> {
        if !rounds_core::host::SLOTS[1..].contains(&slot) {
            return Err(invalid("invalid lifecycle slot"));
        }
        let args: &[&str] = match action {
            Lifecycle::Start => &["--json", "host", "child", "start", slot],
            Lifecycle::Stop => &["--json", "host", "child", "stop", slot, "--require-clean"],
            Lifecycle::InsertMedia => return Err(unsupported("PT-18 host media staging is unavailable")),
        };
        let report = process::run(
            self.command(args),
            args.iter().map(|arg| (*arg).into()).collect(),
            b"",
            timeout,
        )?;
        let reply: Value = serde_json::from_str(report.stdout.as_deref().unwrap_or_default())?;
        if report.exit != Some(0) || reply["schema"] != "rounds.host/1" || reply["ok"] != true {
            return Err(io::Error::other(format!("host child {action:?} failed: {reply}")));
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
