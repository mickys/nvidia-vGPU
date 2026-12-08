use crate::offline_wddm::{Action, Dism, drive, service};
use rounds_runner::{Exec, Session};
use std::{
    ffi::OsString,
    fs::{self, File},
    io::{self, Write},
    path::{Path, PathBuf},
    time::{Duration, Instant},
};

const DISM_TIMEOUT: Duration = Duration::from_secs(600);

pub(crate) fn run(args: &[OsString]) -> io::Result<()> {
    let Some(args) = args.iter().map(|arg| arg.to_str()).collect::<Option<Vec<_>>>() else {
        return Err(io::Error::other("WinPE arguments must be Unicode"));
    };
    let [operation, target, args @ ..] = args.as_slice() else {
        return Err(io::Error::other(
            "usage: --offline-wddm stage TARGET OLD_INF | select TARGET OLD_INF OLD_VERSION NEW_INF NEW_VERSION",
        ));
    };
    let action = Action::parse(args)?;
    if !matches!(
        (*operation, &action),
        ("stage", Action::Stage { .. }) | ("select", Action::Select { .. })
    ) {
        return Err(io::Error::other("wrong operands for WinPE action"));
    }
    if !std::env::var("SystemDrive").is_ok_and(|value| value.eq_ignore_ascii_case("X:")) {
        return Err(io::Error::other("WinPE system drive must be X:"));
    }
    super::registry::check_key(r"SYSTEM\CurrentControlSet\Control\MiniNT")?;
    let target_drive = drive(target)?;
    let executable = std::env::current_exe()?;
    let media = executable
        .parent()
        .ok_or_else(|| io::Error::other("package media has no directory"))?;
    let source_prefix = executable
        .to_str()
        .and_then(|value| value.get(..2))
        .ok_or_else(|| io::Error::other("expected executable on local package media"))?;
    if target_drive == b'X' || drive(source_prefix)? == target_drive {
        return Err(io::Error::other(
            "the target must be separate from WinPE and package media",
        ));
    }
    let image = PathBuf::from(format!("{}:\\", char::from(target_drive)));
    service(&image, media, action, |report, step, operation| {
        run_dism(&image, report, step, operation)
    })
    .map_err(|error| {
        io::Error::other(format!(
            "{error}. Preserve {} and discard the child.",
            image.join("OSVGPU-Offline").display()
        ))
    })
}

fn run_dism(image: &Path, report: &Path, step: &str, operation: Dism<'_>) -> io::Result<u32> {
    let mut log = File::create_new(report.join(format!("{step}.txt")))?;
    let mut args = vec![
        "/English".to_owned(),
        format!("/Image:{}", image.display()),
        format!("/ScratchDir:{}", report.join("scratch").display()),
        format!("/LogPath:{}", report.join(format!("{step}-dism.log")).display()),
    ];
    match operation {
        Dism::Inventory => args.extend(["/Get-Drivers".to_owned(), "/Format:Table".to_owned()]),
        Dism::Add(inf) => args.extend(["/Add-Driver".to_owned(), format!("/Driver:{}", inf.display())]),
        Dism::Remove(inf) => args.extend(["/Remove-Driver".to_owned(), format!("/Driver:{inf}")]),
    }
    let output = super::process::execute(
        Exec {
            path: r"X:\Windows\System32\dism.exe".into(),
            args,
            env: Default::default(),
            cwd: r"X:\Windows\System32".into(),
            session: Session::System,
            stdin: None,
            paint: None,
        },
        None,
        Instant::now(),
        DISM_TIMEOUT,
        None,
    );
    let output = match output {
        Ok(output) => output,
        Err(error) => {
            writeln!(log, "{}", error.message)?;
            return Err(io::Error::other(format!("DISM {step}: {}", error.message)));
        }
    };
    log.write_all(&output.stdout)?;
    log.sync_all()?;
    if !output.stderr.is_empty() {
        fs::write(report.join(format!("{step}-stderr.txt")), output.stderr)?;
    }
    if output.stdout_truncated || output.stderr_truncated {
        return Err(io::Error::other("DISM output was truncated"));
    }
    Ok(output.exit_code)
}
