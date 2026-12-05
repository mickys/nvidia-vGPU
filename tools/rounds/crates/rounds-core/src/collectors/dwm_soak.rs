//! Offline readback of the archived dwm_soak.py boot record.
//! The runner's desktop response alone (DESIGN §9.4.5) is insufficient.
use super::split_lines;
use serde::{Deserialize, Deserializer};
use serde_json::Value;
use std::collections::BTreeMap;

const ADAPTER: &str = "Open Source vGPU";
pub(crate) const UMD: &str = "osvgpu-wddm-umd.dll";
const STEPS: [&str; 4] = ["start", "search", "settings", "drag"];

fn one_or_many<'de, D, T>(source: D) -> Result<Vec<T>, D::Error>
where
    D: Deserializer<'de>,
    T: Deserialize<'de>,
{
    #[derive(Deserialize)]
    #[serde(untagged)]
    enum Items<T> {
        Many(Vec<T>),
        One(T),
    }

    Ok(match Option::<Items<T>>::deserialize(source)? {
        None => Vec::new(),
        Some(Items::Many(items)) => items,
        Some(Items::One(item)) => vec![item],
    })
}

#[derive(Deserialize)]
struct Identity {
    pid: u32,
    start: String,
}

#[derive(Deserialize)]
struct Usage {
    committed: i64,
    engine_time: i64,
}

#[derive(Deserialize)]
struct Process {
    #[serde(flatten)]
    identity: Identity,
    #[serde(default, deserialize_with = "one_or_many")]
    modules: Vec<String>,
    adapters: Option<BTreeMap<String, Usage>>,
}

#[derive(Deserialize)]
struct Step {
    step: String,
    time: String,
    ok: Option<bool>,
    detail: Option<String>,
    taskbar_ms: Option<i64>,
    #[serde(default, deserialize_with = "one_or_many")]
    dwm: Vec<Identity>,
}

#[derive(Deserialize)]
struct Driver {
    code: Option<i64>,
    version: Option<String>,
}

#[derive(Deserialize)]
struct Event {
    source: String,
    id: u32,
    time: String,
}

#[derive(Deserialize)]
struct Logon {
    #[serde(default, deserialize_with = "one_or_many")]
    dwm: Vec<Identity>,
}

#[derive(Deserialize)]
struct End {
    driver: Option<Driver>,
    #[serde(default, deserialize_with = "one_or_many")]
    dwm: Vec<Process>,
    #[serde(default, deserialize_with = "one_or_many")]
    faults: Vec<Value>,
    #[serde(default, deserialize_with = "one_or_many")]
    system: Vec<Event>,
    #[serde(default, deserialize_with = "one_or_many")]
    live_kernel_reports: Vec<String>,
}

#[derive(Deserialize)]
struct Boot {
    logon: Logon,
    end: End,
    steps: Vec<Step>,
}

/// Decode archived shell JSONL, including the BOM PowerShell writes.
pub fn parse_steps(text: &str) -> serde_json::Result<Vec<Value>> {
    split_lines(text)
        .filter(|line| !line.trim().is_empty())
        .map(|line| serde_json::from_str(line.trim_start_matches('\u{feff}')))
        .collect()
}

#[derive(Debug, PartialEq, Eq)]
pub struct Verdict {
    pub problems: Vec<String>,
    pub other_faults: Vec<Value>,
}

