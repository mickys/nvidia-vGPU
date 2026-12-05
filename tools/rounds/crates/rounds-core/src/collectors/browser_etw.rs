//! Normalize hash-bound Kernel-Process exports for browser module replay.

use super::{
    browser_module_identity::{child, child_text, tick},
    replay_json::{Json, Object, object, python_bytes},
};
use regex::Regex;
use roxmltree::Document;
use serde::Serialize;
use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, BTreeSet};

const PROVIDER: &str = "22fb2cd6-0e7b-422b-a0c7-2fad1fd0e716";
const IDS: [u64; 4] = [1, 2, 5, 6];
const FILETIME_EPOCH: i64 = 504_911_232_000_000_000;

pub struct Input<'a> {
    pub metadata: &'a str,
    pub kernel_etl: &'a [u8],
    pub ci_evtx: &'a [u8],
    pub kernel_xml: &'a [u8],
    pub ci_xml: &'a [u8],
    pub expected: &'a str,
    pub root_pid: u64,
    pub browser_image: &'a str,
    pub session: u64,
    pub native: Option<NativeReplay<'a>>,
}

pub enum NativeReplay<'a> {
    Headers { records: &'a [u8], sha256: &'a str },
    Payload { records: &'a [u8], sha256: &'a str },
}

#[derive(Debug, Serialize)]
pub struct Output {
    computer: Json,
    start: Json,
    end: Json,
    boot: Json,
    #[serde(skip_serializing_if = "Option::is_none")]
    boot_id: Option<Json>,
    capture: Json,
    ci_export: Json,
    expected: Json,
    processes: Vec<Json>,
    loads: Vec<Json>,
    unloads: Vec<Json>,
    process_exits: Vec<Json>,
    unattributed_kernel_records: Vec<Json>,
}

impl Output {
    pub fn legacy_bytes(&self) -> Vec<u8> {
        python_bytes(self)
    }
}

#[derive(Debug, PartialEq, Eq)]
pub struct InvalidTrace(pub String);

impl InvalidTrace {
    pub fn legacy_stderr(&self) -> Vec<u8> {
        format!("incomplete trace evidence: {}\n", self.0).into_bytes()
    }
}

fn invalid(message: impl Into<String>) -> InvalidTrace {
    InvalidTrace(message.into())
}

fn required<'a>(row: &'a Json, key: &str) -> Result<&'a Json, InvalidTrace> {
    row.get(key).ok_or_else(|| invalid(format!("'{key}'")))
}

pub(super) fn json_input(value: &str) -> Result<Json, InvalidTrace> {
    serde_json::from_str(value.strip_prefix('\u{feff}').unwrap_or(value)).map_err(|error| invalid(error.to_string()))
}

pub(super) fn lines(bytes: &[u8]) -> Result<Vec<&str>, InvalidTrace> {
    let text = std::str::from_utf8(bytes).map_err(|error| invalid(error.to_string()))?;
    Ok(super::split_lines(text.strip_prefix('\u{feff}').unwrap_or(text)).collect())
}

pub(super) fn digest(bytes: &[u8]) -> String {
    format!("{:x}", Sha256::digest(bytes))
}

pub(super) fn verify(metadata: &Json, key: &str, name: &str, data: &[u8], raw: bool) -> Result<(), InvalidTrace> {
    let expected = required(metadata, key)?.text().unwrap_or("");
    if raw && (expected.len() != 64 || !expected.bytes().all(|b| b.is_ascii_hexdigit())) {
        return Err(invalid(format!("invalid {key}")));
    }
    if !expected.eq_ignore_ascii_case(&digest(data)) {
        return Err(invalid(format!("{name} hash mismatch")));
    }
    Ok(())
}

fn text_tick(value: &str) -> Result<i64, InvalidTrace> {
    tick(value).map_err(|error| {
        if error.0 == "timestamp requires an explicit UTC offset" {
            invalid("timestamp must have an explicit offset")
        } else {
            invalid(error.0)
        }
    })
}

pub(super) fn filetime(value: &str) -> Result<u64, InvalidTrace> {
    use std::sync::LazyLock;
    static UTC: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r"\A[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}(?:\.[0-9]{1,7})?Z\z").unwrap()
    });
    if !UTC.is_match(value) {
        return Err(invalid(format!("unsupported native header UTC timestamp: '{value}'")));
    }
    u64::try_from(text_tick(value)? - FILETIME_EPOCH).map_err(|_| invalid("native time predates FILETIME epoch"))
}

