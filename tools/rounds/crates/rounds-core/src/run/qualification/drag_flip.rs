use super::{Capture, Evidence, Input, Judgment, Outcome, Request};
use crate::managed_browser::{DesktopObservation, DragSample, FlipLogonSample, FlipSample};
use crate::qualification::{
    BootIdentity, CharmapDrag, DragAttempt, DragConsole, DragMethod, DragOptions, FlipArm, FlipDiagnostics, FlipHost,
    FlipOptions, Logon, PlanError, flip_logon, window_drag,
};
use crate::result::TestStatus;
use crate::run::{Backend, Child, Lifecycle, Package, Run, StepError, binding_budget, invalid, response};
use crate::runner_client::Client;
use serde::{Serialize, de::DeserializeOwned};
use std::io::{self, Read, Write};
use std::time::{Duration, Instant};

fn observe<T: Read + Write, S: DeserializeOwned>(
    runner: &mut Client<T>,
    observation: DesktopObservation,
    deadline: Instant,
) -> Result<S, PlanError> {
    let reply = response(runner.call_until(
        "desktop",
        serde_json::to_value(observation).map_err(io::Error::from)?,
        binding_budget(Instant::now(), deadline)?,
        deadline,
    ))?;
    serde_json::from_value(reply).map_err(|error| invalid(error.to_string()).into())
}

impl From<io::Error> for PlanError {
    fn from(error: io::Error) -> Self {
        Self {
            status: if matches!(error.kind(), io::ErrorKind::InvalidData | io::ErrorKind::InvalidInput) {
                TestStatus::Invalid
            } else {
                TestStatus::Infra
            },
            reason: error.to_string(),
        }
    }
}

impl From<StepError> for PlanError {
    fn from(error: StepError) -> Self {
        Self {
            status: TestStatus::Infra,
            reason: error.summary,
        }
    }
}

fn capture(request: &Request<'_>, inputs: Vec<Input>, result: Result<(), PlanError>) -> Capture {
    let workload = match result {
        Ok(()) => Judgment::new(Outcome::Pass, "qualification completed"),
        Err(error) => Judgment::new(
            match error.status {
                TestStatus::Invalid => Outcome::Invalid,
                TestStatus::Fail => Outcome::Fail,
                _ => Outcome::Infra,
            },
            error.reason,
        ),
    };
    Capture {
        plan: request.plan,
        custody: request.custody.clone(),
        workload: Some(workload),
        inputs,
        exec: None,
    }
}

fn retain(
    request: &Request<'_>,
    inputs: &mut Vec<Input>,
    filename: &str,
    value: &impl Serialize,
) -> Result<(), PlanError> {
    let bytes = serde_json::to_vec_pretty(value).map_err(io::Error::from)?;
    inputs.push(Input {
        custody: request.custody.clone(),
        inventory: Evidence {
            path: format!("evidence/tests/{}/qualification/{filename}", request.custody.test),
            kind: "report".into(),
            bytes: bytes.len() as u64,
            sha256: crate::sha256(bytes.as_slice())?,
        },
        bytes,
        collectors: vec![],
    });
    Ok(())
}

struct Console<'a, T> {
    runner: &'a mut Client<T>,
    custody: &'a super::Custody,
}

impl<T: Read + Write> DragConsole for Console<'_, T> {
    fn drag_charmap(&mut self, gesture: CharmapDrag, deadline: Instant) -> Result<DragAttempt, PlanError> {
        let sample: DragSample = observe(
            self.runner,
            DesktopObservation::WindowDrag {
                method: gesture.method,
                settle_ms: gesture.settle.as_millis() as u32,
            },
            deadline,
        )?;
        if sample.boot_id != self.custody.boot || sample.session_id != self.custody.console_session {
            return Err(invalid("window drag belongs to another boot or session").into());
        }
        Ok(sample.attempt)
    }
}

pub(super) fn drag<T: Read + Write>(runner: &mut Client<T>, request: &Request<'_>) -> Capture {
    let mut options = DragOptions::default();
    for [name, value] in request.manifest.args.as_chunks::<2>().0 {
        match name.as_str() {
            "--attempts" => options.attempts = value.parse().expect("validated attempt count"),
            "--settle-ms" => options.settle_ms = value.parse().expect("validated settle interval"),
            "--method" => {
                options.method = if value == "setcursor" {
                    DragMethod::SetCursor
                } else {
                    DragMethod::SendInput
                }
            }
            _ => unreachable!("validated drag argument"),
        }
    }
    let mut inputs = Vec::new();
    let result = window_drag(
        &mut Console {
            runner,
            custody: request.custody,
        },
        options,
        request.deadline,
        |attempt| {
            let filename = format!("drag-{}.json", inputs.len() + 1);
            retain(request, &mut inputs, &filename, attempt)
        },
    );
    capture(request, inputs, result)
}

struct ColdHost<'a, 'run, 'job, 'state, B: Backend> {
    run: &'a mut Run<'run, 'job, 'state, B>,
    child: &'a Child,
    started: Instant,
    last_sample: Option<FlipLogonSample>,
    previous_boot: String,
}

impl<B: Backend> FlipHost for ColdHost<'_, '_, '_, '_, B> {
    fn set_arm(&mut self, arm: FlipArm, deadline: Instant) -> Result<(), PlanError> {
        self.run.job.catch_up_host_journal_until(Some(deadline))?;
        self.run.boundary("flip-arm")?;
        let written: crate::managed_browser::FlipArmSample =
            observe(self.run.runner()?, DesktopObservation::FlipArm { arm }, deadline)?;
        if written.arm != arm {
            return Err(invalid("flip arm write returned the wrong value").into());
        }
        Ok(())
    }

