//! Replay an independently observed launch against hash-bound ETL and CI exports.

use super::{
    browser_etw::{self, InvalidTrace, digest, filetime, json_input, lines, verify},
    browser_module_identity::{child, child_text, tick},
    replay_json::{Json, python_ascii_line},
};
use roxmltree::{Document, Node};
use serde::Serialize;
use std::collections::BTreeMap;

const KERNEL: &str = "22fb2cd6-0e7b-422b-a0c7-2fad1fd0e716";
const CI: &str = "Microsoft-Windows-CodeIntegrity";

pub struct Input<'a> {
    pub capture: &'a str,
    pub journal: &'a str,
    pub kernel_etl: &'a [u8],
    pub ci_evtx: &'a [u8],
    pub kernel_xml: &'a [u8],
    pub ci_xml: &'a [u8],
    pub receipt: Option<&'a str>,
    pub require_native_receipt: bool,
}

#[derive(Debug, Serialize)]
pub struct Output {
    boot: Json,
    ci_records: usize,
    logger: Json,
    root: Json,
    worker: Json,
}

impl Output {
    pub fn legacy_stdout(&self) -> Vec<u8> {
        let sorted = serde_json::to_value(self).expect("serializable launch verdict");
        let mut json = Vec::new();
        sorted
            .serialize(&mut serde_json::Serializer::with_formatter(&mut json, PythonCompact))
            .expect("serializable launch verdict");
        let mut bytes = python_ascii_line(std::str::from_utf8(&json).expect("JSON is UTF-8"));
        bytes.extend_from_slice(b"evidence=launch_boundary\n");
        bytes
    }
}

struct PythonCompact;

impl serde_json::ser::Formatter for PythonCompact {
    fn begin_object_key<W: std::io::Write + ?Sized>(&mut self, writer: &mut W, first: bool) -> std::io::Result<()> {
        if first { Ok(()) } else { writer.write_all(b", ") }
    }

    fn begin_object_value<W: std::io::Write + ?Sized>(&mut self, writer: &mut W) -> std::io::Result<()> {
        writer.write_all(b": ")
    }

    fn begin_array_value<W: std::io::Write + ?Sized>(&mut self, writer: &mut W, first: bool) -> std::io::Result<()> {
        self.begin_object_key(writer, first)
    }
}

#[derive(Debug)]
pub struct InvalidEvidence(pub String);

impl InvalidEvidence {
    pub fn legacy_stderr(&self) -> String {
        format!("evidence=incomplete: {}\n", self.0)
    }
}

impl From<InvalidTrace> for InvalidEvidence {
    fn from(error: InvalidTrace) -> Self {
        Self(error.0)
    }
}

type Result<T> = std::result::Result<T, InvalidEvidence>;

fn require(ok: bool, reason: impl Into<String>) -> Result<()> {
    ok.then_some(()).ok_or_else(|| InvalidEvidence(reason.into()))
}

fn text<'a>(row: &'a Json, field: &str) -> &'a str {
    row.get(field).and_then(Json::text).unwrap_or_default()
}

fn number(row: &Json, field: &str) -> Option<u64> {
    row.get(field).and_then(Json::integer)
}

fn utc(value: &str) -> Result<i64> {
    // Python datetime uses microseconds for event and bookmark timestamps.
    tick(value).map(|value| value.div_euclid(10)).map_err(|error| {
        InvalidEvidence(if error.0 == "timestamp requires an explicit UTC offset" {
            "timestamp lacks UTC offset".into()
        } else {
            error.0
        })
    })
}

fn birth(value: &str) -> Result<u64> {
    if !value.starts_with('0')
        && value.len() <= 19
        && value.bytes().all(|byte| byte.is_ascii_digit())
        && let Ok(ticks) = value.parse()
    {
        return Ok(ticks);
    }
    let ticks = filetime(value).map_err(|error| {
        InvalidEvidence(if error.0.starts_with("unsupported native header") {
            "unsupported process CreateTime format".into()
        } else if error.0 == "native time predates FILETIME epoch" {
            "invalid process CreateTime".into()
        } else {
            error.0
        })
    })?;
    require(ticks > 0, "invalid process CreateTime")?;
    Ok(ticks)
}

fn xml(line: &str) -> Result<Document<'_>> {
    Document::parse(line).map_err(|error| InvalidEvidence(error.to_string()))
}

fn system<'a, 'input>(doc: &'a Document<'input>, computer: &str, reason: &str) -> Result<Node<'a, 'input>> {
    child(doc.root_element(), "System")
        .filter(|node| child_text(*node, "Computer") == Some(computer))
        .ok_or_else(|| InvalidEvidence(reason.into()))
}

