//! Offline analysis of per-process logon DDI logs and boot collection output.
use regex::Regex;
use serde::Serialize;
use std::{borrow::Cow, collections::BTreeMap, sync::LazyLock};

static STATUS: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"\A(.*?) 0x([0-9a-f]{8}) PID=0x[0-9a-f]{8}\z").expect("status pattern"));
static DECIMAL_DIGIT: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r"\A\p{Nd}\z").expect("Unicode decimal digit pattern"));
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
    Ok((name, parse_pid(pid.trim(), false)?))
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

// Python's int() converts Unicode decimal digits to ASCII before parsing.
// Unicode assigns decimal digits in consecutive groups of ten, zero first.
fn ascii_decimal_digit(digit: char) -> char {
    let is_decimal = |digit: char| DECIMAL_DIGIT.is_match(digit.encode_utf8(&mut [0; 4]));
    if digit.is_ascii() || !is_decimal(digit) {
        return digit;
    }
    let code = u32::from(digit);
    let mut start = code;
    while char::from_u32(start - 1).is_some_and(is_decimal) {
        start -= 1;
    }
    char::from(b'0' + ((code - start) % 10) as u8)
}

fn parse_pid(pid: &str, auto_radix: bool) -> Result<u32, Error> {
    let pid = if pid.is_ascii() {
        Cow::Borrowed(pid)
    } else {
        Cow::Owned(pid.chars().map(ascii_decimal_digit).collect())
    };
    let negative = pid.starts_with('-');
    let value = pid.strip_prefix(['+', '-']).unwrap_or(&pid);
    let radix = if auto_radix {
        match value.as_bytes() {
            [b'0', b'x' | b'X', ..] => 16,
            [b'0', b'o' | b'O', ..] => 8,
            [b'0', b'b' | b'B', ..] => 2,
            _ => 10,
        }
    } else {
        10
    };
    let digits = if radix == 10 {
        value
    } else {
        value[2..].strip_prefix('_').unwrap_or(&value[2..])
    };

    let mut count = 0;
    let mut pid = 0_u32;
    for group in digits.split('_') {
        if group.is_empty() {
            return Err(Error::ProcessId);
        }
        for digit in group.chars() {
            let digit = digit.to_digit(radix).ok_or(Error::ProcessId)?;
            pid = pid
                .checked_mul(radix)
                .and_then(|pid| pid.checked_add(digit))
                .ok_or(Error::ProcessId)?;
            count += 1;
        }
    }
    // CPython's default limit applies to decimal digits, excluding signs and separators.
    if (radix == 10 && count > 4300)
        || (pid != 0 && (negative || (auto_radix && radix == 10 && digits.starts_with('0'))))
    {
        return Err(Error::ProcessId);
    }
    Ok(pid)
}

// Python str.strip() and str.split() include the information separators
// U+001C through U+001F in addition to Unicode White_Space.
fn python_whitespace(ch: char) -> bool {
    ch.is_whitespace() || matches!(ch, '\x1c'..='\x1f')
}

pub fn parse_collect(text: &str) -> Result<Collection<'_>, Error> {
    let mut output = Collection::default();
    for line in super::split_lines(text) {
        let line = line.trim_matches(python_whitespace);
        let (kind, rest) = line.split_once(' ').unwrap_or((line, ""));
        match kind {
            "fault" => {
                let mut fields = rest.split(python_whitespace).filter(|field| !field.is_empty());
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
                    pid: parse_pid(pid, true)?,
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
    fn legacy_pid_spellings() {
        #[derive(serde::Deserialize)]
        #[serde(untagged)]
        enum Spelling {
            Literal(String),
            Zeroes(usize),
        }

        // Recorded from the unchanged Python parse_collect and process_of.
        for line in fixture!("pid_spellings.jsonl").lines() {
            let (spelling, fault, filename): (Spelling, Option<i64>, Option<i64>) = serde_json::from_str(line).unwrap();
            let pid = match spelling {
                Spelling::Literal(pid) => pid,
                Spelling::Zeroes(count) => "0".repeat(count),
            };
            let expected = |value: Option<i64>| value.and_then(|pid| u32::try_from(pid).ok()).ok_or(Error::ProcessId);
            assert_eq!(collect_pid(&pid), expected(fault), "fault PID {pid:?}");
            assert_eq!(
                process_of(&format!("app-{pid}.log")).map(|(_, pid)| pid),
                expected(filename),
                "filename PID {pid:?}",
            );
        }
    }

    #[test]
    fn retained_logon_ui_trace() {
        compare(summarise(fixture!("retained.txt")).unwrap(), fixture!("retained.json"));
    }
}
