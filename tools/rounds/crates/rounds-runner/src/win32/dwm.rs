use super::*;
use rounds_core::collectors::dwm_soak::managed::{End, EndProcess, ShellObservation, ShellStep, Stamp, Timed};
use rounds_core::runner_session::ErrorCode;
use rounds_runner::Session;
use std::os::windows::fs::MetadataExt;

mod shell;

pub(crate) fn shell_worker(duration: &str) -> io::Result<()> {
    let duration: u64 = duration.parse().map_err(io::Error::other)?;
    let session_id = desktop::process_session(std::process::id())?;
    let steps = shell::exercise(Duration::from_millis(duration))?;
    serde_json::to_writer(io::stdout().lock(), &ShellObservation { session_id, steps }).map_err(io::Error::from)
}

impl Windows {
    pub(super) fn exercise_dwm(
        &mut self,
        duration_ms: u64,
        received: Instant,
        timeout: Duration,
    ) -> Result<Value, Failure> {
        if duration_ms == 0 || Duration::from_millis(duration_ms) >= timeout.saturating_sub(received.elapsed()) {
            return Err(Failure::new(
                ErrorCode::BadRequest,
                "DWM exercise does not fit the request deadline",
            ));
        }
        let session = process::console().ok_or_else(|| Failure::new(ErrorCode::NotFound, "no console session"))?;
        let output = process::execute(
            Exec {
                path: std::env::current_exe()?.to_string_lossy().into_owned(),
                args: vec!["--dwm-shell-worker".into(), duration_ms.to_string()],
                env: Default::default(),
                cwd: self.scratch.to_string_lossy().into_owned(),
                session: Session::Interactive,
                stdin: None,
                paint: None,
            },
            None,
            received,
            timeout,
            None,
        )?;
        if output.exit_code != 0 || output.stdout_truncated {
            return Err(ops::tool_failed(&output));
        }
        let mut observation: ShellObservation = serde_json::from_slice(&output.stdout).map_err(io::Error::other)?;
        if observation.session_id != session || process::console() != Some(session) {
            return Err(Failure::new(ErrorCode::NotFound, "console changed during DWM exercise"));
        }
        for step in &mut observation.steps {
            step.at.boot_id.clone_from(&self.boot_id);
        }
        Ok(json!(observation))
    }

    pub(super) fn end_dwm(
        &mut self,
        instance_id: &str,
        boot_start: u64,
        received: Instant,
        timeout: Duration,
    ) -> Result<Value, Failure> {
        use rounds_core::collectors::{ci_bookmark::filetime_utc, dwm_soak::managed::event_samples};
        let boot_utc = filetime_utc(boot_start)
            .filter(|_| boot_start <= desktop::now())
            .ok_or_else(|| Failure::new(ErrorCode::BadRequest, "invalid DWM boot start"))?;
        let adapters = luid::query(self, received, timeout)?;
        let device = adapters["adapters"]
            .as_array()
            .and_then(|devices| {
                devices.iter().find(|device| {
                    device["instance_id"]
                        .as_str()
                        .is_some_and(|id| id.eq_ignore_ascii_case(instance_id))
                })
            })
            .ok_or_else(|| io::Error::other("bound display device is absent"))?;
        let observed_id = device["instance_id"].as_str().unwrap();
        let driver_version = device["driver_version"]
            .as_str()
            .ok_or_else(|| io::Error::other("bound display device has no driver version"))?;
        let problem_code = serde_json::from_value(device["problem_code"].clone()).map_err(io::Error::other)?;
        let dwm = desktop::dwm_processes(false)?;
        let counters = self.successful(
            "typeperf.exe",
            [
                r"\GPU Process Memory(*)\Total Committed",
                r"\GPU Engine(*)\Running Time",
                "-sc",
                "1",
            ]
            .map(str::to_owned)
            .to_vec(),
            received,
            timeout,
        )?;
        let pids: Vec<_> = dwm.iter().map(|process| process.pid).collect();
        let mut counters = rounds_runner::dwm::counters(&ops::text(&counters.stdout), &pids)?;
        let processes = dwm
            .into_iter()
            .map(|dwm| {
                let modules = desktop::dwm_modules(&dwm)?;
                let adapters = counters.remove(&dwm.pid).unwrap_or_default();
                Ok(EndProcess { dwm, modules, adapters })
            })
            .collect::<io::Result<Vec<_>>>()?;
        let utc = desktop::now();
        let end_utc = filetime_utc(utc).ok_or_else(|| io::Error::other("invalid sample time"))?;
        let events = |channel: &str, providers: &str| {
            let query = format!(
                "/q:*[System[TimeCreated[@SystemTime >= '{boot_utc}' and @SystemTime <= '{end_utc}'] and ({providers})]]"
            );
            self.successful(
                "wevtutil.exe",
                vec![
                    "qe".into(),
                    channel.into(),
                    query,
                    "/f:RenderedXml".into(),
                    "/e:Events".into(),
                ],
                received,
                timeout,
            )
            .map(|output| ops::text(&output.stdout))
        };
        let application = events(
            "Application",
            "(Provider[@Name='Application Error'] and EventID=1000) or Provider[@Name='Application Hang' or @Name='Dwminit' or @Name='Desktop Window Manager']",
        )?;
        let system = events(
            "System",
            "(Provider[@Name='Display'] and EventID=4101) or (Provider[@Name='Microsoft-Windows-WER-SystemErrorReporting'] and EventID=1001)",
        )?;
        let (application_faults, system_faults) = event_samples(&application, &system, boot_start..=utc)?;
        let mut live_kernel_reports = Vec::new();
        live_reports(
            Path::new(r"C:\Windows\LiveKernelReports"),
            boot_start..=utc,
            &mut live_kernel_reports,
            received,
            timeout,
        )?;
        Ok(json!(End {
            at: Stamp {
                boot_id: self.boot_id.clone(),
                utc
            },
            device_instance: observed_id.into(),
            driver_version: driver_version.into(),
            problem_code,
            dwm: processes,
            application_faults,
            system_faults,
            live_kernel_reports,
        }))
    }
}

fn live_reports(
    directory: &Path,
    bracket: std::ops::RangeInclusive<u64>,
    reports: &mut Vec<Timed<String>>,
    received: Instant,
    timeout: Duration,
) -> Result<(), Failure> {
    let entries = match fs::read_dir(directory) {
        Ok(entries) => entries,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(()),
        Err(error) => return Err(error.into()),
    };
    for entry in entries {
        if received.elapsed() >= timeout {
            return Err(Failure::new(ErrorCode::Timeout, "DWM system sample deadline expired"));
        }
        let entry = entry?;
        let metadata = entry.metadata()?;
        if metadata.file_attributes() & 0x400 != 0 {
            continue;
        }
        if metadata.is_dir() {
            live_reports(&entry.path(), bracket.clone(), reports, received, timeout)?;
        } else if metadata.is_file() && bracket.contains(&metadata.last_write_time()) {
            reports.push(Timed {
                utc: metadata.last_write_time(),
                value: entry.path().to_string_lossy().into_owned(),
            });
        }
    }
    Ok(())
}
