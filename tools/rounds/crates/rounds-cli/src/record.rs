use rounds_core::exchange::process;
use std::ffi::OsString;
use std::fs::OpenOptions;
use std::io::{self, Read, Write};
use std::os::unix::fs::MetadataExt;
use std::path::Path;
use std::process::Command;
use std::time::Duration;

pub const COMMANDS: &[&str] = &[
    "virsh",
    "qemu-img",
    "mdevctl",
    "systemctl",
    "journalctl",
    "nvidia-smi",
    "swtpm",
];

pub fn run(name: &str, args: &[OsString]) -> io::Result<u8> {
    let real_path = std::env::var_os("ROUNDS_RECORD_REAL_PATH")
        .ok_or_else(|| io::Error::other("ROUNDS_RECORD_REAL_PATH is required"))?;
    let log_path =
        std::env::var_os("ROUNDS_RECORD_LOG").ok_or_else(|| io::Error::other("ROUNDS_RECORD_LOG is required"))?;
    let current = std::env::current_exe()?.metadata()?;
    let real = std::env::split_paths(&real_path)
        .filter(|dir| dir.is_absolute())
        .map(|dir| dir.join(name))
        .find(|path| {
            path.metadata().is_ok_and(|meta| {
                meta.is_file() && meta.mode() & 0o111 != 0 && (meta.dev(), meta.ino()) != (current.dev(), current.ino())
            })
        })
        .ok_or_else(|| io::Error::other(format!("no real {name} in ROUNDS_RECORD_REAL_PATH")))?;
    let mut log = OpenOptions::new().append(true).open(Path::new(&log_path))?;
    let argv = std::iter::once(Ok(name.to_owned()))
        .chain(args.iter().map(|arg| {
            arg.to_str()
                .map(str::to_owned)
                .ok_or_else(|| io::Error::other("non-UTF-8 argv"))
        }))
        .collect::<io::Result<Vec<_>>>()?;
    let mut stdin = Vec::new();
    io::stdin().read_to_end(&mut stdin)?;
    let mut command = Command::new(real);
    command.args(args).env("PATH", real_path);
    let exchange = process::run(command, argv, &stdin, Duration::from_secs(7260))?;
    let mut line = serde_json::to_vec(&exchange)?;
    line.push(b'\n');
    log.write_all(&line)?;
    log.sync_data()?;
    io::stdout().write_all(exchange.stdout.as_bytes())?;
    io::stderr().write_all(exchange.stderr.as_bytes())?;
    u8::try_from(exchange.exit).map_err(io::Error::other)
}
