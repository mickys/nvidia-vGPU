//! External command recordings and ordered, fail-closed replay.
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::collections::VecDeque;
use std::io::{self, BufRead};

#[derive(Debug, Deserialize, Serialize)]
pub struct Header {
    pub recorded_utc: String,
    pub recorder_tool_id: String,
    pub old_tool: String,
    pub command: Vec<String>,
}

#[derive(Debug, Deserialize, Serialize)]
pub struct Exchange {
    pub argv: Vec<String>,
    pub stdin_sha256: String,
    pub exit: i32,
    pub stdout: String,
    pub stderr: String,
    pub duration_ms: u64,
}

pub fn stdin_digest(stdin: &[u8]) -> String {
    format!("{:x}", Sha256::digest(stdin))
}

pub struct Replay {
    pub header: Header,
    exchanges: VecDeque<Exchange>,
}

impl Replay {
    pub fn read(reader: impl BufRead) -> io::Result<Self> {
        let mut lines = reader.lines();
        let header = lines
            .next()
            .ok_or_else(|| io::Error::other("missing fixture header"))??;
        Ok(Self {
            header: serde_json::from_str(&header)?,
            exchanges: lines
                .map(|line| Ok(serde_json::from_str(&line?)?))
                .collect::<io::Result<_>>()?,
        })
    }

    pub fn run(&mut self, argv: &[String], stdin: &[u8]) -> io::Result<Exchange> {
        let next = self
            .exchanges
            .front()
            .ok_or_else(|| io::Error::other("fixture exhausted"))?;
        if next.argv != argv {
            return Err(io::Error::other(format!("expected {:?}, got {argv:?}", next.argv)));
        }
        if next.stdin_sha256 != stdin_digest(stdin) {
            return Err(io::Error::other(format!("stdin digest mismatch for {argv:?}")));
        }
        Ok(self.exchanges.pop_front().expect("checked above"))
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

    pub fn run(mut command: Command, argv: Vec<String>, stdin: &[u8], timeout: Duration) -> io::Result<Exchange> {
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
                pipe.read_to_end(&mut bytes)?;
                String::from_utf8(bytes).map_err(io::Error::other)
            })
        };
        let stdout = read(Box::new(child.stdout.take().expect("piped stdout")));
        let stderr = read(Box::new(child.stderr.take().expect("piped stderr")));
        let writer = thread::spawn(move || input.write_all(&bytes));
        let status = loop {
            let status = child.try_wait()?;
            if let Some(status) = status
                && stdout.is_finished()
                && stderr.is_finished()
                && writer.is_finished()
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
        match writer.join().map_err(|_| io::Error::other("stdin worker panicked"))? {
            Ok(()) => (),
            Err(err) if err.kind() == io::ErrorKind::BrokenPipe => (),
            Err(err) => return Err(err),
        }
        Ok(Exchange {
            argv,
            stdin_sha256: stdin_digest(stdin),
            exit: status.code().unwrap_or_else(|| 128 + status.signal().unwrap_or(0)),
            stdout: stdout
                .join()
                .map_err(|_| io::Error::other("stdout worker panicked"))??,
            stderr: stderr
                .join()
                .map_err(|_| io::Error::other("stderr worker panicked"))??,
            duration_ms: u64::try_from(start.elapsed().as_millis()).unwrap_or(u64::MAX),
        })
    }
}
