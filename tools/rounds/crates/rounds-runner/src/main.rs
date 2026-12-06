#[cfg(any(windows, test))]
mod display_worker_checks;

#[cfg(windows)]
mod win32;

#[cfg(windows)]
fn main() -> std::process::ExitCode {
    let args: Vec<_> = std::env::args_os().skip(1).collect();
    let result = match args.as_slice() {
        [] => win32::service(),
        [mode, request] if mode == "--display-workload-worker" => {
            win32::display_workload::worker(&request.to_string_lossy())
        }
        [mode, path] if mode == "--create-output-dir" => {
            rounds_core::reference_files::create_output_dir(std::path::Path::new(path))
        }
        [mode, path] if mode == "--list-output-files" => {
            rounds_core::reference_files::write_listing(std::path::Path::new(path), std::io::stdout().lock())
        }
        [mode] if mode == "--dwm-boot-time" => win32::write_boot_time(),
        [mode, duration] if mode == "--dwm-shell-worker" => win32::dwm::shell_worker(&duration.to_string_lossy()),
        [mode, method, settle, budget] if mode == "--title-drag-worker" => win32::dwm::shell::title_drag::worker(
            &method.to_string_lossy(),
            &settle.to_string_lossy(),
            &budget.to_string_lossy(),
        ),
        [mode] if mode == "--dwm-logon-sample" => win32::write_dwm_logon(),
        [mode] if mode == "--capture-screen" => return std::process::ExitCode::from(win32::capture_screen(None)),
        [mode, display] if mode == "--capture-screen" => {
            return std::process::ExitCode::from(win32::capture_screen(Some(display)));
        }
        [mode, pipe, pid] if mode == "--managed-worker" => {
            win32::managed_worker(&pipe.to_string_lossy(), &pid.to_string_lossy())
        }
        [mode] if mode == "--edge-displays" => win32::displays(true),
        [mode] if mode == "--paint-displays" => win32::paint_displays(),
        [mode, pipe, pid] if mode == "--interactive-worker" => {
            win32::worker(&pipe.to_string_lossy(), &pid.to_string_lossy())
        }
        _ => Err(std::io::Error::other("invalid service arguments")),
    };
    if result.is_ok() {
        std::process::ExitCode::SUCCESS
    } else {
        std::process::ExitCode::FAILURE
    }
}

#[cfg(not(windows))]
fn main() {}
