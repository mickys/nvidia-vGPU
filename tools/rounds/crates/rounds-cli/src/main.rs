use std::ffi::OsStr;
use std::process::ExitCode;

const VERSION: &str = concat!("rounds ", env!("CARGO_PKG_VERSION"), " (dev)");
const USAGE: &str = "Usage: rounds [--help | --version]";

#[cfg(unix)]
mod r#gen;
#[cfg(unix)]
mod host;
#[cfg(unix)]
mod local;
#[cfg(unix)]
use rounds_core::record;
#[cfg(unix)]
mod result;
#[cfg(unix)]
mod serve;
#[cfg(target_os = "linux")]
mod toolchain;

fn main() -> ExitCode {
    let mut argv = std::env::args_os();
    let executable = argv.next();
    let args: Vec<_> = argv.collect();
    #[cfg(unix)]
    let name = executable
        .as_deref()
        .and_then(|path| std::path::Path::new(path).file_name())
        .and_then(OsStr::to_str);
    #[cfg(unix)]
    if name == Some("osvgpu-gen") {
        return ExitCode::from(r#gen::multicall(&args));
    }
    #[cfg(target_os = "linux")]
    if let Some(code) = executable
        .as_deref()
        .and_then(|program| toolchain::multicall(program, &args))
    {
        return code;
    }
    #[cfg(unix)]
    if let Some(name) = name
        && record::COMMANDS.contains(&name)
    {
        return match record::run(name, &args) {
            Ok(code) => ExitCode::from(code),
            Err(error) => {
                eprintln!("rounds recorder: {error}");
                ExitCode::FAILURE
            }
        };
    }
    #[cfg(not(unix))]
    let _ = executable;
    #[cfg(unix)]
    if let [command, rest @ ..] = args.as_slice()
        && command == "record-reaper"
    {
        return ExitCode::from(record::reaper_entry(rest));
    }
    match args.as_slice() {
        [arg] if arg == OsStr::new("--version") => println!("{VERSION}"),
        [arg] if arg == OsStr::new("--help") => {
            println!("{USAGE}");
            #[cfg(unix)]
            println!("{}", local::USAGE);
            #[cfg(unix)]
            println!("{}", result::USAGE);
        }
        #[cfg(target_os = "linux")]
        [arg, make, tail @ ..] if arg == rounds_core::toolchain::MAKE_STDIN_STEP => {
            use std::os::unix::process::CommandExt as _;
            use std::path::Path;
            use std::process::{Command, Stdio};

            // Bubblewrap consumes and closes the descriptor carrying its arguments.
            // Replace the relay with make in the same process group, with fd 0 set.
            if let Some(root) = std::env::var_os("ROUNDS_DRIVER_TOOLCHAIN")
                && Path::new(make) == Path::new(&root).join("bin/make")
            {
                let error = Command::new(make).args(tail).stdin(Stdio::null()).exec();
                eprintln!("make: {error}");
                return ExitCode::from(127);
            }
            return ExitCode::from(64);
        }
        #[cfg(target_os = "linux")]
        [arg, tail @ ..] if arg == OsStr::new(local::IMPORT_WORKER) => {
            return ExitCode::from(local::import_worker(tail));
        }
        #[cfg(unix)]
        [arg, tail @ ..] if arg == OsStr::new(rounds_core::job::STEP_GATE) => {
            eprintln!("{}", rounds_core::job::step_gate(tail.iter().cloned()));
            return ExitCode::from(4);
        }
        #[cfg(unix)]
        [first, tail @ ..] if first == OsStr::new("host") => {
            let (options, operands): (Vec<_>, Vec<_>) = tail.iter().cloned().partition(|arg| arg == "--json");
            return ExitCode::from(host::run(&operands, !options.is_empty()));
        }
        #[cfg(unix)]
        [flag, first, tail @ ..] if flag == "--json" && first == "host" => {
            return ExitCode::from(host::run(tail, true));
        }
        #[cfg(unix)]
        [first, ..]
            if [
                "--json",
                "--root",
                "work",
                "build",
                "toolchain",
                "recover",
                "status",
                "result",
                "gen",
                "queue",
                "serve",
            ]
            .contains(&first.to_str().unwrap_or_default()) =>
        {
            return ExitCode::from(local::run(&args));
        }
        _ => {
            eprintln!("{USAGE}");
            return ExitCode::from(64);
        }
    }

    ExitCode::SUCCESS
}
