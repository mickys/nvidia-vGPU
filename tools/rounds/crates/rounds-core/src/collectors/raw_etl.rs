//! Raw records from uncompressed 64-bit QPC ETL files.
//!
//! Layouts follow the Dissect ETL BufferHeader and SystemHeader definitions
//! and the Microsoft TRACE_LOGFILE_HEADER and EVENT_HEADER documentation.
//! Payload bytes preserve the legacy Dissect EventHeader.payload boundary,
//! including any extended data; provider-specific decoding belongs to callers.

const BUFFER_HEADER_SIZE: usize = 0x48;
const SYSTEM_HEADER_SIZE: usize = 0x20;
const EVENT_HEADER_SIZE: usize = 0x50;
const LOGFILE_HEADER_SIZE: usize = 0x118;

#[derive(Debug, PartialEq, Eq)]
pub struct Event<'a> {
    /// One-based file order, counting system records as well.
    pub record: u32,
    pub qpc: u64,
    pub pid: u32,
    pub tid: u32,
    /// GUID bytes in Windows little-endian layout.
    pub provider: [u8; 16],
    pub id: u16,
    pub version: u8,
    pub flags: u16,
    pub payload: &'a [u8],
}

#[derive(Debug, PartialEq, Eq)]
pub struct Trace<'a> {
    pub qpc_hz: u64,
    pub first_qpc: u64,
    pub last_qpc: u64,
    pub boot_filetime: u64,
    pub events_lost: u32,
    pub buffers_lost: u32,
    pub buffers_written: u32,
    pub gaps: Vec<&'static str>,
    pub events: Vec<Event<'a>>,
}

fn bytes<const N: usize>(data: &[u8], offset: usize) -> [u8; N] {
    data[offset..offset + N].try_into().unwrap()
}

fn u16_at(data: &[u8], offset: usize) -> u16 {
    u16::from_le_bytes(bytes(data, offset))
}

fn u32_at(data: &[u8], offset: usize) -> u32 {
    u32::from_le_bytes(bytes(data, offset))
}

fn u64_at(data: &[u8], offset: usize) -> u64 {
    u64::from_le_bytes(bytes(data, offset))
}

type BufferParts<'a> = (&'a [u8], &'a [u8], u16);
type RecordParts<'a> = (&'a [u8], &'a [u8], u8);

fn buffer(data: &[u8]) -> Result<BufferParts<'_>, &'static str> {
    let header = data.get(..BUFFER_HEADER_SIZE).ok_or("truncated ETL buffer header")?;
    let size = u32_at(header, 0) as usize;
    let filled = u32_at(header, 0x30) as usize;
    let flags = u16_at(header, 0x34);
    if flags & 0x40 != 0 {
        return Err("compressed ETL buffer");
    }
    if filled > size || size > data.len() {
        return Err("invalid ETL buffer bounds");
    }
    let contents = data.get(BUFFER_HEADER_SIZE..filled).ok_or("invalid ETL filled size")?;
    Ok((contents, &data[size..], flags))
}

fn record(data: &[u8]) -> Result<Option<RecordParts<'_>>, &'static str> {
    if data.is_empty() || data.starts_with(&[0xff; 4]) {
        return Ok(None);
    }
    let header = data.get(..8).ok_or("truncated ETL record header")?;
    if header[3] != 0xc0 {
        return Err("invalid ETL record marker");
    }
    let kind = header[2];
    let (size, minimum) = match kind {
        0x02 => (u16_at(header, 4), SYSTEM_HEADER_SIZE),
        0x04 | 0x11 => (u16_at(header, 4), 0x18),
        0x13 => (u16_at(header, 0), EVENT_HEADER_SIZE),
        _ => return Err("unsupported ETL record type"),
    };
    let size = usize::from(size);
    if size < minimum {
        return Err("ETL record smaller than its header");
    }
    let next = data
        .get(size.next_multiple_of(8)..)
        .ok_or("ETL record exceeds buffer")?;
    Ok(Some((&data[..size], next, kind)))
}

