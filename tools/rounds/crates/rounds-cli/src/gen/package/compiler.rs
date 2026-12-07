use super::{OsStr, OsString, Path, fs, inspect, invalid, io, write};
use serde::Serialize;
use std::collections::BTreeSet;
use std::path::PathBuf;

pub(super) const NAK: &str = "osvgpu-shader-compiler.dll";
pub(super) const VKD3D: &str = "libvkd3d-shader-1.dll";
const GCC: &str = "libgcc_s_seh-1.dll";
const PTHREAD: &str = "libwinpthread-1.dll";
const SYSTEM: &[&str] = &[
    "kernel32.dll",
    "msvcrt.dll",
    "ntdll.dll",
    "userenv.dll",
    "ws2_32.dll",
    "bcryptprimitives.dll",
];

pub(super) fn required_exports(name: &str) -> &'static [&'static str] {
    match name {
        NAK => &[
            "osvgpu_compile_tessellation_pair",
            "osvgpu_compiler_compile",
            "osvgpu_compiler_free",
        ],
        VKD3D => &[
            "vkd3d_shader_compile",
            "vkd3d_shader_free_messages",
            "vkd3d_shader_free_shader_code",
            "vkd3d_shader_serialize_dxbc",
        ],
        _ => &[],
    }
}

pub(super) fn validate_report(
    report: &str,
    format: &str,
    name: &str,
    allowed: &[&str],
    wow64: bool,
) -> io::Result<BTreeSet<String>> {
    if !report.lines().any(|line| {
        line.split_once("file format ")
            .is_some_and(|(_, value)| value.trim() == format)
    }) {
        return Err(invalid(format!("{name}: expected {format} PE payload")));
    }
    let imports = report
        .lines()
        .filter_map(|line| {
            line.trim_start()
                .strip_prefix("DLL Name:")?
                .split_whitespace()
                .next()
                .map(str::to_owned)
        })
        .collect::<BTreeSet<_>>();
    for import in &imports {
        let lower = import.to_ascii_lowercase();
        let lower = lower.as_str();
        if !(allowed.contains(&lower)
            || SYSTEM.contains(&lower)
            || lower.starts_with("api-ms-win-")
            || wow64 && lower == "advapi32.dll")
        {
            return Err(invalid(format!("{name}: unpackaged import {import}")));
        }
    }
    let exports = table(report, "[Ordinal/Name Pointer] Table");
    let names = exports
        .lines()
        .filter_map(|line| {
            line.trim_start()
                .strip_prefix('[')?
                .split_once(']')?
                .1
                .split_whitespace()
                .last()
        })
        .collect::<BTreeSet<_>>();
    for export in required_exports(name) {
        if !names.contains(export) {
            return Err(invalid(format!("{name}: missing shader ABI export {export}")));
        }
    }
    if format == "pei-i386" && name == NAK {
        verify_x86_exports(report, exports)?;
    }
    Ok(imports)
}

fn table<'a>(report: &'a str, header: &str) -> &'a str {
    let rows = report.split_once(header).map_or("", |(_, rows)| rows);
    rows.split_once("\n\n").map_or(rows, |(table, _)| table)
}

fn ordinal_rows(table: &str) -> impl Iterator<Item = (u16, &str, &str)> {
    table.lines().filter_map(|line| {
        let (_, row) = line.trim_start().strip_prefix('[')?.split_once(']')?;
        let (ordinal, row) = row.trim_start().strip_prefix("+base[")?.split_once(']')?;
        let ordinal = ordinal.trim().parse().ok()?;
        let row = row.trim();
        let (rva, tail) = row.split_once(char::is_whitespace)?;
        Some((ordinal, rva, tail.trim()))
    })
}