fn nt_path(value: &str) -> Result<&str, InvalidTrace> {
    if !value.to_ascii_lowercase().starts_with("\\device\\") {
        return Err(invalid(format!("expected a full NT image path, got {value:?}")));
    }
    Ok(value)
}

fn basename(value: &str) -> &str {
    value.rsplit(['\\', '/']).next().unwrap_or(value)
}

type HeaderKey = [u64; 6];

struct Event {
    stamp: i64,
    line: u64,
    utc: String,
    id: u64,
    fields: BTreeMap<String, Option<String>>,
    version: Option<String>,
    native_key: Option<HeaderKey>,
}

impl Event {
    fn get(&self, name: &str) -> Option<&str> {
        self.fields.get(name).and_then(Option::as_deref)
    }

    fn required(&self, name: &str) -> Result<&str, InvalidTrace> {
        self.get(name).ok_or_else(|| invalid(format!("'{name}'")))
    }

    fn number(&self, name: &str) -> Result<u64, InvalidTrace> {
        self.required(name)?
            .parse()
            .map_err(|_| invalid(format!("invalid {name}")))
    }
}

fn events(
    lines: &[&str],
    computer: &str,
    boot: i64,
    boot_ids: &mut BTreeSet<String>,
    native: bool,
) -> Result<Vec<Event>, InvalidTrace> {
    let mut result = Vec::new();
    for (index, line) in lines.iter().enumerate() {
        let line_number = index as u64 + 1;
        let document = Document::parse(line).map_err(|error| invalid(error.to_string()))?;
        let root = document.root_element();
        let system =
            child(root, "System").ok_or_else(|| invalid(format!("missing XML System on line {line_number}")))?;
        let provider =
            child(system, "Provider").ok_or_else(|| invalid(format!("missing XML Provider on line {line_number}")))?;
        let guid = provider.attribute("Guid").unwrap_or("").trim_matches(['{', '}']);
        if !guid.eq_ignore_ascii_case(PROVIDER) {
            continue;
        }
        let integer = |text: Option<&str>| {
            text.and_then(|value| value.parse::<u64>().ok())
                .ok_or_else(|| invalid(format!("invalid XML header on line {line_number}")))
        };
        let id = integer(child_text(system, "EventID"))?;
        if !IDS.contains(&id) {
            continue;
        }
        if child_text(system, "Computer").unwrap_or("").to_lowercase() != computer {
            return Err(invalid(format!("wrong computer on kernel XML line {line_number}")));
        }
        let mut fields = BTreeMap::new();
        for row in child(root, "EventData")
            .into_iter()
            .flat_map(|node| node.children())
            .filter(|node| {
                child(root, "EventData").is_some_and(|parent| {
                    node.tag_name().name() == "Data" && node.tag_name().namespace() == parent.tag_name().namespace()
                })
            })
        {
            let name = row.attribute("Name").ok_or_else(|| invalid("'Name'"))?;
            if fields.insert(name.to_owned(), row.text().map(str::to_owned)).is_some() {
                return Err(invalid(format!("duplicate {name} on kernel XML line {line_number}")));
            }
        }
        for tag in ["Boot", "BootId"] {
            for value in [child_text(system, tag), fields.get(tag).and_then(Option::as_deref)]
                .into_iter()
                .flatten()
            {
                if value.trim().is_empty() {
                    return Err(invalid(format!("empty {tag} on kernel XML line {line_number}")));
                }
                let mixed = if tag == "Boot" {
                    text_tick(value)? != boot
                } else {
                    boot_ids.insert(value.to_owned());
                    boot_ids.len() > 1
                };
                if mixed {
                    return Err(invalid(format!("mixed boot on kernel XML line {line_number}")));
                }
            }
        }
        let utc = child(system, "TimeCreated")
            .and_then(|row| row.attribute("SystemTime"))
            .ok_or_else(|| invalid("'SystemTime'"))?;
        let version = child_text(system, "Version");
        let native_key = if native {
            let execution = child(system, "Execution")
                .ok_or_else(|| invalid(format!("missing scoped XML header on line {line_number}")))?;
            Some([
                id,
                integer(version)?,
                integer(child_text(system, "Opcode"))?,
                filetime(utc)?,
                integer(execution.attribute("ProcessID"))?,
                integer(execution.attribute("ThreadID"))?,
            ])
        } else {
            None
        };
        result.push(Event {
            stamp: text_tick(utc)?,
            line: line_number,
            utc: utc.to_owned(),
            id,
            fields,
            version: version.map(str::to_owned),
            native_key,
        });
    }
    result.sort_by_key(|event| (event.stamp, event.line));
    Ok(result)
}

