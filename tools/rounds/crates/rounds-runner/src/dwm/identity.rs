use rounds_core::collectors::{
    ci_bookmark::filetime_utc,
    dwm_soak::managed::{FileTime, Timed},
};
use serde_json::Value;
use std::{io, ops::RangeInclusive};

pub const UMD: &str = "osvgpu-wddm-umd.dll";

pub fn boot_utc(boot: FileTime, now: FileTime) -> io::Result<String> {
    filetime_utc(boot)
        .filter(|_| boot <= now)
        .ok_or_else(|| io::Error::other("invalid DWM boot start"))
}

pub fn installed_driver<'a>(inventory: &'a Value, instance: &str) -> io::Result<(&'a str, &'a str, u32)> {
    let (observed, device) = inventory["adapters"]
        .as_array()
        .into_iter()
        .flatten()
        .filter_map(|device| Some((device["instance_id"].as_str()?, device)))
        .find(|(id, _)| id.eq_ignore_ascii_case(instance))
        .ok_or_else(|| io::Error::other("bound display device is absent"))?;
    let version = device["driver_version"]
        .as_str()
        .filter(|version| !version.is_empty())
        .ok_or_else(|| io::Error::other("bound display device has no driver version"))?;
    let code = device["problem_code"]
        .as_u64()
        .and_then(|code| u32::try_from(code).ok())
        .ok_or_else(|| io::Error::other("bound display device has no problem code"))?;
    Ok((observed, version, code))
}

fn basename(path: &str) -> &str {
    path.rsplit('\\').next().unwrap_or_default()
}

fn birth_micros(birth: FileTime) -> FileTime {
    birth / 10 * 10
}

pub fn dwm_birth(image: &str, birth: FileTime, exit: FileTime) -> io::Result<FileTime> {
    if !basename(image).eq_ignore_ascii_case("dwm.exe") {
        return Err(io::Error::other("DWM process was replaced during enumeration"));
    }
    if exit != 0 {
        return Err(io::Error::other("DWM exited during enumeration"));
    }
    Ok(birth_micros(birth))
}

pub fn verify_module_birth(actual: FileTime, expected: FileTime) -> io::Result<()> {
    if birth_micros(actual) != expected {
        return Err(io::Error::other("DWM process was replaced before module enumeration"));
    }
    Ok(())
}

pub fn verify_module_live(wait_status: u32) -> io::Result<()> {
    if wait_status != 258 {
        return Err(io::Error::other("DWM exited during module enumeration"));
    }
    Ok(())
}

pub fn is_umd(path: &str) -> io::Result<bool> {
    if path.is_empty() {
        return Err(io::Error::other("DWM module path is unavailable"));
    }
    Ok(basename(path).eq_ignore_ascii_case(UMD))
}

pub fn live_report(path: String, utc: FileTime, bracket: &RangeInclusive<FileTime>) -> Option<Timed<String>> {
    bracket.contains(&utc).then_some(Timed { utc, value: path })
}

#[cfg(test)]
mod tests;
