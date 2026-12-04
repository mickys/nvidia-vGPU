//! Miniport ring log v1. See windrivers2/docs/ringlog-format.md.
use std::fmt::Write as _;
use std::io;

const HEADER: usize = 32;
const RECORD: usize = 32;
const CAPACITY: usize = 64;
pub const MAX_BYTES: usize = HEADER + CAPACITY * RECORD;

fn u32_at(bytes: &[u8], offset: usize) -> u32 {
    u32::from_le_bytes(bytes[offset..][..4].try_into().unwrap())
}

fn u64_at(bytes: &[u8], offset: usize) -> u64 {
    u64::from_le_bytes(bytes[offset..][..8].try_into().unwrap())
}

pub fn decode(bytes: &[u8]) -> io::Result<(u32, String)> {
    let invalid = || io::Error::new(io::ErrorKind::InvalidData, "invalid ring log snapshot");
    if bytes.len() < HEADER
        || &bytes[..8] != b"OSVGRING"
        || u32_at(bytes, 8) != 1
        || u32_at(bytes, 12) != HEADER as u32
        || u32_at(bytes, 16) != RECORD as u32
    {
        return Err(invalid());
    }
    let count = u32_at(bytes, 20);
    let last = u64_at(bytes, 24);
    if u64::from(count) != last.min(CAPACITY as u64) || bytes.len() != HEADER + count as usize * RECORD {
        return Err(invalid());
    }

    let mut text = format!("OSVGRING v1 events={count} last_sequence={last}\n");
    for (index, record) in bytes[HEADER..].as_chunks::<RECORD>().0.iter().enumerate() {
        let sequence = u64_at(record, 0);
        if sequence != last - u64::from(count) + 1 + index as u64 || u32_at(record, 28) != 0 {
            return Err(invalid());
        }
        let event = u32_at(record, 16);
        let name = match event {
            1 => "start-phase",
            2 => "stop-entry",
            3 => "stop-return",
            4 => "submit",
            5 => "fault",
            6 => "reset",
            _ => "unknown",
        };
        writeln!(
            text,
            "{sequence} time_100ns={} event={event} {name} a=0x{:08x} b=0x{:08x}",
            u64_at(record, 8),
            u32_at(record, 20),
            u32_at(record, 24),
        )
        .unwrap();
    }
    Ok((count, text))
}

#[cfg(unix)]
mod host;
#[cfg(unix)]
pub use host::collect;

#[cfg(test)]
fn fixture(last: u64) -> Vec<u8> {
    let count = last.min(64) as u32;
    let mut bytes = b"OSVGRING".to_vec();
    for field in [1u32, 32, 32, count] {
        bytes.extend(field.to_le_bytes());
    }
    bytes.extend(last.to_le_bytes());
    for index in 0..u64::from(count) {
        let sequence = last - u64::from(count) + 1 + index;
        bytes.extend(sequence.to_le_bytes());
        bytes.extend((sequence * 10).to_le_bytes());
        for field in [4u32, sequence as u32, 0, 0] {
            bytes.extend(field.to_le_bytes());
        }
    }
    bytes
}

#[cfg(test)]
#[test]
fn ringlog_decoder_golden() {
    let (count, text) = decode(&fixture(2)).unwrap();
    assert_eq!(count, 2);
    assert_eq!(
        text,
        concat!(
            "OSVGRING v1 events=2 last_sequence=2\n",
            "1 time_100ns=10 event=4 submit a=0x00000001 b=0x00000000\n",
            "2 time_100ns=20 event=4 submit a=0x00000002 b=0x00000000\n",
        )
    );
    assert_eq!(decode(&fixture(0)).unwrap().1, "OSVGRING v1 events=0 last_sequence=0\n");

    let mut wrapped = fixture(67);
    let (count, text) = decode(&wrapped).unwrap();
    assert_eq!(count, 64);
    assert_eq!(
        text.lines().nth(1).unwrap(),
        "4 time_100ns=40 event=4 submit a=0x00000004 b=0x00000000"
    );
    assert_eq!(
        text.lines().last().unwrap(),
        "67 time_100ns=670 event=4 submit a=0x00000043 b=0x00000000"
    );
    assert!(decode(&wrapped[..wrapped.len() - 1]).is_err());
    wrapped[32] += 1;
    assert!(decode(&wrapped).is_err());
}

#[cfg(test)]
#[test]
fn ringlog_decoder_rejects_reserved_and_trailing_bytes() {
    let mut reserved = fixture(1);
    reserved[HEADER + 28] = 1;
    assert!(decode(&reserved).is_err(), "nonzero record reserved field");

    let mut trailing = fixture(1);
    trailing.push(0);
    assert!(decode(&trailing).is_err(), "trailing byte");
}

#[cfg(test)]
#[test]
fn ringlog_decoder_rejects_count_mismatch() {
    // The sole record ends at last_sequence and the byte length matches count.
    // Only the required count for that last_sequence is wrong.
    let mut snapshot = fixture(2);
    snapshot.drain(HEADER..HEADER + RECORD);
    snapshot[20..24].copy_from_slice(&1u32.to_le_bytes());
    assert_eq!(decode(&snapshot).unwrap_err().kind(), io::ErrorKind::InvalidData);
}
