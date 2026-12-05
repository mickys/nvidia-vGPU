pub mod identity;
pub mod shell;

use rounds_core::collectors::dwm_soak::managed::Counters;
use std::collections::BTreeMap;
use std::io;

type ProcessCounters = BTreeMap<u32, BTreeMap<u64, Counters>>;

fn fields(line: &str) -> Option<Vec<&str>> {
    Some(
        line.trim()
            .strip_prefix('"')?
            .strip_suffix('"')?
            .split("\",\"")
            .collect(),
    )
}

fn key(instance: &str) -> Option<(u32, u64)> {
    let mut parts = instance.strip_prefix("pid_")?.split('_');
    let pid = parts.next()?.parse().ok()?;
    if parts.next()? != "luid" {
        return None;
    }
    let hex = |part: &str| {
        let part = part.strip_prefix("0x")?;
        (part.len() == 8).then_some(())?;
        u32::from_str_radix(part, 16).ok()
    };
    let high = hex(parts.next()?)?;
    let low = hex(parts.next()?)?;
    Some((pid, (u64::from(high) << 32) | u64::from(low)))
}

/// Group the two independent observations by PID and exact LUID. An absent series stays absent.
pub fn counters(text: &str, dwm_pids: &[u32]) -> io::Result<ProcessCounters> {
    let bad = || io::Error::other("invalid DWM GPU counter sample");
    let mut rows = text.lines().filter_map(fields);
    let paths = rows.next().ok_or_else(bad)?;
    let values = rows.next().ok_or_else(bad)?;
    if !paths[0].starts_with("(PDH-CSV ") {
        return Err(bad());
    }
    if paths.len() < 2 || paths.len() != values.len() || rows.next().is_some() {
        return Err(bad());
    }
    let mut result = ProcessCounters::new();
    for (path, value) in paths.into_iter().zip(values).skip(1) {
        let path = path.to_ascii_lowercase();
        let (prefix, property) = path.rsplit_once(")\\").ok_or_else(bad)?;
        let (object, instance) = prefix.rsplit_once('(').ok_or_else(bad)?;
        let Some((pid, luid)) = key(instance) else {
            continue;
        };
        if !dwm_pids.contains(&pid) {
            continue;
        }
        let counters = result.entry(pid).or_default().entry(luid).or_insert(Counters {
            committed: None,
            engine_time: None,
        });
        let total = if object.ends_with("\\gpu process memory") && property == "total committed" {
            &mut counters.committed
        } else if object.ends_with("\\gpu engine") && property == "running time" {
            &mut counters.engine_time
        } else {
            return Err(bad());
        };
        let value = value.parse::<f64>().map_err(|_| bad())?;
        if !(0.0..i64::MAX as f64).contains(&value) {
            return Err(bad());
        }
        *total = Some(
            total
                .unwrap_or_default()
                .checked_add(value.round() as i64)
                .ok_or_else(bad)?,
        );
    }
    Ok(result)
}

#[cfg(test)]
mod tests {
    use super::*;

    const SAMPLE: &str = include_str!("../../../tests/fixtures/guest/dwm-provider-counters.csv");

    #[test]
    fn dwm_gpu_series_sum_by_pid_and_full_luid_without_inventing_zero() {
        let records = counters(SAMPLE, &[42]).unwrap();
        assert_eq!(records.len(), 1);
        assert_eq!(records[&42][&0x1_0000_0005].committed, Some(10));
        assert_eq!(records[&42][&0x1_0000_0005].engine_time, Some(20));
        assert_eq!(records[&42][&5].committed, None);
        assert_eq!(records[&42][&5].engine_time, Some(0));
    }

    #[test]
    fn counters_require_pdh_header() {
        assert!(counters(&SAMPLE.replace("(PDH-CSV 4.0)", "(unexpected)"), &[42]).is_err());
    }

    #[test]
    fn counters_require_matching_value_count() {
        assert!(counters(&SAMPLE.replace(",\"3.000000\"", ""), &[42]).is_err());
    }

    #[test]
    fn counters_require_supported_property() {
        let wrong_engine = SAMPLE.replacen("Running Time", "Utilization Percentage", 1);
        assert!(counters(&wrong_engine, &[42]).is_err());
        let wrong_memory = SAMPLE.replacen("Total Committed", "Dedicated Usage", 1);
        assert!(counters(&wrong_memory, &[42]).is_err());
    }

    #[test]
    fn counters_reject_nonnumeric_values() {
        assert!(counters(&SAMPLE.replace("15.000000", "unavailable"), &[42]).is_err());
    }

    #[test]
    fn counters_reject_negative_values() {
        assert!(counters(&SAMPLE.replace("15.000000", "-1.000000"), &[42]).is_err());
    }

    #[test]
    fn counters_reject_sum_overflow() {
        let excessive = SAMPLE
            .replace("15.000000", "5000000000000000000.000000")
            .replace(",\"5.000000\"", ",\"5000000000000000000.000000\"");
        assert!(counters(&excessive, &[42]).is_err());
    }
}