fn event_time(system: Node<'_, '_>) -> Result<i64> {
    utc(child(system, "TimeCreated")
        .and_then(|node| node.attribute("SystemTime"))
        .unwrap_or_default())
}

fn launches(journal: &Json, kernel: &[&str], start: i64, end: i64) -> Result<()> {
    let mut starts = BTreeMap::new();
    for line in kernel {
        let doc = xml(line)?;
        let system = system(&doc, text(journal, "computer"), "kernel computer mismatch")?;
        let guid = child(system, "Provider")
            .and_then(|node| node.attribute("Guid"))
            .unwrap_or_default();
        require(
            guid.trim_matches(['{', '}']).eq_ignore_ascii_case(KERNEL),
            "kernel provider mismatch",
        )?;
        if child_text(system, "EventID") != Some("1") {
            continue;
        }
        let when = event_time(system)?;
        let mut fields = BTreeMap::new();
        if let Some(data) = child(doc.root_element(), "EventData") {
            for field in data
                .children()
                .filter(|node| node.has_tag_name((data.tag_name().namespace().unwrap_or_default(), "Data")))
            {
                let key = field.attribute("Name").map(str::to_owned);
                let value = field.text().unwrap_or_default().to_owned();
                require(fields.insert(key, value).is_none(), "duplicate process field")?;
            }
        }
        if (start..=end).contains(&when) {
            let process = |name: &str| {
                fields
                    .get(&Some(name.to_owned()))
                    .map(String::as_str)
                    .unwrap_or_default()
            };
            let key = (process("ProcessID").to_owned(), birth(process("CreateTime"))?);
            require(starts.insert(key, fields).is_none(), "duplicate process birth")?;
        }
    }

    let root = journal.get("root").unwrap_or(&Json::Null);
    for role in ["root", "worker"] {
        let item = journal.get(role).unwrap_or(&Json::Null);
        let pid = number(item, "pid").ok_or_else(|| InvalidEvidence(format!("invalid {role} PID")))?;
        let key = (pid.to_string(), birth(text(item, "create_time"))?);
        let fields = starts
            .get(&key)
            .ok_or_else(|| InvalidEvidence(format!("{role} birth absent from raw ETL")))?;
        let process = |name: &str| {
            fields
                .get(&Some(name.to_owned()))
                .map(String::as_str)
                .unwrap_or_default()
        };
        require(
            process("ImageName").to_lowercase() == text(item, "image").to_lowercase()
                && !process("ImageName").is_empty(),
            format!("{role} image mismatch"),
        )?;
        require(
            number(journal, "session").is_some_and(|session| process("SessionID") == session.to_string()),
            format!("{role} session mismatch"),
        )?;
        if role == "worker" {
            require(
                number(root, "pid").is_some_and(|pid| process("ParentProcessID") == pid.to_string()),
                "worker parent mismatch",
            )?;
        }
    }
    Ok(())
}

fn ci_brackets(journal: &Json, ci: &[&str], boot: i64, start: i64, end: i64) -> Result<()> {
    let mut ids = Vec::new();
    for line in ci {
        let doc = xml(line)?;
        let system = system(&doc, text(journal, "computer"), "CI computer mismatch")?;
        require(
            child(system, "Provider").and_then(|node| node.attribute("Name")) == Some(CI)
                && child_text(system, "Channel") == Some("Microsoft-Windows-CodeIntegrity/Operational"),
            "CI channel mismatch",
        )?;
        let record = child_text(system, "EventRecordID")
            .unwrap_or_default()
            .trim()
            .parse::<u64>()
            .map_err(|_| InvalidEvidence("invalid CI record ID".into()))?;
        ids.push((record, event_time(system)?));
    }
    let bookmark = |key| -> Result<(u64, i64)> {
        let item = journal.get(key).unwrap_or(&Json::Null);
        let id = number(item, "record").ok_or_else(|| InvalidEvidence("missing CI brackets".into()))?;
        Ok((id, utc(text(item, "utc"))?))
    };
    let before = bookmark("ci_before")?;
    let after = bookmark("ci_after")?;
    require(ids.contains(&before) && ids.contains(&after), "missing CI brackets")?;
    require(
        boot <= before.1
            && before.1 <= start
            && end <= after.1
            && before.0 < after.0
            && ids.windows(2).all(|pair| pair[0].0 < pair[1].0),
        "invalid CI continuity",
    )?;
    require(
        ids.first() == Some(&before)
            && ids.last() == Some(&after)
            && ids.windows(2).all(|pair| pair[0].0.checked_add(1) == Some(pair[1].0)),
        "CI record gap",
    )
}

