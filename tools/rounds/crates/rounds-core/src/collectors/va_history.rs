//! Decode the miniport's VaHistoryTrace registry value.

use serde::Serialize;
use std::borrow::Cow;

const HEADER: usize = 32;
const RECORD: usize = 56;

#[derive(Debug, PartialEq, Eq)]
pub enum Error {
    TextEncoding,
    Hex,
    TooShort,
    Layout,
    Length,
    AddressOverflow,
}

#[derive(Debug, PartialEq, Eq, Serialize)]
pub struct Record {
    pub va: u64,
    pub bytes: u64,
    pub time_100ns: u64,
    pub serial: u64,
    pub operation: u32,
    pub queued: u32,
    pub oldest_fence: u32,
    pub newest_fence: u32,
    pub flags: u32,
    pub reserved: u32,
}

impl Record {
    pub fn contains(&self, address: u64) -> bool {
        address.checked_sub(self.va).is_some_and(|offset| offset < self.bytes)
    }

    pub fn line(&self) -> Result<String, Error> {
        use std::fmt::Write as _;
        let operation = match self.operation {
            1 => "mapped",
            2 => "free",
            _ => "?",
        };
        let end = self.va.checked_add(self.bytes).ok_or(Error::AddressOverflow)?;
        let mut line = format!(
            "{:14.7}s {operation:6} va 0x{:x}..0x{end:x} serial {} flags {} queued {}",
            self.time_100ns as f64 / 1e7,
            self.va,
            self.serial,
            self.flags,
            self.queued
        );
        if self.queued != 0 {
            let _ = write!(line, " (fences {}..{})", self.oldest_fence, self.newest_fence);
        }
        Ok(line)
    }
}

#[derive(Debug, PartialEq, Eq)]
pub struct History {
    pub total: u64,
    pub queued_frees: u64,
    pub records: Vec<Record>,
}

impl History {
    pub fn report(&self, address: Option<u64>) -> Result<String, Error> {
        let mut report = format!(
            "{} records written, {} kept, {} free requests made with packets queued\n",
            self.total,
            self.records.len(),
            self.queued_frees
        );
        for record in self.records.iter().filter(|r| address.is_none_or(|a| r.contains(a))) {
            report.push_str(&record.line()?);
            report.push('\n');
        }
        Ok(report)
    }
}

fn binary(data: &[u8]) -> Result<Cow<'_, [u8]>, Error> {
    let mut decoded = Cow::Borrowed(data);
    if let [a, b, payload @ ..] = data
        && matches!((*a, *b), (0xff, 0xfe) | (0xfe, 0xff))
    {
        let (words, tail) = payload.as_chunks::<2>();
        if !tail.is_empty() {
            return Err(Error::TextEncoding);
        }
        let endian = if *a == 0xff {
            u16::from_le_bytes
        } else {
            u16::from_be_bytes
        };
        let utf16: Vec<_> = words.iter().copied().map(endian).collect();
        decoded = Cow::Owned(
            String::from_utf16(&utf16)
                .map_err(|_| Error::TextEncoding)?
                .into_bytes(),
        );
    }
    let separator = |b: u8| matches!(b, b' ' | b'\t'..=b'\r' | b',' | b'-');
    if !decoded.is_empty() && decoded.iter().all(|&b| b.is_ascii_hexdigit() || separator(b)) {
        let mut digits = decoded.iter().copied().filter(|&b| !separator(b));
        let mut bytes = Vec::new();
        while let Some(hi) = digits.next() {
            let lo = digits.next().ok_or(Error::Hex)?;
            let nibble = |b: u8| {
                if b.is_ascii_digit() {
                    b - b'0'
                } else {
                    b.to_ascii_lowercase() - b'a' + 10
                }
            };
            bytes.push(nibble(hi) * 16 + nibble(lo));
        }
        return Ok(Cow::Owned(bytes));
    }
    Ok(decoded)
}

pub fn load(data: &[u8]) -> Result<History, Error> {
    let data = binary(data)?;
    let (header, rest) = data.split_first_chunk::<HEADER>().ok_or(Error::TooShort)?;
    let (_, ring) = rest.split_first_chunk::<RECORD>().ok_or(Error::TooShort)?;
    let (records, tail) = ring.as_chunks::<RECORD>();
    let u32_at = |offset| u32::from_le_bytes(header[offset..][..4].try_into().expect("fixed header layout"));
    let u64_at = |offset| u64::from_le_bytes(header[offset..][..8].try_into().expect("fixed header layout"));
    let capacity = u64::from(u32_at(4));
    if u32_at(0) != 1 || u32_at(8) != RECORD as u32 || capacity == 0 {
        return Err(Error::Layout);
    }
    if !tail.is_empty() || records.len() as u64 != capacity {
        return Err(Error::Length);
    }
    let total = u64_at(16);
    let records = (total.saturating_sub(capacity)..total)
        .map(|index| {
            let record = &records[(index % capacity) as usize];
            let u32_at = |offset| u32::from_le_bytes(record[offset..][..4].try_into().expect("fixed record layout"));
            let u64_at = |offset| u64::from_le_bytes(record[offset..][..8].try_into().expect("fixed record layout"));
            Record {
                va: u64_at(0),
                bytes: u64_at(8),
                time_100ns: u64_at(16),
                serial: u64_at(24),
                operation: u32_at(32),
                queued: u32_at(36),
                oldest_fence: u32_at(40),
                newest_fence: u32_at(44),
                flags: u32_at(48),
                reserved: u32_at(52),
            }
        })
        .collect();
    Ok(History {
        total,
        queued_frees: u64_at(24),
        records,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::{Value, json};
    const RAW: &[u8] = include_bytes!("../../../../tests/fixtures/collectors/va_history/blob.bin");

    #[test]
    fn ring_wrap() {
        let history = load(RAW).unwrap();
        let expected: Value = serde_json::from_str(include_str!(
            "../../../../tests/fixtures/collectors/va_history/history.json"
        ))
        .unwrap();
        assert_eq!(json!([history.total, history.queued_frees, history.records]), expected);
    }

    #[test]
    fn hex_text_and_utf16() {
        let expected = load(RAW).unwrap();
        assert_eq!(
            load(include_bytes!(
                "../../../../tests/fixtures/collectors/va_history/as_text.bin"
            )),
            Ok(expected)
        );
        assert_eq!(
            load(include_bytes!(
                "../../../../tests/fixtures/collectors/va_history/as_utf16.bin"
            )),
            load(RAW)
        );
    }

    #[test]
    fn malformed_histories() {
        let mut bad = RAW.to_vec();
        bad[0] = 2;
        assert_eq!(load(&bad), Err(Error::Layout));
        assert_eq!(load(&RAW[..RAW.len() - 1]), Err(Error::Length));
        assert_eq!(load(&RAW[..40]), Err(Error::TooShort));
    }

    #[test]
    fn address_filter_and_fences() {
        let history = load(RAW).unwrap();
        assert_eq!(
            history.report(Some(0x1_03f1_4000)).unwrap(),
            include_str!("../../../../tests/fixtures/collectors/va_history/address.txt")
        );
        for (address, count) in [(0x103f17fff, 4), (0x103f18000, 1), (0x103f0ffff, 1)] {
            assert_eq!(history.report(Some(address)).unwrap().lines().count(), count);
        }
    }
}
