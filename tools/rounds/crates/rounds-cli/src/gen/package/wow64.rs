use super::{OsStr, Path, compiler, fs, inspect, invalid, io, media, run_command, verify_version};
use rounds_core::build::{DriverExports, check_driver_exports};
use std::collections::BTreeSet;

const INF: &str = "osvgpu-wddm.inf";
const CAT: &str = "osvgpu-wddm.cat";
const UMD: &str = "osvgpu-wddm-umd.dll";
const NAMES: [(&str, &str); 6] = [
    (UMD, "osvgpu-wddm-umd32.dll"),
    (compiler::NAK, "osvgpu-shader-compil32.dll"),
    (compiler::VKD3D, "libvkd3d-x86-1.dll"),
    ("libgcc_s_dw2-1.dll", "libgcc_s_dw2-1.dll"),
    ("libwinpthread-1.dll", "libwinpthread32.dll"),
    ("osvgpu-compiler-notices.txt", "osvgpu-compiler-notices-x86.txt"),
];
const HELPERS: [&str; 3] = [
    "osvgpu-graphics-clear-test.exe",
    "osvgpu-d3d10-clear-test.exe",
    "osvgpu-d3d10-present-test.exe",
];

fn draft_inf(source: &str) -> io::Result<String> {
    let files = NAMES.map(|(_, target)| target).join("\n");
    let sources = NAMES.map(|(_, target)| format!("{target}=1,wow64")).join("\n");
    let mut inf = source.to_owned();
    for (before, after) in [
        (
            "OsVgpuUmd.Files=13\n",
            "OsVgpuUmd.Files=13\nOsVgpuWow.Files=13,wow64\n".to_owned(),
        ),
        ("[Manufacturer]", format!("{sources}\n\n[Manufacturer]")),
        (
            "CopyFiles=OsVgpu.Files,OsVgpuUmd.Files",
            "CopyFiles=OsVgpu.Files,OsVgpuUmd.Files,OsVgpuWow.Files".to_owned(),
        ),
        ("\nDelReg=OsVgpu.ObsoleteSoftware\n", "\n".to_owned()),
    ] {
        if inf.matches(before).count() != 1 {
            return Err(invalid(format!("unsupported stock INF layout: {before:?}")));
        }
        inf = inf.replacen(before, &after, 1);
    }
    let (registry, tail) = inf
        .split_once("; This package provides an amd64 UMD only.")
        .ok_or_else(|| invalid("unsupported stock INF registry section"))?;
    let (_, strings) = tail
        .split_once("[Strings]")
        .ok_or_else(|| invalid("missing INF strings"))?;
    let name = format!(r#""%13%\wow64\{}""#, NAMES[0].1);
    let registration = [name.as_str(); 4].join(",");
    Ok(format!(
        "{}\nHKR,,UserModeDriverNameWoW,%REG_MULTI_SZ%,{registration}\n\n[OsVgpuWow.Files]\n{files}\n\n[Strings]{strings}",
        registry.trim_end()
    ))
}

fn rebind(data: &mut [u8], old: &str, new: &str, wide: bool) -> io::Result<()> {
    let encode = |name: &str| {
        if wide {
            name.encode_utf16()
                .chain([0])
                .flat_map(u16::to_le_bytes)
                .collect::<Vec<_>>()
        } else {
            name.bytes().chain([0]).collect()
        }
    };
    let old_name = encode(old);
    let mut new_name = encode(new);
    if new_name.len() > old_name.len() {
        return Err(invalid(format!("cannot bind {old} to {new}")));
    }
    new_name.resize(old_name.len(), 0);
    let mut replaced = false;
    let mut offset = 0;
    while let Some(index) = data[offset..]
        .windows(old_name.len())
        .position(|entry| entry == old_name)
    {
        let start = offset + index;
        offset = start + old_name.len();
        data[start..offset].copy_from_slice(&new_name);
        replaced = true;
    }
    if !replaced {
        return Err(invalid(format!("cannot bind {old} to {new}")));
    }
    Ok(())
}

fn objdump(tool: &OsStr, path: &Path) -> io::Result<String> {
    inspect(tool, &[OsStr::new("-p"), path.as_os_str()])
}

fn umd(path: &Path, kind: DriverExports) -> io::Result<()> {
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
    let report = inspect(
        tool.as_os_str(),
        &[
            OsStr::new("--coff-exports"),
            OsStr::new("--file-headers"),
            path.as_os_str(),
        ],
    )?;
    check_driver_exports(path, kind, &report)
}

fn check_native_imports(report: &str, name: &str, package_dlls: &[&str]) -> io::Result<()> {
    let mut allowed = package_dlls.to_vec();
    if name == "osvgpu-vulkan-icd.dll" {
        // This ICD uses Windows' DXGI and window-system DLLs. Keep that
        // exception local to the ICD so missing compiler dependencies fail.
        allowed.extend(["dxgi.dll", "gdi32.dll", "user32.dll"]);
    }
    compiler::validate_report(report, "pei-x86-64", name, &allowed, true)?;
    Ok(())
}

pub(super) fn prepare(
    native: &Path,
    x86: &Path,
    destination: &Path,
    objdump_tool: &OsStr,
    windres: &OsStr,
    catgen: &Path,
    notice: &Path,
) -> io::Result<()> {
    let destination = std::path::absolute(destination)?;
    super::check_destination(&destination)?;
    let inf = native.join(INF);
    // draft_inf rejects an INF without the stock sections it rewrites.
    let stock_inf = fs::read_to_string(&inf)?;
    let notice = fs::read(notice)?;
    if notice.iter().all(u8::is_ascii_whitespace) {
        return Err(invalid("expected the matching x86 MinGW-w64 copyright notice"));
    }
    let mut members = media::required(&inf)?;
    members.remove(INF);
    members.remove(CAT);
    let native_dlls = members
        .iter()
        .filter(|name| name.ends_with(".dll"))
        .map(String::as_str)
        .collect::<Vec<_>>();
    for name in &native_dlls {
        let report = objdump(objdump_tool, &native.join(name))?;
        check_native_imports(&report, name, &native_dlls)?;
    }
    umd(&native.join(UMD), DriverExports::Umd)?;
    umd(&x86.join(UMD), DriverExports::Wow64Umd)?;
    let parent = destination
        .parent()
        .ok_or_else(|| invalid("draft needs a destination directory"))?;
    let scratch = super::Scratch::new(parent, ".wddm-wow64")?;
    let draft = scratch.0.join("draft");
    fs::create_dir(&draft)?;
    let wow = draft.join("wow64");
    fs::create_dir(&wow)?;
    members.extend(HELPERS.map(str::to_owned));
    for name in &members {
        fs::copy(native.join(name), draft.join(name))?;
    }
    let old_dlls = NAMES
        .iter()
        .map(|(old, _)| *old)
        .filter(|name| name.ends_with(".dll"))
        .collect::<Vec<_>>();
    let new_dlls = NAMES
        .iter()
        .map(|(_, new)| *new)
        .filter(|name| name.ends_with(".dll"))
        .collect::<Vec<_>>();
    for (name, target) in NAMES {
        let source = x86.join(name);
        let target = wow.join(target);
        let mut bytes = fs::read(&source)?;
        if name.ends_with(".dll") {
            let report = objdump(objdump_tool, &source)?;
            if !report
                .lines()
                .any(|line| line.trim() == "Entry 4 00000000 00000000 Security Directory")
            {
                return Err(invalid(format!("{name}: expected unsigned x86 input")));
            }
            let imports = compiler::validate_report(&report, "pei-i386", name, &old_dlls, true)?;
            let mut expected = BTreeSet::new();
            for import in imports {
                let renamed = NAMES
                    .iter()
                    .find(|(old, _)| import.eq_ignore_ascii_case(old))
                    .map_or(import.as_str(), |(_, new)| *new);
                if !renamed.eq_ignore_ascii_case(&import) {
                    rebind(&mut bytes, &import, renamed, false)?;
                }
                expected.insert(renamed.to_ascii_lowercase());
            }
            if name == UMD {
                rebind(&mut bytes, compiler::NAK, NAMES[1].1, true)?;
            }
            fs::write(&target, bytes)?;
            let report = objdump(objdump_tool, &target)?;
            let actual = compiler::validate_report(&report, "pei-i386", name, &new_dlls, true)?;
            if actual
                .iter()
                .map(|name| name.to_ascii_lowercase())
                .collect::<BTreeSet<_>>()
                != expected
            {
                return Err(invalid(format!("{name}: rebinding changed unexpected imports")));
            }
        } else {
            bytes.extend_from_slice(b"\n--- x86 MinGW-w64 copyright ---\n");
            bytes.extend_from_slice(&notice);
            fs::write(&target, bytes)?;
        }
    }
    umd(&wow.join(NAMES[0].1), DriverExports::Wow64Umd)?;
    let inf = draft.join(INF);
    fs::write(&inf, draft_inf(&stock_inf)?)?;
    verify_version(windres, &inf, &draft.join("osvgpu-wddm.sys"))?;
    let mut members = media::required(&inf)?;
    members.remove(CAT);
    members.extend(HELPERS.map(str::to_owned));
    let args = [
        "-o",
        "osvgpu-wddm.cat.unsigned",
        "-h",
        r"PCI\VEN_10DE&DEV_26B1&SUBSYS_170E10DE",
        "-O",
        "_v100_X64_24H2",
        "-A",
        "2:10.0",
    ]
    .into_iter()
    .map(OsStr::new)
    .chain(members.iter().map(OsStr::new))
    .collect::<Vec<_>>();
    run_command(std::path::absolute(catgen)?.as_os_str(), &args, Some(&draft))?;
    super::publish(&draft, &destination)
}

#[cfg(test)]
mod tests {
    use super::*;

    const STOCK_INF: &str = include_str!("../../../../../../../windrivers2/src/kmd/osvgpu-wddm.inf");

    #[test]
    fn draft_inf_matches_legacy_and_requires_stock_sections() {
        assert_eq!(
            draft_inf(STOCK_INF).unwrap(),
            include_str!("../../../../../tests/fixtures/wddm-package/wow64.inf")
        );
        assert!(draft_inf(&STOCK_INF.replace("DelReg=", "Unexpected=")).is_err());
    }

    #[test]
    fn native_icd_can_import_windows_graphics_libraries() {
        let report = "file format pei-x86-64\nDLL Name: dxgi.dll\nDLL Name: GDI32.dll\nDLL Name: USER32.dll\n";
        assert!(check_native_imports(report, "osvgpu-vulkan-icd.dll", &[]).is_ok());
        assert!(check_native_imports(report, "osvgpu-wddm-umd.dll", &[]).is_err());
    }

    #[test]
    fn rebinding_preserves_the_original_string_storage() {
        let mut bytes = *b"pre\0original.dll\0post\0";
        rebind(&mut bytes, "original.dll", "new.dll", false).unwrap();
        assert_eq!(&bytes, b"pre\0new.dll\0\0\0\0\0\0post\0");
        assert!(rebind(&mut bytes, "missing", "new", false).is_err());
    }
}
