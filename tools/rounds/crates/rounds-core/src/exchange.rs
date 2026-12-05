//! External command recordings and ordered, fail-closed replay.
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, VecDeque};

mod payload;
pub use payload::Payload;
#[cfg(unix)]
pub use payload::decode as decode_qga_output;
#[cfg(unix)]
pub use payload::encode as encode_qga_output;
#[cfg(unix)]
pub(crate) use payload::{rewrite_pull, rewrite_push};
use std::io::{self, BufRead};

#[derive(Debug, Deserialize, Serialize)]
pub struct Header {
    pub recorded_utc: String,
    pub recorder_tool_id: String,
    pub old_tool: String,
    pub command: Vec<String>,
}

#[derive(Debug, Default, Deserialize, Serialize)]
pub struct Exchange {
    pub call: Option<String>,
    pub argv: Vec<String>,
    pub stdin_sha256: Option<String>,
    pub exit: Option<i32>,
    pub signal: Option<i32>,
    pub cancelled: Option<Cancellation>,
    pub stdout: Option<String>,
    pub stderr: Option<String>,
    pub duration_ms: u64,
    #[serde(default)]
    pub depth: u32,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub payloads: Vec<Payload>,
}

#[derive(Debug, Deserialize, Serialize)]
pub struct Cancellation {
    pub cause: String,
    pub pgid: Option<i32>,
    pub term_sent: bool,
    pub kill_sent: bool,
    pub survivors: Vec<i32>,
    pub units: Vec<String>,
}

#[derive(Debug)]
pub enum ReplayEnd<'a> {
    Exit(i32),
    Signal(i32),
    Cancelled(&'a Cancellation),
}

impl Exchange {
    pub fn end(&self) -> io::Result<ReplayEnd<'_>> {
        match (self.exit, self.signal, &self.cancelled) {
            (Some(exit), None, None) => Ok(ReplayEnd::Exit(exit)),
            (None, Some(signal), None) => Ok(ReplayEnd::Signal(signal)),
            (None, None, Some(cancelled)) => Ok(ReplayEnd::Cancelled(cancelled)),
            _ => Err(io::Error::other("expected exactly one exchange outcome")),
        }
    }
}

pub fn stdin_digest(stdin: &[u8]) -> String {
    format!("{:x}", Sha256::digest(stdin))
}

pub struct Replay {
    pub header: Header,
    exchanges: VecDeque<Exchange>,
    nested: Vec<Exchange>,
    payloads: BTreeMap<String, Vec<u8>>,
}

impl Replay {
    pub fn read(reader: impl BufRead) -> io::Result<Self> {
        let mut lines = reader.lines();
        let header = lines
            .next()
            .ok_or_else(|| io::Error::other("missing fixture header"))??;
        let mut replay = Self {
            header: serde_json::from_str(&header)?,
            exchanges: VecDeque::new(),
            nested: Vec::new(),
            payloads: BTreeMap::new(),
        };
        for line in lines {
            let exchange: Exchange = serde_json::from_str(&line?)?;
            exchange.end()?;
            if exchange.depth == 0 {
                replay.exchanges.push_back(exchange);
            } else {
                replay.nested.push(exchange);
            }
        }
        Ok(replay)
    }

    pub fn nested(&self) -> &[Exchange] {
        &self.nested
    }

    pub fn supply_payload(&mut self, bytes: Vec<u8>) {
        self.payloads.insert(stdin_digest(&bytes), bytes);
    }

    pub fn run(&mut self, argv: &[String], stdin: &[u8]) -> io::Result<Exchange> {
        let next = self
            .exchanges
            .front()
            .ok_or_else(|| io::Error::other("fixture exhausted"))?;
        if !payload::matches_argv(next, argv)? {
            return Err(io::Error::other(format!("expected {:?}, got {argv:?}", next.argv)));
        }
        if let Some(expected) = &next.stdin_sha256
            && *expected != stdin_digest(stdin)
        {
            return Err(io::Error::other(format!("stdin digest mismatch for {argv:?}")));
        }
        let stdout = payload::replay_stdout(next, &self.payloads)?;
        let mut next = self.exchanges.pop_front().expect("checked above");
        next.stdout = stdout;
        Ok(next)
    }

    pub fn finish(self) -> io::Result<()> {
        if self.exchanges.is_empty() {
            Ok(())
        } else {
            Err(io::Error::other(format!(
                "{} unconsumed exchanges",
                self.exchanges.len()
            )))
        }
    }
}

#[cfg(unix)]
pub mod process {
    use super::*;
    use std::io::{Read, Write};
    use std::os::unix::process::{CommandExt, ExitStatusExt};
    use std::process::{Command, Stdio};
    use std::thread;
    use std::time::{Duration, Instant};

    pub fn run(command: Command, argv: Vec<String>, stdin: &[u8], timeout: Duration) -> io::Result<Exchange> {
        run_with_input(command, argv, stdin, timeout, false)
    }