const HEADER_FIELDS: [&str; 10] = [
    "type",
    "provider",
    "event_id",
    "version",
    "opcode",
    "time_filetime",
    "header_pid",
    "header_tid",
    "payload_length",
    "payload_fnv1a64",
];
const SUMMARY_FIELDS: [&str; 5] = [
    "type",
    "events_lost",
    "buffers_lost",
    "buffers_written",
    "provider_records",
];

fn shape(row: &Json, names: &[&str]) -> bool {
    row.object()
        .is_some_and(|object| object.iter().count() == names.len() && names.iter().all(|name| row.get(name).is_some()))
}

fn numeric(row: &Json, name: &str) -> Option<u64> {
    row.get(name).and_then(Json::integer)
}

fn text<'a>(row: &'a Json, name: &str) -> Option<&'a str> {
    row.get(name).and_then(Json::text)
}

fn lower_hex(value: &str) -> bool {
    value.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}

enum Payload {
    Birth(u64),
    Image(String),
}

fn native_payload(row: &Json, id: u64, version: u64, line: usize) -> Result<Payload, InvalidTrace> {
    let birth = matches!(id, 1 | 2);
    let common = [
        "tdh_status",
        "schema_size",
        "schema_version",
        "schema_status",
        "pid_status",
        "decoded_pid",
    ];
    let mut keys = HEADER_FIELDS.to_vec();
    keys.extend(common);
    if birth {
        keys.extend(["birth_status", "decoded_birth"]);
    } else {
        keys.extend(["image_status", "image_bytes", "image_utf16le_hex"]);
    }
    if !shape(row, &keys)
        || common
            .into_iter()
            .filter(|name| *name != "schema_status")
            .any(|name| numeric(row, name).is_none())
    {
        return Err(invalid(format!("invalid TDH payload schema on line {line}")));
    }
    if numeric(row, "tdh_status") != Some(0)
        || text(row, "schema_status") != Some("ok")
        || numeric(row, "schema_version") != Some(version)
        || numeric(row, "pid_status") != Some(0)
        || numeric(row, "schema_size").unwrap() > 65536
        || numeric(row, "decoded_pid").unwrap() > u64::from(u32::MAX)
        || !matches!((id, version), (1, 4) | (2, 2) | (5 | 6, 0))
    {
        return Err(invalid(format!("unsupported TDH payload on line {line}")));
    }
    if birth {
        return numeric(row, "decoded_birth")
            .filter(|_| numeric(row, "birth_status") == Some(0))
            .map(Payload::Birth)
            .ok_or_else(|| invalid(format!("invalid TDH birth on line {line}")));
    }
    let raw = text(row, "image_utf16le_hex").unwrap_or("");
    if numeric(row, "image_status") != Some(0)
        || !raw.len().is_multiple_of(4)
        || !lower_hex(raw)
        || numeric(row, "image_bytes") != Some((raw.len() / 2 + 2) as u64)
        || raw.len() / 2 + 2 > 4096
    {
        return Err(invalid(format!("invalid TDH image on line {line}")));
    }
    let words: Vec<_> = (0..raw.len())
        .step_by(4)
        .map(|offset| {
            let low = u8::from_str_radix(&raw[offset..offset + 2], 16).unwrap();
            let high = u8::from_str_radix(&raw[offset + 2..offset + 4], 16).unwrap();
            u16::from_le_bytes([low, high])
        })
        .collect();
    let value = String::from_utf16(&words).map_err(|_| invalid(format!("invalid TDH UTF-16 on line {line}")))?;
    if value.is_empty() || value.contains('\0') {
        return Err(invalid(format!("invalid TDH image on line {line}")));
    }
    Ok(Payload::Image(value))
}

