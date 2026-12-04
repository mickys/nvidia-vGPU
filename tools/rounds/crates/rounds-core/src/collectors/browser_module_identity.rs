//! Replay same-boot browser module and Code Integrity identity evidence.

use super::replay_json::{Json, Object, object, python_bytes};
use regex::Regex;
use roxmltree::{Document, Node};
use serde::Serialize;
use sha2::{Digest, Sha256};
use std::collections::{BTreeMap, BTreeSet};

pub(super) const NS: &str = "http://schemas.microsoft.com/win/2004/08/events/event";
const PROVIDER: &str = "Microsoft-Windows-CodeIntegrity";
const MODULES: [&str; 5] = [
    "osvgpu-wddm-umd.dll",
    "osvgpu-shader-compiler.dll",
    "libvkd3d-shader-1.dll",
    "libgcc_s_seh-1.dll",
    "libwinpthread-1.dll",
];

pub struct Input<'a> {
    pub bundle: &'a str,
    pub ci_xml_lines: Option<&'a str>,
}

#[derive(Debug, Serialize)]
pub struct Output {
    processes: Vec<Json>,
    unattributed: Vec<Json>,
    expected_disk_inventory: Json,
    disk_observations: Json,
    capture: Json,
    boot: Json,
    ci_export: Json,
    pub ci_export_same_boot: bool,
    ci_records: Vec<Json>,
    process_exits: Json,
    unloads: Json,
    unattributed_kernel_records: Json,
    pub ci_input: &'static str,
}

impl Output {
    pub fn legacy_bytes(&self) -> Vec<u8> {
        python_bytes(self)
    }
}

#[derive(Debug, PartialEq, Eq)]
pub struct InvalidEvidence(pub String);

impl InvalidEvidence {
    pub fn legacy_stderr(&self) -> Vec<u8> {
        format!("incomplete or invalid evidence: {}\n", self.0).into_bytes()
    }
}

fn invalid(message: impl Into<String>) -> InvalidEvidence {
    InvalidEvidence(message.into())
}

fn required<'a>(row: &'a Json, key: &str) -> Result<&'a Json, InvalidEvidence> {
    row.get(key).ok_or_else(|| invalid(format!("'{key}'")))
}

fn str_field<'a>(row: &'a Json, key: &str) -> Result<&'a str, InvalidEvidence> {
    required(row, key)?
        .text()
        .ok_or_else(|| invalid(format!("expected text for {key}")))
}

fn num_field(row: &Json, key: &str) -> Result<u64, InvalidEvidence> {
    required(row, key)?
        .integer()
        .ok_or_else(|| invalid(format!("expected integer for {key}")))
}

fn get_array(row: &Json, key: &str) -> Json {
    row.get(key).cloned().unwrap_or_else(|| Vec::new().into())
}

fn array<'a>(row: &'a Json, key: &str) -> &'a [Json] {
    row.get(key).map_or(&[], Json::array)
}

