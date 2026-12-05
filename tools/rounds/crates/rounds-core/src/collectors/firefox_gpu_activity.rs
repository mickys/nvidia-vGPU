//! Replay Firefox GPU Engine attribution against process and DXGI observations.

use super::{flip_order::csv_row_preserving_whitespace, split_lines};
use crate::utc::parse_utc_seconds;
use regex::Regex;
use serde::Deserialize;
use std::collections::BTreeMap;
use std::sync::LazyLock;
use std::time::Duration;

#[derive(Deserialize)]
pub struct Input<'a> {
    pub desktop_before: &'a str,
    pub desktop_after: &'a str,
    pub process_before: &'a str,
    pub process_after: &'a str,
    pub engines: &'a str,
    pub capture_run: &'a str,
    pub root: &'a str,
    pub worker: &'a str,
    pub role: &'a str,
    pub start: &'a str,
    pub end: &'a str,
    pub profile: &'a str,
    pub executable: &'a str,
}

#[derive(Debug, PartialEq, Eq)]
pub struct Activity {
    pub luid: String,
    pub pci: String,
    pub software: bool,
    pub samples: usize,
    pub description: String,
}

type Result<T> = std::result::Result<T, &'static str>;

fn require(condition: bool, reason: &'static str) -> Result<()> {
    condition.then_some(()).ok_or(reason)
}

pub(crate) fn utc(value: &str) -> Result<Duration> {
    let bad = "expected an ISO UTC timestamp ending in Z";
    let value = value.strip_suffix('Z').ok_or(bad)?;
    let (seconds, micros) = if let Some((seconds, fraction)) = value.split_once('.') {
        require(
            !fraction.is_empty() && fraction.bytes().all(|b| b.is_ascii_digit()),
            bad,
        )?;
        // datetime.fromisoformat truncates fractional seconds to microseconds.
        let micros = fraction
            .bytes()
            .chain(std::iter::repeat(b'0'))
            .take(6)
            .fold(0, |value, digit| value * 10 + u64::from(digit - b'0'));
        (seconds, micros)
    } else {
        (value, 0)
    };
    Ok(parse_utc_seconds(&format!("{seconds}Z")).ok_or(bad)? + Duration::from_micros(micros))
}