fn check(capture: &Json, journal: &Json, kernel: &[&str], ci: &[&str], raw: Option<[&str; 2]>) -> Result<Output> {
    for field in ["computer", "boot", "start", "end", "logger"] {
        require(
            capture.get(field) == journal.get(field) && journal.get(field).and_then(Json::text).is_some(),
            format!("{field} mismatch"),
        )?;
    }
    for (index, (name, rows)) in [("kernel", kernel), ("ci", ci)].into_iter().enumerate() {
        let sha = raw.map_or_else(
            || digest(rows.join("\n").as_bytes()),
            |raw| raw[index].to_ascii_lowercase(),
        );
        require(
            text(capture, &format!("{name}_sha256")) == sha,
            format!("{name} export digest mismatch"),
        )?;
        require(
            number(capture, &format!("{name}_records")) == Some(rows.len() as u64),
            format!("{name} export count mismatch"),
        )?;
    }
    require(
        number(capture, "events_lost") == Some(0)
            && number(capture, "buffers_lost") == Some(0)
            && number(capture, "buffers_written").is_some_and(|written| written > 0)
            && capture.get("size_limited") == Some(&Json::Bool(false)),
        "incomplete ETL",
    )?;
    let boot = utc(text(journal, "boot"))?;
    let start = utc(text(journal, "start"))?;
    let end = utc(text(journal, "end"))?;
    require(boot <= start && start < end, "invalid launch interval")?;
    require(
        text(journal, "logger").starts_with("OSVGPU-browser-"),
        "unexpected logger",
    )?;
    launches(journal, kernel, start, end)?;
    ci_brackets(journal, ci, boot, start, end)?;
    Ok(Output {
        boot: journal.get("boot").cloned().unwrap_or_default(),
        ci_records: ci.len(),
        logger: journal.get("logger").cloned().unwrap_or_default(),
        root: journal.get("root").cloned().unwrap_or_default(),
        worker: journal.get("worker").cloned().unwrap_or_default(),
    })
}

fn launch_receipt(journal: &Json, receipt: Option<&str>, required: bool) -> Result<()> {
    require(
        !required || journal.get("receipt_sha256").is_some(),
        "independent launch receipt required",
    )?;
    if let Some(hash) = journal.get("receipt_sha256") {
        let receipt = receipt.ok_or_else(|| InvalidEvidence("missing launch-receipt.json".into()))?;
        require(
            hash.text() == Some(digest(receipt.as_bytes()).as_str()),
            "launch receipt digest mismatch",
        )?;
        let receipt = json_input(receipt)?;
        let root = receipt.get("root").unwrap_or(&Json::Null);
        let worker = receipt.get("worker").unwrap_or(&Json::Null);
        let session = number(journal, "session");
        require(
            text(&receipt, "source") == "Win32_Process snapshot before workload"
                && session.is_some()
                && number(root, "session") == session
                && number(worker, "session") == session
                && number(worker, "parent").is_some()
                && number(worker, "parent") == number(root, "pid")
                && [("root", root), ("worker", worker)]
                    .into_iter()
                    .all(|(role, observed)| {
                        ["pid", "create_time", "image"].into_iter().all(|key| {
                            observed.get(key).is_some()
                                && observed.get(key) == journal.get(role).and_then(|item| item.get(key))
                        })
                    }),
            "launch receipt disagrees with journal",
        )?;
    }
    Ok(())
}

pub fn collect(input: &Input<'_>) -> Result<Output> {
    verify_launch(input, input.require_native_receipt)
}

fn verify_launch(input: &Input<'_>, require_native_receipt: bool) -> Result<Output> {
    let capture = json_input(input.capture)?;
    verify(&capture, "etl_sha256", "kernel.etl", input.kernel_etl, true)?;
    verify(&capture, "ci_evtx_sha256", "ci.evtx", input.ci_evtx, true)?;
    let journal = json_input(input.journal)?;
    launch_receipt(&journal, input.receipt, require_native_receipt)?;
    verify(&capture, "kernel_sha256", "kernel.xml.txt", input.kernel_xml, false)?;
    let kernel = lines(input.kernel_xml)?;
    verify(&capture, "ci_sha256", "ci.xml.txt", input.ci_xml, false)?;
    let ci = lines(input.ci_xml)?;
    check(
        &capture,
        &journal,
        &kernel,
        &ci,
        Some([text(&capture, "kernel_sha256"), text(&capture, "ci_sha256")]),
    )
}

