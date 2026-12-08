use rounds_core::build::{DriverExports, check_driver_exports, check_miniport_sections};
use rounds_core::r#gen::{read_vulkan_icd_argv, write};
use rounds_core::windows_version::{ResourceKind, check_version, inf_file_version, resource_script, stage_inf};
use std::ffi::{OsStr, OsString};
use std::fs;
use std::io;
use std::path::Path;
use std::process::Command;

mod compiler;
mod media;
#[cfg(target_os = "linux")]
mod release;
#[cfg(target_os = "linux")]
mod tutorial07;
#[cfg(target_os = "linux")]
mod wow64;

pub(super) fn run(args: &[OsString]) -> Option<u8> {
    let (operation, rest) = args.split_first()?;
    let result = match (operation.to_str()?, rest) {
        ("windows-version", [kind, inf, output, driver_ver @ ..]) => {
            version(kind, Path::new(inf), Path::new(output), driver_ver)
        }
        ("check-wddm-version", [windres, inf, sys]) => verify_version(windres, Path::new(inf), Path::new(sys)),
        #[cfg(target_os = "linux")]
        ("package-wddm-wow64", [native, x86, destination, objdump, windres, catgen, notice]) => wow64::prepare(
            Path::new(native),
            Path::new(x86),
            Path::new(destination),
            objdump,
            windres,
            Path::new(catgen),
            Path::new(notice),
        ),
        #[cfg(target_os = "linux")]
        ("package-wddm-release", options) => release::package(options),
        ("check-miniport-sections", [sys]) => fs::read(sys).and_then(|image| check_miniport_sections(&image)),
        ("check-umd-exports", [dll]) => verify_exports(Path::new(dll), DriverExports::Umd),
        ("check-umd-exports", [flag, dll]) if flag == "--wow64" => {
            verify_exports(Path::new(dll), DriverExports::Wow64Umd)
        }
        ("check-umd-exports", [flag, dll]) if flag == "--icd" => verify_exports(Path::new(dll), DriverExports::Icd),
        #[cfg(target_os = "linux")]
        ("build-tutorial07-paired-capture", options) => tutorial07::build(options),
        ("check-wddm-media", [inf]) => media::check(Path::new(inf)),
        ("verify-vulkan-argv", [receipt]) => fs::read(receipt).and_then(|bytes| {
            read_vulkan_icd_argv(&bytes).map_err(io::Error::other)?;
            Ok(())
        }),
        ("stage-shader-compiler", [destination, options @ ..]) => compiler::stage(Path::new(destination), options),
        _ => return None,
    };
    Some(match result {
        Ok(()) => 0,
        Err(error) => {
            eprintln!("rounds osvgpu-gen {}: {error}", operation.to_string_lossy());
            1
        }
    })
}

fn version(kind: &OsStr, inf: &Path, output: &Path, driver_ver: &[OsString]) -> io::Result<()> {
    let inf = fs::read_to_string(inf)?;
    let bytes = match (kind.to_str(), driver_ver) {
        (Some("inf"), []) => stage_inf(&inf, None).map_err(invalid)?,
        (Some("inf"), [value]) => stage_inf(
            &inf,
            Some(value.to_str().ok_or_else(|| invalid("DriverVer is not UTF-8"))?),
        )
        .map_err(invalid)?,
        (Some(kind @ ("kmd" | "umd" | "wgl")), []) => {
            let kind = match kind {
                "kmd" => ResourceKind::Kmd,
                "umd" => ResourceKind::Umd,
                _ => ResourceKind::Wgl,
            };
            resource_script(kind, inf_file_version(&inf).map_err(invalid)?)
        }
        _ => return Err(invalid("unexpected version resource arguments")),
    };
    if fs::read(output).is_ok_and(|existing| existing == bytes.as_bytes()) {
        return Ok(());
    }
    write(output, bytes.as_bytes(), true).map_err(io::Error::other)
}

