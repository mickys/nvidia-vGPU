use super::*;
use crate::display_worker_checks::{budget, validate_console, worker_output_usable};
use rounds_core::desktop_qualification::{
    self as plan, Desktop, Display, DisplayConsole, Mode, Observations, PaintConsole, Resolution, Topology,
    WorkerReceipt, Workload,
};
use rounds_core::runner_session::ErrorCode;
use serde::{Deserialize, Serialize};

mod configuration;
mod window;

#[derive(Deserialize, Serialize)]
struct WorkerRequest {
    workload: Workload,
    session_id: u32,
    adapter: Option<u64>,
    budget_ms: u64,
    recovery: PathBuf,
}

impl Windows {
    pub(super) fn display_workload(
        &mut self,
        session_id: u32,
        instance_id: &str,
        workload: Workload,
        received: Instant,
        timeout: Duration,
    ) -> Result<Value, Failure> {
        let session_matches = || process::console() == Some(session_id);
        if !session_matches() {
            return Err(Failure::new(
                ErrorCode::AccessDenied,
                "bound console session is unavailable",
            ));
        }
        let adapter = if matches!(workload, Workload::DisplayChanges { .. }) {
            let adapters = luid::query(self, received, timeout, rounds_runner::adapters::ProblemCodePolicy::Dwm)?;
            Some(
                plan::adapter_luid(&adapters, instance_id)
                    .ok_or_else(|| io::Error::other("bound vGPU adapter LUID unavailable"))?,
            )
        } else {
            None
        };
        // Leave time for the worker to restore the saved mode and topology
        // before the process timeout can terminate it.
        let budget = timeout
            .saturating_sub(received.elapsed())
            .saturating_sub(Duration::from_secs(15));
        if budget.is_zero() {
            return Err(io::Error::new(io::ErrorKind::TimedOut, "no display workload budget").into());
        }
        let request = WorkerRequest {
            workload,
            adapter,
            session_id,
            budget_ms: budget.as_millis() as u64,
            recovery: self.root.join(format!("display-{}-{session_id}", self.boot_id)),
        };
        let output = process::execute(
            Exec {
                path: std::env::current_exe()?.to_string_lossy().into_owned(),
                args: vec![
                    "--display-workload-worker".into(),
                    serde_json::to_string(&request).map_err(io::Error::from)?,
                ],
                env: Default::default(),
                cwd: self.scratch.to_string_lossy().into_owned(),
                session: rounds_runner::Session::Interactive,
                stdin: None,
                paint: None,
            },
            None,
            received,
            timeout,
            None,
        )?;
        if !worker_output_usable(output.exit_code, output.stdout_truncated, session_matches()) {
            return Err(io::Error::other(format!(
                "display worker failed or lost its console: {}",
                ops::text(&output.stderr)
            ))
            .into());
        }
        let receipt: WorkerReceipt = serde_json::from_slice(&output.stdout).map_err(io::Error::from)?;
        if receipt.session_id != session_id {
            return Err(Failure::new(ErrorCode::AccessDenied, "display worker session mismatch"));
        }
        Ok(json!({"session_id":receipt.session_id,"observations":receipt.observations,"boot_id":self.boot_id}))
    }
}

pub(crate) fn worker(input: &str) -> io::Result<()> {
    let result = run_worker(input);
    if let Err(error) = &result {
        eprintln!("{error}");
    }
    result
}

fn run_worker(input: &str) -> io::Result<()> {
    let start = Instant::now();
    let request: WorkerRequest = serde_json::from_str(input)?;
    let session_id = desktop::process_session(std::process::id())?;
    validate_console(request.session_id, session_id, process::console())?;
    capture::per_monitor_dpi()?;
    let mut console = Console {
        adapter: request.adapter,
        deadline: start + Duration::from_millis(request.budget_ms),
        recovery: request.recovery,
    };
    console.recover()?;
    let observations = match request.workload {
        Workload::DesktopUpdates { display } => {
            Observations::DesktopUpdates(plan::desktop_updates(&mut console, &display)?)
        }
        Workload::DisplayChanges {
            topologies,
            resolutions,
        } => Observations::DisplayChanges(plan::display_changes(&mut console, &topologies, &resolutions)?),
    };
    serde_json::to_writer(
        io::stdout().lock(),
        &WorkerReceipt {
            session_id,
            observations,
        },
    )?;
    Ok(())
}

struct Console {
    adapter: Option<u64>,
    deadline: Instant,
    recovery: PathBuf,
}

