//! Read policy and fixed base browser measurement inputs.
use crate::{Browser, Failure, arguments};
use rounds_core::runner_session::ErrorCode;
use serde::Deserialize;
use serde_json::Value;

/// The normalized path must be in the ordinary runner read roots.
pub fn read_allowed(path: &str, work_root: &str) -> bool {
    let folded_path = path.to_uppercase();
    [
        work_root,
        r"C:\ProgramData\rounds",
        r"C:\Windows\Minidump",
        r"C:\Windows\System32\DriverStore\FileRepository",
        r"C:\Windows\System32\drivers",
        r"C:\Windows\LiveKernelReports",
    ]
    .iter()
    .any(|root| {
        folded_path
            .strip_prefix(&root.to_uppercase())
            .is_some_and(|tail| tail.starts_with('\\'))
    }) || [
        r"C:\Windows\MEMORY.DMP",
        r"C:\Windows\INF\setupapi.dev.log",
        r"C:\Windows\INF\setupapi.app.log",
    ]
    .iter()
    .any(|exact| path.eq_ignore_ascii_case(exact))
}

/// Dispatch ordinary hash entries through the platform read policy and measurement.
pub fn hash(args: Value, mut measure: impl FnMut(&str) -> Result<(u64, String), Failure>) -> Result<Value, Failure> {
    #[derive(Deserialize)]
    #[serde(deny_unknown_fields)]
    struct Request {
        guest_paths: Vec<String>,
    }
    let Request { guest_paths } = arguments(args)?;
    let mut files = Vec::new();
    for path in guest_paths {
        files.push(match measure(&path) {
            Ok((bytes, sha256)) => serde_json::json!({"path":path,"bytes":bytes,"sha256":sha256}),
            Err(error) if matches!(error.code, ErrorCode::NotFound | ErrorCode::AccessDenied) => {
                serde_json::json!({"path":path,"error":error.code})
            }
            Err(error) => return Err(error),
        });
    }
    Ok(serde_json::json!({"files":files}))
}

/// Measure only the standard installations used by the browser qualifications.
pub fn base_browser_pin(args: Value, measure: impl FnOnce(&str) -> Result<Value, Failure>) -> Result<Value, Failure> {
    #[derive(Deserialize)]
    #[serde(deny_unknown_fields)]
    struct Request {
        browser: Browser,
        path: String,
    }
    let Request { browser, path } = arguments(args)?;
    let installed: &[_] = match browser {
        Browser::Firefox => &[r"C:\Program Files\Mozilla Firefox\firefox.exe"],
        Browser::Edge => &[
            r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
            r"C:\Program Files\Microsoft\Edge\Application\msedge.exe",
        ],
    };
    let allowed = installed
        .iter()
        .find(|candidate| candidate.eq_ignore_ascii_case(&path))
        .ok_or_else(|| Failure::new(ErrorCode::AccessDenied, "path outside fixed browser installations"))?;
    measure(allowed)
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    const EDGE: &str = r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe";

    #[test]
    fn ordinary_hash_read_roots_exclude_program_files_edge() {
        let reply = hash(json!({"guest_paths":[EDGE]}), |path| {
            if read_allowed(path, r"W:\rounds") {
                Ok((123, "a".repeat(64)))
            } else {
                Err(Failure::new(ErrorCode::AccessDenied, "path outside permitted roots"))
            }
        })
        .unwrap();
        assert_eq!(reply, json!({"files":[{"path":EDGE,"error":"access-denied"}]}));
        assert!(read_allowed(r"W:\rounds\tests\msedge.exe", r"W:\rounds"));
        assert!(read_allowed(r"c:\windows\system32\drivers\test.sys", r"W:\rounds"));
    }

    #[test]
    fn base_browser_measurement_opens_only_fixed_installations() {
        for (browser, path) in [
            ("firefox", r"C:\Program Files\Mozilla Firefox\firefox.exe"),
            ("edge", EDGE),
            ("edge", r"C:\Program Files\Microsoft\Edge\Application\msedge.exe"),
        ] {
            let measured = base_browser_pin(json!({"browser":browser,"path":path.to_ascii_lowercase()}), |path| {
                Ok(json!(path))
            })
            .unwrap();
            assert_eq!(measured, path);
        }
        let error = base_browser_pin(json!({"browser":"firefox","path":EDGE}), |_| Ok(Value::Null)).unwrap_err();
        assert_eq!(error.code, ErrorCode::AccessDenied);
    }
}
