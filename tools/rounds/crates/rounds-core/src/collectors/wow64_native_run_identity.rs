//! Attribute WoW64 receipts to the pinned native D3D9 and D3D10 paths.
use regex::Regex;
use serde::{Deserialize, Serialize};
use std::sync::LazyLock;

#[derive(Clone, Copy, Debug, Deserialize, PartialEq, Eq)]
pub enum Api {
    #[serde(rename = "d3d9-hal")]
    D3d9Hal,
    #[serde(rename = "d3d10-draw")]
    D3d10Draw,
}

#[derive(Debug)]
pub struct Run<'a> {
    pub api: Api,
    pub exit_code: i64,
    pub log: &'a str,
}

#[derive(Debug, PartialEq, Eq)]
pub enum Error {
    Luid,
    Digest,
    RunSet,
    Receipt { api: Api, failure: Failure },
}

#[derive(Debug, PartialEq, Eq)]
pub enum Failure {
    Exit,
    Fallback,
    CandidateLuid,
    UmdPin,
    Identity,
    Verdict,
    HalCaps,
    HalCreation,
    CompilerPin,
    Device,
    PixelReadback,
    NativeDraw,
}

#[derive(Debug, PartialEq, Eq, Serialize)]
pub enum Verdict {
    Verified,
}

static FALLBACK: LazyLock<Regex> = LazyLock::new(|| {
    Regex::new(r"(?i)(?:Fallback=|\b(?:d3d10warp|d3d9on12|d3d11on12)\.dll\b)").expect("fallback pattern")
});
static CAPS: LazyLock<Regex> = LazyLock::new(|| {
    Regex::new(r"\AD3D9SelectedOrdinal=[0-9]+ Output=\S+ GetDeviceCaps\(HAL\)=0x00000000 DevCaps=0x[0-9a-fA-F]{8}\z")
        .expect("caps pattern")
});
static READBACK: LazyLock<Regex> = LazyLock::new(|| {
    Regex::new(r"\AShaderReadback Pixels=2048 Pitch=([0-9]+) Bad=0 ValidPitch=1\z").expect("readback pattern")
});
static PIN: LazyLock<Regex> = LazyLock::new(|| {
    Regex::new(r"(?i)\APinned=.*[/\\](osvgpu-wddm-umd32\.dll|osvgpu-shader-compil32\.dll) Machine=I386 SHA256=([0-9a-f]{64})\z")
        .expect("pin pattern")
});

fn is_hex(value: &str, size: usize) -> bool {
    value.len() == size && value.bytes().all(|b| b.is_ascii_hexdigit())
}

fn exactly<'a>(mut records: impl Iterator<Item = &'a str>, expected: Option<&str>) -> bool {
    records.next() == expected && records.next().is_none()
}

fn verify_run(run: &Run<'_>, luid: &str, umd: &str, compiler: &str) -> Result<(), Failure> {
    if run.exit_code != 0 {
        return Err(Failure::Exit);
    }
    if FALLBACK.is_match(run.log) {
        return Err(Failure::Fallback);
    }
    if !run.log.contains(&format!("DXGICandidate LUID={luid}")) {
        return Err(Failure::CandidateLuid);
    }
    let records = |prefix| super::split_lines(run.log).filter(move |line| line.starts_with(prefix));
    let pinned = |file: &str, hash: &str| {
        run.log.split('\n').any(|line| {
            PIN.captures(line.strip_suffix('\r').unwrap_or(line))
                .is_some_and(|pin| pin[1].eq_ignore_ascii_case(file) && pin[2].eq_ignore_ascii_case(hash))
        })
    };
    if !pinned("osvgpu-wddm-umd32.dll", umd) {
        return Err(Failure::UmdPin);
    }
    let (identity, verdict) = match run.api {
        Api::D3d9Hal => (
            Some("LoadedIdentity=osvgpu-wddm-umd32.dll Result=PASS"),
            "API=d3d9-hal Result=PASS CreateDevice(HAL, hardware VP)=0x00000000",
        ),
        Api::D3d10Draw => (None, "API=d3d10-draw Result=PASS native shader draw and readback"),
    };
    if !exactly(records("LoadedIdentity="), identity) {
        return Err(Failure::Identity);
    }
    if !exactly(records("API="), Some(verdict)) {
        return Err(Failure::Verdict);
    }
    match run.api {
        Api::D3d9Hal => {
            let mut caps = super::split_lines(run.log)
                .filter(|line| line.starts_with("D3D9SelectedOrdinal=") || line.contains("GetDeviceCaps(HAL)="));
            if !caps.next().is_some_and(|line| CAPS.is_match(line)) || caps.next().is_some() {
                return Err(Failure::HalCaps);
            }
            if !exactly(
                super::split_lines(run.log).filter(|line| line.contains("CreateDevice(HAL, hardware VP)=")),
                Some(verdict),
            ) {
                return Err(Failure::HalCreation);
            }
        }
        Api::D3d10Draw => {
            if !pinned("osvgpu-shader-compil32.dll", compiler) {
                return Err(Failure::CompilerPin);
            }
            if !exactly(records("D3D10CreateDevice="), Some("D3D10CreateDevice=0x00000000")) {
                return Err(Failure::Device);
            }
            let mut pixels = records("ShaderReadback");
            let pitch = pixels
                .next()
                .and_then(|line| READBACK.captures(line))
                .and_then(|matched| matched[1].parse::<u32>().ok());
            if !pitch.is_some_and(|value| (256..=(u32::MAX - 256) / 31).contains(&value)) || pixels.next().is_some() {
                return Err(Failure::PixelReadback);
            }
            if !exactly(
                records("DrawReceipt="),
                Some("DrawReceipt=PASS BoundShaderCompiler=PASS"),
            ) {
                return Err(Failure::NativeDraw);
            }
        }
    }
    Ok(())
}

