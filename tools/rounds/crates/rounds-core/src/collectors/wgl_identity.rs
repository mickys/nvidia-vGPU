//! Check WGL receipt consistency against an authenticated manifest digest.
use regex::Regex;
use std::sync::LazyLock;

#[derive(Clone, Copy)]
pub enum Mode {
    Generic,
    Hardware,
}

pub fn verify(log: &str, mode: Mode, digest: &str, exit_code: i32) -> bool {
    if exit_code != 0 || digest.len() != 64 || !digest.bytes().all(|b| b.is_ascii_hexdigit()) {
        return false;
    }
    const PREFIXES: [&str; 6] = [
        "PFD=",
        "ProcessId=",
        "Identity",
        "ICDPath=",
        "RendererAddressSource=",
        "RendererTrampoline=",
    ];
    static PFD: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"\APFD=[1-9][0-9]* flags=0x[0-9a-fA-F]+ generic=([01])(?: .*)?\z").unwrap());
    static PROCESS: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"\AProcessId=([1-9][0-9]*) ProcessBirthFiletime=[1-9][0-9]*\z").unwrap());
    static ADDRESS: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(
        r"\ARendererAddressSource=DrvSetContext\.client_dispatch\.glGetString RendererAddress=(?:0x)?[0-9a-fA-F]+ OwnerBase=(?:0x)?[0-9a-fA-F]+\z"
    ).unwrap()
    });
    static CONTINUITY: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"\AIdentityContinuity=1 ProcessId=([1-9][0-9]*) FileVolume=[0-9]+ FileId=[0-9a-f]{32}\z").unwrap()
    });
    let receipt: Vec<_> = super::split_lines(log)
        .filter(|line| PREFIXES.iter().any(|prefix| line.starts_with(prefix)))
        .collect();
    let [pfd, process, rest @ ..] = receipt.as_slice() else {
        return false;
    };
    let (Some(pfd), Some(process)) = (PFD.captures(pfd), PROCESS.captures(process)) else {
        return false;
    };
    match mode {
        Mode::Generic => &pfd[1] == "1" && rest == ["IdentityControl=Generic"],
        Mode::Hardware => {
            let [address, renderer, path, begin, continuity, accepted] = rest else {
                return false;
            };
            let digest = digest.to_ascii_lowercase();
            &pfd[1] == "0"
                && ADDRESS.is_match(address)
                && *renderer
                    == "RendererTrampoline=OSVGPU hardware ICD (D3D11 triangle) RendererICD=OSVGPU hardware ICD (D3D11 triangle)"
                && path
                    .strip_prefix("ICDPath=")
                    .and_then(|path| path.strip_suffix(&format!(" ICDSHA256={digest}")))
                    .is_some_and(|path| !path.is_empty())
                && *begin == format!("IdentityBegin=1 InstalledSHA256={digest} LoadedBytes=unproven")
                && CONTINUITY
                    .captures(continuity)
                    .is_some_and(|record| record[1] == process[1])
                && *accepted == "IdentityAccepted=1"
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn legacy_cases() {
        for line in include_str!("../../../../tests/fixtures/collectors/port-p08/wgl.jsonl").lines() {
            let case: serde_json::Value = serde_json::from_str(line).unwrap();
            let mode = if case["mode"] == "hardware" {
                Mode::Hardware
            } else {
                Mode::Generic
            };
            assert_eq!(
                verify(
                    case["log"].as_str().unwrap(),
                    mode,
                    case["digest"].as_str().unwrap(),
                    case["exit"].as_i64().unwrap() as i32
                ),
                case["pass"].as_bool().unwrap(),
                "{case}"
            );
        }
    }
}