fn verify_native(events: &[Event], lines: &[&str], payload: bool, provider_records: u64) -> Result<(), InvalidTrace> {
    if lines.is_empty() && payload {
        return Err(invalid("empty native payload replay"));
    }
    let mut records = BTreeMap::new();
    let mut summary = None;
    for (index, line) in lines.iter().enumerate() {
        let number = index + 1;
        let row: Json = serde_json::from_str(line).map_err(|error| invalid(error.to_string()))?;
        if row.object().is_none() {
            return Err(invalid(format!("expected native object on line {number}")));
        }
        let kind = text(&row, "type");
        if kind == Some("etl_summary") {
            if !shape(&row, &SUMMARY_FIELDS) || SUMMARY_FIELDS[1..].iter().any(|key| numeric(&row, key).is_none()) {
                return Err(invalid(format!("invalid native summary schema on line {number}")));
            }
            if number != lines.len() {
                return Err(invalid("duplicate or nonterminal native summary"));
            }
            summary = Some(row);
            continue;
        }
        if kind != Some("kernel_process_record") {
            return Err(invalid(format!("unexpected native record on line {number}")));
        }
        if (!payload && !shape(&row, &HEADER_FIELDS))
            || numeric(&row, "payload_length").is_none_or(|size| size > 65535)
            || text(&row, "payload_fnv1a64").is_none_or(|hash| hash.len() != 16 || !lower_hex(hash))
        {
            return Err(invalid(format!("invalid native record schema on line {number}")));
        }
        let keys = [
            "event_id",
            "version",
            "opcode",
            "time_filetime",
            "header_pid",
            "header_tid",
        ];
        let key = keys.map(|name| numeric(&row, name));
        let &[Some(id), Some(version), ..] = &key else {
            return Err(invalid(format!("foreign or invalid native header on line {number}")));
        };
        if text(&row, "provider") != Some(PROVIDER) || !IDS.contains(&id) || key.iter().any(Option::is_none) {
            return Err(invalid(format!("foreign or invalid native header on line {number}")));
        }
        let values = if payload {
            Some((
                numeric(&row, "decoded_pid").unwrap_or_default(),
                native_payload(&row, id, version, number)?,
            ))
        } else {
            None
        };
        if records.insert(key.map(Option::unwrap), values).is_some() {
            return Err(invalid("duplicate scoped header identity"));
        }
    }
    if records.is_empty()
        || summary.is_none_or(|row| {
            numeric(&row, "provider_records") != Some(records.len() as u64)
                || numeric(&row, "events_lost") != Some(0)
                || numeric(&row, "buffers_lost") != Some(0)
                || numeric(&row, "buffers_written") == Some(0)
        })
    {
        return Err(invalid("incomplete native header replay"));
    }
    let xml: BTreeSet<_> = events.iter().filter_map(|row| row.native_key).collect();
    if xml.len() != events.len() {
        return Err(invalid("duplicate scoped header identity"));
    }
    if !xml.iter().eq(records.keys()) {
        return Err(invalid("XML and native header identities disagree"));
    }
    for event in events {
        if let Some((pid, value)) = &records[&event.native_key.unwrap()] {
            if event.get("ProcessID") != Some(&pid.to_string()) {
                return Err(invalid(format!("TDH PID mismatch on line {}", event.line)));
            }
            match value {
                Payload::Birth(tick)
                    if event
                        .get("CreateTime")
                        .filter(|s| !s.is_empty())
                        .map(filetime)
                        .transpose()?
                        != Some(*tick) =>
                {
                    return Err(invalid(format!("TDH birth mismatch on line {}", event.line)));
                }
                Payload::Image(path) if event.get("ImageName") != Some(path) => {
                    return Err(invalid(format!("TDH image mismatch on line {}", event.line)));
                }
                _ => {}
            }
        }
    }
    if records.len() as u64 != provider_records {
        return Err(invalid("native header count disagrees with capture"));
    }
    Ok(())
}

fn process_exit(stop: Option<&Event>) -> (Json, Option<&'static str>) {
    let Some(stop) = stop else {
        return (
            object!("status" => "unknown", "reason" => "missing-stop", "code" => Json::Null),
            Some("missing-stop"),
        );
    };
    let raw = stop.get("ExitCode");
    let code = raw.and_then(|value| {
        if let Some(hex) = value.strip_prefix("0x").or_else(|| value.strip_prefix("0X")) {
            (!hex.is_empty() && hex.len() <= 8 && hex.bytes().all(|b| b.is_ascii_hexdigit()))
                .then(|| u32::from_str_radix(hex, 16).ok())
                .flatten()
        } else {
            pid(value).and_then(|value| u32::try_from(value).ok())
        }
    });
    let mut result = Object::default();
    let status = if code.is_some() { "observed" } else { "unknown" };
    for (name, value) in [
        ("status", status.into()),
        ("code", code.map_or(Json::Null, |v| u64::from(v).into())),
        ("raw_code", raw.map_or(Json::Null, Json::from)),
        ("exit_time", stop.get("ExitTime").map_or(Json::Null, Json::from)),
        ("stop_event_utc", stop.utc.as_str().into()),
        ("stop_line", stop.line.into()),
        ("event_version", stop.version.as_deref().map_or(Json::Null, Json::from)),
    ] {
        result.insert(name.into(), value);
    }
    let reason = code.is_none().then(|| {
        if raw.is_none_or(str::is_empty) {
            "missing-exit-code"
        } else {
            "invalid-uint32"
        }
    });
    if let Some(reason) = reason {
        result.insert("reason".into(), reason.into());
    }
    (result.into(), reason)
}

