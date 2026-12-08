use rounds_core::runner_session::ErrorCode;
use rounds_runner::Failure;
use serde::Deserialize;
use serde_json::Value;
use std::path::Path;

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
pub(crate) struct Provider {
    guid: String,
    level: u32,
    keywords: Value,
}

pub(crate) struct TraceCommands {
    pub(crate) start: Vec<String>,
    pub(crate) updates: Vec<Vec<String>>,
}

pub(crate) fn trace_commands(name: &str, path: &Path, providers: Vec<Provider>) -> Result<TraceCommands, Failure> {
    let mut args = vec![
        "start".into(),
        name.into(),
        "-ets".into(),
        "-o".into(),
        path.to_string_lossy().into_owned(),
    ];
    let browser = name.starts_with("OSVGPU-browser-");
    if browser && providers.len() == 1 {
        args.extend([
            "-ct".into(),
            "perf".into(),
            "-bs".into(),
            "64".into(),
            "-nb".into(),
            "32".into(),
            "128".into(),
            "-f".into(),
            "bin".into(),
            "-max".into(),
            "128".into(),
        ]);
    }
    if name.starts_with("OSVGPU-reason14-") {
        args.extend(["-bs", "1024", "-nb", "64", "256", "-max", "512"].map(str::to_owned));
    }
    let mut updates = Vec::new();
    for (index, Provider { guid, level, keywords }) in providers.into_iter().enumerate() {
        let keywords = if let Some(mask) = keywords.as_u64() {
            format!("0x{mask:x}")
        } else if let Some(mask) = keywords
            .as_str()
            .and_then(|s| s.strip_prefix("0x"))
            .and_then(|s| u64::from_str_radix(s, 16).ok())
        {
            format!("0x{mask:x}")
        } else {
            return Err(Failure::new(ErrorCode::BadRequest, "invalid provider keyword mask"));
        };
        if guid.len() != 38
            || !guid.starts_with('{')
            || !guid.ends_with('}')
            || !guid[1..37].bytes().all(|b| b.is_ascii_hexdigit() || b == b'-')
            || level > 255
        {
            return Err(Failure::new(ErrorCode::BadRequest, "invalid trace provider"));
        }
        let provider_args = ["-p".into(), guid, keywords, level.to_string()];
        if index == 0 {
            args.extend(provider_args);
        } else {
            let mut update = vec!["update".into(), "trace".into(), name.into()];
            update.extend(provider_args);
            update.push("-ets".into());
            updates.push(update);
        }
    }
    Ok(TraceCommands { start: args, updates })
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    const DXGKRNL: &str = "{802ec45a-1e99-4b83-9920-87c98277ba9d}";
    const KERNEL_PROCESS: &str = "{22fb2cd6-0e7b-422b-a0c7-2fad1fd0e716}";
    const THIRD_PROVIDER: &str = "{01234567-89ab-cdef-0123-456789abcdef}";

    #[test]
    fn single_browser_provider_preserves_start_argv() {
        let name = "OSVGPU-browser-test";
        let path = r"C:\scratch\browser.etl";
        let provider = Provider {
            guid: DXGKRNL.into(),
            level: 4,
            keywords: json!("0x50"),
        };
        let commands = trace_commands(name, Path::new(path), vec![provider]).unwrap();

        assert_eq!(
            commands.start,
            [
                "start", name, "-ets", "-o", path, "-ct", "perf", "-bs", "64", "-nb", "32", "128", "-f", "bin", "-max",
                "128", "-p", DXGKRNL, "0x50", "4",
            ],
        );
        assert!(commands.updates.is_empty());
    }

    #[test]
    fn three_providers_use_one_start_and_two_live_updates() {
        let name = "OSVGPU-reason14-test";
        let path = r"C:\scratch\reason14.etl";
        let providers = vec![
            Provider {
                guid: DXGKRNL.into(),
                level: 4,
                keywords: json!("0xffffffffffffffff"),
            },
            Provider {
                guid: KERNEL_PROCESS.into(),
                level: 4,
                keywords: json!(16),
            },
            Provider {
                guid: THIRD_PROVIDER.into(),
                level: 5,
                keywords: json!("0x00AB"),
            },
        ];
        let commands = trace_commands(name, Path::new(path), providers).unwrap();

        assert_eq!(
            commands.start,
            [
                "start",
                name,
                "-ets",
                "-o",
                path,
                "-bs",
                "1024",
                "-nb",
                "64",
                "256",
                "-max",
                "512",
                "-p",
                DXGKRNL,
                "0xffffffffffffffff",
                "4",
            ],
        );
        assert_eq!(
            commands.updates,
            [
                ["update", "trace", name, "-p", KERNEL_PROCESS, "0x10", "4", "-ets"],
                ["update", "trace", name, "-p", THIRD_PROVIDER, "0xab", "5", "-ets"],
            ],
        );
    }
}
