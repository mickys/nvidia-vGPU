//! Recorded-compatible QEMU guest-agent commands.

use super::{Commands, SLOTS, command_exit};
use crate::exchange::decode_qga_output;
use serde_json::{Value, json};
use std::io::{self, Write};
use std::time::{Duration, Instant};

pub struct Guest<'a, C> {
    commands: &'a mut C,
    domain: String,
}

pub struct ExecResult {
    pub exit: Option<i32>,
    pub stdout: String,
    pub stderr: String,
    pub truncated: bool,
}

impl<'a, C: Commands> Guest<'a, C> {
    pub fn new(commands: &'a mut C, slot: &str) -> io::Result<Self> {
        if !SLOTS[1..].contains(&slot) {
            return Err(io::Error::other("unknown guest slot"));
        }
        Ok(Self {
            commands,
            domain: format!("vgpu-round-{slot}"),
        })
    }

    fn call(&mut self, operation: &str, args: &str) -> io::Result<Value> {
        let request = format!(r#"{{"execute": "{operation}", "arguments": {{{args}}}}}"#);
        let argv = [
            "virsh",
            "qemu-agent-command",
            "--domain",
            &self.domain,
            "--timeout",
            "40",
            "--cmd",
            &request,
        ];
        let result = self.commands.run_with_timeout(&argv, Duration::from_secs(45))?;
        if command_exit(&result, &argv)? != 0 {
            return Err(io::Error::other(format!(
                "{operation}: {}",
                result.stderr.unwrap_or_default().trim()
            )));
        }
        let reply: Value = serde_json::from_str(result.stdout.as_deref().unwrap_or_default())?;
        reply
            .get("return")
            .cloned()
            .ok_or_else(|| io::Error::other(format!("{operation}: {reply}")))
    }

    pub fn exec(&mut self, path: &str, args: &[&str], timeout: Duration) -> io::Result<ExecResult> {
        // Keep the installed helper's key order and spacing for exact argv replay.
        let args = args
            .iter()
            .map(|arg| json!(arg).to_string())
            .collect::<Vec<_>>()
            .join(", ");
        let request = format!(r#""path": {}, "arg": [{args}], "capture-output": true"#, json!(path));
        let start = self.call("guest-exec", &request)?;
        let pid = start["pid"]
            .as_u64()
            .ok_or_else(|| io::Error::other("invalid guest pid"))?;
        let deadline = Instant::now() + timeout;
        while Instant::now() < deadline {
            let status = self.call("guest-exec-status", &format!(r#""pid": {pid}"#))?;
            if status["exited"].as_bool() == Some(true) {
                let decode = |key: &str| -> io::Result<String> {
                    let bytes = decode_qga_output(status[key].as_str().unwrap_or_default())?;
                    Ok(String::from_utf8_lossy(&bytes).into_owned())
                };
                return Ok(ExecResult {
                    exit: status["exitcode"].as_i64().and_then(|code| i32::try_from(code).ok()),
                    stdout: decode("out-data")?,
                    stderr: decode("err-data")?,
                    truncated: status["out-truncated"].as_bool().unwrap_or(false)
                        || status["err-truncated"].as_bool().unwrap_or(false),
                });
            }
            std::thread::sleep(Duration::from_secs(2).min(deadline.saturating_duration_since(Instant::now())));
        }
        Err(io::Error::new(
            io::ErrorKind::TimedOut,
            format!("guest pid {pid} did not exit"),
        ))
    }

    pub fn device_id(&mut self) -> io::Result<Option<String>> {
        let result = self.exec(
            r"C:\Windows\System32\pnputil.exe",
            &["/enum-devices", "/connected", "/deviceids"],
            Duration::from_secs(60),
        )?;
        if result.exit != Some(0) || result.truncated {
            return Err(io::Error::other("incomplete pnputil device enumeration"));
        }
        let instances = result
            .stdout
            .lines()
            .filter_map(|line| {
                let instance = line.split_once(':')?.1.trim().to_ascii_uppercase();
                (instance.starts_with(r"PCI\VEN_10DE&DEV_26B1&SUBSYS_170E10DE&") && instance.matches('\\').count() == 2)
                    .then_some(instance)
            })
            .collect::<std::collections::BTreeSet<_>>();
        if instances.len() > 1 {
            return Err(io::Error::other("multiple connected OSVGPU devices"));
        }
        Ok(instances.into_iter().next())
    }

    pub fn restart_device(&mut self) -> io::Result<(String, ExecResult)> {
        let id = self
            .device_id()?
            .ok_or_else(|| io::Error::other("OSVGPU device not found"))?;
        let result = self.exec(
            r"C:\Windows\System32\pnputil.exe",
            &["/restart-device", &id],
            Duration::from_secs(120),
        )?;
        Ok((id, result))
    }

    pub fn pull(&mut self, path: &str, mut output: impl Write) -> io::Result<u64> {
        const CHUNK: usize = 32768;
        let open = self.call("guest-file-open", &format!(r#""path": {}, "mode": "rb""#, json!(path)))?;
        let handle = open
            .as_u64()
            .or_else(|| open["handle"].as_u64())
            .ok_or_else(|| io::Error::other("invalid guest file handle"))?;
        let copy = (|| {
            let mut size = 0;
            loop {
                let reply = self.call("guest-file-read", &format!(r#""handle": {handle}, "count": {CHUNK}"#))?;
                let data = decode_qga_output(reply["buf-b64"].as_str().unwrap_or_default())?;
                if data.len() > CHUNK || reply["count"].as_u64() != Some(data.len() as u64) {
                    return Err(io::Error::other("invalid guest-file-read count"));
                }
                output.write_all(&data)?;
                size += data.len() as u64;
                if reply["eof"].as_bool() == Some(true) {
                    return Ok(size);
                }
                if data.is_empty() {
                    return Err(io::Error::other("guest-file-read made no progress before EOF"));
                }
            }
        })();
        let close = self.call("guest-file-close", &format!(r#""handle": {handle}"#));
        copy.and_then(|size| close.map(|_| size))
    }
}
