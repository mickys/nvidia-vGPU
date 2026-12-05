//! Read policy and recipe-scoped base browser measurement inputs.
use crate::{Browser, Failure, arguments};
use rounds_core::base::{BrowserPin, recipe::Recipe};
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

/// The operation accepts a validated recipe and a browser selector. The path
/// comes exclusively from that recipe entry.
pub fn browser_pin(args: Value) -> Result<(Browser, BrowserPin), Failure> {
    #[derive(Deserialize)]
    #[serde(deny_unknown_fields)]
    struct Request {
        recipe: String,
        browser: Browser,
    }
    let Request { recipe, browser } = arguments(args)?;
    let recipe = Recipe::parse_canonical("browser-pin", recipe.as_bytes())
        .map_err(|error| Failure::new(ErrorCode::BadRequest, error.to_string()))?;
    let pin = match browser {
        Browser::Firefox => &recipe.browsers().firefox,
        Browser::Edge => &recipe.browsers().edge,
    };
    let pin = pin
        .clone()
        .ok_or_else(|| Failure::new(ErrorCode::AccessDenied, "browser is absent from base recipe"))?;
    Ok((browser, pin))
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
    fn base_browser_measurement_selects_only_declared_paths() {
        let fixture = include_str!("../../../tests/fixtures/base/fake-recipe.toml");
        let text = format!(
            "{fixture}\n[browsers.edge]\npath = '{EDGE}'\nsha256 = '{}'\n",
            "a".repeat(64)
        );
        let recipe = String::from_utf8(Recipe::parse("test", &text).unwrap().canonical().unwrap()).unwrap();
        let (_, pin) = browser_pin(json!({"recipe":recipe,"browser":"edge"})).unwrap();
        assert_eq!(pin.path, EDGE);
        assert_eq!(
            browser_pin(json!({"recipe":recipe,"browser":"firefox"}))
                .unwrap_err()
                .code,
            ErrorCode::AccessDenied
        );
        assert_eq!(
            browser_pin(json!({"recipe":recipe,"browser":"edge","path":r"C:\Program Files\Other\msedge.exe"}))
                .unwrap_err()
                .code,
            ErrorCode::BadRequest
        );
    }
}