/// Inputs to the strict hardware join. The package pin comes from the caller's
/// trusted package inventory and the receipt digest comes from the activity capture.
pub struct ModuleEvidence<'a> {
    pub launch: Input<'a>,
    pub bundle: &'a str,
    pub package_pin: &'a str,
    pub module_receipt: &'a str,
    pub native_payload: Option<&'a [u8]>,
    pub expected_luid: &'a str,
}

const MODULES: [&str; 2] = ["osvgpu-wddm-umd.dll", "osvgpu-shader-compiler.dll"];

fn module_path(path: &str, name: &str) -> bool {
    path.to_lowercase()
        .strip_suffix(name)
        .is_some_and(|prefix| prefix.ends_with('\\'))
}

fn lower_sha256(value: &str) -> bool {
    value.len() == 64
        && value
            .bytes()
            .all(|byte| byte.is_ascii_digit() || (b'a'..=b'f').contains(&byte))
}

fn same_birth(value: &str, expected: u64) -> Result<bool> {
    Ok(birth(value)?.abs_diff(expected) < 10)
}

#[derive(Clone, Copy)]
struct Window {
    start: i64,
    end: i64,
}

pub(super) fn bind_modules(
    evidence: &ModuleEvidence<'_>,
    activity: &super::firefox_gpu_activity::Input<'_>,
    session: &str,
    identity: &[[String; 4]; 2],
    receipt_digest: Option<&str>,
) -> Result<()> {
    let trace = &evidence.launch;
    let boundary = verify_launch(trace, true)?;
    let journal = json_input(trace.journal)?;
    let (root_pid, worker_pid, session) = activity
        .root
        .parse::<u64>()
        .ok()
        .zip(activity.worker.parse::<u64>().ok())
        .zip(session.parse::<u64>().ok())
        .map(|((root, worker), session)| (root, worker, session))
        .ok_or_else(|| InvalidEvidence("launch worker identity mismatch".into()))?;
    let worker_birth = birth(&identity[1][0])?;
    require(
        number(&boundary.root, "pid") == Some(root_pid)
            && number(&boundary.worker, "pid") == Some(worker_pid)
            && same_birth(text(&boundary.worker, "create_time"), worker_birth)?
            && number(&journal, "session") == Some(session),
        "launch worker identity mismatch",
    )?;

    let pins = json_input(evidence.package_pin)?;
    let expected = pins.get("modules").unwrap_or(&Json::Null);
    require(
        text(&pins, "source") == "trusted-package-pin-v1"
            && expected.object().is_some_and(|map| map.iter().count() == MODULES.len())
            && MODULES.iter().all(|name| expected.get(name).is_some()),
        "invalid external package pin",
    )?;
    for name in MODULES {
        let pin = expected.get(name).unwrap();
        require(
            module_path(text(pin, "path"), name) && lower_sha256(text(pin, "sha256")),
            "invalid package module pin",
        )?;
    }
    let metadata = json_input(trace.capture)?;
    let native = metadata
        .get("native_payload_sha256")
        .map(|hash| {
            let records = evidence
                .native_payload
                .ok_or_else(|| InvalidEvidence("missing native-payload.jsonl".into()))?;
            Ok::<_, InvalidEvidence>(browser_etw::NativeReplay::Payload {
                records,
                sha256: hash.text().unwrap_or_default(),
            })
        })
        .transpose()?;
    let expected_json = serde_json::to_string(expected).expect("serializable package pins");
    let regenerated = browser_etw::collect(browser_etw::Input {
        metadata: trace.capture,
        kernel_etl: trace.kernel_etl,
        ci_evtx: trace.ci_evtx,
        kernel_xml: trace.kernel_xml,
        ci_xml: trace.ci_xml,
        expected: &expected_json,
        root_pid,
        browser_image: text(&boundary.root, "image"),
        session,
        native,
    })?;
    let regenerated = json_input(std::str::from_utf8(&regenerated.legacy_bytes()).expect("serialized module bundle"))?;
    let bundle = json_input(evidence.bundle)?;
    for field in [
        "computer",
        "boot",
        "boot_id",
        "start",
        "end",
        "processes",
        "loads",
        "unloads",
        "process_exits",
        "unattributed_kernel_records",
    ] {
        require(
            equal_json(bundle.get(field), regenerated.get(field)),
            format!("normalized module {field} disagrees with verified trace"),
        )?;
    }
    require(
        ["capture", "ci_export", "expected"]
            .into_iter()
            .all(|key| equal_json(bundle.get(key), regenerated.get(key))),
        "normalized module metadata or pins disagree with verified trace",
    )?;
    let window = Window {
        start: utc(activity.start)?,
        end: utc(activity.end)?,
    };
    require(
        utc(text(&journal, "start"))? <= window.start
            && window.start < window.end
            && window.end <= utc(text(&journal, "end"))?,
        "module logger, boot or workload window mismatch",
    )?;

    require(
        receipt_digest.is_some_and(|hash| lower_sha256(hash) && hash == digest(evidence.module_receipt.as_bytes())),
        "independent module receipt digest mismatch",
    )?;
    let receipt = json_input(evidence.module_receipt)?;
    let observed = utc(text(&receipt, "observed_utc"))?;
    require(
        text(&receipt, "source")
            == "GetProcessTimes/QueryFullProcessImageName/EnumProcessModulesEx/GetModuleInformation/GetModuleFileNameEx"
            && number(&receipt, "pid") == Some(worker_pid)
            && same_birth(text(&receipt, "create_time"), worker_birth)?
            && module_path(text(&receipt, "image"), "firefox.exe")
            && observed <= window.start,
        "independent worker process identity mismatch",
    )?;
    let modules = receipt.get("modules").map_or(&[][..], Json::array);
    require(
        modules.len() == MODULES.len()
            && MODULES
                .iter()
                .all(|name| modules.iter().any(|row| text(row, "name") == *name)),
        "independent module observation incomplete or ambiguous",
    )?;
    let mut workers = bundle
        .get("processes")
        .map_or(&[][..], Json::array)
        .iter()
        .filter(|row| {
            number(row, "pid") == Some(worker_pid)
                && text(row, "basis") == "lifetime"
                && text(row, "role") == "gpu"
                && number(row, "session") == Some(session)
        });
    let worker = workers
        .next()
        .ok_or_else(|| InvalidEvidence("ambiguous worker module lifetime".into()))?;
    require(workers.next().is_none(), "ambiguous worker module lifetime")?;
    let first = utc(text(worker, "first"))?;
    require(
        number(worker, "parent_pid") == Some(root_pid)
            && same_birth(text(worker, "create_time"), worker_birth)?
            && first <= window.start
            && window.end <= utc(text(worker, "last"))?,
        "worker module birth or interval mismatch",
    )?;
    require(
        text(worker, "image").to_lowercase() == text(&receipt, "image").to_lowercase()
            && same_birth(text(worker, "create_time"), birth(text(&receipt, "create_time"))?)?,
        "independent worker birth or image mismatch",
    )?;
    for name in MODULES {
        let pin = expected.get(name).unwrap();
        let independent = modules.iter().find(|row| text(row, "name") == name).unwrap();
        let path = text(pin, "path").to_lowercase();
        let base = image_base(text(independent, "base"));
        require(
            text(independent, "path").to_lowercase() == path
                && text(independent, "signature_status") == "Valid"
                && text(independent, "installed_sha256") == text(pin, "sha256")
                && number(independent, "size").is_some_and(|size| size > 0)
                && base.is_some(),
            format!("{name} independent installed-file identity mismatch"),
        )?;
        let mut related = bundle.get("loads").map_or(&[][..], Json::array).iter().filter(|row| {
            module_path(text(row, "path"), name)
                && text(row, "kind") == "image-load"
                && number(row, "pid") == Some(worker_pid)
                && utc(text(row, "utc")).is_ok_and(|stamp| (first..=window.start).contains(&stamp))
        });
        let load = related
            .next()
            .ok_or_else(|| InvalidEvidence(format!("{name} mapped path missing or ambiguous")))?;
        require(
            related.next().is_none(),
            format!("{name} mapped path missing or ambiguous"),
        )?;
        require(
            text(load, "path").to_lowercase() == path
                && load.get("process_key") == worker.get("key")
                && load.get("create_time") == worker.get("create_time")
                && text(load, "image").to_lowercase() == text(worker, "image").to_lowercase()
                && image_base(text(load, "base")) == base
                && utc(text(load, "utc"))? <= observed,
            format!("{name} mapped load missing or ambiguous"),
        )?;
    }
    Ok(())
}

fn equal_json(left: Option<&Json>, right: Option<&Json>) -> bool {
    // The normalized JSON bundle is independent of object member order.
    left.map(serde_json::to_value).transpose().expect("serializable bundle")
        == right
            .map(serde_json::to_value)
            .transpose()
            .expect("serializable bundle")
}

fn image_base(value: &str) -> Option<u64> {
    u64::from_str_radix(value.strip_prefix("0x").or_else(|| value.strip_prefix("0X"))?, 16).ok()
}

#[cfg(test)]
#[path = "firefox_launch_boundary_cases.rs"]
mod tests;
