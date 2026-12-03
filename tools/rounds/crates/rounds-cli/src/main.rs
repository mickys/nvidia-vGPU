use std::ffi::OsStr;
use std::process::ExitCode;

const VERSION: &str = concat!("rounds ", env!("CARGO_PKG_VERSION"), " (dev)");
const USAGE: &str = "Usage: rounds [--help | --version]";

#[cfg(unix)]
mod local;
#[cfg(target_os = "linux")]
mod toolchain;

fn main() -> ExitCode {
    let mut argv = std::env::args_os();
    let executable = argv.next();
    let args: Vec<_> = argv.collect();
    #[cfg(target_os = "linux")]
    if let Some(code) = executable
        .as_deref()
        .and_then(|path| std::path::Path::new(path).file_name())
        .and_then(OsStr::to_str)
        .and_then(|name| toolchain::multicall(name, &args))
    {
        return code;
    }
    #[cfg(not(target_os = "linux"))]
    let _ = executable;
    match args.as_slice() {
        [arg] if arg == OsStr::new("--version") => println!("{VERSION}"),
        [arg] if arg == OsStr::new("--help") => {
            println!("{USAGE}");
            #[cfg(unix)]
            println!("{}", local::USAGE);
        }
        #[cfg(unix)]
        [arg, tail @ ..] if arg == OsStr::new(rounds_core::job::STEP_GATE) => {
            eprintln!("{}", rounds_core::job::step_gate(tail.iter().cloned()));
            return ExitCode::from(4);
        }
        #[cfg(unix)]
        [first, ..] if ["--json", "--root", "work", "toolchain"].contains(&first.to_str().unwrap_or_default()) => {
            return ExitCode::from(local::run(&args));
        }
        _ => {
            eprintln!("{USAGE}");
            return ExitCode::from(64);
        }
    }

    ExitCode::SUCCESS
}
