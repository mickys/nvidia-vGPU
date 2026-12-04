use std::collections::BTreeSet;
use std::io;
use std::path::Path;
use std::sync::LazyLock;

use regex::Regex;

use crate::state::invalid;

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum DriverExports {
    Umd,
    Wow64Umd,
    Icd,
}

impl DriverExports {
    fn required(self) -> (&'static str, &'static [&'static str]) {
        match self {
            Self::Umd => (
                "UMD",
                &["OpenAdapter", "OpenAdapter10", "OpenAdapter10_2", "OpenAdapter12"],
            ),
            Self::Wow64Umd => (
                "WoW64 UMD",
                &[
                    "OpenAdapter",
                    "OpenAdapter10",
                    "OpenAdapter10_2",
                    "OsvgpuWow64DrawReceipt",
                ],
            ),
            Self::Icd => (
                "ICD",
                &[
                    "DrvCopyContext",
                    "DrvCreateContext",
                    "DrvCreateLayerContext",
                    "DrvDeleteContext",
                    "DrvDescribeLayerPlane",
                    "DrvDescribePixelFormat",
                    "DrvGetLayerPaletteEntries",
                    "DrvGetProcAddress",
                    "DrvRealizeLayerPalette",
                    "DrvReleaseContext",
                    "DrvSetCallbackProcs",
                    "DrvSetContext",
                    "DrvSetLayerPaletteEntries",
                    "DrvSetPixelFormat",
                    "DrvShareLists",
                    "DrvSwapBuffers",
                    "DrvSwapLayerBuffers",
                    "DrvValidateVersion",
                ],
            ),
        }
    }
}

/// Check the output of llvm-readobj --coff-exports, with --file-headers for WoW64.
pub fn check_driver_exports(path: &Path, kind: DriverExports, report: &str) -> io::Result<()> {
    static EXPORT: LazyLock<Regex> = LazyLock::new(|| Regex::new(r"(?m)^\s*Name: (\S+)\s*$").unwrap());
    static I386: LazyLock<Regex> = LazyLock::new(|| Regex::new(r"(?m)^\s*Machine: IMAGE_FILE_MACHINE_I386 ").unwrap());
    static PE32: LazyLock<Regex> = LazyLock::new(|| Regex::new(r"(?m)^\s*Magic: 0x10B$").unwrap());

    if kind == DriverExports::Icd && !report.lines().any(|line| line == "Arch: x86_64") {
        return Err(invalid(format!("Expected an amd64 ICD: {}", path.display())));
    }
    if kind == DriverExports::Wow64Umd
        && (!I386.is_match(report) || !PE32.is_match(report) || !report.contains("IMAGE_FILE_DLL"))
    {
        return Err(invalid(format!("Expected an x86 PE32 DLL: {}", path.display())));
    }

    let names: BTreeSet<_> = EXPORT
        .captures_iter(report)
        .map(|capture| capture.extract::<1>().1[0])
        .collect();
    let (label, required) = kind.required();
    let missing: Vec<_> = required.iter().copied().filter(|name| !names.contains(name)).collect();
    if !missing.is_empty() {
        return Err(invalid(format!("Missing {label} exports: {}", missing.join(", "))));
    }
    if kind == DriverExports::Wow64Umd {
        let unexpected: Vec<_> = names
            .into_iter()
            .filter(|name| name.contains('@') || *name == "OpenAdapter12")
            .collect();
        if !unexpected.is_empty() {
            return Err(invalid(format!(
                "Unexpected WoW64 UMD exports: {}",
                unexpected.join(", ")
            )));
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde::Deserialize;

    #[derive(Deserialize)]
    struct Case {
        case: String,
        kind: String,
        report: String,
        error: Option<String>,
    }

    #[test]
    fn replays_legacy_export_checker() {
        let cases: Vec<Case> =
            serde_json::from_str(include_str!("../../../../tests/fixtures/build/driver-exports.json")).unwrap();
        for case in cases {
            let kind = match case.kind.as_str() {
                "UMD" => DriverExports::Umd,
                "WoW64 UMD" => DriverExports::Wow64Umd,
                "ICD" => DriverExports::Icd,
                _ => panic!("unknown driver fixture kind {}", case.kind),
            };
            let error = check_driver_exports(Path::new("driver.dll"), kind, &case.report)
                .err()
                .map(|error| error.to_string());
            assert_eq!(error, case.error, "{}", case.case);
        }
    }
}