fn verify_x86_exports(report: &str, names: &str) -> io::Result<()> {
    const DEFINITION: &str = include_str!("../../../../../../../windrivers2/src/compiler/compiler.def");
    let expected = DEFINITION
        .lines()
        .filter_map(|line| {
            let (name, ordinal) = line.split_once('@')?;
            Some((ordinal.parse::<u16>().ok()?, name.trim()))
        })
        .collect::<BTreeSet<_>>();
    let actual = ordinal_rows(names)
        .map(|(ordinal, _, name)| (ordinal, name))
        .collect::<BTreeSet<_>>();
    let addresses = ordinal_rows(table(report, "Export Address Table -- Ordinal Base"))
        .filter(|(_, rva, _)| u32::from_str_radix(rva, 16).is_ok_and(|rva| rva != 0))
        .map(|(ordinal, _, kind)| (ordinal, kind))
        .collect::<BTreeSet<_>>();
    if actual != expected || addresses != expected.iter().map(|(ordinal, _)| (*ordinal, "Export RVA")).collect() {
        return Err(invalid("unexpected x86 shader ABI export names or ordinals"));
    }
    Ok(())
}

#[derive(Serialize)]
struct Payload<'a> {
    source: &'a Path,
    sha256: String,
    imports: BTreeSet<String>,
    required_exports: &'static [&'static str],
}

fn collect_paths(root: &Path, paths: &mut Vec<PathBuf>) -> io::Result<()> {
    let entries = match fs::read_dir(root) {
        Ok(entries) => entries,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(()),
        Err(error) => return Err(error),
    };
    for entry in entries {
        let entry = entry?;
        if entry.file_type()?.is_dir() {
            collect_paths(&entry.path(), paths)?;
        } else if entry.path().is_file() {
            paths.push(entry.path());
        }
    }
    Ok(())
}

