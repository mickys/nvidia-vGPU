//! Native PT-39-14 qualification over one runner relay.
//! Usage: pnp_qualification OUTPUT_DIR -- RELAY [ARG ...]
#[cfg(unix)]
fn main() -> std::io::Result<()> {
    qualification::run()
}

#[cfg(not(unix))]
fn main() {
    eprintln!("pnp_qualification requires a Unix host");
    std::process::exit(1);
}

#[cfg(unix)]
mod qualification {
    use rounds_core::runner_client::{Client, Refusal, Transfers};
    use rounds_core::runner_session::{ErrorCode, WorkVolume};
    use rounds_core::state::utc_now;
    use serde_json::{Value, json};
    use std::fs::{self, File};
    use std::io::{self, Read, Write};
    use std::path::Path;
    use std::process::{Child, ChildStdin, ChildStdout, Command, Stdio};

    const CHANNEL: &str = "Microsoft-Windows-Kernel-PnP/Configuration";
    const ABSENT_CHANNEL: &str = "Rounds-Qualification-FU550-Absent/Operational";

    struct Relay {
        child: Child,
        stdin: ChildStdin,
        stdout: ChildStdout,
    }

    impl Read for Relay {
        fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
            self.stdout.read(buf)
        }
    }

    impl Write for Relay {
        fn write(&mut self, buf: &[u8]) -> io::Result<usize> {
            self.stdin.write(buf)
        }

        fn flush(&mut self) -> io::Result<()> {
            self.stdin.flush()
        }
    }

    impl Drop for Relay {
        fn drop(&mut self) {
            let _ = self.child.kill();
            let _ = self.child.wait();
        }
    }

    pub(super) fn run() -> io::Result<()> {
        let mut args = std::env::args_os().skip(1);
        let usage = || io::Error::other("usage: pnp_qualification OUTPUT_DIR -- RELAY [ARG ...]");
        let output = args.next().ok_or_else(usage)?;
        if args.next().as_deref() != Some("--".as_ref()) {
            return Err(usage());
        }
        let program = args.next().ok_or_else(usage)?;
        let output = Path::new(&output);
        fs::create_dir(output)?;
        let mut child = Command::new(program)
            .args(args)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(File::create(output.join("relay.stderr"))?)
            .spawn()?;
        let relay = Relay {
            stdin: child.stdin.take().expect("piped stdin"),
            stdout: child.stdout.take().expect("piped stdout"),
            child,
        };
        qualify(relay, output, utc_now)
    }

    fn write_json(path: &Path, value: &Value) -> io::Result<()> {
        let mut out = File::create(path)?;
        serde_json::to_writer_pretty(&mut out, value)?;
        writeln!(out)
    }

    fn qualify<T: Read + Write>(transport: T, out: &Path, now: impl FnOnce() -> String) -> io::Result<()> {
        let mut events = File::create(out.join("runner-events.jsonl"))?;
        let mut event = |value| {
            serde_json::to_writer(&mut events, &value)?;
            writeln!(events)
        };
        let client = Client::connect(transport, "pnp-qualification", &mut event)?;
        let work_root = match client.hello.work_volume {
            WorkVolume::W => r"W:\rounds",
            WorkVolume::C => r"C:\ProgramData\rounds\work",
        };
        let boot_id = client.hello.boot_id.clone();
        write_json(
            &out.join("hello.json"),
            &json!({"result":client.hello,"work_root":work_root}),
        )?;

        let mut evidence = Evidence { client, out, events };

        let inventory = require_ok(evidence.call("adapters", "adapters", json!({}), Transfers::default())?)?;
        let adapters = inventory["adapters"]
            .as_array()
            .ok_or_else(|| io::Error::other("missing adapter inventory"))?;
        let mut active = adapters.iter().filter(|adapter| {
            adapter["vendor_id"] == "10DE" && adapter["problem_code"] == 0 && adapter["luid"].as_str().is_some()
        });
        let instance = active
            .next()
            .and_then(|adapter| adapter["instance_id"].as_str())
            .filter(|id| !id.is_empty())
            .ok_or_else(|| io::Error::other("no active NVIDIA display adapter"))?;
        if active.next().is_some() {
            return Err(io::Error::other("more than one active NVIDIA display adapter"));
        }
        let t0 = now();
        write_json(
            &out.join("restart-input.json"),
            &json!({"instance_id":instance,"t0":t0}),
        )?;
        let restart = require_ok(evidence.call(
            "restart",
            "device",
            json!({"instance_id":instance,"action":"restart"}),
            Transfers::default(),
        )?)?;
        if restart["problem_code"] != 0 {
            return Err(io::Error::other("adapter restart did not leave a zero problem code"));
        }

        let pending = out.join("kernel-pnp.evtx.partial");
        let mut evtx = File::create(&pending)?;
        let receipt = require_ok(evidence.call(
            "kernel-pnp",
            "eventlog",
            json!({"channel":CHANNEL,"since_utc":t0}),
            Transfers {
                payload: Some(&mut evtx),
                ..Transfers::default()
            },
        )?)?;
        if receipt["format"] != "evtx" || receipt["bytes"] == 0 {
            return Err(io::Error::other("expected a nonempty EVTX export"));
        }
        drop(evtx);
        fs::rename(pending, out.join("kernel-pnp.evtx"))?;

        let scratch = scratch_request(work_root, &boot_id);
        evidence.check_scratch("scratch-after-export", scratch.clone())?;
        let refused = evidence.call(
            "absent-channel",
            "eventlog",
            json!({"channel":ABSENT_CHANNEL,"since_utc":t0}),
            Transfers::default(),
        )?;
        let clean = evidence.check_scratch("scratch-after-refusal", scratch);
        if !matches!(
            refused,
            Err(Refusal {
                code: ErrorCode::ToolFailed,
                ..
            })
        ) {
            return Err(io::Error::other(format!(
                "expected tool-failed for absent channel: {refused:?}"
            )));
        }
        clean
    }

    fn require_ok(reply: Result<Value, Refusal>) -> io::Result<Value> {
        reply.map_err(|refusal| io::Error::other(format!("runner refused: {refusal:?}")))
    }

    struct Evidence<'a, T> {
        client: Client<T>,
        out: &'a Path,
        events: File,
    }

    impl<T: Read + Write> Evidence<'_, T> {
        fn call(
            &mut self,
            label: &str,
            op: &str,
            args: Value,
            transfers: Transfers<'_>,
        ) -> io::Result<Result<Value, Refusal>> {
            let reply = self.client.call(op, args, 120_000, transfers, |value| {
                serde_json::to_writer(&mut self.events, &value)?;
                writeln!(self.events)
            })?;
            let evidence = match &reply {
                Ok(result) => json!({"ok":true,"result":result}),
                Err(Refusal { code, message, detail }) => {
                    json!({"ok":false,"error":{"code":code,"message":message,"detail":detail}})
                }
            };
            write_json(&self.out.join(format!("{label}.json")), &evidence)?;
            Ok(reply)
        }

        fn check_scratch(&mut self, label: &str, args: Value) -> io::Result<()> {
            let mut stdout = File::create(self.out.join(format!("{label}.stdout")))?;
            let mut stderr = File::create(self.out.join(format!("{label}.stderr")))?;
            let reply = require_ok(self.call(
                label,
                "exec",
                args,
                Transfers {
                    stdout: Some(&mut stdout),
                    stderr: Some(&mut stderr),
                    ..Transfers::default()
                },
            )?)?;
            if reply["exit_code"] != 0 || reply["stdout_truncated"] != false {
                return Err(io::Error::other(format!("scratch check failed: {label}")));
            }
            Ok(())
        }
    }

    fn scratch_request(work_root: &str, boot_id: &str) -> Value {
        let script = format!(
            "$ErrorActionPreference = 'Stop'; \
             $dirs = @(Get-ChildItem -LiteralPath '{work_root}\\scratch' -Directory -Force -Filter '{boot_id}-*'); \
             if ($dirs.Count -eq 0) {{ throw 'No scratch directory for this boot' }}; \
             $files = @($dirs | ForEach-Object {{ \
                 Write-Host $_.FullName; \
                 Get-ChildItem -LiteralPath $_.FullName -Force -Filter 'events.evtx' \
             }}); \
             if ($files.Count -gt 0) {{ $files | ForEach-Object {{ Write-Host $_.FullName }}; exit 1 }}; exit 0"
        );
        json!({
            "path":r"C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe",
            "args":["-NoProfile","-NonInteractive","-Command",&script],
            "cwd":work_root,"env":{},"session":"system","stdin":null
        })
    }

    #[cfg(test)]
    mod tests;
}
