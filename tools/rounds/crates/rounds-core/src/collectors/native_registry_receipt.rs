//! Compare selected Parameters REG_BINARY values and legacy G03 install/restore receipts.
use regex::Regex;
use serde::Deserialize;
use std::{
    collections::{BTreeMap, BTreeSet},
    sync::LazyLock,
};

const KEY: &str = r"[HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Services\osvgpu-wddm\Parameters]";

fn text(bytes: &[u8]) -> Result<&str, String> {
    std::str::from_utf8(bytes.strip_prefix(b"\xef\xbb\xbf").unwrap_or(bytes)).map_err(|e| e.to_string())
}

fn registry_text(bytes: &[u8]) -> Result<String, String> {
    if let Some(bytes) = bytes.strip_prefix(b"\xff\xfe") {
        let (words, tail) = bytes.as_chunks::<2>();
        if !tail.is_empty() {
            return Err("truncated UTF-16 registry export".into());
        }
        let words: Vec<_> = words.iter().copied().map(u16::from_le_bytes).collect();
        return String::from_utf16(&words).map_err(|e| e.to_string());
    }
    text(bytes).map(str::to_owned)
}

#[derive(Deserialize)]
struct Restored {
    #[serde(rename = "Oem")]
    oem: String,
    #[serde(rename = "Code")]
    code: i64,
}

pub fn verify(export: &[u8], binary: &[u8], stage: &[u8], restored: &[u8]) -> Result<(), String> {
    static CONTINUATION: LazyLock<Regex> = LazyLock::new(|| Regex::new(r",\\\n[ \t]+").unwrap());
    static ENTRY: LazyLock<Regex> = LazyLock::new(|| Regex::new(r#"\A("(?:[^"\\]|\\["\\])*"|@)=(.*)\z"#).unwrap());
    static ESCAPE: LazyLock<Regex> = LazyLock::new(|| Regex::new(r#"\\(["\\])"#).unwrap());
    static BINARY: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"\Ahex:(?:[0-9a-fA-F]{2}(?:,[0-9a-fA-F]{2})*)?\z").unwrap());
    static OTHER: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(
        r#"\A(?:"(?:[^"\\]|\\["\\])*"|dword:[0-9a-fA-F]{8}|hex\([0-9a-fA-F]+\):(?:[0-9a-fA-F]{2}(?:,[0-9a-fA-F]{2})*)?)\z"#
    ).unwrap()
    });
    let expected: BTreeMap<String, String> = serde_json::from_str(text(binary)?).map_err(|e| e.to_string())?;
    if expected.is_empty() {
        return Err("missing binary values".into());
    }
    let mut remaining = BTreeMap::new();
    for (name, value) in expected {
        if !value.len().is_multiple_of(2) || !value.bytes().all(|b| b.is_ascii_hexdigit()) {
            return Err(format!("invalid binary value: {name}"));
        }
        if remaining.insert(name.to_lowercase(), value).is_some() {
            return Err("duplicate binary value name".into());
        }
    }

    let export = registry_text(export)?;
    let export = super::split_lines(&export).collect::<Vec<_>>().join("\n");
    let (header, entries) = export.split_once('\n').unwrap_or((&export, ""));
    if header != "Windows Registry Editor Version 5.00" {
        return Err("invalid registry export header".into());
    }
    let entries = CONTINUATION.replace_all(entries, ",");
    let mut entries = entries.lines().filter(|line| !line.trim().is_empty());
    if !entries.next().is_some_and(|line| line.eq_ignore_ascii_case(KEY)) {
        return Err("expected one osvgpu-wddm Parameters key".into());
    }
    let mut seen = BTreeSet::new();
    for line in entries {
        let fields = ENTRY.captures(line).ok_or("unexpected registry export entry")?;
        let label = &fields[1];
        let raw = &fields[2];
        let name = label
            .strip_prefix('"')
            .and_then(|name| name.strip_suffix('"'))
            .map(|name| ESCAPE.replace_all(name, "$1").to_lowercase());
        if !seen.insert(name.clone()) {
            return Err(format!("duplicate registry value: {label}"));
        }
        if let Some(value) = name.as_ref().and_then(|name| remaining.remove(name)) {
            if !BINARY.is_match(raw) || !raw[4..].replace(',', "").eq_ignore_ascii_case(&value) {
                return Err(format!("binary mismatch: {label}"));
            }
        } else if !BINARY.is_match(raw) && !OTHER.is_match(raw) {
            return Err(format!("unsupported registry value: {label}"));
        }
    }
    if !remaining.is_empty() {
        return Err("registry value names differ".into());
    }

    let stage = text(stage)?;
    if stage.matches("Published Name:         oem10.inf").count() != 1
        || stage.matches("StagedOem=oem10.inf ").count() != 1
    {
        return Err("original G03 install field mismatch".into());
    }
    let restored: Restored = serde_json::from_str(text(restored)?).map_err(|e| e.to_string())?;
    if restored.oem != "oem7.inf" || restored.code != 0 {
        return Err("original G03 restore field mismatch".into());
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn legacy_cases() {
        for line in include_str!("../../../../tests/fixtures/collectors/port-p08/registry.jsonl").lines() {
            let case: serde_json::Value = serde_json::from_str(line).unwrap();
            let field = |key| case[key].as_str().unwrap().as_bytes();
            let mut export = field("export").to_vec();
            if case["utf16"] == true {
                export = b"\xff\xfe"
                    .iter()
                    .copied()
                    .chain(
                        case["export"]
                            .as_str()
                            .unwrap()
                            .encode_utf16()
                            .flat_map(u16::to_le_bytes),
                    )
                    .collect();
            }
            assert_eq!(
                verify(&export, field("binary"), field("stage"), field("restored")).is_ok(),
                case["pass"].as_bool().unwrap(),
                "{case}"
            );
        }
    }
}