pub(super) fn tick(text: &str) -> Result<i64, InvalidEvidence> {
    use std::sync::LazyLock;
    static TIME: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(
        r"\A([0-9]{4})-([0-9]{2})-([0-9]{2}).([0-9]{2}):([0-9]{2}):([0-9]{2})(?:[.,]([0-9]+))?(Z|([+-])([0-9]{2})(?::?([0-9]{2}))?)?\z"
    ).unwrap()
    });
    let captures = TIME
        .captures(text)
        .ok_or_else(|| invalid(format!("Invalid isoformat string: '{text}'")))?;
    let number = |i| captures.get(i).map_or(0, |m| m.as_str().parse::<i64>().unwrap());
    let [year, month, day, hour, minute, second] = [1, 2, 3, 4, 5, 6].map(number);
    let leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    let days = [31, 28 + i64::from(leap), 31, 30, 31, 30, 31, 31, 30, 31, 30, 31];
    if year == 0
        || !(1..=12).contains(&month)
        || !(1..=days[month as usize - 1]).contains(&day)
        || hour >= 24
        || minute >= 60
        || second >= 60
    {
        return Err(invalid(format!("Invalid isoformat string: '{text}'")));
    }
    if captures.get(8).is_none() {
        return Err(invalid("timestamp requires an explicit UTC offset"));
    }
    let previous = year - 1;
    let days = previous * 365 + previous / 4 - previous / 100
        + previous / 400
        + days[..month as usize - 1].iter().sum::<i64>()
        + day
        - 1;
    let offset = (number(10) * 60 + number(11))
        * if captures.get(9).is_some_and(|m| m.as_str() == "-") {
            -1
        } else {
            1
        };
    let fraction = captures.get(7).map_or("", |m| m.as_str());
    let ticks = fraction
        .bytes()
        .take(7)
        .chain(std::iter::repeat(b'0'))
        .take(7)
        .fold(0, |value, digit| value * 10 + i64::from(digit - b'0'));
    Ok(((days * 24 + hour) * 3600 + (minute - offset) * 60 + second) * 10_000_000 + ticks)
}

fn time(row: &Json, key: &str) -> Result<i64, InvalidEvidence> {
    tick(str_field(row, key)?)
}

fn valid_hash(value: Option<&Json>) -> bool {
    value
        .and_then(Json::text)
        .is_some_and(|hash| hash.len() == 64 && hash.bytes().all(|b| b.is_ascii_hexdigit()))
}

fn path(value: &str) -> Result<String, InvalidEvidence> {
    let lower = value.to_ascii_lowercase();
    if !lower.starts_with("\\device\\") {
        return Err(invalid("expected a full NT device path"));
    }
    if lower.contains('/') || lower[1..].split('\\').any(|part| matches!(part, "" | "." | "..")) {
        return Err(invalid(format!("noncanonical NT device path: {value}")));
    }
    Ok(lower)
}

fn basename(value: &str) -> &str {
    value.rsplit(['\\', '/']).next().unwrap_or(value)
}

fn activity(value: &str) -> Option<String> {
    let lower = value.to_ascii_lowercase();
    let value = lower
        .trim_start_matches("urn:")
        .trim_start_matches("uuid:")
        .trim_matches(['{', '}'])
        .replace('-', "");
    (value.len() == 32 && value.bytes().all(|b| b.is_ascii_hexdigit()) && value.bytes().any(|b| b != b'0'))
        .then_some(value)
}

pub(super) fn child<'a, 'input>(node: Node<'a, 'input>, name: &str) -> Option<Node<'a, 'input>> {
    node.children().find(|child| child.has_tag_name((NS, name)))
}

pub(super) fn child_text<'a>(node: Node<'a, '_>, name: &str) -> Option<&'a str> {
    child(node, name)?.text()
}

#[derive(Debug)]
struct CiRecord {
    id: u64,
    record: u64,
    instant: i64,
    computer: String,
    activity: String,
    data: Json,
}

// Python's str.strip also treats U+001F as whitespace.
fn ci_line_is_blank(line: &str) -> bool {
    line.trim_matches(|ch: char| ch.is_whitespace() || ch == '\x1f')
        .is_empty()
}