fn pid(value: &str) -> Option<u64> {
    (!value.is_empty() && value.len() <= 10 && value.bytes().all(|b| b.is_ascii_digit()))
        .then(|| value.parse().ok())
        .flatten()
}

fn is_gpu(image: &str, command: &str) -> bool {
    match basename(image) {
        "brave.exe" => command.split_whitespace().any(|arg| arg == "--type=gpu-process"),
        "firefox.exe" => {
            command.trim_end().ends_with(" gpu") && command.split_whitespace().any(|arg| arg == "-contentproc")
        }
        _ => false,
    }
}

type Birth<'a> = (u64, &'a str);

#[derive(Default)]
struct Observations {
    processes: Vec<Json>,
    exits: Vec<Json>,
    loads: Vec<Json>,
    unloads: Vec<Json>,
    gaps: Vec<Json>,
}

struct Lifetime<'a> {
    born: &'a Event,
    stop: &'a Event,
    key: String,
    creation: &'a str,
}

fn normalize(
    events: &[Event],
    bounds: std::ops::RangeInclusive<i64>,
    expected: &Json,
    root_pid: u64,
    image: &str,
    session: u64,
) -> Result<Observations, InvalidTrace> {
    let mut output = Observations::default();
    let mut births = BTreeMap::<Birth<'_>, &Event>::new();
    let mut stops = BTreeMap::<Birth<'_>, &Event>::new();
    let mut birth_order = Vec::new();
    let mut stop_order = Vec::new();
    let mut uncertain = BTreeMap::<u64, Vec<i64>>::new();
    for row in events
        .iter()
        .filter(|row| matches!(row.id, 1 | 2) && bounds.contains(&row.stamp))
    {
        let raw_pid = row.get("ProcessID").unwrap_or("");
        let pid = pid(raw_pid)
            .ok_or_else(|| invalid(format!("unidentified process boundary on kernel XML line {}", row.line)))?;
        let creation = row.get("CreateTime");
        let incomplete = row.id == 1
            && (row.get("ImageName").is_none_or(str::is_empty)
                || ["SessionID", "ParentProcessID"]
                    .into_iter()
                    .any(|key| row.get(key).and_then(self::pid).is_none()));
        let Some(creation) = creation.filter(|value| !incomplete && !value.is_empty()) else {
            uncertain.entry(pid).or_default().push(row.stamp);
            output.gaps.push(object!(
                "kind" => "partial-process-boundary", "line" => row.line,
                "event_id" => row.id, "pid_raw" => raw_pid, "creation_raw" => creation.map_or(Json::Null, Json::from),
            ));
            continue;
        };
        let key = (pid, creation);
        let (map, order) = if row.id == 1 {
            (&mut births, &mut birth_order)
        } else {
            (&mut stops, &mut stop_order)
        };
        if map.insert(key, row).is_some() {
            return Err(invalid(format!(
                "duplicate process boundary on kernel XML line {}",
                row.line
            )));
        }
        order.push(key);
    }
    for key in &stop_order {
        if !births.contains_key(key) {
            uncertain.entry(key.0).or_default().push(stops[key].stamp);
        }
    }
    let roots: Vec<_> = birth_order
        .iter()
        .copied()
        .filter(|key| {
            let row = births[key];
            key.0 == root_pid
                && row
                    .get("ImageName")
                    .is_some_and(|name| name.eq_ignore_ascii_case(image))
                && row.get("SessionID").and_then(pid) == Some(session)
        })
        .collect();
    let [root] = roots.as_slice() else {
        return Err(invalid("expected one browser root start in the requested session"));
    };
    let root_start = births[root].stamp;
    let root_stop = stops.get(root).map_or_else(
        || {
            birth_order
                .iter()
                .filter(|key| key.0 == root_pid && births[key].stamp > root_start)
                .map(|key| births[key].stamp)
                .min()
                .unwrap_or(*bounds.end())
        },
        |row| row.stamp,
    );
    if root_stop <= root_start {
        return Err(invalid("inverted browser root lifetime"));
    }
    let boundaries = |pid| uncertain.get(&pid).map_or(&[][..], Vec::as_slice);
    let parent_until = boundaries(root_pid)
        .iter()
        .copied()
        .filter(|tick| (root_start..=root_stop).contains(tick))
        .min()
        .unwrap_or(root_stop);
    let mut intervals = BTreeMap::<u64, Vec<Lifetime<'_>>>::new();
    let mut observed = BTreeSet::new();
    for birth in birth_order {
        let (pid, creation) = birth;
        let row = births[&birth];
        let exe = row.required("ImageName")?;
        let parent = row.number("ParentProcessID")?;
        let is_root = birth == *root;
        if !is_root
            && (!(root_start..parent_until).contains(&row.stamp)
                || parent != root_pid
                || row.number("SessionID")? != session
                || !exe.eq_ignore_ascii_case(image))
        {
            continue;
        }
        let command = row.get("CommandLine").unwrap_or("");
        let gpu = !is_root && is_gpu(image, command);
        let stop = stops.get(&birth).copied();
        let (exit, reason) = process_exit(stop);
        let key = format!("{pid}:{creation}");
        if is_root || gpu {
            observed.insert(pid);
            output.exits.push(object!(
                "role" => if is_root { "root" } else { "gpu" }, "key" => key.as_str(),
                "pid" => pid, "create_time" => creation, "start_utc" => row.utc.as_str(),
                "image" => exe, "start_line" => row.line, "exit" => exit.clone(),
            ));
        }
        if let Some(reason) = reason {
            output
                .gaps
                .push(object!("kind" => reason, "pid" => pid, "start_line" => row.line));
        }
        let Some(stop) = stop else { continue };
        if stop.stamp < row.stamp {
            return Err(invalid(format!("inverted process lifetime for PID {pid}")));
        }
        let span = row.stamp..=stop.stamp;
        if births
            .iter()
            .any(|(key, other)| key.0 == pid && *key != birth && span.contains(&other.stamp))
        {
            return Err(invalid(format!("overlapping lifetime for PID {pid}")));
        }
        if boundaries(pid).iter().any(|tick| span.contains(tick)) {
            output.gaps.push(object!("kind" => "ambiguous-process-lifetime", "pid" => pid, "start_line" => row.line, "stop_line" => stop.line));
            continue;
        }
        observed.insert(pid);
        output.processes.push(object!(
            "key" => key.as_str(), "pid" => pid, "first" => row.utc.as_str(), "last" => stop.utc.as_str(),
            "role" => if gpu { "gpu" } else { "candidate" }, "basis" => "lifetime", "image" => nt_path(exe)?,
            "session" => session, "parent_pid" => parent, "root" => is_root, "command_line" => command,
            "start_line" => row.line, "stop_line" => stop.line, "create_time" => creation, "exit" => exit,
        ));
        intervals.entry(pid).or_default().push(Lifetime {
            born: row,
            stop,
            key,
            creation,
        });
    }
    for birth in stop_order {
        if observed.contains(&birth.0) && !births.contains_key(&birth) {
            output.gaps.push(object!(
                "kind" => "unmatched-stop", "pid" => birth.0, "create_time" => birth.1,
                "exit" => process_exit(Some(stops[&birth])).0,
            ));
        }
    }
    for event in events
        .iter()
        .filter(|row| matches!(row.id, 5 | 6) && bounds.contains(&row.stamp))
    {
        let module = event.required("ImageName")?;
        let pid = event.number("ProcessID")?;
        if expected.get(&basename(module).to_lowercase()).is_none() {
            continue;
        }
        let matching: Vec<_> = intervals
            .get(&pid)
            .into_iter()
            .flatten()
            .filter(|life| (life.born.stamp..=life.stop.stamp).contains(&event.stamp))
            .collect();
        let [life] = matching.as_slice() else {
            output.gaps.push(object!("kind" => "unattributed-image", "pid" => pid, "line" => event.line, "path" => module, "event_id" => event.id));
            continue;
        };
        let mut supplied = Object::default();
        let mut conflict = false;
        for key in ["CreateTime", "ProcessSequenceNumber", "ProcessStartKey"] {
            if let Some(value) = event.fields.get(key) {
                let value = value.as_deref();
                supplied.insert(key.into(), value.map_or(Json::Null, Json::from));
                conflict |= value.is_none_or(str::is_empty) || value != life.born.get(key);
            }
        }
        if conflict {
            output.gaps.push(object!(
                "kind" => "conflicting-image-birth", "pid" => pid, "line" => event.line,
                "path" => module, "event_id" => event.id, "image_identity" => supplied,
            ));
            continue;
        }
        let mut row = Object::default();
        for (key, value) in [
            ("pid", pid.into()),
            ("utc", event.utc.as_str().into()),
            ("image", life.born.required("ImageName")?.into()),
            ("path", nt_path(module)?.into()),
            ("source", format!("kernel.xml.txt:{}", event.line).into()),
            ("base", event.required("ImageBase")?.into()),
            ("process_key", life.key.as_str().into()),
            ("create_time", life.creation.into()),
        ] {
            row.insert(key.into(), value);
        }
        if supplied.iter().next().is_some() {
            row.insert("image_identity".into(), supplied.into());
        }
        if event.id == 5 {
            row.insert("kind".into(), "image-load".into());
            output.loads.push(row.into());
        } else {
            row.insert("kind".into(), "image-unload".into());
            output.unloads.push(row.into());
        }
    }
    Ok(output)
}

