//! Identity-only runner preflight for reference captures (DESIGN §§2.2, 6.9).

use crate::manifests::{Reference, Session};
use crate::runner_client::{Client, Transfers};
use serde_json::{Value, json};
use std::io::{self, Read, Write};

#[derive(Debug, PartialEq, Eq)]
pub struct ReferenceIdentity {
    pub windows_build: String,
    pub kind: Reference,
    pub description: String,
    pub vendor_id: u16,
    pub device_id: u16,
    pub session: Session,
}

const VERSION_KEY: &str = r"HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion";
const VERSION_VALUES: [&str; 4] = [
    "CurrentMajorVersionNumber",
    "CurrentMinorVersionNumber",
    "CurrentBuild",
    "UBR",
];
const TIMEOUT_MS: u64 = 10_000;

/// Run before any cache lookup or measured reference. Only a complete identity
/// can be used to construct a cache key. Runner refusals and probes without an
/// identity mode leave the reference uncached. Transport errors propagate.
pub fn resolve(
    runner: &mut Client<impl Read + Write>,
    path: &str,
    kind: Reference,
    session: Session,
) -> io::Result<Option<ReferenceIdentity>> {
    let kind_arg = match kind {
        Reference::None => return Ok(None),
        Reference::Warp => "warp",
        Reference::BasicRender => "basic-render",
    };
    let Some((cwd, _)) = path.rsplit_once('\\') else {
        return Err(io::Error::new(
            io::ErrorKind::InvalidInput,
            "reference probe has no guest directory",
        ));
    };
    let session_arg = match session {
        Session::System => "system",
        Session::Interactive => "interactive",
    };

    let mut stdout = Vec::new();
    let Ok(result) = runner.call(
        "exec",
        json!({
            "path": path, "args": ["--reference-identity", kind_arg], "env": {},
            "cwd": cwd, "session": session_arg, "stdin": null
        }),
        TIMEOUT_MS,
        Transfers {
            stdout: Some(&mut stdout),
            ..Transfers::default()
        },
        |_| Ok(()),
    )?
    else {
        return Ok(None);
    };
    if result["exit_code"].as_u64() != Some(0) || result["stdout_truncated"].as_bool() != Some(false) {
        return Ok(None);
    }
    let Some((description, vendor_id, device_id)) = adapter(&stdout) else {
        return Ok(None);
    };

    let Ok(registry) = runner.call(
        "registry_get",
        json!({"key": VERSION_KEY, "values": VERSION_VALUES}),
        TIMEOUT_MS,
        Transfers::default(),
        |_| Ok(()),
    )?
    else {
        return Ok(None);
    };
    Ok(
        windows_build(&registry, &runner.hello.windows_build).map(|windows_build| ReferenceIdentity {
            windows_build,
            kind,
            description: description.into(),
            vendor_id,
            device_id,
            session,
        }),
    )
}

fn adapter(stdout: &[u8]) -> Option<(&str, u16, u16)> {
    let mut lines = std::str::from_utf8(stdout).ok()?.lines();
    let description = lines
        .next()
        .filter(|name| !name.trim().is_empty() && !name.contains('|'))?;
    let (vendor, device) = lines.next()?.split_once(':')?;
    if lines.next().is_some() || vendor.len() != 4 || device.len() != 4 {
        return None;
    }
    Some((
        description,
        u16::from_str_radix(vendor, 16).ok()?,
        u16::from_str_radix(device, 16).ok()?,
    ))
}

fn windows_build(reply: &Value, hello_build: &str) -> Option<String> {
    let values = reply["values"].as_array()?;
    let field = |name, ty| {
        values
            .iter()
            .find(|field| field["name"] == name && field["type"] == ty)
            .map(|field| &field["value"])
    };
    let dword = |name| u32::try_from(field(name, "REG_DWORD")?.as_u64()?).ok();
    let major = dword(VERSION_VALUES[0])?;
    let minor = dword(VERSION_VALUES[1])?;
    let build = field(VERSION_VALUES[2], "REG_SZ")?.as_str()?.parse::<u32>().ok()?;
    let ubr = dword(VERSION_VALUES[3])?;
    (hello_build == format!("{build}.{ubr}")).then(|| format!("{major}.{minor}.{build}.{ubr}"))
}

#[cfg(test)]
mod tests;
