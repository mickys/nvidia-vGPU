use std::process::ExitCode;

const USAGE: &str = "Usage: nvos [--help | --version]
       nvos [--json] [--root <workspace>] release prepare --artifact <key> --card <card>... --description <file>
       nvos [--json] [--root <workspace>] release preview <preview-id>
       nvos [--json] [--root <workspace>] release publish <preview-id> --approval <approval-id>
       nvos [--json] [--root <workspace>] changelog add --card <card> --description <file>
       nvos [--json] [--root <workspace>] site publish --work <dir> [--dry-run] [--keep-old]
            [--host <ssh-destination>] [--root <remote-dir>] [--url <https-base>] [--lock <file>]
       nvos [--json] site check <directory>
       nvos [--json] [--root <workspace>] assets list|prune --dry-run";

#[cfg(unix)]
mod cli;

fn main() -> ExitCode {
    let args: Vec<_> = std::env::args_os().skip(1).collect();
    if args == ["--version"] {
        println!(
            "nvos {} ({})",
            nvos::VERSION,
            option_env!("ROUNDS_TOOL_ID").unwrap_or("dev")
        );
        return ExitCode::SUCCESS;
    }
    if args == ["--help"] {
        println!("{USAGE}");
        return ExitCode::SUCCESS;
    }
    #[cfg(unix)]
    if let Some(code) = cli::run(&args) {
        return ExitCode::from(code);
    }
    eprintln!("{USAGE}");
    ExitCode::from(64)
}