pub fn collect(input: Input<'_>) -> Result<Output, InvalidTrace> {
    let meta = json_input(input.metadata)?;
    for (key, name, data, raw) in [
        ("etl_sha256", "kernel.etl", input.kernel_etl, true),
        ("ci_evtx_sha256", "ci.evtx", input.ci_evtx, true),
        ("kernel_sha256", "kernel.xml.txt", input.kernel_xml, false),
        ("ci_sha256", "ci.xml.txt", input.ci_xml, false),
    ] {
        verify(&meta, key, name, data, raw)?;
    }
    let kernel = lines(input.kernel_xml)?;
    let ci = lines(input.ci_xml)?;
    let expected = json_input(input.expected)?;
    let native = input
        .native
        .map(|replay| {
            let (raw, hash, payload) = match replay {
                NativeReplay::Headers { records, sha256 } => (records, sha256, false),
                NativeReplay::Payload { records, sha256 } => (records, sha256, true),
            };
            if !digest(raw).eq_ignore_ascii_case(hash) {
                return Err(invalid("native record digest mismatch"));
            }
            if payload && text(&meta, "native_payload_sha256") != Some(hash.to_ascii_lowercase().as_str()) {
                return Err(invalid("native payload is not bound to capture manifest"));
            }
            Ok((lines(raw)?, payload))
        })
        .transpose()?;
    let mut boot_ids: BTreeSet<_> = text(&meta, "boot_id").map(str::to_owned).into_iter().collect();
    let stamp = |value: &Json| text_tick(value.text().ok_or_else(|| invalid("invalid timestamp"))?);
    let mut read_events = |with_native| {
        let computer = required(&meta, "computer")?
            .text()
            .ok_or_else(|| invalid("invalid computer"))?;
        let boot = stamp(required(&meta, "boot")?)?;
        events(&kernel, &computer.to_lowercase(), boot, &mut boot_ids, with_native)
    };
    // Legacy ingest checks native replay before it checks the export bounds and counts.
    let native_events = if let Some((lines, payload)) = native {
        let events = read_events(true)?;
        verify_native(
            &events,
            &lines,
            payload,
            numeric(&meta, "provider_records").unwrap_or_default(),
        )?;
        Some(events)
    } else {
        None
    };
    let start_text = required(&meta, "start")?.clone();
    let end_text = required(&meta, "end")?.clone();
    let boot_text = required(&meta, "boot")?.clone();
    let (start, end, boot) = (stamp(&start_text)?, stamp(&end_text)?, stamp(&boot_text)?);
    let image = nt_path(input.browser_image)?.to_ascii_lowercase();
    if start >= end
        || boot > start
        || numeric(&meta, "kernel_records") != Some(kernel.len() as u64)
        || numeric(&meta, "ci_records") != Some(ci.len() as u64)
    {
        return Err(invalid("invalid capture bounds or export counts"));
    }
    if numeric(&meta, "events_lost") != Some(0)
        || numeric(&meta, "buffers_lost") != Some(0)
        || meta.get("size_limited") != Some(&Json::Bool(false))
        || numeric(&meta, "buffers_written").unwrap_or(0) == 0
    {
        return Err(invalid("ETL lost data or completeness is unknown"));
    }
    let computer = required(&meta, "computer")?.clone();
    let events = match native_events {
        Some(events) => events,
        None => read_events(false)?,
    };
    if numeric(&meta, "provider_records") != Some(events.len() as u64) {
        return Err(invalid("provider replay and exported event counts disagree"));
    }
    let observations = normalize(&events, start..=end, &expected, input.root_pid, &image, input.session)?;
    let boot_id = boot_ids.into_iter().next().map(Json::from);
    let mut ci_export = Object::default();
    for (key, value) in [
        ("computer", computer.clone()),
        ("start", start_text.clone()),
        ("end", end_text.clone()),
        ("boot", boot_text.clone()),
    ] {
        ci_export.insert(key.into(), value);
    }
    if let Some(id) = &boot_id {
        ci_export.insert("boot_id".into(), id.clone());
    }
    let metadata_value = |key| meta.get(key).cloned().unwrap_or_default();
    for (key, value) in [
        ("source", "ci.xml.txt".into()),
        ("records", metadata_value("ci_records")),
        ("xpath", metadata_value("ci_xpath")),
        ("query_complete", true.into()),
        ("events_lost", metadata_value("ci_events_lost")),
        ("buffers_lost", metadata_value("ci_buffers_lost")),
        ("sha256", digest(ci.join("\n").as_bytes()).into()),
    ] {
        ci_export.insert(key.into(), value);
    }
    Ok(Output {
        computer,
        start: start_text,
        end: end_text,
        boot: boot_text,
        boot_id,
        capture: meta,
        ci_export: ci_export.into(),
        expected,
        processes: observations.processes,
        loads: observations.loads,
        unloads: observations.unloads,
        process_exits: observations.exits,
        unattributed_kernel_records: observations.gaps,
    })
}

