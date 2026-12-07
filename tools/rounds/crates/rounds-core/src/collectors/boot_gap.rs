//! Replay host and guest clocks from cold boots on a common time axis.

use std::collections::BTreeMap;

use serde::Serialize;
use serde_json::{Map, Value, json};

const STEPS: &[&str] = &[
    "qemu_running",
    "kernel_boot",
    "driver_entry",
    "add_device",
    "start_device_begin",
    "start_device_end",
    "process_smss",
    "process_services",
    "process_qemu-ga",
    "agent",
    "start_device_s",
];

pub struct Boot<'a> {
    pub label: &'a str,
    pub host_log: &'a str,
    pub guest: &'a Map<String, Value>,
    pub offset_ms: f64,
}

#[derive(Debug, Serialize)]
pub struct Summary {
    pub boots: Vec<Map<String, Value>>,
    pub median: BTreeMap<&'static str, f64>,
    pub range: BTreeMap<&'static str, [f64; 2]>,
}

fn rounded(seconds: f64) -> f64 {
    // Decimal formatting provides nearest-even rounding, as in Python's round.
    format!("{seconds:.2}").parse().expect("formatted float")
}

fn row(boot: Boot<'_>) -> Result<Map<String, Value>, &'static str> {
    let mut marks = BTreeMap::new();
    for line in boot.host_log.lines() {
        let mut fields = line.split_whitespace();
        if let Some(key @ ("start" | "running" | "agent")) = fields.next() {
            let time = fields
                .next()
                .and_then(|time| time.parse::<f64>().ok())
                .filter(|time| time.is_finite())
                .ok_or("invalid host boot mark")?;
            marks.insert(key, time);
        }
    }
    let mark = |key| marks.get(key).copied().ok_or("missing host boot mark");
    let start = mark("start")?;
    let since = |time: &Value| {
        let seconds = (time.as_f64().ok_or("invalid guest boot mark")? + boot.offset_ms) / 1000.0 - start;
        if !seconds.is_finite() {
            return Err("invalid adjusted guest boot mark");
        }
        Ok(rounded(seconds))
    };
    let mut result = Map::new();
    result.insert("boot".into(), json!(boot.label));
    result.insert("qemu_running".into(), json!(rounded(mark("running")? - start)));
    result.insert("agent".into(), json!(rounded(mark("agent")? - start)));
    for (key, value) in boot.guest {
        let field = match key.as_str() {
            "kernel_boot" | "driver_entry" | "add_device" => json!(since(value)?),
            "pnp_events" => {
                let mut events = Vec::new();
                if !value.is_null() {
                    for event in value.as_array().ok_or("invalid PnP events")? {
                        let id = event["id"].as_u64().ok_or("invalid PnP event ID")?;
                        events.push(json!([id, since(&event["utc"])?]));
                    }
                }
                json!(events)
            }
            key if key.starts_with("process_") || key.starts_with("start_device_") => json!(since(value)?),
            _ => value.clone(),
        };
        result.insert(key.clone(), field);
    }
    if let Some((begin, end)) = result
        .get("start_device_begin")
        .and_then(Value::as_f64)
        .zip(result.get("start_device_end").and_then(Value::as_f64))
    {
        result.insert("start_device_s".into(), json!(rounded(end - begin)));
    }
    Ok(result)
}

/// Include the settling boot in the receipt, and use only measured boots for statistics.
pub fn summarise<'a>(
    settling: Option<Boot<'a>>,
    measured: impl IntoIterator<Item = Boot<'a>>,
) -> Result<Summary, &'static str> {
    let skip = usize::from(settling.is_some());
    let boots = settling
        .into_iter()
        .chain(measured)
        .map(row)
        .collect::<Result<Vec<_>, _>>()?;
    let mut median = BTreeMap::new();
    let mut range = BTreeMap::new();
    for &step in STEPS {
        let mut values: Vec<_> = boots[skip..].iter().filter_map(|row| row.get(step)?.as_f64()).collect();
        values.sort_by(f64::total_cmp);
        if let Some((&first, &last)) = values.first().zip(values.last()) {
            let middle = (values[(values.len() - 1) / 2] + values[values.len() / 2]) / 2.0;
            median.insert(step, rounded(middle));
            range.insert(step, [first, last]);
        }
    }
    Ok(Summary { boots, median, range })
}

#[cfg(test)]
#[path = "boot_gap_cases.rs"]
mod tests;
