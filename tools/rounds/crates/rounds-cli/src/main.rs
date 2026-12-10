use std::ffi::OsStr;
use std::process::ExitCode;

const USAGE: &str = "Usage: rounds [--help | --version]";

#[cfg(target_os = "linux")]
mod gate;
#[cfg(unix)]
const COMMAND_HELP: &[&str] = &[
    "rounds work start <card> [--ref <queue-ref>]",
    "rounds work status [<path>]",
    "rounds work list",
    "rounds work drop <path> [--discard]",
    "rounds build <tree> --profile <name> [--verify-repro] [--no-wait]",
    "rounds build --compare <base-tree> <tree> [--profile <name>]...",
    "rounds build --which <version>",
    #[cfg(target_os = "linux")]
    "rounds toolchain <import|verify|list>",
    #[cfg(target_os = "linux")]
    "rounds gate <tree> [--base <tree>] [--card <card>] [--suite <name>]... [--no-cache] [--no-step-cache] [--no-wait]",
    #[cfg(target_os = "linux")]
    "rounds submit --title <text> [--card <card>] [--path <work-clone>]",
    "rounds review <ref> --verdict accepted|changes --findings <file>",
    "rounds review show <ref|tree>",
    "rounds review override <tree> --reason <text>",
    #[cfg(target_os = "linux")]
    "rounds merge <ref> [<ref>...] | --push",
    "rounds run <tree> (--tests <names> | --card <card>) [--profile <name>] [--slot c0N] [--cold] [--priority <0-9>] [--no-post] [--no-wait]",
    "rounds run --batch <ref> <ref> [<ref>...] [--priority <0-9>] [--no-wait]",
    "rounds queue [list] [--all] | priority <job> <0-9> | cancel <job>",
    "rounds queue refs [--card <card>] [--all]",
    "rounds result show <job> [--candidate <commit>]",
    "rounds result diff <job-a> <job-b> [--candidate <commit>]",
    "rounds result post <job> [--card <card>]",
    "rounds result verify <job>",
    "rounds migration check [--cutover] [--tree <tree>]",
    "rounds migration list [--open] [--tree <tree>]",
    "rounds --version",
    "rounds status",
    #[cfg(target_os = "linux")]
    "rounds self install <commit>",
    #[cfg(target_os = "linux")]
    "rounds self deploy-host",
    "rounds gc [--apply] [--report]",
    "rounds serve",
    "rounds recover --retry <job-id>",
    "rounds mcp",
    #[cfg(target_os = "linux")]
    "rounds child reset <slot>",
    #[cfg(target_os = "linux")]
    "rounds child start <slot>",
    #[cfg(target_os = "linux")]
    "rounds child stop <slot> [--hard | --require-clean]",
    #[cfg(target_os = "linux")]
    "rounds child status <slot>",
    "rounds child runner-check <slot> [--package <artifact-key>] [--cycle]",
    #[cfg(target_os = "linux")]
    "rounds slot define <slot>",
    #[cfg(target_os = "linux")]
    "rounds slot status [<slot>]",
    "rounds slot quarantine-release <slot> --reason <text>",
    #[cfg(target_os = "linux")]
    "rounds custody take --reason <text>",
    #[cfg(target_os = "linux")]
    "rounds custody show",
    #[cfg(target_os = "linux")]
    "rounds base build --recipe <name> [--publish] [--no-wait]",
    #[cfg(target_os = "linux")]
    "rounds base publish <base-id>",
    #[cfg(target_os = "linux")]
    "rounds base list",
    "rounds host runner <slot>",
    "rounds host <status|custody check|child status <slot>|ledger compact>",
    #[cfg(target_os = "linux")]
    "rounds nvos catalog generate [--check] [--path <work-clone>]",
    "rounds gen list | <name> [--check] [--path <work-clone>]",
];

#[cfg(unix)]
mod r#gen;
#[cfg(unix)]
mod handoff;
#[cfg(unix)]
mod host;
#[cfg(unix)]
mod local;
#[cfg(unix)]
mod mcp;
#[cfg(target_os = "linux")]
mod merge;
#[cfg(unix)]
mod migration;
#[cfg(target_os = "linux")]
mod nvos;
#[cfg(unix)]
mod runner_check;
#[cfg(unix)]
use rounds_core::record;
#[cfg(unix)]
mod result;
#[cfg(unix)]
mod run;
#[cfg(target_os = "linux")]
mod self_tool;
#[cfg(unix)]
mod serve;
#[cfg(target_os = "linux")]
mod toolchain;
#[cfg(target_os = "linux")]
mod xrun;