pub(super) fn stage(destination: &Path, mut options: &[OsString]) -> io::Result<()> {
    let mut objdump = None;
    let mut x86 = false;
    let mut notice = None;
    let mut standalone = None;
    while !options.is_empty() {
        options = match options {
            [flag, tool, tail @ ..] if flag == "--objdump" => {
                objdump = Some(tool.as_os_str());
                tail
            }
            [flag, arch, tail @ ..] if flag == "--arch" && (arch == "x86" || arch == "amd64") => {
                x86 = arch == "x86";
                tail
            }
            [flag, path, tail @ ..] if flag == "--mingw-notice" => {
                notice = Some(Path::new(path));
                tail
            }
            [flag, build, vkd3d, frontend, gcc, tail @ ..] if flag == "--standalone" && standalone.is_none() => {
                standalone = Some([build, vkd3d, frontend, gcc].map(fs::canonicalize));
                tail
            }
            _ => return Err(invalid("unexpected shader compiler staging arguments")),
        };
    }
    let (format, objdump_default, gcc_tool, gcc_runtime, mingw_notice) = if x86 {
        if standalone.is_none() {
            return Err(invalid("x86 staging requires --standalone"));
        }
        let notice = notice
            .filter(|p| p.is_file())
            .ok_or_else(|| invalid("x86 staging requires the matching MinGW-w64 copyright notice"))?;
        (
            "pei-i386",
            "i686-w64-mingw32-objdump",
            "i686-w64-mingw32-gcc-posix",
            "libgcc_s_dw2-1.dll",
            notice,
        )
    } else {
        (
            "pei-x86-64",
            "x86_64-w64-mingw32-objdump",
            "x86_64-w64-mingw32-gcc-posix",
            GCC,
            Path::new("/usr/share/doc/mingw-w64-x86-64-dev/copyright"),
        )
    };
    let objdump = objdump.unwrap_or(OsStr::new(objdump_default));
    let (mesa, vkd3d, sources) = if let Some([build, vkd3d, frontend, gcc]) = standalone {
        let build = build?;
        let pthread = inspect(
            OsStr::new(gcc_tool),
            &[OsStr::new("-print-file-name=libwinpthread-1.dll")],
        )?;
        (
            build.join("mesa-source"),
            vkd3d?,
            [
                build.join("mesa-nak-windows/src/nouveau/compiler").join(NAK),
                frontend?,
                gcc?,
                fs::canonicalize(pthread.trim())?,
            ],
        )
    } else {
        let compiler = Path::new("build/mesa-nak-windows/src/nouveau/compiler");
        let vkd3d = Path::new("build/vkd3d-windows/.libs");
        (
            PathBuf::from("../vendor/windrivers2-mesa"),
            PathBuf::from("../vendor/windrivers2-vkd3d"),
            [
                compiler.join(NAK),
                vkd3d.join(VKD3D),
                vkd3d.join(GCC),
                compiler.join(PTHREAD),
            ],
        )
    };
    let names = [NAK, VKD3D, gcc_runtime, PTHREAD];
    let mut payload = Vec::new();
    let cwd = std::env::current_dir()?;
    for (name, path) in names.into_iter().zip(&sources) {
        let report = inspect(objdump, &[OsStr::new("-p"), path.as_os_str()])?;
        let imports = validate_report(&report, format, name, &names, false)?;
        let bytes = fs::read(path)?;
        payload.push((
            name,
            Payload {
                source: path.strip_prefix(&cwd).unwrap_or(path),
                sha256: rounds_core::sha256(bytes.as_slice())?,
                imports,
                required_exports: required_exports(name),
            },
            bytes,
        ));
    }
    let mut notices = ["COPYING", "LICENSE", "AUTHORS"].map(|name| vkd3d.join(name)).to_vec();
    notices.push(mesa.join("docs/license.rst"));
    let mut mesa_notices = Vec::new();
    collect_paths(&mesa.join("licenses"), &mut mesa_notices)?;
    mesa_notices.sort();
    notices.extend(mesa_notices);
    notices.push(PathBuf::from("/usr/share/doc/gcc-mingw-w64-base/copyright"));
    notices.push(mingw_notice.to_owned());
    let mut notice_text = String::from(
        "OSVGPU shader compiler dependency notices\nMesa NAK/NIR is built into osvgpu-shader-compiler.dll. The bridge dynamically links to libvkd3d-shader-1.dll.\nSource/build instructions and local patches are in windrivers2/tools.\n",
    );
    for path in notices.into_iter().filter(|path| path.is_file()) {
        notice_text.push_str(&format!(
            "\n\n--- {} ---\n",
            path.file_name().unwrap_or_default().to_string_lossy()
        ));
        notice_text.push_str(&fs::read_to_string(path)?);
    }
    // Serialize the file entries in legacy payload order.
    use serde::ser::SerializeMap;
    struct Files<'a>(&'a [(&'static str, Payload<'a>, Vec<u8>)]);
    impl Serialize for Files<'_> {
        fn serialize<S: serde::Serializer>(&self, serializer: S) -> Result<S::Ok, S::Error> {
            let mut map = serializer.serialize_map(Some(self.0.len()))?;
            for (name, data, _) in self.0 {
                map.serialize_entry(name, data)?;
            }
            map.end()
        }
    }
    #[derive(Serialize)]
    struct Manifest<'a> {
        scope: &'static str,
        files: Files<'a>,
    }
    let mut manifest = serde_json::to_vec_pretty(&Manifest {
        scope: "Unsigned compiler source payload; signing changes package hashes",
        files: Files(&payload),
    })?;
    manifest.push(b'\n');
    fs::create_dir_all(destination)?;
    for (name, _, bytes) in payload {
        write(&destination.join(name), &bytes, false).map_err(io::Error::other)?;
    }
    write(
        &destination.join("osvgpu-compiler-notices.txt"),
        notice_text.as_bytes(),
        false,
    )
    .map_err(io::Error::other)?;
    write(&destination.join("compiler-source-manifest.json"), &manifest, false).map_err(io::Error::other)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn captured_staging_payload_checks_closure_and_required_exports() {
        let report = include_str!("../../../../../tests/fixtures/wddm-package/compiler.objdump");
        let allowed = [NAK, VKD3D, GCC, PTHREAD];
        assert!(validate_report(report, "pei-x86-64", NAK, &allowed, false).is_ok());
        let missing_import = report.replace("DLL Name: libvkd3d-shader-1.dll", "DLL Name: missing.dll");
        let error = validate_report(&missing_import, "pei-x86-64", NAK, &allowed, false).unwrap_err();
        assert!(error.to_string().contains("unpackaged import missing.dll"));
        let missing_export = report.replace("osvgpu_compiler_free", "renamed");
        let error = validate_report(&missing_export, "pei-x86-64", NAK, &allowed, false).unwrap_err();
        assert!(
            error
                .to_string()
                .contains("missing shader ABI export osvgpu_compiler_free")
        );
    }
}