fn ci_records(lines: &[&str]) -> Result<Vec<CiRecord>, InvalidEvidence> {
    let mut records = Vec::new();
    let mut seen = BTreeSet::new();
    for (index, line) in lines.iter().enumerate() {
        if ci_line_is_blank(line) {
            continue;
        }
        let doc = Document::parse(line).map_err(|error| match error {
            roxmltree::Error::UnclosedRootNode => {
                // A truncated start tag can also leave the root unclosed.
                let (prefix, message) = match line.rsplit_once(['<', '>']) {
                    Some((prefix, suffix)) if line.as_bytes()[prefix.len()] == b'<' && !suffix.is_empty() => {
                        (prefix, "unclosed token")
                    }
                    _ => (*line, "no element found"),
                };
                invalid(format!("{message}: line 1, column {}", prefix.chars().count()))
            }
            _ => invalid(error.to_string()),
        })?;
        let root = doc.root_element();
        let system = child(root, "System")
            .filter(|_| root.has_tag_name((NS, "Event")))
            .ok_or_else(|| invalid("expected Windows Event XML"))?;
        if child_text(system, "Channel") != Some("Microsoft-Windows-CodeIntegrity/Operational")
            || child(system, "Provider").and_then(|node| node.attribute("Name")) != Some(PROVIDER)
        {
            return Err(invalid("unexpected Code Integrity provider or channel"));
        }
        let stamp = child(system, "TimeCreated")
            .and_then(|node| node.attribute("SystemTime"))
            .ok_or_else(|| invalid("'SystemTime'"))?;
        let instant = tick(stamp)?;
        let integer = |value: Option<&str>, key| {
            value
                .and_then(|s| s.parse::<u64>().ok())
                .ok_or_else(|| invalid(format!("invalid CI {key}")))
        };
        let id = integer(child_text(system, "EventID"), "EventID")?;
        let record = integer(child_text(system, "EventRecordID"), "EventRecordID")?;
        let computer = child_text(system, "Computer").ok_or_else(|| invalid("missing CI computer"))?;
        let activity = child(system, "Correlation")
            .and_then(|node| node.attribute("ActivityID"))
            .unwrap_or("")
            .to_lowercase();
        let host = computer.to_lowercase();
        if !seen.insert((host.clone(), record)) {
            return Err(invalid(format!("duplicate CI record: ('{host}', {record})")));
        }
        if !matches!(id, 3033 | 3089) {
            continue;
        }
        let mut fields = Object::default();
        for entry in child(root, "EventData")
            .into_iter()
            .flat_map(|node| node.children())
            .filter(|node| node.has_tag_name((NS, "Data")))
        {
            let name = entry.attribute("Name").ok_or_else(|| invalid("'Name'"))?;
            if fields.iter().any(|(key, _)| key == name) {
                return Err(invalid(format!("duplicate CI field: {name}")));
            }
            fields.insert(name.into(), entry.text().map_or(Json::Null, Json::from));
        }
        let fields = Json::from(fields);
        let mut data = Object::default();
        for (key, value) in [
            ("id", id.into()),
            ("record", record.into()),
            ("computer", computer.into()),
            ("utc", stamp.into()),
            ("source_line", ((index + 1) as u64).into()),
            ("activity", activity.clone().into()),
            ("fields", fields.clone()),
        ] {
            data.insert(key.into(), value);
        }
        for (key, tag) in [("boot", "Boot"), ("boot_id", "BootId")] {
            let system_value = child_text(system, tag);
            let event_value = fields.get(tag).and_then(Json::text);
            if let (Some(a), Some(b)) = (system_value, event_value) {
                let different = if key == "boot" { tick(a)? != tick(b)? } else { a != b };
                if !a.is_empty() && !b.is_empty() && different {
                    return Err(invalid(format!("conflicting {key} on CI XML line {}", index + 1)));
                }
            }
            if let Some(value) = system_value.filter(|value| !value.is_empty()).or(event_value) {
                data.insert(key.into(), value.into());
            }
        }
        if id == 3033 {
            let pid = integer(
                child(system, "Execution").and_then(|node| node.attribute("ProcessID")),
                "ProcessID",
            )?;
            data.insert("pid".into(), pid.into());
            for key in [
                "FileNameBuffer",
                "ProcessNameBuffer",
                "RequestedPolicy",
                "ValidatedPolicy",
                "Status",
            ] {
                if !fields.get(key).is_some_and(Json::truthy) {
                    return Err(invalid(format!("missing CI 3033 field: {key}")));
                }
            }
        }
        records.push(CiRecord {
            id,
            record,
            instant,
            computer: host,
            activity,
            data: data.into(),
        });
    }
    Ok(records)
}