    fn host_health(&mut self, deadline: Instant) -> Result<u64, PlanError> {
        self.run.job.catch_up_host_journal_until(Some(deadline))?;
        Ok(u64::from(self.run.job.host_interruption_requested()?))
    }

    fn stop_require_clean(&mut self, deadline: Instant) -> Result<bool, PlanError> {
        self.run.stop_boundary(Some(deadline))?;
        self.run.lifecycle("flip-stop", Lifecycle::Stop, true, Some(deadline))?;
        Ok(true)
    }

    fn start_cold(&mut self, deadline: Instant) -> Result<(BootIdentity, Duration), PlanError> {
        self.started = Instant::now();
        self.run
            .lifecycle("flip-start", Lifecycle::Start, true, Some(deadline))?;
        self.run.connect("flip-hello", Some(deadline))?;
        let hello = &self.run.runner()?.hello;
        if hello.runner_sha256 != self.child.expected_runner_sha256 {
            return Err(invalid("cold start connected an unexpected runner binary").into());
        }
        let booted = hello.boot_id.clone();
        if booted == self.previous_boot {
            return Err(invalid("cold start retained the preceding boot ID").into());
        }
        self.previous_boot.clone_from(&booted);
        Ok((
            BootIdentity {
                child: self.child.id.clone(),
                booted,
            },
            self.started.elapsed(),
        ))
    }

    fn wait_for_logon(&mut self, boot: &BootIdentity, deadline: Instant) -> Result<Option<Logon>, PlanError> {
        self.last_sample = None;
        while Instant::now() < deadline {
            self.run.boundary("flip-logon")?;
            let sample: FlipLogonSample = match observe(self.run.runner()?, DesktopObservation::FlipLogon, deadline) {
                Err(_) if Instant::now() >= deadline && self.last_sample.is_some() => return Ok(None),
                result => result?,
            };
            if sample.boot_id != boot.booted {
                return Err(invalid("flip logon belongs to another boot").into());
            }
            if let Some(user) = sample.user {
                return Ok(Some(Logon {
                    boot: boot.clone(),
                    user,
                    elapsed: self.started.elapsed(),
                }));
            }
            self.last_sample = Some(sample);
            std::thread::sleep(Duration::from_secs(5).min(deadline.saturating_duration_since(Instant::now())));
        }
        Ok(None)
    }

    fn record(
        &mut self,
        boot: &BootIdentity,
        settle: Duration,
        deadline: Instant,
    ) -> Result<(BootIdentity, FlipDiagnostics), PlanError> {
        self.run.boundary("flip-diagnostics")?;
        let stamp: crate::collectors::dwm_soak::managed::Stamp =
            super::dwm::runner_sample(self.run.runner()?, &self.child.runner_path, "--dwm-boot-time", deadline)?;
        if stamp.boot_id != boot.booted || stamp.utc == 0 {
            return Err(invalid("flip boot time belongs to another boot").into());
        }
        let sample: FlipSample = observe(
            self.run.runner()?,
            DesktopObservation::FlipDiagnostics {
                instance_id: self.child.instance_id.clone(),
                boot_start: stamp.utc,
                settle_ms: settle.as_millis() as u32,
            },
            deadline,
        )?;
        if sample.boot_id != boot.booted || !sample.instance_id.eq_ignore_ascii_case(&self.child.instance_id) {
            return Err(invalid("flip diagnostics belong to another boot or device").into());
        }
        Ok((boot.clone(), sample.diagnostics))
    }

    fn retain_stuck(&mut self, _: &BootIdentity, _: Instant) -> Result<(), PlanError> {
        self.run.retain_flip_boot = true;
        Ok(())
    }
}

impl<B: Backend> Run<'_, '_, '_, B> {
    pub(super) fn acquire_flip(
        &mut self,
        request: &Request<'_>,
        child: &Child,
        package: &Package,
    ) -> Result<Capture, StepError> {
        let mut options = FlipOptions::default();
        for [name, value] in request.manifest.args.as_chunks::<2>().0 {
            let count = value.parse().expect("validated flip argument");
            match name.as_str() {
                "--per-arm" => options.per_arm = count,
                "--block" => options.block = count,
                "--logon-limit-s" => options.logon_limit_s = count,
                _ => unreachable!("validated flip argument"),
            }
        }
        let version = package.artifact.versions["driver_ver"]
            .as_str()
            .map(crate::windows_version::driver_version_token)
            .filter(|s| !s.is_empty())
            .ok_or_else(|| invalid("missing bound flip package version"))?;
        let mut inputs = Vec::new();
        let mut host = ColdHost {
            run: self,
            child,
            started: Instant::now(),
            last_sample: None,
            previous_boot: request.custody.boot.clone(),
        };
        let mut result = flip_logon(&mut host, options, &child.id, version, request.deadline, |receipt| {
            retain(request, &mut inputs, &format!("boot-{}.json", receipt.number), receipt)
        });
        if host.run.retain_flip_boot
            && let Some(sample) = host.last_sample
        {
            result = retain(request, &mut inputs, "stuck-boot.json", &sample).and(result);
        }
        Ok(capture(request, inputs, result))
    }
}
