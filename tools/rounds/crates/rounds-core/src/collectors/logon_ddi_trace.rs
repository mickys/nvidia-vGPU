//! Offline analysis of per-process logon DDI logs and boot collection output.
use regex::Regex;
use serde::Serialize;
use std::{collections::BTreeMap, sync::LazyLock};

static STATUS: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"\A(.*?) 0x([0-9a-f]{8}) PID=0x[0-9a-f]{8}\z").expect("status pattern"));
const RESULTS: &[&str] = &[
    "SetErrorCb status",
    "RenderCb",
    "MakeResidentCb",
    "WaitPagingFenceCb",
    "EvictCb",
    "CreateResource AllocateCb",
    "ResourceMap LockCb",
    "ResourceUnmap UnlockCb",
    "DXGI PresentCb",
    "DXGI Blt",
    "DXGI SetDisplayModeCb",
    "DXGI QueryResidencyCb HRESULT",
    "Draw submit",
    "DrawIndexed submit",
    "DrawInstanced submit",
    "DrawIndexedInstanced submit",
    "ResourceCopy immediate",
    "OpenResource rejected metadata",
    "Resource callback failed",
    "DXGI Present prepare failed",
];

#[derive(Debug, PartialEq, Eq)]
pub enum Error {
    ProcessName,
    ProcessId,
    FaultRecord,
    FaultTime,
    CounterOverflow,
}

#[derive(Debug, Default, PartialEq, Eq, Serialize)]
pub struct Summary {
    pub lines: usize,
    pub refused: BTreeMap<String, usize>,
    pub failures: BTreeMap<String, usize>,
    pub rejected_srv_formats: BTreeMap<u32, usize>,
}

fn increment<K: Ord>(counts: &mut BTreeMap<K, usize>, key: K) -> Result<(), Error> {
    let count = counts.entry(key).or_default();
    *count = count.checked_add(1).ok_or(Error::CounterOverflow)?;
    Ok(())
}

pub fn summarise(text: &str) -> Result<Summary, Error> {
    let mut summary = Summary::default();
    for line in super::split_lines(text) {
        summary.lines = summary.lines.checked_add(1).ok_or(Error::CounterOverflow)?;
        if let Some(status) = STATUS.captures(line) {
            let label = &status[1];
            let value = u32::from_str_radix(&status[2], 16).map_err(|_| Error::FaultRecord)?;
            if label.starts_with("Refused size ") || label == "Draw validation source line" {
                increment(&mut summary.refused, format!("{label} {value}"))?;
            } else if label == "Rejected SRV format" {
                increment(&mut summary.rejected_srv_formats, value)?;
            } else if RESULTS.contains(&label)
                && value & 0x80000000 != 0
                && !matches!(value, 0x887b0001 | 0x8876021c | 0x8000000a)
            {
                increment(&mut summary.failures, format!("{label} 0x{value:08x}"))?;
            }
        } else if line.contains(" rejected ") || line.contains("Rejected ") {
            increment(&mut summary.refused, line.trim().to_owned())?;
        }
    }
    Ok(summary)
}

pub fn process_of(log_name: &str) -> Result<(&str, u32), Error> {
    let (name, pid) = log_name
        .strip_suffix(".log")
        .and_then(|stem| stem.rsplit_once('-'))
        .ok_or(Error::ProcessName)?;
    Ok((name, pid.parse().map_err(|_| Error::ProcessId)?))
}

#[derive(Debug, PartialEq, Eq, Serialize)]
pub struct Fault<'a> {
    pub app: &'a str,
    pub module: &'a str,
    pub code: &'a str,
    pub offset: &'a str,
    pub pid: u32,
    pub at_s: i64,
}

#[derive(Debug, Default, PartialEq, Eq, Serialize)]
pub struct Collection<'a> {
    pub faults: Vec<Fault<'a>>,
    pub logs: Vec<&'a str>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub adapter_code: Option<&'a str>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub driver: Option<&'a str>,
}

fn parse_pid(pid: &str) -> Result<u32, Error> {
    let value = pid.strip_prefix('+').unwrap_or(pid);
    let (digits, radix) = match value.get(..2).map(str::to_ascii_lowercase).as_deref() {
        Some("0x") => (&value[2..], 16),
        Some("0o") => (&value[2..], 8),
        Some("0b") => (&value[2..], 2),
        _ if value.starts_with('0') && value.bytes().any(|b| b != b'0') => return Err(Error::ProcessId),
        _ => (value, 10),
    };
    if digits.is_empty() || !digits.chars().all(|digit| digit.is_digit(radix)) {
        return Err(Error::ProcessId);
    }
    u32::from_str_radix(digits, radix).map_err(|_| Error::ProcessId)
}

pub fn parse_collect(text: &str) -> Result<Collection<'_>, Error> {
    let mut output = Collection::default();
    for line in super::split_lines(text) {
        let line = line.trim();
        let (kind, rest) = line.split_once(' ').unwrap_or((line, ""));
        match kind {
            "fault" => {
                let mut fields = rest.split_whitespace();
                let [
                    Some(app),
                    Some(module),
                    Some(code),
                    Some(offset),
                    Some(pid),
                    Some(seconds),
                    None,
                ] = std::array::from_fn(|_| fields.next())
                else {
                    return Err(Error::FaultRecord);
                };
                output.faults.push(Fault {
                    app,
                    module,
                    code,
                    offset,
                    pid: parse_pid(pid)?,
                    at_s: seconds.parse().map_err(|_| Error::FaultTime)?,
                });
            }
            "log" => output.logs.push(rest),
            "adapter_code" => output.adapter_code = Some(rest),
            "driver" => output.driver = Some(rest),
            _ => {}
        }
    }
    Ok(output)
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::Value;

    macro_rules! fixture {
        ($name:literal) => {
            include_str!(concat!(
                "../../../../tests/fixtures/collectors/logon_ddi_trace/",
                $name
            ))
        };
    }

    fn compare(actual: impl Serialize, expected: &str) {
        assert_eq!(
            serde_json::to_value(actual).unwrap(),
            serde_json::from_str::<Value>(expected).unwrap()
        );
    }

    #[test]
    fn test_summarise() {
        compare(
            summarise(&fixture!("synthetic.txt").replace('\n', "\r\n")).unwrap(),
            fixture!("synthetic.json"),
        );
    }

    #[test]
    fn test_process_and_events() {
        assert_eq!(process_of("LogonUI.exe-1184.log"), Ok(("LogonUI.exe", 1184)));
        compare(
            parse_collect(fixture!("collect.txt")).unwrap(),
            fixture!("collect.json"),
        );
    }

    fn collect_pid(pid: &str) -> Result<u32, Error> {
        parse_collect(&format!("fault LogonUI.exe driver.dll c0000005 0 {pid} 12")).map(|report| report.faults[0].pid)
    }

    #[test]
    fn rejects_signs_and_empty_hex_pid_digits() {
        for pid in ["0x+4a0", "0x-4a0", "0x"] {
            assert_eq!(collect_pid(pid), Err(Error::ProcessId), "{pid}");
        }
        assert_eq!(collect_pid("+0X4a0"), Ok(1184));
    }

    #[test]
    fn rejects_second_sign_in_other_pid_radices() {
        for pid in ["0o+4", "0b+1", "++1184"] {
            assert_eq!(collect_pid(pid), Err(Error::ProcessId), "{pid}");
        }
    }

    #[test]
    fn retained_logon_ui_trace() {
        compare(summarise(fixture!("retained.txt")).unwrap(), fixture!("retained.json"));
    }
}
