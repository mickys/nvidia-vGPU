use super::*;
use crate::display_worker_checks::{DisplayRecovery, DisplayState, budget, validate_console, worker_output_usable};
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
    boot: String,
}

#[derive(Deserialize, Serialize)]
#[serde(untagged)]
enum WorkerOutcome {
    Receipt(WorkerReceipt),
    Precondition { precondition: plan::DisplayPrecondition },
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
        let adapter = if workload.display().is_none() || matches!(workload, Workload::DisplayChanges { .. }) {
            let adapters = luid::query(self, received, timeout, rounds_runner::adapters::ProblemCodePolicy::Dwm)?;
            plan::adapter_luid(&adapters, instance_id)
        } else {
            None
        };
        let (_, output) = process::execute_interactive(received, timeout, |ready_session| {
            if ready_session != session_id {
                return Err(Failure::new(
                    ErrorCode::AccessDenied,
                    "bound console session is unavailable",
                ));
            }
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
                recovery: self.root.join("display-recovery.json"),
                boot: self.boot_id.clone(),
            };
            Ok(Exec {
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
            })
        })?;
        if !worker_output_usable(output.exit_code, output.stdout_truncated, session_matches()) {
            return Err(io::Error::other(format!(
                "display worker failed or lost its console: {}",
                ops::text(&output.stderr)
            ))
            .into());
        }
        let receipt = match serde_json::from_slice(&output.stdout).map_err(io::Error::from)? {
            WorkerOutcome::Receipt(receipt) => receipt,
            WorkerOutcome::Precondition { precondition } => {
                let mut failure = Failure::new(ErrorCode::NotFound, precondition.to_string());
                failure.detail = json!({"display_precondition":precondition});
                return Err(failure);
            }
        };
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
        boot: request.boot,
        session: session_id,
        record: None,
    };
    console.recover()?;
    let attached = attached_displays();
    let sources = if request.workload.display().is_none() && !attached.is_empty() {
        console.sources()?
    } else {
        Vec::new()
    };
    let outcome = match plan::select_display(request.workload.display(), &attached, &sources) {
        Ok(device) => {
            let observations = match request.workload {
                Workload::DesktopUpdates { .. } => {
                    Observations::DesktopUpdates(plan::desktop_updates(&mut console, device)?)
                }
                Workload::DisplayChanges {
                    ref topologies,
                    ref resolutions,
                    ref display,
                } => Observations::DisplayChanges(plan::display_changes(
                    &mut console,
                    device,
                    display.is_some(),
                    topologies,
                    resolutions,
                )?),
            };
            WorkerOutcome::Receipt(WorkerReceipt {
                session_id,
                observations,
            })
        }
        Err(precondition) => WorkerOutcome::Precondition { precondition },
    };
    serde_json::to_writer(io::stdout().lock(), &outcome)?;
    Ok(())
}

type TopologyState = (configuration::Configuration, Vec<String>);
type Modes = Vec<(String, configuration::DevMode)>;
type Snapshot = DisplayState<TopologyState, Modes>;
type Recovery = DisplayRecovery<TopologyState, Modes, SavedDisplay>;

#[derive(Deserialize, Serialize)]
struct SavedDisplay {
    original: Snapshot,
    mode: Option<(String, configuration::DevMode)>,
}

struct Console {
    adapter: Option<u64>,
    deadline: Instant,
    recovery: PathBuf,
    boot: String,
    session: u32,
    record: Option<Recovery>,
}

impl Console {
    fn sources(&self) -> io::Result<Vec<String>> {
        match self.adapter {
            Some(adapter) => configuration::Configuration::read()?.sources(adapter),
            None => Ok(Vec::new()),
        }
    }

    fn snapshot() -> io::Result<Snapshot> {
        let config = configuration::Configuration::read()?;
        let modes = config.active_modes()?;
        let targets = config.targets()?;
        Ok(DisplayState {
            topology: (config, targets),
            modes,
        })
    }

