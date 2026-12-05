use super::*;
use rounds_core::collectors::{
    ci_bookmark::{filetime_utc, guest_utc},
    dwm_soak::UMD,
};
use rounds_core::managed_browser::{FlipArmSample, FlipLogonSample, FlipProcess, FlipSample};
use rounds_core::qualification::{FlipArm, FlipDiagnostics};
use rounds_runner::dwm::identity;

const ENVIRONMENT: &str = r"SYSTEM\CurrentControlSet\Control\Session Manager\Environment";
const POWER: &str = r"SYSTEM\CurrentControlSet\Control\Session Manager\Power";
const PARAMETERS: &str = r"SYSTEM\CurrentControlSet\Services\osvgpu-wddm\Parameters";
const FLIP: &str = "OSVGPU_FLIP_PRIMARIES";

pub(super) fn set_arm(arm: FlipArm) -> Result<Value, Failure> {
    registry::write_value(ENVIRONMENT, FLIP, (arm == FlipArm::On).then_some("1"))?;
    let value = registry::value(ENVIRONMENT, FLIP)?;
    let observed = match value.as_str() {
        Some("1") => FlipArm::On,
        None if value.is_null() => FlipArm::Off,
        _ => return Err(io::Error::other("unexpected flip registry value").into()),
    };
    Ok(json!(FlipArmSample { arm: observed }))
}

impl Windows {
    pub(super) fn flip_logon_sample(&self) -> Result<Value, Failure> {
        let console = process::console();
        let mut explorer = false;
        let mut processes = Vec::new();
        desktop::processes(|image, pid| {
            if let Ok(session) = desktop::process_session(pid) {
                explorer |= Some(session) == console && image.eq_ignore_ascii_case("explorer.exe");
                processes.push(FlipProcess {
                    pid,
                    session,
                    image: image.into(),
                });
            }
            Ok(())
        })?;
        let user = console.filter(|_| explorer).map(desktop::user).transpose()?.flatten();
        Ok(json!(FlipLogonSample {
            boot_id: self.boot_id.clone(),
            user,
            processes
        }))
    }

    pub(super) fn flip_diagnostics(
        &mut self,
        instance_id: &str,
        boot_start: u64,
        settle_ms: u32,
        received: Instant,
        timeout: Duration,
    ) -> Result<Value, Failure> {
        let settle = Duration::from_millis(u64::from(settle_ms));
        if settle_ms != 20_000 || settle >= timeout.saturating_sub(received.elapsed()) {
            return Err(Failure::new(
                rounds_core::runner_session::ErrorCode::Timeout,
                "invalid flip diagnostic settle budget",
            ));
        }
        std::thread::sleep(settle);
        let booted = identity::boot_utc(boot_start, desktop::now())?;
        let end = desktop::now();
        let end_utc = filetime_utc(end).ok_or_else(|| io::Error::other("invalid sample time"))?;
        let adapters = luid::query(self, received, timeout, rounds_runner::adapters::ProblemCodePolicy::Dwm)?;
        let (instance_id, driver, _) = identity::installed_driver(&adapters, instance_id)?;
        let displays = adapters["adapters"]
            .as_array()
            .into_iter()
            .flatten()
            .map(|device| {
                let name = device["description"].as_str().unwrap_or_default();
                let status = if device["problem_code"] == 0 { "OK" } else { "Error" };
                format!("{name}={status}")
            })
            .collect();

        let dwm = desktop::dwm_processes(false)?;
        let dwm_umd = dwm
            .iter()
            .any(|dwm| desktop::module_loaded(dwm.pid, UMD).unwrap_or(false));
        let events = |channel: &str, filter: &str| {
            let query = format!(
                "/q:*[System[TimeCreated[@SystemTime >= '{booted}' and @SystemTime <= '{end_utc}'] and ({filter})]]"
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
            "EventID=1000 or EventID=1002 or Provider[@Name='Dwminit']",
        )?;
        let system = events("System", "EventID=41 or EventID=1001 or EventID=4101")?;
        let faults = rounds_core::collectors::dwm_soak::managed::flip_events(&application, &system, boot_start..=end)?;
        let mut live_reports = Vec::new();
        dwm::live_reports(
            Path::new(r"C:\Windows\LiveKernelReports"),
            boot_start..=end,
            &mut live_reports,
            received,
            timeout,
        )?;
        let memory_dmp = match fs::metadata(r"C:\Windows\MEMORY.DMP") {
            Ok(file) => format!("{} {}", guest_utc(file.modified()?), file.len()),
            Err(error) if error.kind() == io::ErrorKind::NotFound => "none".into(),
            Err(error) => return Err(error.into()),
        };
        let minidumps = match fs::read_dir(r"C:\Windows\Minidump") {
            Ok(entries) => entries.collect::<io::Result<Vec<_>>>()?.len() as u32,
            Err(error) if error.kind() == io::ErrorKind::NotFound => 0,
            Err(error) => return Err(error.into()),
        };
        let flip_env = registry::value(ENVIRONMENT, FLIP)?.as_str().unwrap_or_default().into();
        let hiberboot = registry::value(POWER, "HiberbootEnabled")?
            .as_u64()
            .map(|value| value.to_string())
            .unwrap_or_default();
        let counters = [
            "Mpo3CallCountTrace",
            "Mpo3DisableCountTrace",
            "Mpo3EnabledRejectionCountTrace",
        ];
        let [calls, disables, rejections] =
            counters.map(|name| registry::value(PARAMETERS, name).map(|value| value.as_u64()));
        let diagnostics = FlipDiagnostics {
            booted: self.boot_id.clone(),
            boot_utc: Some(booted),
            driver: driver.into(),
            displays,
            flip_env,
            hiberboot,
            dwm_count: dwm.len() as u32,
            dwm_umd,
            mpo3_calls: calls?,
            mpo3_disables: disables?,
            mpo3_rejections: rejections?,
            minidumps,
            memory_dmp,
            live_kernel_reports: live_reports.into_iter().map(|report| report.value).collect(),
            bugcheck_events: faults.bugchecks,
            kernel_power_41: faults.kernel_power,
            app_faults: faults.application,
            dwm_exits: faults.dwm_exits,
            display_timeouts: faults.display_timeouts,
        };
        for name in counters {
            registry::write_value(PARAMETERS, name, None)?;
        }
        Ok(json!(FlipSample {
            boot_id: self.boot_id.clone(),
            instance_id: instance_id.into(),
            diagnostics
        }))
    }
}