fn lost(row: &Json) -> bool {
    ["events_lost", "buffers_lost"].into_iter().any(|key| {
        row.get(key)
            .is_some_and(|v| v != &Json::Null && v.integer() != Some(0) && v != &Json::Bool(false))
    })
}

fn capture_identity(
    bundle: &Json,
    ci: &[CiRecord],
    raw: Option<&[&str]>,
    computer: &str,
    start: i64,
    end: i64,
) -> Result<bool, InvalidEvidence> {
    let export = bundle.get("ci_export").filter(|v| **v != Json::Null);
    let rows = std::iter::once(bundle)
        .chain(
            [
                "processes",
                "loads",
                "unloads",
                "disk",
                "process_exits",
                "unattributed_kernel_records",
            ]
            .into_iter()
            .flat_map(|key| array(bundle, key)),
        )
        .chain(bundle.get("capture"))
        .chain(export)
        .chain(ci.iter().filter(|row| row.computer == computer).map(|row| &row.data));
    let mut boots = BTreeSet::new();
    let mut boot_ids = BTreeSet::new();
    for row in rows {
        if row.get("boot").is_some() {
            boots.insert(time(row, "boot")?);
        }
        if let Some(id) = row.get("boot_id") {
            boot_ids.insert(
                id.text()
                    .filter(|s| !s.trim().is_empty())
                    .ok_or_else(|| invalid("invalid boot identifier"))?,
            );
        }
        if row.get("computer").is_some() && str_field(row, "computer")?.to_lowercase() != computer {
            return Err(invalid("mixed computer in normalized evidence"));
        }
    }
    if boots.len() > 1 || boot_ids.len() > 1 {
        return Err(invalid("explicitly mixed boot evidence"));
    }
    if boots.first().is_some_and(|value| *value > start) {
        return Err(invalid("capture predates its boot"));
    }
    let (Some(export), Some(lines)) = (export, raw) else {
        return Ok(false);
    };
    if !valid_hash(export.get("sha256"))
        || str_field(export, "sha256")?.to_ascii_lowercase() != format!("{:x}", Sha256::digest(lines.join("\n")))
        || num_field(export, "records")? != lines.iter().filter(|line| !ci_line_is_blank(line)).count() as u64
        || str_field(export, "computer")?.to_lowercase() != computer
        || time(export, "start")? != start
        || time(export, "end")? != end
        || ci
            .iter()
            .any(|row| row.computer != computer || !(start..=end).contains(&row.instant))
    {
        return Err(invalid("CI file disagrees with the capture export envelope"));
    }
    Ok(bundle.get("boot").is_some()
        && export.get("boot").is_some()
        && export.get("query_complete") == Some(&Json::Bool(true)))
}

struct Process<'a> {
    key: &'a str,
    entry: &'a Json,
    pid: u64,
    first: i64,
    last: i64,
    image: String,
    basis: &'a str,
}

