//! Decode a sealed C2 x64 PreemptTelemetryV1 snapshot.

use serde::Serialize;

const COUNT: usize = 256;
const HEADER: usize = 48;
const RECORD: usize = 64;
const SIZE: usize = HEADER + COUNT * RECORD;

#[derive(Debug, PartialEq, Eq)]
pub enum Error {
    Length(usize),
    Layout { version: u32, count: u32 },
    NextIndex(u32),
    Flag { offset: usize, value: u32 },
    ReservedCall,
    Slot { index: usize, issue: SlotIssue },
    InflightDisagreement,
}

#[derive(Debug, PartialEq, Eq)]
pub enum SlotIssue {
    State(u32),
    Sequence(u64),
    Event(u32),
    SyncCall,
    DpcAttribution,
    ZeroGeneration,
    ZeroCall,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize)]
#[serde(rename_all = "SCREAMING_SNAKE_CASE")]
pub enum Event {
    Accept,
    Select,
    SyncReturn,
    DmaSample,
    DmaNotifyBefore,
    DmaNotifyAfter,
    DmaQueueDpc,
    NotifyBefore,
    NotifyAfter,
    QueueDpc,
    DpcEntry,
    DpcMissing,
    NotifyDpcBefore,
    NotifyDpcAfter,
}

#[derive(Debug, PartialEq, Eq, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum Scope {
    Request,
    Adapter,
    NotificationCall,
}

#[derive(Debug, PartialEq, Eq, Serialize)]
pub struct Observation {
    pub slot: usize,
    pub state: u32,
    pub event: Event,
    pub sequence: u64,
    pub time_ticks: u64,
    pub call_id: u64,
    pub request_generation: u64,
    pub completed_fence: u64,
    pub request_fence: u32,
    pub status: u32,
    pub irql: u32,
    pub scope: Scope,
}

#[derive(Debug, PartialEq, Eq, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum Incomplete {
    Lost,
    Overflow,
    Inflight,
}

#[derive(Debug, PartialEq, Eq, Serialize)]
pub struct Snapshot {
    pub complete: bool,
    pub completeness: &'static str,
    pub incomplete_reasons: Vec<Incomplete>,
    pub version: u32,
    pub record_count: u32,
    pub instance_id: u64,
    pub next_index: u32,
    pub enabled: u32,
    pub stopped: u32,
    pub lost: u32,
    pub overflow: u32,
    pub inflight: u32,
    pub events: Vec<Observation>,
    pub unavailable_reserved_slots: Vec<usize>,
    pub interpretation: &'static str,
}

fn u32_at(data: &[u8], offset: usize) -> u32 {
    u32::from_le_bytes(data[offset..][..4].try_into().expect("validated fixed layout"))
}

fn u64_at(data: &[u8], offset: usize) -> u64 {
    u64::from_le_bytes(data[offset..][..8].try_into().expect("validated fixed layout"))
}

