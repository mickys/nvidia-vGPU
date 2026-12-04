//! `osvgpu-xrun -- <argv>` (DESIGN 16.4 (b)): a private Xvfb for `test-gl-*` goals.
use std::ffi::OsString;
use std::os::linux::net::SocketAddrExt as _;
use std::os::unix::net::{SocketAddr, UnixStream};
use std::os::unix::process::ExitStatusExt as _;
use std::path::Path;
use std::process::{Child, Command, ExitStatus, Stdio};
use std::time::{Duration, Instant};

pub const DISPLAY_UNAVAILABLE: u8 = 125;

pub fn multicall(args: &[OsString]) -> u8 {
    let argv = match args {
        [dash, rest @ ..] if dash == "--" && !rest.is_empty() => rest,
        _ => {
            eprintln!("osvgpu-xrun: usage: osvgpu-xrun -- <argv>");
            return 64;
        }
    };
    let Some(root) = std::env::var_os("ROUNDS_DRIVER_TOOLCHAIN") else {
        eprintln!("osvgpu-xrun: ROUNDS_DRIVER_TOOLCHAIN is not set");
        return DISPLAY_UNAVAILABLE;
    };
    let mut server = match Command::new(Path::new(&root).join("bin/Xvfb"))
        .args([":99", "-nolisten", "tcp", "-nolisten", "unix", "-noreset"])
        .stdin(Stdio::null())
        .spawn()
    {
        Ok(child) => child,
        Err(error) => {
            eprintln!("osvgpu-xrun: Xvfb: {error}");
            return DISPLAY_UNAVAILABLE;
        }
    };
    let ready = SocketAddr::from_abstract_name(b"/tmp/.X11-unix/X99").is_ok_and(|address| {
        wait_ready(&mut server, Duration::from_secs(10), || {
            UnixStream::connect_addr(&address).is_ok()
        })
    });
    let code = if ready {
        match Command::new(&argv[0])
            .args(&argv[1..])
            .env("DISPLAY", ":99")
            .stdin(Stdio::null())
            .status()
        {
            Ok(status) => exit_code(status),
            Err(error) => {
                eprintln!("osvgpu-xrun: {error}");
                127
            }
        }
    } else {
        eprintln!("osvgpu-xrun: Xvfb did not accept connections within 10 s");
        DISPLAY_UNAVAILABLE
    };
    if let Err(error) = rounds_core::stop_child_with_grace(&mut server, Duration::from_secs(5)) {
        eprintln!("osvgpu-xrun: stopping Xvfb: {error}");
    }
    code
}

fn exit_code(status: ExitStatus) -> u8 {
    status.code().unwrap_or_else(|| 128 + status.signal().unwrap_or(0)) as u8
}

fn wait_ready(server: &mut Child, timeout: Duration, mut connect: impl FnMut() -> bool) -> bool {
    let deadline = Instant::now() + timeout;
    loop {
        if !matches!(server.try_wait(), Ok(None)) {
            return false;
        }
        if connect() {
            return true;
        }
        if Instant::now() >= deadline {
            return false;
        }
        std::thread::sleep(Duration::from_millis(50));
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn xrun_readiness_times_out_with_a_live_server() {
        let mut server = Command::new("/bin/sleep").arg("30").spawn().unwrap();
        let timeout = Duration::from_millis(20);
        let start = Instant::now();
        // An early return keeps a mutant with the deadline removed from hanging the suite.
        let mut attempts = 0;
        let ready = wait_ready(&mut server, timeout, || {
            attempts += 1;
            attempts == 5
        });
        let elapsed = start.elapsed();
        rounds_core::stop_child_with_grace(&mut server, Duration::from_secs(5)).unwrap();
        assert!(!ready);
        assert!(elapsed >= timeout);
        assert_eq!(server.wait().unwrap().signal(), Some(15));
    }

    #[test]
    fn xrun_reports_signal_exit() {
        assert_eq!(exit_code(ExitStatus::from_raw(15)), 143);
    }
}