impl Console {
    fn recover(&mut self) -> io::Result<()> {
        let saved = match fs::read(self.recovery.with_extension("topology")) {
            Ok(bytes) => serde_json::from_slice(&bytes)?,
            Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(()),
            Err(error) => return Err(error),
        };
        let mode = (|| {
            let bytes = match fs::read(self.recovery.with_extension("mode")) {
                Ok(bytes) => bytes,
                Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(()),
                Err(error) => return Err(error),
            };
            let (device, saved): (String, configuration::DevMode) = serde_json::from_slice(&bytes)?;
            self.restore_mode(&device, saved)
        })();
        self.restore_configuration(saved).and(mode)
    }

    fn save_recovery(&self, extension: &str, state: &impl Serialize) -> io::Result<()> {
        let staged = self.recovery.with_extension("new");
        let mut file = fs::File::create(&staged)?;
        serde_json::to_writer(&mut file, state)?;
        file.sync_all()?;
        drop(file);
        fs::rename(staged, self.recovery.with_extension(extension))
    }

    fn remove_recovery(&self, extension: &str) -> io::Result<()> {
        match fs::remove_file(self.recovery.with_extension(extension)) {
            Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(()),
            result => result,
        }
    }
}

impl PaintConsole for Console {
    type Window<'a> = window::Window;

    fn open_window(
        &mut self,
        display: &str,
        width: usize,
        height: usize,
        background: [u8; 3],
    ) -> io::Result<Self::Window<'_>> {
        budget(self.deadline, Duration::ZERO)?;
        window::Window::open(display, width, height, background, self.deadline)
    }
}

fn display_name(name: &[u16]) -> String {
    String::from_utf16_lossy(name.split(|unit| *unit == 0).next().unwrap_or_default())
}

impl DisplayConsole for Console {
    type Configuration = configuration::Configuration;
    type SavedMode = configuration::DevMode;

    fn save_configuration(&mut self) -> io::Result<Self::Configuration> {
        budget(self.deadline, Duration::ZERO)?;
        let saved = configuration::Configuration::read()?;
        self.save_recovery("topology", &saved)?;
        Ok(saved)
    }

    fn restore_configuration(&mut self, saved: Self::Configuration) -> io::Result<()> {
        saved.restore()?;
        self.remove_recovery("mode")?;
        self.remove_recovery("topology")
    }

    fn observe(&mut self) -> io::Result<Desktop> {
        budget(self.deadline, Duration::ZERO)?;
        let config = configuration::Configuration::read()?;
        let sources = config.sources(self.adapter.ok_or_else(|| io::Error::other("missing adapter LUID"))?)?;
        let mut attached = Vec::new();
        for index in 0.. {
            let mut device = DisplayDevice {
                size: std::mem::size_of::<DisplayDevice>() as u32,
                name: [0; 32],
                description: [0; 128],
                flags: 0,
                id: [0; 128],
                key: [0; 128],
            };
            // SAFETY: null enumerates adapters and the buffer is sized for DISPLAY_DEVICEW.
            if unsafe { EnumDisplayDevicesW(null(), index, &mut device, 0) } == 0 {
                break;
            }
            if device.flags & 1 == 0 || device.flags & 8 != 0 {
                continue;
            }
            let name = display_name(&device.name);
            let current = configuration::DevMode::current(&name)?.mode();
            let offered = configuration::DevMode::offered(&name);
            attached.push(Display {
                is_vgpu: sources.iter().any(|source| source.eq_ignore_ascii_case(&name)),
                name,
                primary: device.flags & 4 != 0,
                current,
                offered,
            });
        }
        let mut dwm_pids = Vec::new();
        desktop::processes(|name, pid| {
            if name.eq_ignore_ascii_case("dwm.exe") {
                dwm_pids.push(pid);
            }
            Ok(())
        })?;
        Ok(Desktop { attached, dwm_pids })
    }

    fn set_topology(&mut self, topology: Topology) -> io::Result<i32> {
        budget(self.deadline, Duration::ZERO)?;
        Ok(configuration::set_topology(topology))
    }

    fn settle(&mut self, duration: Duration) -> io::Result<()> {
        budget(self.deadline, duration)?;
        std::thread::sleep(duration);
        Ok(())
    }

    fn save_mode(&mut self, device: &str) -> io::Result<Self::SavedMode> {
        budget(self.deadline, Duration::ZERO)?;
        let saved = configuration::DevMode::current(device)?;
        self.save_recovery("mode", &(device, &saved))?;
        Ok(saved)
    }

    fn change_mode(&mut self, device: &str, size: Resolution, test: bool) -> io::Result<i32> {
        budget(self.deadline, Duration::ZERO)?;
        let mut mode = configuration::DevMode::current(device)?;
        Ok(mode.request(device, size, test))
    }

    fn restore_mode(&mut self, device: &str, mut saved: Self::SavedMode) -> io::Result<()> {
        let result = saved.restore(device);
        if result == 0 {
            self.remove_recovery("mode")
        } else {
            Err(io::Error::other(format!("mode restoration returned {result}")))
        }
    }
}