/// Project Windows Event Log XML export into the legacy one-record-per-line file.
pub fn rendered_lines(xml: &str) -> Option<(Vec<u8>, usize)> {
    let document = Document::parse(xml).ok()?;
    let root = document.root_element();
    let mut output = Vec::new();
    let mut count = 0;
    for event in root.children().filter(roxmltree::Node::is_element) {
        if root.tag_name().name() != "Events" || !event.has_tag_name((super::browser_module_identity::NS, "Event")) {
            return None;
        }
        let line = xml.get(event.range())?;
        if line.contains(['\n', '\r']) {
            return None;
        }
        output.extend_from_slice(line.as_bytes());
        output.push(b'\n');
        count += 1;
    }
    (count != 0).then_some((output, count))
}

#[cfg(test)]
mod tests {
    #[test]
    fn projects_event_log_without_rewriting_event_xml() {
        let event = "<Event xmlns='http://schemas.microsoft.com/win/2004/08/events/event'><System /></Event>";
        let input = format!("\u{feff}<Events>\r\n{event}\r\n{event}\r\n</Events>");
        let (bytes, count) = super::rendered_lines(&input).unwrap();
        assert_eq!(count, 2);
        assert_eq!(bytes, format!("{event}\n{event}\n").as_bytes());
        assert!(super::rendered_lines(&input.replace("<System", "\n<System")).is_none());
        assert!(super::rendered_lines("<Events><Event/></Events>").is_none());
    }

