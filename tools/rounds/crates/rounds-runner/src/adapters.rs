use serde_json::{Value, json};
use std::collections::{BTreeMap, BTreeSet};

pub type Interfaces = BTreeMap<String, Vec<String>>;

pub fn blocks(raw: &str) -> Vec<String> {
    raw.replace("\r\n", "\n").split("\n\n").map(str::to_owned).collect()
}

pub fn field<'a>(block: &'a str, label: &str) -> Option<&'a str> {
    block
        .lines()
        .filter_map(|line| line.split_once(':'))
        .find_map(|(key, value)| key.trim().eq_ignore_ascii_case(label).then_some(value.trim()))
}

pub fn parse_interfaces(raw: &str) -> (Interfaces, usize) {
    let mut result = Interfaces::new();
    let mut rejected = 0;
    for block in blocks(raw) {
        let path = field(&block, "Interface Path").filter(|path| !path.is_empty() && !path.contains('\0'));
        let id = field(&block, "Device Instance ID").filter(|id| !id.is_empty());
        match (path, id) {
            (Some(path), Some(id)) => result.entry(id.to_ascii_uppercase()).or_default().push(path.into()),
            _ if path.is_some() || id.is_some() || block.contains("Interface Class GUID:") => rejected += 1,
            _ => {}
        }
    }
    (result, rejected)
}

fn error(reason: &str, status: Option<i32>) -> (Option<String>, Value) {
    (
        None,
        json!({"reason":reason,"status":status.map(|status| format!("0x{:08x}",status as u32))}),
    )
}

fn join(
    id: &str,
    interfaces: Option<&Interfaces>,
    enumerated: &BTreeSet<String>,
    mut open: impl FnMut(&str) -> Result<String, i32>,
) -> (Option<String>, Value) {
    let Some(interfaces) = interfaces else {
        return error("interfaces-unavailable", None);
    };
    let Some(paths) = interfaces.get(&id.to_ascii_uppercase()) else {
        return error("no-interface", None);
    };
    let mut unique = BTreeSet::new();
    let mut first_failure = None;
    for path in paths {
        match open(path) {
            Ok(luid) => {
                unique.insert(luid);
            }
            Err(status) => {
                first_failure.get_or_insert(status);
            }
        }
    }
    if unique.len() > 1 {
        return error("ambiguous", None);
    }
    if let Some(status) = first_failure {
        return error("open-failed", Some(status));
    }
    let Some(luid) = unique.into_iter().next() else {
        return error("no-interface", None);
    };
    if !enumerated.contains(&luid) {
        return error("not-enumerated", None);
    }
    (Some(luid), Value::Null)
}

fn hardware_id(id: &str, key: &str, width: usize) -> Option<String> {
    let (_, part) = id.split_once(key)?;
    let hex = part.get(..width)?;
    hex.bytes()
        .all(|b| b.is_ascii_hexdigit())
        .then(|| hex.to_ascii_uppercase())
}

fn named<'a>(line: &'a str, label: &str) -> Option<&'a str> {
    let (key, value) = line.split_once(':')?;
    key.trim().eq_ignore_ascii_case(label).then(|| value.trim())
}

fn bound_driver_version<'a>(lines: &[&'a str], installed: &str) -> Option<&'a str> {
    let mut bound = false;
    for line in lines
        .iter()
        .skip_while(|line| !line.trim().eq_ignore_ascii_case("Matching Drivers:"))
        .skip(1)
    {
        if let Some(name) = named(line, "Driver Name") {
            bound = name.eq_ignore_ascii_case(installed);
        } else if bound && let Some(version) = named(line, "Driver Version") {
            return Some(version);
        }
    }
    None
}

#[derive(Clone, Copy)]
pub enum ProblemCodePolicy {
    Legacy,
    Dwm,
}