pub fn decode(data: &[u8]) -> Result<Snapshot, Error> {
    use Event::*;
    const EVENTS: [Event; 14] = [
        Accept,
        Select,
        SyncReturn,
        DmaSample,
        DmaNotifyBefore,
        DmaNotifyAfter,
        DmaQueueDpc,
        NotifyBefore,
        NotifyAfter,
        QueueDpc,
        DpcEntry,
        DpcMissing,
        NotifyDpcBefore,
        NotifyDpcAfter,
    ];
    if data.len() != SIZE {
        return Err(Error::Length(data.len()));
    }
    let (header, records) = data.split_at(HEADER);
    let version = u32_at(header, 0);
    let count = u32_at(header, 4);
    if version != 1 || count != COUNT as u32 {
        return Err(Error::Layout { version, count });
    }
    let next_index = u32_at(header, 16);
    if next_index > count {
        return Err(Error::NextIndex(next_index));
    }
    let flag = |offset| {
        let value = u32_at(header, offset);
        if value > 1 {
            Err(Error::Flag { offset, value })
        } else {
            Ok(value)
        }
    };
    let (enabled, stopped, lost, overflow, inflight) = (flag(20)?, flag(24)?, flag(28)?, flag(32)?, flag(36)?);
    if u64_at(header, 40) != 0 {
        return Err(Error::ReservedCall);
    }
    let mut events = Vec::new();
    let mut unavailable_reserved_slots = Vec::new();
    for (index, record) in records.as_chunks::<RECORD>().0.iter().enumerate() {
        let slot_error = |issue| Error::Slot { index, issue };
        let state = u32_at(record, 0);
        let reserved = index < next_index as usize;
        match state {
            0 => {
                if reserved {
                    unavailable_reserved_slots.push(index);
                }
                continue;
            }
            2 => (),
            _ => return Err(slot_error(SlotIssue::State(state))),
        }
        let sequence = u64_at(record, 8);
        if !reserved || Some(sequence) != (index as u64).checked_add(1) {
            return Err(slot_error(SlotIssue::Sequence(sequence)));
        }
        let id = u32_at(record, 4);
        let event = id
            .checked_sub(1)
            .and_then(|i| EVENTS.get(i as usize))
            .copied()
            .ok_or_else(|| slot_error(SlotIssue::Event(id)))?;
        let call_id = u64_at(record, 24);
        let generation = u64_at(record, 32);
        let scope = match event {
            SyncReturn if call_id != 0 => return Err(slot_error(SlotIssue::SyncCall)),
            Accept | Select | SyncReturn if generation == 0 => return Err(slot_error(SlotIssue::ZeroGeneration)),
            Accept | Select | SyncReturn => Scope::Request,
            DmaNotifyBefore | DmaNotifyAfter | DmaQueueDpc | NotifyBefore | NotifyAfter | QueueDpc => {
                if call_id == 0 {
                    return Err(slot_error(SlotIssue::ZeroCall));
                }
                Scope::NotificationCall
            }
            DpcEntry | DpcMissing | NotifyDpcBefore | NotifyDpcAfter if call_id != 0 || generation != 0 => {
                return Err(slot_error(SlotIssue::DpcAttribution));
            }
            _ => Scope::Adapter,
        };
        events.push(Observation {
            slot: index,
            state,
            event,
            sequence,
            time_ticks: u64_at(record, 16),
            call_id,
            request_generation: generation,
            completed_fence: u64_at(record, 40),
            request_fence: u32_at(record, 48),
            status: u32_at(record, 52),
            irql: u32_at(record, 56),
            scope,
        });
    }
    if unavailable_reserved_slots.is_empty() != (inflight == 0) {
        return Err(Error::InflightDisagreement);
    }
    let incomplete_reasons: Vec<_> = [
        (lost, Incomplete::Lost),
        (overflow, Incomplete::Overflow),
        (inflight, Incomplete::Inflight),
    ]
    .into_iter()
    .filter_map(|(flag, reason)| (flag != 0).then_some(reason))
    .collect();
    let complete = incomplete_reasons.is_empty();
    Ok(Snapshot {
        complete,
        completeness: if complete { "complete" } else { "incomplete" },
        incomplete_reasons,
        version,
        record_count: count,
        instance_id: u64_at(header, 8),
        next_index,
        enabled,
        stopped,
        lost,
        overflow,
        inflight,
        events,
        unavailable_reserved_slots,
        interpretation: "Driver observations only; no scheduler settlement inferred.",
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    const NATIVE: &[u8] = include_bytes!("../../../../tests/fixtures/collectors/preempt_telemetry/native.bin");

    #[test]
    fn native_c_layout() {
        let expected: serde_json::Value = serde_json::from_str(include_str!(
            "../../../../tests/fixtures/collectors/preempt_telemetry/native.json"
        ))
        .unwrap();
        assert_eq!(serde_json::to_value(decode(NATIVE).unwrap()).unwrap(), expected);
    }

    #[test]
    fn incomplete_status() {
        for (offset, reason) in [
            (28, Incomplete::Lost),
            (32, Incomplete::Overflow),
            (36, Incomplete::Inflight),
        ] {
            let mut changed = NATIVE.to_vec();
            changed[offset] = 1;
            if offset == 36 {
                changed[48] = 0;
            }
            let result = decode(&changed).unwrap();
            assert!(!result.complete);
            assert_eq!(result.incomplete_reasons, [reason]);
        }
    }

    #[test]
    fn malformed_input() {
        assert_eq!(decode(&NATIVE[..NATIVE.len() - 1]), Err(Error::Length(SIZE - 1)));
        for (offset, value, error) in [
            (
                48,
                3,
                Error::Slot {
                    index: 0,
                    issue: SlotIssue::State(3),
                },
            ),
            (40, 1, Error::ReservedCall),
        ] {
            let mut changed = NATIVE.to_vec();
            changed[offset] = value;
            assert_eq!(decode(&changed), Err(error));
        }
    }
}