/// Judge one archived boot without changing its samples.
pub fn judge(record: &Value, expect_version: Option<&str>) -> serde_json::Result<Verdict> {
    let Boot { logon, end, steps } = Boot::deserialize(record)?;
    let mut problems = Vec::new();
    let code = end.driver.as_ref().and_then(|driver| driver.code);
    if code != Some(0) {
        let code = code.map_or_else(|| "None".to_owned(), |code| code.to_string());
        problems.push(format!("driver problem code {code}"));
    }
    let version = end.driver.as_ref().and_then(|driver| driver.version.as_deref());
    if let Some(expected) = expect_version.filter(|v| !v.is_empty())
        && version != Some(expected)
    {
        problems.push(format!("driver version {} != {expected}", version.unwrap_or("None")));
    }

    let samples = [
        ("logon".to_owned(), logon.dwm.iter().collect::<Vec<_>>()),
        ("end".to_owned(), end.dwm.iter().map(|p| &p.identity).collect()),
    ];
    let shell_samples = steps
        .iter()
        .map(|step| (format!("{}@{}", step.step, step.time), step.dwm.iter().collect()));
    let mut identities = Vec::new();
    for (label, found) in samples.into_iter().chain(shell_samples) {
        if found.len() != 1 {
            problems.push(format!("{} dwm processes at {label}", found.len()));
        }
        for process in found {
            let key = (process.pid, process.start.as_str());
            if !identities.iter().any(|(seen, _)| *seen == key) {
                identities.push((key, label.clone()));
            }
        }
    }
    if identities.len() != 1 {
        let seen = identities
            .iter()
            .map(|((pid, _), label)| format!("pid {pid} (first at {label})"))
            .collect::<Vec<_>>()
            .join(", ");
        let seen = if seen.is_empty() { "none seen" } else { &seen };
        problems.push(format!("dwm did not stay one process: {seen}"));
    }

    for process in &end.dwm {
        let pid = process.identity.pid;
        if !process.modules.iter().any(|module| module.eq_ignore_ascii_case(UMD)) {
            problems.push(format!("dwm pid {pid} has not loaded {UMD}"));
        }
        let hardware_used = process
            .adapters
            .iter()
            .flatten()
            .any(|(name, usage)| name.starts_with(ADAPTER) && usage.committed > 0 && usage.engine_time > 0);
        if !hardware_used {
            problems.push(format!(
                "dwm pid {pid} has no GPU memory and engine time on the {ADAPTER} adapter"
            ));
        }
    }

    let (dwm_faults, other_faults): (Vec<_>, Vec<_>) = end.faults.into_iter().partition(|fault| {
        fault["app"]
            .as_str()
            .is_some_and(|app| app.eq_ignore_ascii_case("dwm.exe"))
    });
    if let Some(first) = dwm_faults.first() {
        problems.push(format!(
            "{} DWM fault events, first: {}",
            dwm_faults.len(),
            legacy_json(first)?
        ));
    }
    for event in end.system {
        problems.push(format!("system event {} {} at {}", event.source, event.id, event.time));
    }
    for report in end.live_kernel_reports {
        problems.push(format!("live kernel report {report}"));
    }

    let silent: Vec<_> = steps.iter().filter(|s| s.taskbar_ms.unwrap_or(-1) < 0).collect();
    if let Some(first) = silent.first() {
        let why = if first.taskbar_ms == Some(-2) {
            "no taskbar window"
        } else {
            "no answer in 1 s"
        };
        problems.push(format!(
            "taskbar did not answer after {}/{} steps, first after {} at {} ({why})",
            silent.len(),
            steps.len(),
            first.step,
            first.time
        ));
    }
    if !steps.iter().any(|s| s.step == "end") {
        problems.push("shell use did not finish".to_owned());
    }
    for name in STEPS {
        let runs: Vec<_> = steps.iter().filter(|s| s.step == name).collect();
        if runs.is_empty() {
            problems.push(format!("shell step {name} never ran"));
        }
        let failed: Vec<_> = runs.iter().filter(|s| !s.ok.unwrap_or(false)).collect();
        if let Some(first) = failed.first() {
            let detail = first.detail.as_deref().unwrap_or("None");
            problems.push(format!(
                "shell step {name} failed {}/{}: {detail}",
                failed.len(),
                runs.len()
            ));
        }
    }
    Ok(Verdict { problems, other_faults })
}

// The fault diagnostic embeds json.dumps(sort_keys=True) output.
fn legacy_json(value: &Value) -> serde_json::Result<String> {
    use serde::Serialize;
    use serde_json::ser::Formatter;
    use std::{fmt::Write as _, io};

    struct Separators;
    impl Formatter for Separators {
        fn begin_array_value<W: ?Sized + io::Write>(&mut self, writer: &mut W, first: bool) -> io::Result<()> {
            if first { Ok(()) } else { writer.write_all(b", ") }
        }

        fn begin_object_key<W: ?Sized + io::Write>(&mut self, writer: &mut W, first: bool) -> io::Result<()> {
            self.begin_array_value(writer, first)
        }

        fn begin_object_value<W: ?Sized + io::Write>(&mut self, writer: &mut W) -> io::Result<()> {
            writer.write_all(b": ")
        }
    }

    let mut bytes = Vec::new();
    value.serialize(&mut serde_json::Serializer::with_formatter(&mut bytes, Separators))?;
    let json = String::from_utf8(bytes).expect("JSON serializer writes UTF-8");
    let mut ascii = String::new();
    for unit in json.encode_utf16() {
        if unit < 0x7f {
            ascii.push(char::from(unit as u8));
        } else {
            write!(ascii, "\\u{unit:04x}").expect("writing to a string");
        }
    }
    Ok(ascii)
}

#[cfg(test)]
#[path = "dwm_soak_cases.rs"]
mod cases;

pub mod managed;
