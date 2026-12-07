//! Check the relative order of render completion and flip programming in tracerpt CSV.

use serde::Serialize;
use std::collections::{BTreeMap, HashMap};

#[derive(Debug, PartialEq, Eq)]
pub enum Error {
    MissingHeader,
    Csv,
    InvalidEvent(u32),
    CounterOverflow,
}

#[derive(Debug, PartialEq, Eq)]
pub enum Verdict {
    Ordered,
    Failed,
    Untested,
}

#[derive(Debug, PartialEq, Serialize)]
pub struct Failure(pub u64, pub &'static str, pub f64);

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum Counter {
    EarlierPacketNeverCompleted,
    FlipPacketRetiredBeforeCompletion,
    FlipPackets,
    FlipPaired,
    FlipPresents,
    FlipTestsNothing,
    FlipTestsPremise,
    FlipsUnprogrammedAtCaptureEnd,
    PairingUnsound,
    ProgrammedEvents,
    ProgrammingEventsBeforeTheirFlipWasCaptured,
    ProgrammingEventsLeftOver,
}

#[derive(Debug, Default)]
pub struct Report {
    pub counters: BTreeMap<Counter, usize>,
    pub failures: Vec<Failure>,
    pub margins_us: Vec<f64>,
    pub max_outstanding: Option<usize>,
}

impl Report {
    pub fn verdict(&self) -> Verdict {
        if !self.failures.is_empty() || self.counters.contains_key(&Counter::PairingUnsound) {
            Verdict::Failed
        } else if self.counters.contains_key(&Counter::FlipTestsPremise) {
            Verdict::Ordered
        } else {
            Verdict::Untested
        }
    }

    fn count(&mut self, field: Counter) -> Result<(), Error> {
        let n = self.counters.entry(field).or_default();
        *n = n.checked_add(1).ok_or(Error::CounterOverflow)?;
        Ok(())
    }
}

pub(super) fn csv_row_preserving_whitespace(input: &mut &str) -> Result<Vec<String>, Error> {
    parse_csv_row(input, false)
}

pub(super) fn csv_row(input: &mut &str) -> Result<Vec<String>, Error> {
    parse_csv_row(input, true)
}

fn parse_csv_row(input: &mut &str, trim_fields: bool) -> Result<Vec<String>, Error> {
    let mut row = Vec::new();
    loop {
        if trim_fields {
            *input = input.trim_start_matches(' ');
        }
        let mut field = String::new();
        if let Some(tail) = input.strip_prefix('"') {
            *input = tail;
            loop {
                let (part, tail) = input.split_once('"').ok_or(Error::Csv)?;
                field.push_str(part);
                *input = tail;
                if let Some(tail) = input.strip_prefix('"') {
                    field.push('"');
                    *input = tail;
                } else {
                    break;
                }
            }
        }
        let end = input.find([',', '\r', '\n']).unwrap_or(input.len());
        field.push_str(&input[..end]);
        row.push(if trim_fields { field.trim().to_owned() } else { field });
        *input = &input[end..];
        if let Some(tail) = input.strip_prefix(',') {
            *input = tail;
        } else {
            *input = input
                .strip_prefix("\r\n")
                .or_else(|| input.strip_prefix(['\r', '\n']))
                .unwrap_or(input);
            return Ok(row);
        }
    }
}

enum Event {
    DmaComplete(Key),
    Queue(Key, String),
    QueueStop(Key),
    Present,
    Program,
}

type Key = (String, u64);
const FLIP: &str = "DXGKETW_MMIOFLIP_COMMAND_BUFFER";

pub fn analyse(bytes: &[u8]) -> Result<Report, Error> {
    let text = String::from_utf8_lossy(bytes);
    let mut input = text.strip_prefix('\u{feff}').unwrap_or(&text);
    if input.is_empty() {
        return Err(Error::MissingHeader);
    }
    csv_row(&mut input)?;
    let mut events = Vec::new();
    while !input.is_empty() {
        let row = csv_row(&mut input)?;
        if row.len() < 3 || row[0] != "Microsoft-Windows-DxgKrnl" {
            continue;
        }
        let number = match row[2].as_str() {
            "177" => 177,
            "178" => 178,
            "179" => 179,
            "180" => 180,
            "184" => 184,
            "259" => 259,
            _ => continue,
        };
        if row.len() < 20 {
            return Err(Error::InvalidEvent(number));
        }
        let tick = row[16].parse::<i64>().map_err(|_| Error::InvalidEvent(number))?;
        let pid = row[9]
            .strip_prefix("0x")
            .or_else(|| row[9].strip_prefix("0X"))
            .unwrap_or(&row[9]);
        u32::from_str_radix(pid, 16).map_err(|_| Error::InvalidEvent(number))?;
        let fields = &row[19..];
        let key = |offset| {
            let seq: &String = fields.get(offset).ok_or(Error::InvalidEvent(number))?;
            Ok((fields[0].clone(), seq.parse().map_err(|_| Error::InvalidEvent(number))?))
        };
        let event = match number {
            177 if fields.iter().any(|x| x == "DXGK_INTERRUPT_DMA_COMPLETED") => Event::DmaComplete(key(3)?),
            178 => Event::Queue(key(2)?, fields[1].clone()),
            179 => {
                key(2)?;
                continue;
            }
            180 => Event::QueueStop(key(2)?),
            184 if fields.iter().take(6).any(|x| x == "Flip") => Event::Present,
            259 => Event::Program,
            _ => continue,
        };
        events.push((tick, event));
    }
    events.sort_by_key(|(tick, _)| *tick);
    analyse_events(&events)
}

fn analyse_events(rows: &[(i64, Event)]) -> Result<Report, Error> {
    let mut report = Report::default();
    report
        .counters
        .extend([(Counter::FlipPresents, 0), (Counter::ProgrammedEvents, 0)]);
    let mut queued = HashMap::new();
    let mut order: HashMap<_, Vec<_>> = HashMap::new();
    let mut done = HashMap::new();
    let mut stopped = HashMap::new();
    let mut programmed = Vec::new();
    for (tick, event) in rows {
        match event {
            Event::Queue(key, kind) => {
                queued.insert(key, (*tick, kind.as_str()));
                order.entry(key.0.as_str()).or_default().push(key);
            }
            Event::QueueStop(key) => {
                stopped.insert(key, *tick);
            }
            Event::DmaComplete(key) => {
                done.entry(key).or_insert(*tick);
            }
            Event::Present => report.count(Counter::FlipPresents)?,
            Event::Program => programmed.push(*tick),
        }
    }
    report.counters.insert(Counter::ProgrammedEvents, programmed.len());
    let mut programmed = programmed.as_slice();
    let mut unpaired = 0usize;
    let mut retired_early = 0usize;
    let mut flips: Vec<_> = queued
        .iter()
        .filter(|(_, (_, kind))| *kind == FLIP)
        .map(|(&key, &(tick, _))| (tick, key))
        .collect();
    flips.sort_unstable();
    for (tick, key) in flips {
        report.count(Counter::FlipPackets)?;
        while let Some((_, rest)) = programmed.split_first().filter(|(p, _)| **p <= tick) {
            programmed = rest;
            report.count(Counter::ProgrammingEventsBeforeTheirFlipWasCaptured)?;
        }
        let Some((&own, rest)) = programmed.split_first() else {
            unpaired = unpaired.checked_add(1).ok_or(Error::CounterOverflow)?;
            continue;
        };
        programmed = rest;
        report.count(Counter::FlipPaired)?;
        let waiting: Vec<_> = order[key.0.as_str()]
            .iter()
            .filter(|earlier| {
                let (queued_at, kind) = queued[*earlier];
                earlier.1 < key.1 && kind.contains("RENDER") && queued_at <= tick
            })
            .filter_map(|earlier| match done.get(earlier) {
                Some(&completion) if completion <= tick => None,
                completion => Some(completion.copied()),
            })
            .collect();
        if waiting.contains(&None) {
            report.count(Counter::EarlierPacketNeverCompleted)?;
            continue;
        }
        let Some(last) = waiting.iter().flatten().copied().max() else {
            report.count(Counter::FlipTestsNothing)?;
            continue;
        };
        report.count(Counter::FlipTestsPremise)?;
        report.max_outstanding = report.max_outstanding.max(Some(waiting.len()));
        // Widen before taking a difference across the full signed tick range.
        let margin = (i128::from(own) - i128::from(last)) as f64 / 10.0;
        report.margins_us.push(margin);
        if stopped.get(key).is_some_and(|&stop| stop < last) {
            retired_early = retired_early.checked_add(1).ok_or(Error::CounterOverflow)?;
        }
        if own < last {
            report
                .failures
                .push(Failure(key.1, "programmed before completion", -margin));
        }
    }
    report.counters.extend([
        (Counter::FlipsUnprogrammedAtCaptureEnd, unpaired),
        (Counter::ProgrammingEventsLeftOver, programmed.len()),
        (Counter::FlipPacketRetiredBeforeCompletion, retired_early),
    ]);
    if !programmed.is_empty() || unpaired > 2 {
        report.counters.insert(Counter::PairingUnsound, 1);
    }
    Ok(report)
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::{Value, json};
    macro_rules! cases {
        ($($case:ident),+) => {$(
            #[test]
            fn $case() {
                let report = analyse(include_bytes!(concat!("../../../../tests/fixtures/collectors/flip_order/", stringify!($case), ".csv"))).unwrap();
                let expected: Value = serde_json::from_str(include_str!(concat!("../../../../tests/fixtures/collectors/flip_order/", stringify!($case), ".json"))).unwrap();
                let status = match report.verdict() { Verdict::Ordered => 0, Verdict::Failed => 1, Verdict::Untested => 2 };
                assert_eq!(json!([status, report.counters, report.failures]), expected);
            }
        )+};
    }
    cases!(ordered, early, retired, extra_programming, lost, idle);

    #[test]
    fn truncated_programming_event() {
        let mut csv = include_bytes!("../../../../tests/fixtures/collectors/flip_order/ordered.csv").to_vec();
        csv.extend_from_slice(b"\nMicrosoft-Windows-DxgKrnl,Info,259,0,0\n");
        assert_eq!(analyse(&csv).unwrap_err(), Error::InvalidEvent(259));
    }

    #[test]
    fn unrelated_short_rows() {
        let mut csv = include_bytes!("../../../../tests/fixtures/collectors/flip_order/ordered.csv").to_vec();
        csv.extend_from_slice(
            b"\nOtherProvider,Info,259,0,0\nMicrosoft-Windows-DxgKrnl,Info,999\nMicrosoft-Windows-DxgKrnl\n",
        );
        assert_eq!(analyse(&csv).unwrap().verdict(), Verdict::Ordered);
    }

    #[test]
    fn short_queue_event() {
        assert_eq!(
            analyse(b"header\nMicrosoft-Windows-DxgKrnl,Info,178,0,0,0,0,0,0,0,0,0,0,0,0,0,1,0,0,x").unwrap_err(),
            Error::InvalidEvent(178)
        );
    }
}