static BOOT: LazyLock<Regex> =
    LazyLock::new(|| Regex::new(r#"^(begin|end) utc=(\S+) boot_status=0x00000000 boot="(.+)"$"#).unwrap());
static ADAPTER: LazyLock<Regex> = LazyLock::new(|| {
    Regex::new(
        r#"^adapter\[\d+\] luid=([0-9a-f]{8}:[0-9a-f]{8}) pci=([0-9a-f]+:[0-9a-f]+) subsys=[0-9a-f]+ rev=[0-9a-f]+ flags=0x([0-9a-f]+) description="(.*)"$"#,
    )
    .unwrap()
});
static PROFILE: LazyLock<Regex> = LazyLock::new(|| Regex::new(r#"(?:^|\s)-profile\s+(?:"([^"]+)"|(\S+))"#).unwrap());
static ENGINE: LazyLock<Regex> = LazyLock::new(|| {
    Regex::new(r"^pid_([0-9]+)_luid_0x([0-9a-f]{8})_0x([0-9a-f]{8})_phys_[0-9]+_eng_[0-9]+_engtype_.+$").unwrap()
});

#[derive(PartialEq, Eq)]
struct DesktopIdentity<'a> {
    boot: &'a str,
    session: &'a str,
    inventory: Vec<&'a str>,
    topology: Vec<&'a str>,
}

struct Desktop<'a> {
    start: Duration,
    end: Duration,
    identity: DesktopIdentity<'a>,
    adapters: BTreeMap<&'a str, (&'a str, bool, &'a str)>,
}

fn desktop(text: &str) -> Result<Desktop<'_>> {
    let lines: Vec<_> = split_lines(text.trim_start_matches('\u{feff}')).collect();
    require(lines.last() == Some(&"evidence=complete"), "incomplete desktop capture")?;
    let markers: Vec<_> = lines
        .iter()
        .filter(|line| line.starts_with("begin ") || line.starts_with("end "))
        .map(|line| BOOT.captures(line).ok_or("missing desktop boot markers"))
        .collect::<Result<_>>()?;
    let [begin, end] = markers.as_slice() else {
        return Err("missing desktop boot markers");
    };
    require(
        begin[1] == *"begin" && end[1] == *"end" && begin[3] == end[3],
        "desktop boot changed",
    )?;
    let sessions: Vec<_> = lines.iter().filter_map(|line| line.strip_prefix("session=")).collect();
    let [session] = sessions.as_slice() else {
        return Err("missing desktop session");
    };
    require(
        !session.is_empty() && session.bytes().all(|b| b.is_ascii_digit()),
        "missing desktop session",
    )?;
    let mut walks = vec![Vec::new()];
    let mut topology = Vec::new();
    for line in lines {
        if line.starts_with("adapter[") || line.starts_with("gdi[") {
            walks.last_mut().unwrap().push(line);
        } else if line.starts_with("factory_current=") {
            walks.push(Vec::new());
        }
        if [
            "path[",
            "primary_path=",
            "capture paths=",
            "recheck paths=",
            "confirm paths=",
        ]
        .iter()
        .any(|prefix| line.starts_with(prefix))
        {
            topology.push(line);
        }
    }
    let [inventory, second, trailing] = walks.as_slice() else {
        return Err("desktop adapter inventory changed within capture");
    };
    require(
        !inventory.is_empty() && inventory == second && trailing.is_empty(),
        "desktop adapter inventory changed within capture",
    )?;
    let mut adapters = BTreeMap::new();
    for line in inventory {
        if let Some(fields) = ADAPTER.captures(line) {
            let [luid, pci, flags, description] = fields.extract().1;
            let software = u8::from_str_radix(&flags[flags.len() - 1..], 16).unwrap() & 2 != 0;
            require(
                adapters.insert(luid, (pci, software, description)).is_none(),
                "duplicate adapter LUID",
            )?;
        }
    }
    require(!adapters.is_empty(), "missing DXGI adapters")?;
    require(
        topology.iter().any(|line| line.starts_with("primary_path="))
            && topology.iter().any(|line| line.starts_with("path[")),
        "missing desktop topology",
    )?;
    let start = utc(&begin[2])?;
    let finish = utc(&end[2])?;
    require(start <= finish, "invalid desktop capture interval")?;
    Ok(Desktop {
        start,
        end: finish,
        adapters,
        identity: DesktopIdentity {
            boot: begin.get(3).unwrap().as_str(),
            session,
            inventory: inventory.clone(),
            topology,
        },
    })
}

fn csv<const N: usize>(text: &str, wanted: [&str; N]) -> Result<Vec<[String; N]>> {
    let mut text = text.strip_prefix('\u{feff}').unwrap_or(text);
    let headers = csv_row_preserving_whitespace(&mut text).map_err(|_| "invalid CSV header")?;
    let columns = wanted.map(|header| headers.iter().rposition(|key| key == header));
    let mut rows = Vec::new();
    while !text.is_empty() {
        let blank = text.starts_with(['\r', '\n']);
        let row = csv_row_preserving_whitespace(&mut text).map_err(|_| "invalid CSV row")?;
        if blank {
            continue;
        }
        let mut selected = std::array::from_fn(|_| String::new());
        for (field, column) in selected.iter_mut().zip(columns) {
            *field = row
                .get(column.ok_or("missing CSV column")?)
                .ok_or("missing CSV field")?
                .clone();
        }
        rows.push(selected);
    }
    Ok(rows)
}

struct Snapshot {
    observed: Duration,
    birth: Duration,
    identity: [[String; 4]; 2],
}

fn snapshot(text: &str, input: &Input<'_>, session: &str) -> Result<Snapshot> {
    let rows = csv(
        text,
        [
            "ProcessId",
            "ParentProcessId",
            "SessionId",
            "CommandLine",
            "ExecutablePath",
            "CreationUtc",
            "ObservedUtc",
        ],
    )?;
    let select = |pid: &str| {
        let mut rows = rows.iter().filter(|row| row[0] == pid);
        let row = rows.next().ok_or("Firefox process missing or restarted")?;
        require(rows.next().is_none(), "duplicate Firefox PID")?;
        Ok::<_, &str>(row)
    };
    let parent = select(input.root)?;
    let child = select(input.worker)?;
    for row in [parent, child] {
        let executable = row[4].to_lowercase();
        require(
            row[2] == session && executable == input.executable.to_lowercase() && executable.ends_with(r"\firefox.exe"),
            "Firefox executable or session mismatch",
        )?;
        require(utc(&row[5])? < utc(&row[6])?, "invalid Firefox process lifetime")?;
    }
    require(parent[6] == child[6], "mixed process snapshot")?;
    let command = parent[3].to_lowercase();
    let mut profiles = PROFILE.captures_iter(&command);
    let observed_profile = profiles
        .next()
        .and_then(|capture| capture.get(1).or_else(|| capture.get(2)));
    require(
        observed_profile.is_some_and(|profile| profile.as_str() == input.profile.to_lowercase())
            && profiles.next().is_none(),
        "Firefox profile mismatch",
    )?;
    let birth = utc(&parent[5])?;
    require(
        child[1] == input.root
            && child[3].split_whitespace().any(|arg| arg == "-contentproc")
            && child[3].split_whitespace().last() == Some(input.role)
            && birth <= utc(&child[5])?,
        "Firefox worker role or parent mismatch",
    )?;
    Ok(Snapshot {
        observed: utc(&parent[6])?,
        birth,
        identity: [parent, child].map(|row| [5, 1, 3, 4].map(|index| row[index].clone())),
    })
}

/// Attribute positive intervals to a same-boot adapter after validating process identity.
/// Use `collect_strict` when qualifying the hardware module evidence.
pub fn collect(input: &Input<'_>) -> std::result::Result<Vec<Activity>, String> {
    collect_inner(input, None)
}

/// Require one hardware adapter and bind its activity to the retained launch and module evidence.
pub fn collect_strict(
    input: &Input<'_>,
    evidence: &super::firefox_launch_boundary::ModuleEvidence<'_>,
) -> std::result::Result<Vec<Activity>, String> {
    collect_inner(input, Some(evidence))
}

fn collect_inner(
    input: &Input<'_>,
    evidence: Option<&super::firefox_launch_boundary::ModuleEvidence<'_>>,
) -> std::result::Result<Vec<Activity>, String> {
    require(
        input.root != input.worker,
        "Firefox worker must be distinct from the root process",
    )?;
    let (start, end) = (utc(input.start)?, utc(input.end)?);
    let before = desktop(input.desktop_before)?;
    let after = desktop(input.desktop_after)?;
    require(
        before.identity == after.identity,
        "desktop topology, boot, session or adapter inventory changed",
    )?;
    let prior = snapshot(input.process_before, input, before.identity.session)?;
    let later = snapshot(input.process_after, input, before.identity.session)?;
    require(
        prior.identity == later.identity,
        "Firefox process identity changed (restart or PID reuse)",
    )?;
    #[derive(Deserialize)]
    #[serde(rename_all = "camelCase")]
    struct Owner<'a> {
        owner_pid: u32,
        owner_created_utc: &'a str,
        module_receipt_status: Option<serde_json::Value>,
        module_receipt_sha256: Option<serde_json::Value>,
    }
    let owner: Owner<'_> =
        serde_json::from_str(input.capture_run.trim_start_matches('\u{feff}')).map_err(|error| error.to_string())?;
    require(owner.owner_pid.to_string() == input.root, "capture owner PID mismatch")?;
    require(
        utc(owner.owner_created_utc)?.abs_diff(prior.birth) < Duration::from_micros(1),
        "capture owner birth mismatch",
    )?;
    require(
        before.end <= prior.observed
            && prior.observed <= start
            && start < end
            && end <= later.observed
            && later.observed <= after.start,
        "process and desktop captures do not bracket the workload",
    )?;

    let mut previous = BTreeMap::new();
    let mut counts = BTreeMap::new();
    for [stamp, instance, status, value] in
        csv(input.engines, ["TimestampUtc", "InstanceName", "Status", "CookedValue"])?
    {
        let instance = instance.to_ascii_lowercase();
        let Some(fields) = ENGINE.captures(&instance) else {
            continue;
        };
        let [pid, high, low] = fields.extract().1;
        if pid != input.worker {
            continue;
        }
        let stamp = utc(&stamp)?;
        // Python float() accepts surrounding whitespace in the cooked value.
        let value: f64 = value.trim().parse().map_err(|_| "invalid cooked engine value")?;
        let valid = matches!(status.as_str(), "0" | "1") && value.is_finite() && value >= 0.0;
        if let Some((earlier, valid_before)) = previous.insert(instance.clone(), (stamp, valid)) {
            require(earlier < stamp, "unordered or duplicate engine samples")?;
            if valid_before
                && valid
                && value > 0.0
                && start <= earlier
                && stamp <= end
                && stamp - earlier <= Duration::from_secs(2)
            {
                let luid = format!("{high}:{low}");
                if !before.adapters.contains_key(luid.as_str()) {
                    return Err(format!("observed engine LUID {luid} absent from DXGI inventory"));
                }
                *counts.entry(luid).or_insert(0) += 1;
            }
        }
    }
    if let Some(evidence) = evidence {
        let luid = evidence.expected_luid.to_ascii_lowercase();
        require(
            counts.len() == 1 && counts.contains_key(&luid),
            "wrong adapter or fallback engine activity",
        )?;
        let (pci, software, _) = before.adapters[luid.as_str()];
        require(
            pci.to_ascii_lowercase().starts_with("10de:") && !software,
            "wrong or software adapter",
        )?;
        require(
            owner.module_receipt_status.as_ref().and_then(serde_json::Value::as_str) == Some("captured"),
            "module collection incomplete",
        )?;
        super::firefox_launch_boundary::bind_modules(
            evidence,
            input,
            before.identity.session,
            &prior.identity,
            owner.module_receipt_sha256.as_ref().and_then(serde_json::Value::as_str),
        )
        .map_err(|error| error.0)?;
    }
    Ok(counts
        .into_iter()
        .map(|(luid, samples)| {
            let (pci, software, description) = before.adapters[luid.as_str()];
            Activity {
                luid,
                pci: pci.into(),
                software,
                samples,
                description: description.into(),
            }
        })
        .collect())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fmt::Write as _;

    fn assert_legacy_recording(recording: &str) {
        #[derive(Deserialize)]
        struct Case<'a> {
            name: &'a str,
            args: Input<'a>,
            #[serde(rename = "exit")]
            exit_code: u8,
            stdout: String,
            stderr: String,
        }
        // CSV and JSON contain escapes, so deserialize into owned JSON strings first.
        let case: serde_json::Value = serde_json::from_str(recording).unwrap();
        let case = Case::deserialize(&case).unwrap();
        let (exit, stdout, stderr) = match collect(&case.args) {
            Ok(activity) => {
                let mut stdout = String::new();
                for entry in &activity {
                    writeln!(
                        stdout,
                        "pid={} role={} luid={} pci={} dxgi_software={} samples={} description={}",
                        case.args.worker,
                        case.args.role,
                        entry.luid,
                        entry.pci,
                        u8::from(entry.software),
                        entry.samples,
                        entry.description
                    )
                    .unwrap();
                }
                if activity.is_empty() {
                    stdout.push_str("evidence=no_positive_observation\n");
                } else {
                    stdout.push_str("evidence=process_engine_activity\n");
                }
                (u8::from(activity.is_empty()), stdout, String::new())
            }
            Err(reason) => (1, String::new(), format!("evidence=incomplete: {reason}\n")),
        };
        assert_eq!(
            (exit, stdout, stderr),
            (case.exit_code, case.stdout, case.stderr),
            "{}",
            case.name
        );
    }

    #[test]
    fn legacy_recordings() {
        let cases = include_str!("../../../../tests/fixtures/collectors/firefox_gpu_activity/cases.jsonl");
        for line in cases.lines() {
            assert_legacy_recording(line);
        }
    }

    #[test]
    fn quoted_status_padding() {
        assert_legacy_recording(include_str!(
            "../../../../tests/fixtures/collectors/firefox_gpu_activity/quoted_status_padding.json"
        ));
    }

    #[test]
    fn quoted_command_line_padding() {
        assert_legacy_recording(include_str!(
            "../../../../tests/fixtures/collectors/firefox_gpu_activity/quoted_command_line_padding.json"
        ));
    }
}
