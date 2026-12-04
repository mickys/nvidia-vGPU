//! Replay operands and allocation lifetimes from a retained Present export.

use regex::Regex;
use serde::{Serialize, Serializer, ser::SerializeMap};
use serde_json::{Value, json};
use std::collections::{BTreeMap, BTreeSet};

pub struct Input<'a> {
    pub markers: &'a [u8],
    pub records: &'a [u8],
}

#[derive(Debug, PartialEq, Eq)]
pub struct InvalidExport(pub String);

impl InvalidExport {
    pub fn legacy_stderr(&self) -> Vec<u8> {
        format!("{}\n", self.0).into_bytes()
    }
}

fn invalid(message: impl Into<String>) -> InvalidExport {
    InvalidExport(message.into())
}

#[derive(Debug, Serialize)]
pub struct Output {
    status: &'static str,
    requests: Vec<Request>,
    source_identity_pairs: Vec<SourceIdentityPair>,
    allocation_lifetimes: AllocationLifetimes,
    legacy_allocations: Vec<Event>,
    outside_request_windows: Vec<Event>,
}

impl Output {
    pub fn legacy_bytes(&self) -> Vec<u8> {
        let mut bytes = serde_json::to_vec_pretty(self).expect("report contains only JSON data");
        bytes.push(b'\n');
        bytes
    }
}

#[derive(Debug, Serialize)]
pub struct Request {
    pub phase: i64,
    pub pid: i64,
    pub tid: i64,
    pub qpc: [i64; 2],
    pub records: Vec<Event>,
    pub first_umd_candidate: Option<usize>,
    pub synchronous_kmd_candidate: Option<usize>,
}

#[derive(Debug, Serialize)]
pub struct SourceIdentityPair {
    pub request_line: usize,
    pub identity_line: usize,
    pub instance: String,
    pub start_id: u64,
}

#[derive(Debug, Serialize)]
pub struct AllocationLifetimes {
    pub calls: Vec<AllocationCall>,
    pub live_open_identities: Vec<OpenIdentity>,
    pub present_join: &'static str,
}

#[derive(Debug, Serialize)]
pub struct AllocationCall {
    pub adapter_id: u64,
    pub call_id: u64,
    pub operation: u64,
    pub accepted: bool,
    pub lines: Vec<usize>,
}

#[derive(Debug, Serialize)]
pub struct OpenIdentity {
    pub adapter_id: u64,
    pub allocation_id: u64,
    pub device_id: u64,
    pub open_line: usize,
}

// Keep the script's field order, including for the variant-specific payloads.
#[derive(Clone, Debug)]
enum Field {
    Scalar(Value),
    Object(Fields),
}

impl Serialize for Field {
    fn serialize<S: Serializer>(&self, serializer: S) -> Result<S::Ok, S::Error> {
        match self {
            Self::Scalar(value) => value.serialize(serializer),
            Self::Object(value) => value.serialize(serializer),
        }
    }
}

