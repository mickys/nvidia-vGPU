use std::ffi::OsStr;
use std::process::ExitCode;

const VERSION: &str = concat!("rounds ", env!("CARGO_PKG_VERSION"), " (dev)");
const USAGE: &str = "Usage: rounds [--help | --version]";

#[cfg(unix)]
mod local;

fn main() -> ExitCode {
    let args: Vec<_> = std::env::args_os().skip(1).collect();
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
        [first, ..] if ["--json", "--root", "work"].contains(&first.to_str().unwrap_or_default()) => {
            return ExitCode::from(local::run(&args));
        }
        _ => {
            eprintln!("{USAGE}");
            return ExitCode::from(64);
        }
    }

    ExitCode::SUCCESS
}
