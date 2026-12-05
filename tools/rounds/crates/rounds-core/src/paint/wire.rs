use super::*;
use crate::runner_client::{Client, Refusal, Transfers};
use crate::runner_session::{Hello, WorkVolume};
use std::io::{Read, Write};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

#[derive(Clone, Debug, Deserialize, Eq, PartialEq, Serialize)]
pub struct Identity {
    tool: String,
    runner: String,
    boot: String,
    console: u32,
    volume: WorkVolume,
}

impl Identity {
    fn observe(hello: &Hello) -> io::Result<Self> {
        Ok(Self {
            tool: hello.runner_tool_id.clone(),
            runner: hello.runner_sha256.clone(),
            boot: hello.boot_id.clone(),
            console: hello
                .session_ids
                .console
                .ok_or_else(|| invalid("paint console unavailable"))?,
            volume: hello.work_volume.clone(),
        })
    }

    fn work(&self) -> &'static str {
        match self.volume {
            WorkVolume::W => r"W:\rounds",
            WorkVolume::C => r"C:\ProgramData\rounds\work",
        }
    }
}

fn now_ms() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_millis() as u64
}

pub(crate) fn bind<T: Read + Write>(
    request: &crate::run::qualification::Request<'_>,
    client: &mut Client<T>,
) -> io::Result<Attempt> {
    let identity = Identity::observe(&client.hello)?;
    let program = request
        .program
        .ok_or_else(|| invalid("missing approved paint executable"))?;
    let custody = request.custody;
    if request.plan != crate::manifests::Qualification::DesktopPaint
        || identity.boot != custody.boot
        || identity.console != custody.console_session
        || custody.child.is_empty()
    {
        return Err(invalid("paint qualification custody mismatch"));
    }
    let mut budget_ms = 5_000;
    let mut watchdog_ms = 15_000;
    let mut display = None;
    for [option, value] in request.manifest.args.as_chunks::<2>().0 {
        match option.as_str() {
            "--display" => display = Some(value.as_str()),
            "--budget-ms" => budget_ms = value.parse().map_err(io::Error::other)?,
            "--watchdog-ms" => watchdog_ms = value.parse().map_err(io::Error::other)?,
            _ => return Err(invalid("unexpected paint argument")),
        }
    }
    let deadline_ms =
        now_ms().saturating_add(request.deadline.saturating_duration_since(Instant::now()).as_millis() as u64);
    let output = format!(r"{}\tests\{}\{}\out", identity.work(), custody.job, custody.test);
    Ok(Attempt {
        test: custody.test.clone(),
        custody: Custody {
            slot: request.slot.into(),
            lease: custody.job.clone(),
            child: custody.child.clone(),
        },
        image: program.guest_path.into(),
        image_sha256: program.sha256.into(),
        display: display.unwrap_or_default().into(),
        output,
        budget_ms,
        watchdog_ms,
        deadline_ms,
        wire: Some(identity),
    })
}

/// The same runner protocol serves the original execution and readback. The
/// reconnect constructor does not permit validation or exec.
type Reopen<'a, T> = Box<dyn FnMut(Duration) -> io::Result<Client<T>> + 'a>;

pub struct WireRunner<'a, T: Connection> {
    client: T,
    readback: bool,
    reopen: Option<Reopen<'a, T::Transport>>,
}

impl<'a, T: Connection> WireRunner<'a, T> {
    pub fn execution(client: T) -> Self {
        Self {
            client,
            readback: false,
            reopen: None,
        }
    }

    pub(crate) fn with_reopen(mut self, reopen: Reopen<'a, T::Transport>) -> Self {
        self.reopen = Some(reopen);
        self
    }

    pub fn reconnect(
        attempt: &Attempt,
        connect: impl FnOnce(&str, &str, Duration) -> io::Result<(T, String)>,
    ) -> io::Result<Self> {
        let identity = attempt
            .wire
            .as_ref()
            .ok_or_else(|| invalid("missing paint wire custody"))?;
        let remaining = attempt.deadline_ms.saturating_sub(now_ms());
        if remaining == 0 {
            return Err(io::Error::from(io::ErrorKind::TimedOut));
        }
        let (client, child) = connect(&attempt.custody.slot, &identity.tool, Duration::from_millis(remaining))?;
        if child != attempt.custody.child {
            return Err(invalid("paint managed child changed"));
        }
        let mut runner = Self {
            client,
            readback: true,
            reopen: None,
        };
        runner.custody(attempt)?;
        if now_ms() >= attempt.deadline_ms {
            return Err(io::Error::from(io::ErrorKind::TimedOut));
        }
        Ok(runner)
    }
}

