#[cfg(any(windows, test))]
mod catalog_member;

#[cfg(any(windows, test))]
mod offline_wddm;

#[cfg(any(windows, test))]
mod console_ready;

#[cfg(any(windows, test))]
mod display_worker_checks;

#[cfg(any(windows, test))]
mod logman;

#[cfg(windows)]
mod win32;

#[cfg(windows)]
fn main() -> std::process::ExitCode {
    let args: Vec<_> = std::env::args_os().skip(1).collect();
    let mode = args.first().and_then(|mode| mode.to_str()).unwrap_or("service");
    let result = match args.as_slice() {
        [] => win32::service(),
        [mode, args @ ..] if mode == "--offline-wddm" => win32::offline_wddm::run(args),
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
        [mode, pipe, pid] if mode == "--dwm-shell-worker" => {
            win32::dwm_shell_worker(&pipe.to_string_lossy(), &pid.to_string_lossy())
        }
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
        [mode, pipe, pid] if mode == "--input-desktop-probe" => {
            win32::desktop_probe(&pipe.to_string_lossy(), &pid.to_string_lossy())
        }
        [mode, pipe, pid] if mode == "--managed-worker" => {
            win32::managed_worker(&pipe.to_string_lossy(), &pid.to_string_lossy())
        }
        [mode] if mode == "--edge-displays" => win32::displays(true),
        [mode] if mode == "--paint-displays" => win32::paint_displays(),
        [mode, pipe, pid] if mode == "--interactive-worker" => {
            win32::worker(&pipe.to_string_lossy(), &pid.to_string_lossy())
        }
        [mode, ..] if mode == "--dwm-boot-time" || mode == "--dwm-logon-sample" => {
            Err(std::io::Error::other("expected no arguments"))
        }
        _ => Err(std::io::Error::other("invalid service arguments")),
    };
    report_exit(mode, result, std::io::stderr().lock())
}

#[cfg(any(windows, test))]
fn report_exit(mode: &str, result: std::io::Result<()>, mut stderr: impl std::io::Write) -> std::process::ExitCode {
    match result {
        Ok(()) => std::process::ExitCode::SUCCESS,
        Err(error) => {
            let _ = writeln!(stderr, "{mode}: {}", error.to_string().replace(['\r', '\n'], " "));
            std::process::ExitCode::FAILURE
        }
    }
}

#[cfg(not(windows))]
fn main() {}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{io, process::ExitCode};

    #[test]
    fn failed_helper_reports_one_line_to_stderr() {
        let mut stderr = Vec::new();
        assert_eq!(
            report_exit(
                "--dwm-logon-sample",
                Err(io::Error::other("access denied\r\n")),
                &mut stderr
            ),
            ExitCode::FAILURE
        );
        assert_eq!(stderr, b"--dwm-logon-sample: access denied  \n");
        stderr.clear();
        assert_eq!(
            report_exit("--dwm-logon-sample", Ok(()), &mut stderr),
            ExitCode::SUCCESS
        );
        assert!(stderr.is_empty());
    }
}