/// Verify already-loaded logs. The caller owns manifest parsing and path custody.
pub fn verify(luid: &str, umd_sha256: &str, compiler_sha256: &str, runs: &[Run<'_>]) -> Result<Verdict, Error> {
    if !luid
        .split_once(':')
        .is_some_and(|(hi, lo)| is_hex(hi, 8) && is_hex(lo, 8))
    {
        return Err(Error::Luid);
    }
    if !is_hex(umd_sha256, 64) || !is_hex(compiler_sha256, 64) {
        return Err(Error::Digest);
    }
    if !matches!(runs, [first, second] if first.api != second.api) {
        return Err(Error::RunSet);
    }
    for run in runs {
        verify_run(run, luid, umd_sha256, compiler_sha256)
            .map_err(|failure| Error::Receipt { api: run.api, failure })?;
    }
    Ok(Verdict::Verified)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::collectors::tests::{named_cases, replay_named};
    use std::collections::BTreeMap;

    #[derive(Deserialize)]
    struct Case {
        name: String,
        manifest: Manifest,
        logs: BTreeMap<String, String>,
        result: Option<String>,
        error: Option<String>,
    }
    #[derive(Deserialize)]
    struct Manifest {
        luid: String,
        umd_sha256: String,
        compiler_sha256: String,
        runs: Vec<Entry>,
    }
    #[derive(Deserialize)]
    struct Entry {
        api: Api,
        log: String,
        exit_code: i64,
    }

    fn replay(name: &str) {
        replay_named(
            include_str!("../../../../tests/fixtures/collectors/wow64_native_run_identity/cases.jsonl"),
            name,
            |case: &Case| &case.name,
            |case| {
                let runs: Vec<_> = case
                    .manifest
                    .runs
                    .iter()
                    .map(|entry| Run {
                        api: entry.api,
                        exit_code: entry.exit_code,
                        log: &case.logs[&entry.log],
                    })
                    .collect();
                let actual = verify(
                    &case.manifest.luid,
                    &case.manifest.umd_sha256,
                    &case.manifest.compiler_sha256,
                    &runs,
                );
                if let Some(expected) = case.result {
                    assert_eq!(expected, "WoW64 D3D9 HAL and D3D10 draw/readback attribution verified");
                    assert_eq!(actual, Ok(Verdict::Verified));
                } else {
                    let (api, failure) = case.error.as_deref().unwrap().split_once(": ").unwrap();
                    let api = match api {
                        "D3D9" | "d3d9-hal" => Api::D3d9Hal,
                        "D3D10" | "d3d10-draw" => Api::D3d10Draw,
                        _ => panic!("unexpected recorded API {api}"),
                    };
                    let failure = match failure {
                        "selected LUID absent" => Failure::CandidateLuid,
                        "fallback module present" => Failure::Fallback,
                        "native draw/compiler receipt absent" => Failure::NativeDraw,
                        "exact pixel readback absent" => Failure::PixelReadback,
                        "unexpected loaded identity receipt" => Failure::Identity,
                        "device absent" => Failure::Device,
                        "invalid HAL caps receipt" => Failure::HalCaps,
                        "conflicting hardware HAL creation receipt" => Failure::HalCreation,
                        _ => panic!("unexpected recorded failure {failure}"),
                    };
                    assert_eq!(actual, Err(Error::Receipt { api, failure }));
                }
            },
        );
    }
    named_cases!(replay; test_complete_receipts, test_wrong_luid_rejected, test_fallback_rejected_despite_pass,
        test_missing_native_draw_rejected, test_wrong_pixels_rejected, test_contradictory_receipts,
        test_d3d9_caps_must_be_unique_and_complete, test_conflicting_d3d9_device_creation);
}
