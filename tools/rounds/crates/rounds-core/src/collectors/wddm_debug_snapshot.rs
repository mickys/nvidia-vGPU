//! Replay OSVGPU diagnostic snapshots embedded in dump bytes.

use std::fmt::Write as _;

const SIGNATURE: &[u8; 8] = b"OSVGPUDB";
const NAMES: [&str; 18] = [
    "reason",
    "submit_status",
    "submit_dwords",
    "submit_active",
    "pending_fence",
    "completed_fence",
    "reported_fence",
    "expected_gpget",
    "last_gpget",
    "last_semaphore",
    "completion_timeouts",
    "queue_depth",
    "preempt_pending",
    "preempt_fence",
    "preempt_inflight",
    "accepted_packet",
    "published_packet",
    "completed_packet",
];

pub struct Input<'a> {
    pub dump: &'a [u8],
}

#[derive(Debug, PartialEq, Eq)]
pub enum Output {
    Snapshots(Vec<Snapshot>),
    Unrecognized,
}

#[derive(Debug, PartialEq, Eq)]
pub struct Snapshot {
    pub offset: usize,
    pub version: u32,
    values: Vec<u64>,
}

impl Snapshot {
    pub fn fields(&self) -> impl Iterator<Item = (&'static str, u64)> + '_ {
        NAMES.into_iter().zip(self.values.iter().copied())
    }
}

impl Output {
    /// Returns the legacy output. Unrecognized dumps emit their diagnostic on stderr.
    pub fn legacy_bytes(&self) -> Vec<u8> {
        let Self::Snapshots(snapshots) = self else {
            return b"No recognized OSVGPU debug snapshot found.\n".to_vec();
        };
        let mut output = String::new();
        for snapshot in snapshots {
            writeln!(
                output,
                "Snapshot at file offset {:#x}, version {}",
                snapshot.offset, snapshot.version,
            )
            .unwrap();
            for (index, (name, value)) in snapshot.fields().enumerate() {
                write!(output, "{name}={value:#x}").unwrap();
                if index >= 15 {
                    if value == 0 {
                        output.push_str(" (unobserved)");
                    } else {
                        let kind = match value >> 48 {
                            1 => "render",
                            2 => "present",
                            _ => "unknown",
                        };
                        let fence = value as u32;
                        let dma_bytes = (value >> 32) & 0xffff;
                        write!(output, " ({kind} fence={fence:#x} dma_bytes={dma_bytes})").unwrap();
                    }
                }
                output.push('\n');
            }
        }
        output.into_bytes()
    }
}

pub fn collect(input: Input<'_>) -> Output {
    let mut snapshots = Vec::new();
    let mut next = 0;
    for (offset, candidate) in input.dump.windows(SIGNATURE.len()).enumerate() {
        if offset < next || candidate != SIGNATURE {
            continue;
        }
        next = offset + SIGNATURE.len();
        if let Some(snapshot) = decode_at(input.dump, offset) {
            snapshots.push(snapshot);
        }
    }
    if snapshots.is_empty() {
        Output::Unrecognized
    } else {
        Output::Snapshots(snapshots)
    }
}

fn decode_at(dump: &[u8], offset: usize) -> Option<Snapshot> {
    let bytes = &dump[offset..];
    let version = u32::from_le_bytes(bytes.get(8..12)?.try_into().ok()?);
    let size = u32::from_le_bytes(bytes.get(12..16)?.try_into().ok()?) as usize;
    let (expected, fields) = match version {
        1 => (72, 11),
        2 => (88, 15),
        3 => (112, 18),
        _ => return None,
    };
    if size != expected || bytes.len() < size {
        return None;
    }
    let mut position = 16;
    let mut values = Vec::with_capacity(fields);
    for field in 0..fields {
        let width = if (4..7).contains(&field) || field >= 15 { 8 } else { 4 };
        let mut value = [0; 8];
        value[..width].copy_from_slice(&bytes[position..position + width]);
        values.push(u64::from_le_bytes(value));
        position += width;
    }
    Some(Snapshot {
        offset,
        version,
        values,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn main() {
        let input = Input {
            dump: include_bytes!("../../../../tests/fixtures/collectors/wddm_debug_snapshot/dump.bin"),
        };
        assert_eq!(
            collect(input).legacy_bytes(),
            include_bytes!("../../../../tests/fixtures/collectors/wddm_debug_snapshot/stdout.txt"),
        );
    }

    #[test]
    fn truncated_snapshot_is_unrecognized() {
        let dump = include_bytes!("../../../../tests/fixtures/collectors/wddm_debug_snapshot/dump.bin");
        let output = collect(Input { dump: &dump[..71] });
        assert_eq!(output, Output::Unrecognized);
        assert_eq!(
            output.legacy_bytes(),
            include_bytes!("../../../../tests/fixtures/collectors/wddm_debug_snapshot/truncated.txt")
        );
    }
}
