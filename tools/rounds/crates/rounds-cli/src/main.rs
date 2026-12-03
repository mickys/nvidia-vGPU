use std::ffi::OsStr;
use std::process::ExitCode;

const VERSION: &str = concat!("rounds ", env!("CARGO_PKG_VERSION"), " (dev)");
const USAGE: &str = "Usage: rounds [--help | --version]";

fn main() -> ExitCode {
    let mut args = std::env::args_os().skip(1);
    let first = args.next();
    match (first.as_deref(), args.next()) {
        (Some(arg), None) if arg == OsStr::new("--version") => println!("{VERSION}"),
        (Some(arg), None) if arg == OsStr::new("--help") => println!("{USAGE}"),
        _ => {
            eprintln!("{USAGE}");
            return ExitCode::from(64);
        }
    }

    ExitCode::SUCCESS
}