pub fn inventory(
    raw: &str,
    interfaces: Option<&Interfaces>,
    enumerated: Result<BTreeSet<String>, i32>,
    mut open: impl FnMut(&str) -> Result<String, i32>,
    problem_codes: ProblemCodePolicy,
) -> Value {
    let mut adapters = Vec::new();
    let mut matched = BTreeSet::new();
    let mut devices: Vec<Vec<&str>> = Vec::new();
    for line in raw.lines() {
        if named(line, "Instance ID")
            .or_else(|| named(line, "Device Instance ID"))
            .is_some()
        {
            devices.push(Vec::new());
        }
        if let Some(device) = devices.last_mut() {
            device.push(line);
        }
    }
    for lines in devices {
        let header: String = lines
            .iter()
            .copied()
            .take_while(|line| !line.trim().eq_ignore_ascii_case("Matching Drivers:"))
            .collect::<Vec<_>>()
            .join("\n");
        let block = header;
        let id = field(&block, "Instance ID")
            .or_else(|| field(&block, "Device Instance ID"))
            .unwrap();
        let inf = field(&block, "Driver Name");
        let hardware = id.to_ascii_uppercase();
        let reported = field(&block, "Problem Code");
        let code = reported.and_then(|raw| {
            let code = raw.split_whitespace().next()?;
            code.strip_prefix("0x")
                .map_or_else(|| code.parse(), |hex| u32::from_str_radix(hex, 16))
                .ok()
        });
        let status = field(&block, "Status");
        let problem = match problem_codes {
            ProblemCodePolicy::Legacy => Some(code.unwrap_or(if status == Some("Disabled") { 22 } else { 0 })),
            ProblemCodePolicy::Dwm if reported.is_some() => code,
            ProblemCodePolicy::Dwm => match status {
                Some("Started") => Some(0),
                Some("Disabled") => Some(22),
                _ => None,
            },
        };
        let (luid, luid_error) = match &enumerated {
            Ok(enumerated) => join(id, interfaces, enumerated, &mut open),
            Err(status) => error("interfaces-unavailable", Some(*status)),
        };
        matched.extend(luid.iter().cloned());
        adapters.push((
            id.to_owned(),
            json!({
                "description":field(&block,"Device Description"),
                "vendor_id":hardware_id(&hardware,"VEN_",4),
                "device_id":hardware_id(&hardware,"DEV_",4),
                "subsys_id":hardware_id(&hardware,"SUBSYS_",8),
                "instance_id":id,"luid":luid,"luid_error":luid_error,"problem_code":problem,
                "driver_store_path":Value::Null,
                "inf_name":inf,
                "driver_version":field(&block,"Driver Version").or_else(|| bound_driver_version(&lines, inf?))
                    .and_then(|version| version.split_whitespace().last()),
            }),
        ));
    }
    adapters.sort_by(|(a, _), (b, _)| a.cmp(b));
    json!({"adapters":adapters.into_iter().map(|(_,value)|value).collect::<Vec<_>>(),
        "unmatched_luids":enumerated.unwrap_or_default().difference(&matched).collect::<Vec<_>>()})
}

#[cfg(test)]
mod tests {
    use super::*;
    const A: &str = "00000000:00000100";
    const B: &str = "ffffffff:00000200";
    const DEVICES: &str = include_str!("../../../tests/fixtures/runner-spec/pnputil-devices.txt");
    const PATHS: &str = include_str!("../../../tests/fixtures/runner-spec/pnputil-interfaces.txt");

    #[test]
    fn joins_luid_and_preserves_every_failure_reason() {
        let (mut interfaces, bad) = parse_interfaces(PATHS);
        assert_eq!(bad, 1);
        let id = r"PCI\VEN_10DE&DEV_1234&SUBSYS_12345678\0";
        let enumerate = || BTreeSet::from([A.into(), B.into()]);
        let result = inventory(
            DEVICES,
            Some(&interfaces),
            Ok(enumerate()),
            |_| Ok(A.into()),
            ProblemCodePolicy::Legacy,
        );
        assert_eq!(result["adapters"][0]["vendor_id"], "10DE");
        assert_eq!(result["adapters"][0]["luid"], A);
        assert_eq!(result["adapters"][0]["luid_error"], Value::Null);
        assert_eq!(result["unmatched_luids"], json!([B]));

        let (luid, failure) = join(id, Some(&interfaces), &BTreeSet::new(), |_| Ok(A.into()));
        assert_eq!(luid, None);
        assert_eq!(failure["reason"], "not-enumerated");
        assert_eq!(
            join(id, None, &enumerate(), |_| unreachable!()).1["reason"],
            "interfaces-unavailable"
        );
        assert_eq!(
            join("missing", Some(&interfaces), &enumerate(), |_| unreachable!()).1["reason"],
            "no-interface"
        );
        let failure = join(id, Some(&interfaces), &enumerate(), |_| Err(0xc0000001u32 as i32)).1;
        assert_eq!(failure, json!({"reason":"open-failed","status":"0xc0000001"}));
        interfaces.get_mut(id).unwrap().push("second".into());
        let failure = join(id, Some(&interfaces), &enumerate(), |path| {
            Ok(if path == "second" { B } else { A }.into())
        })
        .1;
        assert_eq!(failure["reason"], "ambiguous");
    }
}