pub trait Connection {
    type Transport: Read + Write;
    fn client(&mut self) -> &mut Client<Self::Transport>;
}

impl<T: Read + Write> Connection for Client<T> {
    type Transport = T;
    fn client(&mut self) -> &mut Self {
        self
    }
}

impl<T: Read + Write> Connection for &mut Client<T> {
    type Transport = T;
    fn client(&mut self) -> &mut Client<T> {
        self
    }
}

impl<T: Connection> WireRunner<'_, T> {
    fn request(
        &mut self,
        attempt: &Attempt,
        op: &str,
        args: Value,
        streams: Transfers<'_>,
    ) -> io::Result<Result<Value, Refusal>> {
        let remaining = attempt.deadline_ms.saturating_sub(now_ms());
        if remaining == 0 {
            return Err(io::Error::from(io::ErrorKind::TimedOut));
        }
        if self.client.client().is_closed()
            && op == "cleanup"
            && args["action"] == "paint-inventory"
            && let Some(reopen) = &mut self.reopen
        {
            *self.client.client() = reopen(Duration::from_millis(remaining))?;
        }
        self.custody(attempt)?;
        let remaining = attempt.deadline_ms.saturating_sub(now_ms());
        self.client
            .client()
            .call_within(op, args, Instant::now() + Duration::from_millis(remaining), streams)
    }

    fn cleanup(&mut self, attempt: &Attempt, action: &str) -> io::Result<Value> {
        response(self.request(
            attempt,
            "cleanup",
            json!({
                "action": action, "job_id":attempt.custody.lease, "test":attempt.test,
            }),
            Transfers::default(),
        )?)
    }
}

fn response(result: Result<Value, Refusal>) -> io::Result<Value> {
    result.map_err(|refusal| invalid(&format!("paint runner refusal: {refusal:?}")))
}

#[derive(Deserialize)]
struct Lifecycle {
    task_result: i64,
    launched: bool,
    exit_code: Option<i64>,
    watchdog_expired: bool,
    worker_error: bool,
    image_sha256: Option<String>,
}

