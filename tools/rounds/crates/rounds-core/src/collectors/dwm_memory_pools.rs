//! Offline replay of card #399's PowerShell process and memory samples.

use serde::Deserialize;

const HEADER: &str = "\"tag\",\"utc\",\"name\",\"pid\",\"start\",\"working\",\"private\",\"virtual\",\"handles\",\"threads\",\"gdi\",\"user\",\"modules\",\"osvgpu\",\"osvgpu_names\",\"nonpaged\",\"paged\",\"committed\",\"available\"";

#[derive(Debug, Deserialize, PartialEq, Eq)]
pub struct Sample<'a> {
    pub tag: &'a str,
    pub utc: &'a str,
    pub name: &'a str,
    pub pid: u32,
    pub start: &'a str,
    pub working: u64,
    pub private: u64,
    #[serde(rename = "virtual")]
    pub virtual_bytes: u64,
    pub handles: u32,
    pub threads: u32,
    pub gdi: u32,
    pub user: u32,
    pub modules: u32,
    pub osvgpu: u32,
    pub osvgpu_names: &'a str,
    pub nonpaged: u64,
    pub paged: u64,
    pub committed: u64,
    pub available: u64,
}

fn number<T: std::str::FromStr>(field: &str) -> Result<T, &'static str> {
    field.parse().map_err(|_| "invalid sample counter")
}

/// Parse the quoted Export-Csv dialect emitted by the #399 sampler. Sample
/// names, tags and DLL lists contain no double quotes, and rows are single-line.
pub fn samples(csv: &str) -> Result<Vec<Sample<'_>>, &'static str> {
    let mut lines = csv.trim_start_matches('\u{feff}').lines();
    if lines.next() != Some(HEADER) {
        return Err("unexpected memory sample columns");
    }
    lines
        .map(|line| {
            let body = line
                .strip_prefix('"')
                .and_then(|line| line.strip_suffix('"'))
                .ok_or("unquoted memory sample")?;
            let fields: Vec<_> = body.split("\",\"").collect();
            let &[
                tag,
                utc,
                name,
                pid,
                start,
                working,
                private,
                virtual_bytes,
                handles,
                threads,
                gdi,
                user,
                modules,
                osvgpu,
                osvgpu_names,
                nonpaged,
                paged,
                committed,
                available,
            ] = fields.as_slice()
            else {
                return Err("wrong number of memory sample columns");
            };
            Ok(Sample {
                tag,
                utc,
                name,
                pid: number(pid)?,
                start,
                working: number(working)?,
                private: number(private)?,
                virtual_bytes: number(virtual_bytes)?,
                handles: number(handles)?,
                threads: number(threads)?,
                gdi: number(gdi)?,
                user: number(user)?,
                modules: number(modules)?,
                osvgpu: number(osvgpu)?,
                osvgpu_names,
                nonpaged: number(nonpaged)?,
                paged: number(paged)?,
                committed: number(committed)?,
                available: number(available)?,
            })
        })
        .collect()
}

#[derive(Debug, PartialEq, Eq)]
pub enum Baseline<'a> {
    Stable(&'a str),
    Unstable(&'a str),
}

/// Replay the baseline stopping rule against captured DWM samples.
pub fn baseline<'a>(rows: &[Sample<'a>], prefix: &str) -> Result<Baseline<'a>, &'static str> {
    let mut recent = [0; 3];
    for index in 0..=20 {
        let tag = format!("{prefix}{index:02}");
        let row = rows
            .iter()
            .find(|row| row.tag == tag && row.name == "dwm")
            .ok_or("missing DWM baseline sample")?;
        recent[index % 3] = row.committed;
        if index >= 10 && recent.iter().max().unwrap() - recent.iter().min().unwrap() < 20 * 1048576 {
            return Ok(Baseline::Stable(row.tag));
        }
        if index == 20 {
            return Ok(Baseline::Unstable(row.tag));
        }
    }
    unreachable!("baseline always ends at sample 20")
}

/// Descriptive endpoint deltas. A negative value represents a decrease.
#[derive(Debug, Deserialize, PartialEq, Eq)]
pub struct MemoryChange {
    pub private: i128,
    pub handles: i128,
    pub committed: i128,
    pub paged: i128,
    pub nonpaged: i128,
}

/// Compare process and system counters for the same process lifetime.
pub fn change(start: &Sample<'_>, end: &Sample<'_>) -> Result<MemoryChange, &'static str> {
    if (start.name, start.pid, start.start) != (end.name, end.pid, end.start) {
        return Err("memory sample endpoints have different process identities");
    }
    let delta = |first: u64, last: u64| i128::from(last) - i128::from(first);
    Ok(MemoryChange {
        private: delta(start.private, end.private),
        handles: delta(start.handles.into(), end.handles.into()),
        committed: delta(start.committed, end.committed),
        paged: delta(start.paged, end.paged),
        nonpaged: delta(start.nonpaged, end.nonpaged),
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn retained_export_and_baseline() {
        let csv = include_str!("../../../../tests/fixtures/collectors/dwm_memory_pools/samples.csv");
        let json = include_str!("../../../../tests/fixtures/collectors/dwm_memory_pools/samples.jsonl");
        let rows = samples(csv).unwrap();
        let expected: Vec<Sample<'_>> = json.lines().map(|line| serde_json::from_str(line).unwrap()).collect();
        assert_eq!(rows, expected);
        assert_eq!(baseline(&rows, "A"), Ok(Baseline::Unstable("A20")));
        let find = |tag| rows.iter().find(|row| row.tag == tag && row.name == "dwm").unwrap();
        let endpoints = include_str!("../../../../tests/fixtures/collectors/dwm_memory_pools/endpoints.json");
        assert_eq!(
            change(find("A20"), find("C20")).unwrap(),
            serde_json::from_str::<MemoryChange>(endpoints).unwrap()
        );
    }
}