    pub fn run_bounded(
        command: Command,
        argv: Vec<String>,
        timeout: Duration,
        max_stream_bytes: u64,
    ) -> io::Result<Exchange> {
        run_inner(command, argv, b"", timeout, false, Some(max_stream_bytes))
    }

    pub fn run_with_input(
        command: Command,
        argv: Vec<String>,
        stdin: &[u8],
        timeout: Duration,
        keep_open: bool,
    ) -> io::Result<Exchange> {
        run_inner(command, argv, stdin, timeout, keep_open, None)
    }

    fn run_inner(
        mut command: Command,
        argv: Vec<String>,
        stdin: &[u8],
        timeout: Duration,
        keep_open: bool,
        max_stream_bytes: Option<u64>,
    ) -> io::Result<Exchange> {
        let start = Instant::now();
        let mut child = command
            .process_group(0)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .spawn()?;
        let pid = i32::try_from(child.id()).map_err(io::Error::other)?;
        let mut input = child.stdin.take().expect("piped stdin");
        let bytes = stdin.to_vec();
        let read = |mut pipe: Box<dyn Read + Send>| {
            thread::spawn(move || {
                let mut bytes = Vec::new();
                if let Some(max) = max_stream_bytes {
                    pipe.take(max.saturating_add(1)).read_to_end(&mut bytes)?;
                    if bytes.len() as u64 > max {
                        return Err(io::Error::other("command output exceeded capture limit"));
                    }
                } else {
                    pipe.read_to_end(&mut bytes)?;
                }
                String::from_utf8(bytes).map_err(io::Error::other)
            })
        };
        let stdout = read(Box::new(child.stdout.take().expect("piped stdout")));
        let stderr = read(Box::new(child.stderr.take().expect("piped stderr")));
        let writer = thread::spawn(move || {
            input.write_all(&bytes)?;
            Ok::<_, io::Error>(keep_open.then_some(input))
        });
        let mut writer = Some(writer);
        let mut held_stdin = None;
        let status = loop {
            if writer.as_ref().is_some_and(|thread| thread.is_finished()) {
                held_stdin = match writer
                    .take()
                    .unwrap()
                    .join()
                    .map_err(|_| io::Error::other("stdin worker panicked"))?
                {
                    Ok(input) => input,
                    Err(error) if error.kind() == io::ErrorKind::BrokenPipe => None,
                    Err(error) => {
                        let _ = crate::sys_unix::kill_group(pid, libc::SIGKILL);
                        let _ = child.wait();
                        return Err(error);
                    }
                };
            }
            let status = child.try_wait()?;
            if let Some(status) = status
                && stdout.is_finished()
                && stderr.is_finished()
                && writer.is_none()
            {
                break status;
            }
            if start.elapsed() >= timeout {
                let _ = crate::sys_unix::kill_group(pid, libc::SIGKILL);
                let _ = child.wait();
                return Err(io::Error::new(
                    io::ErrorKind::TimedOut,
                    format!("command timed out: {argv:?}"),
                ));
            }
            thread::sleep(Duration::from_millis(10));
        };
        drop(held_stdin);
        Ok(Exchange {
            argv,
            stdin_sha256: Some(stdin_digest(stdin)),
            exit: status.code(),
            signal: status.signal(),
            stdout: Some(
                stdout
                    .join()
                    .map_err(|_| io::Error::other("stdout worker panicked"))??,
            ),
            stderr: Some(
                stderr
                    .join()
                    .map_err(|_| io::Error::other("stderr worker panicked"))??,
            ),
            duration_ms: u64::try_from(start.elapsed().as_millis()).unwrap_or(u64::MAX),
            ..Exchange::default()
        })
    }
}

#[cfg(all(test, unix))]
mod tests {
    use super::*;
    use std::process::Command;
    use std::time::Duration;

    #[test]
    fn bounded_command_rejects_output_over_the_limit() {
        let mut command = Command::new("/bin/sh");
        command.args(["-c", "printf 12345"]);
        let error = process::run_bounded(command, vec!["fixture".into()], Duration::from_secs(1), 4).unwrap_err();
        assert!(error.to_string().contains("exceeded capture limit"));
    }

    #[test]
    fn timed_out_command_kills_descendants_holding_capture_pipes() {
        let marker = std::env::temp_dir().join(format!("pt18-timeout-{}", std::process::id()));
        let mut command = Command::new("/bin/sh");
        command
            .args(["-c", "(/usr/bin/sleep 1; printf leaked > \"$1\") & wait", "fixture"])
            .arg(&marker);
        let error = process::run(command, vec!["fixture".into()], b"", Duration::from_millis(100)).unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::TimedOut);
        std::thread::sleep(Duration::from_millis(1100));
        assert!(!marker.exists(), "descendant survived the command timeout");
    }
}