impl<T: Connection> Runner for WireRunner<'_, T> {
    fn now_ms(&self) -> u64 {
        now_ms()
    }

    fn custody(&mut self, attempt: &Attempt) -> io::Result<Custody> {
        let observed = Identity::observe(&self.client.client().hello)?;
        let output = format!(
            r"{}\tests\{}\{}\out",
            observed.work(),
            attempt.custody.lease,
            attempt.test
        );
        if attempt.wire.as_ref() != Some(&observed) || !attempt.output.eq_ignore_ascii_case(&output) {
            return Err(invalid("paint runner boot, console, or image changed"));
        }
        Ok(attempt.custody.clone())
    }

    fn validate(&mut self, attempt: &mut Attempt) -> io::Result<()> {
        if self.readback {
            return Err(invalid("paint reconnect cannot validate for execution"));
        }
        let hash = response(self.request(
            attempt,
            "hash",
            json!({"guest_paths":[attempt.image]}),
            Transfers::default(),
        )?)?;
        let file = hash["files"]
            .as_array()
            .and_then(|files| match files.as_slice() {
                [file] => Some(file),
                _ => None,
            })
            .ok_or_else(|| invalid(&format!("malformed paint hash response: {hash}")))?;
        if file["path"] != attempt.image
            || file["sha256"] != attempt.image_sha256
            || file["bytes"].as_u64().unwrap_or_default() == 0
        {
            return Err(invalid(&format!("approved paint executable changed: {hash}")));
        }
        let observed =
            response(self.request(attempt, "desktop", json!({"paint_displays":true}), Transfers::default())?)?;
        let selected = if attempt.display.is_empty() {
            observed["primary"]
                .as_str()
                .ok_or_else(|| invalid("paint primary display missing"))?
        } else {
            &attempt.display
        };
        let matching = observed["displays"]
            .as_array()
            .into_iter()
            .flatten()
            .filter_map(Value::as_str)
            .find(|name| name.eq_ignore_ascii_case(selected))
            .ok_or_else(|| invalid(&format!("requested paint display is not attached: {observed}")))?;
        attempt.display = matching.to_owned();
        Ok(())
    }

    fn exec(
        &mut self,
        attempt: &Attempt,
        streams: &mut dyn FnMut(usize, &[u8]) -> io::Result<()>,
    ) -> io::Result<Receipt> {
        if self.readback {
            return Err(invalid("paint reconnect cannot execute"));
        }
        let cwd = attempt
            .image
            .rsplit_once('\\')
            .ok_or_else(|| invalid("paint image has no staged directory"))?
            .0;
        let publish = std::cell::RefCell::new(streams);
        let mut stdout = Persist {
            stream: 1,
            bytes: Vec::new(),
            publish: &publish,
        };
        let mut stderr = Persist {
            stream: 2,
            bytes: Vec::new(),
            publish: &publish,
        };
        let reply = self.request(
            attempt,
            "exec",
            json!({
                "path":attempt.image, "cwd":cwd, "args":attempt.argv(),
                "env":{"ROUNDS_OUT_DIR":attempt.output}, "session":"interactive", "stdin":null,
                "paint":{"expected_sha256":attempt.image_sha256,"watchdog_ms":attempt.watchdog_ms},
            }),
            Transfers {
                stdout: Some(&mut stdout),
                stderr: Some(&mut stderr),
                ..Default::default()
            },
        );
        let stdout_bytes = stdout.bytes;
        let stderr_bytes = stderr.bytes;
        let streams = publish.into_inner();
        let (life, proof) = match reply? {
            Ok(value) => {
                if value["stdout_truncated"] != false || value["stderr_truncated"] != false {
                    return Err(invalid("paint stream was truncated"));
                }
                streams(1, &stdout_bytes)?;
                streams(2, &stderr_bytes)?;
                let life: Lifecycle = serde_json::from_value(value["paint"].clone())
                    .map_err(|error| invalid(&format!("invalid paint lifecycle: {error}: {value}")))?;
                if !life.launched
                    || life.task_result != 0
                    || life.exit_code.map(Value::from) != value.get("exit_code").cloned()
                {
                    return Err(invalid(&format!("contradictory paint terminal receipt: {value}")));
                }
                let proof = |data: &[u8]| {
                    Ok::<_, io::Error>(FileReceipt {
                        bytes: data.len() as u64,
                        sha256: crate::sha256(data)?,
                    })
                };
                (life, (Some(proof(&stdout_bytes)?), Some(proof(&stderr_bytes)?)))
            }
            Err(refusal) => {
                let life: Lifecycle = serde_json::from_value(refusal.detail["paint"].clone())
                    .map_err(|_| invalid(&format!("unconfirmed paint execution: {refusal:?}")))?;
                if life.launched || life.task_result != 1 || life.exit_code.is_some() {
                    return Err(invalid("invalid prelaunch paint refusal"));
                }
                (life, (None, None))
            }
        };
        Ok(Receipt {
            task_result: life.task_result,
            launched: life.launched,
            exit_code: life.exit_code,
            watchdog_expired: life.watchdog_expired,
            worker_error: life.worker_error,
            image_sha256: life.image_sha256,
            stdout: proof.0,
            stderr: proof.1,
        })
    }

    fn inventory(&mut self, attempt: &Attempt) -> io::Result<Inventory> {
        let result = self.cleanup(attempt, "paint-inventory")?;
        match (
            result["present"].as_bool(),
            result["files"].as_array().map(Vec::as_slice),
        ) {
            (Some(false), Some([])) => Ok(Inventory::Absent),
            (Some(true), Some([])) => Ok(Inventory::Present(None)),
            (Some(true), Some([file])) if file["name"] == "result.frames" => {
                Ok(Inventory::Present(Some(serde_json::from_value(file.clone())?)))
            }
            _ => Err(invalid(&format!("malformed paint inventory: {result}"))),
        }
    }

    fn pull_frames(&mut self, attempt: &Attempt, file: &FileReceipt) -> io::Result<Vec<u8>> {
        let mut bytes = Vec::new();
        response(self.request(
            attempt,
            "get",
            json!({
                "guest_path":format!("{}\\result.frames", attempt.output), "max_bytes":file.bytes,
            }),
            Transfers {
                payload: Some(&mut bytes),
                ..Default::default()
            },
        )?)?;
        Ok(bytes)
    }

    fn remove(&mut self, attempt: &Attempt) -> io::Result<()> {
        let reply = self.cleanup(attempt, "paint-remove")?;
        if reply != json!({"present":false,"files":[]}) {
            return Err(invalid(&format!("malformed paint removal acknowledgement: {reply}")));
        }
        Ok(())
    }
}

type Publish<'a> = dyn FnMut(usize, &[u8]) -> io::Result<()> + 'a;

struct Persist<'a, 'b> {
    stream: usize,
    bytes: Vec<u8>,
    publish: &'a std::cell::RefCell<&'b mut Publish<'b>>,
}
impl Write for Persist<'_, '_> {
    fn write(&mut self, bytes: &[u8]) -> io::Result<usize> {
        self.bytes.extend(bytes);
        (self.publish.borrow_mut())(self.stream, &self.bytes)?;
        Ok(bytes.len())
    }
    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}