fn processes(bundle: &Json, start: i64, end: i64) -> Result<Vec<Process<'_>>, InvalidEvidence> {
    let (mut keys, mut births, mut boundaries) = (BTreeSet::new(), BTreeSet::new(), BTreeSet::new());
    let mut lifetimes = BTreeMap::<_, Vec<_>>::new();
    let mut processes = Vec::new();
    let incomplete = bundle
        .get("capture")
        .is_some_and(|row| row.get("size_limited") == Some(&Json::Bool(true)) || lost(row));
    for entry in required(bundle, "processes")?.array() {
        let key = str_field(entry, "key")?;
        let pid = num_field(entry, "pid")?;
        let (first, last) = (time(entry, "first")?, time(entry, "last")?);
        let basis = str_field(entry, "basis")?;
        if key.is_empty()
            || !keys.insert(key)
            || pid == 0
            || !(start <= first && first <= last && last <= end)
            || !matches!(str_field(entry, "role")?, "gpu" | "candidate")
            || !matches!(basis, "lifetime" | "observations")
        {
            return Err(invalid(format!("invalid process observation: {key}")));
        }
        if basis == "lifetime" {
            if incomplete {
                return Err(invalid("traced lifetime from a known incomplete kernel capture"));
            }
            let birth = entry.get("create_time").and_then(Json::text).unwrap_or("");
            let start_line = entry.get("start_line").and_then(Json::integer).unwrap_or(0);
            let stop_line = entry.get("stop_line").and_then(Json::integer).unwrap_or(0);
            if bundle.get("boot").is_none()
                || birth.trim().is_empty()
                || first >= last
                || start_line == 0
                || stop_line == 0
                || start_line == stop_line
                || !births.insert((pid, birth))
            {
                return Err(invalid(format!(
                    "missing or duplicate traced birth/stop identity: {key}"
                )));
            }
            if !boundaries.insert(start_line) || !boundaries.insert(stop_line) {
                return Err(invalid(format!("reused traced boundary record: {key}")));
            }
            lifetimes.entry(pid).or_default().push((first, last));
        }
        processes.push(Process {
            key,
            entry,
            pid,
            first,
            last,
            image: path(str_field(entry, "image")?)?,
            basis,
        });
    }
    for (pid, ranges) in &mut lifetimes {
        ranges.sort_unstable();
        if ranges.windows(2).any(|pair| pair[0].1 >= pair[1].0) {
            return Err(invalid(format!("overlapping traced lifetimes for PID {pid}")));
        }
    }
    Ok(processes)
}

fn owner(processes: &[Process<'_>], pid: u64, stamp: i64, image: &str, record: &Json) -> (Option<usize>, Vec<Json>) {
    let candidates: Vec<_> = processes
        .iter()
        .enumerate()
        .filter(|(_, row)| row.pid == pid && (row.first..=row.last).contains(&stamp))
        .collect();
    let matched = match candidates.as_slice() {
        [(index, row)]
            if row.image == image
                && record
                    .get("create_time")
                    .is_none_or(|value| Some(value) == row.entry.get("create_time"))
                && record
                    .get("process_key")
                    .is_none_or(|value| value.text() == Some(row.key)) =>
        {
            Some(*index)
        }
        _ => None,
    };
    (matched, candidates.iter().map(|(_, row)| row.key.into()).collect())
}

fn same_boot(bundle: &Json, rows: &[&CiRecord]) -> bool {
    let boot = time(bundle, "boot").ok();
    let id = bundle.get("boot_id");
    (boot.is_some() && rows.iter().all(|row| time(&row.data, "boot").ok() == boot))
        || (id.is_some() && rows.iter().all(|row| row.data.get("boot_id") == id))
}

fn mapped_identity(load: &Json, expected: Option<&str>) -> Result<&'static str, InvalidEvidence> {
    let Some(identity) = load.get("identity").filter(|value| **value != Json::Null) else {
        return Ok("unverified");
    };
    let kind = str_field(identity, "kind")?;
    if !matches!(kind, "mapped-file" | "mapped-bytes")
        || !valid_hash(identity.get("sha256"))
        || !required(identity, "source")?.truthy()
    {
        return Err(invalid("invalid mapped image identity evidence"));
    }
    Ok(match (kind, expected) {
        ("mapped-bytes", _) => "mapped-bytes-measured",
        (_, None) => "alternate-mapped-file-hash-observed",
        (_, Some(hash)) if str_field(identity, "sha256")?.eq_ignore_ascii_case(hash) => "mapped-file-hash-matches",
        _ => "mapped-file-hash-mismatch",
    })
}

type ModuleLoad<'a> = (String, &'a Json, &'static str);