#[derive(Clone, Debug, Default)]
struct Fields(Vec<(&'static str, Field)>);

impl Fields {
    fn add(&mut self, key: &'static str, value: impl Into<Value>) {
        self.0.push((key, Field::Scalar(value.into())));
    }

    fn extend(&mut self, keys: &'static str, values: impl IntoIterator<Item = impl Into<Value>>) {
        for (key, value) in keys.split_ascii_whitespace().zip(values) {
            self.add(key, value);
        }
    }

    fn object(&mut self, key: &'static str, value: Self) {
        self.0.push((key, Field::Object(value)));
    }

    fn field(&self, key: &str) -> &Field {
        &self.0.iter().find(|(name, _)| *name == key).expect("known field").1
    }

    fn value(&self, key: &str) -> &Value {
        match self.field(key) {
            Field::Scalar(value) => value,
            Field::Object(_) => unreachable!("expected scalar"),
        }
    }

    fn nested(&self, key: &str) -> &Self {
        match self.field(key) {
            Field::Object(value) => value,
            Field::Scalar(_) => unreachable!("expected operand"),
        }
    }

    fn num(&self, key: &str) -> u64 {
        self.value(key).as_u64().unwrap_or_default()
    }

    fn tick(&self, key: &str) -> i64 {
        self.value(key).as_i64().unwrap_or_default()
    }
}

impl Serialize for Fields {
    fn serialize<S: Serializer>(&self, serializer: S) -> Result<S::Ok, S::Error> {
        let mut map = serializer.serialize_map(Some(self.0.len()))?;
        for (key, value) in &self.0 {
            map.serialize_entry(key, value)?;
        }
        map.end()
    }
}

#[derive(Clone, Debug, Serialize)]
#[serde(transparent)]
pub struct Event(Fields);

impl Event {
    fn kind(&self) -> &str {
        self.0.value("kind").as_str().expect("event kind")
    }

    fn line(&self) -> usize {
        self.0.num("line") as usize
    }

    fn span(&self) -> [i64; 2] {
        let ticks = self.0.value("qpc");
        [
            ticks[0].as_i64().unwrap_or_default(),
            ticks[1].as_i64().unwrap_or_default(),
        ]
    }

    fn inside(&self, pid: i64, tid: i64, [begin, end]: [i64; 2]) -> bool {
        if matches!(self.kind(), "SOURCE_IDENTITY" | "ALLOCATION" | "ALLOCATION_V1") {
            return false;
        }
        let [a, b] = self.span();
        self.0.tick("pid") == pid && self.0.tick("tid") == tid && begin <= a && a <= b && b <= end
    }
}

struct Payload(Vec<u8>);

impl Payload {
    fn parse(text: &str, size: usize) -> Result<Self, InvalidExport> {
        let mut bytes = Vec::new();
        let data = text.as_bytes();
        let mut offset = 0;
        while offset < data.len() {
            if data[offset].is_ascii_whitespace() {
                offset += 1;
                continue;
            }
            let byte = data
                .get(offset..offset + 2)
                .and_then(|pair| std::str::from_utf8(pair).ok())
                .and_then(|pair| u8::from_str_radix(pair, 16).ok())
                .filter(|_| data[offset].is_ascii_hexdigit() && data[offset + 1].is_ascii_hexdigit())
                .ok_or_else(|| {
                    invalid(format!(
                        "non-hexadecimal number found in fromhex() arg at position {}",
                        offset + usize::from(data[offset].is_ascii_hexdigit())
                    ))
                })?;
            bytes.push(byte);
            offset += 2;
        }
        if bytes.len() != size {
            return Err(invalid(format!("unpack requires a buffer of {size} bytes")));
        }
        Ok(Self(bytes))
    }

    fn word(&self, at: usize) -> u32 {
        u32::from_le_bytes(self.0[at..at + 4].try_into().unwrap())
    }

    fn wide(&self, at: usize) -> u64 {
        u64::from_le_bytes(self.0[at..at + 8].try_into().unwrap())
    }

    fn short(&self, at: usize) -> u16 {
        u16::from_le_bytes(self.0[at..at + 2].try_into().unwrap())
    }

    fn rect(&self, at: usize) -> Value {
        json!([at, at + 4, at + 8, at + 12].map(|i| self.word(i) as i32))
    }
}

fn decimal(text: &str) -> Result<i64, InvalidExport> {
    text.parse()
        .map_err(|_| invalid(format!("invalid literal for int() with base 10: '{text}'")))
}

fn hex(text: &str) -> Result<u64, InvalidExport> {
    u64::from_str_radix(text.trim_start_matches("0x").trim_start_matches("0X"), 16)
        .map_err(|_| invalid(format!("invalid literal for int() with base 16: '{text}'")))
}

fn integers(text: &str, count: usize) -> Result<Vec<Value>, InvalidExport> {
    let values = text
        .split(',')
        .map(|part| {
            if part.starts_with("0x") {
                hex(part).map(Value::from)
            } else {
                decimal(part).map(Value::from)
            }
        })
        .collect::<Result<Vec<_>, _>>()?;
    if values.len() != count {
        return Err(invalid(format!("expected {count} fields in {text}")));
    }
    Ok(values)
}

fn umd(payload: &str, out: &mut Fields) -> Result<(), InvalidExport> {
    let mut columns = payload.split_whitespace();
    let version = columns.next();
    let mut fields = BTreeMap::new();
    for column in columns {
        let (key, value) = column
            .split_once('=')
            .ok_or_else(|| invalid("unsupported UMD payload"))?;
        if fields.insert(key, value).is_some() {
            return Err(invalid("unsupported UMD payload"));
        }
    }
    if version != Some("osvgpu-present-v2") || fields.len() != 14 ||
        !"callback qpc hr flags sub src dst runtime_called dst_rect_present dst_rect dst_requested alloc bytes gpu_va"
            .split_ascii_whitespace().all(|key| fields.contains_key(key))
    {
        return Err(invalid("unsupported UMD payload"));
    }
    let callback = fields["callback"];
    if !matches!(callback, "Blt" | "Present") {
        return Err(invalid("unsupported UMD callback"));
    }
    out.add("callback", callback);
    out.add("qpc", integers(fields["qpc"], 2)?);
    out.add("hr", hex(fields["hr"])?);
    out.add("flags", hex(fields["flags"])?);
    let subresource = integers(fields["sub"], 2)?;
    out.add("subresource", subresource.clone());
    for name in ["runtime_called", "dst_rect_present", "dst_requested"] {
        let value = match fields[name] {
            "0" => false,
            "1" => true,
            _ => return Err(invalid(format!("invalid {name}"))),
        };
        out.add(name, value);
    }
    let rect = integers(fields["dst_rect"], 4)?;
    out.add(
        "dst_rect",
        if out.value("dst_rect_present") == &json!(true) {
            json!(rect)
        } else {
            Value::Null
        },
    );
    for (index, side) in ["src", "dst"].into_iter().enumerate() {
        let mut operand = Fields::default();
        operand.extend(
            "width height pitch format layout pitch_origin",
            integers(&fields[side].replace('x', ","), 6)?,
        );
        for name in ["alloc", "bytes", "gpu_va"] {
            operand.add(name, integers(fields[name], 2)?[index].clone());
        }
        out.object(side, operand);
    }
    let src = out.nested("src");
    if callback == "Blt" && subresource[0] == 0 && src.value("width") != &json!(0) {
        out.add(
            "implied_src_rect",
            json!([
                json!(0),
                json!(0),
                src.value("width").clone(),
                src.value("height").clone()
            ]),
        );
    }
    Ok(())
}

fn kmd(payload: &str, out: &mut Fields) -> Result<(), InvalidExport> {
    let data = Payload::parse(payload, 160)?;
    out.extend(
        "sequence flags status src_count dst_count subrect_count first emitted",
        (16..48).step_by(4).map(|i| data.word(i)),
    );
    out.add("qpc", json!([data.wide(0) as i64, data.wide(8) as i64]));
    out.add("src_rect", data.rect(48));
    out.add("dst_rect", data.rect(64));
    out.add(
        "first_emitted_rect",
        if data.word(44) == 0 { Value::Null } else { data.rect(80) },
    );
    for (index, side) in [(96, "src"), (128, "dst")] {
        let mut operand = Fields::default();
        operand.add("gpu_va", data.wide(index));
        operand.extend(
            "width height pitch bytes format layout",
            (index + 8..index + 32).step_by(4).map(|i| data.word(i)),
        );
        out.object(side, operand);
    }
    let flags = data.word(20);
    out.add(
        "operation",
        if flags & 0x3ff4 != 0 || flags & 3 == 0 {
            "unsupported flags"
        } else if flags & 2 != 0 {
            "2D fill"
        } else {
            "2D blit"
        },
    );
    Ok(())
}

fn allocation(payload: &str, tick: i64, version: u32, out: &mut Fields) -> Result<(), InvalidExport> {
    let data = Payload::parse(payload, 72)?;
    let (call, allocation, operation, count, index, backing, adapter) = (
        data.wide(0),
        data.wide(16),
        data.word(28),
        data.word(44),
        data.word(48),
        data.word(60),
        data.word(68),
    );
    if data.word(24) != version
        || call == 0
        || !(1..=5).contains(&operation)
        || tick <= 0
        || backing > 2
        || (allocation == 0) != (backing == 0)
        || (count != 0 && index > count)
        || (version == 1) != (adapter == 0)
    {
        return Err(invalid(format!("invalid allocation v{version} record")));
    }
    if version == 1 {
        out.add("scope", "unscoped");
        out.add("outcome", "inconclusive: allocation v1 has no adapter identity");
    }
    out.extend("call_id device_id allocation_id", [call, data.wide(8), allocation]);
    out.extend(
        "version operation pid tid status count index input_flags allocation_flags backing_class private_bytes",
        (24..68).step_by(4).map(|i| data.word(i)),
    );
    out.add(if version == 1 { "reserved" } else { "adapter_id" }, adapter);
    Ok(())
}

fn route(payload: &str, out: &mut Fields) -> Result<(), InvalidExport> {
    let data = Payload::parse(payload, 48)?;
    let (flags, status, guard) = (data.word(20), data.word(24), data.word(36));
    if data.short(40) != 1 || data.short(42) != 48 || flags & 0x3004 == 0 || guard & !15 != 0 {
        return Err(invalid("unsupported Present route schema or flags"));
    }
    let path = match (data.word(44), guard, status) {
        (1, guard, 0xc000000d) if guard != 0 => "entry guard",
        (2, 0, 0xc00000bb) => "unsupported flip flags",
        _ => return Err(invalid("inconsistent Present route path, guard or status")),
    };
    out.add("qpc", json!([data.wide(0), data.wide(8)]));
    out.extend(
        "sequence flags status pid tid guard_mask",
        (16..40).step_by(4).map(|i| data.word(i)),
    );
    out.add("dma_null", guard & 1 != 0);
    out.add("path", path);
    out.add("version", 1);
    Ok(())
}

fn source_address(payload: &str, out: &mut Fields) -> Result<(), InvalidExport> {
    let data = Payload::parse(payload, 72)?;
    let (status, presence) = (data.word(44), data.word(60));
    let address = data.wide(16);
    if data.word(64) != 1
        || data.word(68) != 72
        || !matches!(presence, 0 | 1 | 3)
        || !matches!(status, 0 | 0xc000000d | 0xc00000bb)
        || (presence == 0
            && (address != 0 || [32, 36, 40, 56].into_iter().any(|i| data.word(i) != 0) || status != 0xc000000d))
        || (status == 0 && (data.word(32) != 0 || data.word(56) != 0))
    {
        return Err(invalid("invalid source-address record"));
    }
    out.extend(
        "sequence adapter_id source_id segment flags status pid tid context_count presence version bytes",
        (24..72).step_by(4).map(|i| data.word(i)),
    );
    out.add("qpc", json!([data.wide(0) as i64, data.wide(8) as i64]));
    out.add("requested_address", json!((presence != 0).then_some(address)));
    out.add(
        "outcome",
        if status == 0 {
            "primary bookkeeping accepted"
        } else {
            "request rejected"
        },
    );
    Ok(())
}

fn source_identity(payload: &str, tick: i64, out: &mut Fields) -> Result<(), InvalidExport> {
    let data = Payload::parse(payload, 432)?;
    let (begin, start, chars) = (data.wide(0) as i64, data.wide(8), data.word(28) as usize);
    if begin <= 0
        || begin > tick
        || start == 0
        || data.word(20) == 0
        || !(5..200).contains(&chars)
        || data.0[32 + chars * 2..].iter().any(|&b| b != 0)
    {
        return Err(invalid("invalid source identity record"));
    }
    let instance = String::from_utf16(&(0..chars).map(|i| data.short(32 + i * 2)).collect::<Vec<_>>())
        .map_err(|_| invalid("invalid PCI instance"))?;
    if !instance.starts_with("PCI\\") || !instance.bytes().all(|byte| (0x21..=0x7e).contains(&byte)) {
        return Err(invalid("invalid PCI instance"));
    }
    out.add("begin_qpc", begin);
    out.add("start_id", start);
    out.extend(
        "sequence adapter_id source_id",
        (16..28).step_by(4).map(|i| data.word(i)),
    );
    out.add("instance", instance);
    Ok(())
}

fn read_events(lines: &[&str]) -> Result<Vec<Event>, InvalidExport> {
    let mut events = Vec::new();
    for (index, line) in lines.iter().enumerate() {
        let line_number = index + 1;
        let Some((tag, rest)) = line.split_once(' ') else {
            if line.starts_with("ALLOCATION-V") {
                return Err(invalid(format!("unsupported allocation version at line {line_number}")));
            }
            continue;
        };
        let kind = match tag {
            "ALLOCATION-V1" => "ALLOCATION_V1",
            "ALLOCATION-V2" => "ALLOCATION",
            "SOURCE-IDENTITY-V1" => "SOURCE_IDENTITY",
            "SOURCE-ADDRESS-V1" => "SOURCE_ADDRESS",
            "PRESENT-ROUTE-V1" => "ROUTE",
            "PRESENT-UMD" => "UMD",
            "PRESENT-KMD" => "KMD",
            _ if tag.starts_with("ALLOCATION-V") => {
                return Err(invalid(format!("unsupported allocation version at line {line_number}")));
            }
            _ => continue,
        };
        let mut fields = Fields::default();
        if matches!(kind, "ALLOCATION" | "ALLOCATION_V1" | "SOURCE_IDENTITY") {
            fields.add("line", line_number);
        }
        fields.add("kind", kind);
        // Python's split(maxsplit=...) also treats the unit separator as whitespace.
        let word_separator = |ch: char| ch.is_whitespace() || ch == '\x1f';
        let mut rest = rest;
        let mut take_word = || {
            let word = rest.trim_start_matches(word_separator);
            let end = word.find(word_separator).unwrap_or(word.len());
            rest = &word[end..];
            decimal(&word[..end])
        };
        if matches!(kind, "UMD" | "KMD") {
            fields.add("pid", take_word()?);
            fields.add("tid", take_word()?);
        }
        let tick = take_word()?;
        fields.add("event_qpc", tick);
        if !matches!(kind, "ALLOCATION" | "ALLOCATION_V1" | "SOURCE_IDENTITY") {
            fields.add("line", line_number);
        }
        let payload = rest.trim_start_matches(word_separator);
        let clock = match kind {
            "ALLOCATION_V1" => {
                allocation(payload, tick, 1, &mut fields)?;
                None
            }
            "ALLOCATION" => {
                allocation(payload, tick, 2, &mut fields)?;
                None
            }
            "SOURCE_IDENTITY" => {
                source_identity(payload, tick, &mut fields)?;
                None
            }
            "SOURCE_ADDRESS" => {
                source_address(payload, &mut fields)?;
                Some("source-address")
            }
            "ROUTE" => {
                route(payload, &mut fields)?;
                Some("route")
            }
            "UMD" => {
                umd(payload, &mut fields)?;
                Some("callback")
            }
            "KMD" => {
                kmd(payload, &mut fields)?;
                Some("callback")
            }
            _ => unreachable!(),
        };
        let event = Event(fields);
        if let Some(clock) = clock {
            let [a, b] = event.span();
            if !(0 < a && a <= b && b <= tick) {
                return Err(invalid(format!("invalid {clock} clock at line {line_number}")));
            }
        }
        events.push(event);
    }
    Ok(events)
}

fn allocation_lifetimes(events: &[Event]) -> AllocationLifetimes {
    let mut groups = BTreeMap::<_, Vec<&Event>>::new();
    for event in events.iter().filter(|event| event.kind() == "ALLOCATION") {
        groups
            .entry((event.0.num("adapter_id"), event.0.num("call_id")))
            .or_default()
            .push(event);
    }
    let mut groups: Vec<_> = groups.into_iter().collect();
    groups.sort_by_key(|(_, rows)| rows[0].line());
    let mut live = BTreeMap::new();
    let mut seen = BTreeSet::new();
    let mut calls = Vec::new();
    for ((adapter_id, call_id), rows) in groups {
        let operations: BTreeSet<_> = rows.iter().map(|event| event.0.num("operation")).collect();
        let operation = if operations.contains(&2) {
            3
        } else if operations.contains(&4) {
            5
        } else {
            1
        };
        let mut results = rows.iter().filter(|event| event.0.num("operation") == operation);
        let result = results.next().copied();
        let entries: Vec<_> = rows
            .iter()
            .filter(|event| matches!(event.0.num("operation"), 2 | 4))
            .collect();
        let identities: Vec<_> = entries
            .iter()
            .map(|event| (adapter_id, event.0.num("allocation_id"), event.0.num("device_id")))
            .collect();
        let accepted = result.is_some_and(|result| {
            let first = &rows[0].0;
            result.0.num("status") == 0
                && results.next().is_none()
                && result.line() == rows.last().unwrap().line()
                && rows.iter().all(|row| {
                    ["pid", "tid", "device_id"]
                        .into_iter()
                        .all(|key| row.0.num(key) == first.num(key))
                })
                && if operation == 1 {
                    rows.len() == 1
                } else {
                    operations == BTreeSet::from([operation - 1, operation])
                        && !entries.is_empty()
                        && entries.len() as u64 == result.0.num("count")
                        && entries.iter().map(|row| row.0.num("index")).collect::<BTreeSet<_>>()
                            == (0..entries.len() as u64).collect()
                        && identities.iter().collect::<BTreeSet<_>>().len() == identities.len()
                        && identities.iter().all(|identity| {
                            identity.1 != 0
                                && identity.2 != 0
                                && if operation == 3 {
                                    !seen.contains(identity)
                                } else {
                                    live.contains_key(identity)
                                }
                        })
                }
        });
        if accepted {
            for (event, identity) in entries.into_iter().zip(identities) {
                if operation == 3 {
                    live.insert(identity, event.line());
                    seen.insert(identity);
                } else {
                    live.remove(&identity);
                }
            }
        }
        calls.push(AllocationCall {
            adapter_id,
            call_id,
            operation,
            accepted,
            lines: rows.iter().map(|event| event.line()).collect(),
        });
    }
    AllocationLifetimes {
        calls,
        live_open_identities: live
            .into_iter()
            .map(|((adapter_id, allocation_id, device_id), open_line)| OpenIdentity {
                adapter_id,
                allocation_id,
                device_id,
                open_line,
            })
            .collect(),
        present_join: "inconclusive: allocation v2 has no Present GPU VA or UMD allocation-handle identity",
    }
}

fn source_identity_pairs(events: &[Event]) -> Vec<SourceIdentityPair> {
    let mut requests = BTreeMap::<_, Vec<&Event>>::new();
    let mut identities = BTreeMap::<_, Vec<&Event>>::new();
    let mut instances = BTreeMap::<_, BTreeSet<_>>::new();
    let mut order = Vec::new();
    for event in events
        .iter()
        .filter(|event| matches!(event.kind(), "SOURCE_ADDRESS" | "SOURCE_IDENTITY"))
    {
        let row = &event.0;
        let identity = event.kind() == "SOURCE_IDENTITY";
        let key = (
            row.num("adapter_id"),
            row.num("source_id"),
            row.num("sequence"),
            if identity {
                row.tick("begin_qpc")
            } else {
                event.span()[0]
            },
        );
        if identity {
            let group = identities.entry(key).or_default();
            if group.is_empty() {
                order.push(key);
            }
            group.push(event);
            instances
                .entry((key.0, row.num("start_id")))
                .or_default()
                .insert(row.value("instance").as_str().unwrap().to_ascii_lowercase());
        } else {
            requests.entry(key).or_default().push(event);
        }
    }
    order
        .into_iter()
        .filter_map(|key| {
            let [identity] = identities.get(&key)?.as_slice() else {
                return None;
            };
            let [request] = requests.get(&key)?.as_slice() else {
                return None;
            };
            let start_id = identity.0.num("start_id");
            (request.0.num("presence") & 1 != 0
                && request.line() < identity.line()
                && request.0.tick("event_qpc") <= identity.0.tick("event_qpc")
                && instances[&(key.0, start_id)].len() == 1)
                .then(|| SourceIdentityPair {
                    request_line: request.line(),
                    identity_line: identity.line(),
                    instance: identity.0.value("instance").as_str().unwrap().to_owned(),
                    start_id,
                })
        })
        .collect()
}

fn match_markers(markers: Vec<[i64; 6]>, events: &[Event]) -> Result<Vec<Request>, InvalidExport> {
    let mut requests: Vec<Request> = Vec::new();
    for [phase, pid, tid, begin, end, valid] in markers {
        if valid != 1 || begin <= 0 || begin >= end {
            return Err(invalid(format!("invalid Present marker for PID {pid}, phase {phase}")));
        }
        if requests
            .iter()
            .any(|r| r.pid == pid && r.tid == tid && begin <= r.qpc[1] && r.qpc[0] <= end)
        {
            return Err(invalid(format!("overlapping Present markers on PID/TID {pid}/{tid}")));
        }
        let qpc = [begin, end];
        let mut local: Vec<_> = events
            .iter()
            .filter(|event| event.inside(pid, tid, qpc))
            .cloned()
            .collect();
        local.sort_by_key(Event::span);
        let mut calls = local.iter().filter(|event| event.kind() == "UMD");
        let first = calls.next().filter(|first| {
            first.0.nested("src").num("alloc") != 0 && !calls.any(|event| event.span()[0] <= first.span()[1])
        });
        let first_umd_candidate = first.map(Event::line);
        let synchronous_kmd_candidate = first
            .filter(|first| {
                ["runtime_called", "dst_requested"]
                    .into_iter()
                    .all(|flag| first.0.value(flag) == &json!(true))
            })
            .and_then(|first| {
                let mut hits = local.iter().filter(|event| {
                    event.kind() == "KMD"
                        && event.inside(pid, tid, first.span())
                        && ["src", "dst"].into_iter().all(|side| {
                            let address = event.0.nested(side).num("gpu_va");
                            address != 0 && address == first.0.nested(side).num("gpu_va")
                        })
                });
                let hit = hits.next()?;
                hits.next().is_none().then(|| hit.line())
            });
        requests.push(Request {
            phase,
            pid,
            tid,
            qpc,
            records: local,
            first_umd_candidate,
            synchronous_kmd_candidate,
        });
    }
    Ok(requests)
}

fn decode_text(raw: &[u8]) -> Result<String, InvalidExport> {
    if raw.len() > 32 * 1024 * 1024 {
        return Err(invalid("input exceeds 32 MiB"));
    }
    if raw.starts_with(b"\xff\xfe") || raw.starts_with(b"\xfe\xff") {
        if !raw.len().is_multiple_of(2) {
            return Err(invalid(format!(
                "'utf-16-le' codec can't decode byte 0x{:02x} in position {}: truncated data",
                raw[raw.len() - 1],
                raw.len() - 1
            )));
        }
        let little = raw[0] == 0xff;
        let chars: Vec<_> = raw[2..]
            .as_chunks::<2>()
            .0
            .iter()
            .map(|pair| {
                let bytes = [pair[0], pair[1]];
                if little {
                    u16::from_le_bytes(bytes)
                } else {
                    u16::from_be_bytes(bytes)
                }
            })
            .collect();
        return String::from_utf16(&chars).map_err(|_| invalid("invalid UTF-16 input"));
    }
    let bytes = raw.strip_prefix(b"\xef\xbb\xbf").unwrap_or(raw);
    std::str::from_utf8(bytes).map(str::to_owned).map_err(|error| {
        let position = error.valid_up_to();
        invalid(format!(
            "'utf-8' codec can't decode byte 0x{:02x} in position {position}: invalid start byte",
            bytes[position]
        ))
    })
}

pub fn collect(input: Input<'_>) -> Result<Output, InvalidExport> {
    let marker_text = decode_text(input.markers)?;
    let records_text = decode_text(input.records)?;
    let marker_lines: Vec<_> = super::split_lines(&marker_text).collect();
    let lines: Vec<_> = super::split_lines(&records_text).collect();
    let marker = Regex::new(
        r"\ATutorial07 Present phase=([0-9]+) pid=([0-9]+) tid=([0-9]+) qpc=([0-9]+),([0-9]+) valid=([01])\z",
    )
    .unwrap();
    let mut markers = Vec::new();
    for line in marker_lines
        .iter()
        .filter(|line| line.starts_with("Tutorial07 Present phase="))
    {
        let captures = marker
            .captures(line)
            .ok_or_else(|| invalid("'NoneType' object has no attribute 'groups'"))?;
        let mut values = [0; 6];
        for (index, value) in values.iter_mut().enumerate() {
            *value = decimal(&captures[index + 1])?;
        }
        markers.push(values);
    }
    if markers.is_empty() {
        return Err(invalid("no Present markers"));
    }
    let footer = Regex::new(r"\AETL complete=1 qpc_hz=[1-9][0-9]* events_lost=0 buffers_lost=0\z").unwrap();
    if lines.last().is_none_or(|line| !footer.is_match(line)) {
        return Err(invalid("missing complete loss-free QPC ETL footer"));
    }
    let events = read_events(&lines)?;
    let requests = match_markers(markers, &events)?;
    let windowed: BTreeSet<_> = requests
        .iter()
        .flat_map(|r| r.records.iter().map(Event::line))
        .collect();
    Ok(Output {
        status: "candidates only; allocation lifetime and request identity require evidence",
        requests,
        source_identity_pairs: source_identity_pairs(&events),
        allocation_lifetimes: allocation_lifetimes(&events),
        legacy_allocations: events.iter().filter(|e| e.kind() == "ALLOCATION_V1").cloned().collect(),
        outside_request_windows: events.into_iter().filter(|e| !windowed.contains(&e.line())).collect(),
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn allocation_export() {
        let output = collect(Input {
            markers: include_bytes!("../../../../tests/fixtures/collectors/present_operands/markers.txt"),
            records: include_bytes!("../../../../tests/fixtures/collectors/present_operands/records.txt"),
        })
        .unwrap();
        assert_eq!(
            std::str::from_utf8(&output.legacy_bytes()),
            Ok(include_str!(
                "../../../../tests/fixtures/collectors/present_operands/stdout.json"
            )),
        );
    }

    #[test]
    fn paired_callback_export() {
        let output = collect(Input {
            markers: include_bytes!("../../../../tests/fixtures/collectors/present_operands/markers.txt"),
            records: include_bytes!("../../../../tests/fixtures/collectors/present_operands/callbacks.txt"),
        })
        .unwrap();
        assert_eq!(
            std::str::from_utf8(&output.legacy_bytes()),
            Ok(include_str!(
                "../../../../tests/fixtures/collectors/present_operands/callbacks.json"
            )),
        );
    }
}

#[cfg(test)]
#[path = "present_operands_cases.rs"]
mod recorded_cases;