#[cfg(target_os = "linux")]
fn host_entry(args: &[std::ffi::OsString], run: impl FnOnce(&[std::ffi::OsString], bool) -> u8) -> u8 {
    if args[0] == "--json" {
        return run(&args[2..], true);
    }
    let (options, operands): (Vec<_>, Vec<_>) = args[1..].iter().cloned().partition(|arg| arg == "--json");
    run(&operands, !options.is_empty())
}

#[cfg(target_os = "linux")]
fn edi_forced_entry(args: &[std::ffi::OsString]) -> Option<u8> {
    use std::path::Path;

    // Only the Edi installation can enter the stdin-argv host protocol.
    if args != ["host", "--json", "--stdin-argv"] {
        return None;
    }
    let installed = Path::new("/usr/local/libexec/rounds/current/rounds")
        .canonicalize()
        .ok()?;
    let running = std::env::current_exe().ok()?.canonicalize().ok()?;
    (running == installed).then(|| host_entry(args, host::run))
}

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
    if name == Some("osvgpu-xrun") {
        return ExitCode::from(xrun::multicall(&args));
    }
    #[cfg(target_os = "linux")]
    if let Some(code) = name.and_then(|name| {
        gate::deny_stub(name, &args).or_else(|| {
            executable
                .as_deref()
                .and_then(|program| toolchain::multicall(program, &args))
        })
    }) {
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
        #[cfg(target_os = "linux")]
        [arg, request] if arg == gate::VERIFY_WORKER => {
            return ExitCode::from(gate::verify_worker(std::path::Path::new(request)));
        }
        #[cfg(target_os = "linux")]
        [arg, request] if arg == gate::SUITE_WORKER => {
            return ExitCode::from(gate::worker(std::path::Path::new(request)));
        }
        #[cfg(target_os = "linux")]
        [arg, root, driver] if arg == self_tool::VERIFY_WORKER => {
            return ExitCode::from(self_tool::verify_worker(root.as_ref(), driver));
        }
        #[cfg(target_os = "linux")]
        [arg, jobs] if arg == self_tool::BUILD_WORKER => {
            return ExitCode::from(self_tool::build_worker(jobs));
        }
        #[cfg(unix)]
        [arg] if arg == OsStr::new("--version") => {
            print!("{}", local::version_output(false).expect("version document"));
        }
        #[cfg(not(unix))]
        [arg] if arg == OsStr::new("--version") => println!(
            "rounds {} ({})",
            env!("CARGO_PKG_VERSION"),
            option_env!("ROUNDS_TOOL_ID").unwrap_or("dev")
        ),
        [arg] if arg == OsStr::new("--help") => {
            println!("{USAGE}");
            #[cfg(unix)]
            for line in COMMAND_HELP {
                println!("{line}");
            }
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
        [arg, root] if arg == toolchain::IMPORT_WORKER => {
            return ExitCode::from(toolchain::import_worker(std::path::Path::new(root)));
        }
        #[cfg(unix)]
        [arg, tail @ ..] if arg == OsStr::new(rounds_core::job::STEP_GATE) => {
            eprintln!("{}", rounds_core::job::step_gate(tail.iter().cloned()));
            return ExitCode::from(4);
        }
        #[cfg(target_os = "linux")]
        [first, ..] if first == "host" => {
            if let Some(code) = edi_forced_entry(&args) {
                return ExitCode::from(code);
            }
            return ExitCode::from(local::run(&args));
        }
        #[cfg(unix)]
        [first, ..]
            if first == "--json"
                || first == "--root"
                || first == "version"
                || first == "host-admission"
                || (!first.as_encoded_bytes().starts_with(b"-")
                    && COMMAND_HELP
                        .iter()
                        .any(|line| line.split_ascii_whitespace().nth(1).map(OsStr::new) == Some(first))) =>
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