    use super::*;

    pub(super) fn input() -> Input<'static> {
        Input {
            metadata: include_str!("../../../../tests/fixtures/collectors/browser_etw/capture.json"),
            kernel_etl: include_bytes!("../../../../tests/fixtures/collectors/browser_etw/kernel.etl"),
            ci_evtx: include_bytes!("../../../../tests/fixtures/collectors/browser_etw/ci.evtx"),
            kernel_xml: include_bytes!("../../../../tests/fixtures/collectors/browser_etw/kernel.xml.txt"),
            ci_xml: include_bytes!("../../../../tests/fixtures/collectors/browser_etw/ci.xml.txt"),
            expected: include_str!("../../../../tests/fixtures/collectors/browser_etw/expected.json"),
            root_pid: 10,
            browser_image: r"\Device\HarddiskVolume3\Browser\brave.exe",
            session: 1,
            native: None,
        }
    }

    #[test]
    fn recorded_cli_output() {
        let output = collect(input()).unwrap();
        assert_eq!(
            std::str::from_utf8(&output.legacy_bytes()),
            Ok(include_str!(
                "../../../../tests/fixtures/collectors/browser_etw/stdout.json"
            )),
        );
    }
}

#[cfg(test)]
#[path = "browser_etw_cases.rs"]
mod recorded_cases;