    fn recover(&self) -> io::Result<()> {
        Recovery::recover(
            &self.recovery,
            &self.boot,
            self.session,
            process::console,
            Self::snapshot,
            |saved| {
                let mode = match saved.mode {
                    Some((device, mode)) => Self::apply_saved_mode(&device, mode),
                    None => Ok(()),
                };
                saved.original.topology.0.restore().and(mode)
            },
        )
    }

    fn save_recovery(&self) -> io::Result<()> {
        let staged = self.recovery.with_extension("new");
        let mut file = fs::File::create(&staged)?;
        serde_json::to_writer(&mut file, self.record.as_ref().expect("display configuration saved"))?;
        file.sync_all()?;
        drop(file);
        fs::rename(staged, &self.recovery)
    }

    fn before_change(&mut self, mode: Option<(String, configuration::DevMode)>) -> io::Result<()> {
        let record = self.record.as_mut().expect("display configuration saved");
        // Until a successful call is observed, a killed worker leaves an ambiguous record.
        record.applied = None;
        record.saved.mode = mode;
        self.save_recovery()
    }

    fn record_applied(&mut self) -> io::Result<()> {
        let current = Self::snapshot()?;
        let record = self.record.as_mut().expect("display configuration saved");
        // A no-op topology or a completed mode restoration can return to the original state.
        record.applied = current.outstanding(&record.saved.original);
        self.save_recovery()
    }

    fn apply_saved_mode(device: &str, mut saved: configuration::DevMode) -> io::Result<()> {
        let result = saved.restore(device);
        if result == 0 {
            Ok(())
        } else {
            Err(io::Error::other(format!("mode restoration returned {result}")))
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

impl DisplayConsole for Console {
    type Configuration = configuration::Configuration;
    type SavedMode = configuration::DevMode;

    fn save_configuration(&mut self) -> io::Result<Self::Configuration> {
        budget(self.deadline, Duration::ZERO)?;
        let original = Self::snapshot()?;
        let saved = original.topology.0.clone();
        self.record = Some(Recovery {
            boot: self.boot.clone(),
            session: self.session,
            applied: None,
            saved: SavedDisplay { original, mode: None },
        });
        self.save_recovery()?;
        Ok(saved)
    }

    fn restore_configuration(&mut self, saved: Self::Configuration) -> io::Result<()> {
        self.before_change(None)?;
        saved.restore()?;
        fs::remove_file(&self.recovery)
    }

    fn observe(&mut self) -> io::Result<Desktop> {
        budget(self.deadline, Duration::ZERO)?;
        let sources = self.sources()?;
        let mut attached = Vec::new();
        for (name, primary) in attached_displays() {
            let current = configuration::DevMode::current(&name)?.mode();
            let offered = configuration::DevMode::offered(&name);
            attached.push(Display {
                is_vgpu: sources.iter().any(|source| source.eq_ignore_ascii_case(&name)),
                name,
                primary,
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
        self.before_change(None)?;
        let result = configuration::set_topology(topology);
        if result == 0 {
            self.record_applied()?;
        }
        Ok(result)
    }

    fn settle(&mut self, duration: Duration) -> io::Result<()> {
        budget(self.deadline, duration)?;
        std::thread::sleep(duration);
        Ok(())
    }

    fn save_mode(&mut self, device: &str) -> io::Result<Self::SavedMode> {
        budget(self.deadline, Duration::ZERO)?;
        configuration::DevMode::current(device)
    }

    fn change_mode(&mut self, device: &str, size: Resolution, test: bool) -> io::Result<i32> {
        budget(self.deadline, Duration::ZERO)?;
        let mut mode = configuration::DevMode::current(device)?;
        if test {
            return Ok(mode.request(device, size, true));
        }
        self.before_change(Some((device.to_owned(), mode.clone())))?;
        let result = mode.request(device, size, false);
        if result == 0 {
            self.record_applied()?;
        }
        Ok(result)
    }

    fn restore_mode(&mut self, device: &str, saved: Self::SavedMode) -> io::Result<()> {
        self.before_change(None)?;
        Self::apply_saved_mode(device, saved)?;
        self.record_applied()
    }
}