pub fn read(mut data: &[u8]) -> Result<Trace<'_>, &'static str> {
    if data.len() > 128 * 1024 * 1024 {
        return Err("ETL exceeds 128 MiB");
    }
    let (contents, _, _) = buffer(data)?;
    let (system, _, kind) = record(contents)?.ok_or("missing ETL logfile header")?;
    if kind != 0x02 || u16_at(system, 6) != 0 {
        return Err("invalid ETL logfile record");
    }
    let extra = u16_at(system, 0);
    let offset = SYSTEM_HEADER_SIZE + 8 * usize::from((extra >> 8) & 7) + usize::from((extra >> 15) * 8);
    let header = system
        .get(offset..offset + LOGFILE_HEADER_SIZE)
        .ok_or("truncated ETL logfile header")?;
    let qpc_hz = u64_at(header, 0x100);
    if u32_at(header, 0x2c) != 8 || u32_at(header, 0x110) != 1 || qpc_hz == 0 {
        return Err("expected a 64-bit QPC-clock ETL");
    }
    let count = u32_at(header, 0x24);
    if count == 0 {
        return Err("ETL header has no written buffers");
    }
    let mut trace = Trace {
        qpc_hz,
        first_qpc: u64_at(system, 0x10),
        last_qpc: u64_at(system, 0x10),
        boot_filetime: u64_at(header, 0xf8),
        events_lost: u32_at(header, 0x30),
        buffers_lost: u32_at(header, 0x114),
        buffers_written: count,
        gaps: Vec::new(),
        events: Vec::new(),
    };
    if u64_at(header, 0x10) == 0 {
        trace.gaps.push("ETL header has no end time");
    }
    if u32_at(header, 0x20) & 2 != 0 {
        trace.gaps.push("circular capture can omit earlier records");
    }
    if trace.events_lost != 0 || trace.buffers_lost != 0 {
        trace.gaps.push("ETL header reports event or buffer loss");
    }
    let mut buffer_loss = false;
    let mut index = 0;
    for _ in 0..count {
        let (mut contents, remaining, flags) = buffer(data)?;
        data = remaining;
        buffer_loss |= flags & 0x0e != 0;
        while let Some((event, remaining, kind)) = record(contents)? {
            contents = remaining;
            index += 1;
            let qpc = u64_at(event, 0x10);
            trace.first_qpc = trace.first_qpc.min(qpc);
            trace.last_qpc = trace.last_qpc.max(qpc);
            if kind == 0x13 {
                trace.events.push(Event {
                    record: index,
                    qpc,
                    pid: u32_at(event, 0x0c),
                    tid: u32_at(event, 0x08),
                    provider: bytes(event, 0x18),
                    id: u16_at(event, 0x28),
                    version: event[0x2a],
                    flags: u16_at(event, 0x04),
                    payload: &event[EVENT_HEADER_SIZE..],
                });
            }
        }
    }
    if buffer_loss {
        trace.gaps.push("ETL buffer flags report loss");
    }
    Ok(trace)
}

#[cfg(test)]
mod tests {
    use serde_json::Value;
    use sha2::{Digest, Sha256};

    use super::*;

    macro_rules! fixture {
        ($name:literal) => {
            (
                include_bytes!(concat!(
                    "../../../../tests/fixtures/collectors/raw_etl/",
                    $name,
                    ".etl"
                )),
                include_str!(concat!(
                    "../../../../tests/fixtures/collectors/raw_etl/",
                    $name,
                    ".json"
                )),
            )
        };
    }

    fn replay(data: &[u8], expected: &str) {
        let trace = read(data).unwrap();
        let expected: Value = serde_json::from_str(expected).unwrap();
        let mut digest = Sha256::new();
        for event in &trace.events {
            digest.update(event.record.to_le_bytes());
            digest.update(event.qpc.to_le_bytes());
            digest.update(event.pid.to_le_bytes());
            digest.update(event.tid.to_le_bytes());
            digest.update(event.provider);
            digest.update(event.id.to_le_bytes());
            digest.update([event.version]);
            digest.update(event.flags.to_le_bytes());
            digest.update((event.payload.len() as u32).to_le_bytes());
            digest.update(event.payload);
        }
        assert_eq!(expected["events_sha256"], format!("{:x}", digest.finalize()));
        assert_eq!(expected["event_count"], trace.events.len());
        assert_eq!(expected["qpc_hz"], trace.qpc_hz);
        assert_eq!(expected["first_qpc"], trace.first_qpc);
        assert_eq!(expected["last_qpc"], trace.last_qpc);
        assert_eq!(expected["boot_filetime"], trace.boot_filetime);
        assert_eq!(expected["events_lost"], trace.events_lost);
        assert_eq!(expected["buffers_lost"], trace.buffers_lost);
        assert_eq!(expected["gaps"], serde_json::json!(trace.gaps));
    }

    #[test]
    fn retained_traces() {
        let (data, expected) = fixture!("dwm-399");
        replay(data, expected);
        let (data, expected) = fixture!("card265");
        replay(data, expected);
        let (data, expected) = fixture!("browser-kproc");
        replay(data, expected);
    }

    #[test]
    fn rejects_truncated_buffer_inventory() {
        let (data, _) = fixture!("card265");
        assert!(read(&data[..data.len() - 1]).is_err());
    }
}