#[derive(Default)]
struct Observations<'a> {
    loads: BTreeMap<String, Vec<ModuleLoad<'a>>>,
    denials: Vec<Json>,
    other_paths: Vec<Json>,
}

pub fn collect(input: Input<'_>) -> Result<Output, InvalidEvidence> {
    let bundle: Json = serde_json::from_str(input.bundle.strip_prefix('\u{feff}').unwrap_or(input.bundle))
        .map_err(|error| invalid(error.to_string()))?;
    let raw: Option<Vec<_>> = input
        .ci_xml_lines
        .map(|text| super::split_lines(text.strip_prefix('\u{feff}').unwrap_or(text)).collect());
    let ci = ci_records(raw.as_deref().unwrap_or(&[]))?;
    let (start, end) = (time(&bundle, "start")?, time(&bundle, "end")?);
    let computer = str_field(&bundle, "computer")?.to_lowercase();
    if start >= end || computer.is_empty() {
        return Err(invalid("invalid capture window or computer"));
    }
    let boot_bound = capture_identity(&bundle, &ci, raw.as_deref(), &computer, start, end)?;
    let expected = required(&bundle, "expected")?
        .object()
        .ok_or_else(|| invalid("expected exact UMD, compiler and all three dependency paths"))?;
    let paths = expected
        .iter()
        .map(|(name, row)| Ok((name, path(str_field(row, "path")?)?)))
        .collect::<Result<BTreeMap<_, _>, InvalidEvidence>>()?;
    if paths.len() != MODULES.len()
        || MODULES
            .iter()
            .any(|name| paths.get(name).is_none_or(|value| basename(value) != *name))
    {
        return Err(invalid("expected exact UMD, compiler and all three dependency paths"));
    }
    if expected.iter().any(|(_, row)| !valid_hash(row.get("sha256"))) {
        return Err(invalid("expected SHA-256 for every module"));
    }
    let hashes: BTreeMap<_, _> = expected
        .iter()
        .map(|(name, row)| (name, row.get("sha256").unwrap().text().unwrap().to_ascii_lowercase()))
        .collect();
    let processes = processes(&bundle, start, end)?;
    let mut evidence: Vec<_> = (0..processes.len()).map(|_| Observations::default()).collect();
    let mut orphans = Vec::new();
    let mut disk = BTreeMap::<_, Vec<Json>>::new();
    for row in array(&bundle, "disk") {
        if !(start..=end).contains(&time(row, "utc")?)
            || !valid_hash(row.get("sha256"))
            || !required(row, "signature")?.truthy()
        {
            return Err(invalid("invalid disk observation"));
        }
        disk.entry(path(str_field(row, "path")?)?)
            .or_default()
            .push(row.clone());
    }
    let inventory = |module: &str, name: &str| {
        let rows = disk.get(module).map_or(&[][..], Vec::as_slice);
        let status = match rows {
            [] => "unobserved",
            [row]
                if row
                    .get("sha256")
                    .unwrap()
                    .text()
                    .unwrap()
                    .eq_ignore_ascii_case(&hashes[name]) =>
            {
                "matches"
            }
            [_] => "mismatch",
            _ => "ambiguous",
        };
        (status, rows.to_vec())
    };
    for load in array(&bundle, "loads") {
        let kind = str_field(load, "kind")?;
        if !matches!(kind, "image-load" | "live-module") || !required(load, "source")?.truthy() {
            return Err(invalid("expected positive module observation with source"));
        }
        let stamp = time(load, "utc")?;
        let image = path(str_field(load, "image")?)?;
        let module = path(str_field(load, "path")?)?;
        let name = basename(&module);
        let Some(expected_path) = paths.get(name) else { continue };
        let identity = mapped_identity(load, (module == *expected_path).then(|| hashes[name].as_str()))?;
        let (owner, matches) = owner(&processes, num_field(load, "pid")?, stamp, &image, load);
        if let Some(index) = owner {
            if kind == "live-module"
                && processes[index].basis == "lifetime"
                && !["create_time", "process_key"]
                    .into_iter()
                    .any(|key| load.get(key).is_some_and(Json::truthy))
            {
                orphans.push(object!(
                    "load" => load.clone(), "matches" => matches, "mapped_identity" => identity,
                    "reason" => "snapshot-process-birth-unverified",
                ));
            } else {
                evidence[index]
                    .loads
                    .entry(name.into())
                    .or_default()
                    .push((module, load, identity));
            }
        } else {
            orphans.push(object!("load" => load.clone(), "matches" => matches, "mapped_identity" => identity));
        }
    }

    let scoped: Vec<_> = ci
        .iter()
        .filter(|row| row.computer == computer && (start..=end).contains(&row.instant))
        .collect();
    let ci_loss = bundle.get("ci_export").is_some_and(lost);
    let mut groups = BTreeMap::<_, Vec<_>>::new();
    for &event in &scoped {
        if let Some(activity) = activity(&event.activity) {
            groups.entry(activity).or_default().push(event);
        }
    }
    for event in scoped.into_iter().filter(|event| event.id == 3033) {
        let fields = required(&event.data, "fields")?;
        let filename = str_field(fields, "FileNameBuffer")?;
        let name = basename(filename).to_lowercase();
        let Some(expected) = paths.get(name.as_str()) else {
            continue;
        };
        let process_name = str_field(fields, "ProcessNameBuffer")?;
        let (module, image) = (path(filename)?, path(process_name)?);
        let group = activity(&event.activity)
            .and_then(|key| groups.get(&key))
            .map_or(&[][..], Vec::as_slice);
        let peers: Vec<_> = group.iter().copied().filter(|peer| peer.id == 3089).collect();
        let signature_join = if peers.is_empty() {
            "unobserved"
        } else if group.iter().filter(|peer| peer.id == 3033).count() != 1 {
            "ambiguous-activity"
        } else if ci_loss {
            "capture-loss"
        } else if boot_bound || same_boot(&bundle, group) {
            "joined"
        } else {
            "boot-unverified"
        };
        let pid = num_field(&event.data, "pid")?;
        let (owner, matches) = owner(&processes, pid, event.instant, &image, &event.data);
        let mut association = owner.map_or("unattributed", |index| processes[index].basis);
        if association == "lifetime" && !(boot_bound || same_boot(&bundle, &[event])) {
            association = "lifetime-window-boot-unverified";
        }
        let peer_ids: Vec<_> = peers.iter().map(|peer| peer.record.into()).collect();
        let joined = signature_join == "joined";
        let rejection = object!(
            "record" => event.record, "pid" => pid, "utc" => required(&event.data, "utc")?.clone(),
            "module" => filename, "image" => process_name, "path_matches_expected" => module == *expected,
            "activity_id" => event.activity.as_str(), "requested_policy" => required(fields, "RequestedPolicy")?.clone(),
            "validated_policy" => required(fields, "ValidatedPolicy")?.clone(), "status" => required(fields, "Status")?.clone(),
            "association" => association, "signature_join" => signature_join,
            "unjoined_signature_record_ids" => if joined { Vec::new() } else { peer_ids.clone() },
            "signature_record_ids" => if joined { peer_ids } else { Vec::new() },
            "signature_event_fields" => if joined { peers.iter().map(|peer| peer.data.get("fields").unwrap().clone()).collect() } else { Vec::new() },
        );
        match owner {
            Some(index) if module == *expected => evidence[index].denials.push(rejection),
            Some(index) => evidence[index].other_paths.push(rejection),
            None => orphans.push(object!("denial" => rejection, "matches" => matches)),
        }
    }

    let mut result = Vec::new();
    for (process, observations) in processes.into_iter().zip(evidence) {
        let mut modules = Object::default();
        for name in MODULES {
            let loads = observations.loads.get(name).map_or(&[][..], Vec::as_slice);
            let loaded: BTreeSet<_> = loads.iter().map(|(module, _, _)| module.as_str()).collect();
            let expected = paths[name].as_str();
            let (disk, disk_rows) = if loaded.contains(expected) {
                inventory(expected, name)
            } else {
                ("unobserved", Vec::new())
            };
            let status = if loaded.len() > 1 {
                "ambiguous-paths"
            } else if loaded.contains(expected) {
                "expected-path"
            } else if !loaded.is_empty() {
                "different-path"
            } else {
                "unobserved"
            };
            let observed: Vec<_> = loaded
                .into_iter()
                .map(|path| {
                    let (status, observations) = inventory(path, name);
                    object!("path" => path, "status" => status, "observations" => observations)
                })
                .collect();
            modules.insert(
                name.into(),
                object!(
                    "load" => status, "association" => if loads.is_empty() { "unobserved" } else { process.basis },
                    "events" => loads.iter().map(|(_, load, _)| (*load).clone()).collect::<Vec<_>>(),
                    "mapped_identity" => loads.iter().map(|(_, _, identity)| (*identity).into()).collect::<Vec<Json>>(),
                    "observed_path_inventory" => observed, "disk" => disk, "disk_observations" => disk_rows,
                ),
            );
        }
        let assessment = if observations.denials.is_empty() {
            "no-correlated-expected-file-rejection-observed"
        } else if process.basis == "observations" {
            "expected-file-rejection-in-observation-span"
        } else if observations
            .denials
            .iter()
            .any(|row| row.get("association").and_then(Json::text) == Some("lifetime"))
        {
            "expected-file-rejection-in-traced-lifetime"
        } else {
            "expected-file-rejection-in-lifetime-window-boot-unverified"
        };
        result.push(object!(
            "process" => process.entry.clone(), "modules" => modules, "ci_denials" => observations.denials,
            "ci_other_path_denials" => observations.other_paths, "ci_assessment" => assessment,
        ));
    }
    let mut expected_inventory = Object::default();
    for name in MODULES {
        let module = paths[name].as_str();
        let (status, observations) = inventory(module, name);
        expected_inventory.insert(
            name.into(),
            object!(
                "path" => module, "status" => status, "observations" => observations,
                "expected_media_sha256" => hashes[name].clone(),
            ),
        );
    }
    Ok(Output {
        processes: result,
        unattributed: orphans,
        expected_disk_inventory: expected_inventory.into(),
        disk_observations: get_array(&bundle, "disk"),
        capture: bundle.get("capture").cloned().unwrap_or_default(),
        boot: bundle.get("boot").cloned().unwrap_or_default(),
        ci_export: bundle.get("ci_export").cloned().unwrap_or_default(),
        ci_export_same_boot: boot_bound,
        ci_input: if raw.is_none() {
            "unavailable"
        } else if ci.is_empty() {
            "supplied-no-3033-or-3089"
        } else {
            "supplied"
        },
        ci_records: ci.into_iter().map(|row| row.data).collect(),
        process_exits: get_array(&bundle, "process_exits"),
        unloads: get_array(&bundle, "unloads"),
        unattributed_kernel_records: get_array(&bundle, "unattributed_kernel_records"),
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn recorded_cli_output() {
        let output = collect(Input {
            bundle: include_str!("../../../../tests/fixtures/collectors/browser_module_identity/bundle.json"),
            ci_xml_lines: Some(include_str!(
                "../../../../tests/fixtures/collectors/browser_module_identity/ci.xml-lines"
            )),
        })
        .unwrap();
        assert_eq!(
            std::str::from_utf8(&output.legacy_bytes()),
            Ok(include_str!(
                "../../../../tests/fixtures/collectors/browser_module_identity/stdout.json"
            )),
        );
    }
}

#[cfg(test)]
#[path = "browser_module_identity_cases.rs"]
mod recorded_cases;
