//! Summarize atomic resource and view request records from per-process UMD logs.
use regex::Regex;
use serde_json::{Map, Value, json};
use std::{collections::BTreeMap, sync::LazyLock};

const KINDS: [(&str, &[&str]); 5] = [
    (
        "ResAsk",
        &[
            "dimension",
            "format",
            "width",
            "height",
            "mips",
            "array",
            "samples",
            "usage",
            "bind",
            "map",
            "misc",
            "primary",
            "initial",
            "accepted",
        ],
    ),
    (
        "SrvAsk",
        &[
            "resource format",
            "view format",
            "dimension",
            "first mip",
            "mip count",
            "accepted",
        ],
    ),
    (
        "RtvAsk",
        &["resource format", "view format", "dimension", "mip", "accepted"],
    ),
    ("ResFailed", &["format", "width", "height", "status"]),
    (
        "Opened",
        &["typed format", "storage format", "width", "height", "pitch"],
    ),
];

fn hex_word(value: &str) -> Option<u32> {
    (value.len() == 8 && value.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b)))
        .then(|| u32::from_str_radix(value, 16).expect("eight hex digits"))
}

fn request(tail: &str, count: usize) -> Option<Vec<u32>> {
    let (words, pid) = tail.rsplit_once(" PID=0x")?;
    hex_word(pid)?;
    let fields = words.split(' ').map(hex_word).collect::<Option<Vec<_>>>()?;
    (fields.len() == count).then_some(fields)
}

/// Each input is a basename and raw log bytes. The caller selects the .log files.
pub fn collect<'a>(logs: impl IntoIterator<Item = (&'a str, &'a [u8])>) -> Value {
    static FAILURE: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(
        r"\A(?:CreateResource AllocateCb|RenderCb|OpenResource rejected metadata|Resource callback failed|(?:Draw|DrawIndexed|DrawInstanced|DrawIndexedInstanced) submit) 0x[89a-f]"
    ).unwrap()
    });
    type Counts = BTreeMap<Vec<u32>, BTreeMap<String, u64>>;
    let mut found: [Counts; KINDS.len()] = Default::default();
    let mut malformed = BTreeMap::new();
    let mut failures = BTreeMap::new();
    let mut log_count = 0;
    for (name, bytes) in logs {
        log_count += 1;
        let process = name
            .rsplit_once('-')
            .map_or(name, |(process, _)| process)
            .to_lowercase();
        let log = String::from_utf8_lossy(bytes);
        for line in super::split_lines(&log) {
            let (head, _) = line.split_once(' ').unwrap_or((line, ""));
            if let Some((index, (_, fields))) = KINDS.iter().enumerate().find(|(_, (kind, _))| *kind == head) {
                let values = line
                    .trim()
                    .split_once(' ')
                    .and_then(|(_, tail)| request(tail, fields.len()));
                if let Some(values) = values {
                    *found[index]
                        .entry(values)
                        .or_default()
                        .entry(process.clone())
                        .or_default() += 1;
                } else {
                    *malformed.entry(head.to_owned()).or_insert(0_u64) += 1;
                }
            } else if line.starts_with("Refused size ")
                || line.starts_with("ResourceCalc rejected")
                || (line.starts_with("SetErrorCb status") && !line.contains("0x887b0001"))
                || FAILURE.is_match(line)
            {
                let text = line.split_once(" PID=").map_or(line, |(text, _)| text);
                *failures.entry((process.clone(), text.to_owned())).or_insert(0_u64) += 1;
            }
        }
    }
    let mut out = Map::new();
    for ((kind, fields), counts) in KINDS.into_iter().zip(found) {
        let requests = counts
            .into_iter()
            .map(|(values, processes)| {
                let mut row: Map<_, _> = fields
                    .iter()
                    .zip(values)
                    .map(|(&key, value)| (key.to_owned(), value.into()))
                    .collect();
                row.insert("processes".into(), json!(processes));
                Value::Object(row)
            })
            .collect();
        out.insert(kind.into(), Value::Array(requests));
    }
    let failures = failures
        .into_iter()
        .map(|((process, line), n)| json!({"process":process, "line":line, "n":n}))
        .collect();
    out.insert("refusals_and_failures".into(), Value::Array(failures));
    out.insert("malformed".into(), json!(malformed));
    out.insert("logs".into(), json!(log_count));
    Value::Object(out)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn legacy_recording() {
        let case: Value =
            serde_json::from_str(include_str!("../../../../tests/fixtures/collectors/port-p08/umd.json")).unwrap();
        let logs = case["logs"]
            .as_object()
            .unwrap()
            .iter()
            .map(|(name, log)| (name.as_str(), log.as_str().unwrap().as_bytes()));
        assert_eq!(collect(logs), case["output"]);
    }
}