#[cfg(test)]
mod inventory_tests {
    use super::*;

    #[test]
    fn reports_problem_code_and_bound_package_for_each_instance() {
        let devices = r"Instance ID: PCI\VEN_10DE&DEV_26B1\test0
Driver Name: oem99.inf
Problem Code: 0

Instance ID: PCI\VEN_10DE&DEV_26B1\test
Driver Name: oem10.inf
Problem Code: 0x2B (CM_PROB_FAILED_POST_START)

Matching Drivers:
Driver Name: oem99.inf
Driver Version: 01/01/2026 9.9.9.9

Driver Name: OEM10.inf
Driver Version: 01/02/2026 1.2.3.4";
        let result = inventory(
            devices,
            None,
            Ok(BTreeSet::new()),
            |_| unreachable!(),
            ProblemCodePolicy::Legacy,
        );
        let adapters = result["adapters"].as_array().unwrap();
        assert_eq!(adapters.len(), 2);
        let target = &adapters[0];
        assert_eq!(target["instance_id"], r"PCI\VEN_10DE&DEV_26B1\test");
        assert_eq!(target["inf_name"], "oem10.inf");
        assert_eq!(target["problem_code"], 43);
        assert_eq!(target["driver_version"], "1.2.3.4");
        let neighbor = &adapters[1];
        assert_eq!(neighbor["instance_id"], r"PCI\VEN_10DE&DEV_26B1\test0");
        assert_eq!(neighbor["inf_name"], "oem99.inf");
        assert_eq!(neighbor["problem_code"], 0);
    }

    #[test]
    fn generic_adapter_inventory_preserves_legacy_problem_code_fallback() {
        for (fields, expected) in [
            ("", 0),
            ("Status: Disconnected", 0),
            ("Status: Started\nProblem Code: unknown", 0),
            ("Status: Disabled", 22),
            ("Status: Disabled\nProblem Code: unknown", 22),
            ("Status: Disabled\nProblem Code: 0x2B", 43),
        ] {
            let raw = format!("Instance ID: PCI\\TEST\n{fields}");
            let result = inventory(
                &raw,
                None,
                Ok(BTreeSet::new()),
                |_| unreachable!(),
                ProblemCodePolicy::Legacy,
            );
            assert_eq!(result["adapters"][0]["problem_code"], expected, "{fields}");
        }
    }

    #[test]
    fn dwm_adapter_inventory_preserves_missing_problem_code() {
        use crate::dwm::identity::installed_driver;
        for (fields, expected) in [
            ("", None),
            ("Status: Disconnected", None),
            ("Status: Started\nProblem Code: unknown", None),
            ("Status: Disabled\nProblem Code: unknown", None),
            ("Status: Started", Some(0)),
            ("Status: Disabled", Some(22)),
            ("Status: Disconnected\nProblem Code: 0x2B", Some(43)),
        ] {
            let instance = r"PCI\TEST";
            let raw = format!("Instance ID: {instance}\nDriver Version: 1.2.3.4\n{fields}");
            let result = inventory(
                &raw,
                None,
                Ok(BTreeSet::new()),
                |_| unreachable!(),
                ProblemCodePolicy::Dwm,
            );
            assert_eq!(result["adapters"][0]["problem_code"], json!(expected), "{fields}");
            assert_eq!(
                installed_driver(&result, instance).ok().map(|(_, _, code)| code),
                expected,
                "{fields}"
            );
        }
    }

    #[test]
    fn matches_the_bound_driver_and_reports_enumeration_status() {
        let devices = "Instance ID: PCI\\VEN_10DE&DEV_1234\\0\nDriver Name: oem27.inf\n\nMatching Drivers:\n\
            Driver Name: oem99.inf\nDriver Version: 12/01/2026 9.9.9.9\n\n\
            Driver Name: OEM27.inf\nDriver Version: 12/03/2026 1.2.3.4";
        let result = inventory(
            devices,
            None,
            Err(0xc0000023_u32 as i32),
            |_| unreachable!(),
            ProblemCodePolicy::Legacy,
        );
        let driver = &result["adapters"][0];
        assert_eq!(driver["driver_version"], "1.2.3.4");
        assert_eq!(driver["driver_store_path"], Value::Null);
        assert_eq!(
            driver["luid_error"],
            json!({"reason":"interfaces-unavailable","status":"0xc0000023"})
        );
        assert_eq!(result["unmatched_luids"], json!([]));
    }
}