fn verify_exports(path: &Path, kind: DriverExports) -> io::Result<()> {
    let search = std::env::var_os("PATH").unwrap_or_default();
    let tool = [
        "llvm-readobj",
        "llvm-readobj-22",
        "llvm-readobj-21",
        "llvm-readobj-20",
        "llvm-readobj-19",
    ]
    .into_iter()
    .find_map(|name| {
        std::env::split_paths(&search)
            .map(|dir| dir.join(name))
            .find(|path| path.is_file())
    })
    .ok_or_else(|| invalid("llvm-readobj is required to verify driver exports"))?;
    let mut args = vec![OsStr::new("--coff-exports")];
    if kind == DriverExports::Wow64Umd {
        args.push(OsStr::new("--file-headers"));
    }
    args.push(path.as_os_str());
    let report = inspect(tool.as_os_str(), &args)?;
    check_driver_exports(path, kind, &report)
}

fn verify_version(windres: &OsStr, inf: &Path, sys: &Path) -> io::Result<()> {
    let args = ["-J", "coff", "-O", "rc", "-i"].map(OsStr::new);
    let rc = inspect(windres, &[args.as_slice(), &[sys.as_os_str()]].concat())?;
    check_version(&fs::read_to_string(inf)?, &rc).map_err(invalid)?;
    Ok(())
}

fn inspect(program: &OsStr, args: &[&OsStr]) -> io::Result<String> {
    run_command(program, args, None)
}

fn run_command(program: &OsStr, args: &[&OsStr], cwd: Option<&Path>) -> io::Result<String> {
    timed_command(program, args, cwd, "60s")
}

fn timed_command(program: &OsStr, args: &[&OsStr], cwd: Option<&Path>, duration: &str) -> io::Result<String> {
    let mut command = Command::new("timeout");
    command.args(["-k", "5s", duration]).arg(program).args(args);
    if let Some(cwd) = cwd {
        command.current_dir(cwd);
    }
    let output = command.output()?;
    if !output.status.success() {
        return Err(io::Error::other(format!(
            "{} exited with {}: {}",
            program.to_string_lossy(),
            output.status,
            String::from_utf8_lossy(&output.stderr).trim(),
        )));
    }
    String::from_utf8(output.stdout).map_err(invalid)
}

/// Reads a driver source file from the windrivers2 tree that runs this command.
/// The tool is built from tools/ alone, so driver files cannot be embedded.
fn driver_source(relative: &str) -> io::Result<String> {
    let cwd = std::env::current_dir()?;
    for dir in cwd.ancestors() {
        for candidate in [dir.join(relative), dir.join("windrivers2").join(relative)] {
            if candidate.is_file() {
                return fs::read_to_string(candidate);
            }
        }
    }
    Err(invalid(format!(
        "{relative} not found in a windrivers2 tree above {}",
        cwd.display()
    )))
}

fn invalid(error: impl Into<Box<dyn std::error::Error + Send + Sync>>) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, error)
}

#[cfg(target_os = "linux")]
struct Scratch(std::path::PathBuf);

#[cfg(target_os = "linux")]
impl Scratch {
    fn new(parent: &Path, prefix: &str) -> io::Result<Self> {
        use std::os::unix::fs::DirBuilderExt;
        let path = parent.join(format!("{prefix}-{}", std::process::id()));
        fs::DirBuilder::new().mode(0o700).create(&path)?;
        Ok(Self(path))
    }
}

#[cfg(target_os = "linux")]
impl Drop for Scratch {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.0);
    }
}

#[cfg(target_os = "linux")]
fn check_destination(destination: &Path) -> io::Result<()> {
    match destination.symlink_metadata() {
        Ok(_) => Err(io::Error::new(
            io::ErrorKind::AlreadyExists,
            destination.display().to_string(),
        )),
        Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(()),
        Err(error) => Err(error),
    }
}

#[cfg(target_os = "linux")]
fn publish(source: &Path, destination: &Path) -> io::Result<()> {
    run_command(
        OsStr::new("mv"),
        &[
            OsStr::new("-nT"),
            OsStr::new("--no-copy"),
            source.as_os_str(),
            destination.as_os_str(),
        ],
        None,
    )?;
    if source.exists() {
        return Err(io::Error::new(
            io::ErrorKind::AlreadyExists,
            destination.display().to_string(),
        ));
    }
    Ok(())
}
