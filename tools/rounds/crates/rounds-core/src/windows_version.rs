//! INF and VERSIONINFO transformations shared by packaging and verification.

use std::fmt;

const SINGLE: &str = "INF must declare exactly one four-component DriverVer";
const RANGE: &str = "Windows version components must fit unsigned 16-bit fields";

#[derive(Clone, Copy, Debug, Eq, Ord, PartialEq, PartialOrd)]
pub struct FileVersion([u16; 4]);

impl fmt::Display for FileVersion {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let [a, b, c, d] = self.0;
        write!(f, "{a}.{b}.{c}.{d}")
    }
}

/// The version token reported by pnputil, without the INF DriverVer date.
pub fn driver_version_token(driver_ver: &str) -> &str {
    driver_ver
        .split_once(',')
        .map_or(driver_ver, |(_, version)| version)
        .trim()
}

fn horizontal(c: char) -> bool {
    matches!(c, ' ' | '\t')
}

fn digits(text: &str) -> bool {
    !text.is_empty() && text.bytes().all(|byte| byte.is_ascii_digit())
}

fn decimal_fields(text: &str, separator: char) -> Option<[&str; 4]> {
    let mut parts = text.split(separator);
    let fields = [parts.next()?, parts.next()?, parts.next()?, parts.next()?];
    let fields = if separator == ',' {
        [
            fields[0],
            fields[1].trim_start_matches(horizontal),
            fields[2].trim_start_matches(horizontal),
            fields[3].trim_start_matches(horizontal),
        ]
    } else {
        fields
    };
    (parts.next().is_none() && fields.iter().all(|field| digits(field))).then_some(fields)
}

fn parse_fields(fields: [&str; 4]) -> Result<FileVersion, &'static str> {
    let [a, b, c, d] = fields.map(|field| field.parse::<u16>().map_err(|_| RANGE));
    Ok(FileVersion([a?, b?, c?, d?]))
}

fn driver_ver_line(text: &str) -> Option<(usize, usize, [&str; 4])> {
    let mut offset = 0;
    let mut result = None;
    for raw in text.split_inclusive('\n') {
        let line = raw.strip_suffix('\n').unwrap_or(raw);
        let line = line.strip_suffix('\r').unwrap_or(line);
        if let Some((name, value)) = line.split_once('=')
            && name.trim_matches(horizontal).eq_ignore_ascii_case("DriverVer")
        {
            let value = value.trim_start_matches(horizontal);
            if let Some((date, version)) = value.split_once(',')
                && !date.is_empty()
                && !date.contains('\r')
                && let Some(fields) = decimal_fields(version.trim_matches(horizontal), '.')
            {
                if result.is_some() {
                    return None;
                }
                result = Some((offset + line.len() - value.len(), offset + line.len(), fields));
            }
        }
        offset += raw.len();
    }
    result
}

pub fn inf_file_version(inf: &str) -> Result<FileVersion, &'static str> {
    parse_fields(driver_ver_line(inf).ok_or(SINGLE)?.2)
}

/// Stage the INF byte-for-byte, apart from the optional DriverVer replacement.
pub fn stage_inf(inf: &str, driver_ver: Option<&str>) -> Result<String, &'static str> {
    let (start, end, fields) = driver_ver_line(inf).ok_or(SINGLE)?;
    parse_fields(fields)?;
    let Some(driver_ver) = driver_ver else {
        return Ok(inf.to_owned());
    };
    let (date, version) = driver_ver.split_once(',').ok_or("expected DriverVer as date,a.b.c.d")?;
    let lengths: Vec<_> = date.split('/').filter(|field| digits(field)).map(str::len).collect();
    if !matches!(lengths.as_slice(), [1 | 2, 1 | 2, 4]) || date.split('/').count() != 3 {
        return Err("expected DriverVer as date,a.b.c.d");
    }
    parse_fields(decimal_fields(version, '.').ok_or("expected DriverVer as date,a.b.c.d")?)?;
    Ok(format!("{}{driver_ver}{}", &inf[..start], &inf[end..]))
}

#[derive(Clone, Copy)]
pub enum ResourceKind {
    Kmd,
    Umd,
    Wgl,
}

pub fn resource_script(kind: ResourceKind, version: FileVersion) -> String {
    let (name, description, file_type, subtype) = match kind {
        ResourceKind::Kmd => (
            "osvgpu-wddm.sys",
            "OSVGPU experimental WDDM miniport",
            "VFT_DRV",
            "VFT2_DRV_DISPLAY",
        ),
        ResourceKind::Umd => (
            "osvgpu-wddm-umd.dll",
            "OSVGPU experimental Direct3D UMD",
            "VFT_DLL",
            "VFT2_UNKNOWN",
        ),
        ResourceKind::Wgl => (
            "osvgpu-gl-icd.dll",
            "OSVGPU experimental OpenGL ICD",
            "VFT_DLL",
            "VFT2_UNKNOWN",
        ),
    };
    let [a, b, c, d] = version.0;
    include_str!("windows_version.rc.in")
        .replace("@FILE_NUM@", &format!("{a},{b},{c},{d}"))
        .replace("@PRODUCT_NUM@", &format!("0,1,0,{d}"))
        .replace("@FILE@", &version.to_string())
        .replace("@PRODUCT@", &format!("0.1.0.{d}"))
        .replace("@NAME@", name)
        .replace("@DESC@", description)
        .replace("@TYPE@", file_type)
        .replace("@SUBTYPE@", subtype)
}

/// Validate the RC text emitted by `windres -J coff -O rc -i <miniport>`.
/// The build runtime owns invoking windres, its deadline, and process cleanup.
pub fn check_version(inf: &str, resource: &str) -> Result<FileVersion, String> {
    let expected = inf_file_version(inf.strip_prefix('\u{feff}').unwrap_or(inf))?;
    let mut found = false;
    for line in resource.lines() {
        let Some(fields) = line
            .trim_matches(horizontal)
            .strip_prefix("FILEVERSION")
            .filter(|value| value.starts_with(horizontal))
            .and_then(|value| decimal_fields(value.trim_start_matches(horizontal), ','))
        else {
            continue;
        };
        found = true;
        if parse_fields(fields) != Ok(expected) {
            return Err(format!(
                "INF DriverVer {expected} differs from SYS FILEVERSION {}",
                fields.join(".")
            ));
        }
    }
    if !found {
        return Err("miniport has no fixed VERSIONINFO file version".to_owned());
    }
    Ok(expected)
}
