//! Driver-load summary from the extracted tracerpt boot-trace CSV.

use std::collections::{BTreeMap, BTreeSet};

use super::flip_order::csv_row;

struct Event {
    ticks: u64,
    provider: String,
    id: u16,
    tid: String,
    payload: Vec<String>,
}

impl Event {
    fn is(&self, provider: &str, id: u16) -> bool {
        self.provider == provider && self.id == id
    }

    fn name(&self) -> &str {
        self.payload.get(1).map_or("", String::as_str)
    }
}

/// A missing load is distinct from an invalid CSV export.
pub fn summary(mut csv: &str, boot_filetime: u64, service: &str) -> Result<Option<String>, &'static str> {
    use std::fmt::Write as _;

    let invalid = |_| "invalid tracerpt CSV";
    if csv.is_empty() {
        return Err("missing tracerpt CSV header");
    }
    csv_row(&mut csv).map_err(invalid)?;
    let mut events = Vec::new();
    while !csv.is_empty() {
        let row = csv_row(&mut csv).map_err(invalid)?;
        if row.len() < 19 {
            continue;
        }
        let Ok(ticks) = row[16].trim().parse() else { continue };
        events.push(Event {
            ticks,
            provider: row[0].trim().trim_start_matches("Microsoft-Windows-").into(),
            id: row[2].trim().parse().unwrap_or_default(),
            tid: row[10].trim().into(),
            payload: row[19..]
                .iter()
                .map(|value| value.trim().trim_matches('"').into())
                .collect(),
        });
    }
    events.sort_by_key(|event| event.ticks);
    let find = |provider, id, text: &str, after| {
        events
            .iter()
            .find(|event| event.is(provider, id) && event.ticks >= after && event.payload.join(" | ").contains(text))
    };
    let Some(begin) = find("Kernel-PnP", 212, service, 0) else {
        return Ok(None);
    };
    let Some(end) = find("Kernel-PnP", 213, service, begin.ticks) else {
        return Ok(None);
    };
    let ms = |ticks| (i128::from(ticks) - i128::from(boot_filetime)) as f64 / 10_000.0;
    let elapsed = |start, stop| (stop - start) as f64 / 10_000.0;
    let duration = elapsed(begin.ticks, end.ticks);
    let mut output = format!("{} events; PnP load of {service}: ", events.len());
    if let Some(image) = find("Kernel-Process", 5, &format!("{service}.sys"), begin.ticks) {
        writeln!(
            output,
            "{:.0} -> {:.0} ms ({duration:.0} ms); image mapped at {:.0} ms",
            ms(begin.ticks),
            ms(end.ticks),
            ms(image.ticks)
        )
        .unwrap();
    } else {
        writeln!(output, "{duration:.0} ms").unwrap();
    }

    let mut started = None;
    let mut names = Vec::new();
    let mut spent = 0.0;
    let mut counts = BTreeMap::<_, usize>::new();
    let mut first = Vec::new();
    for event in events.iter().filter(|event| {
        event.provider == "CodeIntegrity" && event.tid == begin.tid && (begin.ticks..=end.ticks).contains(&event.ticks)
    }) {
        match event.id {
            3012 => {
                started = Some(event.ticks);
                names.push(event.name());
            }
            3011 => {
                if let Some(start) = started.take() {
                    spent += elapsed(start, event.ticks);
                }
            }
            3016 | 3075 | 3088 | 3091 => {
                let payload: String = event.payload.join(" | ").chars().take(300).collect();
                let line = format!("CodeIntegrity {}: {payload}", event.id);
                let count = counts.entry(line.clone()).or_default();
                if *count == 0 {
                    first.push((event.ticks, line));
                }
                *count += 1;
            }
            _ => {}
        }
    }
    write!(
        output,
        "catalogs checked by the loading thread: {} ({} distinct), {spent:.0} ms in those checks",
        names.len(),
        names.iter().collect::<BTreeSet<_>>().len()
    )
    .unwrap();
    if let Some(name) = names.first() {
        write!(output, "; first: {name}").unwrap();
    }
    output.push('\n');
    for (tick, line) in first {
        writeln!(output, "  {:8.1} x{} {line}", ms(tick), counts[&line]).unwrap();
    }

    let mut starts = BTreeMap::new();
    let mut loads = BTreeMap::new();
    for event in events
        .iter()
        .filter(|event| event.provider == "Kernel-PnP" && !event.payload.is_empty())
    {
        let name: String = event.name().chars().filter(|c| !c.is_whitespace()).collect();
        match event.id {
            212 => {
                loads.remove(&name);
                starts.insert(name, event.ticks);
            }
            213 => {
                if let Some(start) = starts.remove(&name) {
                    loads.insert(name, event.ticks - start);
                }
            }
            _ => {}
        }
    }
    let mut slow: Vec<_> = loads.into_iter().map(|(name, ticks)| (ticks, name)).collect();
    slow.sort_unstable_by(|a, b| b.cmp(a));
    let longest = slow
        .iter()
        .take(4)
        .map(|(ticks, name)| format!("{name} {:.0}", elapsed(0, *ticks)))
        .collect::<Vec<_>>()
        .join(", ");
    writeln!(output, "longest driver loads (ms): {longest}").unwrap();
    Ok(Some(output))
}

#[cfg(test)]
mod tests {
    use super::*;

    const CSV: &str = include_str!("../../../../tests/fixtures/collectors/boot_trace/events.csv");

    #[test]
    fn replays_legacy_boot_load_summary() {
        assert_eq!(
            summary(CSV, 100000000, "osvgpu-wddm").unwrap().as_deref(),
            Some(include_str!(
                "../../../../tests/fixtures/collectors/boot_trace/legacy.txt"
            )),
        );
        assert_eq!(summary(CSV, 100000000, "absent").unwrap(), None);
    }
}
